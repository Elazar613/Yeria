#include "core/PageEdit.h"

#include "core/PdfDocument.h"
#include "core/Pdfium.h"

#include <qpdf/Buffer.hh>
#include <qpdf/Constants.h>
#include <qpdf/Pl_Buffer.hh>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <qpdf/QPDFWriter.hh>

#include <QDir>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace yeria {

// ===================================================================== PageEdit
static PageChange::Object describe(FPDF_PAGEOBJECT o) {
    PageChange::Object d;
    d.type = FPDFPageObj_GetType(o);
    FS_MATRIX m{1, 0, 0, 1, 0, 0};
    d.hasMatrix = FPDFPageObj_GetMatrix(o, &m);
    d.m = QTransform(m.a, m.b, m.c, m.d, m.e, m.f);
    float l, b, r, t;
    if (FPDFPageObj_GetBounds(o, &l, &b, &r, &t)) d.box = QRectF(QPointF(l, b), QPointF(r, t)).normalized();
    return d;
}

PageEdit::PageEdit(PdfDocument& doc, int page, bool insertOnly) : m_doc(doc), m_index(page) {
    YERIA_PDFIUM_LOCK;
    if (doc.m_gathering) {
        m = doc.m_openPages.value(page);
        if (m) return;
        insertOnly = false;
    }
    m = std::make_shared<OpenPage>();
    m->insertOnly = insertOnly;
    // the page as it really is (an earlier change of it is still in PDFium's words)
    // (and not too many pages at once: a picture of each is kept to compare)
    if (!insertOnly && (doc.m_pageChanges.contains(page) || doc.m_pageChanges.size() >= 60)) doc.flushPageEdits();
    auto core = doc.core();
    m->page = core->page(page);
    if (!m->page) return;
    const int n = FPDFPage_CountObjects(m->page);
    m->before.reserve(n);
    for (int i = 0; i < n; ++i) {
        FPDF_PAGEOBJECT o = FPDFPage_GetObject(m->page, i);
        m->at.insert(o, i);
        m->before << (insertOnly ? PageChange::Object{} : describe(o));
    }
    if (!insertOnly) m->picture = core->render(page, 1.0, false, false).convertToFormat(QImage::Format_Grayscale8);
    if (doc.m_gathering) doc.m_openPages.insert(page, m);
}

OpenPage::~OpenPage() {
    YERIA_PDFIUM_LOCK;
    for (FPDF_PAGEOBJECT o : std::as_const(gone)) FPDFPageObj_Destroy(o);
}

bool PageEdit::remove(FPDF_PAGEOBJECT o) {
    if (!m->page || !o || !FPDFPage_RemoveObject(m->page, o)) return false;
    m->gone << o;
    return true;
}

bool PageEdit::cut(FPDF_PAGEOBJECT text, const PageChange::Letters& letters) {
    const auto it = m->at.constFind(text);
    if (it == m->at.cend()) return false;
    const int k = it.value();
    if (!remove(text)) return false;
    m->cut.insert(k, letters);
    return true;
}

void PageEdit::mark(FPDF_PAGEOBJECT o, const QByteArray& tag, int mcid) {
    m->marks.insert(o, mcid < 0 ? '/' + tag + " BMC" : '/' + tag + " <</MCID " + QByteArray::number(mcid) + ">> BDC");
}

static bool same(const QTransform& a, const QTransform& b) {
    const double e = 1e-4;
    return std::abs(a.m11() - b.m11()) < e && std::abs(a.m12() - b.m12()) < e && std::abs(a.m21() - b.m21()) < e && std::abs(a.m22() - b.m22()) < e &&
           std::abs(a.dx() - b.dx()) < 1e-3 && std::abs(a.dy() - b.dy()) < 1e-3;
}

bool PageEdit::commit() {
    YERIA_PDFIUM_LOCK;
    if (!m->page) return false;
    if (!m_doc.m_gathering) return write();
    m_doc.core()->closeText(m_index);  // (its text is read again, from the page as it is now)
    return true;
}

bool PageEdit::write() {
    auto core = m_doc.core();
    PageChange c;
    c.page = m_index;
    QSet<int> kept;
    int last = -1, added = 0;
    // PDFium knows a font by its name when it writes a page, and Word keeps several parts of one font under the
    // same name: new words would be written with another part, and not be seen. So it is kept which font each has.
    QHash<FPDF_FONT, int> fontAt;
    for (auto it = m->at.cbegin(); it != m->at.cend(); ++it)
        if (it.key() && FPDFPageObj_GetType(it.key()) == FPDF_PAGEOBJ_TEXT) fontAt.insert(FPDFTextObj_GetFont(it.key()), it.value());
    const int n = FPDFPage_CountObjects(m->page);
    for (int i = 0; i < n; ++i) {
        FPDF_PAGEOBJECT o = FPDFPage_GetObject(m->page, i);
        const auto it = m->at.constFind(o);
        if (it == m->at.cend()) {
            ++added;
            c.like << (FPDFPageObj_GetType(o) == FPDF_PAGEOBJ_TEXT ? fontAt.value(FPDFTextObj_GetFont(o), -1) : -1);
            c.touched << describe(o).box;
            continue;
        }
        const int k = it.value();
        kept << k;
        if (k < last) c.reordered = true;
        last = k;
        if (m->insertOnly) continue;
        const PageChange::Object now = describe(o), &was = m->before[k];
        if (now.hasMatrix && was.hasMatrix && !same(now.m, was.m)) {
            bool ok = false;
            const QTransform inv = was.m.inverted(&ok);
            if (ok) c.moved.insert(k, inv * now.m);
            else c.reordered = true;  // (cannot be followed)
            c.touched << now.box << was.box;
        } else if ((now.box.topLeft() - was.box.topLeft()).manhattanLength() > 0.05 || std::abs(now.box.width() - was.box.width()) > 0.05) {
            c.reordered = true;  // changed in a way that is not a move
            if (qEnvironmentVariableIsSet("YERIA_DEBUG_PAGEEDIT"))
                fprintf(stderr, "object %d of type %d: box %.2f %.2f %.2f %.2f, was %.2f %.2f %.2f %.2f\n", k, was.type, now.box.x(), now.box.y(), now.box.width(), now.box.height(), was.box.x(), was.box.y(), was.box.width(), was.box.height());
            c.touched << now.box << was.box;
        }
        if (m->marks.contains(o)) c.marks.insert(k, m->marks.value(o));
        if (m->images.contains(o)) {
            c.images.insert(k, i);
            c.touched << now.box << was.box;
        }
    }
    if (!m->insertOnly)
        for (int k = 0; k < m->before.size(); ++k)
            if (!kept.contains(k)) {
                c.removed << k;
                c.touched << m->before[k].box;
            }
    const bool changes = !m->insertOnly && (c.reordered || m->dropSpelled || !c.removed.isEmpty() || !c.moved.isEmpty() || !c.marks.isEmpty() || !c.images.isEmpty());
    if (!changes) {
        // PDFium puts new objects in a stream of their own: nothing to protect
        const bool ok = FPDFPage_GenerateContent(m->page);
        if (auto it = m_doc.m_pageChanges.find(m_index); it != m_doc.m_pageChanges.end()) {
            if (added > 0) ++it->newStreams;
            it->added += added;
            it->like += QVector<int>(added, -1);  // (the page is not what it was at the first change)
            it->touched += c.touched;
        }
        core->closePage(m_index);
        return ok;
    }
    if (m_doc.m_beforeEdits.isEmpty()) m_doc.m_beforeEdits = m_doc.rawBytes();
    c.before = m->before;
    c.cut = m->cut;
    c.picture = m->picture;
    c.dropSpelledText = m->dropSpelled;
    c.mustApply = m->must;
    c.newStreams = added > 0 ? 1 : 0;
    c.added = added;
    const bool ok = FPDFPage_GenerateContent(m->page);
    m_doc.m_pageChanges.insert(m_index, c);
    core->closePage(m_index);
    return ok;
}

// ===================================================================== putting pages together
// How many points of the page look different, away from where something was changed
static int differences(const QImage& a, const QImage& b, const QVector<QRectF>& touched, const PageGeom& g) {
    if (a.isNull() || a.size() != b.size()) return a.isNull() ? 0 : 1 << 30;
    const QImage x = a.convertToFormat(QImage::Format_Grayscale8), y = b.convertToFormat(QImage::Format_Grayscale8);
    QImage mask(a.size(), QImage::Format_Grayscale8);
    mask.fill(0);
    for (const QRectF& t : touched) {
        const QRect r = g.toView(t).normalized().adjusted(-4, -4, 4, 4).toAlignedRect().intersected(mask.rect());
        for (int row = r.top(); row <= r.bottom(); ++row) std::fill_n(mask.scanLine(row) + r.left(), r.width(), uchar(1));
    }
    int n = 0;
    for (int row = 0; row < x.height(); ++row) {
        const uchar *p = x.constScanLine(row), *q = y.constScanLine(row), *m = mask.constScanLine(row);
        for (int i = 0; i < x.width(); ++i)
            if (!m[i] && std::abs(int(p[i]) - int(q[i])) > 90) ++n;
    }
    return n;
}

bool PdfDocument::flushPageEdits() {
    if (!m_flushing) m_refused.clear();
    if (!m_flushing && !m_openPages.isEmpty()) {  // pages that gathered changes: each is written once
        YERIA_PDFIUM_LOCK;
        const auto open = std::move(m_openPages);
        m_openPages.clear();
        for (auto it = open.cbegin(); it != open.cend(); ++it) PageEdit(*this, it.key(), it.value()).write();
    }
    if (m_pageChanges.isEmpty() || m_flushing) return true;
    YERIA_PDFIUM_LOCK;
    m_flushing = true;
    const bool debug = qEnvironmentVariableIsSet("YERIA_DEBUG_PAGEEDIT");
    const QMap<int, PageChange> changes = std::move(m_pageChanges);
    m_pageChanges.clear();
    const QByteArray before = std::move(m_beforeEdits);
    m_beforeEdits.clear();
    const QByteArray after = rawBytes();
    using pagecontent::How;
    QMap<int, How> how;
    for (const PageChange& c : changes) how.insert(c.page, c.reordered ? How::AsPdfium : How::Exact);
    const int few = 60;  // a few points: edges drawn a little differently
    QMap<int, int> exact, asPdfium;  // how much of the page looks different; and as PDFium itself writes it
    auto damage = [&](const PageChange& c) {
        const QImage now = m_core->render(c.page, 1.0, false, false).convertToFormat(QImage::Format_Grayscale8);
        return differences(c.picture, now, c.touched, m_core->geom(c.page));
    };

    bool refused = false;
    QByteArray merged = pagecontent::merge(before, after, m_password, changes, &how);
    if (!merged.isEmpty() && reloadQuietly(merged)) {
        QVector<const PageChange*> doubtful;
        for (const PageChange& c : changes) {
            if (how[c.page] == How::Exact) {
                const int d = damage(c);
                exact.insert(c.page, d);
                if (debug) fprintf(stderr, "page %d: exact, %d points differ\n", c.page + 1, d);
                if (d > 20 && QDir(qEnvironmentVariable("YERIA_DEBUG_PAGEEDIT")).isAbsolute()) {  // (pictures for a developer)
                    static int n = 0;
                    const QString base = qEnvironmentVariable("YERIA_DEBUG_PAGEEDIT") + QStringLiteral("/%1-").arg(++n);
                    c.picture.save(base + QStringLiteral("before.png"));
                    m_core->render(c.page, 1.0, false, false).save(base + QStringLiteral("after.png"));
                }
                if (d <= few) continue;
            }
            doubtful << &c;
        }
        if (!doubtful.isEmpty()) {  // would PDFium's own writing do better?
            bool again = false;
            if (reloadQuietly(after))
                for (const PageChange* c : std::as_const(doubtful)) {
                    const int d = damage(*c);
                    asPdfium.insert(c->page, d);
                    if (debug) fprintf(stderr, "page %d: as PDFium wrote it, %d points differ\n", c->page + 1, d);
                    const int was = how[c->page] == How::Exact ? exact[c->page] : d;
                    if (d < was) {
                        how[c->page] = How::AsPdfium;
                        again = true;
                    }
                    if (std::min(d, was) > std::max(300, c->picture.width() * c->picture.height() / 1500) && !c->mustApply) {
                        how[c->page] = How::Unchanged;
                        again = refused = true;
                        m_refused << c->page;
                    }
                }
            if (again) merged = pagecontent::merge(before, after, m_password, changes, &how);
            if (merged.isEmpty() || !reloadQuietly(merged)) reloadQuietly(after);
        }
    } else {
        if (debug) fprintf(stderr, "the pages could not be put together\n");
        // as PDFium wrote them, unless that spoils a page
        reloadQuietly(after);
        for (const PageChange& c : changes)
            if (damage(c) > std::max(300, c.picture.width() * c.picture.height() / 1500) && !c.mustApply) refused = true;
        reloadQuietly(refused ? before : after);
        if (refused)
            for (const PageChange& c : changes) m_refused << c.page;
    }
    m_flushing = false;
    if (refused) emit editRefused();
    return !refused;
}

// ===================================================================== page content
namespace pagecontent {
namespace {

struct Token {
    QPDFObjectHandle o;
    size_t at = 0, end = 0;
};

class Collector : public QPDFObjectHandle::ParserCallbacks {
public:
    std::vector<Token> tokens;
    void handleObject(QPDFObjectHandle o, size_t offset, size_t length) override { tokens.push_back({o, offset, offset + length}); }
    void handleEOF() override {}
};

struct Op {
    std::string name;
    int first = 0, count = 0;  // operands, in the tokens
    size_t at = 0, nameAt = 0, end = 0;
};

// a rectangle that limits what is drawn after it ("x y w h re W n")
struct Clip {
    int op = 0;       // the "re"
    QTransform ctm;
};

// one object as PDFium counts them
struct Piece {
    int type = 0;
    int op = 0;                    // what draws it
    std::vector<int> path;         // the operators that build a path
    bool clips = false;            // the path also limits what is drawn after it
    bool plain = true;             // nothing else is mixed into the path
    // the state it is drawn in
    QTransform ctm, line;          // `line`: the start of the text line (Tlm)
    double size = 0, stretch = 1, rise = 0;
    double lead = 0;               // moved before its first letter (text space)
    int run = 0;                   // shows of the same run follow each other with no positioning between
    int codeBytes = 0;             // bytes of one letter in its font (0: not known)
    std::vector<Clip> inside;      // the rectangles it is cut to
    double gapBefore = 0;          // moves of number-only TJ between the show before it and this one
    std::string font;              // its name in the resources
    int fontToken = -1;            // where that name is written
};

struct Parsed {
    std::vector<Token> tokens;
    std::vector<Op> ops;
    std::vector<Piece> pieces;
};

double num(const Token& t) { return t.o.isNumber() ? t.o.getNumericValue() : 0; }

std::string number(double v) {
    std::string s = QByteArray::number(v, 'f', 6).toStdString();
    while (s.back() == '0') s.pop_back();
    if (s.back() == '.') s.pop_back();
    return s == "-0" ? "0" : s;
}
std::string matrix(const QTransform& m) {
    return number(m.m11()) + " " + number(m.m12()) + " " + number(m.m21()) + " " + number(m.m22()) + " " + number(m.dx()) + " " + number(m.dy());
}
QTransform linear(const QTransform& m) { return QTransform(m.m11(), m.m12(), m.m21(), m.m22(), 0, 0); }

// Follows the content as PDFium does and lists the objects it makes of it.
Parsed parse(QPDF& pdf, const std::string& content, QPDFObjectHandle resources) {
    Parsed r;
    Collector c;
    QPDFObjectHandle::parseContentStream(QPDFObjectHandle::newStream(&pdf, content), &c);
    r.tokens = std::move(c.tokens);
    struct State {
        QTransform ctm;
        double size = 0, stretch = 1, leading = 0, rise = 0;
        int codeBytes = 0;
        std::string font;
        int fontToken = -1;
        std::vector<Clip> inside;
    };
    // letters are written with one byte, or with two in the big fonts of Word and others
    auto bytesOf = [&](const std::string& font) {
        QPDFObjectHandle f = resources.isDictionary() ? resources.getKey("/Font") : QPDFObjectHandle::newNull();
        if (f.isDictionary()) f = f.getKey(font);
        if (!f.isDictionary() || !f.getKey("/Subtype").isName()) return 0;
        if (f.getKey("/Subtype").getName() != "/Type0") return 1;
        return f.getKey("/Encoding").isName() && f.getKey("/Encoding").getName() == "/Identity-H" ? 2 : 0;
    };
    State s;
    std::vector<State> stack;
    QTransform line;
    int run = 0;
    double gap = 0;
    std::vector<int> path;
    int points = 0;
    bool lastMove = false, clips = false, plain = true;
    int first = 0;
    for (int i = 0; i < int(r.tokens.size()); ++i) {
        if (!r.tokens[size_t(i)].o.isOperator()) continue;
        Op op;
        op.name = r.tokens[size_t(i)].o.getOperatorValue();
        op.first = first;
        op.count = i - first;
        op.nameAt = r.tokens[size_t(i)].at;
        op.end = r.tokens[size_t(i)].end;
        op.at = op.count > 0 ? r.tokens[size_t(first)].at : op.nameAt;
        first = i + 1;
        const std::string& n = op.name;
        if (n == "BI" || n == "ID") {  // the picture is written in the content: up to EI it is one operator
            first = op.first;
            if (n == "BI") {
                first = i;
                op.at = op.nameAt;
            }
            continue;
        }
        const int at = int(r.ops.size());
        r.ops.push_back(op);
        const Op& o = r.ops.back();
        auto arg = [&](int k) { return o.count > k ? num(r.tokens[size_t(o.first + k)]) : 0.0; };
        auto piece = [&](int type) {
            Piece p;
            p.type = type;
            p.op = at;
            p.ctm = s.ctm;
            p.line = line;
            p.size = s.size;
            p.stretch = s.stretch;
            p.rise = s.rise;
            p.codeBytes = s.codeBytes;
            p.inside = s.inside;
            return p;
        };
        auto nextLine = [&](double x, double y) {
            line = QTransform(1, 0, 0, 1, x, y) * line;
            ++run;
            gap = 0;
        };
        auto show = [&](QPDFObjectHandle what) {
            double lead = 0;
            bool letters = false;
            if (what.isString()) letters = !what.getStringValue().empty();
            else if (what.isArray())
                for (int k = 0; k < what.getArrayNItems() && !letters; ++k) {
                    QPDFObjectHandle e = what.getArrayItem(k);
                    if (e.isString()) letters = !e.getStringValue().empty();
                    else if (e.isNumber()) lead -= e.getNumericValue() / 1000 * s.size * s.stretch;
                }
            if (!letters) {
                gap += lead;
                return;
            }
            Piece p = piece(FPDF_PAGEOBJ_TEXT);
            p.lead = lead;
            p.run = run;
            p.gapBefore = gap;
            p.font = s.font;
            p.fontToken = s.fontToken;
            gap = 0;
            r.pieces.push_back(p);
        };
        auto build = [&](int more) {
            path.push_back(at);
            points += more;
            lastMove = false;
        };
        auto paint = [&](bool draws) {
            if (lastMove) --points;  // (a last "move" draws nothing)
            if (draws && points > 1) {
                Piece p = piece(FPDF_PAGEOBJ_PATH);
                p.path = path;
                p.clips = clips;
                p.plain = plain;
                r.pieces.push_back(p);
            }
            path.clear();
            points = 0;
            lastMove = clips = false;
            plain = true;
        };
        if (n == "q") {
            stack.push_back(s);
            if (!path.empty()) plain = false;
        } else if (n == "Q") {
            if (!stack.empty()) {
                s = stack.back();
                stack.pop_back();
            }
            if (!path.empty()) plain = false;
        } else if (n == "cm") {
            s.ctm = QTransform(arg(0), arg(1), arg(2), arg(3), arg(4), arg(5)) * s.ctm;
            if (!path.empty()) plain = false;
        } else if (n == "BT") {
            line = QTransform();
            ++run;
            gap = 0;
        } else if (n == "ET") {
            ++run;
            gap = 0;
        } else if (n == "Tf") {
            s.size = arg(1);
            if (o.count > 0 && r.tokens[size_t(o.first)].o.isName()) {
                s.font = r.tokens[size_t(o.first)].o.getName();
                s.fontToken = o.first;
            }
            s.codeBytes = o.count > 0 && r.tokens[size_t(o.first)].o.isName() ? bytesOf(r.tokens[size_t(o.first)].o.getName()) : 0;
        }
        else if (n == "Tz") s.stretch = arg(0) / 100;
        else if (n == "TL") s.leading = arg(0);
        else if (n == "Ts") s.rise = arg(0);
        else if (n == "Td") nextLine(arg(0), arg(1));
        else if (n == "TD") {
            s.leading = -arg(1);
            nextLine(arg(0), arg(1));
        } else if (n == "Tm") {
            line = QTransform(arg(0), arg(1), arg(2), arg(3), arg(4), arg(5));
            ++run;
            gap = 0;
        } else if (n == "T*") nextLine(0, -s.leading);
        else if (n == "Tj" || n == "TJ") {
            if (o.count > 0) show(r.tokens[size_t(o.first + o.count - 1)].o);
        } else if (n == "'" || n == "\"") {
            nextLine(0, -s.leading);
            if (o.count > 0) show(r.tokens[size_t(o.first + o.count - 1)].o);
        } else if (n == "m") {
            if (lastMove) --points;
            build(1);
            lastMove = true;
        } else if (n == "l") build(1);
        else if (n == "c" || n == "v" || n == "y") build(3);
        else if (n == "re") build(5);
        else if (n == "h") build(0);
        else if (n == "W" || n == "W*") clips = true;
        else if (n == "n") {
            if (clips && plain && path.size() == 1 && r.ops[size_t(path.front())].name == "re" && r.ops[size_t(path.front())].count == 4)
                s.inside.push_back({path.front(), s.ctm});
            paint(false);
        }
        else if (n == "S" || n == "s" || n == "f" || n == "F" || n == "f*" || n == "B" || n == "B*" || n == "b" || n == "b*") paint(true);
        else if (n == "Do") {
            QPDFObjectHandle x = resources.isDictionary() ? resources.getKey("/XObject") : QPDFObjectHandle::newNull();
            if (o.count > 0 && r.tokens[size_t(o.first + o.count - 1)].o.isName() && x.isDictionary()) {
                x = x.getKey(r.tokens[size_t(o.first + o.count - 1)].o.getName());
                if (x.isStream() && x.getDict().getKey("/Subtype").isName()) {
                    const std::string kind = x.getDict().getKey("/Subtype").getName();
                    if (kind == "/Image") r.pieces.push_back(piece(FPDF_PAGEOBJ_IMAGE));
                    else if (kind == "/Form") r.pieces.push_back(piece(FPDF_PAGEOBJ_FORM));
                }
            }
        } else if (n == "EI") r.pieces.push_back(piece(FPDF_PAGEOBJ_IMAGE));
        else if (n == "sh") r.pieces.push_back(piece(FPDF_PAGEOBJ_SHADING));
        else if (!path.empty()) plain = false;
    }
    return r;
}

int lettersIn(const QPDFObjectHandle& what, int codeBytes) {
    if (codeBytes <= 0) return 0;
    size_t bytes = 0;
    QPDFObjectHandle w = what;
    if (w.isString()) bytes = w.getStringValue().size();
    else if (w.isArray())
        for (int k = 0; k < w.getArrayNItems(); ++k)
            if (w.getArrayItem(k).isString()) {
                const size_t n = w.getArrayItem(k).getStringValue().size();
                if (n % size_t(codeBytes)) return 0;
                bytes += n;
            }
    return bytes % size_t(codeBytes) ? 0 : int(bytes) / codeBytes;
}

const char* mismatch(const Parsed& p, const QVector<PageChange::Object>& objects) {
    if (int(p.pieces.size()) != int(objects.size())) return "another number of objects";
    for (int i = 0; i < objects.size(); ++i)
        if (p.pieces[size_t(i)].type != objects[i].type) return "objects of another kind";
    return nullptr;
}

// The page's content with only the changes made. nullopt: it could not be followed.
std::optional<std::string> rewrite(const std::string& src, const Parsed& p, const PageChange& c, const std::map<int, std::string>& pictureNames, const char** why) {
    auto fail = [&](const char* w) {
        *why = w;
        return std::nullopt;
    };
    if (const char* m = mismatch(p, c.before)) return fail(m);
    // replaced parts of the content, by where they begin
    struct Cut {
        size_t end;
        std::string with;
    };
    std::map<size_t, Cut> cuts;
    auto text = [&](size_t a, size_t b) { return src.substr(a, b - a); };
    auto opText = [&](const Op& o) { return text(o.at, o.end); };

    // where a text object begins, in the text space of its line
    auto start = [&](int i, QPointF* at) {
        const Piece& s = p.pieces[size_t(i)];
        bool a = false;
        const QTransform inv = (linear(s.line) * s.ctm).inverted(&a);
        if (!a) return false;
        const QPointF base = (QTransform(1, 0, 0, 1, s.line.dx(), s.line.dy()) * s.ctm).map(QPointF(0, 0));
        const QPointF page(c.before[i].m.dx(), c.before[i].m.dy());
        // (only the linear part matters for a difference)
        const QTransform l = linear(linear(s.line) * s.ctm).inverted();
        *at = l.map(page - base) - QPointF(s.lead, s.rise);
        Q_UNUSED(inv);
        return true;
    };
    // the next letters of the same run: they follow whatever was drawn before them
    auto follower = [&](int i) {
        for (int k = i + 1; k < int(p.pieces.size()); ++k)
            if (p.pieces[size_t(k)].type == FPDF_PAGEOBJ_TEXT) return p.pieces[size_t(k)].run == p.pieces[size_t(i)].run ? k : -1;
        return -1;
    };
    auto move = [&](double x, const Piece& s) -> std::optional<std::string> {
        if (std::abs(x) < 1e-6) return std::string();
        if (std::abs(s.size * s.stretch) < 1e-6) return std::nullopt;
        return "[" + number(-x * 1000 / (s.size * s.stretch)) + "] TJ";
    };

    // A formula often stands in a rectangle of its own size, outside which nothing is drawn: when it
    // moves, the rectangle grows with it.
    std::map<int, QRectF> grown;
    for (auto it = c.moved.cbegin(); it != c.moved.cend(); ++it) {
        if (it.key() >= int(p.pieces.size()) || it.key() >= c.before.size()) continue;
        const QRectF was = c.before[it.key()].box, is = it.value().mapRect(was);
        for (const Clip& clip : p.pieces[size_t(it.key())].inside) {
            const Op& re = p.ops[size_t(clip.op)];
            bool ok = false;
            const QTransform inv = clip.ctm.inverted(&ok);
            if (!ok || std::abs(clip.ctm.m12()) + std::abs(clip.ctm.m21()) > 1e-6) continue;
            auto arg = [&](int k) { return num(p.tokens[size_t(re.first + k)]); };
            const QRectF r = QRectF(arg(0), arg(1), arg(2), arg(3)).normalized();
            // (what was already cut off - a cropped picture - stays cut)
            if (!clip.ctm.mapRect(r).adjusted(-1, -1, 1, 1).contains(was) || clip.ctm.mapRect(r).contains(is)) continue;
            const QRectF now = grown.count(clip.op) ? grown[clip.op] : r;
            grown[clip.op] = now.united(inv.mapRect(is.adjusted(-0.5, -0.5, 0.5, 0.5)));
        }
    }
    for (const auto& [op, r] : grown) {
        const Op& re = p.ops[size_t(op)];
        cuts[re.at] = {re.end, number(r.x()) + " " + number(r.y()) + " " + number(r.width()) + " " + number(r.height()) + " re"};
    }

    for (int i = 0; i < int(p.pieces.size()); ++i) {
        const Piece& s = p.pieces[size_t(i)];
        const Op& o = p.ops[size_t(s.op)];
        const bool removed = c.removed.contains(i), moved = c.moved.contains(i);
        const std::string mark = c.marks.contains(i) && !removed ? c.marks[i].toStdString() : std::string();
        if (!removed && !moved && mark.empty() && !c.images.contains(i)) continue;
        if (s.type == FPDF_PAGEOBJ_PATH) {
            const size_t from = p.ops[size_t(s.path.front())].at;
            if (removed) {
                if (s.clips) {
                    cuts[o.at] = {o.end, "n"};
                } else {
                    for (int k : s.path) cuts[p.ops[size_t(k)].at] = {p.ops[size_t(k)].end, ""};
                    cuts[o.at] = {o.end, ""};
                }
                continue;
            }
            std::string before = mark.empty() ? "" : mark + " ", after = mark.empty() ? "" : " EMC";
            if (moved) {
                if (!s.plain) return fail("a path with other things inside it");
                bool ok = false;
                const QTransform inv = s.ctm.inverted(&ok);
                if (!ok) return fail("a flat matrix");
                std::string again;
                for (int k : s.path) again += opText(p.ops[size_t(k)]) + " ";
                before = (s.clips ? text(from, o.at) + "n " : "") + before + "q " + matrix(s.ctm * c.moved[i] * inv) + " cm ";
                cuts[from] = {o.end, before + again + o.name + " Q" + after};
            } else if (!mark.empty()) {
                cuts[from] = {from, before};
                cuts[o.end] = {o.end, after};
            }
            continue;
        }
        if (s.type != FPDF_PAGEOBJ_TEXT) {
            if (removed) {
                cuts[o.at] = {o.end, ""};
                continue;
            }
            std::string body = opText(o);
            if (c.images.contains(i)) {
                const auto it = pictureNames.find(i);
                if (it == pictureNames.end()) return fail("the new picture was not found");
                body = it->second + " Do";
            }
            if (moved) {
                bool ok = false;
                const QTransform inv = s.ctm.inverted(&ok);
                if (!ok) return fail("a flat matrix");
                body = "q " + matrix(s.ctm * c.moved[i] * inv) + " cm " + body + " Q";
            }
            if (!mark.empty()) body = mark + " " + body + " EMC";
            cuts[o.at] = {o.end, body};
            continue;
        }
        // ---- text
        std::string head;  // what ' and " do besides drawing
        if (o.name == "'") head = "T* ";
        else if (o.name == "\"") {
            if (o.count != 3) return fail("a damaged operator");
            head = text(p.tokens[size_t(o.first)].at, p.tokens[size_t(o.first)].end) + " Tw " +
                   text(p.tokens[size_t(o.first + 1)].at, p.tokens[size_t(o.first + 1)].end) + " Tc T* ";
        }
        if (!removed && !moved) {
            cuts[o.at] = {o.end, mark + " " + opText(o) + " EMC"};
            continue;
        }
        const int next = follower(i);
        QPointF here, there;
        std::string rest;
        if (next >= 0 || moved)
            if (!start(i, &here)) return fail("a flat matrix");
        if (next >= 0) {
            if (!start(next, &there)) return fail("a flat matrix");
            if (std::abs(there.y() - here.y()) > 0.02 * std::max(1.0, std::abs(s.size))) return fail("text that runs down");
        }
        if (removed && c.cut.contains(i)) {
            // some of its letters stay, each where it was
            const PageChange::Letters& let = c.cut[i];
            const QPDFObjectHandle what = p.tokens[size_t(o.first + o.count - 1)].o;
            const double S = s.size * s.stretch;
            const int n = lettersIn(what, s.codeBytes);
            if (n == let.keep.size() && n == let.at.size() && std::abs(S) > 1e-6 && start(i, &here)) {
                const QTransform inv = linear(linear(s.line) * s.ctm).inverted();
                const QPointF base = (QTransform(1, 0, 0, 1, s.line.dx(), s.line.dy()) * s.ctm).map(QPointF(0, 0));
                QVector<double> x;
                for (const QPointF& a : let.at) x << inv.map(a - base).x();
                // the letters as written, and the moves written after each (and before the first)
                std::vector<std::string> codes;
                std::vector<double> after(size_t(n) + 1, 0.0);
                auto take = [&](const std::string& t) {
                    for (size_t k = 0; k < t.size(); k += size_t(s.codeBytes)) codes.push_back(t.substr(k, size_t(s.codeBytes)));
                };
                QPDFObjectHandle w = what;
                if (w.isString()) take(w.getStringValue());
                else
                    for (int k = 0; k < w.getArrayNItems(); ++k) {
                        QPDFObjectHandle e = w.getArrayItem(k);
                        if (e.isString()) take(e.getStringValue());
                        else if (e.isNumber()) after[codes.size()] += e.getNumericValue();
                    }
                std::string list;
                bool open = false;
                auto put = [&](double v) {
                    if (std::abs(v) < 1e-6) return;
                    if (open) list += ">";
                    open = false;
                    list += " " + number(v) + " ";
                };
                double pen = here.x();  // where the next letter would be drawn
                bool follows = false;   // the letter before this one was kept
                for (int j = 0; j < n; ++j) {
                    if (!let.keep[j]) {
                        follows = false;
                        continue;
                    }
                    if (follows) put(after[size_t(j)]);
                    else put(-(x[j] - pen) * 1000 / S);
                    if (!open) list += "<";
                    open = true;
                    for (unsigned char b : codes[size_t(j)]) {
                        static const char* digits = "0123456789ABCDEF";
                        list += digits[b >> 4];
                        list += digits[b & 15];
                    }
                    follows = true;
                    if (j + 1 < n) pen = x[j + 1] + after[size_t(j) + 1] / 1000 * S;
                }
                if (follows) put(after[size_t(n)]);
                else if (next >= 0) put(-(there.x() - p.pieces[size_t(next)].gapBefore - pen) * 1000 / S);
                if (open) list += ">";
                cuts[o.at] = {o.end, head + "[" + list + "] TJ"};
                continue;
            }
        }
        if (removed) {
            if (next >= 0) {
                const auto m = move(there.x() - here.x() - p.pieces[size_t(next)].gapBefore, s);
                if (!m) return fail("letters without a size");
                rest = *m;
            }
            cuts[o.at] = {o.end, head + rest};
            continue;
        }
        {
            bool ok = false;
            const QTransform inv = s.ctm.inverted(&ok);
            if (!ok) return fail("a flat matrix");
            const QTransform at = QTransform(1, 0, 0, 1, here.x(), here.y()) * s.line;
            const QPDFObjectHandle what = p.tokens[size_t(o.first + o.count - 1)].o;
            const Token& w = p.tokens[size_t(o.first + o.count - 1)];
            std::string body = matrix(at * s.ctm * c.moved[i] * inv) + " Tm " + text(w.at, w.end) + (what.isArray() ? " TJ" : " Tj");
            if (!mark.empty()) body = mark + " " + body + " EMC";
            body = head + body + " " + matrix(s.line) + " Tm";
            if (next >= 0) {
                const auto m = move(there.x() - p.pieces[size_t(next)].gapBefore, s);
                if (!m) return fail("letters without a size");
                body += " " + *m;
            }
            cuts[o.at] = {o.end, body};
        }
    }
    if (c.dropSpelledText)
        for (const Op& o : p.ops)
            if ((o.name == "BDC" || o.name == "DP") && o.count == 2 && p.tokens[size_t(o.first + 1)].o.isDictionary()) {
                QPDFObjectHandle d = p.tokens[size_t(o.first + 1)].o;
                d = d.shallowCopy();
                bool any = false;
                for (const char* k : {"/ActualText", "/Alt", "/E"})
                    if (d.hasKey(k)) {
                        d.removeKey(k);
                        any = true;
                    }
                if (any) cuts[p.tokens[size_t(o.first + 1)].at] = {p.tokens[size_t(o.first + 1)].end, d.unparse()};
            }
    std::string out;
    out.reserve(src.size() + 1024);
    size_t at = 0;
    for (const auto& [from, cut] : cuts) {
        if (from < at) return fail("changes over each other");
        out.append(src, at, from - at);
        if (!cut.with.empty()) out += " " + cut.with + " ";
        else out += ' ';
        at = cut.end;
    }
    out.append(src, at, std::string::npos);
    return out;
}

std::string contentOf(QPDFObjectHandle page) {
    std::string all;
    QPDFObjectHandle c = page.getKey("/Contents");
    auto add = [&](QPDFObjectHandle s) {
        if (!s.isStream()) return;
        auto b = s.getStreamData(qpdf_dl_generalized);
        all.append(reinterpret_cast<const char*>(b->getBuffer()), b->getSize());
        all += '\n';
    };
    if (c.isArray())
        for (int i = 0; i < c.getArrayNItems(); ++i) add(c.getArrayItem(i));
    else add(c);
    return all;
}

QPDFObjectHandle resourcesOf(QPDFObjectHandle page) {
    for (int i = 0; i < 50 && page.isDictionary(); ++i, page = page.getKey("/Parent"))
        if (page.getKey("/Resources").isDictionary()) return page.getKey("/Resources");
    return QPDFObjectHandle::newDictionary();
}

// Brings resources from the document as it was to the same document as PDFium wrote it. PDFium keeps the
// numbers of objects, but drops a font or a picture that its version of the page no longer uses: those
// are written again under their old numbers.
class Carrier {
public:
    Carrier(QPDF& to, bool whole, std::map<int, QByteArray>& written) : m_to(to), m_whole(whole), m_written(written) {}
    QPDFObjectHandle operator()(QPDFObjectHandle o, int depth = 0) {
        if (depth > 60) throw std::runtime_error("resources too deep");
        if (o.isIndirect()) {
            const int id = o.getObjectID();
            QPDFObjectHandle t = m_to.getObject(o.getObjGen());
            if (o.isNull()) return t;
            if (t.getTypeCode() == o.getTypeCode()) {
                // still there - but perhaps not everything it is made of (the letters of a font)
                if (m_seen.insert(id).second) value(o.isStream() ? o.getDict() : o, depth);
                return t;
            }
            if (!t.isNull()) throw std::runtime_error("resource " + o.unparse() + " is something else now: " + t.getTypeName());
            if (m_whole) return m_to.copyForeignObject(o);
            if (m_written.count(id)) return t;
            m_written[id] = QByteArray();  // (they may refer to each other)
            // (a reference to nothing would be left out where it is used)
            m_to.replaceObject(o.getObjGen(), QPDFObjectHandle::parse("<< /Restored true >>"));
            t = m_to.getObject(o.getObjGen());
            if (o.isStream()) {
                QPDFObjectHandle d = (*this)(o.getDict(), depth + 1);
                auto raw = o.getRawStreamData();
                d.replaceKey("/Length", QPDFObjectHandle::newInteger(static_cast<long long>(raw->getSize())));
                m_written[id] = QByteArray::fromStdString(d.unparse()) + "\nstream\n" +
                                QByteArray(reinterpret_cast<const char*>(raw->getBuffer()), qsizetype(raw->getSize())) + "\nendstream";
            } else {
                m_written[id] = QByteArray::fromStdString(value(o, depth).unparse());
            }
            return t;
        }
        return value(o, depth);
    }

private:
    QPDFObjectHandle value(QPDFObjectHandle o, int depth) {
        if (o.isDictionary()) {
            QPDFObjectHandle d = QPDFObjectHandle::newDictionary();
            for (const auto& [k, v] : o.getDictAsMap()) d.replaceKey(k, k == "/Parent" || k == "/Pg" ? v.isIndirect() ? m_to.getObject(v.getObjGen()) : v : (*this)(v, depth + 1));
            return d;
        }
        if (o.isArray()) {
            QPDFObjectHandle a = QPDFObjectHandle::newArray();
            for (int i = 0; i < o.getArrayNItems(); ++i) a.appendItem((*this)(o.getArrayItem(i), depth + 1));
            return a;
        }
        return QPDFObjectHandle::parse(o.unparseResolved());
    }
    QPDF& m_to;
    bool m_whole;
    std::map<int, QByteArray>& m_written;
    std::set<int> m_seen;
};

// The new streams in one, with other names for some of the fonts and the like that they use. `fonts`: the names
// that belong at some places (offset in the streams together), whatever is written there
std::string withNames(QPDF& pdf, const std::vector<QPDFObjectHandle>& streams, int from, const std::map<std::string, std::map<std::string, std::string>>& renamed,
                      const std::map<size_t, std::string>& fonts) {
    std::string all;
    for (size_t i = size_t(from); i < streams.size(); ++i) {
        QPDFObjectHandle s = streams[i];
        auto data = s.getStreamData(qpdf_dl_generalized);
        all.append(reinterpret_cast<const char*>(data->getBuffer()), data->getSize());
        all += '\n';
    }
    const Parsed p = parse(pdf, all, QPDFObjectHandle::newDictionary());
    static const std::map<std::string, std::string> kinds{{"Tf", "/Font"}, {"gs", "/ExtGState"}, {"Do", "/XObject"}, {"cs", "/ColorSpace"}, {"CS", "/ColorSpace"},
                                                          {"scn", "/Pattern"}, {"SCN", "/Pattern"}, {"sh", "/Shading"}, {"BDC", "/Properties"}, {"DP", "/Properties"}};
    std::string out;
    size_t at = 0;
    for (const Op& o : p.ops) {
        const auto kind = kinds.find(o.name);
        if (kind == kinds.end()) continue;
        if (const auto own = o.name == "Tf" && o.count > 0 ? fonts.find(p.tokens[size_t(o.first)].at) : fonts.end(); own != fonts.end()) {
            const Token& t = p.tokens[size_t(o.first)];
            out.append(all, at, t.at - at);
            out += own->second;
            at = t.end;
            continue;
        }
        if (!renamed.count(kind->second)) continue;
        const auto& names = renamed.at(kind->second);
        // (the tag of marked content is a name too, but the first one)
        for (int k = o.name == "BDC" || o.name == "DP" ? 1 : 0; k < o.count; ++k) {
            const Token& t = p.tokens[size_t(o.first + k)];
            if (!t.o.isName() || !names.count(t.o.getName())) continue;
            out.append(all, at, t.at - at);
            out += names.at(t.o.getName());
            at = t.end;
        }
    }
    out.append(all, at, std::string::npos);
    return out;
}

std::unique_ptr<QPDF> openPdf(const QByteArray& in, const QByteArray& password) {
    auto pdf = std::make_unique<QPDF>();
    pdf->setSuppressWarnings(true);
    pdf->processMemoryFile("page", in.constData(), size_t(in.size()), password.isEmpty() ? nullptr : password.constData());
    return pdf;
}

}  // namespace

QByteArray append(const QByteArray& file, QPDF& pdf, const std::map<int, QByteArray>& objects) {
    const qsizetype sx = file.lastIndexOf("startxref");
    if (sx < 0) return {};
    const qint64 prev = file.mid(sx + 9, 40).trimmed().split('\n').first().trimmed().toLongLong();
    if (prev <= 0 || prev >= file.size()) return {};
    const bool table = file.mid(prev, 4) == "xref";
    QPDFObjectHandle t = pdf.getTrailer();
    int size = t.getKey("/Size").isInteger() ? t.getKey("/Size").getIntValueAsInt() : 0;
    for (const auto& [n, b] : objects) size = std::max(size, n + 1);
    QByteArray out = file;
    if (!out.endsWith('\n')) out += '\n';
    std::map<int, qint64> at;
    for (const auto& [n, b] : objects) {
        at[n] = out.size();
        out += QByteArray::number(n) + " 0 obj\n" + b + "\nendobj\n";
    }
    QByteArray extra = " /Root " + QByteArray::fromStdString(t.getKey("/Root").unparse()) + " /Prev " + QByteArray::number(prev);
    if (t.hasKey("/Info")) extra += " /Info " + QByteArray::fromStdString(t.getKey("/Info").unparse());
    if (t.hasKey("/ID")) extra += " /ID " + QByteArray::fromStdString(t.getKey("/ID").unparse());
    const qint64 xref = out.size();
    if (table) {
        out += "xref\n";
        for (const auto& [n, a] : at) out += QByteArray::number(n) + " 1\n" + QByteArray::number(a).rightJustified(10, '0') + " 00000 n \n";
        out += "trailer\n<< /Size " + QByteArray::number(size) + extra + " >>\n";
    } else {
        at[size] = xref;
        QByteArray rows, index;
        for (const auto& [n, a] : at) {
            rows += '\1';
            for (int k = 3; k >= 0; --k) rows += char((a >> (8 * k)) & 255);
            rows += QByteArray(2, '\0');
            index += QByteArray::number(n) + " 1 ";
        }
        out += QByteArray::number(size) + " 0 obj\n<< /Type /XRef /Size " + QByteArray::number(size + 1) + " /Index [" + index.trimmed() + "] /W [1 4 2]" + extra +
               " /Length " + QByteArray::number(rows.size()) + " >>\nstream\n" + rows + "\nendstream\nendobj\n";
    }
    out += "startxref\n" + QByteArray::number(xref) + "\n%%EOF\n";
    return out;
}

QByteArray merge(const QByteArray& before, const QByteArray& after, const QByteArray& password, const QMap<int, PageChange>& changes, QMap<int, How>* how) {
    const bool debug = qEnvironmentVariableIsSet("YERIA_DEBUG_PAGEEDIT");
    try {
        auto was = openPdf(before, password), now = openPdf(after, password);
        auto wasPages = QPDFPageDocumentHelper(*was).getAllPages(), nowPages = QPDFPageDocumentHelper(*now).getAllPages();
        // content streams used by several pages are not written over
        std::map<int, int> uses;
        for (auto& pg : nowPages) {
            QPDFObjectHandle c = pg.getObjectHandle().getKey("/Contents");
            if (c.isArray())
                for (int i = 0; i < c.getArrayNItems(); ++i) ++uses[c.getArrayItem(i).getObjectID()];
            else ++uses[c.getObjectID()];
        }
        std::map<int, QByteArray> written;  // objects to write anew
        int free = now->getTrailer().getKey("/Size").getIntValueAsInt();
        const bool whole = now->isEncrypted();  // (what is appended would have to be encrypted: written as a whole)
        for (const PageChange& c : changes) {
            How& h = (*how)[c.page];
            if (h == How::AsPdfium) continue;
            if (c.page >= int(wasPages.size()) || c.page >= int(nowPages.size())) return {};
            QPDFObjectHandle a = wasPages[size_t(c.page)].getObjectHandle(), b = nowPages[size_t(c.page)].getObjectHandle();
            const std::string src = contentOf(a);
            QPDFObjectHandle oldRes = resourcesOf(a);
            std::string content = src;
            // PDFium's streams for this page: its version of the old ones, then the new ones
            std::vector<QPDFObjectHandle> streams;
            QPDFObjectHandle bc = b.getKey("/Contents");
            if (bc.isArray())
                for (int i = 0; i < bc.getArrayNItems(); ++i) streams.push_back(bc.getArrayItem(i));
            else if (bc.isStream()) streams.push_back(bc);
            const int added = h == How::Unchanged ? 0 : c.newStreams;
            const int own = int(streams.size()) - added;
            const char* why = nullptr;
            QPDFObjectHandle newRes;
            std::map<std::string, std::map<std::string, std::string>> renamed;  // in the new streams: kind, name -> name
            std::map<size_t, std::string> ownFonts;                               // ... and the fonts of the page that belong at some places
            try {
                if (own < 0) throw std::runtime_error("the new objects were not found");
                if (h == How::Exact) {
                    // every new object must be in the new streams: one that PDFium wrote among the old
                    // content would be lost with it
                    std::string fresh;
                    for (size_t i = size_t(own); i < streams.size(); ++i) {
                        auto data = streams[i].getStreamData(qpdf_dl_generalized);
                        fresh.append(reinterpret_cast<const char*>(data->getBuffer()), data->getSize());
                        fresh += '\n';
                    }
                    const Parsed added = parse(*now, fresh, resourcesOf(b));
                    if (int(added.pieces.size()) != c.added) throw std::runtime_error("some new objects are among the old ones");
                    const Parsed p = parse(*was, src, oldRes);
                    std::map<int, std::string> names;
                    if (!c.images.isEmpty()) {  // what PDFium called the new pictures
                        const Parsed q = parse(*now, contentOf(b), resourcesOf(b));
                        for (auto it = c.images.cbegin(); it != c.images.cend(); ++it)
                            if (it.value() < int(q.pieces.size()) && q.pieces[size_t(it.value())].type == FPDF_PAGEOBJ_IMAGE) {
                                const Op& o = q.ops[size_t(q.pieces[size_t(it.value())].op)];
                                if (o.name == "Do") names[it.key()] = q.tokens[size_t(o.first)].o.getName();
                            }
                    }
                    auto out = rewrite(src, p, c, names, &why);
                    if (!out) throw std::runtime_error(why ? why : "?");
                    content = *out;
                    for (int j = 0; j < c.like.size() && j < int(added.pieces.size()); ++j) {
                        const Piece& it = added.pieces[size_t(j)];
                        if (c.like[j] < 0 || c.like[j] >= int(p.pieces.size()) || it.type != FPDF_PAGEOBJ_TEXT || it.fontToken < 0) continue;
                        const std::string& name = p.pieces[size_t(c.like[j])].font;
                        if (!name.empty()) ownFonts[added.tokens[size_t(it.fontToken)].at] = name;
                    }
                }
                // the page's own fonts and pictures by their own names, and those of the new objects
                Carrier carry(*now, whole, written);
                newRes = QPDFObjectHandle::newDictionary();
                for (const auto& [kind, v] : oldRes.getDictAsMap()) {
                    if (!v.isDictionary()) {
                        newRes.replaceKey(kind, carry(v));
                        continue;
                    }
                    // (a list of fonts may be an object of its own, which PDFium has changed)
                    QPDFObjectHandle list = QPDFObjectHandle::newDictionary();
                    for (const auto& [name, x] : v.getDictAsMap()) list.replaceKey(name, carry(x));
                    newRes.replaceKey(kind, list);
                }
                if (added > 0 || !c.images.isEmpty()) {
                    QPDFObjectHandle pd = resourcesOf(b);
                    for (const auto& [kind, v] : pd.getDictAsMap()) {
                        if (!v.isDictionary()) continue;
                        QPDFObjectHandle mine = newRes.getKey(kind);
                        if (mine.isNull()) mine = QPDFObjectHandle::newDictionary();
                        else if (!mine.isDictionary()) continue;
                        else mine = mine.shallowCopy();
                        for (const auto& [name, x] : v.getDictAsMap()) {
                            if (!mine.hasKey(name)) mine.replaceKey(name, x);
                            else if (x.isIndirect() ? mine.getKey(name).getObjGen() != x.getObjGen() : mine.getKey(name).unparse() != x.unparse()) {
                                // PDFium gave a new font the name of one that the page still uses
                                if (!c.images.isEmpty()) throw std::runtime_error("two resources of one name");
                                std::string other = name;
                                for (int k = 1; mine.hasKey(other) || v.hasKey(other); ++k) other = name + "y" + std::to_string(k);
                                mine.replaceKey(other, x);
                                renamed[kind][name] = other;
                            }
                        }
                        newRes.replaceKey(kind, mine);
                    }
                }
            } catch (const std::exception& e) {
                if (debug) fprintf(stderr, "page %d: %s\n", c.page + 1, e.what());
                h = How::AsPdfium;
                continue;
            }
            // ---- write it: over PDFium's version of the old content, when no other page uses it
            const QByteArray packed = qCompress(reinterpret_cast<const uchar*>(content.data()), qsizetype(content.size()), 6).mid(4);
            int id = 0;
            for (int i = 0; i < own; ++i) {
                const int n = streams[size_t(i)].getObjectID();
                if (n <= 0 || uses[n] != 1) continue;
                if (!id) id = n;
                else if (!whole) written[n] = "<< /Length 0 >>\nstream\n\nendstream";
            }
            QPDFObjectHandle list = QPDFObjectHandle::newArray();
            int extra = 0;
            if (whole) {
                QPDFObjectHandle st = QPDFObjectHandle::newStream(now.get(), content);
                list.appendItem(st);
            } else {
                if (!id) id = free++;
                written[id] = "<< /Length " + QByteArray::number(packed.size()) + " /Filter /FlateDecode >>\nstream\n" + packed + "\nendstream";
            }
            if (renamed.empty() && ownFonts.empty()) {
                for (int i = own; i < int(streams.size()) && added > 0; ++i) list.appendItem(streams[size_t(i)]);
            } else {
                const std::string fresh = withNames(*now, streams, own, renamed, ownFonts);
                if (whole) list.appendItem(QPDFObjectHandle::newStream(now.get(), fresh));
                else {
                    extra = free++;
                    const QByteArray z = qCompress(reinterpret_cast<const uchar*>(fresh.data()), qsizetype(fresh.size()), 6).mid(4);
                    written[extra] = "<< /Length " + QByteArray::number(z.size()) + " /Filter /FlateDecode >>\nstream\n" + z + "\nendstream";
                }
            }
            if (whole) {
                b.replaceKey("/Contents", list);
                b.replaceKey("/Resources", newRes);
            } else {
                QPDFObjectHandle d = b.shallowCopy();
                d.removeKey("/Contents");
                d.replaceKey("/Resources", newRes);
                std::string refs = "[ " + std::to_string(id) + " 0 R";
                for (int i = 0; i < list.getArrayNItems(); ++i) refs += " " + list.getArrayItem(i).unparse();
                if (extra) refs += " " + std::to_string(extra) + " 0 R";
                std::string body = d.unparse();  // "<< ... >>"
                body = body.substr(0, body.rfind(">>")) + "/Contents " + refs + " ] >>";
                written[b.getObjectID()] = QByteArray::fromStdString(body);
            }
        }
        if (whole) {
            QPDFWriter w(*now);
            w.setOutputMemory();
            w.write();
            auto buf = w.getBufferSharedPointer();
            return QByteArray(reinterpret_cast<const char*>(buf->getBuffer()), qsizetype(buf->getSize()));
        }
        return written.empty() ? after : append(after, *now, written);
    } catch (const std::exception& e) {
        if (debug) fprintf(stderr, "merge: %s\n", e.what());
        return {};
    }
}

QVector<int> letterCounts(const QByteArray& bytes, const QByteArray& password, int page, FPDF_PAGE p) {
    QVector<int> out;
    try {
        auto pdf = openPdf(bytes, password);
        auto pages = QPDFPageDocumentHelper(*pdf).getAllPages();
        if (page < 0 || page >= int(pages.size())) return out;
        QVector<PageChange::Object> objects;
        for (int k = 0; k < FPDFPage_CountObjects(p); ++k) objects << describe(FPDFPage_GetObject(p, k));
        QPDFObjectHandle pg = pages[size_t(page)].getObjectHandle();
        const Parsed q = parse(*pdf, contentOf(pg), resourcesOf(pg));
        if (mismatch(q, objects)) return out;
        for (const Piece& s : q.pieces) {
            const Op& o = q.ops[size_t(s.op)];
            out << (s.type == FPDF_PAGEOBJ_TEXT && o.count > 0 ? lettersIn(q.tokens[size_t(o.first + o.count - 1)].o, s.codeBytes) : 0);
        }
    } catch (const std::exception&) {
        out.clear();
    }
    return out;
}

QStringList unmatchedPages(PdfDocument& doc) {
    QStringList out;
    try {
        const QByteArray bytes = doc.saveToBytes();
        auto pdf = openPdf(bytes, doc.password());
        auto pages = QPDFPageDocumentHelper(*pdf).getAllPages();
        for (int i = 0; i < int(pages.size()) && i < doc.pageCount(); ++i) {
            QVector<PageChange::Object> objects;
            {
                YERIA_PDFIUM_LOCK;
                FPDF_PAGE p = doc.core()->page(i);
                for (int k = 0; p && k < FPDFPage_CountObjects(p); ++k) objects << describe(FPDFPage_GetObject(p, k));
                doc.core()->closePage(i);
            }
            QPDFObjectHandle pg = pages[size_t(i)].getObjectHandle();
            const Parsed p = parse(*pdf, contentOf(pg), resourcesOf(pg));
            if (const char* why = mismatch(p, objects)) {
                int k = 0;
                while (k < objects.size() && k < int(p.pieces.size()) && p.pieces[size_t(k)].type == objects[k].type) ++k;
                out << QStringLiteral("page %1: %2 (%3, PDFium %4; from object %5)").arg(i + 1).arg(QLatin1String(why)).arg(p.pieces.size()).arg(objects.size()).arg(k);
            }
        }
    } catch (const std::exception& e) {
        out << QString::fromUtf8(e.what());
    }
    return out;
}

}  // namespace pagecontent
}  // namespace yeria
