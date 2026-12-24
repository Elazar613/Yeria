#include "core/Symbols.h"

#include <QFont>
#include <QGuiApplication>
#include <QImage>
#include <QMutex>
#include <QPainter>
#include <QPainterPath>
#include <QRawFont>
#include <QRegularExpression>
#include <QVector>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string_view>

namespace yeria {

namespace {

// ---- fonts whose codes are known
// Adobe's Symbol encoding, 0x21-0x7E and 0xA0-0xFE (a space: no such sign, or a piece of a tall bracket)
const char32_t kSymbolLow[] =
    U"!∀#∃%&∋()*+,−./0123456789:;<=>?"
    U"≅ΑΒΧΔΕΦΓΗΙϑΚΛΜΝΟ"
    U"ΠΘΡΣΤΥςΩΞΨΖ[∴]⊥_"
    U" αβχδεφγηιϕκλμνο"
    U"πθρστυϖωξψζ{|}~";
const char32_t kSymbolHigh[] =
    U"€ϒ′≤⁄∞ƒ♣♦♥♠↔←↑→↓"
    U"°±″≥×∝∂•÷≠≡≈…  ↵"
    U"ℵℑℜ℘⊗⊕∅∩∪⊃⊇⊄⊂⊆∈∉"
    U"∠∇®©™∏√·¬∧∨⇔⇐⇑⇒⇓"
    U"◊⟨®©™∑          "
    U" ⟩∫            ";

struct Known {
    unsigned char code;
    char32_t sign;
};
const Known kWingdings[] = {
    {0x21, 0x270F}, {0x22, 0x2702}, {0x28, 0x260E}, {0x2A, 0x2709}, {0x46, 0x261E}, {0x4A, 0x263A}, {0x4C, 0x2639},
    {0x6C, 0x25CF}, {0x6D, 0x274D}, {0x6E, 0x25A0}, {0x6F, 0x25A1}, {0x70, 0x25A1}, {0x71, 0x2751}, {0x72, 0x2752},
    {0x73, 0x2B27}, {0x74, 0x29EB}, {0x75, 0x25C6}, {0x76, 0x2756}, {0x77, 0x2B25}, {0x9F, 0x2022}, {0xA1, 0x25CB},
    {0xA7, 0x25AA}, {0xA8, 0x25FB}, {0xAA, 0x2726}, {0xAB, 0x2605}, {0xD8, 0x27A2}, {0xDF, 0x2190}, {0xE0, 0x2192},
    {0xE1, 0x2191}, {0xE2, 0x2193}, {0xE8, 0x2794}, {0xEF, 0x21E6}, {0xF0, 0x21E8}, {0xF1, 0x21E7}, {0xF2, 0x21E9},
    {0xF3, 0x2B04}, {0xFB, 0x2717}, {0xFC, 0x2713}, {0xFD, 0x2612}, {0xFE, 0x2611}};
const Known kWingdings2[] = {{0x4F, 0x2717}, {0x50, 0x2713}, {0x51, 0x2612}, {0x52, 0x2611}, {0x53, 0x2612}, {0x54, 0x2612},
                             {0x97, 0x25CF}, {0x98, 0x25CF}, {0xA2, 0x25A0}, {0xA3, 0x25A1}, {0x81, 0x25CB}, {0x99, 0x25C9}};

// ZapfDingbats: most of its signs are in Unicode in the same order
char32_t dingbat(unsigned c) {
    switch (c) {
    case 0x25: return 0x260E;
    case 0x2A: return 0x261B;
    case 0x2B: return 0x261E;
    case 0x48: return 0x2605;
    case 0x6C: return 0x25CF;
    case 0x6E: return 0x25A0;
    case 0x73: return 0x25B2;
    case 0x74: return 0x25BC;
    case 0x75: return 0x25C6;
    case 0x77: return 0x25D7;
    case 0xA8: return 0x2663;
    case 0xA9: return 0x2666;
    case 0xAA: return 0x2665;
    case 0xAB: return 0x2660;
    case 0xD5: return 0x2192;
    case 0xD6: return 0x2194;
    case 0xD7: return 0x2195;
    case 0xF0: return 0;
    }
    if (c >= 0x21 && c <= 0x7E) return 0x2701 + (c - 0x21);
    if (c >= 0xA1 && c <= 0xA7) return 0x2761 + (c - 0xA1);
    if (c >= 0xAC && c <= 0xB5) return 0x2460 + (c - 0xAC);
    if (c >= 0xB6 && c <= 0xD4) return 0x2776 + (c - 0xB6);
    if (c >= 0xD8 && c <= 0xFE) return 0x2798 + (c - 0xD8);
    return 0;
}

template <size_t N>
char32_t lookUp(const Known (&table)[N], unsigned code) {
    for (const Known& k : table)
        if (k.code == code) return k.sign;
    return 0;
}

bool isPrivate(char32_t c) { return c >= 0xE000 && c <= 0xF8FF; }

// The sign by the font's own table (0: not such a font, or not in the table)
char32_t byTable(const QString& font, char32_t c) {
    const unsigned code = c >= 0xF000 && c <= 0xF0FF ? unsigned(c - 0xF000) : unsigned(c);
    if (code > 0xFF) return 0;
    if (font.startsWith(QLatin1String("Wingdings2"), Qt::CaseInsensitive)) return lookUp(kWingdings2, code);
    if (font.contains(QLatin1String("ZapfDingbats"), Qt::CaseInsensitive)) return dingbat(code);
    if (font.startsWith(QLatin1String("Wingdings3"), Qt::CaseInsensitive)) return 0;
    if (font.startsWith(QLatin1String("Wingdings"), Qt::CaseInsensitive)) return lookUp(kWingdings, code);
    static const QRegularExpression symbol(QStringLiteral("^Symbol(MT|PS|Std|Neu)?([-,].*)?$"), QRegularExpression::CaseInsensitiveOption);
    if (!symbol.match(font).hasMatch()) return 0;
    // (a sign that is already read right may lie in the same places: "°" "±" "×")
    if (!isPrivate(c) && !(c < 0x7F && QChar(ushort(c)).isLetter())) return 0;
    char32_t s = 0;
    if (code >= 0x21 && code <= 0x7E) s = kSymbolLow[code - 0x21];
    else if (code >= 0xA0 && code <= 0xFE) s = kSymbolHigh[code - 0xA0];
    return s == ' ' ? 0 : s;
}

// ---- recognition by shape
constexpr int kSide = 24;  // a shape is compared as a picture of this many dots

struct Shape {
    // softened a little, and softened more; each with its average taken off, of length 1
    static constexpr int count = 2 * kSide * kSide;
    float dots[count];
    double height = 0, middle = 0, width = 0;  // in ems; the middle is above the baseline
    bool valid = false;
};

// `path`: y down, the baseline at 0; `em`: the size of the font it is in
Shape shapeOf(const QPainterPath& path, double em) {
    Shape s;
    const QRectF b = path.boundingRect();
    const double big = std::max(b.width(), b.height());
    if (path.isEmpty() || big < em * 0.02 || big > em * 6) return s;
    constexpr int side = kSide * 3;
    QImage img(side, side, QImage::Format_Grayscale8);
    img.fill(0);
    {
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing);
        const double k = (side - 12) / big;
        p.translate(side / 2.0, side / 2.0);
        p.scale(k, k);
        p.translate(-b.center());
        p.fillPath(path, Qt::white);
    }
    // softened: strokes of another thickness, or a little to the side, still meet
    QVector<float> a(side * side), c(side * side);
    for (int level = 0; level < 2; ++level) {
        const int r = 2 + level * 2;
        for (int y = 0; y < side; ++y)
            for (int x = 0; x < side; ++x) a[y * side + x] = float(img.constScanLine(y)[x]);
        for (int pass = 0; pass < 2; ++pass) {
            for (int y = 0; y < side; ++y)
                for (int x = 0; x < side; ++x) {
                    float t = 0;
                    for (int d = -r; d <= r; ++d) t += x + d >= 0 && x + d < side ? a[y * side + x + d] : 0.f;
                    c[y * side + x] = t;
                }
            for (int y = 0; y < side; ++y)
                for (int x = 0; x < side; ++x) {
                    float t = 0;
                    for (int d = -r; d <= r; ++d) t += y + d >= 0 && y + d < side ? c[(y + d) * side + x] : 0.f;
                    a[y * side + x] = t;
                }
        }
        float* dots = s.dots + level * kSide * kSide;
        double mean = 0, len = 0;
        for (int y = 0; y < kSide; ++y)
            for (int x = 0; x < kSide; ++x) mean += dots[y * kSide + x] = a[(y * 3 + 1) * side + x * 3 + 1];
        mean /= kSide * kSide;
        for (int k = 0; k < kSide * kSide; ++k) {
            dots[k] -= float(mean);
            len += double(dots[k]) * dots[k];
        }
        if (len <= 0) return s;
        for (int k = 0; k < kSide * kSide; ++k) dots[k] /= float(std::sqrt(len));
    }
    s.height = b.height() / em;
    s.width = b.width() / em;
    s.middle = -b.center().y() / em;
    s.valid = true;
    return s;
}

struct Reference {
    char32_t sign;
    bool plain;  // an ordinary letter, digit or punctuation mark
    Shape shape;
};

const char32_t kSigns[] =
    U"ΓΔΘΛΞΠΣΦΨΩαβγδεζηθικλμνξπρσςτυφχψωϑϕϖϵ"
    U"±×÷·−≤≥≠≈≡≅∼∝∞∫∮√∂∇∑∏∈∉∋⊂⊃⊆⊇∪∩∅∧∨¬∀∃∠∥⊥⊕⊗⊙∴∵°′″…⋯⋮≪≫⟨⟩⌈⌉⌊⌋ℓℏℜℑℵ"
    U"←↑→↓↔↕⇐⇒⇔⇑⇓↦⇌↗↘↖↙"
    U"✓✔✗✘☐☑☒•◦■□●○◆◇★☆►▲△▼▽☎✉☺";
const char32_t kPlain[] =
    U"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+=<>()[]{}|/\\,.:;!?*%&#@'\"-_~^";

// (made once; the fonts of the computer: Cambria Math and the others come with Windows)
const QVector<Reference>& references() {
    static QVector<Reference> all;
    static bool made = false;
    static QMutex mutex;
    QMutexLocker lock(&mutex);
    if (made) return all;
    made = true;
    if (!qobject_cast<QGuiApplication*>(QCoreApplication::instance())) return all;
    struct Face {
        const char* family;
        bool italic;
    };
    for (const Face& f : {Face{"Cambria Math", false}, Face{"Times New Roman", false}, Face{"Times New Roman", true}, Face{"Cambria", true},
                          Face{"Segoe UI Symbol", false}, Face{"Arial", false}, Face{"Segoe UI", false}, Face{"Calibri", false}, Face{"Times New Roman Bold", false}}) {
        const bool bold = QLatin1String(f.family).endsWith(QLatin1String(" Bold"));
        const QString family = QString::fromLatin1(f.family).remove(QLatin1String(" Bold"));
        QFont font(family);
        font.setBold(bold);
        font.setPixelSize(100);
        font.setItalic(f.italic);
        font.setStyleStrategy(QFont::NoFontMerging);
        const QRawFont raw = QRawFont::fromFont(font);
        if (!raw.isValid() || raw.familyName() != family) continue;
        auto add = [&](const char32_t* signs, bool plain) {
            for (; *signs; ++signs) {
                const QList<quint32> g = raw.glyphIndexesForString(QString::fromUcs4(signs, 1));
                if (g.size() != 1 || !g[0]) continue;
                const Shape s = shapeOf(raw.pathForGlyph(g[0]), 100);
                if (s.valid) all.push_back({*signs, plain, s});
            }
        };
        add(kSigns, false);
        add(kPlain, true);
    }
    return all;
}

QPainterPath outline(FPDF_FONT font, char32_t code) {
    QPainterPath out;
    FPDF_GLYPHPATH g = FPDFFont_GetGlyphPath(font, code, 100);
    if (!g) return out;
    QPointF bezier[3];
    int have = 0;
    for (int i = 0; i < FPDFGlyphPath_CountGlyphSegments(g); ++i) {
        FPDF_PATHSEGMENT s = FPDFGlyphPath_GetGlyphPathSegment(g, i);
        float x = 0, y = 0;
        if (!s || !FPDFPathSegment_GetPoint(s, &x, &y)) continue;
        const QPointF p(x * 100, -y * 100);  // (it is given in ems, whatever size is asked for)
        switch (FPDFPathSegment_GetType(s)) {
        case FPDF_SEGMENT_MOVETO: out.moveTo(p); have = 0; break;
        case FPDF_SEGMENT_LINETO: out.lineTo(p); have = 0; break;
        case FPDF_SEGMENT_BEZIERTO:
            bezier[have++] = p;
            if (have == 3) {
                out.cubicTo(bezier[0], bezier[1], bezier[2]);
                have = 0;
            }
            break;
        default: break;
        }
        if (FPDFPathSegment_GetClose(s)) out.closeSubpath();
    }
    out.setFillRule(Qt::WindingFill);
    return out;
}

// How alike two shapes are, 0..1: the picture, and also the size and the place over the line ("·" and
// "•" and "." are the same picture; so are "−" and "_")
double likeness(const Shape& a, const Shape& b) {
    double dot = 0;
    for (int i = 0; i < Shape::count; ++i) dot += double(a.dots[i]) * b.dots[i] / 2;
    const double big = std::max(a.height, a.width) / std::max(b.height, b.width);
    const double size = std::abs(std::log(std::max(0.01, big)));
    const double place = std::abs(a.middle - b.middle);
    // "→" is not a thin "−"
    auto thin = [](const Shape& x) { return std::min(x.height, x.width) / std::max(x.height, x.width); };
    dot -= 0.5 * std::max(0.0, std::abs(thin(a) - thin(b)) - 0.1);
    return dot - 0.12 * std::max(0.0, size - 0.1) - 0.4 * std::max(0.0, place - 0.05);
}

// Are most letters of this font what they say they are?
bool lettersAreThemselves(FPDF_FONT font) {
    const QPainterPath none = outline(font, 0xE0FE);  // what is drawn for a letter that the font does not have
    int same = 0, other = 0;
    for (char32_t c : std::u32string_view(U"aegnrstxABDEGKRSX0123456789bdfhkmpquyz")) {
        const QPainterPath path = outline(font, c);
        if (path.isEmpty() || path == none) continue;
        const Shape s = shapeOf(path, 100);
        if (!s.valid) continue;
        double own = -1, best = -1;
        for (const Reference& r : references()) {
            const double v = likeness(s, r.shape);
            if (r.sign == c) own = std::max(own, v);
            best = std::max(best, v);
        }
        ++(own > 0.8 && own > best - 0.12 ? same : other);
        if (same + other >= 16) break;
    }
    return same >= 3 && same > other * 2;
}

char32_t byShape(FPDF_FONT font, const QString& name, char32_t code, bool honest) {
    const QVector<Reference>& refs = references();
    if (refs.isEmpty()) return code;
    const Shape s = shapeOf(outline(font, code), 100);
    if (!s.valid) return code;
    // the most alike sign, the most alike ordinary letter, and how alike it is to what it says it is
    const Reference *sign = nullptr, *letter = nullptr;
    double signIs = -1, letterIs = -1, own = -1;
    for (const Reference& r : refs) {
        const double v = likeness(s, r.shape);
        if (r.sign == code) own = std::max(own, v);
        if (double& most = r.plain ? letterIs : signIs; v > most) {
            most = v;
            (r.plain ? letter : sign) = &r;
        }
    }
    if (!sign || !letter) return code;
    // in a font of Greek letters "ν" is not "v" and "ρ" is not "p"
    const bool greek = name.contains(QLatin1String("Greek"), Qt::CaseInsensitive);
    const bool isSign = signIs > letterIs - (greek ? 0.1 : 0.0);
    const Reference* is = isSign ? sign : letter;
    const double best = isSign ? signIs : letterIs;
    double next = -1;  // the most alike of the other signs
    for (const Reference& r : refs)
        if (!r.plain && r.sign != sign->sign) next = std::max(next, likeness(s, r.shape));
    // (a letter for a letter only when there is no doubt at all)
    const bool aLetter = QChar::isLetterOrNumber(is->sign) && is->plain;
    const bool sure = best >= (aLetter ? 0.92 : greek ? 0.65 : 0.72) && (best >= 0.82 || best - next >= 0.03) &&
                      own < best - (honest || aLetter ? 0.35 : greek ? 0.03 : 0.08);
    if (const QByteArray to = qgetenv("YERIA_DEBUG_SYMBOLS"); !to.isEmpty()) {
        fprintf(stderr, "symbol %s U+%04X %s U+%04X %.3f (sign %.3f letter %.3f) own %.3f\n", qPrintable(name), unsigned(code), sure ? "is" : "is not", unsigned(is->sign), best, signIs, letterIs, own);
        QImage img(200, 200, QImage::Format_RGB32);
        img.fill(Qt::white);
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing);
        p.translate(50, 130);
        p.fillPath(outline(font, code), Qt::black);
        p.end();
        img.save(QString::fromLocal8Bit(to) + QStringLiteral("/%1_%2_%3_%4_%5_%6.png").arg(name).arg(uint(code), 4, 16, QLatin1Char('0'))
                 .arg(uint(is->sign), 4, 16, QLatin1Char('0')).arg(int(best * 100)).arg(int(own * 100)).arg(int(sure)));
    }
    return sure ? is->sign : code;
}

}  // namespace

bool SymbolReader::bracketIsTurned(FPDF_FONT font, char32_t bracket) {
    const char32_t pair = QChar::mirroredChar(bracket);
    if (!font || pair == bracket) return false;
    const Shape s = shapeOf(outline(font, bracket), 100);
    if (!s.valid) return false;
    double own = -1, turned = -1;
    for (const Reference& r : references()) {
        if (r.sign == bracket) own = std::max(own, likeness(s, r.shape));
        else if (r.sign == pair) turned = std::max(turned, likeness(s, r.shape));
    }
    return turned > 0.7 && turned > own + 0.1;
}

char32_t SymbolReader::read(FPDF_TEXTPAGE page, int index, char32_t code) {
    // only a letter that may be something else: signs that the file already names are left alone
    static const QString more = QStringLiteral("\u0152\u0153\u0160\u0161\u0178\u017D\u017E\u0192\u02C6\u02DC\u2020\u2021\u2030\u2039\u203A\u20AC\u2122");
    if (code <= ' ' || code == 0xA0 || code == 0xAD || code == 0xAF || code == 0xB5 || code > 0xFFFF) return code;
    if (code > 0xFF && !isPrivate(code) && !more.contains(QChar(ushort(code)))) return code;
    FPDF_PAGEOBJECT o = FPDFText_GetTextObject(page, index);
    if (!o || (o == m_plain && !isPrivate(code))) return code;
    FPDF_FONT font = FPDFTextObj_GetFont(o);
    if (!font) return code;
    auto f = m_fonts.constFind(font);
    if (f == m_fonts.constEnd()) {
        char name[256] = {};
        const size_t len = FPDFFont_GetBaseFontName(font, name, sizeof name);
        Font is;
        if (len > 1 && len <= sizeof name) is.name = QString::fromUtf8(name);
        if (is.name.size() > 7 && is.name[6] == '+') is.name = is.name.mid(7);
        is.name.remove(' ');
        static const QRegularExpression names(QStringLiteral("(?i:symbol|math|greek|dingbats|euclid|mt-?extra)|^MM[aA-Z]|^CM(MI|SY|EX)|^MS[AB]M|(^|[a-z-])Pi([A-Z0-9-]|$)"));
        is.symbols = names.match(is.name).hasMatch() || is.name.startsWith(QLatin1String("Wingdings"), Qt::CaseInsensitive) ||
                     is.name.startsWith(QLatin1String("Webdings"), Qt::CaseInsensitive);
        if (is.symbols) is.honest = lettersAreThemselves(font);
        f = m_fonts.insert(font, is);
    }
    if (!f->symbols && !isPrivate(code)) {
        m_plain = o;
        return code;
    }
    const auto key = qMakePair(font, code);
    const auto it = m_known.constFind(key);
    if (it != m_known.constEnd()) return it.value();
    char32_t sign = byTable(f->name, code);
    if (!sign) sign = byShape(font, f->name, code, f->honest);
    m_known.insert(key, sign);
    return sign;
}

}  // namespace yeria
