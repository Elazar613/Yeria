#include "core/Compose.h"
#include "core/ComposeTree.h"

#include "core/Accessibility.h"
#include "core/Drawing.h"
#include "core/FontRights.h"
#include "core/PdfDocument.h"
#include "core/QpdfTools.h"

#include <qpdf/Buffer.hh>
#include <qpdf/QPDF.hh>
#include <qpdf/QPDFObjectHandle.hh>
#include <qpdf/QPDFPageDocumentHelper.hh>
#include <qpdf/QPDFPageObjectHelper.hh>
#include <qpdf/QPDFWriter.hh>

#include <QBuffer>
#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QFontDatabase>
#include <QGlyphRun>
#include <QRawFont>
#include <QHash>
#include <QImageReader>
#include <QPageSize>
#include <QPainter>
#include <QPainterPath>
#include <QPdfWriter>
#include <QRegularExpression>
#include <QTextLayout>

#include <algorithm>
#include <cmath>
#include <functional>

namespace yeria::compose {

namespace tree {

// key=value key="two words" flag :
Opts parseOpts(const QString& s) {
    Opts o;
    static const QRegularExpression re(QStringLiteral("([A-Za-z][\\w-]*)(?:=(?:\"([^\"]*)\"|(\\S+)))?"));
    for (auto it = re.globalMatch(s); it.hasNext();) {
        const auto m = it.next();
        o.insert(m.captured(1), m.hasCaptured(2) ? m.captured(2) : m.hasCaptured(3) ? m.captured(3) : QStringLiteral("yes"));
    }
    return o;
}
bool yes(const QString& v, bool other) { return v.isEmpty() ? other : v == QLatin1String("yes") || v == QLatin1String("true") || v == QLatin1String("1") || v == QString::fromUtf8("כן"); }
}  // namespace tree

namespace {

constexpr char kSourceName[] = "yeria-document.txt";
constexpr char kPicture[] = "yeria-picture-";  // the pictures of the source are kept beside it
constexpr int kDpi = 1440;                 // of the paper while it is typeset: a point is 20 units
constexpr double U = kDpi / 72.0;
double mm(double v) { return v / 25.4 * kDpi; }

using tree::Block;
using tree::Cell;
using tree::Look;
using tree::Opts;
using tree::parseOpts;
using tree::Span;
using tree::Spans;
using tree::yes;

double length(const QString& s, double other = 0) {  // "40mm", "4cm", "12pt", "40": millimetres; in units
    static const QRegularExpression re(QStringLiteral("^\\s*([\\d.]+)\\s*(mm|cm|pt)?\\s*$"));
    const auto m = re.match(s);
    if (!m.hasMatch()) return other;
    const double v = m.captured(1).toDouble();
    return m.captured(2) == QLatin1String("pt") ? v * U : m.captured(2) == QLatin1String("cm") ? mm(v * 10) : mm(v);
}

// Is what stands between { and } really options, and not words in braces?
bool likeOpts(const QString& s) {
    static const QRegularExpression re(QStringLiteral("^\\s*(?:[A-Za-z][\\w-]*(?:=(?:\"[^\"]*\"|[^\\s\"]\\S*))?\\s*)+$"));
    return re.match(s).hasMatch();
}

bool isHebrew(QChar c) { return c.direction() == QChar::DirR || c.direction() == QChar::DirAL; }
bool hasHebrew(const QString& s) { return std::any_of(s.begin(), s.end(), isHebrew); }

// ------------------------------------------------------------------ the text, read
class Reader {
public:
    Reader(const QString& source, QVector<Problem>& problems) : m_lines(source.split('\n')), m_bad(problems) {
        for (QString& l : m_lines)
            if (l.endsWith('\r')) l.chop(1);
    }
    Opts settings() {
        Opts o;
        while (m_i < m_lines.size() && m_lines[m_i].trimmed().isEmpty()) ++m_i;
        if (m_i >= m_lines.size() || m_lines[m_i].trimmed() != QLatin1String("---")) return o;
        for (++m_i; m_i < m_lines.size(); ++m_i) {
            const QString l = m_lines[m_i];
            if (l.trimmed() == QLatin1String("---")) return ++m_i, o;
            const qsizetype c = l.indexOf(':');
            if (c > 0) o.insert(l.left(c).trimmed().toLower(), l.mid(c + 1).trimmed());
            else if (!l.trimmed().isEmpty()) problem(QCoreApplication::translate("Compose", "a setting is written \"name: value\""));
        }
        return o;
    }

    QVector<Block> blocks(bool inGroup = false) {
        QVector<Block> out;
        Opts next;  // {...} on a line of its own
        QStringList para;
        int paraLine = 0;
        auto flush = [&] {
            if (para.isEmpty()) return;
            Block b;
            b.line = paraLine;
            b.spans = inlineOf(para.join('\n'));
            b.opts = std::exchange(next, {});
            out << b;
            para.clear();
        };
        static const QRegularExpression heading(QStringLiteral("^(#{1,4})\\s+(.*?)\\s*(?:\\{([^{}]*)\\})?$")),
            item(QStringLiteral("^(\\s*)([-•]|\\d{1,3}[.)]|\\(\\d{1,3}\\)|[\\x{05D0}-\\x{05EA}]{1,3}[.)]|[a-zA-Z][.)])\\s+(.*)$")),
            picture(QStringLiteral("^!\\[([^\\]]*)\\]\\(([^)]*)\\)\\s*(?:\\{([^{}]*)\\})?$")), pictureAndMore(QStringLiteral("^(!\\[[^\\]]*\\]\\([^)]*\\)\\s*(?:\\{[^{}]*\\})?)\\s*(\\S.*)$")), moreAndPicture(QStringLiteral("^([^!|#].*?)\\s*((?<!\\\\)!\\[[^\\]\\\\]*\\]\\([^)]+\\.(?:png|jpe?g|bmp|gif|tiff?|webp|svg)\\).*)$"), QRegularExpression::CaseInsensitiveOption),
            fence(QStringLiteral("^```\\s*(\\w+)\\s*(?:\\{(.*)\\})?$")),
            group(QStringLiteral("^:::\\s*(\\w+)\\s*(.*)$")), command(QStringLiteral("^\\[(toc|space|lines|columns)(?:\\s+([^\\]]+))?\\]$"));
        for (; m_i < m_lines.size(); ++m_i) {
            const QString raw = m_lines[m_i], l = raw.trimmed();
            if (l.isEmpty()) {
                flush();
                continue;
            }
            if (l == QLatin1String(":::")) {
                flush();
                if (inGroup) return out;
                problem(QCoreApplication::translate("Compose", "\":::\" closes something that was not opened"));
                continue;
            }
            if (l.startsWith('{') && l.endsWith('}') && l.indexOf('}') == l.size() - 1 && !isObject(l) && likeOpts(l.mid(1, l.size() - 2))) {
                flush();
                next = parseOpts(l.mid(1, l.size() - 2));
                continue;
            }
            Block b;
            b.line = m_i + 1;
            if (const auto m = heading.match(l); m.hasMatch()) {
                flush();
                b.kind = Block::Heading;
                b.level = int(m.captured(1).size());
                b.spans = inlineOf(m.captured(2).replace(QLatin1String("<br>"), QLatin1String("\\\n")));
                b.opts = std::exchange(next, {});
                const Opts own = parseOpts(m.captured(3));
                for (auto it = own.begin(); it != own.end(); ++it) b.opts.insert(it.key(), it.value());
            } else if (l == QLatin1String("---page---")) flush(), b.kind = Block::PageBreak;
            else if (l == QLatin1String("---")) flush(), b.kind = Block::Rule, b.opts = std::exchange(next, {});
            else if (const auto m = command.match(l); m.hasMatch()) {
                flush();
                b.kind = m.captured(1) == QLatin1String("toc") ? Block::Toc : m.captured(1) == QLatin1String("space") ? Block::Space : m.captured(1) == QLatin1String("lines") ? Block::Lines : Block::Columns;
                b.text = m.captured(2).trimmed();
                b.opts = std::exchange(next, {});
            } else if (const auto m = picture.match(l); m.hasMatch()) {
                flush();
                b.kind = Block::Picture;
                b.text = m.captured(2);
                b.opts = parseOpts(m.captured(3));
                if (!m.captured(1).isEmpty()) b.opts.insert(QStringLiteral("caption"), m.captured(1));
            } else if (const auto m = pictureAndMore.match(l); m.hasMatch()) {  // words after a picture are the next paragraph
                flush();
                m_lines[m_i] = m.captured(1);
                m_lines.insert(m_i + 1, m.captured(2));
                --m_i;
                continue;
            } else if (const auto m = moreAndPicture.match(l); m.hasMatch() && !l.startsWith('|')) {  // and words before it end their paragraph
                m_lines[m_i] = m.captured(1);
                m_lines.insert(m_i + 1, m.captured(2));
                --m_i;
                continue;
            } else if (const auto m = fence.match(l); m.hasMatch()) {
                flush();
                b.kind = Block::Drawing;
                b.opts = parseOpts(m.captured(2));
                QStringList code;
                for (++m_i; m_i < m_lines.size() && m_lines[m_i].trimmed() != QLatin1String("```"); ++m_i) code << m_lines[m_i];
                if (m_i >= m_lines.size()) bad(b.line, QCoreApplication::translate("Compose", "this drawing is not closed with ```"));
                b.text = code.join('\n');
            } else if (l.startsWith(QLatin1String("$$"))) {
                flush();
                b.kind = Block::Formula;
                b.opts = std::exchange(next, {});
                QString t = l.mid(2);
                while (!t.contains(QLatin1String("$$")) && m_i + 1 < m_lines.size() && !m_lines[m_i + 1].trimmed().isEmpty()) t += '\n' + m_lines[++m_i];
                b.text = t.section(QStringLiteral("$$"), 0, 0).trimmed();
            } else if (const auto m = group.match(l); m.hasMatch()) {
                flush();
                b.kind = Block::Group;
                b.text = m.captured(1);
                QString title = m.captured(2);
                if (const qsizetype k = title.indexOf('{'); k >= 0 && title.endsWith('}')) {
                    b.opts = parseOpts(title.mid(k + 1).chopped(1));
                    title = title.left(k).trimmed();
                }
                b.spans = title.isEmpty() ? Spans() : inlineOf(title);
                ++m_i;
                b.children = blocks(true);
                if (m_i >= m_lines.size()) bad(b.line, QCoreApplication::translate("Compose", "this part is not closed with \":::\""));
            } else if (l.startsWith('|')) {
                flush();
                table(b);
                b.opts = std::exchange(next, {});
            } else if (const auto m = item.match(raw); m.hasMatch() && (para.isEmpty() || !m.captured(1).isEmpty() || m.captured(2) == QLatin1String("-") || para.isEmpty())) {
                flush();
                b.kind = Block::Item;
                b.level = int(m.captured(1).size()) / 2;
                b.text = m.captured(2);
                b.opts = std::exchange(next, {});
                QString t = m.captured(3);
                // lines that go on, set a little inside
                while (m_i + 1 < m_lines.size() && m_lines[m_i + 1].startsWith(QLatin1String("  ")) && !m_lines[m_i + 1].trimmed().isEmpty() && !item.match(m_lines[m_i + 1]).hasMatch()) t += '\n' + m_lines[++m_i].trimmed();
                static const QRegularExpression named(QStringLiteral("\\s*\\{([^{}]*\\bid=[^{}]*)\\}\\s*$"));
                if (const auto n = named.match(t); n.hasMatch() && likeOpts(n.captured(1))) {
                    const Opts own = parseOpts(n.captured(1));
                    for (auto it = own.begin(); it != own.end(); ++it) b.opts.insert(it.key(), it.value());
                    t = t.left(n.capturedStart());
                }
                b.spans = inlineOf(t);
            } else {
                if (para.isEmpty()) paraLine = m_i + 1;
                para << l;
                continue;
            }
            out << b;
        }
        flush();
        return out;
    }

    Spans inlineOf(const QString& text) {
        Spans out;
        Look look;
        QVector<Look> stack;
        QString cur, link;
        auto flush = [&] {
            if (cur.isEmpty()) return;
            Span s;
            s.text = cur;
            s.look = look;
            s.link = link;
            out << s;
            cur.clear();
        };
        auto add = [&](Span::Kind k, const QString& t, const Opts& o = {}) {
            flush();
            Span s;
            s.kind = k;
            s.text = t;
            s.opts = o;
            s.look = look;
            out << s;
        };
        // the place where a formula that begins here ends ("5$ or 10$" are sums of money)
        auto formulaEnd = [&](int from) {
            if (from + 1 >= text.size() || text[from + 1].isSpace() || text[from + 1] == '$' || (from > 0 && text[from - 1].isDigit())) return -1;
            for (qsizetype e = text.indexOf('$', from + 1); e > 0; e = text.indexOf('$', e + 1))
                if (!text[e - 1].isSpace() && !(e + 1 < text.size() && text[e + 1].isDigit())) return int(e);
            return -1;
        };
        auto letterAt = [&](int k) { return k >= 0 && k < text.size() && text[k].isLetterOrNumber(); };
        auto spaceAt = [&](int k) { return k < 0 || k >= text.size() || text[k].isSpace(); };
        for (int i = 0; i < text.size(); ++i) {
            const QChar c = text[i];
            const QStringView rest = QStringView(text).mid(i);
            if (c == '\\' && i + 1 < text.size()) {
                const QChar n = text[i + 1];
                if (n == '\n') add(Span::Break, {}), ++i;
                else if (n.unicode() < 0x80 && !n.isLetterOrNumber() && !n.isSpace()) cur += n, ++i;
                else cur += c;  // (C:\Users)
            } else if (c == '\n') cur += ' ';
            else if (c == '_' && rest.startsWith(QLatin1String("___"))) {  // a line to write on, drawn by hand
                while (i < text.size() && text[i] == '_') cur += text[i++];
                --i;
            } else if (rest.startsWith(QLatin1String("**")) && (look.bold || text.indexOf(QLatin1String("**"), i + 2) > i + 2)) flush(), look.bold = !look.bold, ++i;
            else if (rest.startsWith(QLatin1String("__")) && (look.underline || text.indexOf(QLatin1String("__"), i + 2) > i + 2)) flush(), look.underline = !look.underline, ++i;
            else if (c == '*' && (look.italic ? !spaceAt(i - 1) : !letterAt(i - 1) && !spaceAt(i + 1) && text.indexOf('*', i + 2) > 0)) flush(), look.italic = !look.italic;
            else if (const int e = c == '$' ? formulaEnd(i) : -1; e > 0) {
                add(Span::Math, text.mid(i + 1, e - i - 1));
                i = e;
            } else if (rest.startsWith(QLatin1String("^["))) {
                int depth = 0;
                qsizetype e = i + 1;
                for (; e < text.size(); ++e) {
                    if (text[e] == '[') ++depth;
                    if (text[e] == ']' && --depth == 0) break;
                }
                if (e >= text.size()) {  // it swallows nothing
                    problem(QCoreApplication::translate("Compose", "a footnote is opened with ^[ and not closed with ]"));
                    cur += c;
                    continue;
                }
                add(Span::Note, text.mid(i + 2, e - i - 2));
                i = int(e);
            } else if (rest.startsWith(QLatin1String("[[")) && text.indexOf(QLatin1String("]]"), i) > i + 2) {
                const qsizetype e = text.indexOf(QLatin1String("]]"), i);
                flush();
                Span s;
                s.text = QStringLiteral("?");
                s.look = look;
                s.ref = text.mid(i + 2, e - i - 2).trimmed();
                out << s;
                i = int(e) + 1;
            } else if (c == '[' && link.isEmpty()) {
                static const QRegularExpression re(QStringLiteral("^\\[([^\\]]+)\\]\\((#[^)]+|https?://[^)\\s]+|mailto:[^)\\s]+)\\)"));
                const auto m = re.matchView(rest);
                if (!m.hasMatch()) {
                    cur += c;
                    continue;
                }
                flush();
                link = m.captured(2);
                cur = m.captured(1);
                flush();
                link.clear();
                i += int(m.capturedLength()) - 1;
            } else if (c == '{') {
                const qsizetype e = text.indexOf('}', i);
                if (e < 0) {
                    cur += c;
                    continue;
                }
                const QString in = text.mid(i + 1, e - i - 1).trimmed();
                if (in == QLatin1String("/")) {
                    flush();
                    if (!stack.isEmpty()) look = stack.takeLast();
                } else if (isObject('{' + in + '}')) add(Span::Object, in.section(' ', 0, 0), parseOpts(in.section(' ', 1)));
                else if (!likeOpts(in)) {
                    cur += c;
                    continue;
                } else {
                    flush();
                    stack << look;
                    const Opts o = parseOpts(in);
                    if (o.contains(QStringLiteral("size"))) look.size = o[QStringLiteral("size")].toDouble();
                    if (o.contains(QStringLiteral("color"))) look.color = QColor(o[QStringLiteral("color")]);
                    if (o.contains(QStringLiteral("font"))) look.font = o[QStringLiteral("font")];
                    if (o.contains(QStringLiteral("b"))) look.bold = yes(o[QStringLiteral("b")]), look.light = !look.bold;
                    if (o.contains(QStringLiteral("u"))) look.underline = yes(o[QStringLiteral("u")]);
                    if (o.contains(QStringLiteral("i"))) look.italic = yes(o[QStringLiteral("i")]);
                }
                i = int(e);
            } else cur += c;
        }
        flush();
        return out;
    }

private:
    static bool isObject(const QString& l) {
        static const QRegularExpression re(QStringLiteral("^\\{(field|check|digits|line|cell|gap)\\b(?!=)"));
        return re.match(l).hasMatch();
    }
    void problem(const QString& t) { bad(m_i + 1, t); }
    void bad(int line, const QString& t) { m_bad << Problem{line, t}; }

    void table(Block& b) {
        b.kind = Block::Table;
        for (; m_i < m_lines.size() && m_lines[m_i].trimmed().startsWith('|'); ++m_i) {
            const QString l = m_lines[m_i].trimmed();
            QStringList cells;
            QString cur;
            int depth = 0;
            bool math = false;
            for (int i = 1; i < l.size(); ++i) {  // "|" inside braces or a formula is not a border
                const QChar c = l[i];
                if (c == '\\' && i + 1 < l.size()) {
                    cur += l.mid(i, 2);
                    ++i;
                    continue;
                }
                if (c == '$') math = !math;
                if (c == '{') ++depth;
                if (c == '}') --depth;
                if (c == '|' && depth <= 0 && !math) {
                    cells << cur.trimmed();
                    cur.clear();
                } else cur += c;
            }
            if (!cur.trimmed().isEmpty()) cells << cur.trimmed();
            static const QRegularExpression under(QStringLiteral("^:?-+:?$"));
            if (!cells.isEmpty() && std::all_of(cells.begin(), cells.end(), [&](const QString& c) { return under.match(c).hasMatch(); })) {
                b.headRows = int(b.rows.size());
                b.columnAligns.clear();
                for (const QString& c : cells) b.columnAligns += c.startsWith(':') && c.endsWith(':') ? 'c' : c.endsWith(':') ? 'e' : c.startsWith(':') ? 's' : ' ';
                continue;
            }
            QVector<Cell> row;
            for (QString c : std::as_const(cells)) {
                Cell cell;
                if (c.startsWith(QLatin1String("{:"))) {
                    const qsizetype e = c.indexOf('}');
                    cell.opts = parseOpts(c.mid(2, e - 2));
                    c = c.mid(e + 1).trimmed();
                }
                cell.cols = std::max(1, cell.opts.value(QStringLiteral("cols"), QStringLiteral("1")).toInt());
                cell.rows = std::max(1, cell.opts.value(QStringLiteral("rows"), QStringLiteral("1")).toInt());
                c.replace(QLatin1String("<br>"), QLatin1String("\\\n"));
                cell.spans = inlineOf(c);
                row << cell;
            }
            b.rows << row;
            b.rowLines << m_i + 1;
        }
        --m_i;
    }

    QStringList m_lines;
    QVector<Problem>& m_bad;
    int m_i = 0;
};

QString plainOf(const Spans& spans) {
    QString s;
    for (const Span& x : spans) s += x.kind == Span::Text ? x.text : x.kind == Span::Math ? drawing::formulaAsText(x.text) : x.kind == Span::Break ? QStringLiteral(" ") : QString();
    return s.simplified();
}

// ------------------------------------------------------------------ foreign words inside Hebrew
// "V 5" would be read for "5 V": a number and its unit, and foreign words one after the other, are one piece that is
// read from the left. Such pieces are marked with the signs that Unicode has for it (they are not seen).
constexpr QChar kLri(0x2066), kPdi(0x2069);

QString glued(QString t) {
    static const QRegularExpression unit(QStringLiteral("(?<=\\d) (?=(?:[pnµmkMG]?(?:V|A|Ω|F|Hz|W|H|s|m|g|B|Ah)|cm|km|kg|°C|°F|dB|%|₪|€)(?![A-Za-z0-9]))"));
    return t.replace(unit, QString(QChar(0x00A0)));
}

QString isolated(const QString& t) {
    if (!hasHebrew(t)) return t;
    static const QRegularExpression piece(QStringLiteral("[A-Za-z0-9µΩ°±−+=×÷·≈≤≥<>½⅓⅔√π∞→%#@&][A-Za-z0-9µΩ°±−+=×÷·≈≤≥<>½⅓⅔√π∞→%–./'’_:,\\-#@&?~\\x{00A0}\\x{2060} ()]*[A-Za-z0-9µΩ°%)½⅓⅔∞+/]")),
        foreign(QStringLiteral("[A-Za-zµΩ°=<>≈≤≥×÷±−+@]|\\d–\\d")), glued(QStringLiteral("[\\x{05D0}-\\x{05EA}]-$"));
    QString out;
    qsizetype at = 0;
    for (auto it = piece.globalMatch(t); it.hasNext();) {
        const auto m = it.next();
        QString g = m.captured();
        qsizetype a = m.capturedStart();
        if (a < at || !foreign.match(g).hasMatch()) continue;  // a plain number stands well by itself
        while (g.count(')') > g.count('(')) g.chop(1);
        if (g.count('(') > g.count(')')) g = g.left(g.lastIndexOf('('));
        g = g.trimmed();
        while (!g.isEmpty() && QStringLiteral(",:.").contains(g.back())) g.chop(1);
        if (g.isEmpty()) continue;
        out += QStringView(t).mid(at, a - at);
        out += kLri + g + kPdi;
        at = a + g.size();
    }
    return out + QStringView(t).mid(at);
}

// ------------------------------------------------------------------ what is put on the pages
struct Registry {  // what the pages have besides ink
    struct Link {
        int page;
        QRectF rect;
        QString target, text;
    };
    struct Field {
        int page;
        QRectF rect;
        QString kind;
        Opts opts;
        double size;  // of the words typed there, points
    };
    struct Head {
        int page;
        double y;
        int level;
        QString text, id;
    };
    struct Tag {      // what a place on a page is, for people who do not see it
        int page;
        QRectF rect;
        QString type;  // P, H1, LI, TH, TD, Figure ...
        int id = 0;    // of the paragraph, the item, the table
        int row = 0;
        QString alt;
    };
    QVector<Link> links;
    QVector<Field> fields;
    QVector<Head> heads, anchors;  // (anchors: named items)
    QVector<Tag> tags;
    QVector<Place> places;
    int page = 0;
};

struct Note {
    int number = 0;
    QString text;
};

// One line of text, one row of a table, a picture: what is not divided between pages
struct Piece {
    double h = 0, before = 0, after = 0;
    bool keep = false;    // with the one after it
    bool breaks = false;  // a new page begins here
    int columns = 0;      // from here on (0: as before)
    QString tag, alt;     // what it is (Registry::Tag)
    int tagId = 0;
    int line = 0;
    QString chapter;      // it begins one
    QVector<Note> notes;
    std::shared_ptr<Piece> head;  // of the table that it belongs to: said again on a new page
    std::function<void(QPainter&, double x, double y, Registry&)> draw;
};
using Pieces = QVector<Piece>;

struct Style {
    QString family;
    double size = 11;      // points
    double leading = 1.45;
    bool bold = false, italic = false, justify = false;
    QColor color = Qt::black;
    char align = 's';      // s start, e end, c centre
    double before = 0, after = 6;  // points
    double indent = 0;     // of the first line, units
    bool asPage = false;   // read in the direction of the page, whatever is in it ("1.")
};

class Typesetter {
public:
    Typesetter(const QString& source, const Options& o, Result& r) : m_o(o), m_r(r) {
        Reader reader(source, r.problems);
        m_set = reader.settings();
        m_blocks = reader.blocks();
        if (yes(m_set.value(QStringLiteral("clauses")))) numberClauses(m_blocks);
        for (const auto& c : std::as_const(m_clauses))
            if (!c.id.isEmpty()) m_numberOf.insert(c.id, c.number);
        resolve(m_blocks);
        const QString lang = m_set.value(QStringLiteral("lang"));
        m_rtl = lang.isEmpty() ? hasHebrew(source) : lang.startsWith(QLatin1String("he")) || lang.startsWith(QLatin1String("ar")) || lang.startsWith(QLatin1String("yi"));
        page();
        m_accent = QColor(m_set.value(QStringLiteral("accent"), QStringLiteral("#1f4e9e")));
        if (!m_accent.isValid()) m_accent = QColor("#1f4e9e");
        const QStringList usual = m_rtl ? QStringList{QStringLiteral("David"), QStringLiteral("David Libre"), QStringLiteral("Times New Roman")} : QStringList{QStringLiteral("Cambria"), QStringLiteral("Times New Roman")};
        const auto have = std::find_if(usual.begin(), usual.end(), [](const QString& f) { return QFontDatabase::hasFamily(f); });
        m_body.family = family(QStringLiteral("font"), have == usual.end() ? QFont().family() : *have);
        m_body.size = number(QStringLiteral("size"), 12);
        m_body.leading = number(QStringLiteral("leading"), 1.45);
        m_body.justify = yes(m_set.value(QStringLiteral("justify")), true);
        m_body.after = number(QStringLiteral("space"), 6);
        m_body.indent = length(m_set.value(QStringLiteral("indent")));
        m_headFont = family(QStringLiteral("heading-font"), m_body.family);
        m_note = m_body;
        m_note.family = family(QStringLiteral("note-font"), m_body.family);
        m_note.size = number(QStringLiteral("note-size"), m_body.size * 0.82);
        m_note.leading = std::max(1.2, m_body.leading * 0.92);
        m_note.after = 1.5;
        m_note.indent = 0;
        m_hebrewNumbers = m_set.value(QStringLiteral("numbers")) == QString::fromUtf8("א");
        m_hebrewNotes = m_set.value(QStringLiteral("notes")) == QString::fromUtf8("א");
    }

    Opts settings() const { return m_set; }
    bool rtl() const { return m_rtl; }
    const Registry& registry() const { return m_reg; }
    QSizeF paper() const { return m_paper; }
    const QMap<QString, QString>& pictures() const { return m_pictures; }
    const QVector<Clause>& clauses() const { return m_clauses; }

    QByteArray run() {
        QByteArray out;
        // the contents page has to know where everything is: the document is typeset until the numbers do not change
        for (int pass = 0; pass < 4; ++pass) {
            const auto was = m_pageOf;
            out = once();
            if (out.isEmpty()) return out;
            m_pageOf.clear();
            for (const auto& h : std::as_const(m_reg.heads)) m_pageOf << h.page;
            const bool hasToc = m_hasToc || m_total != m_lastTotal;
            m_lastTotal = m_total;
            if (!hasToc || (pass > 0 && was == m_pageOf)) break;
        }
        return out;
    }

private:
    // ---------------------------------------------------------------- the clauses of a contract
    void numberClauses(QVector<Block>& blocks) {
        static const QRegularExpression digits(QStringLiteral("^\\d{1,3}[.)]$"));
        for (Block& b : blocks) {
            if (b.kind == Block::Group) numberClauses(b.children);
            const bool heading = b.kind == Block::Heading && b.level == 1 && !yes(b.opts.value(QStringLiteral("quiet")));
            if (b.kind == Block::Heading && b.level == 1 && !heading) {  // an appendix: its items are 1, 2, 3
                m_clauseBase = std::max(m_clauseBase, m_counts[0]);
                for (int& k : m_counts) k = 0;
            }
            if (!heading && !(b.kind == Block::Item && digits.match(b.text).hasMatch())) continue;
            Clause c;
            c.line = b.line;
            c.text = plainOf(b.spans);
            c.id = b.opts.value(QStringLiteral("id"));
            if (heading) {
                m_counts[0] = std::max(m_counts[0], m_clauseBase) + 1;
                m_counts[1] = m_counts[2] = m_counts[3] = m_counts[4] = 0;
                c.number = QString::number(m_counts[0]);
                Span n;
                n.text = c.number + QStringLiteral(". ");
                b.spans.prepend(n);
            } else {
                const int lv = std::clamp(b.level, 0, 3) + 1;
                ++m_counts[lv];
                for (int k = lv + 1; k < 5; ++k) m_counts[k] = 0;
                QStringList parts;
                for (int k = m_counts[0] > 0 ? 0 : 1; k <= lv; ++k) parts << QString::number(std::max(1, m_counts[k]));
                c.number = parts.join('.');
                c.level = int(parts.size()) - 1;
                b.text = c.number + '.';
                b.opts.insert(QStringLiteral("clause"), m_counts[0] > 0 ? QStringLiteral("headed") : QStringLiteral("yes"));
            }
            m_clauses << c;
        }
    }
    void resolve(Spans& spans, int line) {
        for (Span& s : spans) {
            if (s.ref.isEmpty()) continue;
            if (m_numberOf.contains(s.ref)) {
                s.text = m_numberOf[s.ref];
                s.link = '#' + s.ref;
            } else if (!m_lost.contains(s.ref)) {
                m_lost.insert(s.ref);
                m_r.problems << Problem{line, QCoreApplication::translate("Compose", "a clause is mentioned here and is not there: %1").arg(s.ref)};
            }
        }
    }
    void resolve(QVector<Block>& blocks) {
        for (Block& b : blocks) {
            resolve(b.spans, b.line);
            for (int r = 0; r < b.rows.size(); ++r)
                for (Cell& c : b.rows[r]) resolve(c.spans, b.rowLines.value(r, b.line));
            resolve(b.children);
        }
    }

    // ---------------------------------------------------------------- settings
    double number(const QString& key, double other) const {
        bool ok = false;
        const double v = m_set.value(key).toDouble(&ok);
        return ok && v > 0 ? v : other;
    }
    QString family(const QString& key, const QString& other) {
        const QString f = m_set.value(key);
        if (f.isEmpty()) return other;
        if (QFontDatabase::hasFamily(f)) return f;
        m_r.problems << Problem{1, QCoreApplication::translate("Compose", "the font \"%1\" is not on this computer; \"%2\" is used").arg(f, other)};
        return other;
    }
    void page() {
        const tree::Paper p = tree::paper(m_set);
        m_paper = p.size;
        m_area = QRectF(QPointF(), m_paper * U).marginsRemoved(p.margins * U);
    }

    QFont fontOf(const Style& st, const Look& k = {}) const {
        QFont f(k.font.isEmpty() || !QFontDatabase::hasFamily(k.font) ? st.family : k.font);
        f.setBold((st.bold && !k.light) || k.bold);
        f.setItalic(st.italic || k.italic);
        f.setHintingPreference(QFont::PreferNoHinting);
        f = embeddable(f);
        f.setPointSizeF(std::clamp(k.size > 0 ? k.size : st.size, 1.0, 400.0));
        f.setUnderline(k.underline);
        return f;
    }

    QString pageName(int n) const { return m_hebrewNumbers ? hebrewNumber(n) : QString::number(n); }
    QString noteName(int n) const { return m_hebrewNotes ? hebrewNumber(n) : QString::number(n); }

    // ---------------------------------------------------------------- lines of text
    struct Atom {  // a formula, a box to fill in: it stands in the line as one letter
        int at = 0;
        double w = 0, up = 0, down = 0;
        bool star = false;  // takes what is left of the line
        std::shared_ptr<drawing::Formula> math;
        QString object;
        Opts opts;
        QColor color;
        double size = 0;
    };
    struct Laid {
        std::unique_ptr<QTextLayout> layout;
        QVector<Atom> atoms;
        QVector<QPair<int, Note>> notes;  // where its number stands
        QVector<std::tuple<int, int, QString, QString>> links;
    };

    QVector<Piece> lines(const Spans& spans, const Style& st, double width, int line, bool heading = false) {
        auto laid = std::make_shared<Laid>();
        QString s;
        QVector<QTextLayout::FormatRange> formats;
        const QFont base = fontOf(st);
        const QFontMetricsF bm(base, m_w);
        const double spaceW = bm.horizontalAdvance(QChar(0x00A0));
        // (Qt counts letter spacing in the units of the screen, whatever is painted on)
        if (m_spacing <= 0) {
            QFont wide = base;
            wide.setLetterSpacing(QFont::AbsoluteSpacing, 100);
            QTextLayout t(QString(QChar(0x00A0)), wide, m_w);
            t.beginLayout();
            QTextLine l = t.createLine();
            l.setLineWidth(1e7);
            t.endLayout();
            m_spacing = std::max(0.01, (l.horizontalAdvance() - spaceW) / 100);
        }
        auto put = [&](const QString& t, const Look& k, bool raised = false, const QColor& ink = {}) {
            QTextLayout::FormatRange r;
            r.start = int(s.size());
            r.length = int(t.size());
            r.format.setFont(fontOf(st, k));
            r.format.setForeground(ink.isValid() ? ink : k.color.isValid() ? k.color : st.color);
            if (raised) r.format.setVerticalAlignment(QTextCharFormat::AlignSuperScript);
            formats << r;
            s += t;
        };
        auto atom = [&](Atom a) {
            a.at = int(s.size());
            QTextLayout::FormatRange r;
            r.start = a.at;
            r.length = 1;
            QFont f = base;
            f.setLetterSpacing(QFont::AbsoluteSpacing, std::max(0.0, a.w - spaceW) / m_spacing);
            r.format.setFont(f);
            formats << r;
            s += QChar(0x00A0);
            laid->atoms << a;
        };
        for (const Span& x : spans) {
            // (many Hebrew fonts have no slanted letters, and some no bold ones)
            if (line > 0 && x.kind == Span::Text && (x.look.italic || x.look.bold) && !x.text.trimmed().isEmpty()) {
                const QFont f = fontOf(st, x.look);
                const QString key = f.family() + (x.look.bold ? QLatin1Char('b') : QLatin1Char('i'));
                if (!m_faces.contains(key)) {
                    const QStringList styles = QFontDatabase::styles(f.family());
                    const bool have = std::any_of(styles.begin(), styles.end(), [&](const QString& n) { return x.look.bold ? QFontDatabase::weight(f.family(), n) >= QFont::DemiBold : QFontDatabase::italic(f.family(), n); });
                    m_faces.insert(key);
                    if (!have) m_r.problems << Problem{line, (x.look.bold ? QCoreApplication::translate("Compose", "the font \"%1\" has no bold letters; another font or a colour can stress a word") : QCoreApplication::translate("Compose", "the font \"%1\" has no slanted letters; another font or bold can stress a word")).arg(f.family())};
                }
            }
            switch (x.kind) {
            case Span::Text: {
                const int from = int(s.size());
                if (x.link.isEmpty()) put(m_rtl ? isolated(glued(x.text)) : glued(x.text), x.look);
                else {
                    put(m_rtl ? isolated(glued(x.text)) : glued(x.text), x.look, false, x.ref.isEmpty() ? m_accent : QColor());
                    laid->links << std::make_tuple(from, int(s.size()), x.link, x.text);
                }
                break;
            }
            case Span::Break: put(QString(QChar(0x2028)), x.look); break;
            case Span::Math: {
                Atom a;
                QFont f = fontOf(st, x.look);
                a.math = drawing::Formula::parse(x.text, f, m_w);
                a.w = a.math->width + U * 0.5;
                a.up = a.math->ascent;
                a.down = a.math->descent;
                a.color = x.look.color.isValid() ? x.look.color : st.color;
                atom(a);
                break;
            }
            case Span::Note: {
                Note n;
                n.number = ++m_notes;
                n.text = x.text;
                laid->notes << qMakePair(int(s.size()), n);
                Look k = x.look;
                k.bold = false;
                put(noteName(n.number), k, true, m_accent);
                break;
            }
            case Span::Object: {
                Atom a;
                a.object = x.text;
                a.opts = x.opts;
                a.color = st.color;
                a.size = st.size;
                const double em = st.size * U;
                const QString w = x.opts.value(QStringLiteral("w"));
                a.star = w == QLatin1String("*") || (w.isEmpty() && (a.object == QLatin1String("field") || a.object == QLatin1String("line")));
                a.w = a.object == QLatin1String("check") ? em * 1.05 : a.object == QLatin1String("digits") ? em * 1.15 * std::clamp(x.opts.value(QStringLiteral("n"), QStringLiteral("9")).toInt(), 1, 40) : a.star ? em : length(w, mm(30));
                a.up = em * 0.85;
                a.down = em * 0.25;
                if (a.object == QLatin1String("cell")) a.w = spaceW, a.up = a.down = 0;
                atom(a);
                break;
            }
            }
        }
        if (s.isEmpty()) put(QStringLiteral(" "), {});
        const bool onlyNotes = std::all_of(spans.begin(), spans.end(), [](const Span& x) { return x.kind == Span::Note || x.kind == Span::Break || (x.kind == Span::Text && x.text.trimmed().isEmpty()); });

        // (the layout works for the paper, not for the screen)
        laid->layout = std::make_unique<QTextLayout>(s, base, m_w);
        QTextLayout& q = *laid->layout;
        QTextOption opt;
        opt.setUseDesignMetrics(true);
        opt.setTextDirection((st.asPage || onlyNotes ? m_rtl : directionOf(s)) ? Qt::RightToLeft : Qt::LeftToRight);
        const bool rtl = opt.textDirection() == Qt::RightToLeft;
        const Qt::Alignment startSide = rtl == m_rtl ? (rtl ? Qt::AlignRight : Qt::AlignLeft) : (m_rtl ? Qt::AlignRight : Qt::AlignLeft);
        const Qt::Alignment endSide = startSide == Qt::AlignRight ? Qt::AlignLeft : Qt::AlignRight;
        // (Qt stretches the lines only when nothing but this is asked for)
        if (st.align == 's' && st.justify) opt.setAlignment(Qt::AlignJustify);
        else opt.setAlignment(Qt::AlignAbsolute | (st.align == 'c' ? Qt::AlignHCenter : st.align == 'e' ? endSide : startSide));
        opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        q.setTextOption(opt);
        q.setCacheEnabled(true);
        auto lay = [&](const QVector<QTextLayout::FormatRange>& f) {
            q.setFormats(f);
            q.beginLayout();
            for (int k = 0;; ++k) {
                QTextLine l = q.createLine();
                if (!l.isValid()) break;
                const double in = k == 0 ? st.indent : 0;
                l.setLineWidth(std::max(width - in, 10.0));
                l.setPosition(QPointF(m_rtl ? 0 : in, 0));
            }
            q.endLayout();
        };
        lay(formats);
        // what is to fill the rest of its line
        for (int k = 0; k < q.lineCount(); ++k) {
            const QTextLine l = q.lineAt(k);
            QVector<int> stars;
            for (int i = 0; i < laid->atoms.size(); ++i)
                if (laid->atoms[i].star && laid->atoms[i].at >= l.textStart() && laid->atoms[i].at < l.textStart() + l.textLength()) stars << i;
            if (stars.isEmpty()) continue;
            const double left = l.width() - l.naturalTextWidth() - U;
            if (left <= 0) continue;
            for (int i : std::as_const(stars)) {
                Atom& a = laid->atoms[i];
                a.w += left / stars.size();
                a.star = false;
                for (auto& r : formats)
                    if (r.start == a.at && r.length == 1) {
                        QFont f = r.format.font();
                        f.setLetterSpacing(QFont::AbsoluteSpacing, (a.w - spaceW) / m_spacing);
                        r.format.setFont(f);
                    }
            }
            lay(formats);
        }

        Pieces out;
        const int n = q.lineCount();
        for (int k = 0; k < n; ++k) {
            const QTextLine l = q.lineAt(k);
            const int a = l.textStart(), b = a + l.textLength();
            double size = st.size, up = 0, down = 0;
            for (const auto& r : std::as_const(formats))  // larger words make their line higher
                if (r.start < b && r.start + r.length > a && r.format.verticalAlignment() == QTextCharFormat::AlignNormal) size = std::max(size, r.format.font().pointSizeF());
            const double box = size * st.leading * U;
            up = (box + l.ascent() - l.descent()) / 2;
            down = box - up;
            for (const Atom& x : std::as_const(laid->atoms))
                if (x.at >= a && x.at < b) up = std::max(up, x.up + U * 1.2), down = std::max(down, x.down + U * 1.2);
            Piece p;
            p.h = up + down;
            p.line = k == 0 ? line : 0;
            for (const auto& x : std::as_const(laid->notes))
                if (x.first >= a && x.first < b) p.notes << x.second;
            // no single line of a paragraph alone on a page
            p.keep = n > 1 && (k == 0 || k == n - 2) && n > 2 ? true : n == 2 && k == 0;
            const QColor lineColor = m_accent;
            p.draw = [laid, k, up, this, stretched = st.align == 's' && st.justify && k + 1 < n](QPainter& pt, double x, double y, Registry& reg) {
                const QTextLine l = laid->layout->lineAt(k);
                const double base = y + up;
                pt.setPen(Qt::black);
                const int a = l.textStart(), b = a + l.textLength();
                // a stretched line: Qt counts the space at its end, and the line would begin or end a little inside
                double at = 0, wider = 1;
                if (stretched) {
                    int e = b;
                    const QString& all = laid->layout->text();
                    while (e > a && all[e - 1].isSpace() && all[e - 1] != QChar(0x00A0)) --e;
                    double lo = 1e18, hi = -1e18;
                    const bool plain = std::none_of(laid->atoms.begin(), laid->atoms.end(), [&](const Atom& m) { return m.at >= a && m.at < b; });
                    if (plain) {
                        for (const QGlyphRun& run : l.glyphRuns(a, e - a)) {
                            const auto at = run.positions();
                            const auto wide = run.rawFont().advancesForGlyphIndexes(run.glyphIndexes());
                            for (int i = 0; i < at.size() && i < wide.size(); ++i) lo = std::min(lo, at[i].x()), hi = std::max(hi, at[i].x() + wide[i].x());
                        }
                    } else {
                        for (int i = a; i <= e; ++i) {
                            const double at = l.cursorToX(i);
                            lo = std::min(lo, at), hi = std::max(hi, at);
                        }
                    }
                    const double wide = hi - lo;
                    if (wide > l.width() * 0.93 && wide < l.width() * 1.03) wider = l.width() / wide, at = l.x() - lo * wider;
                }
                pt.save();
                pt.translate(x + at, 0);
                pt.scale(wider, 1);
                l.draw(&pt, QPointF(0, base - l.ascent()));
                pt.restore();
                auto span = [&](int from, int to) {
                    const double u = l.cursorToX(from) * wider + at, v = l.cursorToX(to) * wider + at;
                    return QPair<double, double>(x + std::min(u, v), x + std::max(u, v));
                };
                for (const Atom& m : std::as_const(laid->atoms)) {
                    if (m.at < a || m.at >= b) continue;
                    auto [l0, r0] = span(m.at, m.at + 1);
                    const double left = l0 + (r0 - l0 - m.w) / 2;
                    pt.setPen(m.color);
                    if (m.math) m.math->draw(pt, left, base);
                    else object(pt, m, QRectF(left, base - m.up, m.w, m.up + m.down), base, reg);
                }
                for (const auto& [from, to, target, text] : std::as_const(laid->links)) {
                    const int f = std::max(from, a), t = std::min(to, b);
                    if (f >= t) continue;
                    const auto [l0, r0] = span(f, t);
                    reg.links << Registry::Link{reg.page, QRectF(l0, base - l.ascent(), r0 - l0, l.ascent() + l.descent()), target, text};
                }
            };
            out << p;
        }
        if (!out.isEmpty()) {
            out.first().before = st.before * U;
            out.last().after = st.after * U;
            if (heading)
                for (Piece& p : out) p.keep = true;
        }
        return out;
    }

    // true: from the right to the left
    bool directionOf(const QString& s) const {
        int right = 0, left = 0;
        for (QChar c : s) {
            if (isHebrew(c)) ++right;
            else if (c.direction() == QChar::DirL) ++left;
        }
        // ("0 0 1": digits by themselves are read from the left)
        if (right == 0 && left == 0) return m_rtl && std::none_of(s.begin(), s.end(), [](QChar c) { return c.isDigit(); });
        return m_rtl ? right > 0 : right > left;
    }

    void object(QPainter& pt, const Atom& a, const QRectF& r, double base, Registry& reg) {
        const double thin = U * 0.7;
        pt.setPen(QPen(QColor("#333333"), thin));
        pt.setBrush(Qt::NoBrush);
        const bool named = a.opts.contains(QStringLiteral("name"));
        if (a.object == QLatin1String("line") || a.object == QLatin1String("field")) {
            const double y = base + U * 1.5;
            if (!yes(a.opts.value(QStringLiteral("bare")))) pt.drawLine(QPointF(r.left() + U, y), QPointF(r.right() - U, y));
            if (named) reg.fields << Registry::Field{reg.page, QRectF(QPointF(r.left() + U, base - a.size * U), QPointF(r.right() - U, y)), QStringLiteral("text"), a.opts, a.size};
        } else if (a.object == QLatin1String("check")) {
            const double s = r.width() * 0.8;
            const QRectF b(r.center().x() - s / 2, base - s * 0.88, s, s);
            pt.drawRect(b);
            if (named) reg.fields << Registry::Field{reg.page, b, QStringLiteral("check"), a.opts, 0};
        } else if (a.object == QLatin1String("digits")) {
            const int n = std::clamp(a.opts.value(QStringLiteral("n"), QStringLiteral("9")).toInt(), 1, 40);
            const QRectF b = r.adjusted(U, 0, -U, 0);
            digits(pt, b, n);
            if (named) reg.fields << Registry::Field{reg.page, b, QStringLiteral("digits"), a.opts, a.size};
        }
    }
    static void digits(QPainter& pt, const QRectF& b, int n) {
        pt.drawRect(b);
        for (int i = 1; i < n; ++i) pt.drawLine(QPointF(b.left() + b.width() * i / n, b.top()), QPointF(b.left() + b.width() * i / n, b.bottom()));
    }

    // ---------------------------------------------------------------- blocks
    Style styled(Style st, const Opts& o) const {
        if (o.contains(QStringLiteral("size"))) st.size = std::clamp(o[QStringLiteral("size")].toDouble(), 2.0, 300.0);
        if (o.contains(QStringLiteral("color"))) st.color = QColor(o[QStringLiteral("color")]);
        if (o.contains(QStringLiteral("font")) && QFontDatabase::hasFamily(o[QStringLiteral("font")])) st.family = o[QStringLiteral("font")];
        if (o.contains(QStringLiteral("leading"))) st.leading = std::clamp(o[QStringLiteral("leading")].toDouble(), 0.8, 5.0);
        if (o.contains(QStringLiteral("b"))) st.bold = yes(o[QStringLiteral("b")]);
        if (o.contains(QStringLiteral("i"))) st.italic = yes(o[QStringLiteral("i")]);
        if (o.contains(QStringLiteral("before"))) st.before = o[QStringLiteral("before")].toDouble();
        if (o.contains(QStringLiteral("after"))) st.after = o[QStringLiteral("after")].toDouble();
        if (o.contains(QStringLiteral("indent"))) st.indent = length(o[QStringLiteral("indent")]);
        const QString al = o.value(QStringLiteral("align"));
        if (al == QLatin1String("center")) st.align = 'c', st.indent = 0;
        else if (al == QLatin1String("end") || al == (m_rtl ? QLatin1String("left") : QLatin1String("right"))) st.align = 'e', st.justify = false, st.indent = 0;
        else if (al == QLatin1String("start") || al == (m_rtl ? QLatin1String("right") : QLatin1String("left"))) st.align = 's', st.justify = false;
        else if (al == QLatin1String("justify")) st.align = 's', st.justify = true;
        return st;
    }

    Pieces tagged(Pieces p, const QString& type, const QString& alt = {}) {
        ++m_tagId;
        for (Piece& x : p)
            if (x.tag.isEmpty() && x.draw) x.tag = type, x.tagId = m_tagId, x.alt = alt;
        return p;
    }

    Pieces piecesOf(const QVector<Block>& blocks, double width, const Style& base) {
        Pieces out;
        for (int i = 0; i < blocks.size(); ++i) {
            const Block& b = blocks[i];
            Pieces p;
            switch (b.kind) {
            case Block::Paragraph: {
                p = tagged(lines(b.spans, styled(base, b.opts), width, b.line), QStringLiteral("P"));
                if (b.opts.contains(QStringLiteral("fill"))) {  // a strip of colour behind it
                    const QColor f(b.opts[QStringLiteral("fill")]);
                    for (Piece& x : p) x.draw = [d = x.draw, f, width, h = x.h](QPainter& pt, double x0, double y, Registry& reg) {
                        pt.fillRect(QRectF(x0, y, width, h + 1), f);
                        d(pt, x0, y, reg);
                    };
                }
                break;
            }
            case Block::Heading: p = headingOf(b, width, base); break;
            case Block::Item: p = itemOf(b, width, base, i + 1 < blocks.size() && blocks[i + 1].kind == Block::Item); break;
            case Block::Table: p = tableOf(b, width, base); break;
            case Block::Formula: p = formulaOf(b, width, base); break;
            case Block::Picture:
            case Block::Drawing: p = figureOf(b, width, base); break;
            case Block::Group: p = groupOf(b, width, base); break;
            case Block::Toc: p = tocOf(width, base); break;
            case Block::PageBreak: {
                Piece x;
                x.breaks = true;
                p << x;
                break;
            }
            case Block::Rule: {
                Piece x;
                x.h = U;
                x.before = x.after = base.size * 0.5 * U;
                const QColor c = b.opts.contains(QStringLiteral("color")) ? QColor(b.opts[QStringLiteral("color")]) : m_accent;
                const double w = length(b.opts.value(QStringLiteral("width")), width), thick = b.opts.value(QStringLiteral("thick"), QStringLiteral("0.8")).toDouble() * U;
                x.draw = [=](QPainter& pt, double x0, double y, Registry&) { pt.fillRect(QRectF(x0 + (width - w) / 2, y, w, thick), c); };
                p << x;
                break;
            }
            case Block::Lines: {  // empty paragraphs
                Piece x;
                x.h = std::clamp(b.text.toInt(), 1, 60) * (base.size * base.leading + base.after) * U;
                x.line = b.line;
                p << x;
                break;
            }
            case Block::Space: {
                Piece x;
                x.h = length(b.text, mm(5));
                p << x;
                break;
            }
            case Block::Columns: {
                Piece x;
                x.columns = std::clamp(b.text.toInt(), 1, 4);
                p << x;
                break;
            }
            }
            if (yes(b.opts.value(QStringLiteral("keep"))) && !p.isEmpty())
                for (Piece& x : p) x.keep = true;
            out += p;
        }
        return out;
    }

    Pieces headingOf(const Block& b, double width, const Style& base) {
        static const double k[] = {1.75, 1.28, 1.1, 1.0};
        Style st = base;
        const int lv = std::clamp(b.level, 1, 4);
        st.family = m_headFont;
        st.size = number(QStringLiteral("heading%1-size").arg(lv), m_body.size * k[lv - 1]);
        st.bold = true;
        st.justify = false;
        st.indent = 0;
        st.leading = 1.25;
        st.color = m_accent;
        st.before = lv == 1 ? st.size * 1.1 : st.size * 0.9;
        st.after = lv == 1 ? st.size * 0.45 : st.size * 0.3;
        const QString al = m_set.value(QStringLiteral("heading-align"));
        if (al == QLatin1String("center")) st.align = 'c';
        st = styled(st, b.opts);
        const bool rule = lv == 1 && yes(b.opts.value(QStringLiteral("rule"), m_set.value(QStringLiteral("heading-rule"))));
        if (rule) st.after = 0;
        Pieces p = tagged(lines(b.spans, st, width, b.line, true), QStringLiteral("H%1").arg(lv));
        const QString text = plainOf(b.spans), id = b.opts.value(QStringLiteral("id"), text);
        const bool listed = !yes(b.opts.value(QStringLiteral("quiet")));
        if (!p.isEmpty()) {
            Piece& f = p.first();
            if (lv == 1 && yes(b.opts.value(QStringLiteral("break"), m_set.value(QStringLiteral("chapter-break"))))) f.breaks = true;
            if (lv == 1) f.chapter = text;
            if (listed)
                f.draw = [d = f.draw, text, id, lv](QPainter& pt, double x, double y, Registry& reg) {
                    reg.heads << Registry::Head{reg.page, y, lv, text, id};
                    d(pt, x, y, reg);
                };
        }
        if (rule) {
            Piece r;
            r.h = U * 1.4;
            r.before = st.size * 0.22 * U;
            r.after = st.size * 0.55 * U;
            r.keep = true;
            r.draw = [width, c = m_accent](QPainter& pt, double x, double y, Registry&) { pt.fillRect(QRectF(x, y, width, U * 1.4), c); };
            p << r;
        }
        return p;
    }

    Pieces itemOf(const Block& b, double width, const Style& base, bool more) {
        Style st = styled(base, b.opts);
        st.indent = 0;
        if (more) st.after = std::min(st.after, st.size * 0.28);
        const QString marker = b.text == QLatin1String("-") || b.text == QString::fromUtf8("•") ? (b.level % 2 ? QStringLiteral("◦") : QStringLiteral("•")) : b.text;
        const bool clause = b.opts.contains(QStringLiteral("clause")), headed = b.opts.value(QStringLiteral("clause")) == QLatin1String("headed");
        const double em = st.size * U;
        double in = em * (0.5 + 1.5 * b.level), gap = em * (marker.size() > 2 ? 1.9 : marker.size() > 1 ? 1.6 : 1.1);
        if (clause) {  // each level under the words of the one above
            static const double widths[] = {2.3, 2.9, 3.5, 4.1};
            const int deep = std::clamp(int(marker.count('.')) - 1, 0, 3);
            in = 0;
            for (int k = headed ? 1 : 0; k < deep; ++k) in += widths[k] * em;
            gap = widths[deep] * em;
        }
        Pieces p = tagged(lines(b.spans, st, width - in - gap, b.line), QStringLiteral("LI"));
        const bool bullet = marker == QString::fromUtf8("•") || marker == QString::fromUtf8("◦");
        Style ms = st;
        ms.bold = !bullet;
        ms.color = bullet ? m_accent : m_set.contains(QStringLiteral("marker-color")) ? QColor(m_set[QStringLiteral("marker-color")]) : m_accent;
        ms.align = 's';
        ms.justify = false;
        ms.after = 0;
        ms.before = 0;
        ms.asPage = true;
        Span s;
        s.text = marker;
        const Pieces mark = lines({s}, ms, gap - em * 0.3, 0);
        for (int k = 0; k < p.size(); ++k) {
            p[k].draw = [d = p[k].draw, m = k == 0 && !mark.isEmpty() ? mark.first().draw : nullptr, in, gap, em, width, rtl = m_rtl, id = k == 0 ? b.opts.value(QStringLiteral("id")) : QString()](QPainter& pt, double x, double y, Registry& reg) {
                if (!id.isEmpty()) reg.anchors << Registry::Head{reg.page, y, 0, id, id};
                d(pt, rtl ? x : x + in + gap, y, reg);
                if (m) m(pt, rtl ? x + width - in - gap + em * 0.3 : x + in, y, reg);
            };
        }
        // (the marker begins at the inner side of its own indent)
        return p;
    }

    Pieces formulaOf(const Block& b, double width, const Style& base) {
        Pieces out;
        Style st = styled(base, b.opts);
        QFont f = fontOf(st);
        f.setPointSizeF(st.size * 1.12);
        const QStringList rows = b.text.split('\n', Qt::SkipEmptyParts);
        for (int i = 0; i < rows.size(); ++i) {
            const std::shared_ptr<drawing::Formula> m = drawing::Formula::parse(rows[i], f, m_w);
            Piece p;
            p.h = m->ascent + m->descent + U * 2;
            p.before = (i == 0 ? st.size * 0.35 : st.size * 0.3) * U;
            p.after = i + 1 == rows.size() ? st.size * 0.6 * U : 0;
            p.keep = i + 1 < rows.size();
            p.line = b.line + i;
            p.tag = QStringLiteral("Formula");
            p.alt = drawing::formulaAsText(rows[i]);
            p.tagId = ++m_tagId;
            const double k = std::min(1.0, width / std::max(1.0, m->width));
            p.draw = [=, c = st.color](QPainter& pt, double x, double y, Registry&) {
                pt.save();
                pt.setPen(c);
                pt.translate(x + (width - m->width * k) / 2, y + U + m->ascent);
                pt.scale(k, k);
                m->draw(pt, 0, 0);
                pt.restore();
            };
            out << p;
        }
        return out;
    }

    Pieces captionOf(const Opts& o, const QString& word, int& counter, double width, const Style& base, bool above) {
        const QString text = o.value(QStringLiteral("caption"));
        if (text.isEmpty()) return {};
        Style st = base;
        st.size = base.size * 0.88;
        st.color = QColor("#5b6875");
        st.justify = false;
        st.indent = 0;
        st.align = above ? 's' : 'c';
        st.before = above ? base.size * 0.6 : base.size * 0.25;
        st.after = above ? base.size * 0.3 : base.size * 1.0;
        QVector<Problem> none;
        Spans s = Reader(QString(), none).inlineOf(text);
        if (o.value(QStringLiteral("numbered")) != QLatin1String("no")) {
            Span n;
            n.text = QStringLiteral("%1 %2: ").arg(word).arg(++counter);
            n.look.bold = true;
            s.prepend(n);
        }
        return tagged(lines(s, st, width, 0), QStringLiteral("Caption"));
    }

    Pieces figureOf(const Block& b, double width, const Style& base) {
        Pieces out;
        double w = 0, h = 0;
        std::function<void(QPainter&, const QRectF&)> paint;
        const QString want = b.opts.value(QStringLiteral("width"));
        const QString alt = b.opts.value(QStringLiteral("alt"), b.opts.value(QStringLiteral("caption")));
        if (b.kind == Block::Drawing) {
            const QSizeF s = drawing::size(b.text);
            w = want.isEmpty() ? s.width() * 0.75 * U : length(want, s.width() * U);
            w = std::min(w, width);
            h = w * s.height() / s.width();
            const double k = w / s.width();
            const QFont f(m_headFont);
            const QString code = b.text;
            if (!m_said.contains(b.line)) {  // what cannot be drawn is said once
                QImage tiny(8, 8, QImage::Format_ARGB32);
                QPainter tp(&tiny);
                for (const auto& x : drawing::paint(tp, code, f)) m_r.problems << Problem{b.line + x.line, x.text};
                m_said.insert(b.line);
            }
            paint = [code, k, f](QPainter& pt, const QRectF& r) {
                pt.save();
                pt.translate(r.topLeft());
                pt.scale(k, k);
                drawing::paint(pt, code, f);
                pt.restore();
            };
        } else {
            const QString file = QDir(m_o.baseDir).filePath(b.text);
            const bool allowed = !m_o.byName || (!b.text.contains(QLatin1Char('/')) && !b.text.contains(QLatin1Char('\\')) && !b.text.contains(QLatin1Char(':')));
            QImage img;
            if (allowed) {
                QImageReader reader(file);
                reader.setAutoTransform(true);
                img = reader.read();
            }
            if (img.isNull()) {
                if (!m_said.contains(b.line)) m_r.problems << Problem{b.line, QCoreApplication::translate("Compose", "the picture cannot be opened: %1").arg(b.text)};
                m_said.insert(b.line);
                return {};
            }
            m_pictures.insert(b.text, file);
            const double dpi = img.dotsPerMeterX() > 1000 ? img.dotsPerMeterX() * 0.0254 : 150;
            w = std::min(width, want.isEmpty() ? img.width() / dpi * kDpi : length(want, width));
            h = w * img.height() / img.width();
            paint = [img](QPainter& pt, const QRectF& r) { pt.drawImage(r, img); };
        }
        if (h > m_area.height() * 0.92) w *= m_area.height() * 0.92 / h, h = m_area.height() * 0.92;
        Pieces cap = captionOf(b.opts, m_rtl ? QString::fromUtf8("איור") : QStringLiteral("Figure"), m_figures, width, base, false);
        Piece p;
        p.h = h;
        p.before = base.size * 0.5 * U;
        p.after = cap.isEmpty() ? base.size * 0.7 * U : 0;
        p.keep = !cap.isEmpty();
        p.line = b.line;
        const QString al = b.opts.value(QStringLiteral("align"));
        const char side = al == QLatin1String("start") ? (m_rtl ? 'r' : 'l') : al == QLatin1String("end") ? (m_rtl ? 'l' : 'r') : 'c';
        p.tag = QStringLiteral("Figure");
        p.alt = alt;
        p.tagId = ++m_tagId;
        p.draw = [=](QPainter& pt, double x, double y, Registry&) {
            paint(pt, QRectF(x + (side == 'c' ? (width - w) / 2 : (side == 'r') ? width - w : 0), y, w, h));
        };
        out << p;
        return out + cap;
    }

    Pieces groupOf(const Block& b, double width, const Style& base) {
        struct Kind {
            QColor fill, edge;
            bool side, border;
        };
        static const QHash<QString, Kind> kinds{{"tip", {QColor("#eaf2ff"), QColor("#1f4e9e"), true, false}}, {"warn", {QColor("#fff1e3"), QColor("#c2560a"), true, false}},
                                                {"calc", {QColor("#eaf7ef"), QColor("#1d7a46"), true, false}}, {"frame", {QColor(), QColor("#222222"), false, true}},
                                                {"center", {QColor(), QColor(), false, false}}, {"small", {QColor(), QColor(), false, false}}};
        if (!kinds.contains(b.text)) {
            if (!m_said.contains(b.line)) m_r.problems << Problem{b.line, QCoreApplication::translate("Compose", "unknown kind of part: %1").arg(b.text)};
            m_said.insert(b.line);
        }
        Kind k = kinds.value(b.text, {QColor(), QColor(), false, false});
        if (b.opts.contains(QStringLiteral("fill"))) k.fill = QColor(b.opts[QStringLiteral("fill")]);
        if (b.opts.contains(QStringLiteral("edge"))) k.edge = QColor(b.opts[QStringLiteral("edge")]);
        Style st = styled(base, b.opts);
        if (b.text == QLatin1String("center")) st.align = 'c', st.justify = false, st.indent = 0;
        if (b.text == QLatin1String("small")) st.size = base.size * 0.85;
        const bool boxed = k.fill.isValid() || k.border || k.side;
        const double pad = boxed ? base.size * 0.7 * U : 0, in = width - 2 * pad;
        Pieces inner;
        if (!b.spans.isEmpty()) {
            Style t = st;
            t.bold = true;
            t.color = k.edge.isValid() ? k.edge : st.color;
            t.after = 1;
            t.justify = false;
            t.indent = 0;
            inner = tagged(lines(b.spans, t, in, b.line, true), QStringLiteral("P"));
        }
        inner += piecesOf(b.children, in, st);
        if (!boxed || inner.isEmpty()) return inner;
        // the space between the lines belongs to the box, so that its ground has no gaps
        Pieces out;
        const int n = int(inner.size());
        double whole = 0;
        for (const Piece& p : std::as_const(inner)) whole += p.before + p.h + p.after;
        const bool small = whole < m_area.height() * 0.35;  // a short one is not divided between pages
        for (int i = 0; i < n; ++i) {
            const Piece& p = inner[i];
            Piece q = p;
            const double top = i == 0 ? pad * 0.75 : p.before, bottom = i + 1 == n ? pad * 0.75 : p.after;
            q.before = i == 0 ? base.size * 0.7 * U : 0;
            q.after = i + 1 == n ? base.size * 0.9 * U : 0;
            q.h = top + p.h + bottom;
            if (small || i == 0 || i + 2 == n) q.keep = i + 1 < n;
            if (i + 1 == n) q.keep = false;
            const bool first = i == 0, last = i + 1 == n;
            q.draw = [=, d = p.draw, h = q.h, rtl = m_rtl](QPainter& pt, double x, double y, Registry& reg) {
                if (k.fill.isValid()) pt.fillRect(QRectF(x, y, width, h + (last ? 0 : 1)), k.fill);
                if (k.side) pt.fillRect(QRectF(rtl ? x + width - U * 3 : x, y, U * 3, h + (last ? 0 : 1)), k.edge);
                if (k.border) {
                    pt.setPen(QPen(k.edge, U * 0.9));
                    pt.drawLine(QPointF(x, y), QPointF(x, y + h));
                    pt.drawLine(QPointF(x + width, y), QPointF(x + width, y + h));
                    if (first) pt.drawLine(QPointF(x, y), QPointF(x + width, y));
                    if (last) pt.drawLine(QPointF(x, y + h), QPointF(x + width, y + h));
                }
                if (d) d(pt, x + pad, y + top, reg);
            };
            out << q;
        }
        return out;
    }

    Pieces tocOf(double width, const Style& base) {
        m_hasToc = true;
        Pieces out;
        int index = 0;
        std::function<void(const QVector<Block>&)> walk = [&](const QVector<Block>& blocks) {
            for (const Block& b : blocks) {
                if (b.kind == Block::Group) walk(b.children);
                if (b.kind != Block::Heading || yes(b.opts.value(QStringLiteral("quiet")))) continue;
                const int at = index++;
                if (b.level > 2) continue;
                Style st = base;
                st.justify = false;
                st.indent = 0;
                st.bold = b.level == 1;
                st.size = base.size * (b.level == 1 ? 1.0 : 0.92);
                st.leading = 1.3;
                st.before = b.level == 1 ? base.size * 0.35 : 0;
                st.after = 0;
                const QString text = plainOf(b.spans);
                const QString page = at < m_pageOf.size() ? pageName(m_pageOf[at] + 1) : QStringLiteral("0");
                const double in = b.level == 1 ? 0 : base.size * 1.4 * U, room = base.size * 2.6 * U;
                Span s;
                s.text = text;
                s.link = '#' + b.opts.value(QStringLiteral("id"), text);
                Pieces p = tagged(lines({s}, st, width - in - room, 0), QStringLiteral("TOCI"));
                Style ps = st;
                ps.align = 'e';
                Span n;
                n.text = page;
                const Pieces num = lines({n}, ps, room, 0);
                const QFontMetricsF fm(fontOf(st), m_w);
                const double tw = std::min(width - in - room, fm.horizontalAdvance(text) * 1.03), nw = fm.horizontalAdvance(page), dot = base.size * 0.42 * U;
                const QColor ink = st.color;
                for (int k = 0; k < p.size(); ++k) {
                    const bool last = k + 1 == p.size();
                    p[k].draw = [=, d = p[k].draw, nd = num.first().draw, one = p.size() == 1, h = p[k].h, rtl = m_rtl](QPainter& pt, double x, double y, Registry& reg) {
                        d(pt, rtl ? x + room : x + in, y, reg);
                        if (!last) return;
                        nd(pt, rtl ? x : x + width - room, y, reg);
                        if (!one) return;
                        pt.setPen(Qt::NoPen);
                        pt.setBrush(QColor("#8a94a0"));
                        const double a = rtl ? x + nw + dot : x + in + tw + dot, b = rtl ? x + width - in - tw - dot : x + width - nw - dot;
                        for (double q = std::ceil(a / dot) * dot; q < b; q += dot) pt.drawEllipse(QPointF(q, y + h * 0.66), U * 0.35, U * 0.35);
                    };
                }
                out += p;
            }
        };
        walk(m_blocks);
        return out;
    }

    // ---------------------------------------------------------------- tables
    Pieces tableOf(const Block& b, double width, const Style& base) {
        // where each cell stands, with the ones that take more than one place
        struct Put {
            const Cell* cell;
            int row, col;
            Pieces text;
            double textH = 0;
        };
        const int nr = int(b.rows.size());
        int nc = 0;
        QVector<QVector<char>> taken(nr);
        QVector<Put> puts;
        for (int r = 0; r < nr; ++r) {
            int c = 0;
            for (const Cell& cell : b.rows[r]) {
                while (c < taken[r].size() && taken[r][c]) ++c;
                for (int i = 0; i < cell.rows && r + i < nr; ++i) {
                    if (taken[r + i].size() < c + cell.cols) taken[r + i].resize(c + cell.cols);
                    for (int j = 0; j < cell.cols; ++j) taken[r + i][c + j] = 1;
                }
                puts << Put{&cell, r, c, {}, 0};
                c += cell.cols;
                nc = std::max(nc, c);
            }
        }
        if (nc == 0) return {};
        QVector<double> share;
        for (const QString& s : b.opts.value(QStringLiteral("widths")).split(QRegularExpression(QStringLiteral("[ ,]+")), Qt::SkipEmptyParts)) share << std::max(0.05, s.toDouble());
        while (share.size() < nc) share << 1;
        double sum = 0;
        for (int c = 0; c < nc; ++c) sum += share[c];
        const double tw = b.opts.contains(QStringLiteral("width")) ? std::min(width, length(b.opts[QStringLiteral("width")], width)) : width;
        QVector<double> x(nc + 1, 0);
        for (int c = 0; c < nc; ++c) x[c + 1] = x[c] + tw * share[c] / sum;

        Style st = styled(base, b.opts);
        if (!b.opts.contains(QStringLiteral("size"))) st.size = base.size * 0.9;
        st.leading = b.opts.contains(QStringLiteral("leading")) ? st.leading : 1.28;
        st.justify = false;
        st.indent = 0;
        st.before = st.after = 0;
        const QString border = b.opts.value(QStringLiteral("border"), QStringLiteral("all"));
        const QColor line(b.opts.value(QStringLiteral("line"), QStringLiteral("#b8c4d3")));
        const double thick = b.opts.value(QStringLiteral("thick"), QStringLiteral("0.6")).toDouble() * U;
        const QColor headFill(b.opts.value(QStringLiteral("head-fill"), m_accent.name())), headInk(b.opts.value(QStringLiteral("head-color"), QStringLiteral("#ffffff")));
        const bool zebra = yes(b.opts.value(QStringLiteral("zebra")), b.headRows > 0);
        const double px = st.size * 0.42 * U, py = st.size * b.opts.value(QStringLiteral("pad"), QStringLiteral("0.26")).toDouble() * U;
        const double minH = length(b.opts.value(QStringLiteral("height")));

        QVector<double> h(nr, minH);
        for (Put& p : puts) {
            Style cs = styled(st, p.cell->opts);
            const bool head = p.row < b.headRows;
            if (head) cs.bold = true, cs.color = headInk;
            const char al = p.col < b.columnAligns.size() ? b.columnAligns[p.col].toLatin1() : ' ';
            if (!p.cell->opts.contains(QStringLiteral("align")) && al != ' ' && al != 's') cs.align = al == 'e' ? 'e' : 'c';
            const double w = x[std::min(nc, p.col + p.cell->cols)] - x[p.col] - 2 * px;
            p.text = lines(p.cell->spans, cs, std::max(w, 10.0), 0);
            for (const Piece& l : std::as_const(p.text)) p.textH += l.h;
            if (p.cell->opts.contains(QStringLiteral("height"))) h[p.row] = std::max(h[p.row], length(p.cell->opts[QStringLiteral("height")]));
            if (p.cell->rows == 1) h[p.row] = std::max(h[p.row], p.textH + 2 * py);
        }
        for (const Put& p : std::as_const(puts))  // what takes several rows makes the last of them higher
            if (p.cell->rows > 1) {
                double have = 0;
                const int e = std::min(nr, p.row + p.cell->rows);
                for (int r = p.row; r < e; ++r) have += h[r];
                if (p.textH + 2 * py > have) h[e - 1] += p.textH + 2 * py - have;
            }

        double whole = 0;
        for (double v : std::as_const(h)) whole += v;
        const bool small = nr <= 8 && whole < m_area.height() * 0.4;  // a short table is not divided
        const double off = (width - tw) / 2;
        Pieces out = captionOf(b.opts, m_rtl ? QString::fromUtf8("טבלה") : QStringLiteral("Table"), m_tables, width, base, true);
        for (Piece& p : out) p.keep = true;
        std::shared_ptr<Piece> head;
        const int table = ++m_tagId;
        for (int r = 0; r < nr; ++r) {
            Piece q;
            q.h = h[r];
            q.line = b.rowLines.value(r);
            QVector<Put> mine;
            for (const Put& p : std::as_const(puts)) {
                if (p.row == r) mine << p;
                if (p.row <= r && p.row + p.cell->rows - 1 > r) q.keep = true;
            }
            for (const Put& p : std::as_const(mine))
                for (const Piece& l : p.text) q.notes += l.notes;
            QVector<double> below(h.begin() + r, h.end());
            const bool isHead = r < b.headRows;
            const bool withHead = b.headRows > 0;
            const QColor fill = isHead ? headFill : zebra && (r - b.headRows) % 2 == 0 ? QColor("#f5f8fc") : QColor();
            q.draw = [=, rtl = m_rtl](QPainter& pt, double x0, double y, Registry& reg) {
                for (const Put& p : mine) {
                    const double a = x[p.col], e = x[std::min(nc, p.col + p.cell->cols)];
                    double ch = 0;
                    for (int i = 0; i < p.cell->rows && i < below.size(); ++i) ch += below[i];
                    const QRectF box(x0 + off + (rtl ? tw - e : a), y, e - a, ch);
                    const QColor f = p.cell->opts.contains(QStringLiteral("fill")) ? QColor(p.cell->opts[QStringLiteral("fill")]) : fill;
                    if (f.isValid()) pt.fillRect(box, f);
                    // (without headings it only puts things in their places, and is read as paragraphs)
                    if (withHead) reg.tags << Registry::Tag{reg.page, box, isHead ? QStringLiteral("TH") : QStringLiteral("TD"), table, r, {}};
                    else reg.tags << Registry::Tag{reg.page, box, QStringLiteral("P"), -(table * 10000 + r * 50 + p.col), 0, {}};
                    if (border != QLatin1String("none")) {
                        pt.setPen(QPen(line, thick, Qt::SolidLine, Qt::SquareCap));
                        pt.setBrush(Qt::NoBrush);
                        if (border == QLatin1String("all")) pt.drawRect(box);
                        else {
                            pt.drawLine(box.bottomLeft(), box.bottomRight());
                            if (r == 0) pt.drawLine(box.topLeft(), box.topRight());
                            if (border == QLatin1String("outer")) {
                                if (p.col == 0) rtl ? pt.drawLine(box.topRight(), box.bottomRight()) : pt.drawLine(box.topLeft(), box.bottomLeft());
                                if (p.col + p.cell->cols >= nc) rtl ? pt.drawLine(box.topLeft(), box.bottomLeft()) : pt.drawLine(box.topRight(), box.bottomRight());
                            }
                        }
                    }
                    const int comb = p.cell->opts.value(QStringLiteral("digits")).toInt();
                    if (comb > 1) {
                        pt.setPen(QPen(line, thick * 0.8));
                        for (int i = 1; i < comb; ++i) {
                            const double cx = box.left() + box.width() * i / comb;
                            pt.drawLine(QPointF(cx, box.bottom() - std::min(ch, st.size * 0.9 * U)), QPointF(cx, box.bottom()));
                        }
                    }
                    double ruledTop = 0, step = 0;
                    if (const int ruled = p.cell->opts.value(QStringLiteral("ruled")).toInt(); ruled > 0) {  // lines to write on
                        const bool said = std::any_of(p.cell->spans.begin(), p.cell->spans.end(), [](const Span& z) { return z.kind == Span::Text && !z.text.trimmed().isEmpty(); });
                        ruledTop = box.top() + (said ? p.textH + py : 0);
                        step = (box.bottom() - ruledTop) / (ruled + 0.4);
                        pt.setPen(QPen(QColor("#333333"), U * 0.5));
                        for (int i = 1; i <= ruled; ++i) pt.drawLine(QPointF(box.left() + px * 2, ruledTop + i * step), QPointF(box.right() - px * 2, ruledTop + i * step));
                    }
                    double ty = p.cell->opts.value(QStringLiteral("valign")) == QLatin1String("top") ? y + py : y + (ch - p.textH) / 2;
                    for (const Piece& l : p.text) {
                        l.draw(pt, box.left() + px, ty, reg);
                        ty += l.h;
                    }
                    for (const Span& s : p.cell->spans)
                        if (s.kind == Span::Object && s.text == QLatin1String("cell")) {
                            const bool words = std::any_of(p.cell->spans.begin(), p.cell->spans.end(), [](const Span& z) { return z.kind == Span::Text && !z.text.trimmed().isEmpty(); });
                            const double side = comb > 1 ? U : U * 3;
                            QRectF fr = box.adjusted(side, U, -side, -U);
                            if (words) fr.setTop(std::min(fr.bottom() - U * 8, y + py + p.textH));  // under its name
                            if (step > 0) fr.setTop(ruledTop + U);
                            Opts o = s.opts;
                            if (comb > 1) o.insert(QStringLiteral("n"), QString::number(comb));
                            reg.fields << Registry::Field{reg.page, fr, comb > 1 ? QStringLiteral("digits") : QStringLiteral("text"), o,
                                                               // (what is typed goes by the printed lines: a line of a field is as high as its font)
                                                               step > 0 ? std::min(step / U / 1.117, 13.0) : p.cell->opts.value(QStringLiteral("size"), QString::number(st.size)).toDouble()};
                        }
                }
            };
            if (isHead) q.keep = true;
            else q.head = head;
            if (r == 0 && out.isEmpty()) q.before = base.size * 0.4 * U;
            if (r + 1 == nr) q.after = base.size * b.opts.value(QStringLiteral("gap"), QStringLiteral("0.9")).toDouble() * U;
            if (r == nr - 2 && r >= b.headRows) q.keep = true;  // the last row is not alone
            if (r == b.headRows && r + 1 < nr) q.keep = true;  // and the first is not alone either
            if (r + 1 < nr && (small || yes(b.opts.value(QStringLiteral("whole"))))) q.keep = true;
            out << q;
            if (b.headRows == 1 && r == 0) head = std::make_shared<Piece>(q);
        }
        return out;
    }

    // ---------------------------------------------------------------- pages
    Pieces notePieces(const QVector<Note>& notes, double width) {
        Pieces out;
        for (const Note& n : notes) {
            if (!m_noteCache.contains(n.number)) {
                QVector<Problem> none;
                Spans s = Reader(QString(), none).inlineOf(n.text);
                resolve(s, 0);
                Span mark;
                mark.text = noteName(n.number) + QStringLiteral(". ");
                mark.look.bold = true;
                mark.look.color = m_accent;
                s.prepend(mark);
                s.erase(std::remove_if(s.begin(), s.end(), [](const Span& x) { return x.kind == Span::Note; }), s.end());
                m_noteCache.insert(n.number, tagged(lines(s, m_note, width, 0), QStringLiteral("Note")));
            }
            out += m_noteCache[n.number];
        }
        return out;
    }
    static double heightOf(const Pieces& p) {
        double h = 0;
        for (const Piece& x : p) h += x.h + x.after;
        return h;
    }

    struct Column {
        QVector<QPair<double, int>> at;  // y, piece (-1: the head of a table, of the piece after it)
        double h = 0;
    };

    // Fills columns of height `room` from piece `from`; returns the piece that did not enter any more
    int fill(const Pieces& all, int from, int end, int columns, double room, QVector<Column>& out) const {
        out.clear();
        int i = from;
        for (int c = 0; c < columns && i < end; ++c) {
            Column col;
            double y = 0, gap = 0;
            const int begin = i;
            while (i < end) {
                const Piece& p = all[i];
                if (p.breaks && i > from && (i > begin || c > 0)) {
                    out << col;
                    out.last().h = y;
                    return i;
                }
                const bool top = col.at.isEmpty();
                double need = (top ? 0 : std::max(gap, p.before)) + p.h;
                const bool again = top && p.head && p.draw;
                if (again) need += p.head->h;
                if (y + need > room + 0.5 && !top) break;
                if (again) {
                    col.at << qMakePair(y, -1);
                    y += p.head->h;
                }
                y += top ? 0 : std::max(gap, p.before);
                col.at << qMakePair(y, i);
                y += p.h;
                gap = p.after;
                ++i;
            }
            // what has to stay with the next one goes with it
            if (i < end && !(all[i].breaks)) {
                int back = i;
                while (back > begin + 1 && all[back - 1].keep) --back;
                if (back > begin && back < i && all[back - 1].keep == false) {
                    while (!col.at.isEmpty() && (col.at.last().second >= back)) {
                        y = col.at.last().first;
                        col.at.removeLast();
                    }
                    i = back;
                }
            }
            col.h = y;
            out << col;
        }
        return i;
    }

    QByteArray once() {
        QByteArray bytes;
        QBuffer buf(&bytes);
        buf.open(QIODevice::WriteOnly);
        QPdfWriter w(&buf);
        w.setResolution(kDpi);
        w.setCreator(QStringLiteral("Yeria"));
        w.setTitle(m_set.value(QStringLiteral("title")));
        const QPageSize ps(m_paper, QPageSize::Point, QString(), QPageSize::ExactMatch);
        w.setPageSize(ps);
        w.setPageMargins(QMarginsF(0, 0, 0, 0), QPageLayout::Point);
        m_w = &w;
        QPainter pt;
        if (!pt.begin(&w)) return {};
        pt.setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing);
        m_reg = Registry();
        m_notes = m_figures = m_tables = 0;
        m_noteCache.clear();
        m_hasToc = false;

        int columns = std::clamp(m_set.value(QStringLiteral("columns"), QStringLiteral("1")).toInt(), 1, 4);
        const double gutter = length(m_set.value(QStringLiteral("column-gap")), mm(7));
        auto widthOf = [&](int c) { return (m_area.width() - gutter * (c - 1)) / c; };
        // parts with the same number of columns
        struct Part {
            Pieces p;
            int columns;
        };
        QVector<Part> parts;
        {
            QVector<Block> run;
            int c = columns;
            auto flush = [&] {
                if (!run.isEmpty()) parts << Part{piecesOf(run, widthOf(c), m_body), c};
                run.clear();
            };
            for (const Block& b : std::as_const(m_blocks)) {
                if (b.kind == Block::Columns) {
                    flush();
                    c = std::clamp(b.text.toInt(), 1, 4);
                } else run << b;
            }
            flush();
        }

        int page = 0;
        double y = 0;        // from the top of the area
        double noteRoom = 0; // taken by the notes of the parts already on this page
        QVector<Note> pageNotes;
        QString chapter, firstChapter;
        bool open = false;
        auto begin = [&] {
            if (open) return;
            if (page > 0) w.newPage();
            open = true;
            y = 0;
            pageNotes.clear();
            firstChapter.clear();
            m_reg.page = page;
        };
        auto finish = [&] {
            if (!open) return;
            if (!pageNotes.isEmpty()) {
                const Pieces n = notePieces(pageNotes, m_area.width());
                double ny = m_area.bottom() - heightOf(n);
                const double rw = m_area.width() * 0.3;
                pt.fillRect(QRectF(m_rtl ? m_area.right() - rw : m_area.left(), ny - U * 4, rw, U * 0.6), QColor("#8a94a0"));
                for (const Piece& p : n) {
                    p.draw(pt, m_area.left(), ny, m_reg);
                    m_reg.tags << Registry::Tag{page, QRectF(m_area.left(), ny, m_area.width(), p.h), p.tag, p.tagId, 0, {}};
                    ny += p.h + p.after;
                }
            }
            around(pt, page, firstChapter.isEmpty() ? chapter : firstChapter);
            ++page;
            open = false;
        };
        for (const Part& part : std::as_const(parts)) {
            int i = 0;
            const int n = int(part.p.size());
            while (i < n) {
                if (part.p[i].breaks && open && y > 0) finish();
                begin();
                // the notes under the page take room from the text, and which notes there are depends on the text
                double reserve = 0;
                QVector<Column> cols;
                int e = i;
                QVector<Note> notes;
                double room = 0;
                const double skip = y > 0 ? part.p[i].before : 0;
                for (int k = 0; k < 12; ++k) {
                    room = m_area.height() - y - skip - std::max(reserve, noteRoomOf(pageNotes));
                    e = room < U * 10 ? i : fill(part.p, i, n, part.columns, room, cols);
                    notes = pageNotes;
                    for (int q = i; q < e; ++q) notes += part.p[q].notes;
                    const double need = noteRoomOf(notes);
                    if (need <= reserve + 0.5) break;
                    reserve = need;
                }
                const bool nothing = e == i || (y > 0 && !fits(part.p, cols, room));
                if (nothing && y > 0) {  // it begins on the next page
                    finish();
                    continue;
                }
                if (e == n && part.columns > 1) {  // the last columns are of one height
                    double lo = 0, hi = room;
                    QVector<Column> t;
                    for (int k = 0; k < 24; ++k) {
                        const double mid = (lo + hi) / 2;
                        (fill(part.p, i, n, part.columns, mid, t) == n && fits(part.p, t, mid) ? hi : lo) = mid;
                    }
                    if (fill(part.p, i, n, part.columns, hi, t) == n) cols = t;
                }
                const double cw = widthOf(part.columns);
                double used = 0;
                for (int c = 0; c < cols.size(); ++c) {
                    const double cx = m_rtl ? m_area.right() - cw - c * (cw + gutter) : m_area.left() + c * (cw + gutter);
                    for (int q = 0; q < cols[c].at.size(); ++q) {
                        const auto [py, k] = cols[c].at[q];
                        const Piece& p = k >= 0 ? part.p[k] : *part.p[cols[c].at[q + 1].second].head;
                        const double at = m_area.top() + y + skip + py;
                        if (k >= 0 && p.line > 0) m_reg.places << Place{p.line, page, at / U, cx / U, cw / U};
                        if (k >= 0 && !p.chapter.isEmpty()) {
                            if (firstChapter.isEmpty()) firstChapter = p.chapter;
                            chapter = p.chapter;
                        }
                        if (p.draw) p.draw(pt, cx, at, m_reg);
                        if (!p.tag.isEmpty()) m_reg.tags << Registry::Tag{page, QRectF(cx, at, cw, p.h), p.tag, p.tagId, 0, p.alt};
                    }
                    used = std::max(used, cols[c].h);
                }
                pageNotes = notes;
                y += skip + used + (e > i ? part.p[e - 1].after : 0);
                i = e;
                if (i < n) finish();
            }
        }
        if (!open && page == 0) begin();
        finish();
        pt.end();
        m_total = page;
        m_r.pages = page;
        m_r.places = m_reg.places;
        m_w = nullptr;
        return bytes;
    }

    static bool fits(const Pieces& all, const QVector<Column>& cols, double room) {
        for (const Column& c : cols)
            for (const auto& [y, k] : c.at)
                if (k >= 0 && y + all[k].h > room + 1) return false;
        return true;
    }
    double noteRoomOf(const QVector<Note>& notes) { return notes.isEmpty() ? 0 : heightOf(notePieces(notes, m_area.width())) + U * 9; }

    void around(QPainter& pt, int page, const QString& chapter) {
        const QSizeF full = m_paper * U;
        const QString frame = m_set.value(QStringLiteral("frame"));
        if (frame == QLatin1String("line") || frame == QLatin1String("double")) {
            const double out = mm(5);
            const QRectF r = m_area.adjusted(-out, -out, out, out);
            pt.setBrush(Qt::NoBrush);
            pt.setPen(QPen(Qt::black, U * (frame == QLatin1String("double") ? 1.6 : 0.9), Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
            pt.drawRect(r);
            if (frame == QLatin1String("double")) {
                pt.setPen(QPen(Qt::black, U * 0.6, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin));
                pt.drawRect(r.adjusted(U * 3, U * 3, -U * 3, -U * 3));
            }
        }
        if (page == 0 && !yes(m_set.value(QStringLiteral("first-header")), false) && (m_total > 1 || m_lastTotal > 1 || m_set.contains(QStringLiteral("first-header")))) return;
        auto words = [&](const QString& key) {
            QString s = m_set.value(key);
            s.replace(QLatin1String("{page}"), pageName(page + 1)).replace(QLatin1String("{pages}"), pageName(std::max(m_lastTotal, page + 1)));
            s.replace(QLatin1String("{title}"), m_set.value(QStringLiteral("title"))).replace(QLatin1String("{chapter}"), chapter);
            return s;
        };
        Style st = m_body;
        st.size = number(QStringLiteral("header-size"), m_body.size * 0.8);
        st.color = QColor(m_set.value(QStringLiteral("header-color"), QStringLiteral("#5b6875")));
        st.justify = false;
        st.indent = 0;
        st.before = st.after = 0;
        const bool noFooter = !m_set.contains(QStringLiteral("footer-center")) && !m_set.contains(QStringLiteral("footer-left")) && !m_set.contains(QStringLiteral("footer-right")) &&
                              !m_set.contains(QStringLiteral("header-center")) && !m_set.contains(QStringLiteral("header-left")) && !m_set.contains(QStringLiteral("header-right"));
        for (const bool top : {true, false}) {
            const QString row = top ? QStringLiteral("header-") : QStringLiteral("footer-");
            const double y = top ? m_area.top() * 0.48 : m_area.bottom() + (full.height() - m_area.bottom()) * 0.42;
            bool any = false;
            for (const char* side : {"right", "center", "left"}) {
                QString s = words(row + QLatin1String(side));
                if (noFooter && !top && side == QLatin1String("center")) s = pageName(page + 1);
                if (s.isEmpty()) continue;
                any = true;
                Style own = st;
                own.align = side == QLatin1String("center") ? 'c' : (side == QLatin1String("right")) == m_rtl ? 's' : 'e';
                QVector<Problem> none;
                const Pieces p = lines(Reader(QString(), none).inlineOf(s), own, m_area.width(), 0);
                if (!p.isEmpty()) p.first().draw(pt, m_area.left(), y, m_reg);
            }
            if (any && top && yes(m_set.value(QStringLiteral("header-rule")))) pt.fillRect(QRectF(m_area.left(), y + st.size * st.leading * U + U * 2, m_area.width(), U * 0.6), QColor("#8a94a0"));
        }
    }

    Options m_o;
    Result& m_r;
    Opts m_set;
    QVector<Block> m_blocks;
    bool m_rtl = true, m_hebrewNumbers = false, m_hebrewNotes = false, m_hasToc = false;
    QSizeF m_paper;  // points
    QRectF m_area;   // units
    QColor m_accent;
    Style m_body, m_note;
    QString m_headFont;
    QPdfWriter* m_w = nullptr;
    Registry m_reg;
    double m_spacing = 0;
    int m_tagId = 0;
    int m_notes = 0, m_figures = 0, m_tables = 0, m_total = 0, m_lastTotal = 0;
    QHash<int, Pieces> m_noteCache;
    QVector<int> m_pageOf;  // of each heading, from the pass before
    QSet<int> m_said;
    QVector<Clause> m_clauses;
    int m_counts[5] = {0, 0, 0, 0, 0}, m_clauseBase = 0;
    QHash<QString, QString> m_numberOf;
    QSet<QString> m_lost;
    QSet<QString> m_faces;
    QMap<QString, QString> m_pictures;  // as they are called in the source, and their files
};

// ------------------------------------------------------------------ what a PDF has besides ink
using H = QPDFObjectHandle;

QByteArray withLinks(const QByteArray& in, const Registry& reg, QSizeF paper, QVector<Problem>& problems) {
    if (reg.links.isEmpty()) return in;
    try {
        QPDF pdf;
        pdf.setSuppressWarnings(true);
        pdf.processMemoryFile("document", in.constData(), size_t(in.size()));
        auto pages = QPDFPageDocumentHelper(pdf).getAllPages();
        QSet<QString> said;
        for (const auto& l : reg.links) {
            if (l.page < 0 || l.page >= int(pages.size())) continue;
            H a = H::newDictionary();
            a.replaceKey("/Type", H::newName("/Annot"));
            a.replaceKey("/Subtype", H::newName("/Link"));
            const QRectF r(l.rect.topLeft() / U, l.rect.size() / U);
            a.replaceKey("/Rect", H::newArray({H::newReal(r.left(), 2), H::newReal(paper.height() - r.bottom(), 2), H::newReal(r.right(), 2), H::newReal(paper.height() - r.top(), 2)}));
            a.replaceKey("/Border", H::parse("[0 0 0]"));
            a.replaceKey("/F", H::newInteger(4));
            a.replaceKey("/Contents", H::newUnicodeString(l.text.toUtf8().toStdString()));
            if (l.target.startsWith('#')) {
                const QString id = l.target.mid(1);
                auto it = std::find_if(reg.heads.begin(), reg.heads.end(), [&](const auto& h) { return h.id == id || h.text == id; });
                if (it == reg.heads.end()) it = std::find_if(reg.anchors.begin(), reg.anchors.end(), [&](const auto& h) { return h.id == id; });
                if (it == reg.heads.end() || it == reg.anchors.end()) {
                    if (!said.contains(id)) problems << Problem{0, QCoreApplication::translate("Compose", "a link leads to a heading that is not there: %1").arg(id)};
                    said.insert(id);
                    continue;
                }
                a.replaceKey("/Dest", H::newArray({pages[size_t(it->page)].getObjectHandle(), H::newName("/XYZ"), H::newNull(), H::newReal(paper.height() - it->y / U + 6, 2), H::newNull()}));
            } else {
                H act = H::newDictionary();
                act.replaceKey("/S", H::newName("/URI"));
                act.replaceKey("/URI", H::newString(l.target.toUtf8().toStdString()));
                a.replaceKey("/A", act);
            }
            H pg = pages[size_t(l.page)].getObjectHandle();
            H list = pg.getKey("/Annots");
            if (!list.isArray()) {
                list = H::newArray();
                pg.replaceKey("/Annots", list);
            }
            list.appendItem(pdf.makeIndirectObject(a));
        }
        QPDFWriter w(pdf);
        w.setOutputMemory();
        w.write();
        auto b = w.getBufferSharedPointer();
        return QByteArray(reinterpret_cast<const char*>(b->getBuffer()), qsizetype(b->getSize()));
    } catch (const std::exception&) {
        return in;
    }
}

QVector<OutlineNode> outlineOf(const Registry& reg, QSizeF paper) {
    QVector<OutlineNode> out;
    for (const auto& h : reg.heads) {
        OutlineNode n;
        n.title = h.text;
        n.page = h.page;
        n.top = paper.height() - h.y / U + 6;
        QVector<OutlineNode>* to = &out;
        for (int lv = 1; lv < h.level && !to->isEmpty(); ++lv) to = &to->last().children;
        *to << n;
    }
    return out;
}

// What everything on the pages is, for screen readers
QVector<QVector<access::Elem>> elementsOf(const Registry& reg, int pages) {
    QVector<QVector<access::Elem>> out(pages);
    int page = -1, id = 0, row = -1;
    double x = 0;
    for (const auto& t : reg.tags) {
        if (t.page < 0 || t.page >= pages) continue;
        auto& all = out[t.page];
        access::Elem e;
        e.type = t.type;
        e.page = t.page;
        e.rect = QRectF(t.rect.topLeft() / U, t.rect.size() / U);
        e.alt = t.alt;
        const bool goesOn = page == t.page && id == t.id && !all.isEmpty(), sameColumn = goesOn && std::abs(x - e.rect.left()) < 1;
        auto holder = [&](const char* type) {
            access::Elem h;
            h.type = QLatin1String(type);
            h.page = t.page;
            return h;
        };
        if (t.type == QLatin1String("TH") || t.type == QLatin1String("TD")) {
            if (!goesOn || all.last().type != QLatin1String("Table")) all << holder("Table"), row = -1;
            if (row != t.row) all.last().kids << holder("TR");
            row = t.row;
            all.last().kids.last().kids << e;
        } else if (t.type == QLatin1String("LI") || t.type == QLatin1String("TOCI")) {
            const bool item = t.type == QLatin1String("LI");
            if (all.isEmpty() || all.last().type != QLatin1String(item ? "L" : "TOC")) all << holder(item ? "L" : "TOC");
            auto& list = all.last().kids;
            if (sameColumn && !list.isEmpty()) {
                access::Elem& leaf = item ? list.last().kids.last() : list.last();
                leaf.rect = leaf.rect.united(e.rect);
            } else if (item) {
                e.type = QStringLiteral("LBody");
                list << holder("LI");
                list.last().kids << e;
            } else list << e;
        } else if (sameColumn && all.last().type == t.type) all.last().rect = all.last().rect.united(e.rect);
        else all << e;
        page = t.page;
        id = t.id;
        x = e.rect.left();
    }
    return out;
}

}  // namespace

QVector<tree::Block> tree::read(const QString& source, Opts* settings, QVector<Problem>* problems) {
    QVector<Problem> none;
    Reader r(source, problems ? *problems : none);
    const Opts o = r.settings();
    if (settings) *settings = o;
    return r.blocks();
}
tree::Spans tree::readInline(const QString& text) {
    QVector<Problem> none;
    return Reader(QString(), none).inlineOf(text);
}
double tree::points(const QString& s, double other) { return length(s, other * U) / U; }
tree::Paper tree::paper(const Opts& set) {
    Paper out;
    const QString p = set.value(QStringLiteral("page"), QStringLiteral("A4")).toUpper();
    static const QRegularExpression free(QStringLiteral("^([\\d.]+)\\s*X\\s*([\\d.]+)$"));
    static const QHash<QString, QPageSize::PageSizeId> known{{"A3", QPageSize::A3}, {"A4", QPageSize::A4}, {"A5", QPageSize::A5}, {"A6", QPageSize::A6}, {"B5", QPageSize::B5}, {"LETTER", QPageSize::Letter}};
    if (const auto m = free.match(p); m.hasMatch()) out.size = QSizeF(std::clamp(m.captured(1).toDouble(), 40.0, 1200.0), std::clamp(m.captured(2).toDouble(), 40.0, 1200.0)) / 25.4 * 72;
    else out.size = QPageSize(known.value(p, QPageSize::A4)).size(QPageSize::Point);
    QVector<double> g;  // top right bottom left
    for (const QString& s : set.value(QStringLiteral("margins")).split(QRegularExpression(QStringLiteral("[ ,]+")), Qt::SkipEmptyParts)) g << s.toDouble();
    if (g.size() == 1) g = {g[0], g[0], g[0], g[0]};
    if (g.size() != 4) g = {22, 20, 22, 20};
    if (out.size.width() / 72 * 25.4 - g[1] - g[3] < 20 || out.size.height() / 72 * 25.4 - g[0] - g[2] < 20) g = {10, 10, 10, 10};
    out.margins = QMarginsF(g[3], g[0], g[1], g[2]) * (72 / 25.4);
    return out;
}

QString hebrewNumber(int n) {
    static const char* hundreds[] = {"", "ק", "ר", "ש", "ת", "תק", "תר", "תש", "תת", "תתק"};
    static const char* tens[] = {"", "י", "כ", "ל", "מ", "נ", "ס", "ע", "פ", "צ"};
    static const char* ones[] = {"", "א", "ב", "ג", "ד", "ה", "ו", "ז", "ח", "ט"};
    if (n <= 0) return QString::number(n);
    QString s;
    if (n >= 1000) s = hebrewNumber(n / 1000) + QStringLiteral("׳"), n %= 1000;
    s += QString::fromUtf8(hundreds[n / 100]);
    n %= 100;
    if (n == 15) return s + QString::fromUtf8("טו");
    if (n == 16) return s + QString::fromUtf8("טז");
    return s + QString::fromUtf8(tens[n / 10]) + QString::fromUtf8(ones[n % 10]);
}

Result write(const QString& source, const Options& o) {
    Result r;
    Typesetter t(source, o, r);
    r.pdf = t.run();
    if (r.pdf.isEmpty()) {
        r.problems << Problem{0, QCoreApplication::translate("Compose", "The document could not be written.")};
        return r;
    }
    const Registry& reg = t.registry();
    const Opts set = t.settings();
    r.clauses = t.clauses();
    auto take = [&](const qpdftools::Result& x) {
        if (x.ok()) r.pdf = x.data;
    };
    if (!reg.heads.isEmpty()) take(access::setOutline(r.pdf, {}, outlineOf(reg, t.paper())));
    r.pdf = withLinks(r.pdf, reg, t.paper(), r.problems);
    if (o.draft) return r;

    QSet<QString> names;
    for (const auto& f : reg.fields) {
        qpdftools::FieldSpec s;
        s.kind = f.kind == QLatin1String("check") ? qpdftools::FieldKind::CheckBox : qpdftools::FieldKind::Text;
        s.page = f.page;
        const QRectF v(f.rect.topLeft() / U, f.rect.size() / U);
        s.rect = QRectF(v.left(), t.paper().height() - v.bottom(), v.width(), v.height());
        const QString asked = f.opts.value(QStringLiteral("name"), QStringLiteral("field"));
        s.tooltip = f.opts.value(QStringLiteral("tip"), asked);
        s.name = asked;
        for (int k = 2; names.contains(s.name); ++k) s.name = QStringLiteral("%1 %2").arg(asked).arg(k);
        names.insert(s.name);
        s.plain = true;
        s.multiline = yes(f.opts.value(QStringLiteral("lines")));
        s.required = yes(f.opts.value(QStringLiteral("required")));
        s.alignment = f.kind == QLatin1String("digits") ? 0 : f.opts.contains(QStringLiteral("center")) ? 1 : t.rtl() && !f.opts.contains(QStringLiteral("ltr")) ? 2 : 0;
        if (f.kind == QLatin1String("digits")) s.maxLength = std::max(1, f.opts.value(QStringLiteral("n"), QStringLiteral("9")).toInt()), s.comb = true;
        s.fontSize = f.kind == QLatin1String("check") ? 0 : std::clamp(std::min(f.size, v.height() * 0.85), 6.0, 14.0);
        take(qpdftools::addField(r.pdf, {}, s));
    }

    QMap<QString, QString> info{{QStringLiteral("Title"), set.value(QStringLiteral("title"))}, {QStringLiteral("Author"), set.value(QStringLiteral("author"))},
                                {QStringLiteral("Subject"), set.value(QStringLiteral("subject"))}, {QStringLiteral("Keywords"), set.value(QStringLiteral("keywords"))}};
    for (auto it = info.begin(); it != info.end();) it = it->isEmpty() ? info.erase(it) : std::next(it);
    if (!info.isEmpty()) take(qpdftools::setInfo(r.pdf, {}, info, false));
    if (info.contains(QStringLiteral("Title"))) take(access::setTitle(r.pdf, {}, info[QStringLiteral("Title")]));
    take(access::setLanguage(r.pdf, {}, set.value(QStringLiteral("lang"), t.rtl() ? QStringLiteral("he-IL") : QStringLiteral("en-US"))));

    PdfDocument::OpenStatus st;
    if (auto doc = PdfDocument::fromData(r.pdf, {}, &st)) {
        const auto known = elementsOf(reg, doc->pageCount());
        take(access::autoTag(*doc, &known));
    }
    if (auto doc = PdfDocument::fromData(r.pdf, {}, &st)) {
        // with its pictures, each by a name of its own
        QString kept = source;
        QSet<QString> used;
        for (auto it = t.pictures().begin(); it != t.pictures().end(); ++it) {
            QFile f(it.value());
            if (!f.open(QIODevice::ReadOnly)) continue;
            const QFileInfo fi(it.value());
            QString name = fi.fileName();
            for (int k = 2; used.contains(name.toLower()); ++k) name = QStringLiteral("%1-%2.%3").arg(fi.completeBaseName()).arg(k).arg(fi.suffix());
            used.insert(name.toLower());
            doc->addAttachment(QLatin1String(kPicture) + name, f.readAll());
            if (name != it.key()) kept.replace(QStringLiteral("](") + it.key() + QLatin1Char(')'), QStringLiteral("](") + name + QLatin1Char(')'));
        }
        doc->addAttachment(QLatin1String(kSourceName), kept.toUtf8());
        if (const QByteArray b = doc->saveToBytes(); !b.isEmpty()) r.pdf = b;
    }
    return r;
}

QString sourceOf(const PdfDocument& doc) {
    const auto list = doc.attachments();
    for (int i = 0; i < list.size(); ++i)
        if (list[i].name == QLatin1String(kSourceName)) return QString::fromUtf8(doc.attachmentData(i));
    return {};
}

QString takeOut(const PdfDocument& doc, const QString& dir) {
    const QString source = sourceOf(doc);
    if (source.isEmpty()) return {};
    // (the file may come from anybody: only pictures, and only into this folder)
    static const QStringList kinds{QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("bmp"), QStringLiteral("gif"), QStringLiteral("webp"), QStringLiteral("tif"), QStringLiteral("tiff"), QStringLiteral("svg")};
    const auto list = doc.attachments();
    for (int i = 0; i < list.size(); ++i) {
        if (!list[i].name.startsWith(QLatin1String(kPicture))) continue;
        const QString name = list[i].name.mid(int(sizeof(kPicture)) - 1);
        static const QRegularExpression bad(QStringLiteral("[\\\\/:*?\"<>|\\x00-\\x1f]|^\\.|[. ]$"));
        if (name.isEmpty() || name.size() > 200 || bad.match(name).hasMatch() || !kinds.contains(QFileInfo(name).suffix().toLower())) continue;
        QFile f(QDir(dir).filePath(name));
        if (f.open(QIODevice::WriteOnly)) f.write(doc.attachmentData(i));
    }
    return source;
}

QString Parts::value(const QString& name, const QString& other) const {
    for (const auto& [k, v] : settings)
        if (k == name) return v;
    return other;
}
void Parts::set(const QString& name, const QString& value) {
    for (int i = 0; i < settings.size(); ++i)
        if (settings[i].first == name) {
            if (value.isEmpty()) settings.removeAt(i);
            else settings[i].second = value;
            return;
        }
    if (!value.isEmpty()) settings << qMakePair(name, value);
}

Parts split(const QString& source) {
    Parts p;
    QStringList lines = source.split(QLatin1Char('\n'));
    for (QString& l : lines)
        if (l.endsWith(QLatin1Char('\r'))) l.chop(1);
    int i = 0;
    while (i < lines.size() && lines[i].trimmed().isEmpty()) ++i;
    if (i < lines.size() && lines[i].trimmed() == QLatin1String("---")) {
        int e = i + 1;
        while (e < lines.size() && lines[e].trimmed() != QLatin1String("---")) ++e;
        if (e < lines.size()) {
            for (int k = i + 1; k < e; ++k)
                if (const qsizetype c = lines[k].indexOf(QLatin1Char(':')); c > 0) p.settings << qMakePair(lines[k].left(c).trimmed().toLower(), lines[k].mid(c + 1).trimmed());
            i = e + 1;
        }
    }
    p.bodyLine = i + 1;
    p.body = lines.mid(i).join(QLatin1Char('\n'));
    return p;
}

QString join(const Parts& p) {
    QString s = QStringLiteral("---\n");
    for (const auto& [k, v] : p.settings) s += k + QStringLiteral(": ") + QString(v).replace(QLatin1Char('\n'), QLatin1Char(' ')) + QLatin1Char('\n');
    return s + QStringLiteral("---\n") + p.body;
}

}  // namespace yeria::compose
