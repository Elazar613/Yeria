#include "core/Proof.h"

#include "core/Layout.h"
#include "core/PageEdit.h"
#include "core/PdfDocument.h"
#include "core/Pdfium.h"

#include <qpdf/Buffer.hh>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <qpdf/QPDFWriter.hh>

#include <QCoreApplication>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QTimeZone>
#include <QUuid>

#include <algorithm>
#include <cmath>
#include <functional>

#include <fpdf_annot.h>

namespace yeria::proof {

namespace {

using H = QPDFObjectHandle;

QString tr(const char* s) { return QCoreApplication::translate("Proof", s); }

QByteArray num(double v) {
    QByteArray s = QByteArray::number(v, 'f', 3);
    while (s.endsWith('0')) s.chop(1);
    if (s.endsWith('.')) s.chop(1);
    return s == "-0" ? QByteArray("0") : s;
}

H real(double v) { return H::newReal(num(v).toStdString()); }
H text(const QString& s) { return H::newUnicodeString(s.toUtf8().toStdString()); }

QString pdfNow() {
    const QDateTime now = QDateTime::currentDateTime();
    const int off = now.offsetFromUtc() / 60, a = std::abs(off);
    return QStringLiteral("D:%1%2%3'%4'")
        .arg(now.toString(QStringLiteral("yyyyMMddHHmmss")), off >= 0 ? QStringLiteral("+") : QStringLiteral("-"))
        .arg(a / 60, 2, 10, QLatin1Char('0'))
        .arg(a % 60, 2, 10, QLatin1Char('0'));
}

// lines end in a file with \r, or as each program likes
QString lines(QString s) { return s.replace(QLatin1String("\r\n"), QLatin1String("\n")).replace(QLatin1Char('\r'), QLatin1Char('\n')); }

// The document's bytes with some annotations of one page changed. What is not touched stays as it is.
class Edit {
public:
    Edit(const QByteArray& file, const QByteArray& password, int page) : m_file(file) {
        m_pdf.setSuppressWarnings(true);
        m_pdf.processMemoryFile("document", file.constData(), size_t(file.size()), password.isEmpty() ? nullptr : password.constData());
        const auto pages = QPDFPageDocumentHelper(m_pdf).getAllPages();
        if (page < 0 || page >= int(pages.size())) throw std::runtime_error("no such page");
        m_page = pages[size_t(page)].getObjectHandle();
        m_annots = m_page.getKey("/Annots");
        if (!m_annots.isArray()) {
            m_annots = H::newArray();
            m_page.replaceKey("/Annots", m_annots);
            changed(m_page);
        }
    }

    QPDF& pdf() { return m_pdf; }
    H page() const { return m_page; }
    int count() const { return m_annots.getArrayNItems(); }
    H at(int i) const { return i >= 0 && i < count() ? m_annots.getArrayItem(i) : H::newNull(); }

    // a dictionary that is written inside another one gets a number of its own, so that it can be pointed to
    H own(int i) {
        H a = at(i);
        if (!a.isIndirect() && a.isDictionary()) {
            a = m_pdf.makeIndirectObject(a);
            m_annots.setArrayItem(i, a);
            listChanged();
            changed(a);
        }
        return a;
    }
    void changed(H o) { m_dirty[o.getObjectID()] = o; }
    int append(H a) {
        const H o = m_pdf.makeIndirectObject(a);
        m_annots.appendItem(o);
        listChanged();
        changed(o);
        return count() - 1;
    }
    H stream(const QByteArray& data, H dict) {
        H s = m_pdf.newStream(data.toStdString());
        for (const auto& k : dict.getKeys()) s.getDict().replaceKey(k, dict.getKey(k));
        changed(s);
        return s;
    }
    void erase(const QSet<int>& which) {
        H list = H::newArray();
        for (int i = 0; i < count(); ++i) {
            const H a = m_annots.getArrayItem(i);
            if (!which.contains(i)) list.appendItem(a);
            else if (a.isIndirect()) {  // the text of a deleted comment does not stay in the file
                m_dirty.erase(a.getObjectID());
                m_gone.insert(a.getObjectID());
            }
        }
        m_annots = list;
        m_page.replaceKey("/Annots", m_annots);
        changed(m_page);
    }

    QByteArray write() {
        if (m_pdf.isEncrypted()) {  // (what is appended would have to be encrypted: written as a whole)
            QPDFWriter w(m_pdf);
            w.setOutputMemory();
            w.write();
            auto buf = w.getBufferSharedPointer();
            return QByteArray(reinterpret_cast<const char*>(buf->getBuffer()), qsizetype(buf->getSize()));
        }
        std::map<int, QByteArray> out;
        for (int id : std::as_const(m_gone)) out[id] = "null";
        for (auto& [id, o] : m_dirty) {
            if (!o.isStream()) {
                out[id] = QByteArray::fromStdString(o.unparseResolved());
                continue;
            }
            auto data = o.getRawStreamData();
            H d = o.getDict().shallowCopy();
            d.replaceKey("/Length", H::newInteger(static_cast<long long>(data->getSize())));
            out[id] = QByteArray::fromStdString(d.unparse()) + "\nstream\n" +
                      QByteArray(reinterpret_cast<const char*>(data->getBuffer()), qsizetype(data->getSize())) + "\nendstream";
        }
        return pagecontent::append(m_file, m_pdf, out);
    }

private:
    void listChanged() {
        if (m_annots.isIndirect()) changed(m_annots);
        else changed(m_page);
    }
    QByteArray m_file;
    QPDF m_pdf;
    H m_page, m_annots;
    std::map<int, H> m_dirty;
    QSet<int> m_gone;
};

bool change(PdfDocument& doc, int page, const QString& label, const std::function<bool(Edit&)>& fn) {
    const QByteArray before = doc.checkpointBytes(label);
    if (before.isEmpty()) return false;
    QByteArray after;
    try {
        Edit e(before, doc.password(), page);
        if (fn(e)) after = e.write();
    } catch (const std::exception& x) {
        qWarning("proof: %s", x.what());
        after.clear();
    }
    if (after.isEmpty() || !doc.replaceBytes(after)) return false;
    doc.notifyPageChanged(page);
    if (!doc.isEncrypted()) doc.bytesAre(after);
    return true;
}

// ------------------------------------------------------------------ what a mark looks like
struct Look {
    const PageGeom g;
    QByteArray ops;
    QRectF box;  // PDF coordinates

    QByteArray at(QPointF view) {
        const QPointF p = g.toPdf(view);
        box = box.isNull() ? QRectF(p, QSizeF(1e-6, 1e-6)) : box.united(QRectF(p, QSizeF(1e-6, 1e-6)));
        return num(p.x()) + ' ' + num(p.y());
    }
    static QByteArray rgb(const QColor& c) { return num(c.redF()) + ' ' + num(c.greenF()) + ' ' + num(c.blueF()); }
};

H colorArray(const QColor& c) { return H::newArray({real(c.redF()), real(c.greenF()), real(c.blueF())}); }
H rectArray(const QRectF& r) { return H::newArray({real(r.left()), real(r.top()), real(r.right()), real(r.bottom())}); }

H appearance(Edit& e, const Look& l, bool multiply) {
    H d = H::parse("<< /Type /XObject /Subtype /Form /FormType 1 >>");
    d.replaceKey("/BBox", rectArray(l.box));
    H res = H::newDictionary();
    if (multiply) res.replaceKey("/ExtGState", H::parse("<< /G0 << /Type /ExtGState /BM /Multiply >> >>"));
    d.replaceKey("/Resources", res);
    if (multiply) d.replaceKey("/Group", H::parse("<< /S /Transparency >>"));
    H ap = H::newDictionary();
    ap.replaceKey("/N", e.stream((multiply ? QByteArray("/G0 gs\n") : QByteArray()) + l.ops, d));
    return ap;
}

void drawHighlight(Look& l, const QVector<QRectF>& rects, const QColor& c) {
    l.ops += Look::rgb(c) + " rg\n";
    for (const QRectF& r : rects)
        l.ops += l.at(r.topLeft()) + " m " + l.at(r.topRight()) + " l " + l.at(r.bottomRight()) + " l " + l.at(r.bottomLeft()) + " l h f\n";
}

// a line along every rectangle, at `where` of its height
void drawLine(Look& l, const QVector<QRectF>& rects, const QColor& c, double where) {
    l.ops += Look::rgb(c) + " rg\n";
    for (const QRectF& r : rects) {
        const double w = std::clamp(r.height() / 9, 0.7, 5.0), y = r.top() + r.height() * where;
        const QRectF line(r.left(), y - w / 2, r.width(), w);
        l.ops += l.at(line.topLeft()) + " m " + l.at(line.topRight()) + " l " + l.at(line.bottomRight()) + " l " + l.at(line.bottomLeft()) + " l h f\n";
    }
}

double caretHeight(double lineHeight) { return std::clamp(lineHeight * 0.85, 5.5, 40.0); }

// a small wedge under the line, its tip between the two letters
void drawCaret(Look& l, QPointF mid, double lineHeight, const QColor& c) {
    const double h = caretHeight(lineHeight), w = h * 0.45;
    const QPointF tip(mid.x(), mid.y() + lineHeight * 0.5 - h * 0.45);
    const double base = tip.y() + h;
    l.ops += Look::rgb(c) + " rg\n" + l.at({tip.x() - w, base}) + " m " + l.at({tip.x() - w * 0.3, base}) + ' ' + l.at({tip.x(), tip.y() + h * 0.55}) + ' ' + l.at(tip) + " c " +
             l.at({tip.x(), tip.y() + h * 0.55}) + ' ' + l.at({tip.x() + w * 0.3, base}) + ' ' + l.at({tip.x() + w, base}) + " c h f\n";
}

// a speech bubble (its own corner is the point that was clicked)
void drawNote(Look& l, QPointF at, const QColor& c) {
    const double x = at.x(), y = at.y();
    auto P = [&](double px, double py) { return l.at({x + px, y + py}); };
    P(0, 0);
    P(20, 20);
    l.ops += Look::rgb(c) + " rg " + Look::rgb(c.darker(230)) + " RG 1 w 1 j\n" + P(3, 1) + " m " + P(17, 1) + " l " + P(18.3, 1) + ' ' + P(19, 1.7) + ' ' + P(19, 3) + " c " +
             P(19, 13) + " l " + P(19, 14.3) + ' ' + P(18.3, 15) + ' ' + P(17, 15) + " c " + P(10, 15) + " l " + P(5, 19) + " l " + P(5, 15) + " l " + P(3, 15) + " l " +
             P(1.7, 15) + ' ' + P(1, 14.3) + ' ' + P(1, 13) + " c " + P(1, 3) + " l " + P(1, 1.7) + ' ' + P(1.7, 1) + ' ' + P(3, 1) + " c h B\n";
    for (double line : {5.0, 8.0, 11.0}) l.ops += P(4.5, line) + " m " + P(15.5, line) + " l S\n";
}

H quads(const PageGeom& g, const QVector<QRectF>& rects) {
    H q = H::newArray();
    for (const QRectF& r : rects)  // the order that all programs expect: both upper corners, then both lower ones
        for (const QPointF& v : {r.topLeft(), r.topRight(), r.bottomLeft(), r.bottomRight()}) {
            const QPointF p = g.toPdf(v);
            q.appendItem(real(p.x()));
            q.appendItem(real(p.y()));
        }
    return q;
}

H fresh(Edit& e, const PdfDocument& doc, const char* subtype, const char* subject, const QColor& c) {
    H a = H::newDictionary();
    a.replaceKey("/Type", H::newName("/Annot"));
    a.replaceKey("/Subtype", H::newName(subtype));
    a.replaceKey("/P", e.page());
    a.replaceKey("/F", H::newInteger(4));
    a.replaceKey("/C", colorArray(c));
    a.replaceKey("/CA", H::newInteger(1));
    a.replaceKey("/NM", H::newString(QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString()));
    const std::string now = pdfNow().toStdString();
    a.replaceKey("/CreationDate", H::newString(now));
    a.replaceKey("/M", H::newString(now));
    a.replaceKey("/Subj", H::newString(subject));
    if (!doc.author().isEmpty()) a.replaceKey("/T", text(doc.author()));
    return a;
}

void putText(H a, QString plain, const QString& rich) {
    a.replaceKey("/Contents", text(plain.replace(QLatin1Char('\n'), QLatin1Char('\r'))));  // (a new line as Acrobat writes it)
    // the formatted text says the same as the plain one, or there is none: other programs show it first
    if (rich.isEmpty()) a.removeKey("/RC");
    else a.replaceKey("/RC", text(rich));
}

QString richText(FPDF_ANNOTATION a, const char* key) {
    return readWideString([&](unsigned short* b, unsigned long n) { return FPDFAnnot_GetStringValue(a, key, b, n); });
}

bool pointsTo(H a, const char* key, H target) {
    const H k = a.isDictionary() ? a.getKey(key) : H::newNull();
    return k.isIndirect() && target.isIndirect() && k.getObjectID() == target.getObjectID();
}

// Everything that goes with the annotation: its group, the replies to them, and their pop-up windows
QSet<int> family(Edit& e, int index) {
    QSet<int> all{index};
    // from a part of a group to its head
    const H first = e.at(index);
    if (first.isDictionary() && first.getKey("/IRT").isIndirect() && first.getKey("/RT").isNameAndEquals("/Group"))
        for (int i = 0; i < e.count(); ++i)
            if (pointsTo(first, "/IRT", e.at(i))) all.insert(i);
    for (bool more = true; more;) {
        more = false;
        for (int i = 0; i < e.count(); ++i) {
            if (all.contains(i)) continue;
            const QSet<int> now = all;
            for (int k : now)
                if (pointsTo(e.at(i), "/IRT", e.at(k)) || pointsTo(e.at(i), "/Parent", e.at(k)) || pointsTo(e.at(k), "/Popup", e.at(i))) {
                    all.insert(i);
                    more = true;
                    break;
                }
        }
    }
    return all;
}

}  // namespace

QColor standardColor(Kind k) {
    switch (k) {
    case Kind::Strike: return QColor(229, 34, 55);
    case Kind::Replace:
    case Kind::Insert: return QColor(20, 90, 235);
    case Kind::Underline: return QColor(40, 150, 60);
    default: return QColor(255, 209, 0);
    }
}

QDateTime parseDate(const QString& s) {
    static const QRegularExpression re(QStringLiteral("^(?:D:)?(\\d{4})(\\d\\d)?(\\d\\d)?(\\d\\d)?(\\d\\d)?(\\d\\d)?(?:([+\\-Z])(\\d\\d)?'?(\\d\\d)?)?"));
    const auto m = re.match(s.trimmed());
    if (!m.hasMatch()) return {};
    auto part = [&](int i, int other) { return m.captured(i).isEmpty() ? other : m.captured(i).toInt(); };
    const QDate d(part(1, 0), part(2, 1), part(3, 1));
    const QTime t(part(4, 0), part(5, 0), std::min(59, part(6, 0)));
    if (!d.isValid() || !t.isValid()) return {};
    if (m.captured(7).isEmpty()) return QDateTime(d, t);
    const int off = (part(8, 0) * 60 + part(9, 0)) * 60 * (m.captured(7) == QLatin1String("-") ? -1 : 1);
    return QDateTime(d, t, QTimeZone::fromSecondsAheadOfUtc(off)).toLocalTime();
}

// ------------------------------------------------------------------ reading
QVector<Comment> comments(PdfDocument& doc, int page) {
    QVector<Comment> out;
    const QVector<AnnotInfo> list = doc.annotations(page);
    const bool any = std::any_of(list.begin(), list.end(), [](const AnnotInfo& a) {
        return a.subtype != FPDF_ANNOT_LINK && a.subtype != FPDF_ANNOT_POPUP && a.subtype != FPDF_ANNOT_WIDGET;
    });
    if (!any) return out;

    struct Raw {
        QVector<QRectF> rects;
        int parent = -1;
    };
    QHash<int, Raw> raws;
    QHash<int, int> at;  // annotation -> its place in `out`
    {
        YERIA_PDFIUM_LOCK;
        FPDF_PAGE p = doc.core()->page(page);
        if (!p) return out;
        const PageGeom g = doc.pageGeom(page);
        for (const AnnotInfo& a : list) {
            if (a.subtype == FPDF_ANNOT_LINK || a.subtype == FPDF_ANNOT_POPUP || a.subtype == FPDF_ANNOT_WIDGET) continue;
            FPDF_ANNOTATION f = FPDFPage_GetAnnot(p, a.index);
            if (!f) continue;
            Raw r;
            r.parent = a.replyTo;
            for (size_t i = 0; i < FPDFAnnot_CountAttachmentPoints(f); ++i) {
                FS_QUADPOINTSF q;
                if (!FPDFAnnot_GetAttachmentPoints(f, i, &q)) continue;
                const double x0 = std::min({q.x1, q.x2, q.x3, q.x4}), x1 = std::max({q.x1, q.x2, q.x3, q.x4});
                const double y0 = std::min({q.y1, q.y2, q.y3, q.y4}), y1 = std::max({q.y1, q.y2, q.y3, q.y4});
                r.rects << g.toView(QRectF(QPointF(x0, y0), QPointF(x1, y1))).normalized();
            }
            raws.insert(a.index, r);
            if (r.parent >= 0) {
                FPDFPage_CloseAnnot(f);
                continue;
            }
            Comment c;
            c.page = page;
            c.index = a.index;
            c.subtype = a.subtype;
            c.rect = a.rect;
            c.id = a.name;
            c.author = a.author;
            c.text = lines(a.contents);
            c.when = parseDate(a.modified.isEmpty() ? a.created : a.modified);
            c.color = a.color;
            c.layer = a.layer;
            c.rich = richText(f, "RC");
            c.kind = a.subtype == FPDF_ANNOT_HIGHLIGHT ? (a.contents.isEmpty() ? Kind::Highlight : Kind::CommentOn)
                     : a.subtype == FPDF_ANNOT_UNDERLINE || a.subtype == FPDF_ANNOT_SQUIGGLY ? Kind::Underline
                     : a.subtype == FPDF_ANNOT_STRIKEOUT                                     ? Kind::Strike
                     : a.subtype == FPDF_ANNOT_CARET                                         ? Kind::Insert
                     : a.subtype == FPDF_ANNOT_TEXT                                          ? Kind::Note
                                                                                             : Kind::Other;
            FPDFPage_CloseAnnot(f);
            at.insert(a.index, int(out.size()));
            out << c;
        }
    }
    // replies, ticks and the parts of a replacement go to the comment they belong to
    auto headOf = [&](int i) {
        for (int guard = 0; guard < 50 && raws.contains(i) && raws[i].parent >= 0; ++guard) i = raws[i].parent;
        return i;
    };
    for (const AnnotInfo& a : list) {
        if (!raws.contains(a.index) || raws[a.index].parent < 0) continue;
        const int k = at.value(headOf(a.index), -1);
        if (k < 0) continue;
        Comment& c = out[k];
        if (!a.stateModel.isEmpty()) {  // the last one counts
            if (a.stateModel == QLatin1String("Marked")) c.done = a.state == QLatin1String("Marked");
            else if (a.state == QLatin1String("Completed") || a.state == QLatin1String("Accepted")) c.done = true;
            continue;
        }
        const bool pair = (a.subtype == FPDF_ANNOT_STRIKEOUT && c.subtype == FPDF_ANNOT_CARET) || (a.subtype == FPDF_ANNOT_CARET && c.subtype == FPDF_ANNOT_STRIKEOUT);
        if (pair || a.group) {
            c.parts << a.index;
            c.rect = c.rect.united(a.rect);
            if (pair) c.kind = Kind::Replace;
            if (raws[c.index].rects.isEmpty()) raws[c.index].rects = raws[a.index].rects;
            if (c.text.isEmpty() && !a.contents.isEmpty()) {  // the text is with the other half
                c.text = lines(a.contents);
                c.parts.removeLast();
                c.parts << c.index;
                std::swap(raws[c.index].rects, raws[a.index].rects);
                if (raws[a.index].rects.isEmpty()) raws[a.index].rects = raws[c.index].rects;
                at.insert(a.index, k);
                c.index = a.index;
            }
            continue;
        }
        Comment::Reply r;
        r.index = a.index;
        r.author = a.author;
        r.text = lines(a.contents);
        r.when = parseDate(a.modified);
        c.replies << r;
    }

    // the text of the page under each, and its place in it
    const QVector<layout::Line> lines = layout::pageLines(doc, page);
    if (qEnvironmentVariableIsSet("YERIA_DEBUG_PROOF"))
        for (const auto& l : lines)
            for (const auto& w : l.words) fprintf(stderr, "[%s] %.1f %.1f %.1f %.1f\n", w.text.toUtf8().constData(), w.rect.left(), w.rect.top(), w.rect.right(), w.rect.bottom());
    for (Comment& c : out) {
        const QVector<QRectF> marked = raws[c.index].rects;
        const bool caret = c.subtype == FPDF_ANNOT_CARET && marked.isEmpty();
        if (caret) {
            // the line whose foot is nearest to the caret's tip
            const QPointF tip(c.rect.center().x(), c.rect.top() + c.rect.height() * 0.3);
            int best = -1;
            double nearest = 1e9;
            for (int i = 0; i < lines.size(); ++i) {
                const QRectF& r = lines[i].rect;
                const double dx = std::max({0.0, r.left() - tip.x(), tip.x() - r.right()});
                const double dy = std::abs(r.bottom() - tip.y());
                if (dy > r.height() * 1.2 || dx > r.height() * 2) continue;
                if (dx * 2 + dy < nearest) nearest = dx * 2 + dy, best = i;
            }
            if (best >= 0) {
                const layout::Line& l = lines[best];
                int k = 0;
                for (const layout::WordBox& w : l.words)  // the words before it, in reading order
                    if (l.rtl ? w.rect.center().x() > tip.x() : w.rect.center().x() < tip.x()) ++k;
                for (int w = std::max(0, k - 1); w <= k && w < l.words.size(); ++w) {
                    const QRectF r = l.words[w].rect;
                    const double edge = std::min(r.width() * 0.25, r.height() * 0.12);
                    if (tip.x() < r.left() + edge || tip.x() > r.right() - edge) continue;
                    const QRectF left(r.left(), r.top(), tip.x() - r.left(), r.height()), right(tip.x(), r.top(), r.right() - tip.x(), r.height());
                    c.before = doc.textInRects(page, {l.rtl ? right : left}, r);
                    c.after = doc.textInRects(page, {l.rtl ? left : right}, r);
                    c.insideWord = !c.before.isEmpty() && !c.after.isEmpty();
                    k = w;
                    break;
                }
                c.start = l.rect;
                c.order = best + (k + (c.insideWord ? 0.5 : 0.0)) / (l.words.size() + 1.0);
                if (c.insideWord) continue;
                if (k > 0) c.before = l.words[k - 1].text;
                if (k < l.words.size()) c.after = l.words[k].text;
                continue;
            }
        }
        const QVector<QRectF> areas = marked.isEmpty() ? QVector<QRectF>{c.rect} : marked;
        QStringList words;
        double first = -1;
        for (int i = 0; i < lines.size(); ++i)
            for (int k = 0; k < lines[i].words.size(); ++k) {
                const layout::WordBox& w = lines[i].words[k];
                double covered = 0;
                for (const QRectF& m : areas) {
                    const QRectF x = m & w.rect;
                    if (!x.isEmpty() && x.height() > 0.4 * std::min(m.height(), w.rect.height())) covered += x.width();
                }
                if (covered < 0.12 * w.rect.width()) continue;
                if (first < 0) {
                    first = i + double(k) / (lines[i].words.size() + 1.0);
                    c.start = areas.first();
                }
                if (marked.isEmpty()) continue;
                // of a word that is marked in part, only the marked letters
                words << (covered > 0.8 * w.rect.width() ? w.text : doc.textInRects(page, marked, w.rect));
            }
        c.marked = words.join(QLatin1Char(' ')).simplified();
        if (first < 0) {  // beside the text: after the last line that begins above it, on its side of the page
            c.start = areas.first();
            for (int i = 0; i < lines.size(); ++i)
                if (lines[i].rect.center().y() <= c.start.center().y()) first = std::max(first, i + 0.95);
        }
        c.order = first;
    }
    std::stable_sort(out.begin(), out.end(), [](const Comment& a, const Comment& b) { return a.order < b.order; });
    return out;
}

// ------------------------------------------------------------------ writing
int add(PdfDocument& doc, const Mark& m) {
    const PageGeom g = doc.pageGeom(m.page);
    const QColor c = m.color.isValid() ? m.color : standardColor(m.kind);
    int index = -1;
    static const char* labels[] = {QT_TRANSLATE_NOOP("Proof", "Highlight"),    QT_TRANSLATE_NOOP("Proof", "Underline"),   QT_TRANSLATE_NOOP("Proof", "Delete text"),
                                   QT_TRANSLATE_NOOP("Proof", "Replace text"), QT_TRANSLATE_NOOP("Proof", "Insert text"), QT_TRANSLATE_NOOP("Proof", "Comment on text"),
                                   QT_TRANSLATE_NOOP("Proof", "Note"),         QT_TRANSLATE_NOOP("Proof", "Comment")};
    const bool ok = change(doc, m.page, tr(labels[int(m.kind)]), [&](Edit& e) {
        const bool onText = m.kind != Kind::Insert && m.kind != Kind::Note;
        if (onText && m.rects.isEmpty()) return false;
        if (m.kind == Kind::Insert || m.kind == Kind::Replace) {
            H caret = fresh(e, doc, "/Caret", m.kind == Kind::Insert ? "Inserted Text" : "Replacement Text", c);
            Look l{g, {}, {}};
            drawCaret(l, m.caret, m.lineHeight, c);
            caret.replaceKey("/Rect", rectArray(l.box));
            caret.replaceKey("/RD", H::parse("[0 0 0 0]"));
            caret.replaceKey("/AP", appearance(e, l, false));
            if (m.kind == Kind::Replace) caret.replaceKey("/IT", H::newName("/Replace"));
            putText(caret, m.text, m.rich);
            index = e.append(caret);
        }
        if (m.kind == Kind::Note) {
            H note = fresh(e, doc, "/Text", "Sticky Note", c);
            Look l{g, {}, {}};
            drawNote(l, m.caret, c);
            note.replaceKey("/Rect", rectArray(l.box));
            note.replaceKey("/AP", appearance(e, l, false));
            note.replaceKey("/Name", H::newName("/Comment"));
            note.replaceKey("/F", H::newInteger(28));  // printed; neither zoomed nor turned with the page
            putText(note, m.text, m.rich);
            index = e.append(note);
        }
        if (!onText) return true;
        const bool line = m.kind == Kind::Strike || m.kind == Kind::Replace || m.kind == Kind::Underline;
        H a = fresh(e, doc, m.kind == Kind::Underline ? "/Underline" : line ? "/StrikeOut" : "/Highlight",
                    m.kind == Kind::Underline ? "Underline" : line ? "Cross-Out" : m.kind == Kind::CommentOn ? "Comment on Text" : "Highlight", c);
        Look l{g, {}, {}};
        if (line) drawLine(l, m.rects, c, m.kind == Kind::Underline ? 0.97 : 0.52);
        else drawHighlight(l, m.rects, c);
        QRectF box = l.box;
        for (const QRectF& r : m.rects) box = box.united(g.toPdf(r).normalized());
        a.replaceKey("/Rect", rectArray(box));
        l.box = box;
        a.replaceKey("/QuadPoints", quads(g, m.rects));
        a.replaceKey("/AP", appearance(e, l, !line));
        if (m.kind == Kind::Replace) {
            a.replaceKey("/IRT", e.at(index));
            a.replaceKey("/RT", H::newName("/Group"));
            a.replaceKey("/IT", H::newName("/StrikeOutTextEdit"));
            e.append(a);
        } else {
            if (!m.text.isEmpty()) putText(a, m.text, m.rich);
            index = e.append(a);
        }
        return true;
    });
    return ok ? index : -1;
}

int reply(PdfDocument& doc, int page, int index, const QString& words) {
    int at = -1;
    const bool ok = change(doc, page, tr(QT_TRANSLATE_NOOP("Proof", "Reply")), [&](Edit& e) {
        H to = e.own(index);
        if (!to.isDictionary()) return false;
        H a = fresh(e, doc, "/Text", "Sticky Note", standardColor(Kind::Note));
        a.replaceKey("/Rect", to.getKey("/Rect"));
        a.replaceKey("/Name", H::newName("/Comment"));
        a.replaceKey("/F", H::newInteger(28));
        a.replaceKey("/IRT", to);
        a.replaceKey("/RT", H::newName("/R"));
        // seen in the list only: nothing is drawn on the page
        Look none{doc.pageGeom(page), "", QRectF(0, 0, 1, 1)};
        a.replaceKey("/AP", appearance(e, none, false));
        putText(a, words, {});
        at = e.append(a);
        return true;
    });
    return ok ? at : -1;
}

bool setText(PdfDocument& doc, int page, int index, const QString& plain, const QString& rich) {
    return change(doc, page, tr(QT_TRANSLATE_NOOP("Proof", "Edit comment")), [&](Edit& e) {
        H a = e.own(index);
        if (!a.isDictionary()) return false;
        putText(a, plain, rich);
        a.replaceKey("/M", H::newString(pdfNow().toStdString()));
        // its pop-up window may keep a copy
        if (H p = a.getKey("/Popup"); p.isIndirect() && p.isDictionary() && p.hasKey("/Contents")) {
            p.replaceKey("/Contents", text(plain));
            e.changed(p);
        }
        e.changed(a);
        return true;
    });
}

bool setColor(PdfDocument& doc, int page, int index, const QColor& c) {
    const QVector<Comment> before = comments(doc, page);
    const auto it = std::find_if(before.begin(), before.end(), [&](const Comment& x) { return x.index == index; });
    if (it == before.end()) return false;
    const Comment old = *it;
    const PageGeom g = doc.pageGeom(page);
    return change(doc, page, tr(QT_TRANSLATE_NOOP("Proof", "Change color")), [&](Edit& e) {
        QVector<int> all = old.parts;
        all << index;
        for (int i : std::as_const(all)) {
            H a = e.own(i);
            if (!a.isDictionary()) return false;
            a.replaceKey("/C", colorArray(c));
            const std::string sub = a.getKey("/Subtype").isName() ? a.getKey("/Subtype").getName() : std::string();
            Look l{g, {}, {}};
            QVector<QRectF> rects;
            if (const H q = a.getKey("/QuadPoints"); q.isArray())
                for (int k = 0; k + 7 < q.getArrayNItems(); k += 8) {
                    QRectF r;
                    for (int n = 0; n < 8; n += 2) {
                        const QPointF v = g.toView(QPointF(q.getArrayItem(k + n).getNumericValue(), q.getArrayItem(k + n + 1).getNumericValue()));
                        r = n == 0 ? QRectF(v, QSizeF(1e-6, 1e-6)) : r.united(QRectF(v, QSizeF(1e-6, 1e-6)));
                    }
                    rects << r;
                }
            const QRectF view = doc.annotations(page).value(i).rect;
            bool multiply = false;
            if (sub == "/Highlight") drawHighlight(l, rects, c), multiply = true;
            else if (sub == "/Underline") drawLine(l, rects, c, 0.97);
            else if (sub == "/StrikeOut") drawLine(l, rects, c, 0.52);
            else if (sub == "/Text") drawNote(l, view.topLeft(), c);
            else if (sub == "/Caret") {
                const double h = view.height() / 0.85;  // the line it was made for
                drawCaret(l, QPointF(view.center().x(), view.top() + view.height() * 0.45 - h * 0.5), h, c);
            } else {
                a.removeKey("/AP");  // PDFium draws it anew
                e.changed(a);
                continue;
            }
            l.box = g.toPdf(view).normalized();
            a.replaceKey("/AP", appearance(e, l, multiply));
            e.changed(a);
        }
        return true;
    });
}

bool setDone(PdfDocument& doc, int page, int index, bool done) {
    return change(doc, page, done ? tr(QT_TRANSLATE_NOOP("Proof", "Mark as done")) : tr(QT_TRANSLATE_NOOP("Proof", "Mark as not done")), [&](Edit& e) {
        H to = e.own(index);
        if (!to.isDictionary()) return false;
        // a tick is a hidden reply that says so; the last one counts
        H a = fresh(e, doc, "/Text", "Sticky Note", standardColor(Kind::Note));
        a.replaceKey("/Rect", to.getKey("/Rect"));
        a.replaceKey("/Name", H::newName("/Comment"));
        a.replaceKey("/F", H::newInteger(30));
        a.replaceKey("/IRT", to);
        a.replaceKey("/StateModel", H::newString("Marked"));
        a.replaceKey("/State", H::newString(done ? "Marked" : "Unmarked"));
        putText(a, (done ? QStringLiteral("Marked set by %1") : QStringLiteral("Unmarked set by %1")).arg(doc.author()), {});
        e.append(a);
        return true;
    });
}

bool remove(PdfDocument& doc, int page, int index) {
    return change(doc, page, tr(QT_TRANSLATE_NOOP("Proof", "Delete comment")), [&](Edit& e) {
        if (!e.at(index).isDictionary()) return false;
        e.erase(family(e, index));
        return true;
    });
}

}  // namespace yeria::proof
