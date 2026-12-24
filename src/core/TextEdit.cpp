#include "core/TextEdit.h"

#include "core/PageEdit.h"

#include "core/Layout.h"

#include "core/PdfDocument.h"
#include "core/Pdfium.h"
#include "core/Symbols.h"
#include "core/QpdfTools.h"
#include "core/Stamper.h"

#include <QCoreApplication>
#include <QFontDatabase>
#include <QFontMetricsF>
#include <QImage>
#include <QRegularExpression>
#include <QSet>
#include <QTextBoundaryFinder>
#include <QTextLayout>
#include <memory>
#include <QTextOption>

#include <fpdf_edit.h>
#include <fpdf_ppo.h>
#include <fpdf_text.h>
#include <fpdf_transformpage.h>

#include <algorithm>
#include <functional>
#include <cmath>
#include <cstdio>

namespace yeria::textedit {

// ===================================================================== bidi
namespace {

enum Cls { L, R, N };

Cls classOf(QChar c) {
    switch (c.direction()) {
    case QChar::DirR:
    case QChar::DirAL: return R;
    case QChar::DirL:
    case QChar::DirEN:  // numbers keep their left-to-right order inside Hebrew text
    case QChar::DirAN: return L;
    default: return N;
    }
}

struct Run {
    Cls cls;
    QString text;
};

// Splits into grapheme clusters so marks (e.g. Hebrew vowel points) stay on their letter.
QStringList graphemes(const QString& s) {
    QStringList out;
    QTextBoundaryFinder f(QTextBoundaryFinder::Grapheme, s);
    int start = 0;
    for (int pos = f.toNextBoundary(); pos != -1; pos = f.toNextBoundary()) {
        out << s.mid(start, pos - start);
        start = pos;
    }
    return out;
}

QString reversedRtl(const QString& s) {
    QStringList g = graphemes(s);
    std::reverse(g.begin(), g.end());
    QString out;
    for (QString c : g) {
        if (c.size() == 1 && c[0].hasMirrored()) c[0] = c[0].mirroredChar();
        out += c;
    }
    return out;
}

}  // namespace

QString reorder(const QString& s, bool rtlBase) {
    if (s.isEmpty()) return s;
    bool anyRtl = false;
    for (QChar c : s)
        if (classOf(c) == R) anyRtl = true;
    if (!anyRtl && !rtlBase) return s;

    // runs of equal class (a combining mark joins the run of its base letter)
    QVector<Run> runs;
    const QStringList letters = graphemes(s);
    // brackets round Latin words after a Latin word go with them: "מתח Vc [V]" (the Unicode rule of pairs)
    QSet<int> latinPair;
    if (rtlBase) {
        static const QString open = QStringLiteral("([{<"), close = QStringLiteral(")]}>");
        Cls before = R;
        for (int i = 0; i < letters.size(); ++i) {
            const QChar c = letters[i][0];
            const qsizetype kind = open.indexOf(c);
            if (kind >= 0 && before == L) {
                bool latin = false, clean = true;
                for (int k = i + 1; k < letters.size() && clean; ++k) {
                    const QChar x = letters[k][0];
                    if (x == close[kind]) {
                        if (latin) latinPair << i << k;
                        break;
                    }
                    clean = classOf(x) != R && !open.contains(x);
                    latin = latin || (classOf(x) == L && x.isLetter());
                }
            }
            if (c.isLetter() || c.isSurrogate()) before = classOf(c);
        }
    }
    for (int n = 0; n < letters.size(); ++n) {
        const QString& g = letters[n];
        Cls c = latinPair.contains(n) ? L : classOf(g[0]);
        if (!runs.isEmpty() && runs.last().cls == c) runs.last().text += g;
        else runs.push_back({c, g});
    }
    // Numbers are written left to right, but in Hebrew text the signs beside them belong to the Hebrew:
    // "מספר 1: (4 נק')". (As in the Unicode rules: a number after a Latin word goes with that word.)
    auto digits = [](const QString& t) {
        return std::all_of(t.cbegin(), t.cend(), [](QChar c) { return c.direction() == QChar::DirEN || c.direction() == QChar::DirAN; });
    };
    auto onlyOf = [](const QString& t, const QString& set) { return std::all_of(t.cbegin(), t.cend(), [&](QChar c) { return set.contains(c); }); };
    QVector<Run> split;
    for (int i = 0; i < runs.size(); ++i) {
        const bool numBefore = runs[i].cls == N && i > 0 && runs[i - 1].cls == L && digits(runs[i - 1].text.right(1));
        const bool numAfter = runs[i].cls == N && i + 1 < runs.size() && runs[i + 1].cls == L && digits(runs[i + 1].text.left(1));
        // 3.5  1,000  12:30  1/2/2026  10-20: one number
        if (numBefore && numAfter && runs[i].text.size() == 1 && onlyOf(runs[i].text, QStringLiteral(".,:/-+"))) {
            split.push_back({L, runs[i].text});
            continue;
        }
        // 50%  $20: the sign is part of the number
        static const QString units = QStringLiteral("%\u2030#$\u20AA\u20AC\u00A3\u00A5\u00B0");
        QString t = runs[i].text;
        int head = 0, tail = 0;
        while (numBefore && head < t.size() && units.contains(t[head])) ++head;
        while (numAfter && tail < t.size() - head && units.contains(t[t.size() - 1 - tail])) ++tail;
        if (head) split.push_back({L, t.left(head)});
        if (head + tail < t.size()) split.push_back({runs[i].cls, t.mid(head, t.size() - head - tail)});
        if (tail) split.push_back({L, t.right(tail)});
    }
    runs = split;
    QVector<Run> joined;
    for (const Run& r : runs) {
        if (!joined.isEmpty() && joined.last().cls == r.cls) joined.last().text += r.text;
        else joined.push_back(r);
    }
    runs = joined;
    // neutrals take the direction of the strong text around them, else the base direction
    const Cls base = rtlBase ? R : L;
    QVector<Cls> side(runs.size());  // what a run is for the signs beside it
    Cls strong = base;
    for (int i = 0; i < runs.size(); ++i) {
        const bool letters = std::any_of(runs[i].text.cbegin(), runs[i].text.cend(), [](QChar c) { return c.isLetter(); });
        if (runs[i].cls != N && letters) strong = runs[i].cls;
        side[i] = runs[i].cls == L && !letters ? strong : runs[i].cls;
    }
    for (int i = 0; i < runs.size(); ++i) {
        if (runs[i].cls != N) continue;
        const Cls before = i > 0 ? side[i - 1] : base;
        const Cls after = i + 1 < runs.size() ? side[i + 1] : base;
        runs[i].cls = before == after && before != N ? before : base;
    }
    QVector<Run> merged;
    for (const Run& r : runs) {
        if (!merged.isEmpty() && merged.last().cls == r.cls) merged.last().text += r.text;
        else merged.push_back(r);
    }
    QString out;
    if (rtlBase) {
        for (int i = merged.size() - 1; i >= 0; --i) out += merged[i].cls == R ? reversedRtl(merged[i].text) : merged[i].text;
    } else {
        for (const Run& r : merged) out += r.cls == R ? reversedRtl(r.text) : r.text;
    }
    return out;
}

void turnDrawnBrackets(QString& v) {
    static const QString open = QStringLiteral("([{"), close = QStringLiteral(")]}");
    auto filled = [&](int i) { return i >= 0 && i < v.size() && !v[i].isSpace(); };
    for (int i = 0; i < v.size(); ++i) {
        const bool left = filled(i - 1), right = filled(i + 1);
        if (left == right) continue;
        if (const qsizetype k = open.indexOf(v[i]); k >= 0 && left) v[i] = close[k];
        else if (const qsizetype k2 = close.indexOf(v[i]); k2 >= 0 && right) v[i] = open[k2];
    }
}

QString turnBrackets(const QString& logical) {
    static const QString open = QStringLiteral("([{<"), close = QStringLiteral(")]}>");
    QString s = logical;
    auto edge = [&](int i) { return i < 0 || i >= s.size() || !s[i].isLetterOrNumber(); };
    for (int i = 0; i < s.size(); ++i) {
        const int kind = int(close.indexOf(s[i]));
        // ")4 נק'(": closes nothing, stands before a word - and its pair opens nothing, after a word
        if (kind < 0 || !edge(i - 1) || edge(i + 1)) continue;
        int depth = 0;
        for (int k = i - 1; k >= 0 && depth <= 0; --k) depth += s[k] == open[kind] ? 1 : s[k] == close[kind] ? -1 : 0;
        if (depth > 0) continue;  // it does close something
        for (int k = i + 1; k < s.size() && s[k] != close[kind]; ++k)
            if (s[k] == open[kind]) {
                if (!edge(k + 1) || (edge(k - 1) && !s[k - 1].isPunct())) break;
                s[i] = open[kind];
                s[k] = close[kind];
                break;
            }
    }
    // "(P(." and ")P).": two of a kind around a word, only one of them was turned
    for (int kind = 0; kind < open.size(); ++kind)
        for (int i = 0, depth = 0; i < s.size(); ++i) {
            const bool o = s[i] == open[kind], c = s[i] == close[kind];
            if (!o && !c) continue;
            int next = i + 1;
            while (next < s.size() && s[next] != open[kind] && s[next] != close[kind]) ++next;
            const bool around = next < s.size() && s[next] == s[i] && edge(i - 1) && !edge(i + 1) && !edge(next - 1) && edge(next + 1) && next - i < 40;
            if (o && around && s.indexOf(close[kind], next + 1) < 0) s[next] = close[kind];
            else if (c && depth <= 0 && around) s[i] = open[kind];
            depth += s[i] == open[kind] ? 1 : -1;
            depth = std::max(depth, 0);
        }
    return s;
}

bool visualLineIsRtl(const QString& visual) {
    for (int i = visual.size() - 1; i >= 0; --i) {
        Cls c = classOf(visual[i]);
        if (visual[i].direction() == QChar::DirEN || visual[i].direction() == QChar::DirAN) continue;  // digits are weak
        if (c != N) return c == R;
    }
    return false;
}

// ===================================================================== page access
namespace {

struct TextObj {
    int index = -1;
    FPDF_PAGEOBJECT obj = nullptr;
    FPDF_FONT font = nullptr;
    QRectF pdf;   // bounds in PDF user space
    double size = 0;
    FS_MATRIX m{};
    unsigned rgba = 0;
    QString text;  // as stored (visual order)
};

QString objText(FPDF_PAGEOBJECT o, FPDF_TEXTPAGE tp) {
    unsigned long n = FPDFTextObj_GetText(o, tp, nullptr, 0);
    if (n <= 2) return {};
    QVector<ushort> buf(int(n / 2) + 1);
    FPDFTextObj_GetText(o, tp, reinterpret_cast<FPDF_WCHAR*>(buf.data()), n);
    QString s = QString::fromUtf16(reinterpret_cast<const char16_t*>(buf.constData()));
    mendPairs(s);
    return s.remove(QChar(0xFFFE))
        .remove(QChar(0x0002))
        .replace(QChar(0x00AD), QChar('-'));  // PDFium reports some hyphens as soft hyphens
}

QVector<TextObj> textObjects(FPDF_PAGE p, FPDF_TEXTPAGE tp, bool withText = true) {
    QVector<TextObj> out;
    const int n = FPDFPage_CountObjects(p);
    for (int i = 0; i < n; ++i) {
        FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, i);
        if (!o || FPDFPageObj_GetType(o) != FPDF_PAGEOBJ_TEXT) continue;
        TextObj t;
        t.index = i;
        t.obj = o;
        t.font = FPDFTextObj_GetFont(o);
        float l, b, r, tt;
        if (!FPDFPageObj_GetBounds(o, &l, &b, &r, &tt)) continue;
        t.pdf = QRectF(QPointF(l, b), QPointF(r, tt)).normalized();
        float fs = 0;
        FPDFTextObj_GetFontSize(o, &fs);
        FPDFPageObj_GetMatrix(o, &t.m);
        t.size = fs * std::sqrt(std::abs(double(t.m.a) * t.m.d - double(t.m.b) * t.m.c));
        unsigned R = 0, G = 0, B = 0, A = 255;
        FPDFPageObj_GetFillColor(o, &R, &G, &B, &A);
        t.rgba = (R << 24) | (G << 16) | (B << 8) | A;
        if (withText) t.text = objText(o, tp);
        out.push_back(t);
    }
    return out;
}

bool upright(const FS_MATRIX& m) { return std::abs(m.b) < 1e-3 && std::abs(m.c) < 1e-3 && m.a > 0 && m.d > 0; }

QString fontFamily(FPDF_FONT f) {
    char buf[256] = {};
    size_t n = FPDFFont_GetFamilyName(f, buf, sizeof buf);
    QString name = n > 1 ? QString::fromUtf8(buf) : QString();
    if (name.size() > 7 && name[6] == '+') name = name.mid(7);  // subset prefix "ABCDEF+"
    for (const char* suffix : {",Bold", ",Italic", ",BoldItalic", "-Bold", "-Italic", "-BoldItalic", "MT", "PSMT", "-Roman", ",Regular", "-Regular"})
        if (name.endsWith(QLatin1String(suffix))) name.chop(int(strlen(suffix)));
    return name;
}

}  // namespace

TextLine lineAt(PdfDocument& doc, int page, QPointF viewPos, bool anyFont) {
    TextLine line;
    YERIA_PDFIUM_LOCK;
    auto core = doc.core();
    FPDF_PAGE p = core->page(page);
    FPDF_TEXTPAGE tp = core->textPage(page);
    if (!p || !tp) return line;
    const PageGeom g = core->geom(page);
    QVector<TextObj> objs = textObjects(p, tp, false);  // text is read only where needed (it is the slow part)
    int hit = -1;
    double bestArea = 1e18;
    for (int i = 0; i < objs.size(); ++i) {
        QRectF v = g.toView(objs[i].pdf);
        if (!v.adjusted(-1.5, -1.5, 1.5, 1.5).contains(viewPos)) continue;
        objs[i].text = objText(objs[i].obj, tp);
        if (objs[i].text.trimmed().isEmpty()) continue;
        double area = v.width() * v.height();
        if (area < bestArea) {
            bestArea = area;
            hit = i;
        }
    }
    if (hit < 0) return line;
    const TextObj& h = objs[hit];

    // the clicked object's neighbours on the same baseline, in the same style
    QVector<const TextObj*> same;
    for (const TextObj& t : objs) {
        if (&t != &h && !(upright(h.m) && upright(t.m))) continue;
        if (std::abs(t.m.f - h.m.f) > 0.5) continue;
        if (anyFont ? std::abs(t.size - h.size) > 0.25 * h.size : (t.font != h.font || std::abs(t.size - h.size) > 0.05 || t.rgba != h.rgba))
            continue;
        same.push_back(&t);
    }
    std::sort(same.begin(), same.end(), [](const TextObj* a, const TextObj* b) { return a->pdf.left() < b->pdf.left(); });
    int at = int(std::find(same.begin(), same.end(), &h) - same.begin());
    const double maxGap = h.size * 1.2;
    int first = 0, last = int(same.size()) - 1;
    double reach = -1e18;  // how far to the right the pieces so far go (a space drawn inside a word does not end it)
    for (int i = 0; i < same.size(); ++i) {
        if (i > 0 && same[i]->pdf.left() - reach >= maxGap) {
            if (i > at) {
                last = i - 1;
                break;
            }
            first = i;
        }
        reach = std::max(reach, same[i]->pdf.right());
    }

    QString visual;
    QRectF pdfRect;
    for (int i = first; i <= last; ++i) {
        TextObj* t = const_cast<TextObj*>(same[i]);
        if (t->text.isEmpty()) t->text = objText(t->obj, tp);
        if (i > first) {
            const double gap = t->pdf.left() - same[i - 1]->pdf.right();
            if (gap > h.size * 0.25 && !visual.endsWith(' ') && !t->text.startsWith(' ')) visual += ' ';
        }
        visual += t->text;
        pdfRect = pdfRect.isNull() ? t->pdf : pdfRect.united(t->pdf);
        line.objects << t->index;
    }
    // Word breaks come from PDFium's text layer (it knows the glyph advances, so letters drawn
    // as separate objects are not mistaken for words); the order comes from the positions on
    // the page (PDFium's own reading order is unreliable for mixed Hebrew/English lines).
    {
        const double mid = (pdfRect.top() + pdfRect.bottom()) / 2, half = std::max(1.0, pdfRect.height() / 4);
        struct Glyph { double x, l, r, b, t; QString s, stored; FPDF_PAGEOBJECT o; };
        QVector<QVector<Glyph>> words(1);
        const int n = FPDFText_CountChars(tp);
        SymbolReader symbols(p, [g](const QRectF& r) { return g.toView(r).normalized(); });
        QVector<Glyph> points;
        bool afterPoint = false;
        for (int i = 0; i < n; ++i) {
            QChar c(ushort(FPDFText_GetUnicode(tp, i)));
            if (c.unicode() == 0x00AD) c = QChar('-');
            double l, r, b, t;
            const bool box = FPDFText_GetCharBox(tp, i, &l, &r, &b, &t) && r > l;
            const double cx = (l + r) / 2, cy = (b + t) / 2;
            // on the line: by the baseline the letter stands on (a comma or a quote mark sits low or
            // high, so the middle of its box is far from the middle of the line)
            double ox = 0, oy = 0;
            const bool origin = FPDFText_GetCharOrigin(tp, i, &ox, &oy);
            const bool onBaseline = origin ? std::abs(oy - h.m.f) < std::max(1.0, h.size * 0.3) : (cy > mid - half && cy < mid + half);
            const bool inLine = box && onBaseline && cx > pdfRect.left() - 1 && cx < pdfRect.right() + 1;
            if (c.isSpace() || FPDFText_IsGenerated(tp, i) == 1 || !inLine || c.unicode() < 32) {
                if (!words.last().isEmpty()) words.push_back({});
                continue;
            }
            const QChar sign(ushort(symbols.read(tp, i, c.unicode())));  // an ohm sign that is stored as "X"
            if (sign != c && SymbolReader::isPoint(sign.unicode())) {  // a point drawn as a letter of its own
                points.push_back({cx, l, r, b, t, QString(sign), QString(c), FPDFText_GetTextObject(tp, i)});
                afterPoint = true;
                continue;
            }
            if (afterPoint && words.size() > 1 && words.last().isEmpty() && std::abs(l - words[words.size() - 2].last().r) < h.size * 0.12) words.removeLast();
            afterPoint = false;
            if (c.isMark() && !words.last().isEmpty()) {  // vowel points stay on their letter
                words.last().last().s += sign;
                words.last().last().stored += c;
            } else words.last().push_back({cx, l, r, b, t, QString(sign), QString(c), FPDFText_GetTextObject(tp, i)});
        }
        for (const Glyph& pt : std::as_const(points)) {
            Glyph* best = nullptr;
            for (auto& w : words)
                for (Glyph& gl : w)
                    if (!best || std::abs(gl.x - pt.x) < std::abs(best->x - pt.x)) best = &gl;
            if (!best) continue;
            best->s += pt.s;
            best->stored += pt.stored;
        }
        // Formula editors draw letters that stand far apart as one piece: "=" and "=" of "R = 2, R = 8".
        // They are not one word when other letters stand between them.
        {
            QVector<double> all;
            for (const auto& w : std::as_const(words))
                for (const Glyph& gl : w) all << gl.x;
            std::sort(all.begin(), all.end());
            QVector<QVector<Glyph>> apart;
            for (auto& w : words) {
                std::sort(w.begin(), w.end(), [](const Glyph& a, const Glyph& b) { return a.x < b.x; });
                QVector<Glyph> piece;
                for (const Glyph& gl : std::as_const(w)) {
                    if (!piece.isEmpty() && gl.l - piece.last().r > h.size * 0.2) {
                        const auto next = std::upper_bound(all.cbegin(), all.cend(), piece.last().x + 0.01);
                        if (next != all.cend() && *next < gl.x - 0.01) {
                            apart << piece;
                            piece.clear();
                        }
                    }
                    piece << gl;
                }
                if (!piece.isEmpty()) apart << piece;
            }
            words = apart;
        }
        struct Word { double x; QString s, stored; QRectF box; QVector<int> objects; };
        QVector<Word> placed;
        for (auto& w : words) {
            if (w.isEmpty()) continue;
            std::sort(w.begin(), w.end(), [](const Glyph& a, const Glyph& b) { return a.x < b.x; });
            QString s, stored;
            QRectF box;
            QVector<int> from;
            for (const Glyph& gl : w) {
                s += gl.s;
                stored += gl.stored;
                for (int i = first; i <= last; ++i)
                    if (same[i]->obj == gl.o && !from.contains(same[i]->index)) from << same[i]->index;
                const QRectF gb(QPointF(gl.l, gl.b), QPointF(gl.r, gl.t));
                box = box.isNull() ? gb.normalized() : box.united(gb.normalized());
            }
            placed.push_back({w.first().x, s, stored, box, from});
        }
        std::sort(placed.begin(), placed.end(), [](const Word& a, const Word& b) { return a.x < b.x; });
        QStringList parts, storedParts;
        QVector<QRectF> boxes;
        QVector<QVector<int>> drawnBy;
        for (const Word& pw : placed) {
            parts << pw.s;
            storedParts << pw.stored;
            boxes << pw.box;
            drawnBy << pw.objects;
        }
        const QString fromLayer = parts.join(' ');
        // same letters (in any order: objects may report right-to-left words either way);
        // invisible direction marks (Word puts them around punctuation) do not count
        static const QRegularExpression marks(QStringLiteral("[\\s\\x{200E}\\x{200F}\\x{202A}-\\x{202E}\\x{2066}-\\x{2069}\\x{061C}]"));
        QString a = storedParts.join(QString()), b = visual;
        a.remove(marks);
        b.remove(marks);
        std::sort(a.begin(), a.end());
        std::sort(b.begin(), b.end());
        if (qEnvironmentVariableIsSet("YERIA_DEBUG_TEXTEDIT"))
            fprintf(stderr, "lineAt: objects=[%s] layer=[%s] n=%d\n", visual.toUtf8().constData(), fromLayer.toUtf8().constData(), int(line.objects.size()));
        if (!fromLayer.isEmpty() && a == b) {
            visual = fromLayer;
            line.wordRects = boxes;
            line.wordObjects = drawnBy;
        }
    }
    line.page = page;
    line.rtl = visualLineIsRtl(visual);
    if (!line.rtl) {  // "I - final current": a Hebrew line that begins, at the right, with a sign
        int he = 0, la = 0;
        for (QChar c : std::as_const(visual)) {
            const auto d = c.direction();
            if (d == QChar::DirR || d == QChar::DirAL) ++he;
            else if (d == QChar::DirL && c.isLetter()) ++la;
        }
        line.rtl = he > 2 * la;
    }
    if (line.rtl) turnDrawnBrackets(visual);
    line.text = reorder(visual, line.rtl).trimmed();
    if (line.rtl) line.text = turnBrackets(line.text);
    line.viewRect = g.toView(pdfRect);
    line.baselineY = g.toView(QPointF(h.m.e, h.m.f)).y();
    line.fontSize = h.size;
    line.color = QColor(int(h.rgba >> 24), int((h.rgba >> 16) & 255), int((h.rgba >> 8) & 255));
    line.fontFamily = fontFamily(h.font);
    const int flags = FPDFFont_GetFlags(h.font);
    line.serif = flags & (1 << 1);
    line.italic = flags & (1 << 6);
    auto isBold = [](FPDF_FONT f) {
        char base[256] = {};
        FPDFFont_GetBaseFontName(f, base, sizeof base);  // "OpenSansHebrewBold": the family name has no "Bold"
        // Qt and wkhtmltopdf name the weight at the end: "Arial-0-700"
        static const QRegularExpression weight(QStringLiteral("-\\d+-(\\d{3})$"));
        const auto m = weight.match(QLatin1String(base));
        if (m.hasMatch()) return m.captured(1).toInt() >= 600;
        return FPDFFont_GetWeight(f) >= 600 || QLatin1String(base).contains(QLatin1String("Bold"), Qt::CaseInsensitive) ||
               fontFamily(f).contains(QLatin1String("Bold"), Qt::CaseInsensitive);
    };
    // bold when most of the line is (a bold word in a plain line does not make the line bold)
    double boldWidth = 0, allWidth = 0;
    for (int i = first; i <= last; ++i) {
        allWidth += same[i]->pdf.width();
        if (isBold(same[i]->font)) boldWidth += same[i]->pdf.width();
    }
    line.bold = allWidth > 0 ? boldWidth > allWidth / 2 : isBold(h.font);
    return line;
}

// ===================================================================== editing
namespace {

QString tr(const char* s) { return QCoreApplication::translate("TextEdit", s); }

std::u16string wide(const QString& s) { return std::u16string(reinterpret_cast<const char16_t*>(s.utf16()), size_t(s.size())); }

// The letters each font already shows on the page. A sign counts as what it looks like, and is written
// with the letter it is stored as (an ohm sign of a formula font may be its "X").
struct FontLetters {
    QHash<FPDF_FONT, QSet<QChar>> have;
    QHash<FPDF_FONT, QHash<QChar, QChar>> storedAs;
    QString stored(FPDF_FONT font, QString text) const {
        const auto it = storedAs.constFind(font);
        if (it != storedAs.constEnd())
            for (QChar& c : text) c = it->value(c, c);
        for (QChar& c : text)
            if (QStringLiteral("()[]{}").contains(c) && SymbolReader::bracketIsTurned(font, c.unicode())) c = c.mirroredChar();
        return text;
    }
};
FontLetters fontLetters(FPDF_PAGE page, const PageGeom& g, FPDF_TEXTPAGE tp, const QVector<TextObj>& all) {
    FontLetters out;
    QSet<QPair<FPDF_FONT, QChar>> lying;
    for (const TextObj& t : all)
        for (QChar c : t.text) out.have[t.font].insert(c);
    SymbolReader symbols(page, [g](const QRectF& r) { return g.toView(r).normalized(); });
    const int n = FPDFText_CountChars(tp);
    for (int i = 0; i < n; ++i) {
        const unsigned u = FPDFText_GetUnicode(tp, i);
        const char32_t s = u > ' ' && (u < 0xD800 || u >= 0xE000) ? symbols.read(tp, i, u) : u;
        if (s == u) continue;
        if (QChar(ushort(s)).isDigit() && QChar(ushort(u)).isDigit()) {  // a "4" that is said to be a "1" cannot be asked for by a name
            FPDF_PAGEOBJECT o = FPDFText_GetTextObject(tp, i);
            lying.insert({o ? FPDFTextObj_GetFont(o) : nullptr, QChar(ushort(s))});
            continue;
        }
        FPDF_PAGEOBJECT o = FPDFText_GetTextObject(tp, i);
        FPDF_FONT font = o ? FPDFTextObj_GetFont(o) : nullptr;
        out.storedAs[font].insert(QChar(ushort(s)), QChar(ushort(u)));
        out.have[font].insert(QChar(ushort(s)));
    }
    for (auto f = out.storedAs.cbegin(); f != out.storedAs.cend(); ++f)
        for (auto it = f->cbegin(); it != f->cend(); ++it)
            if (!f->contains(it.value())) out.have[f.key()].remove(it.value());  // (its "X" is not an X)
    for (const auto& l : std::as_const(lying)) out.have[l.first].remove(l.second);
    return out;
}

// Tries `visual` with the object's own font. This changes the object in memory: the caller
// reloads the page afterwards (PdfCore::closePage), which discards the trial.
bool fitsOwnFont(FPDF_PAGE p, FPDF_PAGEOBJECT o, FPDF_FONT font, const FontLetters& all, const QString& visual) {
    if (FPDFFont_GetIsEmbedded(font)) {  // embedded fonts are usually subsets: only glyphs already used are there
        const QSet<QChar> have = all.have.value(font);
        for (QChar c : visual)
            if (c != ' ' && !have.contains(c)) return false;  // words are placed apart, no space glyph needed
    }
    QString letters = all.stored(font, visual);
    letters.remove(' ');
    std::u16string w = wide(letters);
    if (!FPDFText_SetText(o, reinterpret_cast<FPDF_WIDESTRING>(w.c_str()))) return false;
    FPDF_TEXTPAGE tp = FPDFText_LoadPage(p);
    QString after = objText(o, tp);
    FPDFText_ClosePage(tp);
    // compare the letters only: the text layer may report right-to-left text in another order
    std::sort(after.begin(), after.end());
    std::sort(letters.begin(), letters.end());
    return after == letters;
}

void removeObjects(PageEdit& edit, QVector<int> indices) {
    std::sort(indices.begin(), indices.end(), std::greater<int>());
    indices.erase(std::unique(indices.begin(), indices.end()), indices.end());  // an index twice would remove another object
    for (int i : indices) edit.remove(FPDFPage_GetObject(edit.page(), i));
}

struct WordStyle {
    FPDF_FONT font = nullptr;
    float fs = 12;
    FS_MATRIX m{};
    unsigned R = 0, G = 0, B = 0, A = 255;
    FPDF_TEXT_RENDERMODE mode = FPDF_TEXTRENDERMODE_UNKNOWN;
};

WordStyle styleOf(FPDF_PAGEOBJECT o) {
    WordStyle st;
    st.font = FPDFTextObj_GetFont(o);
    FPDFTextObj_GetFontSize(o, &st.fs);
    FPDFPageObj_GetMatrix(o, &st.m);
    FPDFPageObj_GetFillColor(o, &st.R, &st.G, &st.B, &st.A);
    st.mode = FPDFTextObj_GetTextRenderMode(o);
    return st;
}

// Replaces the line's objects with one text object per word (visual order, left to right),
// about a space apart, so the font needs no space glyph. Right-to-left lines keep their right
// edge, left-to-right lines their left edge.
void placeWords(FPDF_DOCUMENT d, PageEdit& edit, const WordStyle& st, const QString& visual, const TextLine& line, const QRectF& oldPdf,
                bool removeOld = true) {
    const double scaleX = std::sqrt(double(st.m.a) * st.m.a + double(st.m.b) * st.m.b);
    const double em = st.fs * scaleX;
    // advance widths from the font (in page units); PDFium measures word gaps from them
    auto advance = [&](QChar c) {
        float w = 0;
        return FPDFFont_GetGlyphWidth(st.font, c.unicode(), st.fs, &w) ? double(w) * scaleX : -1.0;
    };
    double space = advance(' ');
    if (space < 0.15 * em || space > 0.6 * em) space = 0.278 * em;
    QVector<FPDF_PAGEOBJECT> made;
    double x = st.m.e, left = 1e9, right = -1e9;
    for (const QString& word : visual.split(' ', Qt::SkipEmptyParts)) {
        FPDF_PAGEOBJECT o = FPDFPageObj_CreateTextObj(d, st.font, st.fs);
        if (!o) continue;
        std::u16string w = wide(word);
        FPDFText_SetText(o, reinterpret_cast<FPDF_WIDESTRING>(w.c_str()));
        FS_MATRIX wm = st.m;
        wm.e = float(x);
        FPDFPageObj_SetMatrix(o, &wm);
        FPDFPageObj_SetFillColor(o, st.R, st.G, st.B, st.A);
        if (st.mode != FPDF_TEXTRENDERMODE_UNKNOWN) FPDFTextObj_SetTextRenderMode(o, st.mode);
        float l, b, r, t;
        if (FPDFPageObj_GetBounds(o, &l, &b, &r, &t)) {
            left = std::min(left, double(l));
            right = std::max(right, double(r));
            double adv = 0;
            for (QChar c : word) adv += std::max(0.0, advance(c));
            const double ink = r - x;
            // trust the font's advance unless it is clearly off (then: ink plus a little)
            x = (adv > ink * 0.8 && adv < ink * 3 + em) ? x + adv + space : r + space + 0.05 * em;
        }
        made << o;
    }
    if (removeOld) removeObjects(edit, line.objects);
    const double dx = made.isEmpty() ? 0 : line.rtl ? oldPdf.right() - right : oldPdf.left() - left;
    // as many words as before: each word stays where it was (a changed digit does not move the
    // words after it, and cells of a table on the same line keep their columns), lined up on its
    // reading side; otherwise the words are set a space apart from the line's start
    const bool inPlace = made.size() == line.wordRects.size() && !made.isEmpty();
    for (int i = 0; i < made.size(); ++i) {
        double shift = dx;
        float l, b, r, t;
        if (inPlace && FPDFPageObj_GetBounds(made[i], &l, &b, &r, &t)) {
            const QRectF& was = line.wordRects[i];
            shift = line.rtl ? was.right() - r : was.left() - l;
        }
        if (std::abs(shift) > 0.01) FPDFPageObj_Transform(made[i], 1, 0, 0, 1, shift, 0);
    }
    if (line.rtl) std::reverse(made.begin(), made.end());  // content in reading order, as text extractors expect
    for (FPDF_PAGEOBJECT o : made) FPDFPage_InsertObject(edit.page(), o);
}

// The installed font closest to the line's own font.
QString findInstalled(const QString& pdfName) {
    if (pdfName.isEmpty()) return {};
    if (QFontDatabase::hasFamily(pdfName)) return pdfName;
    auto bare = [](const QString& s) {
        QString o;
        for (QChar c : s)
            if (c.isLetterOrNumber()) o += c.toLower();
        return o;
    };
    static QHash<QString, QString> known;  // a PDF writes the names without spaces
    if (known.isEmpty())
        for (const QString& f : QFontDatabase::families()) known.insert(bare(f), f);
    QString n = bare(pdfName);
    if (auto it = known.constFind(n); it != known.constEnd()) return *it;
    // without the style, which is set apart
    static const char* styles[] = {"regular", "roman", "bold", "italic", "oblique", "light", "medium", "semibold", "demibold", "extrabold", "black", "book", "psmt", "mt", "ps"};
    for (bool more = true; more;) {
        more = false;
        for (const char* st : styles)
            if (n.size() > int(strlen(st)) + 2 && n.endsWith(QLatin1String(st))) {
                n.chop(int(strlen(st)));
                if (auto it = known.constFind(n); it != known.constEnd()) return *it;
                more = true;
                break;
            }
    }
    return {};
}

QFont similarFont(const TextLine& line) {
    // not installed: Arial for Arial and Helvetica, Times for a serif font, and Segoe UI (in every
    // Windows, Hebrew included) for the modern sans fonts of web pages and forms (Open Sans, Heebo,
    // Assistant, Rubik ...), which Arial's heavy Hebrew letters do not resemble
    const QString fam = line.fontFamily;
    const bool arialLike = fam.contains(QLatin1String("Arial"), Qt::CaseInsensitive) || fam.contains(QLatin1String("Helvetica"), Qt::CaseInsensitive);
    const QString own = findInstalled(fam);
    QFont font(!own.isEmpty()                                                    ? own
               : line.serif || fam.contains(QLatin1String("Times"), Qt::CaseInsensitive) ? QStringLiteral("Times New Roman")
               : !arialLike && QFontDatabase::hasFamily(QStringLiteral("Segoe UI"))      ? QStringLiteral("Segoe UI")
                                                                                         : QStringLiteral("Arial"));
    font.setBold(line.bold);
    font.setItalic(line.italic);
    return font;
}

// Font metrics in points (a 72 dpi device: one pixel per point).
QFontMetricsF pointMetrics(QFont font, double size);

// An installed font in place of the document's (which is not installed) draws its letters taller or
// shorter at the same size - Arial's Hebrew letters are much taller than Open Sans Hebrew's. The
// factor that draws them as tall as the page's own letters (measured on the line's words).
double inkScale(const TextLine& line, const QFont& font) {
    if (!findInstalled(line.fontFamily).isEmpty() || line.wordRects.isEmpty()) return 1.0;
    const QStringList words = logicalToVisual(line.text, line.rtl).split(' ', Qt::SkipEmptyParts);
    if (words.size() != line.wordRects.size()) return 1.0;
    const QFontMetricsF fm = pointMetrics(font, line.fontSize);
    QVector<double> r;
    for (int i = 0; i < words.size(); ++i) {
        const double want = line.wordRects[i].height(), got = fm.tightBoundingRect(words[i]).height();
        if (want > 1 && got > 1) r << want / got;
    }
    if (r.isEmpty()) return 1.0;
    std::sort(r.begin(), r.end());
    if (qEnvironmentVariableIsSet("YERIA_DEBUG_TEXTEDIT"))
        for (int i = 0; i < words.size(); ++i)
            fprintf(stderr, "ink [%s] page %.2f font %.2f\n", words[i].toUtf8().constData(), line.wordRects[i].height(), fm.tightBoundingRect(words[i]).height());
    return std::clamp(r[r.size() / 2], 0.7, 1.15);
}

// Font metrics in points (a 72 dpi device: one pixel per point).
QFontMetricsF pointMetrics(QFont font, double size) {
    static QImage probe = [] {
        QImage img(1, 1, QImage::Format_ARGB32);
        img.setDotsPerMeterX(int(std::lround(72 / 0.0254)));
        img.setDotsPerMeterY(int(std::lround(72 / 0.0254)));
        return img;
    }();
    font.setPointSizeF(size);
    return QFontMetricsF(font, &probe);
}

// Text drawn letter by letter (no joining or mark placement), so it can be stored as plain text.
bool simpleScript(const QString& s) {
    for (QChar c : s) {
        if (c.isMark()) return false;
        switch (c.script()) {
        case QChar::Script_Common:
        case QChar::Script_Inherited:
        case QChar::Script_Latin:
        case QChar::Script_Hebrew:
        case QChar::Script_Cyrillic:
        case QChar::Script_Greek: break;
        default: return false;
        }
    }
    return true;
}

// A new path that looks like another one
FPDF_PAGEOBJECT copyOfPath(FPDF_PAGEOBJECT o) {
    FPDF_PAGEOBJECT n = nullptr;
    const int count = FPDFPath_CountSegments(o);
    float x[3], y[3];
    int bezier = 0;
    for (int i = 0; i < count; ++i) {
        FPDF_PATHSEGMENT s = FPDFPath_GetPathSegment(o, i);
        float px = 0, py = 0;
        if (!FPDFPathSegment_GetPoint(s, &px, &py)) continue;
        const int type = FPDFPathSegment_GetType(s);
        if (!n) {
            n = FPDFPageObj_CreateNewPath(px, py);
            if (!n) return nullptr;
        } else if (type == FPDF_SEGMENT_MOVETO) FPDFPath_MoveTo(n, px, py);
        else if (type == FPDF_SEGMENT_LINETO) FPDFPath_LineTo(n, px, py);
        else if (type == FPDF_SEGMENT_BEZIERTO) {
            x[bezier] = px;
            y[bezier] = py;
            if (++bezier == 3) {
                FPDFPath_BezierTo(n, x[0], y[0], x[1], y[1], x[2], y[2]);
                bezier = 0;
            }
        }
        if (FPDFPathSegment_GetClose(s)) FPDFPath_Close(n);
    }
    if (!n) return nullptr;
    unsigned r = 0, g = 0, b = 0, a = 255;
    if (FPDFPageObj_GetFillColor(o, &r, &g, &b, &a)) FPDFPageObj_SetFillColor(n, r, g, b, a);
    if (FPDFPageObj_GetStrokeColor(o, &r, &g, &b, &a)) FPDFPageObj_SetStrokeColor(n, r, g, b, a);
    float width = 1;
    if (FPDFPageObj_GetStrokeWidth(o, &width)) FPDFPageObj_SetStrokeWidth(n, width);
    FPDFPageObj_SetLineCap(n, FPDFPageObj_GetLineCap(o));
    FPDFPageObj_SetLineJoin(n, FPDFPageObj_GetLineJoin(o));
    int fill = FPDF_FILLMODE_NONE;
    FPDF_BOOL stroke = 0;
    if (FPDFPath_GetDrawMode(o, &fill, &stroke)) FPDFPath_SetDrawMode(n, fill, stroke);
    FS_MATRIX m{1, 0, 0, 1, 0, 0};
    if (FPDFPageObj_GetMatrix(o, &m)) FPDFPageObj_SetMatrix(n, &m);
    return n;
}

// The brackets as they are drawn. PDFium reports a bracket among Hebrew letters as its mirror image, so
// they are read alone: every other letter is taken off the page first. By place (twentieths of a point).
QHash<QPair<int, int>, QChar> drawnBrackets(FPDF_DOCUMENT d) {
    QHash<QPair<int, int>, QChar> out;
    FPDF_PAGE p = FPDF_LoadPage(d, 0);
    if (!p) return out;
    auto eachLetter = [p](const std::function<void(FPDF_PAGEOBJECT, QChar, double, double)>& fn) {
        FPDF_TEXTPAGE tp = FPDFText_LoadPage(p);
        const int n = tp ? FPDFText_CountChars(tp) : 0;
        for (int i = 0; i < n; ++i) {
            double x = 0, y = 0;
            FPDF_PAGEOBJECT o = FPDFText_GetTextObject(tp, i);
            if (o && FPDFText_IsGenerated(tp, i) != 1 && FPDFText_GetCharOrigin(tp, i, &x, &y)) fn(o, QChar(ushort(FPDFText_GetUnicode(tp, i))), x, y);
        }
        if (tp) FPDFText_ClosePage(tp);
    };
    QSet<FPDF_PAGEOBJECT> others;
    bool any = false;
    eachLetter([&](FPDF_PAGEOBJECT o, QChar c, double, double) {
        if (c.hasMirrored()) any = true;
        else others << o;
    });
    if (any) {
        for (int i = FPDFPage_CountObjects(p) - 1; i >= 0; --i) {
            FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, i);
            if (others.contains(o) && FPDFPage_RemoveObject(p, o)) FPDFPageObj_Destroy(o);
        }
        eachLetter([&](FPDF_PAGEOBJECT, QChar c, double x, double y) { out.insert({int(std::lround(x * 20)), int(std::lround(y * 20))}, c); });
    }
    FPDF_ClosePage(p);
    return out;
}

// Typesets with Qt (bidi, shaping; only the letters used are embedded) into a scratch PDF and
// puts the result on the page: as ordinary, editable text when `editable`, else as a drawing.
// `remove` are the objects being replaced. The caller has taken the undo checkpoint.
bool placeTypeset(PdfDocument& doc, int page, const StampItem& item, const QVector<int>& remove, bool editable) {
    // fresh font names: PDFium matches fonts by name when it writes the page
    const QByteArray tmp = qpdftools::uniqueFontNames(paintToPdf({item}));
    if (tmp.isEmpty()) return false;
    YERIA_PDFIUM_LOCK;
    PageEdit edit(doc, page, remove.isEmpty());
    auto core = doc.core();
    FPDF_DOCUMENT src = FPDF_LoadMemDocument64(tmp.constData(), size_t(tmp.size()), nullptr);
    if (!src) return false;
    const int scratch = FPDF_GetPageCount(core->doc);
    const bool imported = FPDF_ImportPages(core->doc, src, "1", scratch);
    const auto brackets = editable ? drawnBrackets(src) : QHash<QPair<int, int>, QChar>();
    FPDF_CloseDocument(src);
    if (!imported) return false;
    FPDF_PAGE sp = FPDF_LoadPage(core->doc, scratch);
    FPDF_PAGE target = edit.page();
    if (!sp || !target) {
        if (sp) FPDF_ClosePage(sp);
        FPDFPage_Delete(core->doc, scratch);
        return false;
    }
    double m[6];
    core->geom(page).stampMatrix(item.viewRect, m);
    removeObjects(edit, remove);
    if (editable) {
        // New text objects in the typeset font. (Objects moved over as they are would keep the
        // scratch page's font resource names, which can collide with the page's own fonts.)
        // Each object's letters in drawing order = sorted by position on the scratch page.
        QHash<FPDF_PAGEOBJECT, QVector<QPair<double, QString>>> glyphs;
        QHash<FPDF_PAGEOBJECT, double> baselines;
        FPDF_TEXTPAGE stp = FPDFText_LoadPage(sp);
        const int nc = stp ? FPDFText_CountChars(stp) : 0;
        for (int i = 0; i < nc; ++i) {
            if (FPDFText_IsGenerated(stp, i) == 1) continue;
            FPDF_PAGEOBJECT o = FPDFText_GetTextObject(stp, i);
            QChar c(ushort(FPDFText_GetUnicode(stp, i)));
            double x, y;  // the origin: spaces have no box
            if (!o || c.unicode() < 32 || !FPDFText_GetCharOrigin(stp, i, &x, &y)) continue;
            if (c.hasMirrored()) c = brackets.value({int(std::lround(x * 20)), int(std::lround(y * 20))}, c);
            glyphs[o].push_back({x, QString(c)});
            baselines[o] = y;
            if (qEnvironmentVariableIsSet("YERIA_DEBUG_TEXTEDIT"))
                fprintf(stderr, "  glyph obj=%p x=%.2f c=%s gen=%d\n", static_cast<void*>(o), x, QString(c).toUtf8().constData(), FPDFText_IsGenerated(stp, i));
        }
        if (stp) FPDFText_ClosePage(stp);
        const int n = FPDFPage_CountObjects(sp);
        for (int i = 0; i < n; ++i) {
            FPDF_PAGEOBJECT o = FPDFPage_GetObject(sp, i);
            if (FPDFPageObj_GetType(o) != FPDF_PAGEOBJ_TEXT || !glyphs.contains(o)) continue;
            auto g = glyphs.value(o);
            std::sort(g.begin(), g.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
            const WordStyle st = styleOf(o);
            const double scaleX = std::sqrt(double(st.m.a) * st.m.a + double(st.m.b) * st.m.b);
            const double em = st.fs * scaleX;
            // Qt positions glyphs itself (word gaps, kerning). A new piece starts wherever a glyph
            // is not where the font's advance would put it, so those positions are kept.
            auto flush = [&](const QString& text, double x0) {
                if (text.isEmpty()) return;
                FPDF_PAGEOBJECT nobj = FPDFPageObj_CreateTextObj(core->doc, st.font, st.fs);
                if (!nobj) return;
                std::u16string w = wide(text);
                FPDFText_SetText(nobj, reinterpret_cast<FPDF_WIDESTRING>(w.c_str()));
                FS_MATRIX wm = st.m;
                wm.e = float(x0);
                wm.f = float(baselines.value(o, st.m.f));
                FPDFPageObj_SetMatrix(nobj, &wm);
                FPDFPageObj_SetFillColor(nobj, st.R, st.G, st.B, st.A);
                FPDFPageObj_Transform(nobj, m[0], m[1], m[2], m[3], m[4], m[5]);
                FPDFPage_InsertObject(target, nobj);
            };
            QString piece;
            double x0 = 0, expect = 0;
            // pieces of right-to-left words are written in reading order (right to left), or a
            // text extractor would read spaced-out letters backwards, with spaces between them
            QVector<QPair<QString, double>> pieces;
            int rtlLetters = 0;
            for (const auto& gl : g) {
                if (!piece.isEmpty() && std::abs(gl.first - expect) > 0.05 * em) {
                    pieces.push_back({piece, x0});
                    piece.clear();
                }
                if (piece.isEmpty()) x0 = gl.first;
                piece += gl.second;
                const auto dir = gl.second[0].direction();
                if (dir == QChar::DirR || dir == QChar::DirAL) ++rtlLetters;
                float adv = 0;
                expect = gl.first + (FPDFFont_GetGlyphWidth(st.font, gl.second[0].unicode(), st.fs, &adv) ? adv * scaleX : 0.5 * em);
            }
            if (!piece.isEmpty()) pieces.push_back({piece, x0});
            if (rtlLetters * 2 > int(g.size())) std::reverse(pieces.begin(), pieces.end());
            for (const auto& pc : pieces) flush(pc.first, pc.second);
        }
        // drawn lines (an underline): made anew. (An object moved over remembers the content it came
        // from, and PDFium would write it among the old content of the page, not with the new objects.)
        for (int i = FPDFPage_CountObjects(sp) - 1; i >= 0; --i) {
            FPDF_PAGEOBJECT o = FPDFPage_GetObject(sp, i);
            if (FPDFPageObj_GetType(o) != FPDF_PAGEOBJ_PATH) continue;
            if (FPDF_PAGEOBJECT line = copyOfPath(o)) {
                FPDFPageObj_Transform(line, m[0], m[1], m[2], m[3], m[4], m[5]);
                FPDFPage_InsertObject(target, line);
            }
        }
        FPDF_ClosePage(sp);
        FPDFPage_Delete(core->doc, scratch);
    } else {
        // Shaped scripts (Arabic, vowel points ...): placed as a drawing, exactly as Qt shaped it.
        FPDF_ClosePage(sp);
        FPDFPage_Delete(core->doc, scratch);
        FPDF_DOCUMENT src2 = FPDF_LoadMemDocument64(tmp.constData(), size_t(tmp.size()), nullptr);
        FPDF_XOBJECT xo = src2 ? FPDF_NewXObjectFromPage(core->doc, src2, 0) : nullptr;
        if (FPDF_PAGEOBJECT fo = xo ? FPDF_NewFormObjectFromXObject(xo) : nullptr) {
            FPDFPageObj_Transform(fo, m[0], m[1], m[2], m[3], m[4], m[5]);
            FPDFPage_InsertObject(target, fo);
        }
        if (xo) FPDF_CloseXObject(xo);
        if (src2) FPDF_CloseDocument(src2);
    }
    edit.commit();
    return true;
}

// Paints lines of text (logical order), one per baseline, `spacing` apart.
StampItem typesetItem(int page, const QStringList& lines, const QFont& font, double size, const QColor& color, bool rtl,
                      double left, double width, double firstBaseline, double spacing, Qt::Alignment align) {
    const QFontMetricsF fm = pointMetrics(font, size);
    StampItem it;
    it.page = page;
    it.viewRect = QRectF(left, firstBaseline - fm.ascent(), width, (lines.size() - 1) * spacing + fm.ascent() + fm.descent());
    const double lineH = fm.ascent() + fm.descent();
    it.paint = [lines, font, size, color, rtl, spacing, lineH, align](QPainter& p, const QSizeF& sz) {
        p.setFont(stampFont(font, size));
        p.setPen(color);
        p.setLayoutDirection(rtl ? Qt::RightToLeft : Qt::LeftToRight);
        // absolute: Qt would otherwise swap left and right in right-to-left text
        QTextOption opt(Qt::AlignTop | Qt::AlignAbsolute | (align & Qt::AlignHorizontal_Mask));
        opt.setUseDesignMetrics(true);  // exact (fractional) advances
        opt.setWrapMode(QTextOption::NoWrap);
        opt.setTextDirection(rtl ? Qt::RightToLeft : Qt::LeftToRight);
        for (int i = 0; i < lines.size(); ++i) p.drawText(QRectF(0, i * spacing, sz.width(), lineH), lines[i], opt);
    };
    return it;
}

// ---- rich text: words in their own look, justified lines, letter spacing, lists
struct RichSpec {
    QString text;  // logical order; "\n" starts anew
    ParagraphFormat f;
    QFont font;    // the paragraph's font (family, bold, italic, underline)
    double size = 12;
    bool rtl = false;
    double width = 100;      // where lines wrap (0: never)
    double spacing = 14;     // baseline to baseline
    double itemSpacing = 0;  // between blocks ("\n")
};
struct RichLines {
    std::vector<std::unique_ptr<QTextLayout>> blocks;
    double top = 0, bottom = 0;  // relative to the first baseline
    double naturalWidth = 0;
};

QFont richFont(const QFont& font, double size, double dpiScale, const ParagraphFormat& pf) {
    QFont f = embeddable(font);
    f.setPointSizeF(size * dpiScale);
    f.setHintingPreference(QFont::PreferNoHinting);
    if (std::abs(pf.letterSpacing) > 0.001) f.setLetterSpacing(QFont::AbsoluteSpacing, pf.letterSpacing);
    return f;
}

double stretchOf(const ParagraphFormat& f) { return f.stretch > 0 ? std::clamp(f.stretch, 25, 400) / 100.0 : 1.0; }

// Lays the text out for `dev` (in points: its fonts are sized to its resolution); lines are placed
// with their baselines `spacing` apart, the first at y = 0.
RichLines layoutRich(const RichSpec& s, QPaintDevice* dev) {
    RichLines out;
    const double dpiScale = 72.0 / std::max(1, dev->logicalDpiY());
    const QFont base = richFont(s.font, s.size, dpiScale, s.f);
    // justified: exactly AlignJustify, or Qt does not justify (the last line follows the direction)
    const Qt::Alignment h = s.f.align & Qt::AlignHorizontal_Mask & ~Qt::AlignAbsolute;
    QTextOption opt(h == Qt::AlignJustify ? Qt::Alignment(Qt::AlignJustify) : (h | Qt::AlignAbsolute));
    opt.setTextDirection(s.rtl ? Qt::RightToLeft : Qt::LeftToRight);
    opt.setUseDesignMetrics(true);
    opt.setWrapMode(s.width > 0 ? QTextOption::WordWrap : QTextOption::NoWrap);
    // narrower or wider letters: laid out wider or narrower, and drawn squeezed or stretched
    const double k = stretchOf(s.f);
    const double width = s.width > 0 ? s.width / k : 1e6;
    double baseline = 0;
    bool firstLine = true;
    int at = 0;
    const QStringList blocks = s.text.split('\n');
    for (int bi = 0; bi < blocks.size(); ++bi) {
        const QString& bt = blocks[bi];
        auto lay = std::make_unique<QTextLayout>(bt, base, dev);
        lay->setTextOption(opt);
        QList<QTextLayout::FormatRange> ranges;
        for (const TextRun& r : s.f.runs) {
            const int a = std::max(r.start, at), b = std::min(r.start + r.length, at + int(bt.size()));
            if (b <= a) continue;
            QFont rf(r.family.isEmpty() ? s.font.family() : r.family);
            rf.setBold(r.bold);
            rf.setItalic(r.italic);
            rf.setUnderline(r.underline);
            QTextCharFormat cf;
            cf.setFont(richFont(rf, r.size > 0 ? r.size : s.size, dpiScale, s.f), QTextCharFormat::FontPropertiesAll);
            if (r.color.isValid()) cf.setForeground(r.color);
            ranges.push_back({a - at, b - a, cf});
        }
        lay->setFormats(ranges);
        // a list: the lines after the first start under the item's words, not under its marker
        const QString marker = listMarker(bt);
        const double indent = marker.isEmpty() ? 0 : QFontMetricsF(base, dev).horizontalAdvance(marker);
        lay->beginLayout();
        int ln = 0;
        double prevDescent = 0;
        for (QTextLine line = lay->createLine(); line.isValid(); line = lay->createLine(), ++ln) {
            const double ind = ln > 0 ? std::min(indent, width * 0.5) : 0;
            line.setLineWidth(std::max(10.0, width - ind));
            if (!firstLine) {
                const double step = ln == 0 && s.itemSpacing > 0 ? s.itemSpacing : s.spacing;
                baseline += std::max(step, prevDescent + line.ascent());
            }
            line.setPosition(QPointF(s.rtl ? 0 : ind, baseline - line.ascent()));
            out.top = std::min(out.top, baseline - line.ascent());
            out.bottom = std::max(out.bottom, baseline + line.descent());
            out.naturalWidth = std::max(out.naturalWidth, (line.naturalTextWidth() + ind) * k);
            prevDescent = line.descent();
            firstLine = false;
        }
        lay->endLayout();
        out.blocks.push_back(std::move(lay));
        at += int(bt.size()) + 1;
    }
    return out;
}

QImage& pointsDevice() {
    static QImage probe = [] {
        QImage img(1, 1, QImage::Format_ARGB32);
        img.setDotsPerMeterX(int(std::lround(72 / 0.0254)));
        img.setDotsPerMeterY(int(std::lround(72 / 0.0254)));
        return img;
    }();
    return probe;
}

// A stamp of the rich text: its left edge at `left`, its first baseline at `firstBaseline`.
StampItem typesetRich(int page, RichSpec s, double left, double firstBaseline) {
    const RichLines probe = layoutRich(s, &pointsDevice());
    StampItem it;
    it.page = page;
    const double w = s.width > 0 ? s.width : probe.naturalWidth + 2;
    s.width = w;
    it.viewRect = QRectF(left, firstBaseline + probe.top, w + 2, probe.bottom - probe.top);
    const double top = probe.top;
    it.paint = [s, top](QPainter& p, const QSizeF&) {
        RichLines lines = layoutRich(s, p.device());
        p.setPen(s.f.color);
        const double k = stretchOf(s.f);
        p.scale(k, 1);
        for (auto& l : lines.blocks) l->draw(&p, QPointF(1 / k, -top));
    };
    return it;
}

// Greedy line breaking at spaces; "\n" starts a new line.
QStringList wrapText(const QString& text, const QFontMetricsF& fm, double width) {
    QStringList out;
    for (const QString& para : text.split('\n')) {
        QString cur;
        for (const QString& w : para.split(' ', Qt::SkipEmptyParts)) {
            const QString cand = cur.isEmpty() ? w : cur + ' ' + w;
            if (!cur.isEmpty() && fm.horizontalAdvance(cand) > width) {
                out << cur;
                cur = w;
            } else {
                cur = cand;
            }
        }
        out << cur;
    }
    return out;
}

}  // namespace

// Text recognized in a scan is drawn invisibly over the picture of the words
bool isScanText(PdfDocument& doc, int page, int objectIndex) {
    YERIA_PDFIUM_LOCK;
    FPDF_PAGE p = doc.core()->page(page);
    FPDF_PAGEOBJECT o = p ? FPDFPage_GetObject(p, objectIndex) : nullptr;
    return o && FPDFPageObj_GetType(o) == FPDF_PAGEOBJ_TEXT && FPDFTextObj_GetTextRenderMode(o) == FPDF_TEXTRENDERMODE_INVISIBLE;
}

namespace {
const QRegularExpression& itemPattern() {
    static const QRegularExpression re(QStringLiteral(
        "^\\s*((\\d{1,3}|[a-zA-Z]|[\\x{05D0}-\\x{05EA}]{1,2})[.)]|[\\x{2022}\\x{25CF}\\x{25CB}\\x{25AA}\\x{25A0}\\x{25E6}\\x{00B7}\\x{2013}\\-*])\\s+"));
    return re;
}
}  // namespace

QString listMarker(const QString& line) {
    const auto m = itemPattern().match(line);
    return m.hasMatch() ? m.captured(0) : QString();
}

QString nextListMarker(const QString& markerIn) {
    QString marker = markerIn.trimmed();
    if (marker.isEmpty()) return {};
    const QChar end = marker.back();
    if (end != '.' && end != ')') return marker + ' ';  // a bullet: the same bullet
    QString body = marker.chopped(1);
    bool num = false;
    const int n = body.toInt(&num);
    if (num) return QString::number(n + 1) + end + ' ';
    if (body.size() == 1) {
        const QChar c = body[0];
        // Hebrew letters in order (final forms are skipped)
        static const QString he = QStringLiteral("\u05D0\u05D1\u05D2\u05D3\u05D4\u05D5\u05D6\u05D7\u05D8\u05D9\u05DB\u05DC\u05DE\u05E0\u05E1\u05E2\u05E4\u05E6\u05E7\u05E8\u05E9\u05EA");
        const int i = he.indexOf(c);
        if (i >= 0 && i + 1 < he.size()) return QString(he[i + 1]) + end + ' ';
        if ((c >= 'a' && c < 'z') || (c >= 'A' && c < 'Z')) return QString(QChar(c.unicode() + 1)) + end + ' ';
    }
    return marker + ' ';
}

namespace {
// Failed: nothing was changed, the line has to be written as a whole.
EditResult replaceWords(PdfDocument& doc, const TextLine& line, const QString& visual) {
    auto core = doc.core();
    YERIA_PDFIUM_LOCK;
    FPDF_PAGE p = core->page(line.page);
    FPDF_TEXTPAGE tp = core->textPage(line.page);
    const QStringList newWords = visual.split(' ', Qt::SkipEmptyParts);
    const QStringList oldWords = logicalToVisual(line.text, line.rtl).split(' ', Qt::SkipEmptyParts);
    const int nw = int(newWords.size()), ow = int(oldWords.size());
    if (!p || !tp || nw == 0 || ow != line.wordRects.size() || ow != line.wordObjects.size()) return EditResult::Failed;
    // the words that stay: all but the changed ones when there are as many as before; else those before
    // and after the change
    int before = 0, after = 0;
    while (before < std::min(nw, ow) && newWords[before] == oldWords[before]) ++before;
    while (after < std::min(nw, ow) - before && newWords[nw - 1 - after] == oldWords[ow - 1 - after]) ++after;
    const bool sameCount = nw == ow;
    if (!sameCount && before + after == 0) return EditResult::Failed;
    QVector<int> oldOf(nw, -1);
    for (int i = 0; i < nw; ++i) oldOf[i] = sameCount || i < before ? i : i >= nw - after ? i - nw + ow : -1;

    // the object whose look each new word takes: its own, or that of the nearest word of its kind
    // (a Hebrew word next to a formula is not written in the formula's font)
    auto objectOf = [&](int w) -> FPDF_PAGEOBJECT {
        FPDF_PAGEOBJECT best = nullptr;
        double most = -1;
        for (int idx : line.wordObjects[w]) {
            FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, idx);
            float l, b, r, t;
            if (!o || FPDFPageObj_GetType(o) != FPDF_PAGEOBJ_TEXT || !FPDFPageObj_GetBounds(o, &l, &b, &r, &t)) continue;
            const double shared = std::min(double(r), line.wordRects[w].right()) - std::max(double(l), line.wordRects[w].left());
            if (shared > most) {
                most = shared;
                best = o;
            }
        }
        return best;
    };
    auto isRtl = [](const QString& w) {
        return std::any_of(w.cbegin(), w.cend(), [](QChar c) { return c.direction() == QChar::DirR || c.direction() == QChar::DirAL; });
    };
    const FontLetters letters = fontLetters(p, core->geom(line.page), tp, textObjects(p, tp));
    auto shows = [&](FPDF_PAGEOBJECT o, const QString& w) {
        FPDF_FONT font = FPDFTextObj_GetFont(o);
        // a point that is a letter of its own in this font cannot be written under another letter
        const auto own = letters.storedAs.constFind(font);
        if (own != letters.storedAs.constEnd() && std::any_of(w.cbegin(), w.cend(), [&](QChar c) { return c.isMark() && own->contains(c); })) return false;
        if (!FPDFFont_GetIsEmbedded(font)) return true;
        const QSet<QChar> have = letters.have.value(font);
        return std::all_of(w.cbegin(), w.cend(), [&](QChar c) { return have.contains(c) || (c.hasMirrored() && have.contains(c.mirroredChar()) && SymbolReader::bracketIsTurned(font, c.mirroredChar().unicode())); });
    };
    QVector<FPDF_PAGEOBJECT> from(nw, nullptr);
    QSet<int> missing;
    int written = 0;
    for (int i = 0; i < nw; ++i) {
        const bool stays = oldOf[i] >= 0 && newWords[i] == oldWords[oldOf[i]];
        if (oldOf[i] >= 0) from[i] = objectOf(oldOf[i]);
        else {
            for (int pass = 0; pass < 3 && !from[i]; ++pass)  // of its kind and with its letters; of its kind; any
                for (int d = 0; d <= ow && !from[i]; ++d)
                    for (int w : {before - 1 - d, before + d}) {
                        if (w < 0 || w >= ow || from[i] || (pass < 2 && isRtl(oldWords[w]) != isRtl(newWords[i]))) continue;
                        FPDF_PAGEOBJECT o = objectOf(w);
                        if (o && (pass > 0 || shows(o, newWords[i]))) from[i] = o;
                    }
        }
        if (!from[i] || FPDFTextObj_GetTextRenderMode(from[i]) == FPDF_TEXTRENDERMODE_INVISIBLE) return EditResult::Failed;
        if (stays) continue;
        ++written;
        // a letter the font does not have: only this word is set in a similar font
        if (!shows(from[i], newWords[i])) missing.insert(i);
    }
    if (written > 0 && missing.size() == nw) return EditResult::Failed;  // nothing of the line's own font

    QVector<WordStyle> styles;
    for (FPDF_PAGEOBJECT o : std::as_const(from)) styles << styleOf(o);
    const PageGeom g = core->geom(line.page);
    const QFont font = similarFont(line);
    const double fontSize = line.fontSize * inkScale(line, font);
    const QFontMetricsF fm = pointMetrics(font, fontSize);
    auto newObject = [&](int i) -> FPDF_PAGEOBJECT {
        const WordStyle& st = styles[i];
        FPDF_PAGEOBJECT o = FPDFPageObj_CreateTextObj(doc.handle(), st.font, st.fs);
        if (!o) return nullptr;
        const std::u16string w = wide(letters.stored(st.font, newWords[i]));
        FPDFText_SetText(o, reinterpret_cast<FPDF_WIDESTRING>(w.c_str()));
        FS_MATRIX wm = st.m;
        FPDFPageObj_SetMatrix(o, &wm);
        FPDFPageObj_SetFillColor(o, st.R, st.G, st.B, st.A);
        if (st.mode != FPDF_TEXTRENDERMODE_UNKNOWN) FPDFTextObj_SetTextRenderMode(o, st.mode);
        return o;
    };

    // where the new words stand, and how far the words after them move
    QVector<QPair<FPDF_PAGEOBJECT, int>> indexes;  // small letters beside a word (the F of "R" with an index)
    QVector<bool> filled(ow, false);               // something of them stands between this word and the next
    if (!sameCount)
        for (const TextObj& t : textObjects(p, tp, false)) {
            if (line.objects.contains(t.index) || t.size > line.fontSize * 0.88) continue;
            int beside = -1;
            double nearest = line.fontSize * 0.7;
            for (int w = 0; w < ow; ++w) {
                const QRectF& b = line.wordRects[w];
                const double shared = std::min(t.pdf.bottom(), b.bottom()) - std::max(t.pdf.top(), b.top());
                const double away = std::max({0.0, t.pdf.left() - b.right(), b.left() - t.pdf.right()});
                if (shared > 0.1 * t.pdf.height() && away < nearest) {
                    nearest = away;
                    beside = w;
                }
            }
            if (beside < 0) continue;
            indexes.push_back({t.obj, beside});
            if (t.pdf.center().x() > line.wordRects[beside].right()) filled[beside] = true;
            else if (beside > 0 && t.pdf.center().x() < line.wordRects[beside].left()) filled[beside - 1] = true;
        }
    // a circle around the letter fills the gap beside it as well
    if (!sameCount)
        for (int k = 0; k < FPDFPage_CountObjects(p); ++k) {
            FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, k);
            float l, b, r, t;
            if (!o || FPDFPageObj_GetType(o) != FPDF_PAGEOBJ_PATH || !FPDFPageObj_GetBounds(o, &l, &b, &r, &t)) continue;
            if (r - l > 2.5 * line.fontSize || t - b > 2.5 * line.fontSize || t - b < 0.5 * line.fontSize) continue;
            for (int w = 0; w < ow; ++w) {
                const QRectF& box = line.wordRects[w];
                if (l > box.left() || r < box.right() || b > box.top() || t < box.bottom()) continue;
                filled[w] = true;
                if (w > 0) filled[w - 1] = true;
            }
        }
    QVector<QRectF> place(nw);  // (of the words between `before` and `after`, when there are more or fewer)
    QVector<double> shift(ow, 0.0);
    if (!sameCount) {
        // the usual space between the words of this line
        QVector<double> gaps;
        for (int w = 1; w < ow; ++w) {
            const double gap = line.wordRects[w].left() - line.wordRects[w - 1].right();
            if (gap > 0.1 * line.fontSize && gap < 0.6 * line.fontSize && isRtl(oldWords[w]) == line.rtl && isRtl(oldWords[w - 1]) == line.rtl) gaps << gap;
        }
        std::sort(gaps.begin(), gaps.end());
        const double space = gaps.isEmpty() ? 0.27 * line.fontSize : gaps[gaps.size() / 2];
        auto widthOf = [&](int i) {
            if (missing.contains(i)) return fm.horizontalAdvance(logicalToVisual(newWords[i], line.rtl));
            FPDF_PAGEOBJECT o = newObject(i);
            float l = 0, b = 0, r = 0, t = 0;
            const bool ok = o && FPDFPageObj_GetBounds(o, &l, &b, &r, &t);
            if (o) FPDFPageObj_Destroy(o);
            return ok ? double(r) - l : 0.0;
        };
        const QRectF any = line.wordRects.first();
        // How far the words behind a gap move when those before it move by `by`: words behind a wide gap
        // (another column) stay where they are, as long as there is room. `away`: the direction away from the change
        auto gapAfter = [&](int w) { return filled[w] ? 0.0 : line.wordRects[w + 1].left() - line.wordRects[w].right(); };
        auto pass = [&](double gap, double by, int away) {
            if (gap < 0.6 * line.fontSize) return by;
            const double room = gap - by * away;  // what is left of the gap if they stay
            return room >= space ? 0.0 : (space - room) * away;
        };
        const int firstNew = before, lastNew = nw - 1 - after;
        if (line.rtl) {  // read from the right: the words on the left move
            double x = before < ow - after ? line.wordRects[ow - after - 1].right() : after > 0 ? line.wordRects[ow - after].left() - space : line.wordRects.last().right();
            for (int i = lastNew; i >= firstNew; --i) {
                const double w = widthOf(i);
                place[i] = QRectF(x - w, any.y(), w, any.height());
                x -= w + space;
            }
            double by = before > 0 ? x - line.wordRects[before - 1].right() : 0;
            if (before > 0 && before < ow && gapAfter(before - 1) >= 0.6 * line.fontSize) by = pass(gapAfter(before - 1), x + space - line.wordRects[before].left(), -1);
            for (int w = before - 1; w >= 0; --w) {
                if (w < before - 1) by = pass(gapAfter(w), by, -1);
                shift[w] = by;
            }
        } else {
            double x = before < ow - after ? line.wordRects[before].left() : before > 0 ? line.wordRects[before - 1].right() + space : line.wordRects.first().left();
            for (int i = firstNew; i <= lastNew; ++i) {
                const double w = widthOf(i);
                place[i] = QRectF(x, any.y(), w, any.height());
                x += w + space;
            }
            double by = after > 0 ? x - line.wordRects[ow - after].left() : 0;
            const int end = ow - after - 1;  // the last word before those that stay
            if (after > 0 && end >= 0 && gapAfter(end) >= 0.6 * line.fontSize) {
                double grows = x - space - line.wordRects[end].right();
                if (before == 0 && firstNew <= lastNew && std::all_of(newWords.cbegin() + firstNew, newWords.cbegin() + lastNew + 1, isRtl)) {
                    // Hebrew words in a column of their own ("the time - t"): they end where they ended
                    for (int i = firstNew; i <= lastNew; ++i) place[i].translate(-grows, 0);
                    grows = 0;
                }
                by = pass(gapAfter(end), grows, 1);
            }
            for (int w = ow - after; w < ow; ++w) {
                if (w > ow - after) by = pass(gapAfter(w - 1), by, 1);
                shift[w] = by;
            }
        }
    }

    // the words to write again: the changed ones, and the words drawn by the same object as a changed
    // word; everything else stays exactly as it was
    QVector<bool> gone(ow, true), dirty(ow, false);
    for (int i = 0; i < nw; ++i)
        if (oldOf[i] >= 0) {
            gone[oldOf[i]] = false;
            dirty[oldOf[i]] = newWords[i] != oldWords[oldOf[i]];
        }
    // (what is written goes to the end of the page's content: an English line is written whole, so that its
    // words stay together for selecting and copying; Hebrew is read by the places of the words)
    // (not when a word mixes fonts - an italic word and its comma: then the words are moved as they are)
    auto writable = [&](int i) {
        FPDF_FONT font = FPDFTextObj_GetFont(from[i]);
        return shows(from[i], newWords[i]) && std::all_of(line.wordObjects[oldOf[i]].cbegin(), line.wordObjects[oldOf[i]].cend(), [&](int k) {
                   FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, k);
                   return o && FPDFTextObj_GetFont(o) == font;
               });
    };
    if (!sameCount && !line.rtl) {
        bool all = true;
        for (int i = 0; i < nw && all; ++i) all = oldOf[i] < 0 || writable(i);
        if (all) dirty.fill(true);
    }
    QVector<QVector<int>> wordsOf(line.objects.size());
    QVector<QRectF> objBounds(line.objects.size());
    for (int k = 0; k < line.objects.size(); ++k) {
        FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, line.objects[k]);
        float l, b, r, t;
        if (o && FPDFPageObj_GetBounds(o, &l, &b, &r, &t)) objBounds[k] = QRectF(QPointF(l, b), QPointF(r, t)).normalized();
        for (int w = 0; w < ow; ++w)
            if (line.wordObjects[w].contains(line.objects[k])) wordsOf[k] << w;
    }
    auto broken = [&](const QVector<int>& ws) {
        return std::any_of(ws.cbegin(), ws.cend(), [&](int w) { return dirty[w] || gone[w] || std::abs(shift[w] - shift[ws.first()]) > 0.001; });
    };
    for (bool grew = true; grew;) {
        grew = false;
        for (const auto& ws : std::as_const(wordsOf))
            if (broken(ws))
                for (int w : ws)
                    if (!dirty[w] && !gone[w]) dirty[w] = grew = true;
    }
    // an unchanged word that has to be written again, with a letter its font does not have
    for (int i = 0; i < nw; ++i)
        if (oldOf[i] >= 0 && dirty[oldOf[i]] && !shows(from[i], newWords[i])) missing.insert(i);
    QVector<int> remove;
    QVector<QPair<FPDF_PAGEOBJECT, double>> move;
    QVector<QRectF> was(ow);  // where each word was drawn, by its objects' bounds
    for (int k = 0; k < line.objects.size(); ++k) {
        const auto& ws = wordsOf[k];
        if (ws.isEmpty()) {  // spaces drawn by themselves go with the word beside them
            if (sameCount) continue;
            int beside = 0;
            auto away = [&](int w) { return std::max({0.0, objBounds[k].center().x() - line.wordRects[w].right(), line.wordRects[w].left() - objBounds[k].center().x()}); };
            for (int w = 1; w < ow; ++w)
                if (away(w) < away(beside)) beside = w;
            FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, line.objects[k]);
            if (gone[beside] || dirty[beside]) remove << line.objects[k];
            else if (o && std::abs(shift[beside]) > 0.001) move.push_back({o, shift[beside]});
            continue;
        }
        if (broken(ws)) {
            remove << line.objects[k];
            if (ws.size() == 1) was[ws.first()] = was[ws.first()].isNull() ? objBounds[k] : was[ws.first()].united(objBounds[k]);
        } else if (std::abs(shift[ws.first()]) > 0.001) move.push_back({FPDFPage_GetObject(p, line.objects[k]), shift[ws.first()]});
    }
    // small letters go with the word they belong to
    if (!sameCount) {
        for (const auto& x : std::as_const(indexes))
            if (!gone[x.second] && std::abs(shift[x.second]) > 0.001) move.push_back({x.first, shift[x.second]});
        // so do small drawings on the words: a circle around a letter, a line under a word or over it
        const double base = styles.first().m.f, em = line.fontSize;
        for (int k = 0; k < FPDFPage_CountObjects(p); ++k) {
            FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, k);
            const int type = o ? FPDFPageObj_GetType(o) : FPDF_PAGEOBJ_UNKNOWN;
            float l, b, r, t;
            if ((type != FPDF_PAGEOBJ_PATH && type != FPDF_PAGEOBJ_IMAGE) || !FPDFPageObj_GetBounds(o, &l, &b, &r, &t)) continue;
            if (b < base - 0.75 * em || t > base + 1.4 * em || (t - b < 0.15 * em && b < base - 0.35 * em)) continue;  // (a line lower down is a table's)
            double by = 0;
            bool one = false, same = true;
            double from = 1e9, to = -1e9;  // the words it is on
            for (int w = 0; w < ow; ++w) {
                const QRectF& box = line.wordRects[w];
                if (std::min(double(r), box.right()) - std::max(double(l), box.left()) < 0.3 * std::min(double(r) - l, box.width())) continue;
                if (gone[w] || (one && std::abs(shift[w] - by) > 0.001)) same = false;
                by = shift[w];
                one = true;
                from = std::min(from, box.left());
                to = std::max(to, box.right());
            }
            if (one && same && std::abs(by) > 0.001 && l > from - 0.7 * em && r < to + 0.7 * em) move.push_back({o, by});
        }
    }

    doc.checkpoint(tr("Edit text"));  // (the lock is recursive)
    PageEdit edit(doc, line.page);
    FPDF_PAGE pg = edit.page();
    QVector<FPDF_PAGEOBJECT> made;
    QVector<QRectF> anchors(nw);
    for (int i = 0; i < nw; ++i) {
        const int w = oldOf[i];
        if (w >= 0 && !dirty[w]) continue;
        QRectF anchor = w < 0 ? place[i] : was[w].isNull() ? line.wordRects[w] : was[w];
        if (w >= 0) anchor.translate(shift[w], 0);
        anchors[i] = anchor;
        if (missing.contains(i)) continue;
        FPDF_PAGEOBJECT o = newObject(i);
        if (!o) continue;
        float l, b, r, t;
        if (FPDFPageObj_GetBounds(o, &l, &b, &r, &t))
            FPDFPageObj_Transform(o, 1, 0, 0, 1, line.rtl ? anchor.right() - r : anchor.left() - l, 0);
        made << o;
    }
    for (const auto& m : std::as_const(move)) FPDFPageObj_Transform(m.first, 1, 0, 0, 1, m.second, 0);
    removeObjects(edit, remove);
    if (line.rtl) std::reverse(made.begin(), made.end());  // content in reading order
    for (FPDF_PAGEOBJECT o : std::as_const(made)) FPDFPage_InsertObject(pg, o);
    edit.commit();
    // the words with letters the font lacks: each in a similar installed font, in its place
    for (int i : std::as_const(missing)) {
        const QString word = logicalToVisual(newWords[i], line.rtl);  // (a word: its own reading order)
        const double width = fm.horizontalAdvance(word) + 2;
        const QRectF at = g.toView(anchors[i]);
        const double left = line.rtl ? at.right() - width + 1 : at.left() - 1;
        placeTypeset(doc, line.page,
                     typesetItem(line.page, {word}, font, fontSize, line.color, line.rtl, left, width, line.baselineY, 0,
                                 line.rtl ? Qt::AlignRight : Qt::AlignLeft),
                     {}, simpleScript(word));
    }
    doc.notifyPageChanged(line.page);
    return missing.isEmpty() ? EditResult::SameFont : EditResult::NewFont;
}
}  // namespace

EditResult replaceLine(PdfDocument& doc, const TextLine& line, const QString& newTextIn) {
    if (!line.valid()) return EditResult::Failed;
    const QString newText = newTextIn.trimmed();
    if (newText == line.text) return EditResult::SameFont;
    const QString visual = logicalToVisual(newText, line.rtl);
    auto core = doc.core();

    // ---- 1. word by word: only the changed words are written, each in the font it had and in its place
    // (a line may mix fonts - letters in one, digits in another, signs in a third - and its words may be
    // cells of a table). With a word more or a word less, the words after it move along as they are.
    if (const EditResult done = replaceWords(doc, line, visual); done != EditResult::Failed) return done;
    if (doc.isOpen(line.page)) return EditResult::Later;  // (below, the page is closed after a trial)

    // ---- 2. keep the document's own font when it can show every character
    bool sameFont = false;
    QString stored;  // the text as this font keeps it
    {
        YERIA_PDFIUM_LOCK;
        FPDF_PAGE p = core->page(line.page);
        FPDF_TEXTPAGE tp = core->textPage(line.page);
        if (!p || !tp) return EditResult::Failed;
        FPDF_PAGEOBJECT first = FPDFPage_GetObject(p, line.objects.first());
        if (!first || FPDFPageObj_GetType(first) != FPDF_PAGEOBJ_TEXT) return EditResult::Failed;
        // text recognized in a scan is invisible, over the picture of the words: changing it would
        // not change what is seen
        if (FPDFTextObj_GetTextRenderMode(first) == FPDF_TEXTRENDERMODE_INVISIBLE) return EditResult::Failed;
        const FontLetters letters = fontLetters(p, core->geom(line.page), tp, textObjects(p, tp));
        sameFont = newText.isEmpty() || fitsOwnFont(p, first, FPDFTextObj_GetFont(first), letters, visual);
        if (sameFont) stored = letters.stored(FPDFTextObj_GetFont(first), visual);
        core->closePage(line.page);  // drop the trial edit
    }
    const QRectF oldPdf = core->geom(line.page).toPdf(line.viewRect);
    if (sameFont) {
        doc.checkpoint(tr("Edit text"));
        YERIA_PDFIUM_LOCK;
        PageEdit edit(doc, line.page);
        FPDF_PAGE p = edit.page();
        if (newText.isEmpty()) removeObjects(edit, line.objects);
        else placeWords(doc.handle(), edit, styleOf(FPDFPage_GetObject(p, line.objects.first())), stored, line, oldPdf);
        edit.commit();
        doc.notifyPageChanged(line.page);
        return EditResult::SameFont;
    }

    // ---- 3. typeset with a similar installed font (only the letters used are embedded)
    const QFont font = similarFont(line);
    const double fontSize = line.fontSize * inkScale(line, font);  // as tall as the page's letters
    const QFontMetricsF fm = pointMetrics(font, fontSize);
    const double width = fm.horizontalAdvance(newText) + 2;
    const double left = line.rtl ? line.viewRect.right() - width + 1 : line.viewRect.left() - 1;
    doc.checkpoint(tr("Edit text"));
    if (!placeTypeset(doc, line.page,
                      typesetItem(line.page, {newText}, font, fontSize, line.color, line.rtl, left, width, line.baselineY, 0,
                                  line.rtl ? Qt::AlignRight : Qt::AlignLeft),
                      line.objects, simpleScript(newText)))
        return EditResult::Failed;
    doc.notifyPageChanged(line.page);
    return EditResult::NewFont;
}

// ===================================================================== paragraphs
namespace {
void gatherList(PdfDocument& doc, int page, Paragraph& para);

// Lines drawn just under the words of a line: its underline (moved and redrawn with the words).
QVector<int> underlinesOf(PdfDocument& doc, int page, const TextLine& line) {
    QVector<int> out;
    YERIA_PDFIUM_LOCK;
    auto core = doc.core();
    FPDF_PAGE p = core->page(page);
    if (!p) return out;
    const PageGeom g = core->geom(page);
    const double size = line.fontSize;
    const int n = FPDFPage_CountObjects(p);
    for (int i = 0; i < n; ++i) {
        FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, i);
        if (FPDFPageObj_GetType(o) != FPDF_PAGEOBJ_PATH) continue;
        float l, b, r, t;
        if (!FPDFPageObj_GetBounds(o, &l, &b, &r, &t)) continue;
        const QRectF v = g.toView(QRectF(QPointF(l, b), QPointF(r, t)).normalized());
        if (v.height() > size * 0.18 || v.width() < size) continue;
        if (v.center().y() < line.baselineY - size * 0.05 || v.center().y() > line.baselineY + size * 0.45) continue;
        const double overlap = std::min(v.right(), line.viewRect.right()) - std::max(v.left(), line.viewRect.left());
        if (overlap < 0.6 * std::min(v.width(), line.viewRect.width())) continue;
        if (v.width() > line.viewRect.width() * 1.3 + size * 2) continue;  // a rule across the page
        out << i;
    }
    return out;
}
Paragraph paragraphAtImpl(PdfDocument& doc, int page, QPointF viewPos, bool withList);
}  // namespace

Paragraph paragraphAt(PdfDocument& doc, int page, QPointF viewPos) {
    return paragraphAtImpl(doc, page, viewPos, true);
}

namespace {
Paragraph paragraphAtImpl(PdfDocument& doc, int page, QPointF viewPos, bool withList) {
    Paragraph para;
    TextLine first = lineAt(doc, page, viewPos, true);
    // a click beside the words (the end of a short line, between two lines): the nearest line
    // around it, as people expect from a word processor
    if (!first.valid()) {
        static const QPointF around[] = {{0, -3}, {0, 3}, {-8, 0}, {8, 0}, {-20, 0}, {20, 0}, {-40, 0}, {40, 0}, {0, -6},
                                       {0, 6}, {-70, 0}, {70, 0}, {-110, 0}, {110, 0}, {-160, 0}, {160, 0}};
        for (const QPointF& d : around) {
            first = lineAt(doc, page, viewPos + d, true);
            if (first.valid()) break;
        }
    }
    if (!first.valid()) return para;
    const double size = first.fontSize;
    // a line of the same block at height y: probed at several points along the reference line
    // (a short last line, or a narrow letter at the edge, would be missed by a single probe)
    auto probe = [&](const TextLine& ref, double y) {
        static const double fr[] = {0.98, 0.9, 0.75, 0.5, 0.25, 0.1, 0.02};
        for (double f : fr) {
            const double x = ref.rtl ? ref.viewRect.left() + ref.viewRect.width() * f : ref.viewRect.right() - ref.viewRect.width() * f;
            TextLine n = lineAt(doc, page, QPointF(x, y), true);
            if (n.valid() && n.objects != ref.objects) return n;
        }
        return TextLine();
    };
    auto sameBlock = [&](const TextLine& b) {
        if (!b.valid() || std::abs(b.fontSize - size) > size * 0.15) return false;
        if (b.bold != first.bold) return false;  // a heading (or a table's title row) and the text under it
        // a bullet or a number alone is not a line of the paragraph
        if (b.viewRect.width() < size * 1.5 || std::none_of(b.text.cbegin(), b.text.cend(), [](QChar c) { return c.isLetter(); })) return false;
        // aligned on either side (right-aligned, left-aligned or justified text)
        return std::abs(b.viewRect.right() - first.viewRect.right()) < size * 3 || std::abs(b.viewRect.left() - first.viewRect.left()) < size * 3;
    };
    // the line spacing: the nearest line below (or above) in the same block
    double spacing = 0;
    for (int dir : {1, -1}) {
        for (double d = size * 0.9; d <= size * 2.2 && spacing == 0; d += size * 0.15) {
            TextLine n = probe(first, first.baselineY - size * 0.3 + dir * d);
            if (sameBlock(n)) spacing = std::abs(n.baselineY - first.baselineY);
            // another line stands between (a bold title, a number): what is behind it is not the same paragraph
            else if (n.valid() && n.fontSize >= size * 0.7 && std::abs(n.baselineY - first.baselineY) >= size * 0.6) break;
        }
        if (spacing > 0) break;
    }
    if (qEnvironmentVariableIsSet("YERIA_DEBUG_TEXTEDIT"))
        fprintf(stderr, "paragraphAt: baseline=%.1f size=%.1f rtl=%d spacing=%.1f\n", first.baselineY, size, int(first.rtl), spacing);
    // where a paragraph ends: a line ending with ":" or ";" (a list follows, or an item ends), or
    // the next line starting an item of a numbered or bulleted list
    static const QRegularExpression item(QStringLiteral("^(\\d{1,3}|[a-zA-Z]|[\\x{05D0}-\\x{05EA}]{1,2})[.)]\\s|^[\\x{2022}\\x{25CF}\\x{25AA}\\x{25A0}\\x{2013}\\-*]\\s"));
    auto endsPara = [](const TextLine& l) {
        const QString t = l.text.trimmed();
        return t.endsWith(QLatin1Char(':')) || t.endsWith(QLatin1Char(';'));
    };
    QVector<TextLine> lines{first};
    if (spacing >= size * 0.9) {
        for (int dir : {-1, 1}) {
            TextLine cur = first;
            for (int k = 0; k < 80; ++k) {
                TextLine n = probe(cur, cur.baselineY - size * 0.3 + dir * spacing);
                if (!sameBlock(n) || std::abs(std::abs(n.baselineY - cur.baselineY) - spacing) > spacing * 0.15) break;
                const TextLine& upper = dir < 0 ? n : cur;
                const TextLine& lower = dir < 0 ? cur : n;
                if (endsPara(upper) || item.match(lower.text).hasMatch()) break;
                // a sentence ended, and the next line begins further in: another paragraph, or an item whose number stands apart
                const QString said = upper.text.trimmed();
                const double in = first.rtl ? upper.viewRect.right() - lower.viewRect.right() : lower.viewRect.left() - upper.viewRect.left();
                const double left = upper.viewRect.center().x() - lower.viewRect.center().x();
                if (in > size && std::abs(left) > size && (said.endsWith(QLatin1Char('.')) || said.endsWith(QLatin1Char('?')) || said.endsWith(QLatin1Char('!')))) break;
                if (dir < 0) lines.prepend(n);
                else lines.append(n);
                cur = n;
            }
        }
    }
    for (TextLine& l : lines) l.underlines = underlinesOf(doc, page, l);
    para.lines = lines;
    para.rtl = first.rtl;
    para.lineSpacing = lines.size() > 1 ? spacing : size * 1.2;
    double widest = 0;
    for (const TextLine& l : lines) {
        para.viewRect = para.viewRect.isNull() ? l.viewRect : para.viewRect.united(l.viewRect);
        widest = std::max(widest, l.viewRect.width());
    }
    // centred lines (a heading): their middles agree, their edges do not
    if (lines.size() >= 2) {
        double c0 = 1e9, c1 = -1e9, l0 = 1e9, l1 = -1e9, r0 = 1e9, r1 = -1e9;
        for (const TextLine& l : lines) {
            c0 = std::min(c0, l.viewRect.center().x());
            c1 = std::max(c1, l.viewRect.center().x());
            l0 = std::min(l0, l.viewRect.left());
            l1 = std::max(l1, l.viewRect.left());
            r0 = std::min(r0, l.viewRect.right());
            r1 = std::max(r1, l.viewRect.right());
        }
        // (the middles agree much better than either edge)
        const double c = c1 - c0, le = l1 - l0, re = r1 - r0;
        para.centered = le > size * 1.5 && re > size * 1.5 && (c < size * 0.8 || c < std::min(le, re) * 0.5);
    }
    // a line that ends well before the edge ended there on purpose: it stays a line of its own
    para.text.clear();
    for (int i = 0; i < lines.size(); ++i) {
        if (i > 0) para.text += (para.centered || lines[i - 1].viewRect.width() < widest * 0.8) ? '\n' : ' ';
        para.text += lines[i].text;
    }
    if (withList) gatherList(doc, page, para);
    // alignment: which edge the lines share (all but the last line, which is usually short)
    para.alignRight = para.rtl;
    if (lines.size() >= 2) {
        double l0 = 1e9, l1 = -1e9, r0 = 1e9, r1 = -1e9;
        for (int i = 0; i + 1 < lines.size() || i == 0; ++i) {
            l0 = std::min(l0, lines[i].viewRect.left());
            l1 = std::max(l1, lines[i].viewRect.left());
            r0 = std::min(r0, lines[i].viewRect.right());
            r1 = std::max(r1, lines[i].viewRect.right());
        }
        const bool leftEven = l1 - l0 < size * 0.5, rightEven = r1 - r0 < size * 0.5;
        if (leftEven && !rightEven) para.alignRight = false;
        else if (rightEven && !leftEven) para.alignRight = true;
    }
    return para;
}

// The items of a list are one unit, as in a word processor: a new item pushes the next ones down.
void gatherList(PdfDocument& doc, int page, Paragraph& para) {
    if (!para.valid() || listMarker(para.lines.first().text).isEmpty()) return;
    const double size = para.lines.first().fontSize;
    auto startEdge = [&](const TextLine& l) { return para.rtl ? l.viewRect.right() : l.viewRect.left(); };
    const double edge = startEdge(para.lines.first());
    QSet<int> taken;
    for (const TextLine& l : para.lines)
        for (int o : l.objects) taken.insert(o);
    // the item right above or below `from`
    auto itemNear = [&](const TextLine& from, int dir) -> Paragraph {
        for (double d = size * 0.9; d <= size * 3.2; d += size * 0.2) {
            const double y = from.baselineY - size * 0.3 + dir * d;
            for (double fx : {0.02, 0.1, 0.3, 0.6}) {
                const double x = para.rtl ? from.viewRect.right() - from.viewRect.width() * fx : from.viewRect.left() + from.viewRect.width() * fx;
                const TextLine n = lineAt(doc, page, QPointF(x, y), true);
                if (!n.valid() || n.objects == from.objects) continue;
                if (std::abs(n.fontSize - size) > size * 0.15) return {};
                Paragraph q = paragraphAtImpl(doc, page, QPointF(x, y), false);
                if (!q.valid() || q.rtl != para.rtl || listMarker(q.lines.first().text).isEmpty()) return {};
                if (std::abs(startEdge(q.lines.first()) - edge) > size * 2) return {};
                for (const TextLine& l : q.lines)
                    for (int o : l.objects)
                        if (taken.contains(o)) return {};
                return q;
            }
        }
        return {};
    };
    QVector<double> gaps;
    for (int dir : {-1, 1}) {
        for (int k = 0; k < 40; ++k) {
            const TextLine from = dir < 0 ? para.lines.first() : para.lines.last();
            const Paragraph q = itemNear(from, dir);
            if (!q.valid()) break;
            for (const TextLine& l : q.lines)
                for (int o : l.objects) taken.insert(o);
            if (dir < 0) {
                gaps << from.baselineY - q.lines.last().baselineY;
                para.lines = q.lines + para.lines;
                para.text = q.text + '\n' + para.text;
            } else {
                gaps << q.lines.first().baselineY - from.baselineY;
                para.lines += q.lines;
                para.text += '\n' + q.text;
            }
            para.viewRect = para.viewRect.united(q.viewRect);
            if (q.lines.size() > 1 && para.lineSpacing <= 0) para.lineSpacing = q.lineSpacing;
        }
    }
    if (gaps.isEmpty()) return;
    std::sort(gaps.begin(), gaps.end());
    para.list = true;
    para.itemSpacing = gaps[gaps.size() / 2];
    // items of one line each: the spacing inside an item is unknown, the usual one is taken
    bool wrapped = false;
    for (int i = 1; i < para.lines.size(); ++i)
        if (listMarker(para.lines[i].text).isEmpty()) wrapped = true;
    if (!wrapped) para.lineSpacing = std::min(para.itemSpacing, size * 1.2);
}
}  // namespace

namespace {
// A font may show a letter and still not be able to write it (its codes lead to letters, and not back): each
// letter of `text` is written once with every font, read again, and what did not come back is not used.
void dropUnwritable(FontLetters& letters, FPDF_DOCUMENT d, FPDF_PAGE p, const QVector<FPDF_PAGEOBJECT>& looks, const QString& text) {
    QSet<QChar> wanted;
    for (QChar c : text)
        if (!c.isSpace() && !c.isSurrogate()) wanted.insert(c);
    struct Trial {
        FPDF_PAGEOBJECT o;
        FPDF_FONT font;
        QChar c, stored;
    };
    QVector<Trial> trials;
    QSet<FPDF_FONT> seen;
    for (FPDF_PAGEOBJECT look : looks) {
        const WordStyle st = styleOf(look);
        if (seen.contains(st.font)) continue;
        seen.insert(st.font);
        for (QChar c : std::as_const(wanted)) {
            if (!letters.have.value(st.font).contains(c)) continue;
            const QString one = letters.stored(st.font, QString(c));
            FPDF_PAGEOBJECT o = FPDFPageObj_CreateTextObj(d, st.font, st.fs);
            if (!o) continue;
            const std::u16string w = wide(one);
            FPDFText_SetText(o, reinterpret_cast<FPDF_WIDESTRING>(w.c_str()));
            FS_MATRIX m = st.m;
            m.e = 20;
            m.f = float(20 + 30 * trials.size());  // (one beside the other they could be taken for one word)
            FPDFPageObj_SetMatrix(o, &m);
            FPDFPage_InsertObject(p, o);
            trials << Trial{o, st.font, c, one.isEmpty() ? c : one[0]};
        }
    }
    FPDF_TEXTPAGE tp = FPDFText_LoadPage(p);
    const bool debug = qEnvironmentVariableIsSet("YERIA_DEBUG_TEXTEDIT");
    for (const Trial& t : std::as_const(trials)) {
        const QString back = tp ? objText(t.o, tp).trimmed() : QString();
        const bool same = back.size() == 1 && (back[0] == t.stored || back[0] == t.c || (back[0].hasMirrored() && (back[0].mirroredChar() == t.stored || back[0].mirroredChar() == t.c)));
        if (same) continue;
        if (debug) fprintf(stderr, "own fonts: %s cannot be written (%s)", QString(t.c).toUtf8().constData(), back.toUtf8().constData()), fputc(10, stderr);
        letters.have[t.font].remove(t.c);
    }
    if (tp) FPDFText_ClosePage(tp);
    for (const Trial& t : std::as_const(trials))
        if (FPDFPage_RemoveObject(p, t.o)) FPDFPageObj_Destroy(t.o);
}

// Which word of the line as it is drawn (left to right) each word of its text is; -1: not found
QVector<int> drawnPlaces(const QStringList& logical, const QStringList& visual, bool rtl) {
    auto letters = [](QString w) {
        for (QChar& c : w)
            if (c.hasMirrored()) c = std::min(c.unicode(), c.mirroredChar().unicode());
        std::sort(w.begin(), w.end());
        return w;
    };
    auto has = [](const QString& w, bool right) {
        return std::any_of(w.cbegin(), w.cend(), [right](QChar c) {
            const auto d = c.direction();
            return right ? d == QChar::DirR || d == QChar::DirAL : d == QChar::DirL;
        });
    };
    const int n = int(logical.size()), nv = int(visual.size());
    QVector<int> expected(n), out(n, -1);
    for (int i = 0; i < n; ++i) expected[i] = rtl ? nv - 1 - i : i;
    // words of the other direction, one after the other, keep an order of their own
    for (int i = 0; i < n; ++i) {
        if (!has(logical[i], !rtl) || has(logical[i], rtl)) continue;
        int last = i;
        for (int k = i + 1; k < n && !has(logical[k], rtl); ++k)
            if (has(logical[k], !rtl) || (rtl && logical[k][0].isDigit())) last = k;
        std::reverse(expected.begin() + i, expected.begin() + last + 1);
        i = last;
    }
    QVector<bool> used(nv, false);
    for (int i = 0; i < n; ++i) {
        const QString want = letters(logical[i]);
        for (int v = 0; v < nv; ++v)
            if (!used[v] && visual[v].size() == logical[i].size() && letters(visual[v]) == want && (out[i] < 0 || std::abs(v - expected[i]) < std::abs(out[i] - expected[i]))) out[i] = v;
        if (out[i] >= 0) used[out[i]] = true;
    }
    if (n == nv)  // a word that is written in another way than it is read (a formula): the place that is left
        for (int i = 0; i < n; ++i) {
            if (out[i] >= 0) continue;
            for (int v = 0; v < nv; ++v)
                if (!used[v] && (out[i] < 0 || std::abs(v - expected[i]) < std::abs(out[i] - expected[i]))) out[i] = v;
            if (out[i] >= 0) used[out[i]] = true;
        }
    return out;
}

// The small letters that stand beside the words of a line and are not among its objects (a power, an index):
// the object, and the drawn word it belongs to
QVector<QPair<int, int>> smallBeside(FPDF_PAGE p, FPDF_TEXTPAGE tp, const TextLine& line) {
    QVector<QPair<int, int>> out;
    for (const TextObj& t : textObjects(p, tp, false)) {
        if (line.objects.contains(t.index) || t.size > line.fontSize * 0.88) continue;
        int beside = -1;
        double nearest = line.fontSize * 0.7;
        for (int w = 0; w < line.wordRects.size(); ++w) {
            const QRectF& b = line.wordRects[w];
            const double shared = std::min(t.pdf.bottom(), b.bottom()) - std::max(t.pdf.top(), b.top());
            const double away = std::max({0.0, t.pdf.left() - b.right(), b.left() - t.pdf.right()});
            if (shared > 0.1 * t.pdf.height() && away < nearest) {
                nearest = away;
                beside = w;
            }
        }
        if (beside >= 0) out.push_back({t.index, beside});
    }
    return out;
}

// A paragraph whose words changed, wrapped anew in the fonts that the document itself has: words that stay are
// moved as they are, new ones are written with the font of the paragraph, and only a word with a letter that no
// font of the paragraph has is set in a similar one. Failed: nothing was changed.
EditResult wrapInOwnFonts(PdfDocument& doc, const Paragraph& para, const QString& text) {
    const bool debug = qEnvironmentVariableIsSet("YERIA_DEBUG_TEXTEDIT");
    auto no = [debug](const char* why) {
        if (debug) fprintf(stderr, "own fonts: no, %s", why), fputc(10, stderr);
        return EditResult::Failed;
    };
    if (para.list || para.lines.isEmpty() || text.trimmed().isEmpty()) return no("a list, or empty");
    auto core = doc.core();
    YERIA_PDFIUM_LOCK;
    const int page = para.page();
    const PageGeom g = core->geom(page);
    FPDF_PAGE p = core->page(page);
    FPDF_TEXTPAGE tp = core->textPage(page);
    if (!p || !tp || g.rot != 0) return no("1");
    const double size = para.lines.first().fontSize;

    // ---- the words as they are now, in reading order
    struct Old {
        QString text;
        QRectF rect;           // PDF coordinates
        QVector<int> objects;  // that draw it
        QVector<int> small;    // indexes beside it
        bool alone = false;    // its objects draw nothing else
        double base = 0;       // the baseline of its line
    };
    QVector<Old> old;
    QVector<int> lineStart;  // the first word of each line
    QVector<int> remove;
    struct Look {
        FPDF_PAGEOBJECT o;
        int letters;
    };
    QVector<Look> looks;  // the different fonts, sizes and colours of the paragraph
    QHash<int, int> lookOf;
    for (const TextLine& l : para.lines) {
        if (!l.underlines.isEmpty()) return no("2");  // (the lines have to be drawn anew)
        const QStringList logical = l.text.split(' ', Qt::SkipEmptyParts), visual = logicalToVisual(l.text, l.rtl).split(' ', Qt::SkipEmptyParts);
        if (visual.size() != l.wordRects.size() || visual.size() != l.wordObjects.size()) return no("3");
        const QVector<int> at = drawnPlaces(logical, visual, l.rtl);
        const auto small = smallBeside(p, tp, l);
        const double base = g.toPdf(QPointF(0, l.baselineY)).y();
        lineStart << int(old.size());
        for (int i = 0; i < logical.size(); ++i) {
            if (at[i] < 0) return no("4");
            Old w;
            w.text = logical[i];
            w.rect = l.wordRects[at[i]];
            w.objects = l.wordObjects[at[i]];
            w.base = base;
            w.alone = !w.objects.isEmpty();
            for (int k = 0; k < l.wordObjects.size(); ++k)
                if (k != at[i])
                    for (int o : w.objects) w.alone = w.alone && !l.wordObjects[k].contains(o);
            for (const auto& x : small)
                if (x.second == at[i]) w.small << x.first;
            old << w;
        }
        for (int idx : l.objects) {
            FPDF_PAGEOBJECT o = FPDFPage_GetObject(p, idx);
            if (!o || FPDFPageObj_GetType(o) != FPDF_PAGEOBJ_TEXT) return no("5");
            const WordStyle st = styleOf(o);
            if (!upright(st.m) || st.mode == FPDF_TEXTRENDERMODE_INVISIBLE) return no("6");
            int k = 0;
            for (; k < looks.size(); ++k) {
                const WordStyle b = styleOf(looks[k].o);
                if (b.font == st.font && std::abs(b.fs * b.m.d - st.fs * st.m.d) < 0.05 && b.R == st.R && b.G == st.G && b.B == st.B) break;
            }
            const int count = int(objText(o, tp).trimmed().size());
            if (k == looks.size()) looks.push_back({o, 0});
            looks[k].letters += count;
            lookOf.insert(idx, k);
        }
    }
    if (looks.isEmpty() || old.isEmpty()) return no("7");
    int main = 0;
    for (int k = 1; k < looks.size(); ++k)
        if (looks[k].letters > looks[main].letters) main = k;

    FontLetters letters = fontLetters(p, g, tp, textObjects(p, tp));
    {
        QVector<FPDF_PAGEOBJECT> all;
        for (const Look& l : std::as_const(looks)) all << l.o;
        dropUnwritable(letters, doc.handle(), p, all, text);
    }
    auto shows = [&](FPDF_PAGEOBJECT o, const QString& w) {
        FPDF_FONT font = FPDFTextObj_GetFont(o);
        if (!FPDFFont_GetIsEmbedded(font)) return true;
        const QSet<QChar> have = letters.have.value(font);
        return std::all_of(w.cbegin(), w.cend(),
                           [&](QChar c) { return have.contains(c) || (c.hasMirrored() && have.contains(c.mirroredChar()) && SymbolReader::bracketIsTurned(font, c.mirroredChar().unicode())); });
    };

    // ---- the new words
    struct New {
        QString text;
        int old = -1;               // the word that stays, moved
        FPDF_PAGEOBJECT look = nullptr;  // null: none has its letters
        bool starts = false;        // a new line begins here ("\n")
        double width = 0;
        QString drawn;              // as it is written, from the left
    };
    QVector<New> words;
    for (const QString& part : text.split('\n')) {
        bool first = !words.isEmpty();
        for (const QString& w : part.split(' ', Qt::SkipEmptyParts)) {
            New n;
            n.text = w;
            n.starts = first;
            first = false;
            words << n;
        }
    }
    int pre = 0, suf = 0;
    const int common = int(std::min(words.size(), old.size()));
    while (pre < common && words[pre].text == old[pre].text) ++pre;
    while (suf < common - pre && words[words.size() - 1 - suf].text == old[old.size() - 1 - suf].text) ++suf;
    for (int i = 0; i < pre; ++i) words[i].old = i;
    for (int i = 0; i < suf; ++i) words[words.size() - 1 - i].old = int(old.size()) - 1 - i;
    int missing = 0;
    for (New& n : words) {
        if (n.old < 0 && !simpleScript(n.text)) return no("letters that have to be shaped");
        QVector<int> order;
        if (n.old >= 0 && !old[n.old].objects.isEmpty()) order << lookOf.value(old[n.old].objects.first(), main);
        order << main;
        for (int k = 0; k < looks.size(); ++k) order << k;
        for (int k : std::as_const(order))
            if (shows(looks[k].o, n.text) && std::abs(styleOf(looks[k].o).fs * styleOf(looks[k].o).m.d - size) < size * 0.2) {
                n.look = looks[k].o;
                break;
            }
        if (!n.look && !(n.old >= 0 && old[n.old].alone)) ++missing;
    }
    if (debug) fprintf(stderr, "own fonts: %d words, %d kept, %d without letters\n", int(words.size()), pre + suf, missing);
    if (missing * 3 > words.size()) return no("8");  // better all of it in one similar font

    // ---- widths
    const QFont similar = similarFont(para.lines.first());
    const double similarSize = size * inkScale(para.lines.first(), similar);
    const QFontMetricsF fm = pointMetrics(similar, similarSize);
    auto make = [&](const New& n, const QString& drawn) -> FPDF_PAGEOBJECT {
        const WordStyle st = styleOf(n.look);
        FPDF_PAGEOBJECT o = FPDFPageObj_CreateTextObj(doc.handle(), st.font, st.fs);
        if (!o) return nullptr;
        const std::u16string w = wide(letters.stored(st.font, drawn));
        FPDFText_SetText(o, reinterpret_cast<FPDF_WIDESTRING>(w.c_str()));
        FS_MATRIX m = st.m;
        FPDFPageObj_SetMatrix(o, &m);
        FPDFPageObj_SetFillColor(o, st.R, st.G, st.B, st.A);
        if (st.mode != FPDF_TEXTRENDERMODE_UNKNOWN) FPDFTextObj_SetTextRenderMode(o, st.mode);
        return o;
    };
    for (New& n : words) {
        n.drawn = logicalToVisual(n.text, para.rtl);
        if (n.old >= 0 && (old[n.old].alone || !n.look)) {
            n.width = old[n.old].rect.width();
            continue;
        }
        if (!n.look) {
            n.width = fm.horizontalAdvance(n.drawn);
            continue;
        }
        FPDF_PAGEOBJECT o = make(n, n.drawn);
        float l = 0, b = 0, r = 0, t = 0;
        if (!o || !FPDFPageObj_GetBounds(o, &l, &b, &r, &t)) {
            if (o) FPDFPageObj_Destroy(o);
            return EditResult::Failed;
        }
        n.width = double(r) - l;
        FPDFPageObj_Destroy(o);
    }

    // ---- the frame of the paragraph
    double left = 1e9, right = -1e9;
    for (const TextLine& l : para.lines) {
        left = std::min(left, l.viewRect.left());
        right = std::max(right, l.viewRect.right());
    }
    const int nl = int(para.lines.size());
    auto startOf = [&](const TextLine& l) { return para.rtl ? right - l.viewRect.right() : l.viewRect.left() - left; };
    const bool aligned = !para.centered && (para.rtl == para.alignRight || nl == 1);
    // (an indent is an indent when the next lines begin together at the edge)
    double indent = aligned && nl > 1 && startOf(para.lines[0]) > size * 0.5 && startOf(para.lines[1]) < size * 0.3 ? startOf(para.lines[0]) : 0;
    bool justified = aligned && nl >= 3;
    for (int i = 0; justified && i + 1 < nl; ++i) justified = (para.rtl ? para.lines[i].viewRect.left() - left : right - para.lines[i].viewRect.right()) < size * 0.25;
    QVector<double> gaps;
    for (int i = 0; i < nl; ++i) {
        if (justified && i + 1 < nl && para.lines[nl - 1].wordRects.size() > 2) continue;  // the last line has the usual spaces
        const auto& r = para.lines[i].wordRects;
        for (int w = 1; w < r.size(); ++w)
            if (const double gap = r[w].left() - r[w - 1].right(); gap > 0.1 * size && gap < 0.7 * size) gaps << gap;
    }
    std::sort(gaps.begin(), gaps.end());
    const double space = gaps.isEmpty() ? 0.27 * size : gaps[gaps.size() / 2];
    const double room = (right - left) * (para.centered ? 1.1 : 1.0);  // (a heading may grow to both sides)

    // ---- lines
    struct Row {
        int from, to;
        double width;
        bool ends;  // the last of its part: not stretched
        double in;
    };
    QVector<Row> rows;
    for (int i = 0; i < words.size();) {
        const double in = i == 0 || words[i].starts ? indent : 0;
        double w = words[i].width;
        int e = i + 1;
        while (e < words.size() && !words[e].starts && w + space + words[e].width <= room - in + size * 0.08) w += space + words[e++].width;
        rows.push_back({i, e, w, e >= words.size() || words[e].starts, in});
        i = e;
    }
    double step = para.lineSpacing;
    if (nl > 1) step = (para.lines.last().baselineY - para.lines.first().baselineY) / (nl - 1);

    // ---- on the page
    doc.checkpoint(tr("Edit text"));
    PageEdit edit(doc, page);
    FPDF_PAGE pg = edit.page();
    QVector<FPDF_PAGEOBJECT> made;
    struct Move {
        FPDF_PAGEOBJECT o;
        double dx, dy;
    };
    QVector<Move> moves;
    struct Similar {
        QString word;
        double x, y, width;
    };
    QVector<Similar> others;
    QSet<int> stays;
    for (int k = 0; k < rows.size(); ++k) {
        const Row& row = rows[k];
        const qsizetype firstMade = made.size();
        // a line that has the same words as before is not touched
        if (k < nl && words[row.from].old == lineStart[k] && row.to - row.from == (k + 1 < nl ? lineStart[k + 1] : int(old.size())) - lineStart[k] &&
            words[row.to - 1].old == words[row.from].old + row.to - row.from - 1) {
            for (int o : para.lines[k].objects) stays.insert(o);
            for (int i = row.from; i < row.to; ++i)
                for (int o : old[words[i].old].small) stays.insert(o);
            continue;
        }
        const double y = k < nl ? para.lines[k].baselineY : para.lines.last().baselineY + (k - nl + 1) * step;
        const double base = g.toPdf(QPointF(0, y)).y();
        QStringList logical;
        for (int i = row.from; i < row.to; ++i) logical << words[i].text;
        const QStringList visual = logicalToVisual(logical.join(' '), para.rtl).split(' ', Qt::SkipEmptyParts);
        const QVector<int> at = drawnPlaces(logical, visual, para.rtl);
        QVector<int> order(visual.size(), -1);  // drawn place -> word
        for (int i = 0; i < at.size(); ++i) order[at[i] >= 0 ? at[i] : (para.rtl ? int(visual.size()) - 1 - i : i)] = row.from + i;
        const int n = row.to - row.from;
        double gap = space, wide = row.width;
        if (justified && !row.ends && n > 1) {
            gap = space + (room - row.in - row.width) / (n - 1);
            if (gap < space * 3) wide = room - row.in;
            else gap = space;
        }
        double x = para.centered ? (left + right - wide) / 2 : aligned ? (para.rtl ? right - row.in - wide : left + row.in) : para.alignRight ? right - wide : left;
        x = g.toPdf(QPointF(x, y)).x();
        for (int v = 0; v < order.size(); ++v) {
            if (order[v] < 0) continue;
            const New& w = words[order[v]];
            double dx = 0, dy = 0;
            if (w.old >= 0) {
                dx = x - old[w.old].rect.left();
                dy = base - old[w.old].base;
                for (int o : old[w.old].small) {
                    moves.push_back({FPDFPage_GetObject(pg, o), dx, dy});
                    stays.insert(o);
                }
            }
            if (w.old >= 0 && old[w.old].alone) {
                for (int o : old[w.old].objects) {
                    moves.push_back({FPDFPage_GetObject(pg, o), dx, dy});
                    stays.insert(o);
                }
            } else if (!w.look) others.push_back({w.text, x, y, w.width});
            else if (FPDF_PAGEOBJECT o = make(w, v < visual.size() ? visual[v] : w.drawn)) {
                float l = 0, b = 0, r = 0, t = 0;
                FPDFPageObj_GetBounds(o, &l, &b, &r, &t);
                FPDFPageObj_Transform(o, 1, 0, 0, 1, x - l, base - styleOf(w.look).m.f);
                made.push_back(o);
            }
            x += w.width + gap;
        }
        if (para.rtl) std::reverse(made.begin() + firstMade, made.end());  // content in reading order
    }
    for (const TextLine& l : para.lines) {
        remove += l.objects;
        for (const auto& x : smallBeside(p, tp, l)) remove << x.first;
    }
    remove.erase(std::remove_if(remove.begin(), remove.end(), [&](int o) { return stays.contains(o); }), remove.end());
    for (const Move& m : std::as_const(moves))
        if (m.o && (std::abs(m.dx) > 0.001 || std::abs(m.dy) > 0.001)) FPDFPageObj_Transform(m.o, 1, 0, 0, 1, m.dx, m.dy);
    removeObjects(edit, remove);
    for (FPDF_PAGEOBJECT o : std::as_const(made)) FPDFPage_InsertObject(pg, o);
    edit.commit();
    for (const Similar& w : std::as_const(others)) {
        const double x = g.toView(QPointF(w.x, 0)).x();
        placeTypeset(doc, page, typesetItem(page, {w.word}, similar, similarSize, para.lines.first().color, para.rtl, x - 1, w.width + 2, w.y, 0, Qt::AlignLeft), {}, true);
    }
    doc.notifyPageChanged(page);
    return others.isEmpty() ? EditResult::SameFont : EditResult::NewFont;
}
}  // namespace

EditResult replaceParagraph(PdfDocument& doc, const Paragraph& para, const QString& newTextIn) {
    if (!para.valid() || isScanText(doc, para.page(), para.lines.first().objects.first())) return EditResult::Failed;
    QString newText = newTextIn;
    newText.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    if (para.lines.size() == 1 && !newText.contains('\n')) return replaceLine(doc, para.lines.first(), newText);
    if (newText.trimmed() == para.text) return EditResult::SameFont;
    ParagraphFormat f = formatOf(para);
    const QString nw = newText.trimmed(), old = para.text;
    const int common = int(std::min(nw.size(), old.size()));
    int pre = 0, suf = 0;
    while (pre < common && nw[pre] == old[pre]) ++pre;
    while (suf < common - pre && nw[nw.size() - 1 - suf] == old[old.size() - 1 - suf]) ++suf;
    const int delta = int(nw.size() - old.size()), oldEnd = int(old.size()) - suf;
    // the change is inside one line (a letter, a number, a word): only that line is rewritten, in
    // the document's own font where it has the letters, the other lines are not touched (as in
    // Acrobat); a change across lines, or a line grown past the paragraph, re-wraps the paragraph
    if (!para.list) {
        int at = 0;
        for (const TextLine& l : para.lines) {
            const int start = int(old.indexOf(l.text, at));
            if (start < 0) break;
            const int end = start + int(l.text.size());
            at = end;
            if (pre < start || oldEnd > end) continue;
            const QString changed = nw.mid(start, l.text.size() + delta);
            if (changed.contains('\n') || nw.left(start) != old.left(start) || nw.mid(start + changed.size()) != old.mid(end)) break;
            // a centred heading keeps its centre only when its words stay where they are
            if (para.centered && changed.split(' ', Qt::SkipEmptyParts).size() != l.text.split(' ', Qt::SkipEmptyParts).size()) break;
            const QFontMetricsF fm = pointMetrics(similarFont(l), l.fontSize);
            // the line's new width, by how much the similar font says it grows
            const double grows = fm.horizontalAdvance(changed) / std::max(1.0, fm.horizontalAdvance(l.text));
            if (l.viewRect.width() * grows > para.viewRect.width() + l.fontSize) break;
            return replaceLine(doc, l, changed);
        }
    }
    // the words that look different keep their look where the text around them did not change
    auto map = [&](int p) { return p <= pre ? p : p >= oldEnd ? p + delta : std::min(p, pre + int(nw.size() - old.size()) + (oldEnd - pre)); };
    for (TextRun& r : f.runs) {
        const int a = map(r.start), b = map(r.start + r.length);
        r.start = a;
        r.length = std::max(0, b - a);
    }
    if (const EditResult own = wrapInOwnFonts(doc, para, nw); own != EditResult::Failed) return own;
    // a formula among the words cannot be set in a similar font: better no change than a spoiled formula
    if (std::any_of(nw.cbegin(), nw.cend(), [](QChar c) { return c.isSurrogate(); })) return EditResult::Failed;
    return replaceParagraph(doc, para, nw, f);
}

// ===================================================================== find and replace
namespace {
QRegularExpression findPattern(const QString& find, const ReplaceOptions& opt) {
    QString p = QRegularExpression::escape(find);
    // whole words: not inside a longer word (Hebrew letters count as letters)
    if (opt.wholeWord) p = QStringLiteral("(?<![\\p{L}\\p{N}])") + p + QStringLiteral("(?![\\p{L}\\p{N}])");
    return QRegularExpression(p, opt.matchCase ? QRegularExpression::NoPatternOption : QRegularExpression::CaseInsensitiveOption);
}
}  // namespace

int countMatches(PdfDocument& doc, const QString& find, const ReplaceOptions& opt) {
    if (find.isEmpty()) return 0;
    const QRegularExpression re = findPattern(find, opt);
    int n = 0;
    for (int p = 0; p < doc.pageCount(); ++p) {
        if (opt.onlyPage >= 0 && p != opt.onlyPage) continue;
        for (const auto& l : layout::pageLines(doc, p)) {
            auto it = re.globalMatch(l.text);
            while (it.hasNext()) {
                it.next();
                ++n;
            }
        }
    }
    return n;
}

int replaceAll(PdfDocument& doc, const QString& find, const QString& replaceWith, const ReplaceOptions& opt, QList<int>* pagesChanged,
               const std::function<bool(int, int)>& progress) {
    if (find.isEmpty()) return 0;
    const QRegularExpression re = findPattern(find, opt);
    int count = 0;
    doc.beginUndoGroup(tr("Replace"));
    // Putting a page together means writing and reading the whole document: many pages are changed first,
    // each in all its lines, and then put together in one go.
    struct Work {
        int page;
        QVector<QRectF> done;  // where it was done (a replacement that contains the words again)
        bool finished = false;
        bool single = false;   // the page was refused with all its changes: line by line then
        int lines = 0;         // changed since the pages were last put together
        int pending = 0;       // replaced since the pages were last put together
    };
    QVector<Work> work;
    for (int p = 0; p < doc.pageCount(); ++p)
        if (opt.onlyPage < 0 || p == opt.onlyPage) work.push_back({p, {}});
    const int total = int(work.size());
    QSet<int> changed;
    auto together = [&] {
        doc.flushPageEdits();
        const QSet<int> refused = doc.refusedPages();  // (a page that was left as it was: not counted)
        for (Work& w : work) {
            if (w.pending > 0 && !refused.contains(w.page)) {
                count += w.pending;
                changed << w.page;
            } else if (w.lines > 1 && !w.single) {
                w.single = true;
                w.finished = false;
                w.done.clear();
            }
            w.pending = w.lines = 0;
        }
    };
    // changes one line of the page; false: nothing is left to change there
    auto changeOne = [&](Work& w) {
        const int p = w.page;
        for (int guard = 0; guard < 2000; ++guard) {
            QPointF point;
            bool found = false;
            const auto lines = layout::pageLines(doc, p);
            for (const auto& l : lines) {
                for (auto it = re.globalMatch(l.text); it.hasNext() && !found;) {
                    // the first word of the match
                    const int at = int(it.next().capturedStart());
                    point = l.rect.center();
                    int pos = 0;
                    for (const auto& word : l.words) {
                        const int start = int(l.text.indexOf(word.text, pos));
                        if (start < 0) continue;
                        pos = start + int(word.text.size());
                        if (at < pos) {
                            point = word.rect.center();
                            break;
                        }
                    }
                    found = std::none_of(w.done.cbegin(), w.done.cend(), [&](const QRectF& r) { return r.contains(point); });
                }
                if (found) break;
            }
            if (!found) return false;
            // the editable line under it
            const TextLine line = lineAt(doc, p, point, true);
            const QRectF here(point.x() - 1, point.y() - 1, 2, 2);
            if (!line.valid() || isScanText(doc, p, line.objects.first())) {
                w.done << here;
                continue;
            }
            QString text = line.text;
            int times = 0;
            for (auto it = re.globalMatch(text); it.hasNext(); it.next()) ++times;
            if (times == 0) {
                w.done << here;
                continue;
            }
            text.replace(re, replaceWith);
            // (a longer text grows to the side it is read to)
            const double grows = std::max(0.0, line.viewRect.width() * (double(text.size()) / std::max<qsizetype>(1, line.text.size()) - 1)) * 1.3 + 2;
            w.done << line.viewRect.adjusted(line.rtl ? -grows : -1, -1, line.rtl ? 1 : grows, 1);
            const EditResult how = replaceLine(doc, line, text);
            if (how == EditResult::Later) {
                w.done.removeLast();
                return true;  // (after the pages are put together)
            }
            if (how == EditResult::Failed) continue;
            w.pending += times;
            ++w.lines;
            return true;
        }
        return false;
    };
    doc.setGathering(true);
    int finished = 0;
    bool stop = false;
    while (!work.isEmpty() && !stop) {
        int waiting = 0;
        for (Work& w : work) {
            if (progress && !progress(finished, total)) {
                stop = true;
                break;
            }
            bool more = true;
            for (int before = -1; more && w.pending != before;) {
                before = w.pending;
                more = changeOne(w);
                if (w.single) break;
            }
            if (!more) ++finished;
            if (w.pending > 0) ++waiting;
            w.finished = !more;
            if (waiting >= 40) {
                together();
                waiting = 0;
            }
        }
        together();
        work.erase(std::remove_if(work.begin(), work.end(), [](const Work& w) { return w.finished; }), work.end());
    }
    doc.setGathering(false);
    doc.endUndoGroup();
    QList<int> pages(changed.cbegin(), changed.cend());
    std::sort(pages.begin(), pages.end());
    for (int p : std::as_const(pages)) doc.notifyPageChanged(p);
    if (pagesChanged)
        for (int p : std::as_const(pages))
            if (!pagesChanged->contains(p)) pagesChanged->append(p);
    return count;
}

QString installedFamily(const QString& pdfName) { return findInstalled(pdfName); }

ParagraphFormat formatOf(const Paragraph& para) {
    ParagraphFormat f;
    if (!para.valid()) return f;
    const TextLine& first = para.lines.first();
    const QFont font = similarFont(first);
    f.family = font.family();
    f.size = first.fontSize;
    f.color = first.color.isValid() ? first.color : QColor(Qt::black);
    f.bold = first.bold;
    f.italic = first.italic;
    f.align = para.centered ? Qt::AlignHCenter : para.alignRight ? Qt::AlignRight : Qt::AlignLeft;
    f.lineSpacing = para.lineSpacing;
    f.width = para.viewRect.width();
    f.itemSpacing = para.itemSpacing;
    // underlined lines, and lines in another size or style than the first
    bool allUnder = true;
    for (const TextLine& l : para.lines) allUnder = allUnder && !l.underlines.isEmpty();
    f.underline = allUnder;
    int at = 0;
    for (const TextLine& l : para.lines) {
        const int len = int(l.text.size());
        const bool under = !l.underlines.isEmpty() && !allUnder;
        const bool otherSize = std::abs(l.fontSize - first.fontSize) > 0.3;
        if (under || otherSize || l.bold != first.bold || l.italic != first.italic || (l.color.isValid() && l.color != f.color)) {
            TextRun r;
            r.start = at;
            r.length = len;
            r.size = otherSize ? l.fontSize : 0;
            r.bold = l.bold;
            r.italic = l.italic;
            r.underline = under || allUnder;
            if (l.color.isValid() && l.color != f.color) r.color = l.color;
            f.runs << r;
        }
        at += len + 1;
    }
    return f;
}

EditResult replaceParagraph(PdfDocument& doc, const Paragraph& para, const QString& newTextIn, const ParagraphFormat& fIn) {
    if (!para.valid() || isScanText(doc, para.page(), para.lines.first().objects.first())) return EditResult::Failed;
    ParagraphFormat f = fIn;
    QString text = newTextIn;
    text.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    // trimmed, the words that look different keep their place
    int lead = 0;
    while (lead < text.size() && text[lead].isSpace()) ++lead;
    text = text.trimmed();
    for (TextRun& r : f.runs) r.start -= lead;
    const TextLine& first = para.lines.first();
    QFont font(f.family.isEmpty() ? similarFont(first).family() : f.family);
    font.setBold(f.bold);
    font.setItalic(f.italic);
    font.setUnderline(f.underline);
    // in place of the document's own font (not installed): letters as tall as the page's
    const double ink = f.inkScale > 0 ? f.inkScale : f.family == similarFont(first).family() ? inkScale(first, font) : 1.0;
    const double size = (f.size > 0 ? f.size : first.fontSize) * ink;
    RichSpec spec;
    spec.text = text;
    spec.f = f;
    spec.font = font;
    spec.size = size;
    spec.rtl = f.direction == 1 ? false : f.direction == 2 ? true : para.rtl;
    spec.spacing = f.lineSpacing > 0 ? f.lineSpacing : (para.lines.size() > 1 ? para.lineSpacing : size * 1.2);
    spec.itemSpacing = f.itemSpacing > 0 ? f.itemSpacing : para.itemSpacing;
    QVector<int> remove;
    const bool sameWords = text == para.text;
    if (!f.keepOld)
        for (const TextLine& l : para.lines) remove += l.objects + l.underlines;
    if (!f.keepOld && !sameWords) {  // the powers and indexes beside words that are gone
        YERIA_PDFIUM_LOCK;
        auto core = doc.core();
        for (const TextLine& l : para.lines)
            for (const auto& x : smallBeside(core->page(para.page()), core->textPage(para.page()), l)) remove << x.first;
    }
    // one line stays one line (it grows from its reading side); a paragraph wraps at its width
    bool oneLine = para.lines.size() == 1 && !text.contains('\n') && (f.width <= 0 || std::abs(f.width - para.viewRect.width()) < 0.5);
    double width = f.width > 0 ? f.width : para.viewRect.width();
    // a longer text (a translation) keeps to the paragraph's place: smaller letters, and a line that
    // still does not fit wraps
    if (f.fit) {
        const double room = f.room > 0 ? std::max(f.room, para.viewRect.width()) : para.viewRect.width() * 1.15 + size;
        const double tall = f.roomHeight > 0 ? std::max(f.roomHeight, para.viewRect.height()) : para.viewRect.height() + size * 0.6;
        const double spacing0 = spec.spacing;
        // the largest letters (down to half) with which it fits: on its line(s), or - a single line -
        // in two lines where there is room under it
        for (double k = 1.0; k >= 0.499; k -= 0.05) {
            RichSpec t = spec;
            t.size = size * k;
            t.spacing = spacing0 * k;
            spec.size = t.size;
            spec.spacing = t.spacing;
            if (!oneLine) {
                t.width = width * 1.02 + 1;
                const RichLines lay = layoutRich(t, &pointsDevice());
                if (lay.bottom - lay.top <= tall || k < 0.69) break;  // (body text no smaller than 70%)
                continue;
            }
            t.width = 0;
            if (layoutRich(t, &pointsDevice()).naturalWidth <= room) break;
            t.width = room;
            const RichLines two = layoutRich(t, &pointsDevice());
            if (k <= 0.86 && two.blocks.size() == 1 && two.blocks.front()->lineCount() <= 2 && two.bottom - two.top <= tall) {
                oneLine = false;
                width = room;
                break;
            }
        }
    }
    if (oneLine) {
        RichSpec natural = spec;
        natural.width = 0;
        // (with room to spare: a line that only just fits would still be broken)
        width = std::max(width, layoutRich(natural, &pointsDevice()).naturalWidth + size * 0.5 + std::abs(f.letterSpacing) * 2 + 2);
    }
    // (a little room when only the look changes: a line that filled the paragraph must still fit after a round trip)
    // (and a heading: its lines are lines of their own, and may grow to both sides)
    const bool middle = (f.align & Qt::AlignHorizontal_Mask) == Qt::AlignHCenter;
    spec.width = oneLine ? width : middle ? width * 1.1 + 1 : sameWords ? width * 1.02 + 1 : width + 0.5;
    // where it goes: the edge the text is aligned to stays put
    const bool anchorRight = para.lines.size() > 1 ? para.alignRight : para.rtl;
    double left = anchorRight ? para.viewRect.right() - spec.width - 1 : para.viewRect.left() - 1;
    if (middle) left = para.viewRect.center().x() - spec.width / 2 - 1;
    left += f.offset.x();
    const double baseline = first.baselineY + f.offset.y();
    doc.checkpoint(QCoreApplication::translate("TextEdit", "Format text"));
    if (text.isEmpty()) {
        YERIA_PDFIUM_LOCK;
        PageEdit edit(doc, para.page());
        removeObjects(edit, remove);
        edit.commit();
    } else if (!placeTypeset(doc, para.page(), typesetRich(para.page(), spec, left, baseline), remove, simpleScript(text))) {
        return EditResult::Failed;
    }
    doc.notifyPageChanged(para.page());
    return EditResult::NewFont;
}

EditResult copyLook(PdfDocument& doc, const Paragraph& source, const Paragraph& target) {
    if (!source.valid() || !target.valid() || isScanText(doc, target.page(), target.lines.first().objects.first())) return EditResult::Failed;
    auto core = doc.core();
    // ---- 1. in the source's own font (the document's, often not installed), where it has the letters
    {
        YERIA_PDFIUM_LOCK;
        FPDF_PAGE sp = core->page(source.page());
        FPDF_TEXTPAGE stp = core->textPage(source.page());
        FPDF_PAGEOBJECT so = sp ? FPDFPage_GetObject(sp, source.lines.first().objects.first()) : nullptr;
        if (so && stp && FPDFPageObj_GetType(so) == FPDF_PAGEOBJ_TEXT) {
            const WordStyle src = styleOf(so);
            bool fits = true;
            const FontLetters letters = fontLetters(sp, core->geom(source.page()), stp, textObjects(sp, stp));
            if (FPDFFont_GetIsEmbedded(src.font)) {
                const QSet<QChar> have = letters.have.value(src.font);
                for (const TextLine& l : target.lines)
                    for (QChar c : l.text)
                        if (!c.isSpace() && !have.contains(c)) fits = false;
            }
            if (fits) {
                doc.checkpoint(tr("Format painter"));
                PageEdit edit(doc, target.page());
                FPDF_PAGE tp = edit.page();
                QVector<int> old;
                for (const TextLine& l : target.lines) {
                    FPDF_PAGEOBJECT first = FPDFPage_GetObject(tp, l.objects.first());
                    if (!first) continue;
                    FS_MATRIX m{};
                    FPDFPageObj_GetMatrix(first, &m);
                    WordStyle st = src;
                    st.m.e = m.e;
                    st.m.f = m.f;  // on the target's own baseline
                    TextLine plain = l;
                    plain.wordRects.clear();  // set a space apart: the letters are of another size
                    placeWords(doc.handle(), edit, st, letters.stored(src.font, logicalToVisual(l.text, l.rtl)), plain, core->geom(target.page()).toPdf(l.viewRect), false);
                    old += l.objects;
                }
                removeObjects(edit, old);
                edit.commit();
                doc.notifyPageChanged(target.page());
                return EditResult::SameFont;
            }
        }
    }
    // ---- 2. typeset in the closest installed font, with the source's look
    ParagraphFormat f = formatOf(target);
    const ParagraphFormat s = formatOf(source);
    {
        QFont sf(s.family);
        sf.setBold(s.bold);
        sf.setItalic(s.italic);
        f.inkScale = inkScale(source.lines.first(), sf);  // as tall as the source's letters
    }
    f.fit = true;  // a paragraph with bigger letters keeps to its place
    f.family = s.family;
    f.size = s.size;
    f.color = s.color;
    f.bold = s.bold;
    f.italic = s.italic;
    f.underline = s.underline;
    f.letterSpacing = s.letterSpacing;
    f.stretch = s.stretch;
    f.runs.clear();
    return replaceParagraph(doc, target, target.text, f);
}

}  // namespace yeria::textedit
