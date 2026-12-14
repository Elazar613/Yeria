#include "core/FormDetect.h"

#include "core/Layout.h"
#include "core/PdfDocument.h"
#include "core/QpdfTools.h"

#include <QCoreApplication>
#include <QHash>
#include <QImage>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <cstdio>
#include <cmath>
#include <fpdf_annot.h>

namespace yeria {
namespace formdetect {

namespace {

constexpr double kScale = 2.0;  // render scale: 2 pixels per point

struct Page {
    QImage img;
    QSizeF size;
    QVector<layout::Line> lines;
    QVector<QLineF> hs, vs;
    QVector<QRectF> taken;  // existing fields and fields found so far
};

QRect px(const QRectF& pt, const QImage& img) {
    return QRectF(pt.topLeft() * kScale, pt.size() * kScale).toRect().intersected(img.rect());
}

// dark pixels in a region (ink of text and lines)
int dark(const Page& pg, const QRectF& ptRect, int below = 170) {
    const QRect r = px(ptRect, pg.img);
    int n = 0;
    for (int y = r.top(); y <= r.bottom(); ++y) {
        const auto* row = reinterpret_cast<const QRgb*>(pg.img.constScanLine(y));
        for (int x = r.left(); x <= r.right(); ++x)
            if (qGray(row[x]) < below) ++n;
    }
    return n;
}

// empty enough to write in: a few stray pixels (antialiasing, a speck) are allowed
bool empty(const Page& pg, const QRectF& r) { return dark(pg, r) <= std::max(4, int(r.width() * r.height() * kScale * kScale * 0.004)); }

bool overlapsTaken(const Page& pg, const QRectF& r) {
    for (const QRectF& t : pg.taken) {
        const QRectF i = t.intersected(r);
        if (i.isEmpty()) continue;
        const double small = std::min(t.width() * t.height(), r.width() * r.height());
        if (small <= 0 || i.width() * i.height() > small * 0.25) return true;
    }
    return false;
}

QString cleanLabel(QString s) {
    s = s.trimmed();
    static const QRegularExpression edge(QStringLiteral("^[\\s:_.\\x{2026}\\-*]+|[\\s:_.\\x{2026}\\-*]+$"));
    s.remove(edge);
    if (s.size() > 40) s = s.left(40).trimmed();
    // a name has letters: a number beside an empty box is data in a table, not a label
    if (std::none_of(s.cbegin(), s.cend(), [](QChar c) { return c.isLetter(); })) return {};
    return s;
}

double fontFor(double labelSize, double boxHeight) {
    double s = labelSize > 0 ? labelSize : 10;
    s = std::min(s, boxHeight * 0.72);
    return std::clamp(s, 6.0, 14.0);
}

// a frame with nothing inside
bool looksLikeBox(const Page& pg, const QRectF& r) {
    if (r.width() < 4 || r.height() < 4) return false;
    const QRectF inner = r.adjusted(r.width() * 0.3, r.height() * 0.3, -r.width() * 0.3, -r.height() * 0.3);
    return dark(pg, inner) <= 2 && dark(pg, r) >= int((r.width() + r.height()) * kScale);
}

// a line that shows on the page (not cut away by a clipping path, not white on white)
bool visible(const Page& pg, const QLineF& l) {
    const int n = 16;
    int seen = 0;
    for (int i = 0; i < n; ++i) {
        const QPointF p = l.pointAt((i + 0.5) / n);
        // a thin or light grey line is pale once drawn: anything darker than the paper counts
        if (dark(pg, QRectF(p.x() - 1.5, p.y() - 1.5, 3, 3), 238) > 0) ++seen;
    }
    return seen >= n * 0.7;
}

bool isBoxChar(const QString& t) {
    // Unicode boxes, and the Wingdings ones (private codes, which in another symbol font may be
    // something else: the picture is checked too, see looksLikeBox)
    static const QString boxes = QString::fromUtf16(u"□☐❏❐❑❒◻▢⬜");
    return t.size() == 1 && boxes.contains(t[0]);
}

// the text line nearest to `r` on its row, outside it, within `reach` points; for a table
// cell also the line just above it (a column heading)
QString labelBeside(const Page& pg, const QRectF& r, double reach, bool* rtl, double* size) {
    const layout::Line* best = nullptr;
    double bestDist = reach;
    for (const auto& l : pg.lines) {
        const double cy = l.rect.center().y();
        if (cy < r.top() - 2 || cy > r.bottom() + 2) continue;
        double d = -1;
        if (l.rect.right() <= r.left() + 2) d = r.left() - l.rect.right();
        else if (l.rect.left() >= r.right() - 2) d = l.rect.left() - r.right();
        if (d < 0 || d > bestDist) continue;
        bestDist = d;
        best = &l;
    }
    if (!best) return {};
    *rtl = best->rtl;
    *size = best->size;
    if (best->words.size() <= 4) return cleanLabel(best->text);
    // a long line ("... ID number ____"): the few words next to the field name it
    QVector<int> order(best->words.size());
    for (int i = 0; i < order.size(); ++i) order[i] = i;
    auto dist = [&](int i) {
        const QRectF w = best->words[i].rect;
        return w.right() <= r.left() + 2 ? r.left() - w.right() : w.left() - r.right();
    };
    std::sort(order.begin(), order.end(), [&](int a, int b) { return dist(a) < dist(b); });
    order.resize(3);
    std::sort(order.begin(), order.end());
    QStringList words;
    for (int i : order) words << best->words[i].text;
    return cleanLabel(words.join(QLatin1Char(' ')));
}

QString labelAbove(const Page& pg, const QRectF& r, double reach, bool* rtl, double* size) {
    const layout::Line* best = nullptr;
    double bestDist = reach;
    for (const auto& l : pg.lines) {
        if (l.rect.bottom() > r.top() + 2) continue;
        const double d = r.top() - l.rect.bottom();
        const double overlap = std::min(l.rect.right(), r.right()) - std::max(l.rect.left(), r.left());
        if (d > bestDist || overlap < std::min(l.rect.width(), r.width()) * 0.5) continue;
        bestDist = d;
        best = &l;
    }
    if (!best) return {};
    *rtl = best->rtl;
    *size = best->size;
    return cleanLabel(best->text);
}

// the words printed just under a line ("signature", "date"); several labels may share one
// text line under a row of lines, so the words under this line only are taken
QString labelBelow(const Page& pg, const QRectF& r, double reach, bool* rtl, double* size) {
    const layout::Line* best = nullptr;
    double bestDist = reach;
    for (const auto& l : pg.lines) {
        if (l.rect.top() < r.bottom() - 1) continue;
        const double d = l.rect.top() - r.bottom();
        if (d > bestDist) continue;
        bool under = false;
        for (const auto& w : l.words) under = under || (w.rect.center().x() > r.left() && w.rect.center().x() < r.right());
        if (!under) continue;
        bestDist = d;
        best = &l;
    }
    if (!best) return {};
    QStringList words;
    for (const auto& w : best->words)
        if (w.rect.center().x() > r.left() - 4 && w.rect.center().x() < r.right() + 4) words << w.text;
    *rtl = best->rtl;
    *size = best->size;
    return cleanLabel(words.join(QLatin1Char(' ')));
}

void add(QVector<Guess>& out, Page& pg, Guess g) {
    if (g.rect.width() < 6 || g.rect.height() < 6 || overlapsTaken(pg, g.rect)) return;
    if (!QRectF(QPointF(0, 0), pg.size).adjusted(-1, -1, 1, 1).contains(g.rect)) return;
    pg.taken << g.rect;
    out << g;
}

// ---------------------------------------------------------------- boxes in ruled tables
void boxes(QVector<Guess>& out, Page& pg, int page) {
    QVector<QLineF> hs = pg.hs;
    std::sort(hs.begin(), hs.end(), [](const QLineF& a, const QLineF& b) { return a.y1() < b.y1(); });
    for (int i = 0; i < hs.size(); ++i) {
        for (int j = i + 1; j < hs.size(); ++j) {
            const QLineF& T = hs[i];
            const QLineF& B = hs[j];
            const double h = B.y1() - T.y1();
            if (h < 5) continue;
            if (h > 90) break;
            const double x1 = std::max(std::min(T.x1(), T.x2()), std::min(B.x1(), B.x2()));
            const double x2 = std::min(std::max(T.x1(), T.x2()), std::max(B.x1(), B.x2()));
            if (x2 - x1 < 5) continue;
            // the vertical lines that join the two
            QVector<double> xs;
            for (const QLineF& v : pg.vs) {
                const double x = v.x1();
                const double top = std::min(v.y1(), v.y2()), bottom = std::max(v.y1(), v.y2());
                if (x < x1 - 1.5 || x > x2 + 1.5 || top > T.y1() + 2 || bottom < B.y1() - 2) continue;
                xs << x;
            }
            std::sort(xs.begin(), xs.end());
            xs.erase(std::unique(xs.begin(), xs.end(), [](double a, double b) { return std::abs(a - b) < 1.5; }), xs.end());
            for (int k = 0; k + 1 < xs.size(); ++k) {
                QRectF cell(xs[k], T.y1(), xs[k + 1] - xs[k], h);
                if (cell.width() < 5) continue;
                // a row of narrow boxes (one digit each, like a date or an ID number) is one field
                const auto narrow = [&](int a) { return a >= 0 && a + 1 < xs.size() && xs[a + 1] - xs[a] < 24 && xs[a + 1] - xs[a] >= 5; };
                bool comb = false, combEmpty = true;
                if (narrow(k) && (narrow(k - 1) || narrow(k + 1))) {
                    int e = k;
                    while (narrow(e + 1)) ++e;
                    // each little box on its own: the lines between them are not writing
                    for (int c = k; c <= e; ++c)
                        combEmpty = combEmpty && empty(pg, QRectF(xs[c] + 1.5, T.y1() + 1.5, xs[c + 1] - xs[c] - 3, h - 3));
                    cell = QRectF(xs[k], T.y1(), xs[e + 1] - xs[k], h);
                    k = e;
                    comb = true;
                    if (!combEmpty) continue;
                }
                // the cell is the space between neighbouring lines: no line runs through it
                bool split = false;
                for (int m = i + 1; m < j && !split; ++m) {
                    const QLineF& M = hs[m];
                    const double ov = std::min(std::max(M.x1(), M.x2()), cell.right()) - std::max(std::min(M.x1(), M.x2()), cell.left());
                    split = ov > cell.width() * 0.6;
                }
                if (split) continue;
                QRectF inner = cell.adjusted(1.5, 1.5, -1.5, -1.5);
                QString inLabel;
                bool inRtl = false;
                double inSize = 0;
                if (!comb && !empty(pg, inner)) {
                    // its own name at the top, empty paper under it
                    // (the words, not the lines: the names of a row of boxes are often one text line)
                    QStringList words;
                    QRectF textRect;
                    bool tooLow = false;
                    for (const auto& l : pg.lines)
                        for (const auto& w : l.words)
                            if (cell.contains(w.rect.center())) {
                                words << w.text;
                                textRect = textRect.isNull() ? w.rect : textRect.united(w.rect);
                                tooLow = tooLow || w.rect.bottom() > cell.top() + cell.height() * 0.55;
                                inRtl = l.rtl;
                                inSize = l.size;
                            }
                    if (words.isEmpty() || words.size() > 5 || tooLow) continue;
                    const QRectF below(inner.left(), textRect.bottom() + 1, inner.width(), inner.bottom() - textRect.bottom() - 1);
                    if (below.height() < 9 || !empty(pg, below)) continue;
                    inner = below;
                    inLabel = cleanLabel(words.join(QLatin1Char(' ')));
                }
                Guess g;
                g.page = page;
                g.source = QStringLiteral("box");
                const bool square = inLabel.isEmpty() && !comb && cell.width() <= 18 && cell.height() <= 18 && std::abs(cell.width() - cell.height()) < 3.5;
                if (square) {
                    g.kind = Guess::Kind::CheckBox;
                    g.rect = cell.adjusted(0.8, 0.8, -0.8, -0.8);
                    g.label = labelBeside(pg, cell, 40, &g.rtl, &g.fontSize);
                    add(out, pg, g);
                    continue;
                }
                if (cell.height() < 11 || cell.width() < 20) continue;
                if (cell.height() < 16 && cell.width() > pg.size.width() * 0.5) continue;  // a band under a heading
                g.rect = inner;
                g.label = inLabel;
                g.rtl = inRtl;
                g.fontSize = inSize;
                if (g.label.isEmpty()) g.label = labelBeside(pg, cell, 60, &g.rtl, &g.fontSize);
                if (g.label.isEmpty()) g.label = labelAbove(pg, cell, 30, &g.rtl, &g.fontSize);
                if (g.label.isEmpty()) continue;  // an empty box without a name is decoration
                // a column headed "mark" ("סמן", "X") is made of check boxes
                static const QRegularExpression mark(QStringLiteral("^(\\x{05E1}\\x{05DE}\\x{05DF}|\\x{05E1}\\x{05DE}\\x{05E0}\\x{05D9}|X|V|Mark|Check)$"),
                                                     QRegularExpression::CaseInsensitiveOption);
                if (mark.match(g.label).hasMatch() && cell.width() <= 60 && cell.height() <= 60) {
                    const double side = std::min({cell.width(), cell.height(), 16.0});
                    g.kind = Guess::Kind::CheckBox;
                    g.rect = QRectF(cell.center() - QPointF(side / 2, side / 2), QSizeF(side, side));
                    bool r2 = false;
                    double s2 = 0;
                    const QString beside = labelBeside(pg, cell, 40, &r2, &s2);  // what is being marked
                    if (!beside.isEmpty()) g.label = beside;
                    add(out, pg, g);
                    continue;
                }
                g.fontSize = fontFor(g.fontSize, std::min(inner.height(), 18.0));
                add(out, pg, g);
            }
        }
    }
}

// ---------------------------------------------------------------- check boxes drawn as letters
void boxGlyphs(QVector<Guess>& out, Page& pg, int page) {
    for (const auto& l : pg.lines)
        for (int w = 0; w < l.words.size(); ++w) {
            const QString& wt = l.words[w].text;
            // a box character, or any single sign (not a letter or digit) drawn as an empty box -
            // symbol fonts give their boxes all kinds of codes
            const bool sign = wt.size() == 1 && !wt[0].isLetterOrNumber() && !wt[0].isSpace();
            if (!isBoxChar(wt) && !sign) continue;
            const QRectF r = l.words[w].rect;
            if (r.width() < 4 || r.width() > 20 || r.height() > 22) continue;
            if (!looksLikeBox(pg, r.adjusted(-0.5, -0.5, 0.5, 0.5))) continue;
            const double s = std::max(r.width(), r.height()) * 0.9;
            Guess g;
            g.page = page;
            g.kind = Guess::Kind::CheckBox;
            g.source = QStringLiteral("check");
            g.rect = QRectF(r.center() - QPointF(s / 2, s / 2), QSizeF(s, s));
            g.rtl = l.rtl;
            int boxesOnLine = 0;
            for (const auto& o : l.words) boxesOnLine += isBoxChar(o.text) ? 1 : 0;
            if (boxesOnLine == 1) {  // "☐ new request": the line names it
                QStringList rest;
                for (const auto& o : l.words)
                    if (!isBoxChar(o.text) && rest.size() < 6) rest << o.text;
                g.label = cleanLabel(rest.join(QLatin1Char(' ')));
            } else {  // "yes ☐ no ☐": the nearest word
                double best = 1e9;
                for (const auto& o : l.words) {
                    if (isBoxChar(o.text)) continue;
                    const double d = std::abs(o.rect.center().x() - r.center().x());
                    if (d < best) {
                        best = d;
                        g.label = cleanLabel(o.text);
                    }
                }
            }
            add(out, pg, g);
        }
}

// ---------------------------------------------------------------- "Name: ______" and "Name ........"
void underscores(QVector<Guess>& out, Page& pg, int page) {
    static const QRegularExpression run(QStringLiteral("^(?=.*[_.\\x{2026}]{3})[_.\\x{2026}/\\-]{5,}$"));
    static const QRegularExpression joined(QStringLiteral("^(.*[^_.\\x{2026}])([_.\\x{2026}]{4,})$"));
    static const QRegularExpression leading(QStringLiteral("^([_.\\x{2026}]{4,})([^_.\\x{2026}].*)$"));
    for (const auto& l : pg.lines) {
        int labelFrom = 0;
        for (int w = 0; w < l.words.size(); ++w) {
            const QString t = l.words[w].text;
            const QRectF r = l.words[w].rect;
            QRectF field;
            QString label;
            QString after;  // a label written after the line ("______ date")
            if (run.match(t).hasMatch()) {
                field = r;
            } else if (const auto m = joined.match(t); m.hasMatch()) {
                const double share = double(m.captured(2).size()) / t.size();
                field = l.rtl ? QRectF(r.left(), r.top(), r.width() * share, r.height())
                              : QRectF(r.right() - r.width() * share, r.top(), r.width() * share, r.height());
                label = m.captured(1);
            } else if (const auto m2 = leading.match(t); m2.hasMatch()) {
                const double share = double(m2.captured(1).size()) / t.size();
                field = l.rtl ? QRectF(r.right() - r.width() * share, r.top(), r.width() * share, r.height())
                              : QRectF(r.left(), r.top(), r.width() * share, r.height());
                after = m2.captured(2);
            } else {
                continue;
            }
            QString before;
            for (int k = labelFrom; k < w; ++k) before += l.words[k].text + QLatin1Char(' ');
            label = cleanLabel(before + label);
            if (label.isEmpty()) label = cleanLabel(after);
            if (label.isEmpty() && w + 1 < l.words.size() && !run.match(l.words[w + 1].text).hasMatch())
                label = cleanLabel(l.words[w + 1].text);
            labelFrom = w + 1;
            if (field.width() < 24) continue;
            // dots leading to a page number: a table of contents
            static const QRegularExpression number(QStringLiteral("^\\d{1,4}$"));
            const bool dotsOnly = !t.contains(QLatin1Char('_'));
            if (dotsOnly && ((w + 1 < l.words.size() && number.match(l.words[w + 1].text).hasMatch()) || after.contains(QRegularExpression(QStringLiteral("^\\d{1,4}$")))))
                continue;
            if (field.width() > pg.size.width() * 0.6 && cleanLabel(before).isEmpty()) continue;
            // dots sit on the baseline; underscores a little below it
            const bool dots = !t.contains(QLatin1Char('_'));
            const double bottom = dots ? l.baseline + 1.5 : std::max(field.bottom(), l.baseline + 1.0);
            const double h = std::clamp(l.size * 1.5, 12.0, 20.0);
            const QRectF box(field.left(), bottom - h, field.width(), h - 1.0);
            // already written in? (the slashes of a date line "__/__/__" are part of it)
            if (!t.contains(QLatin1Char('/')) && !empty(pg, QRectF(box.left() + 2, box.top(), box.width() - 4, box.height() - (dots ? 3.5 : 2.5))))
                continue;
            Guess g;
            g.page = page;
            g.source = QStringLiteral("underscore");
            g.rect = box;
            g.label = label;
            g.rtl = l.rtl;
            g.fontSize = fontFor(l.size, h);
            if (g.label.isEmpty()) {  // the name printed under the line ("signature", "date")
                bool rtl = false;
                double size = 0;
                g.label = labelBelow(pg, QRectF(box.left(), box.bottom(), box.width(), 1), 16, &rtl, &size);
            }
            add(out, pg, g);
        }
    }
}

// ---------------------------------------------------------------- lines one under another: a box to write a few lines in
void linedAreas(QVector<Guess>& out, Page& pg, int page) {
    QVector<QLineF> hs = pg.hs;
    std::sort(hs.begin(), hs.end(), [](const QLineF& a, const QLineF& b) { return a.y1() < b.y1(); });
    QVector<bool> used(hs.size(), false);
    for (int i = 0; i < hs.size(); ++i) {
        if (used[i]) continue;
        const double x1 = std::min(hs[i].x1(), hs[i].x2()), x2 = std::max(hs[i].x1(), hs[i].x2());
        if (x2 - x1 < 120) continue;
        QVector<int> group{i};
        double last = hs[i].y1();
        for (int j = i + 1; j < hs.size(); ++j) {
            const double gap = hs[j].y1() - last;
            if (gap < 9) continue;
            if (gap > 30) break;
            const double a = std::min(hs[j].x1(), hs[j].x2()), b = std::max(hs[j].x1(), hs[j].x2());
            if (std::abs(a - x1) > 3 || std::abs(b - x2) > 3) continue;
            if (!empty(pg, QRectF(x1 + 2, last + 2, x2 - x1 - 4, gap - 4))) break;
            group << j;
            last = hs[j].y1();
        }
        if (group.size() < 3) continue;
        const double top = hs[group.first()].y1(), bottom = hs[group.last()].y1();
        const double lineGap = (bottom - top) / (group.size() - 1);
        Guess g;
        g.page = page;
        g.source = QStringLiteral("lines");
        g.rect = QRectF(x1, top - lineGap + 2, x2 - x1, bottom - top + lineGap - 3);
        g.label = labelAbove(pg, QRectF(x1, top - lineGap, x2 - x1, 1), 40, &g.rtl, &g.fontSize);
        if (g.label.isEmpty()) continue;
        g.fontSize = fontFor(g.fontSize, lineGap);
        const int before = int(out.size());
        add(out, pg, g);
        if (out.size() > before)
            for (int k : group) used[k] = true;
    }
    QVector<QLineF> rest;
    for (int i = 0; i < hs.size(); ++i)
        if (!used[i]) rest << hs[i];
    pg.hs = rest;  // the single lines are looked at next
}

// ---------------------------------------------------------------- a drawn line to write on
void writingLines(QVector<Guess>& out, Page& pg, int page) {
    for (const QLineF& rule : pg.hs) {
        const double x1 = std::min(rule.x1(), rule.x2()), x2 = std::max(rule.x1(), rule.x2()), y = rule.y1();
        const double len = x2 - x1;
        // (the top and bottom margins hold page headers and footers, not things to fill in)
        if (len < 36 || len > pg.size.width() * 0.8 || y < 50 || y > pg.size.height() - 45) continue;
        // a line that is part of a box (a vertical line meets its end) belongs to a table
        bool boxed = false;
        for (const QLineF& v : pg.vs) {
            const double top = std::min(v.y1(), v.y2()), bottom = std::max(v.y1(), v.y2());
            if ((std::abs(v.x1() - x1) < 2 || std::abs(v.x1() - x2) < 2) && top < y + 2 && bottom > y - 2 && bottom - top > 6) boxed = true;
        }
        if (boxed) continue;
        // room above it
        double h = 0;
        for (double tryH : {20.0, 17.0, 14.0, 12.0})
            if (empty(pg, QRectF(x1 + 1.5, y - tryH, len - 3, tryH - 1.5))) {
                h = tryH;
                break;
            }
        if (h == 0) continue;
        const QRectF box(x1, y - h, len, h - 1.0);
        Guess g;
        g.page = page;
        g.source = QStringLiteral("line");
        g.rect = box;
        g.label = labelBeside(pg, QRectF(x1, y - 16, len, 16), 45, &g.rtl, &g.fontSize);
        if (g.label.isEmpty()) g.label = labelBelow(pg, QRectF(x1, y, len, 1), 14, &g.rtl, &g.fontSize);  // "signature" under the line
        if (g.label.isEmpty()) continue;  // a line with no name is a separator
        g.fontSize = fontFor(g.fontSize, h);
        add(out, pg, g);
    }
}

// ---------------------------------------------------------------- "Name:" and empty paper after it
void colonLabels(QVector<Guess>& out, Page& pg, int page, int otherFields) {
    QVector<Guess> found;
    for (const auto& l : pg.lines) {
        const QString t = l.text.trimmed();
        if (!t.endsWith(QLatin1Char(':')) || t.size() < 3 || t.size() > 30 || l.size < 6 || l.size > 20) continue;
        static const QRegularExpression digits(QStringLiteral("\\d{3,}"));
        if (t.contains(digits)) continue;
        const QString label = cleanLabel(t);
        if (label.size() < 2 || l.words.size() > 4) continue;
        // the last line of a paragraph ("... in these cases:") introduces what follows
        bool paragraph = false;
        for (const auto& o : pg.lines) {
            if (&o == &l || o.rect.bottom() > l.rect.top() + 1 || l.rect.top() - o.rect.bottom() > l.size * 0.9) continue;
            const double startEdge = l.rtl ? std::abs(o.rect.right() - l.rect.right()) : std::abs(o.rect.left() - l.rect.left());
            if (startEdge < l.size && o.rect.width() > l.rect.width() * 1.5) paragraph = true;
        }
        if (paragraph) continue;
        // how far the paper is empty on the far side of the colon
        const double gap = l.size * 0.5;
        const double band = l.rect.height();
        double room = 0;
        const double limit = std::min(240.0, l.rtl ? l.rect.left() - gap - 24 : pg.size.width() - 24 - (l.rect.right() + gap));
        for (double w = 10; w <= limit; w += 10) {
            const QRectF probe = l.rtl ? QRectF(l.rect.left() - gap - w, l.rect.top() + 1, 10, band - 2)
                                       : QRectF(l.rect.right() + gap + w - 10, l.rect.top() + 1, 10, band - 2);
            if (!empty(pg, probe)) break;
            room = w;
        }
        if (room < 70) continue;
        const double width = std::min(room - 6, 220.0);
        // a heading ("Features:") has its text on the lines under it, across the empty room
        const QRectF roomRect = l.rtl ? QRectF(l.rect.left() - gap - width, l.rect.top(), width, l.rect.height())
                                      : QRectF(l.rect.right() + gap, l.rect.top(), width, l.rect.height());
        bool heading = false;
        for (const auto& o : pg.lines) {
            if (o.rect.top() < l.rect.bottom() - 1 || o.rect.top() - l.rect.bottom() > l.size * 2.2) continue;
            const double ov = std::min(o.rect.right(), roomRect.right()) - std::max(o.rect.left(), roomRect.left());
            if (ov > roomRect.width() * 0.5 && !o.text.trimmed().endsWith(QLatin1Char(':'))) heading = true;
        }
        if (heading) continue;
        const double h = std::clamp(l.size * 1.5, 12.0, 20.0);
        const double bottom = l.baseline + l.size * 0.25;
        Guess g;
        g.page = page;
        g.source = QStringLiteral("colon");
        g.rect = l.rtl ? QRectF(l.rect.left() - gap - width, bottom - h, width, h) : QRectF(l.rect.right() + gap, bottom - h, width, h);
        g.label = label;
        g.rtl = l.rtl;
        g.fontSize = fontFor(l.size, h);
        found << g;
    }
    // "Label:" with empty paper after it is a weak sign (instructions end with a colon too):
    // trusted on a page that is clearly a form, or in a list of labels one under another
    for (const Guess& g : found) {
        int aligned = 0;
        for (const Guess& o : found) {
            const double edge = g.rtl ? std::abs(o.rect.right() - g.rect.right()) : std::abs(o.rect.left() - g.rect.left());
            if (&o != &g && edge < 6 && std::abs(o.rect.top() - g.rect.top()) < 120) ++aligned;
        }
        if (otherFields >= 2 || aligned >= 1) add(out, pg, g);
    }
}

}  // namespace

QVector<Guess> detect(PdfDocument& doc, const QList<int>& pagesIn, const std::function<bool(int, int)>& progress) {
    QList<int> pages = pagesIn;
    if (pages.isEmpty())
        for (int i = 0; i < doc.pageCount(); ++i) pages << i;
    QVector<Guess> out;
    int done = 0;
    for (int p : pages) {
        if (progress && !progress(done, int(pages.size()))) break;
        ++done;
        if (p < 0 || p >= doc.pageCount()) continue;
        Page pg;
        pg.size = doc.pageSize(p);
        pg.lines = layout::pageLines(doc, p);
        if (pg.lines.isEmpty()) continue;  // a scan without text: nothing to read the labels from
        pg.img = doc.render(p, kScale, false).convertToFormat(QImage::Format_RGB32);
        layout::pageRuleLines(doc, p, &pg.hs, &pg.vs);
        const bool debug = qEnvironmentVariableIsSet("YERIA_FD_DEBUG");
        if (debug) fprintf(stderr, "page %d: %d lines, %d+%d rules", p + 1, int(pg.lines.size()), int(pg.hs.size()), int(pg.vs.size()));
        for (QVector<QLineF>* rules : {&pg.hs, &pg.vs})
            rules->erase(std::remove_if(rules->begin(), rules->end(), [&](const QLineF& l) { return !visible(pg, l); }), rules->end());
        if (debug) fprintf(stderr, ", %d+%d visible\n", int(pg.hs.size()), int(pg.vs.size()));
        for (const auto& a : doc.annotations(p))
            if (a.subtype == FPDF_ANNOT_WIDGET) pg.taken << a.rect;
        const int before = int(out.size());
        boxes(out, pg, p);
        boxGlyphs(out, pg, p);
        underscores(out, pg, p);
        linedAreas(out, pg, p);
        writingLines(out, pg, p);
        colonLabels(out, pg, p, int(out.size()) - before);
        // a page where almost everything looks like a field is a drawing or a grid, not a form
        if (out.size() - before > 150) out.resize(before);
    }
    if (progress) progress(done, int(pages.size()));
    return out;
}

QByteArray makeFields(PdfDocument& doc, const QVector<Guess>& guesses, int* added, const std::function<void(int, int)>& progress) {
    QByteArray bytes = doc.saveToBytes();
    QSet<QString> names;
    for (const auto& f : qpdftools::listFields(bytes, doc.password())) names << f.name;
    int n = 0, ok = 0;
    for (const auto& g : guesses) {
        if (progress) progress(n, int(guesses.size()));
        ++n;
        qpdftools::FieldSpec s;
        s.kind = g.kind == Guess::Kind::CheckBox ? qpdftools::FieldKind::CheckBox : qpdftools::FieldKind::Text;
        QString base = g.label.isEmpty() ? QCoreApplication::translate("yeria::formdetect", "Field") : g.label;
        base.replace(QLatin1Char('.'), QLatin1Char(' '));  // a dot in a name makes a field hierarchy
        base = base.simplified();
        QString name = base;
        for (int i = 2; names.contains(name); ++i) name = QStringLiteral("%1 %2").arg(base).arg(i);
        names << name;
        s.name = name;
        s.tooltip = g.label;
        s.plain = true;  // the form already draws its boxes and lines
        s.page = g.page;
        s.rect = doc.pageGeom(g.page).toPdf(g.rect);
        s.rotation = doc.pageRotation(g.page) * 90;
        if (s.kind == qpdftools::FieldKind::Text) {
            s.fontSize = g.fontSize;
            s.alignment = g.rtl ? 2 : 0;
            s.multiline = g.rect.height() > std::max(g.fontSize, 8.0) * 2.6;
            if (s.multiline) s.fontSize = std::min(g.fontSize > 0 ? g.fontSize : 11.0, 11.0);
        } else {
            s.exportValue = QStringLiteral("Yes");
        }
        const auto r = qpdftools::addField(bytes, doc.password(), s);
        if (!r.ok()) continue;
        bytes = r.data;
        ++ok;
    }
    if (progress) progress(n, int(guesses.size()));
    if (added) *added = ok;
    return bytes;
}

}  // namespace formdetect
}  // namespace yeria
