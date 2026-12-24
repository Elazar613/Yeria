#include "core/Symbols.h"

#include <QCryptographicHash>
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

// Fills the dots from a picture of the shape, white on black, of `kSide * 3` dots
void soften(const QImage& img, Shape& s) {
    constexpr int side = kSide * 3;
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
        if (len <= 0) return;
        for (int k = 0; k < kSide * kSide; ++k) dots[k] /= float(std::sqrt(len));
    }
    s.valid = true;
}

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
    soften(img, s);
    if (!s.valid) return s;
    s.height = b.height() / em;
    s.width = b.width() / em;
    s.middle = -b.center().y() / em;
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

// A shape is looked at once, however many pages (and documents) have it: known by its outline.
// (Used with the PDFium lock held.)
QByteArray outlineKey(const QPainterPath& path) {
    QCryptographicHash h(QCryptographicHash::Md5);
    for (int i = 0; i < path.elementCount(); ++i) {
        const QPainterPath::Element e = path.elementAt(i);
        const qint32 v[3] = {qint32(e.type), qint32(std::lround(e.x * 100)), qint32(std::lround(e.y * 100))};
        h.addData(QByteArrayView(reinterpret_cast<const char*>(v), sizeof v));
    }
    return h.result();
}

// Are most letters of this font what they say they are?
bool lookAtLetters(FPDF_FONT font);
bool lettersAreThemselves(FPDF_FONT font) {
    static QHash<QByteArray, bool> known;
    QByteArray key;
    for (char32_t c : std::u32string_view(U"aegnrstxABDEGKRSX0123456789bdfhkmpquyz")) key += outlineKey(outline(font, c));
    const auto it = known.constFind(key);
    if (it != known.cend()) return it.value();
    if (known.size() > 5000) known.clear();
    const bool honest = lookAtLetters(font);
    known.insert(key, honest);
    return honest;
}
bool lookAtLetters(FPDF_FONT font) {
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

char32_t lookAtShape(FPDF_FONT font, const QString& name, char32_t code, bool honest);
char32_t byShape(FPDF_FONT font, const QString& name, char32_t code, bool honest) {
    static QHash<QByteArray, char32_t> known;
    const QByteArray key = outlineKey(outline(font, code)) + QByteArray::number(uint(code)) + (honest ? 'h' : ' ') + name.toUtf8();
    const auto it = known.constFind(key);
    if (it != known.cend()) return it.value();
    if (known.size() > 20000) known.clear();
    const char32_t sign = lookAtShape(font, name, code, honest);
    known.insert(key, sign);
    return sign;
}
char32_t lookAtShape(FPDF_FONT font, const QString& name, char32_t code, bool honest) {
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

namespace {
// Mac text: the characters of bytes 0xA0-0xFA as every reader sees them, and what they are in the Mac's
// Hebrew character set (0: the same sign)
struct MacSign {
    char16_t shown, hebrew;
};
const MacSign kMac[] = {
    // punctuation and digits (byte - 0x80)
    {0x2020, ' '}, {0x00B0, '!'}, {0x00A2, '"'}, {0x00A3, '#'}, {0x00A7, '$'}, {0x2022, '%'}, {0x00B6, '&'}, {0x00DF, '\''},
    {0x00AE, '('}, {0x00A9, ')'}, {0x2122, '*'}, {0x00B4, '+'}, {0x00A8, ','}, {0x2260, '-'}, {0x00C6, '.'}, {0x00D8, '/'},
    {0x221E, '0'}, {0x00B1, '1'}, {0x2264, '2'}, {0x2265, '3'}, {0x00A5, '4'}, {0x00B5, '5'}, {0x2202, '6'}, {0x2211, '7'},
    {0x220F, '8'}, {0x03C0, '9'}, {0x222B, ':'}, {0x00AA, ';'}, {0x00BA, '<'}, {0x03A9, '='}, {0x2126, '='}, {0x00E6, '>'}, {0x00F8, '?'},
    // vowel points
    {0x2206, 0x05BC}, {0x0394, 0x05BC}, {0x00C0, 0x05B8}, {0x00C3, 0x05B7}, {0x00D5, 0x05B5}, {0x0152, 0x05B6}, {0x0153, 0x05B4}, {0x00F7, 0xFB2A},
    {0x25CA, 0xFB2B}, {0x00FF, 0x05BF}, {0x0178, 0x05B0}, {0x2044, 0x05B2}, {0x20AC, 0x05B1}, {0x00A4, 0x05B1}, {0x2039, 0x05BB}, {0x203A, 0x05B9}, {0xFB02, 0x05B3},
    {0x00AB, 0xFB4B}, {0x00BB, 0xFB35},  // (vav with a dot over it, and in it)
    // the letters
    {0x2021, 0x05D0}, {0x00B7, 0x05D1}, {0x201A, 0x05D2}, {0x201E, 0x05D3}, {0x2030, 0x05D4}, {0x00C2, 0x05D5}, {0x00CA, 0x05D6}, {0x00C1, 0x05D7}, {0x00CB, 0x05D8},
    {0x00C8, 0x05D9}, {0x00CD, 0x05DA}, {0x00CE, 0x05DB}, {0x00CF, 0x05DC}, {0x00CC, 0x05DD}, {0x00D3, 0x05DE}, {0x00D4, 0x05DF}, {0xF8FF, 0x05E0}, {0x00D2, 0x05E1},
    {0x00DA, 0x05E2}, {0x00DB, 0x05E3}, {0x00D9, 0x05E4}, {0x0131, 0x05E5}, {0x02C6, 0x05E6}, {0x02DC, 0x05E7}, {0x00AF, 0x05E8}, {0x02D8, 0x05E9}, {0x02D9, 0x05EA}};
char32_t macSign(char32_t c) {
    for (const MacSign& m : kMac)
        if (m.shown == c) return m.hebrew;
    return 0;
}
bool hebrewLetter(char32_t c) { return c >= 0x05D0 && c <= 0x05EA; }
}  // namespace

namespace {
// Which Hebrew letter is drawn? (its code when none is alike)
char32_t hebrewByShape(FPDF_FONT font, char32_t code) {
    static QHash<QByteArray, char32_t> known;
    const QPainterPath path = outline(font, code);
    const QByteArray key = outlineKey(path);
    if (const auto it = known.constFind(key); it != known.cend()) return it.value();
    static const QVector<Reference> letters = [] {
        QVector<Reference> all;
        for (const char* family : {"Arial", "Times New Roman", "David", "Segoe UI", "Tahoma", "Miriam", "Narkisim", "FrankRuehl", "Gisha"}) {
            QFont f(QString::fromLatin1(family));
            f.setPixelSize(100);
            f.setStyleStrategy(QFont::NoFontMerging);
            const QRawFont raw = QRawFont::fromFont(f);
            if (!raw.isValid() || raw.familyName() != QLatin1String(family)) continue;
            QVector<char32_t> signs;
            for (char32_t c = 0x05D0; c <= 0x05EA; ++c) signs << c;
            for (char32_t c = 0xFB2A; c <= 0xFB4E; ++c) signs << c;  // with a dot in them, over them ...
            for (char32_t c : std::as_const(signs)) {
                const QList<quint32> g = raw.glyphIndexesForString(QString::fromUcs4(&c, 1));
                if (g.size() != 1 || !g[0]) continue;
                const Shape s = shapeOf(raw.pathForGlyph(g[0]), 100);
                if (s.valid) all.push_back({c, false, s});
            }
        }
        return all;
    }();
    char32_t is = code;
    const Shape s = shapeOf(path, 100);
    double best = 0.8;
    if (s.valid)
        for (const Reference& r : letters)
            if (const double v = likeness(s, r.shape); v > best) {
                best = v;
                is = r.sign;
            }
    known.insert(key, is);
    return is;
}
}  // namespace

bool SymbolReader::oldHebrewPage(FPDF_TEXTPAGE page) {
    if (m_old >= 0) return m_old > 0;
    // "\u00EC\u00E9\u00F2\u00EC": a page of such letters (French or Spanish has far more plain letters than accented ones)
    int win = 0, macs = 0, latin = 0;
    struct Count {
        int win = 0, mac = 0, latin = 0;
    };
    QHash<FPDF_FONT, Count> fonts;
    FPDF_PAGEOBJECT last = nullptr;
    Count* count = nullptr;
    for (int i = 0; i < FPDFText_CountChars(page); ++i) {
        const char32_t u = FPDFText_GetUnicode(page, i);
        const bool w = u >= 0xE0 && u <= 0xFA, m = hebrewLetter(macSign(u)), l = (u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z');
        if (!w && !m && !l) continue;
        FPDF_PAGEOBJECT o = FPDFText_GetTextObject(page, i);
        if (!count || o != last) count = &fonts[o ? FPDFTextObj_GetFont(o) : nullptr];
        last = o;
        count->win += w;
        count->mac += m;
        count->latin += l;
        win += w;
        macs += m;
        latin += l;
    }
    for (auto it = fonts.cbegin(); it != fonts.cend(); ++it)
        m_kind.insert(it.key(), it->latin > 2 * (it->win + it->mac) ? 0 : it->win > it->mac ? 1 : 2);
    m_old = win + macs < 20 || win + macs < latin ? 0 : win > macs ? 1 : 2;
    return m_old > 0;
}

char32_t SymbolReader::oldHebrew(FPDF_TEXTPAGE page, int index, char32_t code) {
    const bool windows = code >= 0xE0 && code <= 0xFA;
    const char32_t mac = macSign(code);
    // (letters with points of their own stand in the places of English ones)
    const bool plain = m_old != 0 && ((code >= 'A' && code <= 'Z') || (code >= 'a' && code <= 'z') || code == '\\');
    if (m_old == 0 || (!windows && !mac && !plain)) return code;
    if (!oldHebrewPage(page)) return code;
    FPDF_PAGEOBJECT o = FPDFText_GetTextObject(page, index);
    const int kind = m_kind.value(o ? FPDFTextObj_GetFont(o) : nullptr, m_old);
    if (kind == 0 || (kind == 1 && !windows) || (plain && kind != 2)) return code;
    if (plain && o) return hebrewByShape(FPDFTextObj_GetFont(o), code);
    return kind == 1 ? 0x05D0 + (code - 0xE0) : mac ? mac : code;
}

char32_t SymbolReader::digit(FPDF_TEXTPAGE page, int index, char32_t code) {
    FPDF_PAGEOBJECT o = FPDFText_GetTextObject(page, index);
    FPDF_FONT font = o ? FPDFTextObj_GetFont(o) : nullptr;
    double l, r, b, t;
    FS_MATRIX m{};
    if (!font || !FPDFText_GetCharBox(page, index, &l, &r, &b, &t) || !FPDFText_GetMatrix(page, index, &m) || std::abs(m.b) + std::abs(m.c) > 0.01 * std::abs(m.a)) return code;
    const double sx = FPDFText_GetFontSize(page, index) * std::abs(m.a), sy = FPDFText_GetFontSize(page, index) * std::abs(m.d);
    if (sx < 2 || sy < 2 || r <= l || t <= b) return code;
    auto bestDigit = [](const Shape& s, char32_t code, double* most, double* own) {
        char32_t is = code;
        *most = *own = -1;
        for (const Reference& ref : references()) {
            if (ref.sign < '0' || ref.sign > '9') continue;
            const double v = likeness(s, ref.shape);
            if (ref.sign == code) *own = std::max(*own, v);
            if (v > *most) {
                *most = v;
                is = ref.sign;
            }
        }
        return is;
    };
    const auto key = qMakePair(font, code);
    auto d = m_digits.find(key);
    if (d == m_digits.end()) {
        Digit is;
        const QPainterPath path = outline(font, code);
        const QRectF box = path.boundingRect();
        if (!path.isEmpty()) {
            is.width = box.width() / 100;
            is.height = box.height() / 100;
            static QHash<QByteArray, bool> known;
            const QByteArray shape = outlineKey(path) + char(code);
            if (!known.contains(shape)) {
                double most, own;
                bestDigit(shapeOf(path, 100), code, &most, &own);
                known.insert(shape, own > most - 0.06);
            }
            is.itself = known.value(shape);
        }
        d = m_digits.insert(key, is);
    }
    // drawn as large as the digit it is said to be: it is that digit. (Fonts without outlines are not checked.)
    if (d->height <= 0 || d->checked >= 12) return code;
    const double w = (r - l) / sx, h = (t - b) / sy;
    if (d->itself && std::abs(w - d->width) < 0.035 && std::abs(h - d->height) < 0.05) return code;
    // look at it on the page
    const QRectF at = m_toView(QRectF(QPointF(l, b), QPointF(r, t)));
    constexpr int side = kSide * 3;
    const double big = std::max(at.width(), at.height()), k = (side - 12) / big;
    FPDF_BITMAP bmp = FPDFBitmap_Create(side, side, 0);
    if (!bmp) return code;
    FPDFBitmap_FillRect(bmp, 0, 0, side, side, 0xFFFFFFFF);
    const FS_MATRIX view{float(k), 0, 0, float(k), float(side / 2.0 - at.center().x() * k), float(side / 2.0 - at.center().y() * k)};
    const FS_RECTF clip{0, 0, float(side), float(side)};
    FPDF_RenderPageBitmapWithMatrix(bmp, m_page, &view, &clip, 0);
    const QImage seen = QImage(static_cast<const uchar*>(FPDFBitmap_GetBuffer(bmp)), side, side, FPDFBitmap_GetStride(bmp), QImage::Format_RGB32).convertToFormat(QImage::Format_Grayscale8);
    FPDFBitmap_Destroy(bmp);
    // the ink is what differs from the paper around it; neighbours at the sides are left out
    const QRectF ink(side / 2.0 - at.width() * k / 2, side / 2.0 - at.height() * k / 2, at.width() * k, at.height() * k);
    const int paper = seen.constScanLine(int(std::max(0.0, ink.top() - 3)))[int(std::max(0.0, ink.left() - 3))];
    QImage white(side, side, QImage::Format_Grayscale8);
    white.fill(0);
    int most = 0;
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x)
            if (ink.adjusted(-1, -1, 1, 1).contains(QPointF(x + 0.5, y + 0.5))) most = std::max(most, int(white.scanLine(y)[x] = uchar(std::abs(int(seen.constScanLine(y)[x]) - paper))));
    if (most < 40) return code;
    for (int y = 0; y < side; ++y)
        for (int x = 0; x < side; ++x) white.scanLine(y)[x] = uchar(white.constScanLine(y)[x] * 255 / most);
    Shape s;
    soften(white, s);
    if (!s.valid) return code;
    s.width = w;
    s.height = h;
    s.middle = h / 2;
    double like, own;
    const char32_t is = bestDigit(s, code, &like, &own);
    if (qEnvironmentVariableIsSet("YERIA_DEBUG_DIGITS")) fprintf(stderr, "digit %c looks like %c %.3f (own %.3f) box %.3fx%.3f, said to be %.3fx%.3f\n", char(code), char(is), like, own, w, h, d->width, d->height);
    if (is == code || like < 0.8 || own > like - 0.08) {
        if (is == code) ++d->checked;
        return code;
    }
    d->checked = 0;
    return is;
}

char32_t SymbolReader::read(FPDF_TEXTPAGE page, int index, char32_t code) {
    const char32_t is = sign(page, index, code);
    return is == code && code >= '0' && code <= '9' && m_page ? digit(page, index, code) : is;
}

char32_t SymbolReader::sign(FPDF_TEXTPAGE page, int index, char32_t code) {
    if (const char32_t old = oldHebrew(page, index, code); old != code) return old;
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
