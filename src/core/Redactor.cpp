#include "core/Redactor.h"

#include "core/PageEdit.h"
#include "core/PdfDocument.h"
#include "core/Pdfium.h"
#include "core/QpdfTools.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QHash>
#include <QImageWriter>
#include <QPainter>
#include <QSet>
#include <QTransform>

#include <fpdf_annot.h>
#include <fpdf_edit.h>
#include <fpdf_text.h>

#include <algorithm>
#include <cmath>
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

void maskImage(PageEdit& edit, FPDF_PAGE page, FPDF_PAGEOBJECT obj, const QTransform& toPage, const QVector<QRectF>& marks,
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
    edit.imageChanged(obj);
    FPDFBitmap_Destroy(out);
}

// The letters of each text on the page, in the order they are written along its line; `keep` is false for
// those under a mark. Texts whose letters do not match what is written in the file are left out.
QHash<FPDF_PAGEOBJECT, PageChange::Letters> lettersUnder(FPDF_PAGE page, const QVector<QRectF>& marks, const QVector<int>& written) {
    struct Letter {
        double along;
        QPointF at;
        bool keep;
        bool half;  // of a letter written with two code units
    };
    QHash<FPDF_PAGEOBJECT, QVector<Letter>> all;
    QHash<FPDF_PAGEOBJECT, int> index;
    for (int i = 0; i < FPDFPage_CountObjects(page); ++i) index.insert(FPDFPage_GetObject(page, i), i);
    FPDF_TEXTPAGE tp = FPDFText_LoadPage(page);
    for (int i = 0, n = tp ? FPDFText_CountChars(tp) : 0; i < n; ++i) {
        FPDF_PAGEOBJECT o = FPDFText_GetTextObject(tp, i);
        if (!o || !index.contains(o) || FPDFText_IsGenerated(tp, i) == 1) continue;
        double x = 0, y = 0;
        FS_RECTF b{};
        if (!FPDFText_GetCharOrigin(tp, i, &x, &y) || !FPDFText_GetLooseCharBox(tp, i, &b)) continue;
        const QRectF box = QRectF(QPointF(b.left, b.bottom), QPointF(b.right, b.top)).normalized();
        double under = 0;
        for (const QRectF& m : marks) {
            const QRectF c = box & m;
            // (a mark that only brushes the line above or below does not mean it)
            if (!c.isEmpty() && c.height() > 0.25 * box.height()) under = std::max(under, c.width());
        }
        const QTransform m = matrixOf(o);
        const double len = std::max(1e-9, std::hypot(m.m11(), m.m12()));
        const unsigned u = FPDFText_GetUnicode(tp, i);
        all[o] << Letter{(x * m.m11() + y * m.m12()) / len, QPointF(x, y), under <= 0.25 * box.width() || box.width() <= 0, u >= 0xD800 && u <= 0xDFFF};
    }
    if (tp) FPDFText_ClosePage(tp);
    QHash<FPDF_PAGEOBJECT, PageChange::Letters> out;
    for (auto it = all.begin(); it != all.end(); ++it) {
        QVector<Letter>& v = it.value();
        std::stable_sort(v.begin(), v.end(), [](const Letter& a, const Letter& b) { return a.along < b.along; });
        PageChange::Letters l;
        for (int i = 0; i < v.size(); ++i) {
            if (i > 0 && v[i].half && v[i - 1].half && std::abs(v[i].along - v[i - 1].along) < 0.01) {
                l.keep.last() = l.keep.last() && v[i].keep;
                v[i].half = false;
                continue;
            }
            l.keep << v[i].keep;
            l.at << v[i].at;
        }
        const int k = index.value(it.key());
        if (k < written.size() && written[k] == l.keep.size()) out.insert(it.key(), l);
    }
    return out;
}

void processObjects(PageEdit& edit, FPDF_PAGE page, FPDF_PAGEOBJECT form, const QTransform& parent, const QVector<QRectF>& marks,
                    const QColor& fill, RedactionResult& res, const QHash<FPDF_PAGEOBJECT, PageChange::Letters>& letters) {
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
            // only the letters under the marks, when they can be told apart
            if (const auto l = letters.constFind(o); !form && l != letters.cend()) {
                if (!l->keep.contains(false)) break;  // the mark only comes near it
                if (l->keep.contains(true)) {
                    edit.cut(o, *l);
                    ++res.removedText;
                    break;
                }
            }
            remove = true;
            ++res.removedText;
            break;
        case FPDF_PAGEOBJ_IMAGE:
            if (insideAny(b, marks)) {
                remove = true;
                ++res.removedImages;
            } else {
                QTransform m = matrixOf(o) * parent;
                maskImage(edit, page, o, m, marks, fill);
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
            if (!form) edit.remove(o);
            else if (FPDFFormObj_RemoveObject(form, o)) FPDFPageObj_Destroy(o);
        }
    }
}

// True when content inside a form XObject lies under a mark, or when a text
// object under a mark is much larger than the mark (removing the whole object
// would delete unrelated text). Such pages are redacted by rasterizing.
bool formUnderMarks(FPDF_PAGE page, const QVector<QRectF>& marks, const QHash<FPDF_PAGEOBJECT, PageChange::Letters>& letters) {
    const int n = FPDFPage_CountObjects(page);
    for (int i = 0; i < n; ++i) {
        FPDF_PAGEOBJECT o = FPDFPage_GetObject(page, i);
        if (!o || FPDFPageObj_GetType(o) != FPDF_PAGEOBJ_TEXT || letters.contains(o)) continue;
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

}  // namespace

// "1,200" is found as three pieces of different heights. Black boxes in those shapes still say that there was a digit, a
// comma and three digits: what stands together on a line gets one box, of one height.
static QVector<QRectF> oneBoxEach(QVector<QRectF> rects) {
    for (QRectF& r : rects) r = r.normalized();
    for (bool again = true; again;) {
        again = false;
        for (int i = 0; i < rects.size() && !again; ++i)
            for (int k = i + 1; k < rects.size() && !again; ++k) {
                const QRectF &a = rects[i], &b = rects[k];
                const double high = std::max(a.height(), b.height()), low = std::min(a.height(), b.height());
                const double shared = std::min(a.bottom(), b.bottom()) - std::max(a.top(), b.top());
                const double gap = std::max(a.left(), b.left()) - std::min(a.right(), b.right());
                // (a line of its own, or a drawing that was marked beside the words, is left as it is)
                if (shared < low * 0.4 || gap > high * 0.35 || high > 60) continue;
                rects[i] = a.united(b);
                rects.removeAt(k);
                again = true;
            }
    }
    return rects;
}

bool applyRedactions(PdfDocument& doc, const QMap<int, QVector<QRectF>>& marksIn, RedactMode mode, const QColor& fill,
                     RedactionResult* result) {
    QMap<int, QVector<QRectF>> marks;
    for (auto it = marksIn.cbegin(); it != marksIn.cend(); ++it) marks.insert(it.key(), oneBoxEach(it.value()));
    if (marks.isEmpty()) return false;
    RedactionResult res;
    QMap<int, QStringList> removed;
    QSet<int> flattened;
    doc.checkpoint(QCoreApplication::translate("Redactor", "Apply redactions"));
    {
        const QByteArray now = doc.saveToBytes();
        YERIA_PDFIUM_LOCK;
        for (auto it = marks.cbegin(); it != marks.cend(); ++it) {
            const int pg = it.key();
            if (it.value().isEmpty()) continue;
            PageEdit edit(doc, pg);
            edit.mustApply();
            // what is left on the page may carry a spelled-out copy of its text ("ActualText")
            edit.dropSpelledText();
            FPDF_PAGE page = edit.page();
            auto core = doc.core();
            if (!page) continue;
            PageGeom g = core->geom(pg);
            QVector<QRectF> pdfMarks;
            for (const QRectF& v : it.value()) pdfMarks << g.toPdf(v);

            removed.insert(pg, textUnder(page, pdfMarks));
            const auto letters = lettersUnder(page, pdfMarks, pagecontent::letterCounts(now, doc.password(), pg, page));

            if (mode == RedactMode::Rasterize || formUnderMarks(page, pdfMarks, letters)) {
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
                    edit.remove(o);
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
                processObjects(edit, page, nullptr, QTransform(), pdfMarks, fill, res, letters);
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
            edit.commit();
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
