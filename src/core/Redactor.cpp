#include "core/Redactor.h"

#include "core/PdfDocument.h"
#include "core/Pdfium.h"
#include "core/QpdfTools.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QImageWriter>
#include <QPainter>
#include <QSet>
#include <QTransform>

#include <fpdf_annot.h>
#include <fpdf_edit.h>
#include <fpdf_text.h>

#include <cstring>

namespace yeria {

namespace {

QTransform matrixOf(FPDF_PAGEOBJECT o) {
    FS_MATRIX m{1, 0, 0, 1, 0, 0};
    FPDFPageObj_GetMatrix(o, &m);
    return QTransform(m.a, m.b, m.c, m.d, m.e, m.f);
}

QRectF boundsOf(FPDF_PAGEOBJECT o, const QTransform& parent) {
    float l, b, r, t;
    if (!FPDFPageObj_GetBounds(o, &l, &b, &r, &t)) return {};
    return parent.mapRect(QRectF(QPointF(l, b), QPointF(r, t)).normalized());
}

bool intersectsAny(const QRectF& r, const QVector<QRectF>& marks) {
    for (const auto& m : marks)
        if (r.intersects(m)) return true;
    return false;
}

bool insideAny(const QRectF& r, const QVector<QRectF>& marks) {
    for (const auto& m : marks)
        if (m.contains(r)) return true;
    return false;
}

// Text objects intersecting a mark: check per character so a mark over one word
// does not remove a whole unrelated line when the object is a single glyph run.
// PDFium cannot split a text object, so any intersecting text object is removed.

void maskImage(FPDF_PAGE page, FPDF_PAGEOBJECT obj, const QTransform& toPage, const QVector<QRectF>& marks,
               const QColor& fill) {
    FPDF_BITMAP bmp = FPDFImageObj_GetBitmap(obj);
    if (!bmp) return;
    int w = FPDFBitmap_GetWidth(bmp), h = FPDFBitmap_GetHeight(bmp);
    int fmt = FPDFBitmap_GetFormat(bmp);
    // Convert into a BGRA bitmap we can paint on
    QImage img(w, h, QImage::Format_ARGB32);
    const uchar* src = static_cast<const uchar*>(FPDFBitmap_GetBuffer(bmp));
    int stride = FPDFBitmap_GetStride(bmp);
    for (int y = 0; y < h; ++y) {
        QRgb* d = reinterpret_cast<QRgb*>(img.scanLine(y));
        const uchar* s = src + y * stride;
        for (int x = 0; x < w; ++x) {
            switch (fmt) {
            case FPDFBitmap_Gray: d[x] = qRgb(s[x], s[x], s[x]); break;
            case FPDFBitmap_BGR: d[x] = qRgb(s[x * 3 + 2], s[x * 3 + 1], s[x * 3]); break;
            default: d[x] = qRgba(s[x * 4 + 2], s[x * 4 + 1], s[x * 4], fmt == FPDFBitmap_BGRA ? s[x * 4 + 3] : 255); break;
            }
        }
    }
    FPDFBitmap_Destroy(bmp);
    // unit square -> page; image pixel (u,v): unit x = u/w, unit y = 1 - v/h
    bool invertible = false;
    QTransform inv = toPage.inverted(&invertible);
    if (!invertible) return;
    QPainter p(&img);
    for (const QRectF& m : marks) {
        QPolygonF poly = inv.map(QPolygonF(m));
        QPolygonF px;
        for (QPointF q : poly) px << QPointF(q.x() * w, (1.0 - q.y()) * h);
        p.setPen(Qt::NoPen);
        p.setBrush(fill);
        p.drawPolygon(px);
    }
    p.end();
    FPDF_BITMAP out = FPDFBitmap_CreateEx(w, h, FPDFBitmap_BGRA, img.bits(), int(img.bytesPerLine()));
    FPDF_PAGE pages[1] = {page};
    FPDFImageObj_SetBitmap(pages, 1, obj, out);
    FPDFBitmap_Destroy(out);
}

void processObjects(FPDF_PAGE page, FPDF_PAGEOBJECT form, const QTransform& parent, const QVector<QRectF>& marks,
                    const QColor& fill, RedactionResult& res) {
    int n = form ? FPDFFormObj_CountObjects(form) : FPDFPage_CountObjects(page);
    for (int i = n - 1; i >= 0; --i) {
        FPDF_PAGEOBJECT o = form ? FPDFFormObj_GetObject(form, (unsigned long)i) : FPDFPage_GetObject(page, i);
        if (!o) continue;
        QRectF b = boundsOf(o, parent);
        if (b.isNull() || !intersectsAny(b, marks)) continue;
        int type = FPDFPageObj_GetType(o);
        bool remove = false;
        switch (type) {
        case FPDF_PAGEOBJ_TEXT:
            remove = true;
            ++res.removedText;
            break;
        case FPDF_PAGEOBJ_IMAGE:
            if (insideAny(b, marks)) {
                remove = true;
                ++res.removedImages;
            } else {
                QTransform m = matrixOf(o) * parent;
                maskImage(page, o, m, marks, fill);
                ++res.maskedImages;
            }
            break;
        case FPDF_PAGEOBJ_PATH:
        case FPDF_PAGEOBJ_SHADING:
            if (insideAny(b, marks)) {
                remove = true;
                ++res.removedPaths;
            }
            break;
        case FPDF_PAGEOBJ_FORM:
            // never edited in place (PDFium cannot reliably rewrite form XObjects);
            // pages with marked form content are rasterized instead (see formUnderMarks)
            break;
        default: break;
        }
        if (remove) {
            bool ok = form ? FPDFFormObj_RemoveObject(form, o) : FPDFPage_RemoveObject(page, o);
            if (ok) FPDFPageObj_Destroy(o);
        }
    }
}

// True when content inside a form XObject lies under a mark, or when a text
// object under a mark is much larger than the mark (removing the whole object
// would delete unrelated text). Such pages are redacted by rasterizing.
bool formUnderMarks(FPDF_PAGE page, const QVector<QRectF>& marks) {
    const int n = FPDFPage_CountObjects(page);
    for (int i = 0; i < n; ++i) {
        FPDF_PAGEOBJECT o = FPDFPage_GetObject(page, i);
        if (!o || FPDFPageObj_GetType(o) != FPDF_PAGEOBJ_TEXT) continue;
        QRectF b = boundsOf(o, QTransform());
        if (b.isNull() || !intersectsAny(b, marks)) continue;
        double covered = 0;
        for (const QRectF& m : marks) {
            QRectF x = b.intersected(m);
            covered += x.width() * x.height();
        }
        if (b.width() * b.height() > covered * 1.6 + 4.0) return true;
    }
    for (int i = 0; i < n; ++i) {
        FPDF_PAGEOBJECT o = FPDFPage_GetObject(page, i);
        if (!o || FPDFPageObj_GetType(o) != FPDF_PAGEOBJ_FORM) continue;
        const QTransform m = matrixOf(o);
        const int cn = FPDFFormObj_CountObjects(o);
        for (int k = 0; k < cn; ++k) {
            FPDF_PAGEOBJECT c = FPDFFormObj_GetObject(o, (unsigned long)k);
            if (!c) continue;
            int t = FPDFPageObj_GetType(c);
            if (t != FPDF_PAGEOBJ_TEXT && t != FPDF_PAGEOBJ_IMAGE && t != FPDF_PAGEOBJ_FORM) continue;
            if (intersectsAny(boundsOf(c, m), marks)) return true;
        }
    }
    return false;
}

// The words under the marks, before they are removed: their copies elsewhere are looked for.
QStringList textUnder(FPDF_PAGE page, const QVector<QRectF>& marks) {
    QStringList out;
    FPDF_TEXTPAGE tp = FPDFText_LoadPage(page);
    if (!tp) return out;
    for (const QRectF& m : marks) {
        const int n = FPDFText_GetBoundedText(tp, m.left(), m.bottom(), m.right(), m.top(), nullptr, 0);
        if (n <= 0) continue;
        QVector<unsigned short> buf(n + 1, 0);
        FPDFText_GetBoundedText(tp, m.left(), m.bottom(), m.right(), m.top(), buf.data(), n);
        out << QString::fromUtf16(reinterpret_cast<const char16_t*>(buf.constData())).replace('\r', '\n');
    }
    FPDFText_ClosePage(tp);
    return out;
}

// What is left on the page may carry a spelled-out copy of its text ("ActualText") that also has the
// words that were removed beside it.
void dropSpelledText(FPDF_PAGE page) {
    for (int i = FPDFPage_CountObjects(page) - 1; i >= 0; --i) {
        FPDF_PAGEOBJECT o = FPDFPage_GetObject(page, i);
        for (int k = FPDFPageObj_CountMarks(o) - 1; k >= 0; --k) {
            FPDF_PAGEOBJECTMARK m = FPDFPageObj_GetMark(o, (unsigned long)k);
            for (const char* key : {"ActualText", "Alt", "E"}) FPDFPageObjMark_RemoveParam(o, m, key);
        }
    }
}

}  // namespace

bool applyRedactions(PdfDocument& doc, const QMap<int, QVector<QRectF>>& marks, RedactMode mode, const QColor& fill,
                     RedactionResult* result) {
    if (marks.isEmpty()) return false;
    RedactionResult res;
    QMap<int, QStringList> removed;
    QSet<int> flattened;
    doc.checkpoint(QCoreApplication::translate("Redactor", "Apply redactions"));
    {
        YERIA_PDFIUM_LOCK;
        auto core = doc.core();
        for (auto it = marks.cbegin(); it != marks.cend(); ++it) {
            const int pg = it.key();
            FPDF_PAGE page = core->page(pg);
            if (!page || it.value().isEmpty()) continue;
            PageGeom g = core->geom(pg);
            QVector<QRectF> pdfMarks;
            for (const QRectF& v : it.value()) pdfMarks << g.toPdf(v);

            removed.insert(pg, textUnder(page, pdfMarks));

            if (mode == RedactMode::Rasterize || formUnderMarks(page, pdfMarks)) {
                flattened << pg;
                const double scale = 200.0 / 72.0;
                QImage img = core->render(pg, scale, true, true);
                {
                    QPainter p(&img);
                    for (const QRectF& v : it.value())
                        p.fillRect(QRectF(v.topLeft() * scale, v.size() * scale), fill);
                }
                // remove everything
                for (int i = FPDFPage_CountObjects(page) - 1; i >= 0; --i) {
                    FPDF_PAGEOBJECT o = FPDFPage_GetObject(page, i);
                    if (FPDFPage_RemoveObject(page, o)) FPDFPageObj_Destroy(o);
                }
                for (int i = FPDFPage_GetAnnotCount(page) - 1; i >= 0; --i) {
                    FPDFPage_RemoveAnnot(page, i);
                    ++res.removedAnnots;
                }
                QByteArray jpg;
                QBuffer buf(&jpg);
                buf.open(QIODevice::WriteOnly);
                QImageWriter wr(&buf, "jpg");
                wr.setQuality(88);
                wr.write(img.convertToFormat(QImage::Format_RGB32));
                buf.close();
                struct Acc {
                    QByteArray* d;
                    static int get(void* p, unsigned long pos, unsigned char* b, unsigned long n) {
                        auto* a = static_cast<Acc*>(p);
                        if (qint64(pos) + qint64(n) > a->d->size()) return 0;
                        std::memcpy(b, a->d->constData() + pos, n);
                        return 1;
                    }
                } acc{&jpg};
                FPDF_FILEACCESS fa{};
                fa.m_FileLen = (unsigned long)jpg.size();
                fa.m_GetBlock = &Acc::get;
                fa.m_Param = &acc;
                FPDF_PAGEOBJECT imgObj = FPDFPageObj_NewImageObj(core->doc);
                FPDF_PAGE pages[1] = {page};
                FPDFImageObj_LoadJpegFileInline(pages, 1, imgObj, &fa);
                double m[6];
                QSizeF vs = g.viewSize();
                g.stampMatrix(QRectF(QPointF(0, 0), vs), m);
                FPDFImageObj_SetMatrix(imgObj, m[0] * vs.width(), m[1] * vs.width(), m[2] * vs.height(),
                                       m[3] * vs.height(), m[4], m[5]);
                FPDFPage_InsertObject(page, imgObj);
                ++res.rasterizedPages;
            } else {
                processObjects(page, nullptr, QTransform(), pdfMarks, fill, res);
                dropSpelledText(page);
                // annotations under the marks
                for (int i = FPDFPage_GetAnnotCount(page) - 1; i >= 0; --i) {
                    FPDF_ANNOTATION a = FPDFPage_GetAnnot(page, i);
                    FS_RECTF r{};
                    bool hit = a && FPDFAnnot_GetRect(a, &r) &&
                               intersectsAny(QRectF(QPointF(r.left, r.bottom), QPointF(r.right, r.top)).normalized(), pdfMarks);
                    if (a) FPDFPage_CloseAnnot(a);
                    if (hit && FPDFPage_RemoveAnnot(page, i)) ++res.removedAnnots;
                }
                // visible boxes
                for (const QRectF& r : pdfMarks) {
                    FPDF_PAGEOBJECT box = FPDFPageObj_CreateNewRect(float(r.left()), float(r.top()), float(r.width()), float(r.height()));
                    FPDFPageObj_SetFillColor(box, fill.red(), fill.green(), fill.blue(), 255);
                    FPDFPath_SetDrawMode(box, FPDF_FILLMODE_WINDING, 0);
                    FPDFPage_InsertObject(page, box);
                }
            }
            FPDFPage_GenerateContent(page);
            core->closePage(pg);
        }
    }
    // PDFium may keep now-unreferenced objects (e.g. the old content stream) in
    // its output. Rewrite through qpdf, which only writes reachable objects, so
    // the redacted content is really gone from the file. The same words elsewhere in the
    // file (bookmarks, tags, comments, form values ...) go too.
    qpdftools::Result clean = qpdftools::scrubRemoved(doc.saveToBytes(), doc.password(), removed, flattened);
    if (clean.ok()) doc.reloadFromBytes(clean.data);
    for (auto it = marks.cbegin(); it != marks.cend(); ++it) doc.notifyPageChanged(it.key());
    if (result) *result = res;
    return clean.ok();
}

}  // namespace yeria
