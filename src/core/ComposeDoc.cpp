#include "core/ComposeDoc.h"

#include "core/Drawing.h"

#include <QFontDatabase>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QRegularExpression>
#include <QScreen>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>
#include <QTextFrame>
#include <QTextTable>

#include <algorithm>
#include <cmath>
#include <functional>

namespace yeria::compose::page {

using tree::Block;
using tree::Cell;
using tree::Look;
using tree::Opts;
using tree::parseOpts;
using tree::Span;
using tree::Spans;
using tree::yes;

namespace {

constexpr QChar kThing = QChar::ObjectReplacementCharacter;

QString value(const Opts& o, const char* key, const QString& other = {}) { return o.value(QLatin1String(key), other); }
bool has(const Opts& o, const char* key) { return o.contains(QLatin1String(key)); }
bool isHebrewMarker(const QString& m) { return std::any_of(m.begin(), m.end(), [](QChar c) { return c.unicode() >= 0x05D0 && c.unicode() <= 0x05EA; }); }
bool isDigits(const QString& m) { return std::any_of(m.begin(), m.end(), [](QChar c) { return c.isDigit(); }); }
bool isBullet(const QString& m) { return m == QLatin1String("-") || m == QString::fromUtf8("•"); }

// "3." -> kind "1.", number 3
QString markerKind(const QString& m, int* number) {
    *number = 1;
    if (isBullet(m)) return QStringLiteral("-");
    static const QRegularExpression parts(QStringLiteral("^(\\(?)(\\d+|[\\x{05D0}-\\x{05EA}]+|[a-zA-Z])([.)])$"));
    const auto p = parts.match(m);
    if (!p.hasMatch()) return QStringLiteral("1.");
    const QString n = p.captured(2);
    QString one;
    if (n[0].isDigit()) *number = n.toInt(), one = QStringLiteral("1");
    else if (isHebrewMarker(n)) {
        one = QString(QChar(0x05D0));
        for (int k = 1; k < 1000; ++k)
            if (hebrewNumber(k) == n) {
                *number = k;
                break;
            }
    } else {
        *number = n[0].toLower().unicode() - 'a' + 1;
        one = n[0].isLower() ? QStringLiteral("a") : QStringLiteral("A");
    }
    return p.captured(1) + one + p.captured(3);
}
QString markerText(const QString& kind, int n) {
    if (isBullet(kind)) return QStringLiteral("-");
    QString out = kind;
    for (int i = 0; i < out.size(); ++i) {
        const QChar c = out[i];
        if (c.isDigit()) return out.replace(i, 1, QString::number(n));
        if (c.unicode() == 0x05D0) return out.replace(i, 1, hebrewNumber(n));
        if (c == 'a' || c == 'A') return out.replace(i, 1, QString(QChar(c.unicode() + (n - 1) % 26)));
    }
    return out;
}

// the base that words stand on: of the document, a box, a table
struct Base {
    Face face;
    char align = 'j';
};
Face with(Face f, const Opts& o) {
    if (has(o, "size")) f.size = std::clamp(value(o, "size").toDouble(), 2.0, 300.0);
    if (has(o, "color") && QColor(value(o, "color")).isValid()) f.color = QColor(value(o, "color"));
    if (has(o, "font") && QFontDatabase::hasFamily(value(o, "font"))) f.family = value(o, "font");
    if (has(o, "b")) f.bold = yes(value(o, "b"));
    if (has(o, "i")) f.italic = yes(value(o, "i"));
    return f;
}
char alignOf(const Opts& o, char now, bool rtl) {
    const QString a = value(o, "align");
    if (a == QLatin1String("center")) return 'c';
    if (a == QLatin1String("end") || a == (rtl ? QLatin1String("left") : QLatin1String("right"))) return 'e';
    if (a == QLatin1String("start") || a == (rtl ? QLatin1String("right") : QLatin1String("left"))) return 's';
    if (a == QLatin1String("justify")) return 'j';
    return now;
}
QString alignName(char a) { return a == 'c' ? QStringLiteral("center") : a == 'e' ? QStringLiteral("end") : a == 'j' ? QStringLiteral("justify") : QStringLiteral("start"); }

Base baseOf(const Sheet& s) { return {Face{s.family, s.size}, s.justify ? 'j' : 's'}; }
Base ofTable(Base b, const Opts& o, bool rtl) {
    const double size = b.face.size;
    b.face = with(b.face, o);
    if (!has(o, "size")) b.face.size = size * 0.9;
    b.align = alignOf(o, 's', rtl);
    return b;
}
Base ofCell(Base b, const Opts& o, const Opts& table, bool head, bool rtl) {
    b.face = with(b.face, o);
    if (head) {
        b.face.bold = true;
        b.face.color = QColor(value(table, "head-color", QStringLiteral("#ffffff")));
    }
    b.align = alignOf(o, b.align, rtl);
    return b;
}
Opts optsOf(const QTextFormat& f, int property) { return parseOpts(f.stringProperty(property)); }

Base contextOf(QTextFrame* frame, const Sheet& s) {
    if (!frame || !frame->parentFrame()) return baseOf(s);
    Base b = contextOf(frame->parentFrame(), s);
    const QTextFrameFormat f = frame->frameFormat();
    if (qobject_cast<QTextTable*>(frame)) return ofTable(b, optsOf(f, kTable), s.rtl);
    const Opts o = optsOf(f, kOpts);
    b.face = with(b.face, o);
    b.align = alignOf(o, b.align, s.rtl);
    return b;
}

Face headFace(const Sheet& s, int level) { return Face{s.headFamily, s.headSize[std::clamp(level, 1, 4) - 1], true, false, false, s.accent}; }

}  // namespace

// ===================================================================== how it looks
double unit() {
    const QScreen* s = QGuiApplication::primaryScreen();
    return (s ? qRound(s->logicalDotsPerInchY()) : 96) / 72.0;
}

Sheet Sheet::of(const Parts& parts) {
    Opts o;
    for (const auto& [k, v] : parts.settings) o.insert(k.toLower(), v);
    Sheet s;
    const QString lang = value(o, "lang");
    s.rtl = lang.isEmpty() ? std::any_of(parts.body.begin(), parts.body.end(), [](QChar c) { return c.direction() == QChar::DirR || c.direction() == QChar::DirAL; })
                           : lang.startsWith(QLatin1String("he")) || lang.startsWith(QLatin1String("ar")) || lang.startsWith(QLatin1String("yi"));
    const tree::Paper p = tree::paper(o);
    s.width = p.size.width(), s.height = p.size.height();
    s.top = p.margins.top(), s.right = p.margins.right(), s.bottom = p.margins.bottom(), s.left = p.margins.left();
    auto number = [&](const QString& key, double other) {
        bool ok = false;
        const double v = o.value(key).toDouble(&ok);
        return ok && v > 0 ? v : other;
    };
    auto family = [&](const char* key, const QString& other) { return QFontDatabase::hasFamily(value(o, key)) ? value(o, key) : other; };
    const QStringList usual = s.rtl ? QStringList{QStringLiteral("David"), QStringLiteral("David Libre"), QStringLiteral("Times New Roman")} : QStringList{QStringLiteral("Cambria"), QStringLiteral("Times New Roman")};
    const auto have = std::find_if(usual.begin(), usual.end(), [](const QString& f) { return QFontDatabase::hasFamily(f); });
    s.family = family("font", have == usual.end() ? QFont().family() : *have);
    s.headFamily = family("heading-font", s.family);
    s.size = number(QStringLiteral("size"), 12);
    s.leading = number(QStringLiteral("leading"), 1.45);
    s.space = number(QStringLiteral("space"), 6);
    s.indent = tree::points(value(o, "indent"));
    static const double k[] = {1.75, 1.28, 1.1, 1.0};
    for (int i = 0; i < 4; ++i) s.headSize[i] = number(QStringLiteral("heading%1-size").arg(i + 1), s.size * k[i]);
    s.justify = yes(value(o, "justify"), true);
    s.headCentre = value(o, "heading-align") == QLatin1String("center");
    s.clauses = yes(value(o, "clauses"));
    s.hebrewNotes = value(o, "notes") == QString::fromUtf8("א");
    s.accent = QColor(value(o, "accent", QStringLiteral("#1f4e9e")));
    if (!s.accent.isValid()) s.accent = QColor("#1f4e9e");
    return s;
}

Face faceOf(const QTextCharFormat& f, const Sheet& s) {
    Face out{s.family, s.size};
    if (const QStringList names = f.fontFamilies().toStringList(); !names.isEmpty()) out.family = names.first();
    if (f.fontPointSize() > 0) out.size = std::round(f.fontPointSize() * 100) / 100;
    out.bold = f.fontWeight() >= QFont::DemiBold;
    out.italic = f.fontItalic();
    out.underline = f.fontUnderline();
    if (f.hasProperty(QTextFormat::ForegroundBrush)) out.color = f.foreground().color();
    return out;
}

QTextCharFormat letters(const Face& f, const Sheet& s) {
    QTextCharFormat out;
    if (f.family != s.family) out.setFontFamilies({f.family});
    if (std::abs(f.size - s.size) > 0.004) out.setFontPointSize(std::round(f.size * 100) / 100);
    if (f.bold) out.setFontWeight(QFont::Bold);
    if (f.italic) out.setFontItalic(true);
    if (f.underline) out.setFontUnderline(true);
    if (f.color != QColor(Qt::black)) out.setForeground(f.color);
    return out;
}

Face expected(const QTextBlock& b, const Sheet& s) {
    const QTextBlockFormat f = b.blockFormat();
    const QString kind = f.stringProperty(kKind);
    if (kind == QLatin1String("heading")) return headFace(s, f.intProperty(kLevel));
    QTextCursor c(b);
    QTextFrame* frame = c.currentFrame();
    Base base = contextOf(frame, s);
    if (auto* t = qobject_cast<QTextTable*>(frame)) {
        const QTextTableCell cell = t->cellAt(c);
        base = ofCell(base, optsOf(cell.format(), kCell), optsOf(t->format(), kTable), cell.row() < t->format().headerRowCount(), s.rtl);
    }
    Face out = base.face;
    if (kind == QLatin1String("caption")) out.size *= 0.88, out.color = QColor("#5b6875"), out.bold = false;
    if (kind == QLatin1String("title")) out.bold = true, out.color = QColor(boxColour(frame->frameFormat().stringProperty(kBox)));
    out.size = std::round(out.size * 100) / 100;
    return out;
}

bool fromRight(const QString& words, bool page) {
    int right = 0, left = 0;
    for (QChar c : words) {
        if (c.direction() == QChar::DirR || c.direction() == QChar::DirAL) ++right;
        else if (c.direction() == QChar::DirL) ++left;
    }
    if (right == 0 && left == 0) return page;
    return page ? right > 0 : right > left;
}

Qt::Alignment side(char align, bool rtl) {
    if (align == 'c') return Qt::AlignHCenter;
    if (align == 'j') return Qt::AlignJustify;
    return Qt::AlignAbsolute | ((align == 'e') == rtl ? Qt::AlignLeft : Qt::AlignRight);
}
char sideOf(const QTextBlockFormat& f, bool rtl) {
    const Qt::Alignment a = f.alignment();
    if (a & Qt::AlignHCenter) return 'c';
    if (a & Qt::AlignJustify) return 'j';
    if (!(a & Qt::AlignAbsolute)) return a & Qt::AlignRight ? 'e' : 's';
    return bool(a & Qt::AlignRight) == rtl ? 's' : 'e';
}

static void lineHeight(QTextBlockFormat& f, double size, double leading) { f.setLineHeight(size * leading * unit(), QTextBlockFormat::MinimumHeight); }
// (Qt makes the margins at the sides of a paragraph no larger when the page is; an indent it does. It is counted in tenths of a point)
static void inner(QTextBlockFormat& f, double points) { f.setIndent(int(std::lround(points * 10))); }

QTextBlockFormat paragraph(const Sheet& s) {
    QTextBlockFormat f;
    f.setLayoutDirection(s.rtl ? Qt::RightToLeft : Qt::LeftToRight);
    f.setAlignment(side(s.justify ? 'j' : 's', s.rtl));
    f.setBottomMargin(s.space * unit());
    if (s.indent > 0) f.setTextIndent(s.indent * unit());
    lineHeight(f, s.size, s.leading);
    return f;
}
QTextBlockFormat heading(const Sheet& s, int level) {
    QTextBlockFormat f = paragraph(s);
    const double size = s.headSize[std::clamp(level, 1, 4) - 1];
    f.setProperty(kKind, QStringLiteral("heading"));
    f.setProperty(kLevel, level);
    f.setAlignment(side(s.headCentre ? 'c' : 's', s.rtl));
    f.setTextIndent(s.clauses && level == 1 ? size * 1.5 * unit() : 0);
    f.setTopMargin(size * (level == 1 ? 1.1 : 0.9) * unit());
    f.setBottomMargin(size * (level == 1 ? 0.45 : 0.3) * unit());
    lineHeight(f, size, 1.25);
    return f;
}
QTextBlockFormat item(const Sheet& s, const QString& marker, int level, bool headed) {
    QTextBlockFormat f = paragraph(s);
    f.setProperty(kKind, QStringLiteral("item"));
    f.setProperty(kMarker, marker);
    if (level > 0) f.setProperty(kLevel, level);
    f.setTextIndent(0);
    f.setBottomMargin(s.size * 0.28 * unit());
    double in = s.size * (0.5 + 1.5 * level + (isBullet(marker) ? 1.1 : marker.size() > 2 ? 1.9 : 1.6));
    if (s.clauses && isDigits(marker)) {  // each level under the words of the one above
        static const double widths[] = {2.3, 2.9, 3.5, 4.1};
        const int deep = std::clamp(level + (headed ? 1 : 0), 0, 3);
        in = widths[deep] * s.size;
        for (int k = headed ? 1 : 0; k < deep; ++k) in += widths[k] * s.size;
    }
    inner(f, in);
    return f;
}
QTextBlockFormat caption(const Sheet& s, bool above) {
    QTextBlockFormat f = paragraph(s);
    f.setProperty(kKind, QStringLiteral("caption"));
    f.setAlignment(side(above ? 's' : 'c', s.rtl));
    // room for "טבלה 12: ", that is painted there
    QFont bold(s.family);
    bold.setPointSizeF(100);
    bold.setBold(true);
    const QFontMetricsF m(bold);
    f.setTextIndent(m.horizontalAdvance(s.rtl ? QString::fromUtf8(above ? "טבלה 12: " : "איור 12: ") : above ? QStringLiteral("Table 12: ") : QStringLiteral("Figure 12: ")) / 100 * s.size * 0.88);
    f.setTopMargin(s.size * (above ? 0.6 : 0.25) * unit());
    f.setBottomMargin(s.size * (above ? 0.3 : 1.0) * unit());
    return f;
}

QTextBlockFormat cellParagraph(const Sheet& s, double size, char align) {
    QTextBlockFormat f;
    f.setLayoutDirection(s.rtl ? Qt::RightToLeft : Qt::LeftToRight);
    f.setAlignment(side(align, s.rtl));
    lineHeight(f, size, 1.28);
    return f;
}

QTextCharFormat object(const QString& code, const QTextCharFormat& around) {
    QTextCharFormat f = around;
    f.setObjectType(kObject);
    f.setProperty(kCode, code);
    return f;
}
bool standsAlone(const QString& c) {
    return c.startsWith(QLatin1String("![")) || c.startsWith(QLatin1String("```")) || c.startsWith(QLatin1String("$$")) || c == QLatin1String("---") || c == QLatin1String("---page---") || (c.startsWith('[') && !c.startsWith(QLatin1String("[[")));
}

QString optsText(const Opts& o) {
    QStringList out;
    static const QRegularExpression simple(QStringLiteral("^[^\\s\"{}]+$"));
    for (auto it = o.begin(); it != o.end(); ++it) {
        if (it.value() == QLatin1String("yes")) out << it.key();
        else if (simple.match(it.value()).hasMatch()) out << it.key() + '=' + it.value();
        else out << it.key() + QStringLiteral("=\"") + QString(it.value()).replace('"', QString::fromUtf8("״")).replace('\n', ' ') + '"';
    }
    return out.join(' ');
}

static const QRegularExpression& pictureRe() {
    static const QRegularExpression re(QStringLiteral("^!\\[([^\\]]*)\\]\\(([^)]*)\\)\\s*(?:\\{([^{}]*)\\})?$"));
    return re;
}
static const QRegularExpression& drawingRe() {
    static const QRegularExpression re(QStringLiteral("^```\\s*(\\w+)\\s*(?:\\{(.*)\\})?$"));
    return re;
}
Opts pictureOpts(const QString& code) {
    if (code.startsWith(QLatin1String("!["))) return parseOpts(pictureRe().match(code).captured(3));
    return parseOpts(drawingRe().match(code.section('\n', 0, 0)).captured(2));
}
QString pictureName(const QString& code) { return pictureRe().match(code).captured(2); }
QString withOpts(const QString& code, const Opts& o) {
    const QString words = o.isEmpty() ? QString() : '{' + optsText(o) + '}';
    if (code.startsWith(QLatin1String("!["))) {
        const auto m = pictureRe().match(code);
        return QStringLiteral("![%1](%2)").arg(m.captured(1), m.captured(2)) + words;
    }
    return QStringLiteral("```draw ") + words + '\n' + code.section('\n', 1);
}

QString boxColour(const QString& kind) {
    return kind == QLatin1String("tip") ? QStringLiteral("#1f4e9e") : kind == QLatin1String("warn") ? QStringLiteral("#c2560a") : kind == QLatin1String("calc") ? QStringLiteral("#1d7a46") : QStringLiteral("#222222");
}

void prepare(QTextDocument* doc, const Sheet& s) {
    QFont f(s.family);
    f.setPointSizeF(s.size);
    f.setHintingPreference(QFont::PreferNoHinting);
    doc->setDefaultFont(f);
    doc->setDocumentMargin(0);
    doc->setIndentWidth(unit() / 10);
    QTextOption o = doc->defaultTextOption();
    o.setTextDirection(s.rtl ? Qt::RightToLeft : Qt::LeftToRight);
    o.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
    doc->setDefaultTextOption(o);
    QTextFrameFormat r = doc->rootFrame()->frameFormat();
    const double u = unit();
    r.setTopMargin(s.top * u);
    r.setBottomMargin(s.bottom * u);
    r.setLeftMargin(s.left * u);
    r.setRightMargin(s.right * u);
    doc->rootFrame()->setFrameFormat(r);
}

void dressBox(QTextFrame* box, const Sheet& s) {
    QTextFrameFormat f = box->frameFormat();
    const QString kind = f.stringProperty(kBox);
    const Opts o = optsOf(f, kOpts);
    const double u = unit();
    QColor fill = kind == QLatin1String("tip") ? QColor("#eaf2ff") : kind == QLatin1String("warn") ? QColor("#fff1e3") : kind == QLatin1String("calc") ? QColor("#eaf7ef") : QColor();
    if (has(o, "fill")) fill = QColor(value(o, "fill"));
    if (fill.isValid()) f.setBackground(fill);
    f.setPadding(s.size * 0.7 * u);
    f.setTopMargin(s.size * 0.7 * u);
    f.setBottomMargin(s.size * 0.9 * u);
    f.setBorder(kind == QLatin1String("frame") ? 0.9 * u : 0);
    f.setBorderStyle(QTextFrameFormat::BorderStyle_Solid);
    f.setBorderBrush(QColor(value(o, "edge", boxColour(kind))));
    box->setFrameFormat(f);
}

int logicalColumn(const QTextTable* t, const Sheet& s, int column, int span) { return s.turned() ? t->columns() - column - span : column; }

void dress(QTextTable* t, const Sheet& s) {
    QTextTableFormat f = t->format();
    const Opts o = optsOf(f, kTable);
    const double u = unit();
    const int nc = t->columns(), nr = t->rows(), heads = f.headerRowCount();
    f.setBorderCollapse(true);
    f.setCellSpacing(0);
    f.setCellPadding(0);
    f.setAlignment(Qt::AlignHCenter);
    f.setPageBreakPolicy(QTextFormat::PageBreak_Auto);
    f.setTopMargin(s.size * 0.4 * u);
    f.setBottomMargin(s.size * value(o, "gap", QStringLiteral("0.9")).toDouble() * u);
    double part = 100;
    if (has(o, "width")) part = std::clamp(100 * tree::points(value(o, "width"), s.inner()) / s.inner(), 5.0, 100.0);
    f.setWidth(QTextLength(QTextLength::PercentageLength, part));
    QVector<double> share;
    for (const QString& w : value(o, "widths").split(QRegularExpression(QStringLiteral("[ ,]+")), Qt::SkipEmptyParts)) share << std::max(0.05, w.toDouble());
    while (share.size() < nc) share << 1;
    double sum = 0;
    for (int c = 0; c < nc; ++c) sum += share[c];
    QVector<QTextLength> widths(nc);
    for (int c = 0; c < nc; ++c) widths[s.turned() ? nc - 1 - c : c] = QTextLength(QTextLength::PercentageLength, 100 * share[c] / sum);
    f.setColumnWidthConstraints(widths);
    f.setBorder(0);
    if (f != t->format()) t->setFormat(f);

    const QString border = value(o, "border", QStringLiteral("all"));
    const QColor line(border == QLatin1String("none") ? QStringLiteral("#d5dae0") : value(o, "line", QStringLiteral("#b8c4d3")));
    const auto style = border == QLatin1String("none") ? QTextFrameFormat::BorderStyle_Dotted : QTextFrameFormat::BorderStyle_Solid;
    const double thick = border == QLatin1String("none") ? 1 : std::max(1.0, value(o, "thick", QStringLiteral("0.6")).toDouble() * u);
    const QColor headFill(value(o, "head-fill", s.accent.name()));
    const bool zebra = yes(value(o, "zebra"), heads > 0);
    const Base base = ofTable(contextOf(t->parentFrame(), s), o, s.rtl);
    const double px = base.face.size * 0.42 * u, py = base.face.size * value(o, "pad", QStringLiteral("0.26")).toDouble() * u;
    const double least = tree::points(value(o, "height"));
    for (int r = 0; r < nr; ++r)
        for (int c = 0; c < nc; ++c) {
            QTextTableCell cell = t->cellAt(r, c);
            if (cell.row() != r || cell.column() != c) continue;
            QTextTableCellFormat cf = cell.format().toTableCellFormat();
            const Opts co = optsOf(cf, kCell);
            const QColor fill = has(co, "fill") ? QColor(value(co, "fill")) : r < heads ? headFill : zebra && (r - heads) % 2 == 0 ? QColor("#f5f8fc") : QColor();
            if (fill.isValid()) cf.setBackground(fill);
            else cf.clearBackground();
            const double high = std::max(least, tree::points(value(co, "height"))), text = with(base.face, co).size * 1.28;
            const double pad = high > text ? std::max(py, (high - text) / 2 * u) : py;
            cf.setLeftPadding(px);
            cf.setRightPadding(px);
            cf.setTopPadding(pad);
            cf.setBottomPadding(pad);
            cf.setVerticalAlignment(value(co, "valign") == QLatin1String("top") ? QTextCharFormat::AlignTop : QTextCharFormat::AlignMiddle);
            const bool all = border == QLatin1String("all") || border == QLatin1String("none"), outer = border == QLatin1String("outer");
            auto edge = [&](bool on, auto setWidth, auto setStyle, auto setBrush) {
                (cf.*setWidth)(on ? thick : 0);
                (cf.*setStyle)(on ? style : QTextFrameFormat::BorderStyle_None);
                (cf.*setBrush)(QBrush(line));
            };
            using F = QTextTableCellFormat;
            edge(all || r == 0, &F::setTopBorder, &F::setTopBorderStyle, &F::setTopBorderBrush);
            edge(true, &F::setBottomBorder, &F::setBottomBorderStyle, &F::setBottomBorderBrush);
            edge(all || (outer && c == 0), &F::setLeftBorder, &F::setLeftBorderStyle, &F::setLeftBorderBrush);
            edge(all || (outer && c + cell.columnSpan() == nc), &F::setRightBorder, &F::setRightBorderStyle, &F::setRightBorderBrush);
            if (cf != cell.format()) cell.setFormat(cf);
        }
}

// ===================================================================== from the text to the document
namespace {

// Qt needs a paragraph before a box at the beginning, between two boxes and after the last, and does not show an empty one beside
// a table: of the empty paragraphs between two parts, so many were not written by anybody. (t: a table, b: a box, s: the beginning,
// p: anything else)
int notWritten(char before, char after) {
    const int beside = (before == 't') + (after == 't');
    return beside > 0 ? beside : (before == 'b' || before == 's') && after == 'b' ? 1 : 0;
}

class Builder {
public:
    Builder(QTextCursor& c, const Sheet& s, bool fresh) : m_c(c), m_s(s), m_fresh(fresh) {}

    void blocks(const QVector<Block>& list, const Base& base) {
        auto kind = [&](int i) {
            if (i < 0) return 's';
            if (i >= list.size()) return 'p';
            const Block& b = list[i];
            return b.kind == Block::Table && !b.rows.isEmpty() ? 't' : b.kind == Block::Group && isBox(b) ? 'b' : 'p';
        };
        for (int i = 0; i < list.size(); ++i) {
            if (list[i].kind != Block::Lines) {
                one(list[i], base);
                continue;
            }
            const char next = kind(i + 1);
            const int more = notWritten(kind(i - 1), next == 't' && has(list[i + 1].opts, "caption") ? 'p' : next);
            for (int k = std::clamp(list[i].text.toInt(), 1, 60) + more; k > 0; --k) block(paragraph(m_s), letters(base.face, m_s));
        }
    }

    void spans(const Spans& list, const Face& face) {
        for (const Span& x : list) {
            const QTextCharFormat f = letters(looked(face, x.look), m_s);
            switch (x.kind) {
            case Span::Text:
                if (!x.ref.isEmpty()) thing(QStringLiteral("[[") + x.ref + QStringLiteral("]]"), f);
                else if (!x.link.isEmpty()) {
                    QTextCharFormat l = f;
                    l.setAnchor(true);
                    l.setAnchorHref(x.link);
                    l.setForeground(m_s.accent);
                    m_c.insertText(x.text, l);
                } else m_c.insertText(x.text, f);
                break;
            case Span::Break: m_c.insertText(QString(QChar(0x2028)), f); break;
            case Span::Math: thing('$' + x.text + '$', f); break;
            case Span::Note: thing(QStringLiteral("^[") + x.text + ']', f); break;
            case Span::Object: thing('{' + (x.opts.isEmpty() ? x.text : x.text + ' ' + optsText(x.opts)) + '}', f); break;
            }
        }
    }

private:
    static bool isBox(const Block& b) { return b.text == QLatin1String("tip") || b.text == QLatin1String("warn") || b.text == QLatin1String("calc") || b.text == QLatin1String("frame") || has(b.opts, "fill"); }
    static Face looked(Face f, const Look& k) {
        if (!k.font.isEmpty() && QFontDatabase::hasFamily(k.font)) f.family = k.font;
        if (k.size > 0) f.size = k.size;
        if (k.color.isValid()) f.color = k.color;
        f.bold = (f.bold && !k.light) || k.bold;
        f.italic = f.italic || k.italic;
        f.underline = k.underline;
        return f;
    }
    void thing(const QString& code, const QTextCharFormat& f) { m_c.insertText(QString(kThing), object(code, f)); }

    void block(const QTextBlockFormat& bf, const QTextCharFormat& cf) {
        if (m_fresh) m_c.setBlockFormat(bf), m_c.setBlockCharFormat(cf);
        else m_c.insertBlock(bf, cf);
        m_c.setCharFormat(cf);
        m_fresh = false;
    }
    // what a paragraph says about itself
    QTextBlockFormat said(QTextBlockFormat f, const Opts& o, char align, const Face& face) {
        f.setAlignment(side(alignOf(o, align, m_s.rtl), m_s.rtl));
        if (alignOf(o, align, m_s.rtl) == 'c' || alignOf(o, align, m_s.rtl) == 'e') f.setTextIndent(0);
        Opts rest = o;
        for (const char* k : {"size", "color", "font", "b", "i", "align", "id", "caption"}) rest.remove(QLatin1String(k));
        if (has(o, "before")) f.setTopMargin(value(o, "before").toDouble() * unit());
        if (has(o, "after")) f.setBottomMargin(value(o, "after").toDouble() * unit());
        if (has(o, "indent")) f.setTextIndent(tree::points(value(o, "indent")) * unit());
        if (has(o, "fill")) f.setBackground(QColor(value(o, "fill")));
        if (has(o, "leading") || face.size != m_s.size) {
            const bool head = f.stringProperty(kKind) == QLatin1String("heading");
            f.setLineHeight(face.size * value(o, "leading", QString::number(head ? 1.25 : m_s.leading)).toDouble() * unit(), QTextBlockFormat::MinimumHeight);
        }
        if (!rest.isEmpty()) f.setProperty(kOpts, optsText(rest));
        if (has(o, "id")) f.setProperty(kId, value(o, "id"));
        return f;
    }
    void direct(QTextBlockFormat& f, const Spans& list) {
        QString words;
        for (const Span& x : list)
            if (x.kind == Span::Text) words += x.text;
        f.setLayoutDirection(fromRight(words, m_s.rtl) ? Qt::RightToLeft : Qt::LeftToRight);
    }
    void captionOf(const Opts& o, const Base& base, bool above) {
        if (value(o, "caption").isEmpty()) return;
        Face f = base.face;
        f.size = std::round(f.size * 88) / 100;
        f.color = QColor("#5b6875");
        f.bold = false;
        const Spans words = tree::readInline(value(o, "caption"));
        QTextBlockFormat bf = caption(m_s, above);
        direct(bf, words);
        if (value(o, "numbered") == QLatin1String("no")) bf.setTextIndent(0);
        block(bf, letters(f, m_s));
        spans(words, f);
    }
    void alone(const QString& code, const Opts& o, char align, const Base& base) {
        QTextBlockFormat bf = said(paragraph(m_s), o, align, m_s.size == base.face.size ? base.face : Face{m_s.family, m_s.size});
        if (!code.startsWith(QLatin1String("!["))) bf.setAlignment(side(align, m_s.rtl));
        bf.setTextIndent(0);
        bf.setLineHeight(0, QTextBlockFormat::SingleHeight);
        const QTextCharFormat f = letters(with(base.face, o), m_s);
        block(bf, f);
        thing(code, f);
    }

    void one(const Block& b, const Base& base) {
        const Opts& o = b.opts;
        switch (b.kind) {
        case Block::Paragraph: {
            const Face f = with(base.face, o);
            QTextBlockFormat bf = said(paragraph(m_s), o, base.align, f);
            direct(bf, b.spans);
            block(bf, letters(f, m_s));
            spans(b.spans, f);
            break;
        }
        case Block::Heading: {
            const Face f = with(headFace(m_s, b.level), o);
            QTextBlockFormat bf = said(heading(m_s, b.level), o, m_s.headCentre ? 'c' : 's', f);
            if (yes(value(o, "quiet"))) bf.setTextIndent(0);
            else if (b.level == 1) m_headed = true;
            direct(bf, b.spans);
            block(bf, letters(f, m_s));
            spans(b.spans, f);
            break;
        }
        case Block::Item: {
            const Face f = with(base.face, o);
            int n = 1;
            const QString kind = markerKind(b.text, &n);
            QTextBlockFormat bf = said(item(m_s, kind, std::clamp(b.level, 0, 6), m_headed), o, base.align, f);
            // where its number comes from: the item above, one that is further above, or itself
            if (!isBullet(kind) && !(m_s.clauses && isDigits(kind))) {
                const bool next = !m_fresh && m_c.block().blockFormat().stringProperty(kKind) == QLatin1String("item");
                if (!next) m_run.clear();
                for (auto it = m_run.begin(); it != m_run.end();) it = it.key() > b.level ? m_run.erase(it) : ++it;
                const auto was = m_run.value(b.level);
                if (n != (was.first == kind ? was.second + 1 : 1)) bf.setProperty(kStart, m_last.value(kind + QString::number(b.level)) == n - 1 ? -1 : n);
                m_run.insert(b.level, {kind, n});
                m_last.insert(kind + QString::number(b.level), n);
            }
            direct(bf, b.spans);
            block(bf, letters(f, m_s));
            spans(b.spans, f);
            break;
        }
        case Block::Lines: break;  // (in blocks)
        case Block::Formula: alone(QStringLiteral("$$") + b.text + QStringLiteral("$$"), o, 'c', base); break;
        case Block::Picture:
        case Block::Drawing: {
            Opts own = o;
            own.remove(QStringLiteral("caption"));
            const QString code = b.kind == Block::Picture ? withOpts(QStringLiteral("![](%1)").arg(b.text), own) : withOpts(QStringLiteral("```draw\n") + b.text, own);
            Opts where;
            if (b.kind == Block::Picture && has(o, "align")) where.insert(QStringLiteral("align"), value(o, "align"));
            alone(code, where, 'c', base);
            captionOf(o, base, false);
            break;
        }
        case Block::Rule: alone(QStringLiteral("---"), o, 'c', base); break;
        case Block::PageBreak: alone(QStringLiteral("---page---"), {}, 'c', base); break;
        case Block::Toc: alone(QStringLiteral("[toc]"), {}, 's', base); break;
        case Block::Space: alone(QStringLiteral("[space %1]").arg(b.text.isEmpty() ? QStringLiteral("5mm") : b.text), {}, 'c', base); break;
        case Block::Columns: alone(QStringLiteral("[columns %1]").arg(b.text), {}, 'c', base); break;
        case Block::Group: group(b, base); break;
        case Block::Table: table(b, base); break;
        }
    }

    void group(const Block& b, const Base& base) {
        Base in = base;
        in.face = with(in.face, b.opts);
        in.align = alignOf(b.opts, in.align, m_s.rtl);
        if (!isBox(b)) {  // only a way to say it of several paragraphs
            if (b.text == QLatin1String("center")) in.align = 'c';
            if (b.text == QLatin1String("small")) in.face.size *= 0.85;
            if (!b.spans.isEmpty()) {
                Face f = in.face;
                f.bold = true;
                block(said(paragraph(m_s), {}, in.align, f), letters(f, m_s));
                spans(b.spans, f);
            }
            return blocks(b.children, in);
        }
        QTextFrameFormat ff;
        ff.setProperty(kBox, b.text);
        if (!b.opts.isEmpty()) ff.setProperty(kOpts, optsText(b.opts));
        if (!m_fresh) m_c.movePosition(QTextCursor::EndOfBlock);
        QTextFrame* frame = m_c.insertFrame(ff);
        dressBox(frame, m_s);
        m_fresh = true;
        if (!b.spans.isEmpty()) {
            Face f = in.face;
            f.bold = true;
            f.color = QColor(boxColour(b.text));
            QTextBlockFormat bf = paragraph(m_s);
            bf.setProperty(kKind, QStringLiteral("title"));
            bf.setTextIndent(0);
            bf.setAlignment(side(in.align == 'j' ? 's' : in.align, m_s.rtl));
            bf.setBottomMargin(unit());
            block(bf, letters(f, m_s));
            spans(b.spans, f);
        }
        blocks(b.children, in);
        if (m_fresh || b.children.isEmpty()) block(paragraph(m_s), letters(in.face, m_s));  // (a place to write in)
        m_c.setPosition(frame->lastPosition() + 1);
        after(base);
    }
    void after(const Base& base) {  // the empty paragraph that is always there after a box or a table
        m_c.setBlockFormat(paragraph(m_s));
        m_c.setBlockCharFormat(letters(base.face, m_s));
        m_c.setCharFormat(letters(base.face, m_s));
        m_fresh = true;
    }

    void table(const Block& b, const Base& base) {
        const int nr = int(b.rows.size());
        int nc = 0;
        QVector<QVector<char>> taken(nr);
        struct Put {
            const Cell* cell;
            int row, col, rows;
        };
        QVector<Put> puts;
        for (int r = 0; r < nr; ++r) {
            int c = 0;
            for (const Cell& cell : b.rows[r]) {
                while (c < taken[r].size() && taken[r][c]) ++c;
                const int rows = std::min(cell.rows, nr - r);
                for (int i = 0; i < rows; ++i) {
                    if (taken[r + i].size() < c + cell.cols) taken[r + i].resize(c + cell.cols);
                    for (int j = 0; j < cell.cols; ++j) taken[r + i][c + j] = 1;
                }
                puts << Put{&cell, r, c, rows};
                c += cell.cols;
                nc = std::max(nc, c);
            }
        }
        if (nc == 0 || nr == 0) return;
        captionOf(b.opts, base, true);
        Opts own = b.opts;
        own.remove(QStringLiteral("caption"));
        QTextTableFormat tf;
        tf.setProperty(kTable, optsText(own));
        tf.setHeaderRowCount(std::min(b.headRows, nr));
        if (!m_fresh) m_c.movePosition(QTextCursor::EndOfBlock);
        QTextTable* t = m_c.insertTable(nr, nc, tf);
        const Base in = ofTable(base, own, m_s.rtl);
        for (const Put& p : std::as_const(puts))
            if (p.cell->cols > 1 || p.rows > 1) t->mergeCells(p.row, m_s.turned() ? nc - p.col - p.cell->cols : p.col, p.rows, p.cell->cols);
        for (const Put& p : std::as_const(puts)) {
            QTextTableCell cell = t->cellAt(p.row, m_s.turned() ? nc - p.col - p.cell->cols : p.col);
            Opts co = p.cell->opts;
            for (const char* k : {"cols", "rows", "align"}) co.remove(QLatin1String(k));
            Base at = ofCell(in, p.cell->opts, own, p.row < b.headRows, m_s.rtl);
            const QChar column = p.col < b.columnAligns.size() ? b.columnAligns[p.col] : QChar(' ');
            if (!has(p.cell->opts, "align") && column != ' ' && column != 's') at.align = column == 'e' ? 'e' : 'c';
            QTextBlockFormat bf = cellParagraph(m_s, at.face.size, at.align);
            direct(bf, p.cell->spans);
            QTextCursor w = cell.firstCursorPosition();
            w.setBlockFormat(bf);
            // (the sign that opens a cell is also the beginning of its first paragraph: one format for both)
            QTextCharFormat cf = cell.format();
            cf.merge(letters(at.face, m_s));
            if (!co.isEmpty()) cf.setProperty(kCell, optsText(co));
            cell.setFormat(cf);
            Builder(w, m_s, false).spans(p.cell->spans, at.face);
        }
        // (places that no cell was written for)
        for (int r = 0; r < nr; ++r)
            for (int c = 0; c < nc; ++c)
                if (c >= taken[r].size() || !taken[r][c]) {
                    QTextTableCell cell = t->cellAt(r, m_s.turned() ? nc - 1 - c : c);
                    cell.firstCursorPosition().setBlockFormat(cellParagraph(m_s, in.face.size, 's'));
                    QTextCharFormat cf = cell.format();
                    cf.merge(letters(in.face, m_s));
                    cell.setFormat(cf);
                }
        dress(t, m_s);
        m_c.setPosition(t->lastPosition() + 1);
        after(base);
    }

private:
    QTextCursor& m_c;
    const Sheet& m_s;
    bool m_fresh, m_headed = false;
    QHash<int, QPair<QString, int>> m_run;
    QHash<QString, int> m_last;
};

}  // namespace

void write(QTextDocument* doc, const Parts& parts) {
    const Sheet s = Sheet::of(parts);
    const bool undo = doc->isUndoRedoEnabled();
    doc->setUndoRedoEnabled(false);
    doc->clear();
    prepare(doc, s);
    QTextCursor c(doc);
    c.beginEditBlock();
    const Base base = baseOf(s);
    c.setBlockFormat(paragraph(s));
    c.setBlockCharFormat(letters(base.face, s));
    c.setCharFormat(letters(base.face, s));
    Builder b(c, s, true);
    b.blocks(tree::read(parts.body, nullptr), base);
    c.endEditBlock();
    doc->setUndoRedoEnabled(undo);
}

void insert(QTextCursor& at, const QString& body, const Sheet& s) {
    const QVector<Block> list = tree::read(body, nullptr);
    if (list.isEmpty()) return;
    at.beginEditBlock();
    if (at.hasSelection()) at.removeSelectedText();
    QTextFrame* frame = at.currentFrame();
    const bool cell = qobject_cast<QTextTable*>(frame);
    const Base base = contextOf(frame, s);
    if (cell || (list.size() == 1 && list[0].kind == Block::Paragraph)) {  // into the words that are there
        const Face f = faceOf(at.charFormat().objectType() == kObject || at.charFormat().isAnchor() ? at.blockCharFormat() : at.charFormat(), s);
        Builder b(at, s, false);
        bool first = true;
        std::function<void(const QVector<Block>&)> all = [&](const QVector<Block>& blocks) {
            for (const Block& x : blocks) {
                QVector<Spans> lines;
                if (!x.spans.isEmpty()) lines << x.spans;
                for (const auto& row : x.rows)
                    for (const Cell& c : row) lines << c.spans;
                for (const Spans& l : std::as_const(lines)) {
                    if (!first) at.insertBlock();
                    first = false;
                    b.spans(l, list.size() == 1 ? with(f, x.opts) : f);
                }
                all(x.children);
            }
        };
        all(list);
    } else {
        const bool empty = at.block().length() == 1;
        const bool middle = !empty && !at.atBlockEnd();
        if (middle) {
            if (at.atBlockStart()) {
                at.insertBlock();
                at.movePosition(QTextCursor::PreviousBlock);
            } else {
                at.insertBlock();
                at.movePosition(QTextCursor::PreviousBlock);
                at.movePosition(QTextCursor::EndOfBlock);
            }
        }
        Builder b(at, s, at.block().length() == 1);
        b.blocks(list, base);
    }
    at.endEditBlock();
}

// ===================================================================== from the document to the text
namespace {

struct Out {
    QString s;
    QVector<int> at;
    void put(const QString& t, int position) {
        s += t;
        at.insert(at.size(), t.size(), position);
    }
    void put(QChar c, int position) {
        s += c;
        at << position;
    }
};

struct Run {
    QString text;       // one piece of words
    int position = 0;
    Face face;
    QString link, code;
};

QVector<Run> runsOf(const QTextBlock& b, const Sheet& s) {
    QVector<Run> out;
    for (auto it = b.begin(); !it.atEnd(); ++it) {
        const QTextFragment f = it.fragment();
        if (!f.isValid()) continue;
        const QTextCharFormat cf = f.charFormat();
        if (cf.objectType() == kObject) {
            for (int i = 0; i < f.length(); ++i) out << Run{QString(kThing), f.position() + i, faceOf(cf, s), {}, cf.stringProperty(kCode)};
            continue;
        }
        QString t = f.text();
        t.remove(kThing);  // (something that came from elsewhere)
        if (t.isEmpty()) continue;
        Run r{t, f.position(), faceOf(cf, s), cf.isAnchor() ? cf.anchorHref() : QString(), {}};
        if (!r.link.isEmpty()) r.face.underline = false;
        out << r;
    }
    // spaces look as the words before them
    for (int i = 1; i < out.size(); ++i)
        if (out[i].code.isEmpty() && out[i].text.trimmed().isEmpty() && !out[i].face.underline && out[i].link.isEmpty()) {
            const bool under = out[i].face.underline;
            out[i].face = out[i - 1].face;
            out[i].face.underline = under;
        }
    for (int i = int(out.size()) - 1; i > 0; --i)
        if (Run &a = out[i - 1], &b = out[i]; a.code.isEmpty() && b.code.isEmpty() && a.link == b.link && a.face == b.face && a.position + a.text.size() == b.position) {
            a.text += b.text;
            out.remove(i);
        }
    return out;
}

bool dangerous(const QString& line) {  // words that would be read as signs at the beginning of a line
    static const QRegularExpression re(QStringLiteral("^\\s*(?:#{1,4}\\s|[-•]\\s|\\(?\\d{1,3}[.)]\\s|[\\x{05D0}-\\x{05EA}]{1,3}[.)]\\s|[a-zA-Z][.)]\\s|\\||:::|```|---|!|:?-+:?\\s*$|[-•]$|\\\\\\s*$)"));
    return re.match(line).hasMatch();
}

QString difference(const Face& now, const Face& base, bool all) {  // (all: also what only a whole paragraph can say)
    Opts o;
    if (now.family != base.family) o.insert(QStringLiteral("font"), now.family);
    if (std::abs(now.size - base.size) > 0.02) o.insert(QStringLiteral("size"), QString::number(now.size));
    if (now.color != base.color) o.insert(QStringLiteral("color"), now.color.name());
    if (now.bold != base.bold) o.insert(QStringLiteral("b"), now.bold ? QStringLiteral("yes") : QStringLiteral("no"));
    if (now.italic != base.italic) o.insert(QStringLiteral("i"), now.italic ? QStringLiteral("yes") : QStringLiteral("no"));
    if (!all && now.underline != base.underline) o.insert(QStringLiteral("u"), now.underline ? QStringLiteral("yes") : QStringLiteral("no"));
    return optsText(o);
}

class Writer {
public:
    explicit Writer(const Sheet& s) : m_s(s) {}
    Out out;

    enum class In { Paragraph, Item, Heading, Cell };

    // `indent`: before each line but the first
    void words(const QVector<Run>& runs, const Face& base, In in, const QString& indent = {}) {
        bool lineStart = true;
        const QString newLine = in == In::Cell || in == In::Heading ? QStringLiteral("<br>") : QStringLiteral("\\\n") + indent;
        int last = int(runs.size()) - 1;
        // (an empty line at the end is not seen)
        auto bareEnd = [&](int i) { return runs[i].code.isEmpty() && runs[i].text.trimmed().isEmpty(); };
        while (last >= 0 && bareEnd(last) && runs[last].text.contains(QChar(0x2028))) --last;
        bool afterDigit = false, afterFormula = false;
        for (int i = 0; i <= last; ++i) {
            const Run& r = runs[i];
            Face face = r.face;
            if (!r.link.isEmpty()) face.color = base.color;
            const QString look = difference(face, base, false);
            if (lineStart && (in == In::Paragraph || in == In::Item) && look.isEmpty()) guard(runs, i, last, in);
            if (!look.isEmpty()) out.put('{' + look + '}', r.position);
            if (!r.code.isEmpty()) {
                if (r.code[0] == '$' && afterDigit) out.put(QStringLiteral("{/}"), r.position);
                out.put(in == In::Cell ? QString(r.code).replace('\n', ' ') : r.code, r.position);
                afterFormula = r.code[0] == '$';
                afterDigit = false;
                lineStart = false;
            } else if (!r.link.isEmpty()) {
                out.put('[' + QString(r.text).replace('[', '(').replace(']', ')').replace(QChar(0x2028), ' ') + QStringLiteral("](") + r.link + ')', r.position);
                afterDigit = afterFormula = lineStart = false;
            } else {
                const QString& t = r.text;
                if (afterFormula && t[0].isDigit()) out.put(QStringLiteral("{/}"), r.position);
                for (int k = 0; k < t.size(); ++k) {
                    const QChar c = t[k];
                    const int at = r.position + k;
                    if (c == QChar(0x2028) || c == '\n' || c == QChar(0x2029)) {
                        out.put(newLine, at);
                        lineStart = true;
                        if ((in == In::Paragraph || in == In::Item) && dangerous(t.mid(k + 1).section(QChar(0x2028), 0, 0) + ' ')) out.put(QStringLiteral("{/}"), at);
                        else if (t.mid(k + 1).section(QChar(0x2028), 0, 0).trimmed().isEmpty() && in != In::Cell && in != In::Heading) out.put(QStringLiteral("{/}"), at);  // an empty line of the same paragraph
                        continue;
                    }
                    lineStart = false;
                    if (c == '_') {  // a line to write on stays as it is
                        int n = 1;
                        while (k + n < t.size() && t[k + n] == '_') ++n;
                        if (n >= 4) {
                            for (int j = 0; j < n; ++j) out.put(c, at + j);
                            k += n - 1;
                            continue;
                        }
                    }
                    if (QStringLiteral("\\*_${[]").contains(c) || ((c == '|' || c == '}') && in == In::Cell)) out.put('\\', at);
                    out.put(c == '\t' ? QChar(' ') : c, at);
                }
                afterDigit = !t.isEmpty() && t.back().isDigit();
                afterFormula = false;
            }
            if (!look.isEmpty()) out.put(QStringLiteral("{/}"), r.position + int(r.text.size()) - 1), afterDigit = afterFormula = false;
        }
    }

    static Face uniform(const QVector<Run>& runs, const Face& base) {
        const Face* one = nullptr;
        for (const Run& r : runs) {
            if ((r.code.isEmpty() && r.text.trimmed().isEmpty()) || r.code.startsWith(QLatin1String("^["))) continue;
            if (!r.link.isEmpty()) return base;
            if (one && !sameButLine(*one, r.face)) return base;
            one = &r.face;
        }
        if (!one) return base;
        Face f = *one;
        f.underline = false;
        return f;
    }

    void frame(QTextFrame* f) {
        struct Unit {
            QTextBlock block;
            QTextFrame* frame = nullptr;
        };
        QVector<Unit> units;
        for (auto it = f->begin(); !it.atEnd(); ++it) it.currentFrame() ? units << Unit{{}, it.currentFrame()} : units << Unit{it.currentBlock(), nullptr};
        auto kind = [&](int i) { return i >= 0 && i < units.size() && !units[i].frame ? units[i].block.blockFormat().stringProperty(kKind) : QString(); };
        const Base base = contextOf(f, m_s);
        int empty = 0, emptyAt = 0;
        char before = 's';
        for (int i = 0; i < units.size(); ++i) {
            const Unit& u = units[i];
            if (u.frame) {
                const char now = qobject_cast<QTextTable*>(u.frame) ? 't' : 'b';
                empty = std::max(0, empty - notWritten(before, now));
                flushEmpty(empty, emptyAt);
                before = now;
                if (auto* t = qobject_cast<QTextTable*>(u.frame)) {
                    // its name is above it (with the empty paragraph that is not seen between them, perhaps)
                    int k = i - 1;
                    if (k >= 0 && !units[k].frame && units[k].block.length() == 1) --k;
                    table(t, kind(k) == QLatin1String("caption") && !(k > 0 && isPicture(units, k - 1)) ? units[k].block : QTextBlock());
                } else box(u.frame);
                continue;
            }
            const QTextBlock& b = u.block;
            const bool lastOne = i + 1 == units.size();
            if (kind(i) == QLatin1String("title")) {
                before = 'p';
                continue;
            }
            const QVector<Run> runs = runsOf(b, m_s);
            const bool blank = std::all_of(runs.begin(), runs.end(), [](const Run& r) { return r.code.isEmpty() && r.text.trimmed().isEmpty(); });
            if (blank && kind(i) != QLatin1String("item")) {
                if (kind(i) == QLatin1String("caption") || lastOne) continue;
                if (empty++ == 0) emptyAt = b.position();
                continue;
            }
            if (kind(i) == QLatin1String("caption")) {
                int next = i + 1;
                if (next < units.size() && !units[next].frame && units[next].block.length() == 1) ++next;
                const bool ofTable = next < units.size() && qobject_cast<QTextTable*>(units[next].frame);
                if ((i > 0 && isPicture(units, i - 1)) || ofTable) {  // (written with what it is the name of)
                    empty = std::max(0, empty - notWritten(before, 'p'));
                    flushEmpty(empty, emptyAt);
                    before = 'p';
                    continue;
                }
            }
            empty = std::max(0, empty - notWritten(before, 'p'));
            flushEmpty(empty, emptyAt);
            before = 'p';
            paragraph(b, runs, base, i + 1 < units.size() && kind(i + 1) == QLatin1String("caption") ? units[i + 1].block : QTextBlock());
        }
    }

private:
    static bool sameButLine(Face a, const Face& b) {
        a.underline = b.underline;
        return a == b;
    }
    template <typename Units> bool isPicture(const Units& units, int i) const {
        if (units[i].frame) return false;
        for (const Run& r : runsOf(units[i].block, m_s))
            if (r.code.startsWith(QLatin1String("![")) || r.code.startsWith(QLatin1String("```"))) return true;
        return false;
    }
    void guard(const QVector<Run>& runs, int i, int last, In in) {
        QString line;
        for (int k = i; k <= last && line.size() < 8; ++k) line += runs[k].code.isEmpty() ? runs[k].text : QStringLiteral("x");
        line = line.section(QChar(0x2028), 0, 0);
        if (in == In::Paragraph ? dangerous(line + ' ') : line.isEmpty()) out.put(QStringLiteral("{/}"), runs[i].position);
    }
    // between two parts of the document; items of one list stay together
    void separate(bool item, int position) {
        if (!out.s.isEmpty() && !m_open) out.put(item && m_wasItem ? QStringLiteral("\n") : QStringLiteral("\n\n"), position);
        m_wasItem = item;
        m_open = false;
    }
    void flushEmpty(int& n, int position) {
        if (n > 0) {
            separate(false, position);
            out.put(QStringLiteral("[lines %1]").arg(n), position);
        }
        n = 0;
    }
    void line(const Opts& o, int position) {
        if (!o.isEmpty()) out.put('{' + optsText(o) + QStringLiteral("}\n"), position);
    }
    static Opts merge(Opts a, const Opts& b) {
        for (auto it = b.begin(); it != b.end(); ++it) a.insert(it.key(), it.value());
        return a;
    }
    QString plain(const QTextBlock& b, bool braces) const {  // of a caption or a title: no signs in it
        QString t;
        for (const Run& r : runsOf(b, m_s)) {
            if (r.code.startsWith('$') && braces) t += r.code;
            else if (r.code.startsWith('$')) t += drawing::formulaAsText(QString(r.code).remove('$'));
            else if (r.code.isEmpty()) t += r.text;
        }
        t.replace(QChar(0x2028), ' ').replace('"', QString::fromUtf8("״")).replace('[', '(').replace(']', ')');
        if (!braces) t.replace('{', '(').replace('}', ')');
        return t.simplified();
    }

    void paragraph(const QTextBlock& b, const QVector<Run>& all, const Base& base, const QTextBlock& captionBlock) {
        const QTextBlockFormat f = b.blockFormat();
        const QString kind = f.stringProperty(kKind);
        const int at = b.position();
        // a picture or a line across the page is a part by itself; words beside it are paragraphs of their own
        const auto alone = std::find_if(all.begin(), all.end(), [](const Run& r) { return !r.code.isEmpty() && standsAlone(r.code); });
        if (alone != all.end()) {
            const int k = int(alone - all.begin());
            const QVector<Run> before = all.mid(0, k), after = all.mid(k + 1);
            auto written = [](const QVector<Run>& v) { return std::any_of(v.begin(), v.end(), [](const Run& r) { return !r.code.isEmpty() || !r.text.trimmed().isEmpty(); }); };
            if (written(before)) paragraph(b, before, base, {});
            separate(false, at);
            const Run& r = *alone;
            QString code = r.code;
            const Opts o = optsOf(f, kOpts);
            if (code.startsWith(QLatin1String("!["))) {
                Opts own = pictureOpts(code);
                own.remove(QStringLiteral("align"));
                if (const char a = sideOf(f, m_s.rtl); a == 's' || a == 'e') own.insert(QStringLiteral("align"), alignName(a));
                code = withOpts(code, own);
                if (captionBlock.isValid()) code.replace(0, 3, QStringLiteral("![") + plain(captionBlock, true) + ']');
            } else if (code.startsWith(QLatin1String("```")) && captionBlock.isValid() && !plain(captionBlock, true).isEmpty()) {
                Opts own = pictureOpts(code);
                own.insert(QStringLiteral("caption"), plain(captionBlock, true));
                code = withOpts(code, own);
            } else if (code.startsWith(QLatin1String("$$"))) {
                const QString look = difference(r.face, base.face, true);
                line(merge(o, parseOpts(look)), at);
            } else if (code == QLatin1String("---")) line(o, at);
            out.put(code.startsWith(QLatin1String("```")) ? code.trimmed() + QChar(10) + QStringLiteral("```") : code, r.position);
            if (written(after)) paragraph(b, after, base, {});
            return;
        }
        Opts o = optsOf(f, kOpts);
        const char a = sideOf(f, m_s.rtl);
        const QString id = f.stringProperty(kId);
        if (kind == QLatin1String("heading")) {
            const Face own = headFace(m_s, f.intProperty(kLevel)), whole = uniform(all, own);
            separate(false, at);
            out.put(QString(std::clamp(f.intProperty(kLevel), 1, 4), '#') + ' ', at);
            words(all, whole, In::Heading);
            o = merge(o, parseOpts(difference(whole, own, true)));
            if (a != (m_s.headCentre ? 'c' : 's')) o.insert(QStringLiteral("align"), alignName(a));
            if (!id.isEmpty()) o.insert(QStringLiteral("id"), id);
            const int end = b.position() + b.length() - 1;
            if (!o.isEmpty() || out.s.endsWith('}')) out.put(QStringLiteral(" {") + optsText(o) + '}', end);
            return;
        }
        const bool isItem = kind == QLatin1String("item");
        const Face whole = uniform(all, base.face);
        o = merge(o, parseOpts(difference(whole, base.face, true)));
        if (a != base.align) o.insert(QStringLiteral("align"), alignName(a));
        const bool said = !o.isEmpty();
        separate(isItem && !said, at);
        line(o, at);
        m_wasItem = isItem;
        if (!isItem) return words(all, whole, In::Paragraph);
        const int level = f.intProperty(kLevel);
        const QString indent(level * 2, ' ');
        const bool clause = m_s.clauses && isDigits(f.stringProperty(kMarker));  // (its number is made when the pages are)
        out.put(indent + (clause ? QStringLiteral("1.") : m_numbers.markers.value(at, QStringLiteral("-"))) + ' ', at);
        words(all, whole, In::Item, indent + QStringLiteral("  "));
        if (!id.isEmpty()) out.put(QStringLiteral(" {id=") + id + '}', b.position() + b.length() - 1);
    }

    void box(QTextFrame* f) {
        const int at = f->firstPosition();
        separate(false, at);
        const QTextFrameFormat ff = f->frameFormat();
        QString kind = ff.stringProperty(kBox);
        if (kind.isEmpty()) kind = QStringLiteral("frame");
        out.put(QStringLiteral("::: ") + kind, at);
        const QTextBlock first = f->document()->findBlock(at);
        if (first.isValid() && first.blockFormat().stringProperty(kKind) == QLatin1String("title")) {
            const QString t = plain(first, false);
            if (!t.isEmpty()) out.put(' ' + t, first.position());
        }
        const Opts o = optsOf(ff, kOpts);
        if (!o.isEmpty()) out.put(QStringLiteral(" {") + optsText(o) + '}', at);
        out.put('\n', at);
        m_open = true;
        frame(f);
        out.put(QStringLiteral("\n:::"), f->lastPosition());
        m_wasItem = m_open = false;
    }

    void table(QTextTable* t, const QTextBlock& captionBlock) {
        const QTextTableFormat f = t->format();
        const int at = t->firstPosition(), nc = t->columns(), nr = t->rows(), heads = std::min(f.headerRowCount(), nr);
        separate(false, at);
        Opts o = optsOf(f, kTable);
        if (captionBlock.isValid())
            if (const QString name = plain(captionBlock, false); !name.isEmpty()) o.insert(QStringLiteral("caption"), name);
        line(o, at);
        const Base base = ofTable(contextOf(t->parentFrame(), m_s), optsOf(f, kTable), m_s.rtl);
        struct One {
            QTextTableCell cell;
            char align;
        };
        QVector<QVector<One>> rows(nr);
        QVector<char> columns(nc, 0);
        for (int r = 0; r < nr; ++r)
            for (int c = 0; c < nc; ++c) {  // (c: as it is read)
                const QTextTableCell cell = t->cellAt(r, m_s.turned() ? nc - 1 - c : c);
                const int first = logicalColumn(t, m_s, cell.column(), cell.columnSpan());
                if (cell.row() != r || first != c) continue;
                const char a = sideOf(cell.firstCursorPosition().block().blockFormat(), m_s.rtl);
                rows[r] << One{cell, a == 'j' ? 's' : a};
                char& col = columns[c];
                if (col == 0) col = rows[r].last().align;
                else if (col != rows[r].last().align) col = '-';
            }
        auto rule = [&] {
            out.put('|', at);
            for (int c = 0; c < nc; ++c) out.put(columns[c] == 'c' ? QStringLiteral(":-:|") : columns[c] == 'e' ? QStringLiteral("--:|") : QStringLiteral("---|"), at);
        };
        const bool aligned = std::any_of(columns.begin(), columns.end(), [](char c) { return c == 'c' || c == 'e'; });
        if (heads == 0 && aligned) rule(), out.put('\n', at);
        for (int r = 0; r < nr; ++r) {
            if (r > 0) out.put('\n', at);
            if (r == heads && heads > 0) rule(), out.put('\n', at);
            out.put('|', at);
            for (const One& x : std::as_const(rows[r])) {
                const int c = logicalColumn(t, m_s, x.cell.column(), x.cell.columnSpan());
                const int cellAt = x.cell.firstPosition();
                Opts co = optsOf(x.cell.format(), kCell);
                const Base own = ofCell(base, co, o, r < heads, m_s.rtl);
                if (x.cell.columnSpan() > 1) co.insert(QStringLiteral("cols"), QString::number(x.cell.columnSpan()));
                if (x.cell.rowSpan() > 1) co.insert(QStringLiteral("rows"), QString::number(x.cell.rowSpan()));
                if (const char col = columns[c]; x.align != (col == 'c' || col == 'e' ? col : own.align == 'j' ? 's' : own.align)) co.insert(QStringLiteral("align"), alignName(x.align));
                if (!co.isEmpty()) out.put(QStringLiteral("{:") + optsText(co) + '}', cellAt);
                out.put(' ', cellAt);
                bool first = true;
                int emptyLines = 0;
                for (auto it = x.cell.begin(); !it.atEnd(); ++it) {
                    const QTextBlock b = it.currentBlock();
                    if (!b.isValid()) continue;
                    const QVector<Run> runs = runsOf(b, m_s);
                    if (runs.isEmpty()) {
                        ++emptyLines;
                        continue;
                    }
                    for (int k = first ? 0 : -1; k < emptyLines; ++k) out.put(QStringLiteral("<br>"), b.position());
                    emptyLines = 0;
                    const qsizetype from = out.s.size();
                    if (b.blockFormat().stringProperty(kKind) == QLatin1String("item")) out.put(m_numbers.markers.value(b.position()).replace(QStringLiteral("-"), QString::fromUtf8("•")) + ' ', b.position());
                    words(runs, own.face, In::Cell);
                    if (dangerous(out.s.mid(from) + ' ')) {
                        out.s.insert(from, QStringLiteral("{/}"));
                        out.at.insert(from, 3, b.position());
                    }
                    first = false;
                }
                out.put(QStringLiteral(" |"), x.cell.lastPosition());
            }
        }
        if (heads == nr && heads > 0) out.put('\n', at), rule();
    }

    const Sheet& m_s;
    bool m_wasItem = false, m_open = false;

public:
    Numbers m_numbers;
};

}  // namespace

Text read(const QTextDocument* doc, const Sheet& s) {
    Writer w(s);
    w.m_numbers = number(doc, s);
    w.frame(doc->rootFrame());
    w.out.put('\n', std::max(0, doc->characterCount() - 1));
    return {w.out.s, w.out.at};
}

QString inlineText(const QTextDocument* doc, const Sheet& s) {
    Writer w(s);
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
        if (!w.out.s.isEmpty()) w.out.put(' ', b.position());
        w.words(runsOf(b, s), Face{s.family, s.size}, Writer::In::Cell);
    }
    return w.out.s.replace(QLatin1String("<br>"), QLatin1String(" ")).trimmed();
}

int Text::offsetOfLine(int line) const {
    int from = 0;
    for (; line > 0; --line) {
        const qsizetype e = body.indexOf('\n', from);
        if (e < 0) return int(body.size()) - 1;
        from = int(e) + 1;
    }
    return from;
}
int Text::lineOf(int position) const {
    int best = 0, value = -1;
    for (int i = 0; i < at.size(); ++i)
        if (at[i] <= position && at[i] > value) best = i, value = at[i];
    return int(QStringView(body).left(best).count('\n'));
}

// ===================================================================== numbers
Numbers number(const QTextDocument* doc, const Sheet& s) {
    Numbers out;
    QHash<int, QPair<QString, int>> run;  // of the list that is open: level -> kind, number
    QHash<QString, int> last;
    int counts[5] = {0, 0, 0, 0, 0}, base = 0, notes = 0, tables = 0, figures = 0;
    bool wasItem = false, afterPicture = false;
    for (QTextBlock b = doc->begin(); b.isValid(); b = b.next()) {
        const QTextBlockFormat f = b.blockFormat();
        const QString kind = f.stringProperty(kKind);
        const int at = b.position();
        QString text;
        bool picture = false;
        for (auto it = b.begin(); !it.atEnd(); ++it) {
            const QTextFragment x = it.fragment();
            const QTextCharFormat cf = x.charFormat();
            if (cf.objectType() != kObject) {
                text += x.text();
                continue;
            }
            const QString code = cf.stringProperty(kCode);
            if (code.startsWith(QLatin1String("^[")))
                for (int i = 0; i < x.length(); ++i) out.notes.insert(x.position() + i, s.hebrewNotes ? hebrewNumber(++notes) : QString::number(++notes));
            else if (code.startsWith('$')) text += drawing::formulaAsText(QString(code).remove('$'));
            else if (code.startsWith(QLatin1String("![")) || code.startsWith(QLatin1String("```"))) picture = value(pictureOpts(code), "numbered") != QLatin1String("no");
        }
        const QString id = f.stringProperty(kId);
        const bool isItem = kind == QLatin1String("item");
        if (kind == QLatin1String("heading")) {
            const int level = f.intProperty(kLevel);
            const bool quiet = yes(value(optsOf(f, kOpts), "quiet"));
            QString n;
            if (s.clauses && level == 1) {
                if (quiet) {
                    base = std::max(base, counts[0]);
                    std::fill(std::begin(counts), std::end(counts), 0);
                } else {
                    counts[0] = std::max(counts[0], base) + 1;
                    counts[1] = counts[2] = counts[3] = counts[4] = 0;
                    n = QString::number(counts[0]);
                    out.markers.insert(at, n + '.');
                    out.list << Numbers::Line{at, 0, n, text.simplified(), id};
                }
            }
            if (!quiet && !text.trimmed().isEmpty()) out.headings << Numbers::Line{at, level, n, text.simplified(), id};
        } else if (isItem) {
            const QString marker = f.stringProperty(kMarker);
            const int level = f.intProperty(kLevel);
            if (!wasItem) run.clear();
            for (auto it = run.begin(); it != run.end();) it = it.key() > level ? run.erase(it) : ++it;
            if (s.clauses && isDigits(marker)) {
                const int lv = std::clamp(level, 0, 3) + 1;
                ++counts[lv];
                for (int k = lv + 1; k < 5; ++k) counts[k] = 0;
                QStringList parts;
                for (int k = counts[0] > 0 ? 0 : 1; k <= lv; ++k) parts << QString::number(std::max(1, counts[k]));
                out.markers.insert(at, parts.join('.') + '.');
                out.list << Numbers::Line{at, int(parts.size()) - 1, parts.join('.'), text.simplified(), id};
            } else if (isBullet(marker)) {
                run.insert(level, {marker, 0});
                out.markers.insert(at, QStringLiteral("-"));
            } else {
                const auto was = run.value(level);
                const QString key = marker + QString::number(level);
                const int start = f.intProperty(kStart);
                const int n = start == -1 ? last.value(key) + 1 : start > 0 ? start : was.first == marker ? was.second + 1 : 1;
                run.insert(level, {marker, n});
                last.insert(key, n);
                out.markers.insert(at, markerText(marker, n));
            }
        } else if (kind == QLatin1String("caption")) {
            if (afterPicture) out.markers.insert(at, (s.rtl ? QString::fromUtf8("איור %1:") : QStringLiteral("Figure %1:")).arg(++figures));
            else {
                QTextBlock next = b.next();
                if (next.isValid() && next.length() == 1 && !QTextCursor(next).currentTable()) next = next.next();
                if (const QTextTable* t = next.isValid() ? QTextCursor(next).currentTable() : nullptr; t && value(optsOf(t->format(), kTable), "numbered") != QLatin1String("no"))
                    out.markers.insert(at, (s.rtl ? QString::fromUtf8("טבלה %1:") : QStringLiteral("Table %1:")).arg(++tables));
            }
        }
        if (!id.isEmpty() && out.markers.contains(at)) out.clauses.insert(id, QString(out.markers[at]).remove(QRegularExpression(QStringLiteral("\\.$"))));
        wasItem = isItem;
        afterPicture = picture;
    }
    return out;
}

}  // namespace yeria::compose::page
