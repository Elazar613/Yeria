#include "core/Layout.h"

#include "core/PdfDocument.h"
#include "core/Pdfium.h"
#include "core/TextEdit.h"

#include <QHash>
#include <QRegularExpression>
#include <QTransform>

#include <fpdf_edit.h>
#include <fpdf_text.h>
#include <fpdf_transformpage.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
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

// Old Hebrew fonts (from DOS and early Windows) put the Hebrew letters where the Latin letters
// à..ú are: "ìéòì" is "לעיל". On a page with many of them and few other accented Latin letters,
// they are read as Hebrew (the order on the line is taken from their places, as for any Hebrew).
void hebrewFromOldFonts(QVector<Glyph>& g) {
    // the same old fonts read as Mac text: byte 0xE0 (א) .. 0xFA (ת) in the Mac character set
    static const ushort mac[27] = {0x2021, 0x00B7, 0x201A, 0x201E, 0x2030, 0x00C2, 0x00CA, 0x00C1, 0x00CB, 0x00C8, 0x00CD, 0x00CE, 0x00CF, 0x00CC,
                                   0x00D3, 0x00D4, 0xF8FF, 0x00D2, 0x00DA, 0x00DB, 0x00D9, 0x0131, 0x02C6, 0x02DC, 0x00AF, 0x02D8, 0x02D9};
    auto hebrew = [](ushort u) -> int {  // the Hebrew letter, or 0
        if (u >= 0xE0 && u <= 0xFA) return 0x05D0 + (u - 0xE0);
        for (int k = 0; k < 27; ++k)
            if (mac[k] == u) return 0x05D0 + k;
        return 0;
    };
    int old = 0, latin = 0;
    for (const Glyph& c : g) {
        if (c.s.size() != 1) continue;
        const ushort u = c.s[0].unicode();
        if (hebrew(u)) ++old;
        else if ((u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z')) ++latin;
    }
    // a page of such letters (French or Spanish has far more plain Latin letters than accented ones)
    if (old < 20 || old < latin) return;
    for (Glyph& c : g) {
        if (c.s.size() != 1) continue;
        if (const int h = hebrew(c.s[0].unicode())) c.s = QString(QChar(ushort(h)));
    }
}

// Letters drawn twice or three times in the same place (a fake bold, a shadow, an outline under
// the fill): one of each is kept.
void dropDoubledLetters(QVector<Glyph>& g) {
    // (the copies may be drawn far apart in the file: a whole line, then the line again)
    QVector<Glyph> out;
    out.reserve(g.size());
    QHash<QString, QVector<int>> cells;  // letter + place (in cells of 4 points) -> kept glyphs
    auto key = [](const Glyph& c, int dx, int dy) {
        return c.s + QLatin1Char('|') + QString::number(int(std::floor(c.left / 4)) + dx) + QLatin1Char('|') +
               QString::number(int(std::floor(c.bottom / 4)) + dy);
    };
    for (const Glyph& c : g) {
        bool twin = false;
        const double a = std::max(1e-6, (c.right - c.left) * (c.top - c.bottom));
        for (int dx = -1; dx <= 1 && !twin; ++dx)
            for (int dy = -1; dy <= 1 && !twin; ++dy)
                for (int k : cells.value(key(c, dx, dy))) {
                    const Glyph& o = out[k];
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

QVector<Glyph> glyphs(FPDF_TEXTPAGE tp, const QRectF& box = QRectF(), FPDF_PAGE page = nullptr) {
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
        const QString s = QString::fromUcs4(reinterpret_cast<const char32_t*>(&u), 1);
        if (s.isEmpty() || (s[0].unicode() < 32 && s[0] != '\t')) continue;
        if (s[0].isMark() && !out.isEmpty()) {  // vowel points and accents stay on their letter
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
        Q_UNUSED(oy);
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
        if (g.size > across * 3 || g.size < across * 0.3) g.size = across / 1.15;
        int flags = 0;
        const unsigned long len = FPDFText_GetFontInfo(tp, at, name, sizeof name, &flags);
        const QString fontName = len > 1 ? QString::fromUtf8(name) : QString();
        g.bold = FPDFText_GetFontWeight(tp, at) >= 600 || fontName.contains(QLatin1String("Bold"), Qt::CaseInsensitive) ||
                 fontName.contains(QLatin1String("Black"), Qt::CaseInsensitive);
        g.italic = (flags & (1 << 6)) || fontName.contains(QLatin1String("Italic"), Qt::CaseInsensitive) ||
                   fontName.contains(QLatin1String("Oblique"), Qt::CaseInsensitive);
        if (g.size <= 0) g.size = std::max(1.0, across);
        out.push_back(g);
    }
    if (qEnvironmentVariableIsSet("YERIA_DEBUG_GLYPHS"))
        for (int k = 0; k < std::min<int>(qEnvironmentVariableIntValue("YERIA_DEBUG_GLYPHS"), int(out.size())); ++k)
            fprintf(stderr, "glyph %s U+%04X word %d box %.1f-%.1f x %.1f-%.1f\n", out[k].s.toUtf8().constData(), out[k].s.isEmpty() ? 0 : out[k].s[0].unicode(),
                    out[k].word, out[k].left, out[k].right, out[k].bottom, out[k].top);
    hebrewFromOldFonts(out);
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
        for (const QString& w : l.text.split(' ', Qt::SkipEmptyParts)) l.words.push_back({w, l.rect});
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
            QString visual;
            double prevRight = -1e9, sizeSum = 0, boldW = 0, italicW = 0, count = 0;
            QRectF pdf;
            QHash<int, int> sizes;
            QVector<QPair<QString, QRectF>> vwords;  // visual words with their boxes (PDF space)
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
            l.rtl = textedit::visualLineIsRtl(visual);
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
            for (const QString& w : l.text.split(' ', Qt::SkipEmptyParts)) {
                int found = -1;
                for (int n = 0; n < vwords.size() && found < 0; ++n) {
                    const int idx = l.rtl ? vwords.size() - 1 - n : n;
                    if (!usedWord[idx] && sameWord(vlogical[idx], w)) found = idx;
                }
                if (found >= 0) usedWord[found] = true;
                l.words.push_back({w, found >= 0 ? geom.toView(vwords[found].second) : l.rect});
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

QVector<Block> buildBlocks(const QVector<Line>& lines) {
    QVector<Block> blocks;
    double spacing = 0;       // baseline to baseline in the current block
    double lastBaseline = 0;  // of the current block's last line
    for (const Line& l : lines) {
        QString text = l.text;
        Block::Kind kind = Block::Kind::Paragraph;
        bool ordered = false;
        if (auto m = bulletRe().match(text); m.hasMatch()) {
            kind = Block::Kind::ListItem;
            text = text.mid(m.capturedLength());
        } else if (auto m2 = numberRe().match(text); m2.hasMatch()) {
            kind = Block::Kind::ListItem;
            ordered = true;
            text = text.mid(m2.capturedLength());
        }
        if (!blocks.isEmpty() && kind == Block::Kind::Paragraph) {
            Block& b = blocks.last();
            const double gap = l.baseline - lastBaseline;
            const bool sameStyle = std::abs(l.size - b.size) <= 0.12 * b.size && l.bold == b.bold && l.rtl == b.rtl;
            const bool close = gap > 0.5 * b.size && gap <= 1.8 * b.size && (spacing == 0 || std::abs(gap - spacing) <= 0.35 * spacing);
            const bool overlaps = l.rect.right() > b.rect.left() && l.rect.left() < b.rect.right();
            if (b.kind != Block::Kind::Image && sameStyle && close && overlaps) {
                if (spacing == 0) spacing = gap;
                lastBaseline = l.baseline;
                b.text += ' ' + text;
                b.rect = b.rect.united(l.rect);
                continue;
            }
        }
        Block b;
        b.kind = kind;
        b.ordered = ordered;
        b.text = text;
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
QVector<Block> ruledTables(FPDF_PAGE page, const PageGeom& geom, QVector<Glyph>& gs) {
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
    QHash<int, QVector<int>> groups;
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
        QVector<Glyph> gs = glyphs(tp, geom.box, core->page(pg));
        QVector<Block> tables;
        if (opt.tables) tables = ruledTables(p, geom, gs);
        QVector<Line> lines = buildLines(gs, geom);
        if (opt.tables) tables += textTables(lines);
        orderLines(lines, page.size.width());
        page.blocks = buildBlocks(lines);
        page.blocks += tables;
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
            for (const auto& pic : std::as_const(pictures)) {
                FPDF_PAGEOBJECT o = pic.obj;
                const QRectF vr = pic.rect.intersected(QRectF(QPointF(0, 0), page.size));
                if (vr.isEmpty()) continue;
                if (vr.width() < opt.minImageSize || vr.height() < opt.minImageSize) continue;
                // a scanned page with a recognized (invisible) text layer: the text is the content, the
                // scan is not; a designed page (an invitation) with visible text over a picture keeps it
                const bool scanWithText = hasText && invisibleText > visibleText;
                if (scanWithText && vr.width() * vr.height() > pageArea * 0.8) continue;
                FPDF_BITMAP bmp = FPDFImageObj_GetRenderedBitmap(core->doc, p, o);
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
        std::stable_sort(page.blocks.begin(), page.blocks.end(), [](const Block& a, const Block& b) { return a.rect.top() < b.rect.top() - 2; });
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
    QVector<Line> lines = buildLines(glyphs(tp, geom.box, core->page(pg)), geom);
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
    QVector<Line> lines = buildLines(glyphs(tp, geom.box, core->page(pg)), geom);
    orderLines(lines, geom.viewSize().width());
    for (const Line& l : lines) out += l.words;
    return out;
}

double bodySize(const QVector<Page>& pages) {
    QHash<int, qint64> weight;  // half points -> characters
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
