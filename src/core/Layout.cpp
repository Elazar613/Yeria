#include "core/Layout.h"

#include "core/PdfDocument.h"
#include "core/Pdfium.h"
#include "core/Symbols.h"
#include "core/TextEdit.h"

#include <QHash>
#include <QMap>
#include <QRegularExpression>
#include <QTransform>

#include <fpdf_edit.h>
#include <fpdf_text.h>
#include <fpdf_transformpage.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <numeric>

namespace yeria::layout {

namespace {

struct Glyph {
    QString s;
    double left = 0, right = 0;  // loose box (advance), PDF space
    double top = 0, bottom = 0;
    double baseline = 0;
    double size = 0;
    bool bold = false, italic = false;
    QString family;
    bool space = false;
    int turn = 0;  // text running upwards (1) or downwards (-1), as in a sideways label
    int word = 0;  // words as PDFium's text layer separates them (it knows the glyph advances)
    bool spaced = false;  // a letter of a letter-spaced word (its gap is not a space)
};

QImage toImage(FPDF_BITMAP bmp) {
    if (!bmp) return {};
    const int w = FPDFBitmap_GetWidth(bmp), h = FPDFBitmap_GetHeight(bmp), stride = FPDFBitmap_GetStride(bmp);
    const uchar* src = static_cast<const uchar*>(FPDFBitmap_GetBuffer(bmp));
    switch (FPDFBitmap_GetFormat(bmp)) {
    case FPDFBitmap_Gray: return QImage(src, w, h, stride, QImage::Format_Grayscale8).copy();
    case FPDFBitmap_BGR: {
        QImage out(w, h, QImage::Format_RGB32);
        for (int y = 0; y < h; ++y) {
            const uchar* s = src + y * stride;
            QRgb* d = reinterpret_cast<QRgb*>(out.scanLine(y));
            for (int x = 0; x < w; ++x) d[x] = qRgb(s[x * 3 + 2], s[x * 3 + 1], s[x * 3]);
        }
        return out;
    }
    case FPDFBitmap_BGRx: return QImage(src, w, h, stride, QImage::Format_RGB32).copy();
    case FPDFBitmap_BGRA: return QImage(src, w, h, stride, QImage::Format_ARGB32).copy();
    default: return {};
    }
}

// Letters drawn twice or three times in the same place (a fake bold, a shadow, an outline under
// the fill): one of each is kept.
void dropDoubledLetters(QVector<Glyph>& g) {
    // (the copies may be drawn far apart in the file: a whole line, then the line again)
    QVector<Glyph> out;
    out.reserve(g.size());
    QHash<quint64, QVector<int>> cells;  // letter + place (in cells of 4 points) -> kept glyphs
    cells.reserve(g.size());
    auto key = [](const Glyph& c, int dx, int dy) {
        const quint64 x = quint64(int(std::floor(c.left / 4)) + dx + 100000) & 0xFFFFF, y = quint64(int(std::floor(c.bottom / 4)) + dy + 100000) & 0xFFFFF;
        return quint64(c.s.isEmpty() ? 0 : c.s[0].unicode()) << 40 | x << 20 | y;
    };
    for (const Glyph& c : g) {
        bool twin = false;
        const double a = std::max(1e-6, (c.right - c.left) * (c.top - c.bottom));
        for (int dx = -1; dx <= 1 && !twin; ++dx)
            for (int dy = -1; dy <= 1 && !twin; ++dy)
                for (const auto there = cells.constFind(key(c, dx, dy)); int k : there != cells.cend() ? there.value() : QVector<int>()) {
                    const Glyph& o = out[k];
                    if (o.s != c.s) continue;
                    const double w = std::min(c.right, o.right) - std::max(c.left, o.left);
                    const double h = std::min(c.top, o.top) - std::max(c.bottom, o.bottom);
                    if (w > 0 && h > 0 && w * h > a * 0.6) {
                        twin = true;
                        break;
                    }
                }
        if (twin) continue;
        cells[key(c, 0, 0)] << int(out.size());
        out.push_back(c);
    }
    g = out;
}

// Letter-spaced text ("כ ו ת ר ת") comes out of PDF readers with a space between every two letters.
// In a run of one-letter "words" on one line, only the gaps clearly wider than the usual one
// between the letters are spaces.
void joinSpacedLetters(QVector<Glyph>& g) {
    const int n = int(g.size());
    QVector<bool> single(n);
    for (int k = 0; k < n; ++k) single[k] = (k == 0 || g[k - 1].word != g[k].word) && (k + 1 == n || g[k + 1].word != g[k].word);
    int i = 0;
    while (i < n) {
        if (!single[i]) {
            ++i;
            continue;
        }
        // a run: consecutive glyphs, each a word of its own, on one line
        int j = i + 1;
        while (j < n && single[j] && std::abs(g[j].baseline - g[j - 1].baseline) < g[j].size * 0.3) ++j;
        if (j - i >= 5) {
            QVector<double> gaps;
            auto gapOf = [&](int k) { return std::max(g[k].left, g[k - 1].left) - std::min(g[k].right, g[k - 1].right); };
            for (int k = i + 1; k < j; ++k) gaps << gapOf(k);
            QVector<double> sorted = gaps;
            std::sort(sorted.begin(), sorted.end());
            const double median = sorted[sorted.size() / 2];
            const double size = g[i].size;
            if (qEnvironmentVariableIsSet("YERIA_DEBUG_SPACED")) {
                QString t;
                for (int k = i; k < j; ++k) t += g[k].s;
                fprintf(stderr, "run %s size %.1f median %.2f gaps:", t.toUtf8().constData(), size, median);
                for (double x : gaps) fprintf(stderr, " %.1f", x);
                fprintf(stderr, "\n");
            }
            // most gaps are the letter spacing; a word gap is clearly wider
            if (median > -size * 0.1 && median < size * 1.3) {
                const double wordGap = std::max(median * 1.6, median + size * 0.15);
                for (int k = i + 1; k < j; ++k)
                    if (gapOf(k) < wordGap) {
                        g[k].spaced = true;
                        const int from = g[k].word;
                        for (int m = k; m < n && g[m].word == from; ++m) g[m].word = g[k - 1].word;
                    }
            }
        }
        i = j;
    }
}

// "BCDEEE+DavidCLM-Bold", "Arial,Bold", "TimesNewRomanPSMT" -> "DavidCLM", "Arial", "Times New Roman"
QString familyOf(QString name) {
    static QHash<QString, QString> known;
    const auto it = known.constFind(name);
    if (it != known.cend()) return it.value();
    QString n = name;
    if (n.size() > 7 && n[6] == '+') n = n.mid(7);
    n = n.section(',', 0, 0).section('-', 0, 0);
    if (n.startsWith(QLatin1String("TimesNewRoman")) || n == QLatin1String("Times")) n = QStringLiteral("Times New Roman");
    else if (n.startsWith(QLatin1String("Arial")) || n == QLatin1String("Helvetica")) n = QStringLiteral("Arial");
    for (const char* tail : {"PSMT", "MT", "Bold", "Regular"})
        if (n.size() > 6 && n.endsWith(QLatin1String(tail))) n.chop(int(strlen(tail)));
    known.insert(name, n);
    return n;
}

// `box`: the page's crop box (PDF space); letters outside it are not on the page (some files keep
// the next page's text in the same drawing, beside the visible area)
// The area each text object can be seen in: the clip of the page-level drawing it belongs to
// (designer files keep a whole other page in a drawing clipped down to a corner).
QHash<FPDF_PAGEOBJECT, QRectF> clipAreas(FPDF_PAGE page) {
    QHash<FPDF_PAGEOBJECT, QRectF> out;
    if (!page) return out;
    auto clipBox = [](FPDF_PAGEOBJECT o) {
        FPDF_CLIPPATH cp = FPDFPageObj_GetClipPath(o);
        if (!cp || FPDFClipPath_CountPaths(cp) <= 0) return QRectF();
        QRectF all;
        for (int pi = 0; pi < FPDFClipPath_CountPaths(cp); ++pi) {
            double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
            for (int k = 0; k < FPDFClipPath_CountPathSegments(cp, pi); ++k) {
                float x, y;
                if (FPDFPathSegment_GetPoint(FPDFClipPath_GetPathSegment(cp, pi, k), &x, &y)) {
                    x0 = std::min(x0, double(x));
                    y0 = std::min(y0, double(y));
                    x1 = std::max(x1, double(x));
                    y1 = std::max(y1, double(y));
                }
            }
            if (x1 <= x0 || y1 <= y0) continue;
            const QRectF r(QPointF(x0, y0), QPointF(x1, y1));
            all = all.isNull() ? r : all.intersected(r);  // several clips: what is inside all of them
        }
        return all;
    };
    // the clips of the drawings a text is in, one inside the other (a drawing's own clip is taken in
    // page space: drawings that hide a page are placed as they are)
    std::function<void(FPDF_PAGEOBJECT, QRectF, int)> walk = [&](FPDF_PAGEOBJECT o, QRectF area, int depth) {
        const int type = FPDFPageObj_GetType(o);
        if (type == FPDF_PAGEOBJ_FORM && depth < 3) {
            const QRectF own = clipBox(o);
            if (!own.isNull()) area = area.isNull() ? own : area.intersected(own);
        }
        if (type == FPDF_PAGEOBJ_TEXT) {
            if (!area.isNull()) out.insert(o, area);
        } else if (type == FPDF_PAGEOBJ_FORM) {
            for (int k = 0; k < FPDFFormObj_CountObjects(o); ++k) walk(FPDFFormObj_GetObject(o, k), area, depth + 1);
        }
    };
    for (int i = 0; i < FPDFPage_CountObjects(page); ++i) walk(FPDFPage_GetObject(page, i), QRectF(), 0);
    return out;
}

QVector<Glyph> glyphs(FPDF_TEXTPAGE tp, const PageGeom& geom, FPDF_PAGE page = nullptr) {
    const QRectF box = geom.box;
    QHash<FPDF_PAGEOBJECT, QRectF> clips = clipAreas(page);
    if (!clips.isEmpty()) {
        int all = 0, hidden = 0;
        for (int i = 0; i < FPDFText_CountChars(tp); ++i) {
            const auto c = clips.constFind(FPDFText_GetTextObject(tp, i));
            FS_RECTF r;
            if (FPDFText_IsGenerated(tp, i) == 1 || !FPDFText_GetLooseCharBox(tp, i, &r)) continue;
            ++all;
            const QPointF m((r.left + r.right) / 2, (r.top + r.bottom) / 2);
            if (c != clips.constEnd() && !c->adjusted(-2, -2, 2, 2).contains(m)) ++hidden;
        }
        if (qEnvironmentVariableIsSet("YERIA_DEBUG_CLIP")) {
            QSet<QString> areas;
            for (const QRectF& c : clips) areas << QStringLiteral("%1,%2 %3x%4").arg(c.x()).arg(c.y()).arg(c.width()).arg(c.height());
            fprintf(stderr, "clips: %d objects, %d of %d letters hidden; areas %s\n", int(clips.size()), hidden, all,
                    qPrintable(QStringList(areas.values()).join(QStringLiteral(" | "))));
        }
        if (hidden > all * 0.75) clips.clear();
    }
    QVector<Glyph> out;
    const int n = FPDFText_CountChars(tp);
    out.reserve(n);
    char name[128];
    int word = 0;
    SymbolReader symbols(page, [geom](const QRectF& r) { return geom.toView(r).normalized(); });
    struct Point {
        int at;  // before this letter
        double x, baseline;
        QString sign;
    };
    QVector<Point> points;
    bool afterPoint = false;
    // text drawn invisibly (hidden under the page, or a scan's recognized text): when the page
    // has text that can be seen, the invisible text is left out (it would mix into the lines)
    auto invisible = [&](int i) {
        FPDF_PAGEOBJECT o = FPDFText_GetTextObject(tp, i);
        if (!o) return false;
        if (FPDFTextObj_GetTextRenderMode(o) == FPDF_TEXTRENDERMODE_INVISIBLE) return true;
        unsigned r = 0, gg = 0, b = 0, a = 255;
        return FPDFPageObj_GetFillColor(o, &r, &gg, &b, &a) && a == 0;
    };
    bool anyVisible = false;
    for (int i = 0; i < n && !anyVisible; ++i)
        if (FPDFText_GetUnicode(tp, i) > ' ' && FPDFText_IsGenerated(tp, i) != 1 && !invisible(i)) anyVisible = true;
    // In some old fonts the box of a letter is just its drawing (a comma is tiny, "\u05E7" hangs lower than its
    // neighbours): the line is then where the letters stand. Such a font has boxes of different heights.
    auto textScale = [&](int i) {
        FS_MATRIX m{};
        return FPDFText_GetMatrix(tp, i, &m) ? std::sqrt(std::abs(double(m.a) * m.d - double(m.b) * m.c)) : 1.0;
    };
    struct Heights {
        double least = 1e9, most = 0;  // for a size of 1
        bool uneven() const { return most > 0 && least < most * 0.85; }
    };
    QHash<FPDF_FONT, Heights> heights;
    auto fontOf = [&](int i) {
        FPDF_PAGEOBJECT o = FPDFText_GetTextObject(tp, i);
        return o ? FPDFTextObj_GetFont(o) : nullptr;
    };
    for (int i = 0; i < (symbols.oldHebrewPage(tp) ? n : 0); ++i) {
        FS_RECTF r;
        const double size = FPDFText_IsGenerated(tp, i) == 1 || FPDFText_GetUnicode(tp, i) <= ' ' ? 0 : FPDFText_GetFontSize(tp, i) * textScale(i);
        if (size <= 0 || !FPDFText_GetLooseCharBox(tp, i, &r)) continue;
        FS_MATRIX m{};
        if (FPDFText_GetMatrix(tp, i, &m) && std::abs(m.b) + std::abs(m.c) > 0.01 * (std::abs(m.a) + std::abs(m.d))) continue;  // (turned)
        const double h = std::abs(double(r.top) - r.bottom) / size;
        if (h <= 0) continue;
        Heights& f = heights[fontOf(i)];
        f.least = std::min(f.least, h);
        f.most = std::max(f.most, h);
    }
    for (int i = 0; i < n; ++i) {
        if (anyVisible && invisible(i)) {
            ++word;
            continue;
        }
        unsigned u = FPDFText_GetUnicode(tp, i);
        const int at = i;
        if (u >= 0xD800 && u <= 0xDFFF && i + 1 < n) {  // half of a letter; the other half is next (in either order)
            const unsigned v = FPDFText_GetUnicode(tp, i + 1);
            const unsigned hi = u < 0xDC00 ? u : v, lo = u < 0xDC00 ? v : u;
            if (hi >= 0xD800 && hi < 0xDC00 && lo >= 0xDC00 && lo <= 0xDFFF) {
                u = 0x10000 + ((hi - 0xD800) << 10) + (lo - 0xDC00);
                ++i;
            }
        }
        if (u == 0 || u == 0xFFFD || u == 0xFFFE || u == 0xFFFF || u == '\r' || u == '\n' || u == ' ' || u == 0xA0 || u == '\t' ||
            FPDFText_IsGenerated(tp, at) == 1) {
            ++word;  // a word ends here
            continue;
        }
        const unsigned stored = u;
        u = symbols.read(tp, at, u);  // "X" that is drawn as an ohm sign
        const bool point = u != stored && SymbolReader::isPoint(u);
        if (u == ' ') {
            ++word;
            continue;
        }
        const QString s = QString::fromUcs4(reinterpret_cast<const char32_t*>(&u), 1);
        if (s.isEmpty() || (s[0].unicode() < 32 && s[0] != '\t')) continue;
        if (s[0].isMark() && !point && !out.isEmpty()) {  // vowel points and accents stay on their letter
            out.last().s += s;
            continue;
        }
        FS_RECTF r;
        double ox = 0, oy = 0;
        if (!FPDFText_GetLooseCharBox(tp, at, &r) || !FPDFText_GetCharOrigin(tp, at, &ox, &oy)) continue;
        {
            const double cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
            auto outside = [&](const QRectF& b) { return cx < b.left() - 2 || cx > b.right() + 2 || cy < b.top() - 2 || cy > b.bottom() + 2; };
            const auto clip = clips.constFind(FPDFText_GetTextObject(tp, at));
            if ((!box.isEmpty() && outside(box)) || (clip != clips.constEnd() && outside(*clip))) {
                ++word;
                continue;
            }
        }
        Glyph g;
        g.s = s;
        g.space = s[0].isSpace();
        g.word = word;
        g.left = std::min(r.left, r.right);
        g.right = std::max(r.left, r.right);
        g.top = std::max(r.top, r.bottom);
        g.bottom = std::min(r.top, r.bottom);
        // the line position comes from the box: the origin is not reliable in every file
        // (some writers place glyphs through matrices that leave it at the line start)
        g.baseline = g.bottom + (g.top - g.bottom) * 0.22;
        g.size = FPDFText_GetFontSize(tp, at);
        // the reported size is before the text matrix: writers like Qt use size 1 with a scaled
        // matrix, or a large size with a small one
        FS_MATRIX m{};
        if (FPDFText_GetMatrix(tp, at, &m)) {
            const double scale = std::sqrt(std::abs(double(m.a) * m.d - double(m.b) * m.c));
            if (scale > 0) g.size *= scale;
            if (std::abs(m.b) > 2 * std::abs(m.a)) g.turn = m.b > 0 ? 1 : -1;
        }
        const double across = g.turn ? g.right - g.left : g.top - g.bottom;  // the box size across the line
        const Heights tall = heights.value(fontOf(at));
        const bool standsHere = ox > g.left - g.size && ox < g.right + g.size && oy > g.bottom - g.size * 0.4 && oy < g.top + g.size * 0.4;
        if (!g.turn && tall.uneven() && tall.most > 0.5 && tall.most < 1.8 && standsHere) {
            g.baseline = oy;
            g.bottom = oy - g.size * 0.22;
            g.top = oy + g.size * 0.78;
        } else if (g.size > across * 3 || g.size < across * 0.3) g.size = across / 1.15;
        if (point) {
            points.push_back({int(out.size()), (g.left + g.right) / 2, g.baseline, s});
            afterPoint = true;
            continue;
        }
        if (afterPoint && !out.isEmpty() && std::abs(g.left - out.last().right) < out.last().size * 0.12 && std::abs(g.baseline - out.last().baseline) < out.last().size * 0.3)
            g.word = word = out.last().word;  // (the step back to draw the point is not a space)
        afterPoint = false;
        Q_UNUSED(oy);
        int flags = 0;
        const unsigned long len = FPDFText_GetFontInfo(tp, at, name, sizeof name, &flags);
        const QString fontName = len > 1 ? QString::fromUtf8(name) : QString();
        g.bold = FPDFText_GetFontWeight(tp, at) >= 600 || fontName.contains(QLatin1String("Bold"), Qt::CaseInsensitive) ||
                 fontName.contains(QLatin1String("Black"), Qt::CaseInsensitive);
        g.italic = (flags & (1 << 6)) || fontName.contains(QLatin1String("Italic"), Qt::CaseInsensitive) ||
                   fontName.contains(QLatin1String("Oblique"), Qt::CaseInsensitive);
        if (g.size <= 0) g.size = std::max(1.0, across);
        g.family = familyOf(fontName);
        out.push_back(g);
    }
    if (qEnvironmentVariableIsSet("YERIA_DEBUG_GLYPHS"))
        for (int k = 0; k < std::min<int>(qEnvironmentVariableIntValue("YERIA_DEBUG_GLYPHS"), int(out.size())); ++k)
            fprintf(stderr, "glyph %s U+%04X word %d box %.1f-%.1f x %.1f-%.1f\n", out[k].s.toUtf8().constData(), out[k].s.isEmpty() ? 0 : out[k].s[0].unicode(),
                    out[k].word, out[k].left, out[k].right, out[k].bottom, out[k].top);
    // vowel points drawn as letters of their own: each goes to the letter it stands at
    for (const Point& pt : std::as_const(points)) {
        int best = -1;
        double nearest = 1e9;
        for (int k = std::max(0, pt.at - 6); k < std::min(int(out.size()), pt.at + 7); ++k) {
            const double away = std::abs((out[k].left + out[k].right) / 2 - pt.x);
            if (std::abs(out[k].baseline - pt.baseline) < out[k].size * 0.5 && away < nearest) {
                nearest = away;
                best = k;
            }
        }
        if (best >= 0 && nearest < out[best].size * 0.6) out[best].s += pt.sign;
    }
    dropDoubledLetters(out);
    joinSpacedLetters(out);
    return out;
}

// Sideways text (labels along a page edge or a table side): letters in one column, read along it.
QVector<Line> sidewaysLines(QVector<Glyph> gs, const PageGeom& geom) {
    QVector<Line> lines;
    std::sort(gs.begin(), gs.end(), [](const Glyph& a, const Glyph& b) {
        if (a.turn != b.turn) return a.turn < b.turn;
        return (a.left + a.right) < (b.left + b.right);
    });
    int i = 0;
    while (i < gs.size()) {
        const double x0 = (gs[i].left + gs[i].right) / 2;
        int j = i + 1;
        while (j < gs.size() && gs[j].turn == gs[i].turn && std::abs((gs[j].left + gs[j].right) / 2 - x0) < 0.4 * std::max(gs[i].size, gs[j].size)) ++j;
        QVector<Glyph> col(gs.begin() + i, gs.begin() + j);
        const int turn = gs[i].turn;
        i = j;
        // along the line: upwards text starts at the bottom
        std::sort(col.begin(), col.end(), [turn](const Glyph& a, const Glyph& b) { return turn > 0 ? a.bottom < b.bottom : a.top > b.top; });
        QString visual;
        QRectF pdf;
        double sizeSum = 0;
        int bold = 0;
        for (int k = 0; k < col.size(); ++k) {
            const Glyph& g = col[k];
            if (k > 0 && col[k - 1].word != g.word && !visual.endsWith(' ')) visual += ' ';
            visual += g.s;
            const QRectF gr(QPointF(g.left, g.bottom), QPointF(g.right, g.top));
            pdf = pdf.isNull() ? gr : pdf.united(gr);
            sizeSum += g.size;
            bold += g.bold;
        }
        Line l;
        l.rtl = textedit::visualLineIsRtl(visual);
        l.text = textedit::visualToLogical(visual, l.rtl).simplified();
            if (l.rtl) l.text = textedit::turnBrackets(l.text);
        if (l.text.isEmpty()) continue;
        l.rect = geom.toView(pdf);
        l.baseline = l.rect.top() + sizeSum / col.size();
        l.size = sizeSum / col.size();
        l.bold = bold * 2 > col.size();
        for (const QString& w : l.text.split(' ', Qt::SkipEmptyParts)) l.words.push_back({w, l.rect, {}});
        lines.push_back(l);
    }
    return lines;
}

// (whichever way their brackets are turned)
bool sameWord(const QString& a, const QString& b) {
    if (a.size() != b.size()) return false;
    for (int i = 0; i < a.size(); ++i)
        if (a[i] != b[i] && !(a[i].hasMirrored() && a[i].mirroredChar() == b[i])) return false;
    return true;
}

// Glyphs on one baseline, left to right, split where a wide gap separates columns.
QVector<Line> buildLines(QVector<Glyph> gs, const PageGeom& geom) {
    QVector<Line> lines;
    // a line that begins (at the right) with a Latin word, on a Hebrew page: "V [V] - מתח" is still Hebrew
    int hebrewHere = 0, latinHere = 0;
    for (const Glyph& g : std::as_const(gs)) {
        if (g.s.isEmpty()) continue;
        const auto d = g.s[0].direction();
        if (d == QChar::DirR || d == QChar::DirAL) ++hebrewHere;
        else if (d == QChar::DirL) ++latinHere;
    }
    auto lineIsRtl = [&](const QString& visual) {
        if (textedit::visualLineIsRtl(visual)) return true;
        if (hebrewHere * 2 < latinHere) return false;
        int he = 0, la = 0;
        for (QChar c : visual) {
            const auto d = c.direction();
            if (d == QChar::DirR || d == QChar::DirAL) ++he;
            else if (d == QChar::DirL && c.isLetter()) ++la;
        }
        return he >= 2 && he >= la;
    };
    {
        QVector<Glyph> sideways;
        for (int k = gs.size() - 1; k >= 0; --k)
            if (gs[k].turn) {
                sideways.push_back(gs[k]);
                gs.remove(k);
            }
        if (!sideways.isEmpty()) lines = sidewaysLines(sideways, geom);
    }
    std::sort(gs.begin(), gs.end(), [](const Glyph& a, const Glyph& b) { return a.baseline > b.baseline; });
    int i = 0;
    while (i < gs.size()) {
        const double y0 = gs[i].baseline;
        double maxSize = gs[i].size;
        int j = i + 1;
        while (j < gs.size() && std::abs(gs[j].baseline - y0) < 0.35 * std::max(maxSize, gs[j].size)) {
            maxSize = std::max(maxSize, gs[j].size);
            ++j;
        }
        QVector<Glyph> row(gs.begin() + i, gs.begin() + j);
        i = j;
        std::sort(row.begin(), row.end(), [](const Glyph& a, const Glyph& b) { return a.left < b.left; });
        // split into segments at big gaps (columns, tab stops)
        int k = 0;
        while (k < row.size()) {
            int e = k + 1;
            double right = row[k].right;
            while (e < row.size() && row[e].left - right < 2.5 * std::max(row[e].size, row[e - 1].size)) {
                right = std::max(right, row[e].right);
                ++e;
            }
            // a letter-spaced line written with a space after every letter ("ג ' ב כ ס ל ו"): the
            // spaces that are as wide as the spacing between the letters are not spaces
            {
                QVector<int> letters;
                int singles = 0;
                for (int m = k; m < e; ++m) {
                    if (row[m].space) continue;
                    const bool alone = (m == k || row[m - 1].space || row[m - 1].word != row[m].word) &&
                                       (m + 1 >= e || row[m + 1].space || row[m + 1].word != row[m].word);
                    singles += alone ? 1 : 0;
                    letters << m;
                }
                if (letters.size() >= 5 && singles >= letters.size() * 0.7) {
                    QVector<double> gaps;
                    for (int t = 1; t < letters.size(); ++t) gaps << row[letters[t]].left - row[letters[t - 1]].right;
                    QVector<double> sorted = gaps;
                    std::sort(sorted.begin(), sorted.end());
                    const double median = sorted[sorted.size() / 2];
                    for (int t = 1; t < letters.size(); ++t)
                        if (gaps[t - 1] < std::max(median * 1.6, median + row[letters[t]].size * 0.15)) row[letters[t]].spaced = true;
                }
            }
            // brackets as they are drawn (see textedit::turnDrawnBrackets), letter by letter
            if (std::any_of(row.cbegin() + k, row.cbegin() + e, [](const Glyph& g) { return !g.s.isEmpty() && (g.s[0].direction() == QChar::DirR || g.s[0].direction() == QChar::DirAL); }))
                for (int m = k; m < e; ++m) {
                    if (row[m].s.size() != 1 || !QStringLiteral("()[]{}").contains(row[m].s[0])) continue;
                    auto beside = [&](int a, int b) { return a >= k && b < e && !row[a].space && !row[b].space && row[b].left - row[a].right < 0.22 * row[m].size && row[a].word == row[b].word; };
                    QString three = QString(beside(m - 1, m) ? 'x' : ' ') + row[m].s + (beside(m, m + 1) ? 'x' : ' ');
                    textedit::turnDrawnBrackets(three);
                    row[m].s = three.mid(1, 1);
                }
            QString visual;
            double prevRight = -1e9, sizeSum = 0, boldW = 0, italicW = 0, count = 0;
            QRectF pdf;
            QMap<int, int> sizes;
            QVector<QPair<QString, QRectF>> vwords;  // visual words with their boxes (PDF space)
            QVector<QByteArray> vlooks;              // and how each letter of them looks
            double lineSize = 0;
            for (int m = k; m < e; ++m) lineSize = std::max(lineSize, row[m].size);
            bool wordOpen = false;
            for (int m = k; m < e; ++m) {
                const Glyph& g = row[m];
                if (g.space) {
                    int next = m + 1;
                    while (next < e && row[next].space) ++next;
                    if (next < e && row[next].spaced) continue;  // a space of letter spacing
                    if (!visual.isEmpty() && !visual.endsWith(' ')) visual += ' ';
                    prevRight = std::max(prevRight, g.right);
                    wordOpen = false;
                    continue;
                }
                // a new word, or a gap far wider than any letter spacing
                bool bigGap = g.left - prevRight > 0.6 * g.size && !g.spaced;
                if (bigGap && m > k && row[m - 1].word == g.word) {
                    // inside one word, a gap like its neighbours' is letter spacing, not a space
                    const double gap = g.left - prevRight;
                    const double before = m - 1 > k ? row[m - 1].left - row[m - 2].right : -1;
                    const double after = m + 1 < e ? row[m + 1].left - row[m].right : -1;
                    const double ref = std::max(before, after);
                    if (ref > 0.3 * g.size && gap < ref * 1.6) bigGap = false;
                }
                const bool newWord = m > k && ((row[m - 1].word != g.word && !g.spaced) || bigGap);
                if (!visual.isEmpty() && !visual.endsWith(' ') && newWord) visual += ' ';
                visual += g.s;
                {
                    const QRectF gr(QPointF(g.left, g.bottom), QPointF(g.right, g.top));
                    const char look = char((g.bold ? Bold : Plain) | (g.size < lineSize * 0.8 && g.baseline < y0 - lineSize * 0.02 && !g.s[0].isPunct() ? Lowered : Plain));
                    if (!wordOpen || newWord) vlooks.push_back(QByteArray(int(g.s.size()), look));
                    else vlooks.last() += QByteArray(int(g.s.size()), look);
                    if (!wordOpen || newWord) vwords.push_back({g.s, gr});
                    else {
                        vwords.last().first += g.s;
                        vwords.last().second = vwords.last().second.united(gr);
                    }
                    wordOpen = true;
                }
                prevRight = std::max(prevRight, g.right);
                const QRectF gr(QPointF(g.left, g.bottom), QPointF(g.right, g.top));
                pdf = pdf.isNull() ? gr : pdf.united(gr);
                sizeSum += g.size;
                boldW += g.bold;
                italicW += g.italic;
                ++count;
                sizes[int(std::lround(g.size * 2))]++;
            }
            k = e;
            if (count == 0) continue;
            Line l;
            l.rtl = lineIsRtl(visual);
            l.text = textedit::visualToLogical(visual, l.rtl).simplified();
            if (l.rtl) l.text = textedit::turnBrackets(l.text);
            if (l.text.isEmpty()) continue;
            if (qEnvironmentVariableIsSet("YERIA_DEBUG_LAYOUT"))
                fprintf(stderr, "line: rtl=%d visual=[%s] text=[%s]\n", int(l.rtl), visual.toUtf8().constData(), l.text.toUtf8().constData());
            l.rect = geom.toView(pdf);
            l.baseline = geom.toView(QPointF(pdf.left(), y0)).y();
            int bestKey = 0, bestCount = -1;
            for (auto it = sizes.cbegin(); it != sizes.cend(); ++it)
                if (it.value() > bestCount) {
                    bestCount = it.value();
                    bestKey = it.key();
                }
            l.size = bestKey / 2.0;
            l.bold = boldW > count / 2;
            l.italic = italicW > count / 2;
            // words in reading order, each matched to its box
            QVector<QString> vlogical;
            for (const auto& vw : std::as_const(vwords)) vlogical << textedit::visualToLogical(vw.first, textedit::visualLineIsRtl(vw.first)).simplified();
            QVector<bool> usedWord(vwords.size(), false);
            const QStringList inOrder = l.text.split(' ', Qt::SkipEmptyParts);
            // where each word is expected on the line. In a Hebrew line the words go from the right, but
            // English words one after the other go from the left: in "R = 2, R = 8" the first R is the left one
            QVector<int> expected(inOrder.size());
            for (int n = 0; n < inOrder.size(); ++n) expected[n] = l.rtl ? int(vwords.size()) - 1 - n : n;
            if (l.rtl) {
                auto has = [](const QString& w, bool rtl) {
                    return std::any_of(w.cbegin(), w.cend(), [rtl](QChar c) {
                        const auto d = c.direction();
                        return rtl ? d == QChar::DirR || d == QChar::DirAL : d == QChar::DirL;
                    });
                };
                for (int n = 0; n < inOrder.size(); ++n) {
                    if (!has(inOrder[n], false) || has(inOrder[n], true)) continue;
                    int last = n;
                    for (int m = n + 1; m < inOrder.size() && !has(inOrder[m], true); ++m)
                        if (has(inOrder[m], false) || (!inOrder[m].isEmpty() && inOrder[m][0].isDigit())) last = m;
                    std::reverse(expected.begin() + n, expected.begin() + last + 1);
                    n = last;
                }
            }
            // the same letters in another order: "(P)." alone reads from the left, in a Hebrew line its dot is the last
            auto letters = [](QString w) {
                for (QChar& c : w)
                    if (c.hasMirrored()) c = std::min(c.unicode(), c.mirroredChar().unicode());
                std::sort(w.begin(), w.end());
                return w;
            };
            QVector<int> boxOf(inOrder.size(), -1);
            for (const bool exact : {true, false})
                for (int n = 0; n < inOrder.size(); ++n) {
                    if (boxOf[n] >= 0) continue;
                    const QString& w = inOrder[n];
                    int found = -1;
                    for (int idx = 0; idx < vwords.size(); ++idx)
                        if (!usedWord[idx] && (exact ? sameWord(vlogical[idx], w) : vlogical[idx].size() == w.size() && letters(vlogical[idx]) == letters(w)) &&
                            (found < 0 || std::abs(idx - expected[n]) < std::abs(found - expected[n])))
                            found = idx;
                    if (found >= 0) usedWord[found] = true;
                    boxOf[n] = found;
                }
            for (int n = 0; n < inOrder.size(); ++n) {
                const QString& w = inOrder[n];
                const int found = boxOf[n];
                WordBox box{w, found >= 0 ? geom.toView(vwords[found].second) : l.rect, {}};
                if (found >= 0 && vlooks[found].size() == w.size()) {
                    box.look = vlooks[found];
                    if (vwords[found].first != w) std::reverse(box.look.begin(), box.look.end());  // (a Hebrew word: drawn from its end)
                } else box.look = QByteArray(int(w.size()), char(l.bold ? Bold : Plain));
                l.words.push_back(box);
            }
            lines.push_back(l);
        }
    }
    std::sort(lines.begin(), lines.end(), [](const Line& a, const Line& b) {
        if (std::abs(a.baseline - b.baseline) > 0.5 * std::min(a.size, b.size)) return a.baseline < b.baseline;
        return a.rect.left() < b.rect.left();
    });
    return lines;
}

const QRegularExpression& bulletRe() {
    static const QRegularExpression re(QStringLiteral("^([\\x{2022}\\x{25CF}\\x{25CB}\\x{25AA}\\x{25A0}\\x{25E6}\\x{00B7}\\x{2013}\\x{2014}*\\-])\\s+"));
    return re;
}
const QRegularExpression& numberRe() {
    static const QRegularExpression re(QStringLiteral("^(\\d{1,3}|[a-zA-Z]|[\\x{05D0}-\\x{05EA}]{1,2})[.)]\\s+"));
    return re;
}

// ===================================================================== reading order
// Lines come sorted top to bottom. People read a page of two (or three) columns of running text
// column by column - the right one first on a Hebrew page - and a Hebrew line split in pieces from
// the right. A line across the whole width (a heading) ends one band of columns and starts the next.
// Tables and forms (short pieces in rows) keep their rows.
namespace {
bool mostlyRtl(const QVector<Line>& lines) {
    qsizetype rtl = 0, all = 0;
    for (const Line& l : lines) {
        all += l.text.size();
        if (l.rtl) rtl += l.text.size();
    }
    return rtl * 2 > all;
}

// rows top to bottom; in a row, the pieces in the direction of the page
void rowOrder(QVector<Line>& lines, bool rtl) {
    std::stable_sort(lines.begin(), lines.end(), [rtl](const Line& a, const Line& b) {
        if (std::abs(a.baseline - b.baseline) > 0.5 * std::min(a.size, b.size)) return a.baseline < b.baseline;
        return rtl ? a.rect.right() > b.rect.right() : a.rect.left() < b.rect.left();
    });
}

// the x of an empty strip between two columns of running text, or -1
double findGutter(const QVector<Line>& lines, double x0, double x1) {
    const double width = x1 - x0;
    if (width < 150 || lines.size() < 8) return -1;
    // where the narrow lines are: a line across the whole width (a heading) does not count
    const int n = int(width);
    QVector<int> cover(n + 1, 0);
    for (const Line& l : lines) {
        if (l.rect.width() > width * 0.6) continue;
        for (int x = std::max(0, int(l.rect.left() - x0)); x <= std::min(n, int(l.rect.right() - x0)); ++x) ++cover[x];
    }
    // the widest empty strip in the middle part
    int bestFrom = -1, bestLen = 0;
    for (int x = int(width * 0.2); x < int(width * 0.8);) {
        if (cover[x] != 0) {
            ++x;
            continue;
        }
        int e = x;
        while (e < int(width * 0.8) && cover[e] == 0) ++e;
        if (e - x > bestLen) {
            bestLen = e - x;
            bestFrom = x;
        }
        x = e;
    }
    if (bestLen < 8) return -1;
    const double g = x0 + bestFrom + bestLen / 2.0;
    // running text on both sides: several lines that fill their column, side by side down the page
    int nl = 0, nr = 0;
    double lTop = 1e9, lBottom = -1e9, rTop = 1e9, rBottom = -1e9, lWide = 0, rWide = 0;
    for (const Line& l : lines) {
        if (l.rect.right() < g) {
            ++nl;
            lTop = std::min(lTop, l.rect.top());
            lBottom = std::max(lBottom, l.rect.bottom());
            if (l.rect.width() > (g - x0) * 0.6 && l.words.size() >= 4) ++lWide;
        } else if (l.rect.left() > g) {
            ++nr;
            rTop = std::min(rTop, l.rect.top());
            rBottom = std::max(rBottom, l.rect.bottom());
            if (l.rect.width() > (x1 - g) * 0.6 && l.words.size() >= 4) ++rWide;
        }
    }
    if (nl < 4 || nr < 4) return -1;
    const double overlap = std::min(lBottom, rBottom) - std::max(lTop, rTop);
    if (overlap < 0.3 * std::min(lBottom - lTop, rBottom - rTop)) return -1;
    if (lWide < nl * 0.5 || rWide < nr * 0.5) return -1;  // short pieces: a table or a form
    return g;
}

void orderRegion(QVector<Line>& lines, double x0, double x1, bool rtl, int depth) {
    rowOrder(lines, rtl);
    const double g = depth < 2 ? findGutter(lines, x0, x1) : -1;
    if (g < 0) return;
    QVector<Line> out, left, right;
    auto flush = [&] {
        orderRegion(left, x0, g, rtl, depth + 1);
        orderRegion(right, g, x1, rtl, depth + 1);
        out += rtl ? right : left;
        out += rtl ? left : right;
        left.clear();
        right.clear();
    };
    for (const Line& l : lines) {
        if (l.rect.right() < g) left << l;
        else if (l.rect.left() > g) right << l;
        else {  // across the gutter: the columns above it are done
            flush();
            out << l;
        }
    }
    flush();
    lines = out;
}
}  // namespace

void orderLines(QVector<Line>& lines, double pageWidth) {
    if (lines.isEmpty()) return;
    orderRegion(lines, 0, pageWidth, mostlyRtl(lines), 0);
}

QVector<Block> buildBlocks(const QVector<Line>& lines, double pageWidth) {
    QVector<Block> blocks;
    // the column the text runs in: where most long lines begin and end
    double colLeft = 0, colRight = pageWidth;
    {
        QVector<double> ls, rs;
        for (const Line& l : lines)
            if (l.rect.width() > pageWidth * 0.35) {
                ls << l.rect.left();
                rs << l.rect.right();
            }
        if (ls.size() >= 2) {
            std::sort(ls.begin(), ls.end());
            std::sort(rs.begin(), rs.end());
            colLeft = ls[ls.size() / 10];
            colRight = rs[rs.size() - 1 - rs.size() / 10];
        }
    }
    const double middle = pageWidth / 2;
    auto isCentered = [&](const Line& l) {
        const double left = l.rect.left() - colLeft, right = colRight - l.rect.right();
        return std::abs(l.rect.center().x() - middle) < pageWidth * 0.02 && left > l.size * 2 && right > l.size * 2 && std::abs(left - right) < pageWidth * 0.06;
    };
    // lines of different widths with one middle
    QVector<bool> middleOf(lines.size(), false);
    for (int i = 0; i + 1 < lines.size(); ++i) {
        const Line &a = lines[i], &b = lines[i + 1];
        const double dy = b.baseline - a.baseline;
        if (dy > a.size * 0.5 && dy < a.size * 3 && std::abs(a.rect.center().x() - b.rect.center().x()) < 2.5 && std::abs(a.rect.width() - b.rect.width()) > a.size &&
            std::abs(a.rect.right() - b.rect.right()) > 4)
            middleOf[i] = middleOf[i + 1] = true;
    }
    auto lookOf = [](const Line& l) {
        QByteArray k;
        for (const WordBox& w : l.words) {
            if (!k.isEmpty()) k += k.back() & (w.look.isEmpty() ? char(0) : w.look[0]) & char(Bold | Underlined);  // the space between them
            k += w.look.size() == w.text.size() ? w.look : QByteArray(int(w.text.size()), char(l.bold ? Bold : Plain));
        }
        return k.size() == l.text.size() ? k : QByteArray(int(l.text.size()), char(l.bold ? Bold : Plain));
    };
    // "(6 נק') א. ...": a question of an exam
    static const QRegularExpression question(QStringLiteral("^\\(\\s*\\d+\\s*(%|נק|נקודות)"));
    Line lastLine;
    // the line ended before the edge, though the next word had room: the writer began a new line
    auto endedEarly = [&](const Line& prev, const Line& next) {
        if (next.words.isEmpty()) return false;
        const double room = prev.rtl ? prev.rect.left() - colLeft : colRight - prev.rect.right();
        // (inside a narrow column of its own, by the wider of the two lines)
        const double own = prev.rtl ? prev.rect.left() - next.rect.left() : next.rect.right() - prev.rect.right();
        return std::min(room, std::max(own, 0.0)) > next.words.first().rect.width() + next.size * 0.8 || (room > next.words.first().rect.width() + next.size * 3 && own < -next.size);
    };
    double spacing = 0;       // baseline to baseline in the current block
    double lastBaseline = 0;  // of the current block's last line
    for (int li = 0; li < lines.size(); ++li) {
        const Line& l = lines[li];
        QString text = l.text;
        QByteArray look = lookOf(l);
        Block::Kind kind = Block::Kind::Paragraph;
        bool ordered = false;
        QString marker;
        const bool centered = isCentered(l) || middleOf[li];
        static const QRegularExpression pageNumber(QStringLiteral("^[-\\x{2013}]\\s*\\d+\\s*[-\\x{2013}]$"));
        if (auto m = bulletRe().match(text); m.hasMatch() && !pageNumber.match(text).hasMatch()) {
            kind = Block::Kind::ListItem;
            marker = m.captured().trimmed();
            text = text.mid(m.capturedLength());
            look = look.mid(int(m.capturedLength()));
        } else if (auto m2 = numberRe().match(text); m2.hasMatch()) {
            kind = Block::Kind::ListItem;
            ordered = true;
            marker = m2.captured().trimmed();
            text = text.mid(m2.capturedLength());
            look = look.mid(int(m2.capturedLength()));
        }
        if (!blocks.isEmpty() && kind == Block::Kind::Paragraph) {
            Block& b = blocks.last();
            const double gap = l.baseline - lastBaseline;
            // (a bold beginning, "Duration: four hours", does not part a paragraph)
            const bool sameStyle = std::abs(l.size - b.size) <= 0.12 * b.size && (l.bold == b.bold || look.contains(char(Plain)) != look.contains(char(Bold)) ? l.bold == b.bold || b.look.contains(char(Plain)) : true) && l.rtl == b.rtl;
            const bool close = gap > 0.5 * b.size && gap <= 1.8 * b.size && (spacing == 0 || std::abs(gap - spacing) <= 0.35 * spacing);
            const bool overlaps = l.rect.right() > b.rect.left() && l.rect.left() < b.rect.right();
            if (b.kind != Block::Kind::Image && sameStyle && close && overlaps && !(centered && b.centered) && !endedEarly(lastLine, l) && !question.match(text).hasMatch()) {
                lastLine = l;
                if (spacing == 0) spacing = gap;
                lastBaseline = l.baseline;
                b.text += ' ' + text;
                b.look += (b.look.isEmpty() || look.isEmpty() ? char(0) : char(b.look.back() & look[0] & (Bold | Underlined)));
                b.look += look;
                ++b.lines;
                b.leading = b.leading == 0 ? gap : (b.leading * (b.lines - 2) + gap) / (b.lines - 1);
                b.rect = b.rect.united(l.rect);
                continue;
            }
        }
        Block b;
        b.kind = kind;
        b.ordered = ordered;
        b.marker = marker;
        b.centered = centered && kind == Block::Kind::Paragraph;
        lastLine = l;
        b.text = text;
        b.look = look;
        b.rect = l.rect;
        b.size = l.size;
        b.bold = l.bold;
        b.italic = l.italic;
        b.rtl = l.rtl;
        blocks.push_back(b);
        spacing = 0;
        lastBaseline = l.baseline;
    }
    return blocks;
}

// ===================================================================== tables
// A table drawn with lines: the lines are collected from the page drawing, joined into grids,
// and the text inside each cell becomes that cell's text. A table without lines is found from
// the text itself: several rows whose pieces line up in the same columns.

struct Rule {
    double at = 0;  // view space: y of a horizontal line, x of a vertical one
    double from = 0, to = 0;
};

bool visiblePaint(unsigned r, unsigned g, unsigned b, unsigned a) { return a > 20 && (r < 245 || g < 245 || b < 245); }

void collectRules(FPDF_PAGEOBJECT o, const QTransform& outer, const PageGeom& geom, QVector<Rule>& hs, QVector<Rule>& vs, int depth) {
    QTransform t = outer;
    FS_MATRIX m{};
    if (FPDFPageObj_GetMatrix(o, &m)) t = QTransform(m.a, m.b, m.c, m.d, m.e, m.f) * outer;
    const int type = FPDFPageObj_GetType(o);
    if (type == FPDF_PAGEOBJ_FORM) {
        if (depth > 6) return;
        const int n = FPDFFormObj_CountObjects(o);
        for (int i = 0; i < n; ++i) collectRules(FPDFFormObj_GetObject(o, i), t, geom, hs, vs, depth + 1);
        return;
    }
    if (type != FPDF_PAGEOBJ_PATH) return;
    int fillMode = 0;
    FPDF_BOOL stroke = false;
    if (!FPDFPath_GetDrawMode(o, &fillMode, &stroke)) return;
    unsigned r = 0, g = 0, b = 0, a = 255;
    bool visible = false;
    if (stroke && FPDFPageObj_GetStrokeColor(o, &r, &g, &b, &a)) visible = visiblePaint(r, g, b, a);
    if (!visible && fillMode && FPDFPageObj_GetFillColor(o, &r, &g, &b, &a)) visible = visiblePaint(r, g, b, a);
    if (!visible) return;
    auto edge = [&](QPointF p0, QPointF p1) {
        const QPointF a0 = geom.toView(t.map(p0)), a1 = geom.toView(t.map(p1));
        const double dx = std::abs(a0.x() - a1.x()), dy = std::abs(a0.y() - a1.y());
        if (dy < 1.0 && dx >= 2) hs.push_back({(a0.y() + a1.y()) / 2, std::min(a0.x(), a1.x()), std::max(a0.x(), a1.x())});
        else if (dx < 1.0 && dy >= 2) vs.push_back({(a0.x() + a1.x()) / 2, std::min(a0.y(), a1.y()), std::max(a0.y(), a1.y())});
    };
    const int n = FPDFPath_CountSegments(o);
    if (n > 4000) return;  // a drawing, not a table
    QPointF start, cur;
    bool have = false;
    for (int i = 0; i < n; ++i) {
        FPDF_PATHSEGMENT seg = FPDFPath_GetPathSegment(o, i);
        float x = 0, y = 0;
        if (!seg || !FPDFPathSegment_GetPoint(seg, &x, &y)) continue;
        const QPointF p(x, y);
        switch (FPDFPathSegment_GetType(seg)) {
        case FPDF_SEGMENT_MOVETO: start = cur = p; have = true; break;
        case FPDF_SEGMENT_LINETO:
            if (have) edge(cur, p);
            cur = p;
            break;
        default: cur = p; break;  // curves are not table lines
        }
        if (have && FPDFPathSegment_GetClose(seg)) {
            edge(cur, start);
            cur = start;
        }
    }
}

// Lines on (nearly) the same position, touching or overlapping, become one.
QVector<Rule> mergeRules(QVector<Rule> rs) {
    std::sort(rs.begin(), rs.end(), [](const Rule& a, const Rule& b) { return a.at < b.at; });
    QVector<Rule> out;
    int i = 0;
    while (i < rs.size()) {
        int j = i + 1;
        while (j < rs.size() && rs[j].at - rs[j - 1].at < 1.5) ++j;
        QVector<Rule> group(rs.begin() + i, rs.begin() + j);
        double at = 0;
        for (const Rule& r : group) at += r.at;
        at /= group.size();
        std::sort(group.begin(), group.end(), [](const Rule& a, const Rule& b) { return a.from < b.from; });
        Rule cur = group.first();
        for (int k = 1; k < group.size(); ++k) {
            if (group[k].from <= cur.to + 2) cur.to = std::max(cur.to, group[k].to);
            else {
                out.push_back({at, cur.from, cur.to});
                cur = group[k];
            }
        }
        out.push_back({at, cur.from, cur.to});
        i = j;
    }
    return out;
}

QVector<double> clusterPositions(QVector<double> v, double tol) {
    std::sort(v.begin(), v.end());
    QVector<double> out;
    int i = 0;
    while (i < v.size()) {
        int j = i + 1;
        double sum = v[i];
        while (j < v.size() && v[j] - v[j - 1] < tol) sum += v[j++];
        out.push_back(sum / (j - i));
        i = j;
    }
    return out;
}

// Text of a group of glyphs (one table cell): lines in reading order, paragraphs on a break.
TableCell cellFromGlyphs(const QVector<Glyph>& gs, const PageGeom& geom) {
    TableCell cell;
    if (gs.isEmpty()) return cell;
    const QVector<Line> lines = buildLines(gs, geom);
    int rtl = 0, bold = 0, all = 0;
    double lastBase = -1e9, lastSize = 0;
    for (int i = 0; i < lines.size(); ++i) {
        const Line& l = lines[i];
        if (i > 0) {
            const bool sameRow = std::abs(l.baseline - lastBase) < 0.5 * std::min(l.size, lastSize);
            cell.text += (sameRow || l.baseline - lastBase <= 1.8 * std::max(l.size, lastSize)) ? QStringLiteral(" ") : QStringLiteral("\n");
        }
        cell.text += l.text;
        lastBase = l.baseline;
        lastSize = l.size;
        all += l.text.size();
        if (l.rtl) rtl += l.text.size();
        if (l.bold) bold += l.text.size();
    }
    cell.rtl = rtl * 2 > all;
    cell.bold = bold * 2 > all;
    return cell;
}

// Visual columns -> logical (reading) order; fills the block's plain text.
void finishTable(Block& t) {
    // only letters decide: numbers and punctuation have no direction of their own
    int rtl = 0, ltr = 0;
    for (const TableCell& c : std::as_const(t.cells))
        for (QChar ch : c.text) {
            const auto d = ch.direction();
            if (d == QChar::DirR || d == QChar::DirAL) ++rtl;
            else if (d == QChar::DirL) ++ltr;
        }
    t.rtl = rtl > ltr;
    if (t.rtl) {
        for (TableCell& c : t.cells) c.col = t.cols - c.col - c.colSpan;
        std::reverse(t.colWidths.begin(), t.colWidths.end());
        std::stable_sort(t.cells.begin(), t.cells.end(), [](const TableCell& a, const TableCell& b) { return a.row != b.row ? a.row < b.row : a.col < b.col; });
    }
    QString text;
    int row = -1;
    for (const TableCell& c : std::as_const(t.cells)) {
        if (c.row != row && row >= 0) text += '\n';
        else if (row >= 0) text += '\t';
        row = c.row;
        text += QString(c.text).replace('\n', ' ');
    }
    t.text = text;
}

}  // namespace

QVector<QLineF> pageRules(PdfDocument& doc, int pageIndex) {
    QVector<QLineF> out;
    YERIA_PDFIUM_LOCK;
    auto core = doc.core();
    FPDF_PAGE page = core->page(pageIndex);
    if (!page) return out;
    const PageGeom geom = core->geom(pageIndex);
    QVector<Rule> hs, vs;
    const int n = FPDFPage_CountObjects(page);
    for (int i = 0; i < n; ++i) collectRules(FPDFPage_GetObject(page, i), QTransform(), geom, hs, vs, 0);
    if (hs.size() > 4000) return out;
    for (const Rule& r : mergeRules(hs)) out << QLineF(r.from, r.at, r.to, r.at);
    return out;
}

void pageRuleLines(PdfDocument& doc, int pageIndex, QVector<QLineF>* horizontal, QVector<QLineF>* vertical) {
    YERIA_PDFIUM_LOCK;
    auto core = doc.core();
    FPDF_PAGE page = core->page(pageIndex);
    if (!page) return;
    const PageGeom geom = core->geom(pageIndex);
    QVector<Rule> hs, vs;
    const int n = FPDFPage_CountObjects(page);
    for (int i = 0; i < n; ++i) collectRules(FPDFPage_GetObject(page, i), QTransform(), geom, hs, vs, 0);
    if (hs.size() + vs.size() > 8000) return;
    for (const Rule& r : mergeRules(hs)) horizontal->push_back(QLineF(r.from, r.at, r.to, r.at));
    for (const Rule& r : mergeRules(vs)) vertical->push_back(QLineF(r.at, r.from, r.at, r.to));
}

namespace {

// Tables drawn with lines. The glyphs inside them are taken out of `gs`.
QVector<Block> ruledTables(FPDF_PAGE page, const PageGeom& geom, QVector<Glyph>& gs, const QVector<QRectF>& notTables = {}) {
    QVector<Rule> hs, vs;
    const int n = FPDFPage_CountObjects(page);
    for (int i = 0; i < n; ++i) collectRules(FPDFPage_GetObject(page, i), QTransform(), geom, hs, vs, 0);
    if (hs.size() < 2 || vs.size() < 2) return {};
    hs = mergeRules(hs);
    vs = mergeRules(vs);
    if (hs.size() + vs.size() > 6000) return {};

    // lines that touch each other belong to one grid
    const int nh = hs.size(), nv = vs.size();
    QVector<int> parent(nh + nv);
    std::iota(parent.begin(), parent.end(), 0);
    std::function<int(int)> find = [&](int x) { return parent[x] == x ? x : parent[x] = find(parent[x]); };
    const double tol = 2.5;
    for (int i = 0; i < nh; ++i)
        for (int j = 0; j < nv; ++j)
            if (vs[j].at >= hs[i].from - tol && vs[j].at <= hs[i].to + tol && hs[i].at >= vs[j].from - tol && hs[i].at <= vs[j].to + tol)
                parent[find(i)] = find(nh + j);
    QMap<int, QVector<int>> groups;  // (in a fixed order: the same file gives the same result each time)
    for (int i = 0; i < nh + nv; ++i) groups[find(i)].push_back(i);

    // glyph centres, view space
    QVector<QPointF> centres(gs.size());
    for (int i = 0; i < gs.size(); ++i) centres[i] = geom.toView(QPointF((gs[i].left + gs[i].right) / 2, (gs[i].top + gs[i].bottom) / 2));
    QVector<bool> taken(gs.size(), false);

    QVector<Block> tables;
    for (auto it = groups.cbegin(); it != groups.cend(); ++it) {
        QVector<Rule> gh, gv;
        QVector<double> xs, ys;
        for (int idx : it.value()) {
            if (idx < nh) {
                gh.push_back(hs[idx]);
                ys << hs[idx].at;
                xs << hs[idx].from << hs[idx].to;
            } else {
                gv.push_back(vs[idx - nh]);
                xs << vs[idx - nh].at;
                ys << vs[idx - nh].from << vs[idx - nh].to;
            }
        }
        if (gh.size() < 2 || gv.size() < 2) continue;
        xs = clusterPositions(xs, 3);
        ys = clusterPositions(ys, 3);
        const int rows = ys.size() - 1, cols = xs.size() - 1;
        // a whole form page drawn as boxes makes a grid of dozens of columns: not a table to convert
        if (rows < 1 || cols < 1 || rows * cols < 2 || rows > 400 || cols > 20) continue;
        auto wallV = [&](double x, double y0, double y1) {
            const double mid = (y0 + y1) / 2;
            for (const Rule& r : gv)
                if (std::abs(r.at - x) < 3 && r.from - 1 <= mid && r.to + 1 >= mid) return true;
            return false;
        };
        auto wallH = [&](double y, double x0, double x1) {
            const double mid = (x0 + x1) / 2;
            for (const Rule& r : gh)
                if (std::abs(r.at - y) < 3 && r.from - 1 <= mid && r.to + 1 >= mid) return true;
            return false;
        };
        Block t;
        t.kind = Block::Kind::Table;
        t.ruled = true;
        t.rows = rows;
        t.cols = cols;
        t.rect = QRectF(QPointF(xs.first(), ys.first()), QPointF(xs.last(), ys.last()));
        if (std::any_of(notTables.cbegin(), notTables.cend(), [&](const QRectF& r) { return r.adjusted(-2, -2, 2, 2).contains(t.rect.center()); })) continue;
        for (int c = 0; c < cols; ++c) t.colWidths << xs[c + 1] - xs[c];
        QVector<int> owner(rows * cols, -1);
        QVector<QRectF> cellRects;
        for (int r = 0; r < rows; ++r)
            for (int c = 0; c < cols; ++c) {
                if (owner[r * cols + c] >= 0) continue;
                int cs = 1;
                while (c + cs < cols && owner[r * cols + c + cs] < 0 && !wallV(xs[c + cs], ys[r], ys[r + 1])) ++cs;
                int rs = 1;
                while (r + rs < rows) {
                    bool open = true;
                    for (int k = c; k < c + cs && open; ++k)
                        if (owner[(r + rs) * cols + k] >= 0 || wallH(ys[r + rs], xs[k], xs[k + 1])) open = false;
                    if (!open) break;
                    ++rs;
                }
                for (int rr = r; rr < r + rs; ++rr)
                    for (int cc = c; cc < c + cs; ++cc) owner[rr * cols + cc] = t.cells.size();
                TableCell cell;
                cell.row = r;
                cell.col = c;
                cell.rowSpan = rs;
                cell.colSpan = cs;
                cell.rect = QRectF(QPointF(xs[c], ys[r]), QPointF(xs[c + cs], ys[r + rs]));
                t.cells.push_back(cell);
                cellRects.push_back(QRectF(QPointF(xs[c], ys[r]), QPointF(xs[c + cs], ys[r + rs])));
            }
        if (t.cells.size() < 2) continue;
        // the text of each cell
        QVector<QVector<Glyph>> inCell(t.cells.size());
        QVector<int> mine;
        QMultiHash<int, int> wordCell;  // word -> cells its letters are in
        QSet<int> outside;  // words with letters outside the grid
        double sizeSum = 0;
        for (int i = 0; i < gs.size(); ++i) {
            if (taken[i]) continue;
            const QPointF p = centres[i];
            if (p.x() <= xs.first() || p.x() >= xs.last() || p.y() <= ys.first() || p.y() >= ys.last()) {
                outside.insert(gs[i].word);
                continue;
            }
            const int c = int(std::upper_bound(xs.begin(), xs.end(), p.x()) - xs.begin()) - 1;
            const int r = int(std::upper_bound(ys.begin(), ys.end(), p.y()) - ys.begin()) - 1;
            if (r < 0 || r >= rows || c < 0 || c >= cols) continue;
            inCell[owner[r * cols + c]].push_back(gs[i]);
            mine.push_back(i);
            wordCell.insert(gs[i].word, owner[r * cols + c]);
            sizeSum += gs[i].size;
        }
        // lines that cut through words are not cell borders (underlines, boxes for letters, a drawing)
        int words = 0, split = 0;
        for (int w : wordCell.uniqueKeys()) {
            ++words;
            const QList<int> cs = wordCell.values(w);
            if (outside.contains(w) || std::any_of(cs.begin(), cs.end(), [&](int x) { return x != cs.first(); })) ++split;
        }
        if (split > 0 && split * 50 > words) continue;
        int filled = 0;
        for (int k = 0; k < t.cells.size(); ++k) {
            const TableCell c = cellFromGlyphs(inCell[k], geom);
            t.cells[k].text = c.text;
            t.cells[k].bold = c.bold;
            t.cells[k].rtl = c.rtl;
            if (!c.text.isEmpty()) ++filled;
            if (!inCell[k].isEmpty()) {
                double l = 1e9, r = -1e9;
                for (const Glyph& g : std::as_const(inCell[k])) {
                    const QRectF b = geom.toView(QRectF(QPointF(g.left, g.bottom), QPointF(g.right, g.top)));
                    l = std::min(l, b.left());
                    r = std::max(r, b.right());
                }
                const double before = l - cellRects[k].left(), after = cellRects[k].right() - r;
                t.cells[k].centered = before > 7 && std::abs(before - after) < std::max(4.0, 0.2 * (before + after));
            }
        }
        // boxes around a single piece of text, empty drawings and blank forms are not tables
        if (filled < 2 || (t.cells.size() >= 6 && filled * 3 < t.cells.size())) continue;
        // a frame around (most of) the page with a few lines inside: one "cell" would swallow whole
        // paragraphs of the page; the page reads better as ordinary text
        const QSizeF ps = geom.viewSize();
        bool frame = false;
        for (int k = 0; k < t.cells.size() && !frame; ++k)
            frame = !t.cells[k].text.isEmpty() && cellRects[k].width() * cellRects[k].height() > 0.25 * ps.width() * ps.height();
        if (frame) continue;
        for (int i : std::as_const(mine)) taken[i] = true;
        t.size = mine.isEmpty() ? 0 : sizeSum / mine.size();
        finishTable(t);
        tables.push_back(t);
    }
    if (!tables.isEmpty()) {
        QVector<Glyph> rest;
        for (int i = 0; i < gs.size(); ++i)
            if (!taken[i]) rest.push_back(gs[i]);
        gs = rest;
    }
    return tables;
}

// ===================================================================== drawings and formulas
bool isRtlGlyph(const Glyph& g) {
    const auto d = g.s.isEmpty() ? QChar::DirON : g.s[0].direction();
    return d == QChar::DirR || d == QChar::DirAL;
}

// One drawn thing of the page: a path or a picture
struct Drawn {
    QRectF r;       // view coordinates
    int bent = 0;   // slanted lines and curves: what tables and frames do not have
    bool image = false;
    bool rule = false;  // a horizontal line
};

QVector<Drawn> drawnThings(FPDF_PAGE page, const PageGeom& geom) {
    QVector<Drawn> out;
    const QSizeF ps = geom.viewSize();
    std::function<void(FPDF_PAGEOBJECT, const QTransform&, int)> walk = [&](FPDF_PAGEOBJECT o, const QTransform& outer, int depth) {
        if (out.size() > 20000) return;
        QTransform t = outer;
        FS_MATRIX m{};
        if (FPDFPageObj_GetMatrix(o, &m)) t = QTransform(m.a, m.b, m.c, m.d, m.e, m.f) * outer;
        const int type = FPDFPageObj_GetType(o);
        if (type == FPDF_PAGEOBJ_FORM && depth < 8) {
            for (int j = 0, k = FPDFFormObj_CountObjects(o); j < k; ++j) walk(FPDFFormObj_GetObject(o, j), t, depth + 1);
            return;
        }
        Drawn d;
        if (type == FPDF_PAGEOBJ_IMAGE) {
            d.image = true;
            d.r = geom.toView(t.mapRect(QRectF(0, 0, 1, 1)).normalized());
        } else if (type == FPDF_PAGEOBJ_PATH) {
            int fill = 0;
            FPDF_BOOL stroke = false;
            if (!FPDFPath_GetDrawMode(o, &fill, &stroke)) return;
            unsigned r = 0, g = 0, b = 0, a = 255;
            bool visible = false;
            if (stroke && FPDFPageObj_GetStrokeColor(o, &r, &g, &b, &a)) visible = visiblePaint(r, g, b, a);
            if (!visible && fill && FPDFPageObj_GetFillColor(o, &r, &g, &b, &a)) visible = visiblePaint(r, g, b, a);
            if (!visible) return;
            double x0 = 1e9, y0 = 1e9, x1 = -1e9, y1 = -1e9;
            QPointF last;
            const int n = FPDFPath_CountSegments(o);
            for (int i = 0; i < n; ++i) {
                FPDF_PATHSEGMENT seg = FPDFPath_GetPathSegment(o, i);
                float x = 0, y = 0;
                if (!seg || !FPDFPathSegment_GetPoint(seg, &x, &y)) continue;
                const QPointF v = geom.toView(t.map(QPointF(x, y)));
                const int kind = FPDFPathSegment_GetType(seg);
                if (kind == FPDF_SEGMENT_BEZIERTO) ++d.bent;
                else if (kind == FPDF_SEGMENT_LINETO && std::abs(v.x() - last.x()) > 1 && std::abs(v.y() - last.y()) > 1) ++d.bent;
                last = v;
                x0 = std::min(x0, v.x());
                y0 = std::min(y0, v.y());
                x1 = std::max(x1, v.x());
                y1 = std::max(y1, v.y());
            }
            if (x1 < x0) return;
            d.r = QRectF(QPointF(x0, y0), QPointF(x1, y1));
            d.rule = d.r.height() < 2 && d.r.width() >= 4;
        } else return;
        // a background, or a line across the page
        if (d.r.width() * d.r.height() > 0.6 * ps.width() * ps.height()) return;
        if (!QRectF(QPointF(0, 0), ps).adjusted(-5, -5, 5, 5).intersects(d.r.adjusted(-0.5, -0.5, 0.5, 0.5))) return;
        out << d;
    };
    for (int i = 0, n = FPDFPage_CountObjects(page); i < n; ++i) walk(FPDFPage_GetObject(page, i), QTransform(), 0);
    return out;
}

QRectF boxOf(const Glyph& g, const PageGeom& geom) {
    // (without the empty room above and below the letter)
    const double h = g.top - g.bottom;
    return geom.toView(QRectF(QPointF(g.left, g.bottom + h * 0.12), QPointF(g.right, g.top - h * 0.12)));
}

bool closeTo(const QRectF& a, const QRectF& b, double gap) { return a.adjusted(-gap, -gap, gap, gap).intersects(b.adjusted(-0.1, -0.1, 0.1, 0.1)); }

// Circuits, graphs, block diagrams: groups of drawn things with slanted lines or curves (or a picture
// with words written over it), together with the short labels in and beside them.
QVector<QRectF> findDrawings(const QVector<Drawn>& things, const QVector<Line>& lines, const QVector<Block>& tables, const QSizeF& ps) {
    QVector<Drawn> parts;
    for (const Drawn& d : things) {
        const bool inTable = std::any_of(tables.cbegin(), tables.cend(), [&](const Block& t) { return t.rect.adjusted(-3, -3, 3, 3).contains(d.r); });
        if (inTable) continue;
        // the underline of a word, the line of a fraction (but not a line that belongs to a drawing: it touches
        // other lines of it)
        const bool joined = d.rule && std::any_of(things.cbegin(), things.cend(), [&](const Drawn& o) { return !o.image && !o.rule && o.r.height() > 3 && closeTo(o.r, d.r, 1); });
        if (d.rule && !joined && d.r.width() > 0.7 * ps.width()) continue;  // a line across the page
        if (d.rule && !joined && std::any_of(lines.cbegin(), lines.cend(), [&](const Line& l) {
                return d.r.center().y() > l.baseline - l.size * 0.1 && d.r.center().y() < l.baseline + l.size * 0.45 && d.r.left() > l.rect.left() - l.size &&
                       d.r.right() < l.rect.right() + l.size && l.rect.width() < d.r.width() * 6;
            }))
            continue;
        parts << d;
    }
    struct Group {
        QRectF r;
        int bent = 0, count = 0, labels = 0;
        bool image = false;
    };
    QVector<Group> groups;
    for (const Drawn& d : parts) groups << Group{d.r, d.bent, 1, 0, d.image};
    auto join = [&](double gap) {
        for (bool again = true; again;) {
            again = false;
            for (int i = 0; i < groups.size(); ++i)
                for (int k = groups.size() - 1; k > i; --k)
                    if (closeTo(groups[i].r, groups[k].r, gap)) {
                        groups[i].r = groups[i].r.united(groups[k].r);
                        groups[i].bent += groups[k].bent;
                        groups[i].count += groups[k].count;
                        groups[i].labels += groups[k].labels;
                        groups[i].image = groups[i].image || groups[k].image;
                        groups.remove(k);
                        again = true;
                    }
        }
    };
    if (groups.size() > 6000) return {};
    if (qEnvironmentVariableIsSet("YERIA_DEBUG_LAYOUT"))
        for (const Drawn& d : things) fprintf(stderr, "thing %.1f,%.1f %.1fx%.1f bent %d\n", d.r.x(), d.r.y(), d.r.width(), d.r.height(), d.bent);
    join(9);
    // specks and lone frames
    groups.erase(std::remove_if(groups.begin(), groups.end(), [](const Group& g) { return (g.bent < 2 && !g.image) || (g.r.width() < 26 && g.r.height() < 26) || g.r.width() < 14 || g.r.height() < 14; }), groups.end());  // (a letter in a circle)
    // letters in circles inside a sentence
    groups.erase(std::remove_if(groups.begin(), groups.end(), [&](const Group& g) {
                     return g.r.height() < 30 && std::any_of(lines.cbegin(), lines.cend(), [&](const Line& l) {
                                return l.rtl && std::min(l.rect.bottom(), g.r.bottom()) - std::max(l.rect.top(), g.r.top()) > 0.5 * l.rect.height() &&
                                       l.rect.left() < g.r.right() + l.size * 2 && l.rect.right() > g.r.left() - l.size * 2;
                            });
                 }), groups.end());
    QVector<bool> used(lines.size(), false);
    for (int round = 0; round < 4; ++round) {
        bool grew = false;
        for (Group& g : groups)
            for (int i = 0; i < lines.size(); ++i) {
                const Line& l = lines[i];
                if (used[i]) continue;
                const bool inside = g.r.adjusted(-2, -2, 2, 2).contains(l.rect.center());
                const bool small = l.words.size() <= 4 && l.rect.width() < 120;
                if (!small || (!inside && (l.rtl || (g.image && (l.words.size() > 1 || !closeTo(g.r, l.rect, 4))) || !closeTo(g.r, l.rect.adjusted(0, l.rect.height() * 0.2, 0, -l.rect.height() * 0.2), 10) || numberRe().match(l.text + ' ').hasMatch()))) continue;
                g.r = g.r.united(l.rect);
                ++g.labels;
                used[i] = grew = true;
            }
        join(3);
        if (!grew) break;
    }
    if (qEnvironmentVariableIsSet("YERIA_DEBUG_LAYOUT")) {
        for (const Group& g : groups) fprintf(stderr, "drawing %.0f,%.0f %.0fx%.0f bent %d parts %d labels %d\n", g.r.x(), g.r.y(), g.r.width(), g.r.height(), g.bent, g.count, g.labels);
        for (int i = 0; i < lines.size(); ++i) fprintf(stderr, "  label? %d [%s] %.0f,%.0f %.0fx%.0f\n", int(used[i]), lines[i].text.toUtf8().constData(), lines[i].rect.x(), lines[i].rect.y(), lines[i].rect.width(), lines[i].rect.height());
    }
    QVector<QRectF> out;
    for (const Group& g : groups) {
        if (g.r.width() < 30 || g.r.height() < 20) continue;
        if (g.image && g.count == 1 && g.labels == 0) continue;  // a picture by itself: kept as it is
        // text that runs through it: a decorated page or a form, not a drawing
        int running = 0;
        for (const Line& l : lines)
            if (g.r.contains(l.rect.center()) && l.words.size() >= 5) running += int(l.text.size());
        if (running > 90) continue;
        if (g.r.width() * g.r.height() > 0.75 * ps.width() * ps.height() && g.labels < 4) continue;
        QRectF r = g.r.adjusted(-2, -2, 2, 2);
        // a sentence just above or below is not cut through
        for (int i = 0; i < lines.size(); ++i) {
            const QRectF& l = lines[i].rect;
            if (used[i] || (!lines[i].rtl && lines[i].words.size() < 4) || !r.intersects(l)) continue;
            if (l.center().y() < g.r.top() + g.r.height() * 0.2) r.setTop(std::max(r.top(), l.bottom() - l.height() * 0.1));
            else if (l.center().y() > g.r.bottom() - g.r.height() * 0.2) r.setBottom(std::min(r.bottom(), l.top() + l.height() * 0.1));
        }
        if (r.height() < 14) continue;
        out << r.intersected(QRectF(QPointF(0, 0), ps));
    }
    return out;
}

// Formulas that a line of text cannot keep: a fraction, a line over letters (NOT), powers and indexes that
// stand on lines of their own. `gs`: the letters to look at.
QVector<QRectF> findFormulas(const QVector<Drawn>& things, const QVector<Glyph>& gs, const PageGeom& geom, const QRectF& area) {
    QVector<QRectF> box;
    for (const Glyph& g : gs) box << boxOf(g, geom);
    QVector<QRectF> seeds;
    for (const Drawn& d : things) {
        if (!d.rule || d.r.width() > 260 || !area.contains(d.r.center())) continue;
        QRectF above, below;
        bool hebrew = false;
        double size = 0;
        for (int i = 0; i < gs.size(); ++i) {
            const QRectF& b = box[i];
            if (gs[i].space || b.right() < d.r.left() || b.left() > d.r.right()) continue;
            const double up = d.r.top() - b.bottom(), down = b.top() - d.r.bottom();
            if (up > -gs[i].size * 0.35 && up < gs[i].size * 0.7) above = above.united(b);
            else if (down > -gs[i].size * 0.35 && down < gs[i].size * 0.7) below = below.united(b);
            else continue;
            hebrew = hebrew || isRtlGlyph(gs[i]);
            size = std::max(size, gs[i].size);
        }
        if (hebrew || size <= 0) continue;
        // the underline of a Latin word in a Hebrew sentence
        for (int i = 0; i < gs.size() && !hebrew; ++i) {
            if (!isRtlGlyph(gs[i])) continue;
            const QRectF& b = box[i];
            const bool sameRow = (!above.isEmpty() && std::min(b.bottom(), above.bottom()) - std::max(b.top(), above.top()) > 0.5 * b.height()) ||
                                 (above.isEmpty() && std::min(b.bottom(), below.bottom()) - std::max(b.top(), below.top()) > 0.5 * b.height());
            hebrew = sameRow && std::max(b.left() - d.r.right(), d.r.left() - b.right()) < size * 1.2;
        }
        if (hebrew) continue;
        auto fits = [&](const QRectF& r) { return r.left() > d.r.left() - size * 0.4 && r.right() < d.r.right() + size * 0.4; };
        const bool fraction = !above.isEmpty() && !below.isEmpty() && fits(above) && fits(below);
        const bool over = above.isEmpty() && !below.isEmpty() && fits(below) && below.top() - d.r.bottom() < size * 0.25;
        if (fraction || over) seeds << d.r.united(above).united(below);
    }
    // letters with a line over them written as a sign of its own (A̅: "not A")
    for (int i = 0; i < gs.size(); ++i) {
        const bool lined = gs[i].s.size() > 1 && std::any_of(gs[i].s.cbegin() + 1, gs[i].s.cend(), [](QChar c) { return c.unicode() == 0x0304 || c.unicode() == 0x0305 || c.unicode() == 0x033F; });
        if (!lined || isRtlGlyph(gs[i])) continue;
        bool sentence = false;
        for (int h = std::max(0, i - 14); h < std::min(int(gs.size()), i + 15) && !sentence; ++h)
            sentence = isRtlGlyph(gs[h]) && std::abs(gs[h].baseline - gs[i].baseline) < gs[i].size * 0.3;
        if (!sentence) seeds << box[i].adjusted(0, -gs[i].size * 0.25, 0, 0);
    }
    // small letters raised or lowered beside big ones
    for (int i = 0; i < gs.size(); ++i) {
        if (gs[i].space || isRtlGlyph(gs[i]) || gs[i].turn) continue;
        for (int k = std::max(0, i - 3); k < std::min(int(gs.size()), i + 4); ++k) {
            if (k == i || gs[k].space || isRtlGlyph(gs[k]) || gs[i].size > gs[k].size * 0.82) continue;
            const double shift = gs[i].baseline - gs[k].baseline;
            const bool math = !gs[k].s.isEmpty() && gs[k].s[0].isHighSurrogate();
            const bool power = shift > gs[k].size * 0.2 && shift < gs[k].size * 0.8, index = math && shift < -gs[k].size * 0.04 && shift > -gs[k].size * 0.6;
            if (!power && !index) continue;
            bool sentence = false;
            for (int h = std::max(0, k - 14); h < std::min(int(gs.size()), k + 15) && !sentence; ++h)
                sentence = isRtlGlyph(gs[h]) && std::abs(gs[h].baseline - gs[k].baseline) < gs[k].size * 0.3;
            if (sentence) continue;
            const QRectF &a = box[i], &b = box[k];
            if (std::max(a.left(), b.left()) - std::min(a.right(), b.right()) > gs[k].size * 0.4) continue;
            seeds << a.united(b);
            break;
        }
    }
    // what the formula goes on with, on both sides, up to Hebrew words or a wide gap
    for (bool again = true; again;) {
        again = false;
        for (QRectF& s : seeds)
            for (int i = 0; i < gs.size(); ++i) {
                if (gs[i].space || isRtlGlyph(gs[i]) || s.contains(box[i])) continue;
                const QRectF& b = box[i];
                const double side = std::max(b.left() - s.right(), s.left() - b.right());
                const double shared = std::min(s.bottom(), b.bottom()) - std::max(s.top(), b.top());
                if (side < gs[i].size * 0.75 && shared > 0.35 * b.height()) {
                    s = s.united(b);
                    again = true;
                }
            }
        for (int i = 0; i < seeds.size(); ++i)
            for (int k = seeds.size() - 1; k > i; --k)
                if (closeTo(seeds[i], seeds[k], 1)) {
                    seeds[i] = seeds[i].united(seeds[k]);
                    seeds.remove(k);
                    again = true;
                }
    }
    // the drawn parts of it (roots, lines)
    for (QRectF& s : seeds)
        for (const Drawn& d : things)
            if (!d.image && d.r.width() < 260 && d.r.height() < 80 && closeTo(s, d.r, 1.5)) s = s.united(d.r);
    // a formula inside a Hebrew sentence stays text: as a picture it would leave the sentence
    QVector<QRectF> out;
    for (const QRectF& s : seeds) {
        bool inSentence = false;
        if (qEnvironmentVariableIsSet("YERIA_DEBUG_LAYOUT")) fprintf(stderr, "formula %.0f,%.0f %.0fx%.0f\n", s.x(), s.y(), s.width(), s.height());
        for (int i = 0; i < gs.size() && !inSentence; ++i) {
            if (!isRtlGlyph(gs[i])) continue;
            const double shared = std::min(s.bottom(), box[i].bottom()) - std::max(s.top(), box[i].top());
            const double side = std::max(box[i].left() - s.right(), s.left() - box[i].right());
            inSentence = shared > 0.4 * box[i].height() && side < gs[i].size * 4 && s.height() < gs[i].size * 2.3;
        }
        if (!inSentence && s.height() > 4) out << s.adjusted(-2, -2, 2, 2);
    }
    return out;
}

// An index or a power that stands so low or high that it became a line of its own goes back to its word
void joinIndexes(QVector<Line>& lines) {
    for (int i = int(lines.size()) - 1; i >= 0; --i) {
        const Line s = lines[i];
        if (s.rtl || s.words.size() != 1 || s.text.size() > 3) continue;
        for (int k = 0; k < lines.size(); ++k) {
            Line& l = lines[k];
            if (k == i || s.size > l.size * 0.88) continue;
            const double shared = std::min(s.rect.bottom(), l.rect.bottom()) - std::max(s.rect.top(), l.rect.top());
            if (shared < 0.25 * s.rect.height() || s.rect.center().x() < l.rect.left() - l.size || s.rect.center().x() > l.rect.right() + l.size) continue;
            WordBox* best = nullptr;
            for (WordBox& w : l.words)
                if (!w.text.isEmpty() && w.text.back().isLetterOrNumber() && std::abs(s.rect.left() - w.rect.right()) < l.size * 0.3 && w.text.back().direction() == QChar::DirL) best = &w;
            if (!best) continue;
            best->text += s.text;
            best->look += QByteArray(int(s.text.size()), char(s.baseline > l.baseline ? Lowered : Raised));
            best->rect = best->rect.united(QRectF(s.rect.left(), l.rect.top(), s.rect.width(), l.rect.height()));
            QStringList words;
            for (const WordBox& w : std::as_const(l.words)) words << w.text;
            l.text = words.join(' ');
            lines.remove(i);
            break;
        }
    }
}

QImage pictureOf(PdfCore& core, int page, const QRectF& r) {
    const double scale = 220.0 / 72;
    const QRect clip = QRectF(r.topLeft() * scale, r.size() * scale).toAlignedRect();
    return core.render(page, scale, false, false, false, clip);
}

void dropGlyphs(QVector<Glyph>& gs, const QRectF& r, const PageGeom& geom) {
    gs.erase(std::remove_if(gs.begin(), gs.end(), [&](const Glyph& g) { return r.contains(boxOf(g, geom).center()); }), gs.end());
}

// Tables without lines: at least three rows in a row whose pieces (split at wide gaps) line up
// in the same columns. Lines used are taken out of `lines`.
QVector<Block> textTables(QVector<Line>& lines) {
    struct Row {
        int first = 0, count = 0;
        double baseline = 0, size = 0;
    };
    QVector<Row> rows;
    for (int i = 0; i < lines.size();) {
        Row r{i, 1, lines[i].baseline, lines[i].size};
        int j = i + 1;
        while (j < lines.size() && std::abs(lines[j].baseline - r.baseline) < 0.5 * std::min(lines[j].size, r.size)) {
            r.size = std::max(r.size, lines[j].size);
            ++j;
        }
        r.count = j - i;
        rows.push_back(r);
        i = j;
    }
    QVector<Block> tables;
    QVector<bool> used(lines.size(), false);
    int i = 0;
    while (i < rows.size()) {
        if (rows[i].count < 2) {
            ++i;
            continue;
        }
        int j = i + 1;
        while (j < rows.size() && rows[j].count >= 2 && rows[j].baseline - rows[j - 1].baseline <= 2.6 * std::max(rows[j].size, rows[j - 1].size)) ++j;
        const int run = j - i;
        if (run >= 3) {
            // column bands: the union of overlapping pieces over all rows
            QVector<QPair<double, double>> iv;
            for (int r = i; r < j; ++r)
                for (int k = 0; k < rows[r].count; ++k) {
                    const QRectF& rc = lines[rows[r].first + k].rect;
                    iv.push_back({rc.left(), rc.right()});
                }
            std::sort(iv.begin(), iv.end());
            QVector<QPair<double, double>> bands;
            for (const auto& v : std::as_const(iv)) {
                if (!bands.isEmpty() && v.first < bands.last().second) bands.last().second = std::max(bands.last().second, v.second);
                else bands.push_back(v);
            }
            const int cols = bands.size();
            bool ok = cols >= 2 && cols <= 30;
            QVector<int> perBand(cols, 0), fullLines(cols, 0);
            QVector<double> lenSum(cols, 0);
            QVector<QVector<int>> grid(run, QVector<int>(cols, -1));  // line index per cell
            for (int r = i; r < j && ok; ++r)
                for (int k = 0; k < rows[r].count && ok; ++k) {
                    const int li = rows[r].first + k;
                    int b = 0;
                    while (b < cols && lines[li].rect.left() >= bands[b].second) ++b;
                    if (b >= cols || grid[r - i][b] >= 0) ok = false;  // two pieces in one column
                    else {
                        grid[r - i][b] = li;
                        ++perBand[b];
                        lenSum[b] += lines[li].text.size();
                        if (lines[li].rect.width() >= 0.85 * (bands[b].second - bands[b].first)) ++fullLines[b];
                    }
                }
            double minAvg = 1e9;
            for (int b = 0; b < cols && ok; ++b) {
                if (perBand[b] < 2) ok = false;  // a stray piece, not a column
                else minAvg = std::min(minAvg, lenSum[b] / perBand[b]);
            }
            // two columns of running text (a two-column page) are not a table
            if (ok && cols == 2 && minAvg > 25) ok = false;
            for (int b = 0; b < cols && ok; ++b)
                if (lenSum[b] / perBand[b] > 40 && fullLines[b] * 10 >= perBand[b] * 7) ok = false;
            // mostly empty grids come from forms (labels scattered over the page), not tables
            if (ok) {
                int filled = 0;
                for (int b = 0; b < cols; ++b) filled += perBand[b];
                if (filled * 10 < run * cols * 6) ok = false;
            }
            if (ok) {
                Block t;
                t.kind = Block::Kind::Table;
                t.rows = run;
                t.cols = cols;
                double sizeSum = 0;
                int count = 0;
                for (int b = 0; b < cols; ++b) {
                    // the last column gets room for its widest text plus the cell margins
                    const double right = b + 1 < cols ? bands[b + 1].first : bands[b].second + 24;
                    t.colWidths << std::max(12.0, right - bands[b].first);
                }
                for (int r = 0; r < run; ++r)
                    for (int b = 0; b < cols; ++b) {
                        TableCell c;
                        c.row = r;
                        c.col = b;
                        const int li = grid[r][b];
                        if (li >= 0) {
                            const Line& l = lines[li];
                            c.text = l.text;
                            c.bold = l.bold;
                            c.rtl = l.rtl;
                            used[li] = true;
                            t.rect = t.rect.isNull() ? l.rect : t.rect.united(l.rect);
                            sizeSum += l.size;
                            ++count;
                        }
                        t.cells.push_back(c);
                    }
                t.size = count ? sizeSum / count : 0;
                finishTable(t);
                tables.push_back(t);
            }
        }
        i = j;
    }
    if (!tables.isEmpty()) {
        QVector<Line> rest;
        for (int k = 0; k < lines.size(); ++k)
            if (!used[k]) rest.push_back(lines[k]);
        lines = rest;
    }
    return tables;
}

}  // namespace

QVector<Page> analyze(PdfDocument& doc, const QList<int>& pagesIn, const Options& opt) {
    QList<int> pages = pagesIn;
    if (pages.isEmpty())
        for (int i = 0; i < doc.pageCount(); ++i) pages << i;
    QVector<Page> out;
    for (int pg : std::as_const(pages)) {
        Page page;
        YERIA_PDFIUM_LOCK;
        auto core = doc.core();
        FPDF_PAGE p = core->page(pg);
        FPDF_TEXTPAGE tp = core->textPage(pg);
        if (!p || !tp) {
            out.push_back(page);
            continue;
        }
        const PageGeom geom = core->geom(pg);
        page.size = geom.viewSize();
        QVector<Glyph> gs = glyphs(tp, geom, core->page(pg));
        for (const Glyph& g : std::as_const(gs))
            if (!g.space) ++page.fonts[g.family];
        const QVector<Glyph> all = opt.drawings ? gs : QVector<Glyph>();
        const QVector<Drawn> things = opt.drawings ? drawnThings(p, geom) : QVector<Drawn>();
        QVector<Block> tables;
        if (opt.tables) tables = ruledTables(p, geom, gs);
        // a circuit is full of boxes too - but it has dots, arrows and coils on their lines
        QVector<QRectF> notTables;
        for (const Block& t : std::as_const(tables)) {
            int bent = 0;
            for (const Drawn& d : things)
                if (d.bent && t.rect.adjusted(-4, -4, 4, 4).contains(d.r) && std::none_of(t.cells.cbegin(), t.cells.cend(), [&](const TableCell& c) { return c.rect.adjusted(1, 1, -1, -1).contains(d.r); })) ++bent;
            if (bent >= 4) notTables << t.rect;
        }
        // a formula in a frame: the line of its fraction looks like a line of a table
        QVector<QRectF> framed;
        for (const Block& t : std::as_const(tables)) {
            if (!opt.drawings || t.cells.size() > 5 || t.rect.width() > page.size.width() * 0.5 || t.rect.height() > 90) continue;
            QVector<Glyph> own;
            for (const Glyph& g : all)
                if (t.rect.contains(boxOf(g, geom).center())) own << g;
            if (own.isEmpty() || std::any_of(own.cbegin(), own.cend(), isRtlGlyph)) continue;
            QVector<Drawn> inside;
            for (const Drawn& d : things)
                if (t.rect.adjusted(1.5, 1.5, -1.5, -1.5).contains(d.r)) inside << d;
            if (findFormulas(inside, own, geom, t.rect).isEmpty()) continue;
            framed << t.rect.adjusted(-1.5, -1.5, 1.5, 1.5);
            notTables << t.rect;
        }
        if (!notTables.isEmpty()) {
            gs = all;
            tables = ruledTables(p, geom, gs, notTables);
        }
        QVector<Block> seen;  // drawings and formulas, as pictures
        if (opt.drawings) {
            auto show = [&](const QRectF& r) {
                Block b;
                b.kind = Block::Kind::Image;
                b.rect = r;
                b.image = pictureOf(*core, pg, r);
                if (!b.image.isNull()) {
                    seen << b;
                    dropGlyphs(gs, r, geom);
                }
            };
            for (const QRectF& r : std::as_const(framed)) show(r);
            // formulas and small drawings in the cells of a table (its letters were already taken for it)
            for (Block& t : tables)
                for (TableCell& c : t.cells) {
                    if (c.rect.isEmpty()) continue;
                    const QRectF inner = c.rect.adjusted(1.5, 1.5, -1.5, -1.5);
                    QVector<Glyph> own;
                    for (const Glyph& g : std::as_const(all))
                        if (inner.contains(boxOf(g, geom).center())) own << g;
                    if (std::any_of(own.cbegin(), own.cend(), isRtlGlyph)) continue;
                    QVector<Drawn> inside;
                    for (const Drawn& d : things)
                        if (inner.contains(d.r)) inside << d;
                    const bool math = std::any_of(own.cbegin(), own.cend(), [](const Glyph& g) { return !g.s.isEmpty() && g.s[0].isHighSurrogate(); });
                    int bent = 0;
                    for (const Drawn& d : std::as_const(inside)) bent += d.bent;
                    if (bent < 3 && (own.isEmpty() || (!math && findFormulas(inside, own, geom, inner).isEmpty()))) continue;
                    QRectF r;
                    for (const Glyph& g : std::as_const(own)) r = r.united(boxOf(g, geom));
                    for (const Drawn& d : std::as_const(inside)) r = r.united(d.r);
                    c.image = pictureOf(*core, pg, r.adjusted(-1.5, -1.5, 1.5, 1.5).intersected(inner));
                    c.rect = r;
                }
            for (const QRectF& r : findDrawings(things, buildLines(gs, geom), tables, page.size)) show(r);
            for (const QRectF& r : findFormulas(things, gs, geom, QRectF(QPointF(0, 0), page.size)))
                if (std::none_of(seen.cbegin(), seen.cend(), [&](const Block& b) { return b.rect.contains(r.center()); })) show(r);
        }
        QVector<Line> lines = buildLines(gs, geom);
        joinIndexes(lines);
        // underlined words
        for (const Drawn& d : things) {
            if (!d.rule) continue;
            for (Line& l : lines) {
                if (d.r.center().y() < l.baseline - l.size * 0.05 || d.r.center().y() > l.baseline + l.size * 0.4) continue;
                for (WordBox& w : l.words)
                    if (w.rect.center().x() > d.r.left() && w.rect.center().x() < d.r.right())
                        for (char& c : w.look) c = char(c | Underlined);
            }
        }
        if (opt.tables) tables += textTables(lines);
        page.gutter = findGutter(lines, 0, page.size.width());
        orderLines(lines, page.size.width());
        page.blocks = buildBlocks(lines, page.size.width());
        const int textBlocks = int(page.blocks.size());
        page.blocks += tables;
        page.blocks += seen;
        if (qEnvironmentVariableIsSet("YERIA_DEBUG_LAYOUT"))
            for (const Block& t : std::as_const(tables))
                fprintf(stderr, "table page=%d ruled=%d %dx%d cells=%d at %.0f,%.0f %.0fx%.0f\n", pg, int(t.ruled), t.rows, t.cols, int(t.cells.size()),
                        t.rect.x(), t.rect.y(), t.rect.width(), t.rect.height());
        if (opt.images) {
            const bool hasText = !page.blocks.isEmpty();
            const double pageArea = page.size.width() * page.size.height();
            // pictures, also those inside groups (form objects), as most design programs make them
            struct Picture {
                FPDF_PAGEOBJECT obj;
                QRectF rect;
                QTransform outer;  // the groups around it
            };
            QVector<Picture> pictures;
            int invisibleText = 0, visibleText = 0;
            std::function<void(FPDF_PAGEOBJECT, const QTransform&, int)> walk = [&](FPDF_PAGEOBJECT o, const QTransform& outer, int depth) {
                QTransform t = outer;
                FS_MATRIX m{};
                if (FPDFPageObj_GetMatrix(o, &m)) t = QTransform(m.a, m.b, m.c, m.d, m.e, m.f) * outer;
                const int type = FPDFPageObj_GetType(o);
                if (type == FPDF_PAGEOBJ_FORM && depth < 8) {
                    const int k = FPDFFormObj_CountObjects(o);
                    for (int j = 0; j < k && pictures.size() < 400; ++j) walk(FPDFFormObj_GetObject(o, j), t, depth + 1);
                } else if (type == FPDF_PAGEOBJ_TEXT) {
                    if (FPDFTextObj_GetTextRenderMode(o) == FPDF_TEXTRENDERMODE_INVISIBLE) ++invisibleText;
                    else ++visibleText;
                } else if (type == FPDF_PAGEOBJ_IMAGE) {
                    // an image fills the unit square of its matrix
                    pictures.push_back({o, geom.toView(t.mapRect(QRectF(0, 0, 1, 1)).normalized()), outer});
                }
            };
            const int n = FPDFPage_CountObjects(p);
            for (int i = 0; i < n && pictures.size() < 400; ++i) walk(FPDFPage_GetObject(p, i), QTransform(), 0);
            // how many dots of its own a picture has for an inch of the page
            auto dotsOf = [](const Picture& pic) {
                unsigned w = 0, h = 0;
                return FPDFImageObj_GetImagePixelSize(pic.obj, &w, &h) && pic.rect.width() > 1 ? std::max(w, h) * 72.0 / std::max(pic.rect.width(), pic.rect.height()) : 150.0;
            };
            // a scanned page: programs cut it into layers (the paper, the ink); it is one picture
            if (!hasText && visibleText == 0 && !pictures.isEmpty()) {
                double covered = 0, dots = 0;
                for (const auto& pic : std::as_const(pictures)) {
                    const QRectF r = pic.rect.intersected(QRectF(QPointF(0, 0), page.size));
                    covered = std::max(covered, r.width() * r.height());
                    dots = std::max(dots, dotsOf(pic));
                }
                if (covered > pageArea * 0.6) {
                    Block blk;
                    blk.kind = Block::Kind::Image;
                    blk.rect = QRectF(QPointF(0, 0), page.size);
                    blk.image = core->render(pg, std::clamp(dots, 100.0, doc.pageCount() > 60 ? 150.0 : 200.0) / 72, false, false);  // (a long book would be a huge file)
                    if (!blk.image.isNull()) {
                        page.blocks.push_back(blk);
                        pictures.clear();
                    }
                }
            }
            for (const auto& pic : std::as_const(pictures)) {
                FPDF_PAGEOBJECT o = pic.obj;
                const QRectF vr = pic.rect.intersected(QRectF(QPointF(0, 0), page.size));
                if (vr.isEmpty()) continue;
                if (vr.width() < opt.minImageSize || vr.height() < opt.minImageSize) continue;
                if (std::any_of(seen.cbegin(), seen.cend(), [&](const Block& b) { return b.rect.contains(vr.center()); })) continue;  // part of a drawing
                // a scanned page with a recognized (invisible) text layer: the text is the content, the
                // scan is not; a designed page (an invitation) with visible text over a picture keeps it
                const bool scanWithText = hasText && invisibleText > visibleText;
                if (scanWithText && vr.width() * vr.height() > pageArea * 0.8) continue;
                // (PDFium draws it with one dot for a point: for a sharp picture it is made larger for a moment)
                FS_MATRIX own{};
                const double more = std::clamp(dotsOf(pic), 72.0, 150.0) / 72;
                const bool larger = more > 1.05 && FPDFPageObj_GetMatrix(o, &own);
                if (larger) {
                    FS_MATRIX big{float(own.a * more), float(own.b * more), float(own.c * more), float(own.d * more), own.e, own.f};
                    FPDFPageObj_SetMatrix(o, &big);
                }
                FPDF_BITMAP bmp = FPDFImageObj_GetRenderedBitmap(core->doc, p, o);
                if (larger) FPDFPageObj_SetMatrix(o, &own);
                QImage img = toImage(bmp);
                if (bmp) FPDFBitmap_Destroy(bmp);
                if (img.isNull()) continue;
                // the bitmap has the picture's own turn and flip, not those of the groups around it
                if (pic.outer.m11() < 0 || pic.outer.m22() < 0)
                    img = img.mirrored(pic.outer.m11() < 0, pic.outer.m22() < 0);
                const int maxW = int(vr.width() * 150 / 72);  // about 150 dpi is plenty for documents
                if (img.width() > maxW * 1.3 && maxW > 0) img = img.scaledToWidth(maxW, Qt::SmoothTransformation);
                Block blk;
                blk.kind = Block::Kind::Image;
                blk.rect = vr;
                blk.image = img;
                // most of the page, with text over it: a background
                blk.background = hasText && vr.width() * vr.height() > pageArea * 0.5;
                page.blocks.push_back(blk);
            }
        }
        if (page.gutter < 0) {
            std::stable_sort(page.blocks.begin(), page.blocks.end(), [](const Block& a, const Block& b) { return a.rect.top() < b.rect.top() - 2; });
        } else {
            // two columns: the text is in reading order; tables and pictures go where they stand in their column
            QVector<Block> text = page.blocks.mid(0, textBlocks), others = page.blocks.mid(textBlocks);
            std::stable_sort(others.begin(), others.end(), [](const Block& a, const Block& b) { return a.rect.top() < b.rect.top(); });
            for (const Block& o : std::as_const(others)) {
                int at = -1, last = -1;
                for (int i = 0; i < text.size(); ++i) {
                    if (text[i].rect.right() < o.rect.left() + 3 || text[i].rect.left() > o.rect.right() - 3) continue;
                    last = i;
                    if (at < 0 && text[i].rect.top() >= o.rect.top() - 2) at = i;
                }
                text.insert(o.background ? 0 : at >= 0 ? at : last + 1, o);
            }
            page.blocks = text;
        }
        // text over text (hidden layers of an old form): no words can be made of it, so the page is shown
        if (opt.drawings && all.size() > 200) {
            QHash<QPair<int, int>, QVector<int>> cells;
            int over = 0;
            for (int i = 0; i < all.size(); ++i) {
                const QRectF b = boxOf(all[i], geom);
                const QPair<int, int> c{int(b.center().x() / 12), int(b.center().y() / 12)};
                bool hit = false;
                for (int dx = -1; dx <= 1 && !hit; ++dx)
                    for (int dy = -1; dy <= 1 && !hit; ++dy)
                        for (int k : cells.value({c.first + dx, c.second + dy})) {
                            const QRectF x = b & boxOf(all[k], geom);
                            if (!x.isEmpty() && x.width() * x.height() > 0.35 * b.width() * b.height() && std::abs(all[k].baseline - all[i].baseline) > 0.8) {
                                hit = true;
                                break;
                            }
                        }
                over += hit;
                cells[c] << i;
            }
            if (over > all.size() * 0.15) {
                Block b;
                b.kind = Block::Kind::Image;
                b.rect = QRectF(QPointF(0, 0), page.size);
                b.image = pictureOf(*core, pg, b.rect);
                if (!b.image.isNull()) {
                    page.blocks = {b};
                    page.gutter = -1;
                }
            }
        }
        out.push_back(page);
    }
    // headings: clearly larger than running text, or a short bold line
    const double body = bodySize(out);
    for (Page& page : out)
        for (Block& b : page.blocks) {
            if (b.kind != Block::Kind::Paragraph || b.text.size() > 200 || body <= 0) continue;
            if (b.size >= body * 1.6) b.level = 1;
            else if (b.size >= body * 1.3) b.level = 2;
            else if (b.size >= body * 1.12 || (b.bold && b.size >= body * 0.95 && b.text.size() < 90 && !b.text.endsWith('.')))
                b.level = 3;
            if (b.level) b.kind = Block::Kind::Heading;
        }
    return out;
}

std::function<bool(int)> hiddenLetters(PdfDocument& doc, int pg) {
    auto core = doc.core();
    FPDF_TEXTPAGE tp = core->textPage(pg);
    const QHash<FPDF_PAGEOBJECT, QRectF> clips = clipAreas(core->page(pg));
    const QRectF box = core->geom(pg).box;
    if (!tp) return [](int) { return false; };
    auto test = [tp, clips, box](int i) {
        FS_RECTF r;
        if (!FPDFText_GetLooseCharBox(tp, i, &r)) return false;
        const QPointF m((r.left + r.right) / 2, (r.top + r.bottom) / 2);
        if (!box.isEmpty() && !box.adjusted(-2, -2, 2, 2).contains(m)) return true;
        const auto c = clips.constFind(FPDFText_GetTextObject(tp, i));
        return c != clips.constEnd() && !c->adjusted(-2, -2, 2, 2).contains(m);
    };
    if (clips.isEmpty()) return test;
    // when most of the page would be hidden, the clips are not understood: nothing is hidden
    const int n = FPDFText_CountChars(tp);
    int hidden = 0;
    for (int i = 0; i < n; ++i) hidden += test(i) ? 1 : 0;
    if (hidden > n * 0.75) return [](int) { return false; };
    return test;
}

QVector<Line> pageLines(PdfDocument& doc, int pg) {
    YERIA_PDFIUM_LOCK;
    auto core = doc.core();
    FPDF_TEXTPAGE tp = core->textPage(pg);
    if (!tp) return {};
    const PageGeom geom = core->geom(pg);
    QVector<Line> lines = buildLines(glyphs(tp, geom, core->page(pg)), geom);
    joinIndexes(lines);
    orderLines(lines, geom.viewSize().width());
    return lines;
}

QVector<WordBox> pageWords(PdfDocument& doc, int pg) {
    QVector<WordBox> out;
    YERIA_PDFIUM_LOCK;
    auto core = doc.core();
    FPDF_TEXTPAGE tp = core->textPage(pg);
    if (!tp) return out;
    const PageGeom geom = core->geom(pg);
    QVector<Line> lines = buildLines(glyphs(tp, geom, core->page(pg)), geom);
    orderLines(lines, geom.viewSize().width());
    for (const Line& l : lines) out += l.words;
    return out;
}

double bodySize(const QVector<Page>& pages) {
    QMap<int, qint64> weight;  // half points -> characters
    for (const Page& p : pages)
        for (const Block& b : p.blocks)
            if (b.kind != Block::Kind::Image && b.kind != Block::Kind::Table) weight[int(std::lround(b.size * 2))] += b.text.size();
    int best = 0;
    qint64 bestW = -1;
    for (auto it = weight.cbegin(); it != weight.cend(); ++it)
        if (it.value() > bestW) {
            bestW = it.value();
            best = it.key();
        }
    return best / 2.0;
}

void readingOrder(QVector<Line>& lines, double pageWidth) { orderLines(lines, pageWidth); }

}  // namespace yeria::layout
