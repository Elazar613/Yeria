#include "core/PreSend.h"

#include "core/Layout.h"
#include "core/PdfDocument.h"
#include "core/Pdfium.h"
#include "core/Proof.h"
#include "core/Signer.h"

#include <fpdf_annot.h>
#include <fpdf_edit.h>
#include <fpdf_text.h>

#include <QCoreApplication>
#include <QFile>
#include <QHash>
#include <QSet>
#include <QImage>
#include <QRegularExpression>

#include <algorithm>

namespace yeria::presend {

namespace {


QString shortened(const QString& s, int n = 60) {
    const QString t = s.simplified();
    return t.size() > n ? t.left(n - 3) + QStringLiteral("...") : t;
}

struct Cover {
    int index;   // among the page's objects; annotations are above all of them
    QRectF rect;  // view coordinates
    bool dark;
};

// Boxes that hide what is under them
QVector<Cover> covers(PdfDocument& doc, int page) {
    QVector<Cover> out;
    const QSizeF size = doc.pageSizeQuick(page);
    const double whole = size.width() * size.height();
    const auto annots = doc.annotations(page);
    YERIA_PDFIUM_LOCK;
    FPDF_PAGE p = doc.core()->page(page);
    if (!p) return out;
    const PageGeom g = doc.core()->geom(page);
    const int n = FPDFPage_CountObjects(p);
    for (int i = 0; i < n; ++i) {
        FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, i);
        if (FPDFPageObj_GetType(o) != FPDF_PAGEOBJ_PATH) continue;
        int fill = 0;
        FPDF_BOOL stroke = false;
        unsigned r = 0, gr = 0, b = 0, a = 0;
        if (!FPDFPath_GetDrawMode(o, &fill, &stroke) || fill == FPDF_FILLMODE_NONE || !FPDFPageObj_GetFillColor(o, &r, &gr, &b, &a) || a < 240) continue;
        // a rectangle: straight lines only, and few of them (a letter that was drawn is not one)
        const int parts = FPDFPath_CountSegments(o);
        if (parts < 4 || parts > 6) continue;
        bool straight = true;
        for (int k = 0; k < parts && straight; ++k) straight = FPDFPathSegment_GetType(FPDFPath_GetPathSegment(o, k)) != FPDF_SEGMENT_BEZIERTO;
        float l, bo, ri, t;
        if (!straight || !FPDFPageObj_GetBounds(o, &l, &bo, &ri, &t)) continue;
        const QRectF v = g.toView(QRectF(QPointF(l, bo), QPointF(ri, t))).normalized();
        if (v.height() < 4 || v.width() < 4 || v.width() * v.height() > whole * 0.5) continue;
        out << Cover{i, v, qGray(int(r), int(gr), int(b)) < 90};
    }
    for (const AnnotInfo& a : annots) {
        if (a.subtype != FPDF_ANNOT_SQUARE && a.subtype != FPDF_ANNOT_HIGHLIGHT) continue;
        FPDF_ANNOTATION f = FPDFPage_GetAnnot(p, a.index);
        if (!f) continue;
        unsigned r = 0, gr = 0, b = 0, al = 0;
        const bool square = a.subtype == FPDF_ANNOT_SQUARE;
        const bool filled = FPDFAnnot_GetColor(f, square ? FPDFANNOT_COLORTYPE_InteriorColor : FPDFANNOT_COLORTYPE_Color, &r, &gr, &b, &al) && al >= 240;
        FPDFPage_CloseAnnot(f);
        const bool dark = qGray(int(r), int(gr), int(b)) < 90;
        // (a yellow marker hides nothing; a black one does, for the eye)
        if (filled && (square ? a.rect.width() * a.rect.height() < whole * 0.5 : dark)) out << Cover{1000000, a.rect, dark};
    }
    return out;
}

void covered(PdfDocument& doc, int page, QVector<Finding>& out) {
    const QVector<Cover> boxes = covers(doc, page);
    if (boxes.isEmpty()) return;
    struct Letter {
        int index, box;
        QRectF rect;
    };
    QVector<Letter> letters;
    QSet<int> spaces;  // the ends of the words
    {
        YERIA_PDFIUM_LOCK;
        FPDF_PAGE p = doc.core()->page(page);
        FPDF_TEXTPAGE tp = doc.core()->textPage(page);
        if (!p || !tp) return;
        const PageGeom g = doc.core()->geom(page);
        QHash<FPDF_PAGEOBJECT, int> at;
        for (int i = 0, n = FPDFPage_CountObjects(p); i < n; ++i) at.insert(FPDFPage_GetObject(p, i), i);
        const auto hidden = layout::hiddenLetters(doc, page);
        for (int i = 0, n = FPDFText_CountChars(tp); i < n; ++i) {
            const unsigned c = FPDFText_GetUnicode(tp, i);
            double l, r, b, t;
            if (c <= ' ' || c == 0xA0) spaces.insert(i);
            if (c <= ' ' || hidden(i) || !FPDFText_GetCharBox(tp, i, &l, &r, &b, &t)) continue;
            FPDF_PAGEOBJECT o = FPDFText_GetTextObject(tp, i);
            if (!o || FPDFTextObj_GetTextRenderMode(o) == FPDF_TEXTRENDERMODE_INVISIBLE) continue;  // (the hidden words of a scan)
            const int mine = at.value(o, -1);
            if (mine < 0) continue;
            const QRectF v = g.toView(QRectF(QPointF(l, b), QPointF(r, t))).normalized();
            for (int k = 0; k < boxes.size(); ++k) {
                const Cover& box = boxes[k];
                if (box.index < mine || !box.rect.contains(v.center()) || box.rect.height() < v.height() * 0.6) continue;
                letters << Letter{i, k, v};
                break;
            }
        }
        spaces.insert(-1);
        spaces.insert(FPDFText_CountChars(tp));
    }
    if (letters.isEmpty()) return;
    // are they hidden in truth? (what is seen through the box, or over it, is no secret)
    const double scale = 2;
    const QImage seenPage = doc.render(page, scale, true).convertToFormat(QImage::Format_RGB32);
    QSet<int> gone;
    for (const Letter& l : std::as_const(letters)) {
        const QRect r = QRectF(l.rect.topLeft() * scale, l.rect.size() * scale).toAlignedRect().intersected(seenPage.rect());
        int lo = 255, hi = 0;
        for (int y = r.top(); y <= r.bottom(); ++y)
            for (int x = r.left(); x <= r.right(); ++x) {
                const int v = qGray(seenPage.pixel(x, y));
                lo = std::min(lo, v), hi = std::max(hi, v);
            }
        if (hi - lo < 24) gone.insert(l.index);
    }
    // whole words only: a corner of a picture over the end of a word hides nothing on purpose
    QHash<int, QVector<QRectF>> under;
    QHash<int, QPair<int, int>> range;  // of the letters under each box
    for (const Letter& l : std::as_const(letters)) {
        if (!gone.contains(l.index)) continue;
        bool whole = true;
        for (int step : {-1, 1})
            for (int i = l.index; whole && !spaces.contains(i); i += step) whole = gone.contains(i);
        if (!whole) continue;
        if (!under.contains(l.box)) range[l.box] = {l.index, l.index};
        range[l.box].second = l.index;
        under[l.box] << l.rect;
    }
    if (under.isEmpty()) return;
    Finding f;
    f.what = What::Covered;
    f.serious = true;
    f.page = page;
    f.pages = {page};
    QStringList seen;
    int count = 0;
    QList<int> keys = under.keys();
    std::sort(keys.begin(), keys.end());
    for (int k : std::as_const(keys)) {
        count += int(under[k].size());
        f.marks[page] << boxes[k].rect;
        if (f.rect.isNull()) f.rect = boxes[k].rect;
        const QString t = doc.readableRange(page, range[k].first, range[k].second - range[k].first + 1).simplified();
        if (!t.isEmpty()) seen << t;
    }
    if (count < 2) return;
    f.text = QCoreApplication::translate("PreSend", "On page %1 there are words under a box, and anyone can copy them: \"%2\"").arg(page + 1).arg(shortened(seen.join(QStringLiteral(" / "))));
    out << f;
}

void unapplied(PdfDocument& doc, int page, QVector<Finding>& out) {
    QVector<QRectF> marks;
    for (const AnnotInfo& a : doc.annotations(page))
        if (a.subtype == FPDF_ANNOT_REDACT) marks << a.rect;
    if (marks.isEmpty()) return;
    Finding f;
    f.what = What::Unapplied;
    f.serious = true;
    f.page = page;
    f.pages = {page};
    f.rect = marks.first();
    f.marks[page] = marks;
    f.text = QCoreApplication::translate("PreSend", "Page %1 has places that were marked to be blacked out, and it was not done").arg(page + 1);
    out << f;
}

}  // namespace

QVector<Finding> leaks(PdfDocument& doc) {
    QVector<Finding> out;
    const int n = doc.pageCount();
    for (int p = 0; p < n; ++p) {
        covered(doc, p, out);
        unapplied(doc, p, out);
        if (n > 32) {
            YERIA_PDFIUM_LOCK;
            doc.core()->closePage(p);
        }
    }
    return out;
}

QVector<Finding> check(PdfDocument& doc, qint64 size) {
    QVector<Finding> out = leaks(doc);
    const int n = doc.pageCount();

    if (doc.signatureCount() > 0) {
        // (as it is in the file: writing it again would add to it)
        QFile file(doc.filePath());
        const QByteArray bytes = !doc.isModified() && !doc.filePath().isEmpty() && file.open(QIODevice::ReadOnly) ? file.readAll() : doc.saveToBytes();
        const auto all = verifySignatures(bytes, doc.password());
        for (const SignatureStatus& s : all)
            if (!s.integrityOk) {
                Finding f;
                f.what = What::Signature;
                f.serious = true;
                f.page = s.page;
                f.rect = s.rect;
                f.text = QCoreApplication::translate("PreSend", "The signature of %1 is not valid: the document was changed").arg(s.signerName.isEmpty() ? s.fieldName : s.signerName);
                out << f;
            }
        if (!all.isEmpty() && std::none_of(all.begin(), all.end(), [](const SignatureStatus& s) { return s.coversWholeDocument; })) {
            Finding f;
            f.what = What::Signature;
            f.serious = true;
            f.page = all.last().page;
            f.text = QCoreApplication::translate("PreSend", "Something was added to the document after it was signed");
            out << f;
        }
    }

    // comments, for the office only?
    int comments = 0;
    Finding notes;
    notes.what = What::Comments;
    QStringList first;
    for (int p = 0; p < n; ++p)
        for (const auto& c : proof::comments(doc, p)) {
            if (!c.layer.isEmpty() || c.subtype == FPDF_ANNOT_REDACT) continue;  // (a text box or a shape is a part of the page)
            if (comments++ == 0) notes.page = p, notes.rect = c.rect;
            if (!notes.pages.contains(p)) notes.pages << p;
            if (first.size() < 1 && !c.text.trimmed().isEmpty()) first << shortened(c.text, 40);
        }
    if (comments > 0) {
        notes.text = comments == 1 ? QCoreApplication::translate("PreSend", "There is a comment on the pages") : QCoreApplication::translate("PreSend", "There are %1 comments on the pages").arg(comments);
        if (!first.isEmpty()) notes.text += QStringLiteral(": \"") + first.first() + '"';
        out << notes;
    }

    // a form that was begun and not finished (an empty form is a form to fill in)
    int filled = 0;
    QStringList empty;
    Finding form;
    form.what = What::EmptyFields;
    for (const FormFieldInfo& f : doc.formFields()) {
        if (f.type != FPDF_FORMFIELD_TEXTFIELD && f.type != FPDF_FORMFIELD_COMBOBOX) continue;
        if (!f.value.trimmed().isEmpty()) ++filled;
        else {
            if (empty.isEmpty()) form.page = f.page, form.rect = f.rect;
            empty << (f.label.isEmpty() ? f.name : f.label);
        }
    }
    if (filled > 0 && !empty.isEmpty()) {
        form.text = empty.size() == 1 ? QCoreApplication::translate("PreSend", "One field was not filled in: %1").arg(shortened(empty.first())) : QCoreApplication::translate("PreSend", "%1 fields were not filled in: %2").arg(empty.size()).arg(shortened(empty.join(QStringLiteral(", ")), 90));
        out << form;
    }

    // draft
    static const QRegularExpression draft(QStringLiteral("(?<![\\p{L}])(?:טיוטה|טיוטא|DRAFT|Draft|ЧЕРНОВИК)(?![\\p{L}])"));
    for (int p = 0; p < std::min(n, 40); ++p) {
        const QString t = doc.pageText(p);
        if (!draft.match(t).hasMatch() && !t.contains(QStringLiteral("הטויט"))) continue;
        Finding f;
        f.what = What::Draft;
        f.page = p;
        if (const auto hits = doc.search(QStringLiteral("טיוטה"), false, false, p); !hits.isEmpty() && !hits.first().rects.isEmpty()) f.rect = hits.first().rects.first();
        f.text = QCoreApplication::translate("PreSend", "The word \"draft\" is written on page %1").arg(p + 1);
        out << f;
        break;
    }

    // pages with nothing on them, and scans
    QList<int> blank, pictures;
    for (int p = 0; p < n; ++p) {
        const bool text = !doc.pageText(p).trimmed().isEmpty();
        if (text) continue;
        const auto objects = doc.pageObjects(p);
        if (objects.isEmpty() && doc.annotations(p).isEmpty()) blank << p;
        else if (std::any_of(objects.begin(), objects.end(), [&](const PageObjectInfo& o) { const QSizeF z = doc.pageSizeQuick(p); return o.type == FPDF_PAGEOBJ_IMAGE && o.rect.width() * o.rect.height() > z.width() * z.height() * 0.4; })) pictures << p;
    }
    auto list = [](const QList<int>& pages) {
        QStringList s;
        for (int p : pages.mid(0, 8)) s << QString::number(p + 1);
        return s.join(QStringLiteral(", ")) + (pages.size() > 8 ? QStringLiteral("...") : QString());
    };
    if (!blank.isEmpty() && blank.size() < n) {
        Finding f;
        f.what = What::BlankPages;
        f.page = blank.first();
        f.pages = blank;
        f.text = blank.size() == 1 ? QCoreApplication::translate("PreSend", "Page %1 is empty").arg(blank.first() + 1) : QCoreApplication::translate("PreSend", "Empty pages: %1").arg(list(blank));
        out << f;
    }
    if (!pictures.isEmpty()) {
        Finding f;
        f.what = What::NoText;
        f.page = pictures.first();
        f.pages = pictures;
        f.text = QCoreApplication::translate("PreSend", "Scanned pages, whose words cannot be searched or read out: %1").arg(list(pictures));
        out << f;
    }

    // what goes along inside the file
    const auto files = doc.attachments();
    if (!files.isEmpty()) {
        Finding f;
        f.what = What::Files;
        QStringList names;
        bool written = false;
        for (const auto& a : files) {
            if (a.name.startsWith(QLatin1String("yeria-document")) || a.name.startsWith(QLatin1String("yeria-picture-"))) written = true;
            else names << a.name;
        }
        if (!names.isEmpty()) f.text = QCoreApplication::translate("PreSend", "There are files inside the PDF: %1").arg(shortened(names.join(QStringLiteral(", ")), 90));
        else if (written) f.text = QCoreApplication::translate("PreSend", "The text that the document was written from is inside it, so that whoever gets it can go on writing it");
        if (!f.text.isEmpty()) out << f;
    }
    const QString writer = doc.metadata(QStringLiteral("Author")).simplified();
    if (!writer.isEmpty()) {
        Finding f;
        f.what = What::Writer;
        f.text = QCoreApplication::translate("PreSend", "The details of the file give a name: %1").arg(shortened(writer));
        out << f;
    }
    if (size > 20LL * 1024 * 1024) {
        Finding f;
        f.what = What::Large;
        f.text = QCoreApplication::translate("PreSend", "The file is %1 MB. Many mail boxes do not take more than 20").arg(double(size) / 1024 / 1024, 0, 'f', 1);
        out << f;
    }
    std::stable_sort(out.begin(), out.end(), [](const Finding& a, const Finding& b) { return a.serious && !b.serious; });
    return out;
}

}  // namespace yeria::presend
