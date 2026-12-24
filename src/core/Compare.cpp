#include "core/Compare.h"

#include "core/Layout.h"
#include "core/PdfDocument.h"

#include <QCoreApplication>
#include <QSet>
#include <QRegularExpression>
#include <QHash>

#include <fpdf_annot.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace yeria::compare {

static QString tr(const char* s) { return QCoreApplication::translate("yeria::compare", s); }

QVector<Word> documentWords(PdfDocument& doc, const std::function<bool(int)>& progress) {
    QVector<Word> out;
    const int n = doc.pageCount();
    for (int p = 0; p < n; ++p) {
        if (progress && !progress(p)) break;
        for (const layout::WordBox& w : layout::pageWords(doc, p)) out.push_back({w.text, p, w.rect});
        // keep memory low on long documents
        if (n > 32) doc.core()->closePage(p);
    }
    return out;
}

namespace {

QString key(QString s, const Options& opt) {
    s = s.normalized(QString::NormalizationForm_KC);
    // the same marks typed differently: Hebrew geresh/gershayim, curly quotes, dashes
    for (QChar& c : s) {
        switch (c.unicode()) {
        case 0x05F4: case 0x201C: case 0x201D: case 0x201E: c = '"'; break;
        case 0x05F3: case 0x2018: case 0x2019: c = '\''; break;
        case 0x2010: case 0x2011: case 0x2012: case 0x2013: case 0x2014: case 0x05BE: c = '-'; break;
        default: break;
        }
    }
    if (opt.ignoreCase) s = s.toCaseFolded();
    if (opt.ignorePunctuation) s.removeIf([](QChar c) { return c.isPunct() || c.isSymbol(); });
    return s;
}

using Seq = std::vector<int>;
using Matches = std::vector<std::pair<int, int>>;

// Longest common subsequence by table, for short stretches between anchors.
void lcsTable(const Seq& a, int a0, int a1, const Seq& b, int b0, int b1, Matches& out) {
    const int n = a1 - a0, m = b1 - b0;
    std::vector<uint16_t> t(size_t(n + 1) * (m + 1), 0);
    auto at = [&](int i, int j) -> uint16_t& { return t[size_t(i) * (m + 1) + j]; };
    for (int i = n - 1; i >= 0; --i)
        for (int j = m - 1; j >= 0; --j)
            at(i, j) = a[a0 + i] == b[b0 + j] ? uint16_t(at(i + 1, j + 1) + 1) : std::max(at(i + 1, j), at(i, j + 1));
    int i = 0, j = 0;
    while (i < n && j < m) {
        if (a[a0 + i] == b[b0 + j]) {
            out.push_back({a0 + i, b0 + j});
            ++i;
            ++j;
        } else if (at(i + 1, j) >= at(i, j + 1)) ++i;
        else ++j;
    }
}

// Patience diff: words that occur once on each side anchor the match; the stretches between
// anchors are matched the same way, and short ones by table.
void diffRange(const Seq& a, int a0, int a1, const Seq& b, int b0, int b1, Matches& out, int depth) {
    while (a0 < a1 && b0 < b1 && a[a0] == b[b0]) out.push_back({a0++, b0++});
    Matches tail;
    while (a1 > a0 && b1 > b0 && a[a1 - 1] == b[b1 - 1]) tail.push_back({--a1, --b1});
    if (a0 < a1 && b0 < b1) {
        QHash<int, std::pair<int, int>> ca, cb;  // token -> (count, position)
        for (int i = a0; i < a1; ++i) {
            auto& e = ca[a[i]];
            ++e.first;
            e.second = i;
        }
        for (int j = b0; j < b1; ++j) {
            auto& e = cb[b[j]];
            ++e.first;
            e.second = j;
        }
        Matches cand;
        for (int i = a0; i < a1; ++i)
            if (ca.value(a[i]).first == 1) {
                const auto e = cb.value(a[i], {0, 0});
                if (e.first == 1) cand.push_back({i, e.second});
            }
        if (!cand.empty() && depth < 200) {
            // longest increasing run of positions in b (patience sorting)
            std::vector<int> tails, prev(cand.size(), -1), tailIdx;
            for (int k = 0; k < int(cand.size()); ++k) {
                const int v = cand[k].second;
                auto it = std::lower_bound(tails.begin(), tails.end(), v);
                const int pos = int(it - tails.begin());
                if (it == tails.end()) {
                    tails.push_back(v);
                    tailIdx.push_back(k);
                } else {
                    *it = v;
                    tailIdx[pos] = k;
                }
                prev[k] = pos > 0 ? tailIdx[pos - 1] : -1;
            }
            Matches anchors;
            for (int k = tailIdx.back(); k >= 0; k = prev[k]) anchors.push_back(cand[k]);
            std::reverse(anchors.begin(), anchors.end());
            int pa = a0, pb = b0;
            for (const auto& an : anchors) {
                diffRange(a, pa, an.first, b, pb, an.second, out, depth + 1);
                out.push_back(an);
                pa = an.first + 1;
                pb = an.second + 1;
            }
            diffRange(a, pa, a1, b, pb, b1, out, depth + 1);
        } else if (qint64(a1 - a0) * (b1 - b0) <= 4000000) {
            lcsTable(a, a0, a1, b, b0, b1, out);
        }
        // else: nothing in common that can be found cheaply; the whole stretch is a change
    }
    out.insert(out.end(), tail.rbegin(), tail.rend());
}

bool isRtlWord(const QString& s) {
    for (QChar c : s) {
        const auto d = c.direction();
        if (d == QChar::DirR || d == QChar::DirAL) return true;
        if (d == QChar::DirL) return false;
    }
    return false;
}

// Marks for words [from, to): one rectangle per line.
QMap<int, QVector<QRectF>> wordRects(const QVector<Word>& w, int from, int to) {
    QMap<int, QVector<QRectF>> out;
    QRectF cur;
    int curPage = -1;
    for (int i = from; i < to; ++i) {
        const Word& x = w[i];
        const bool sameLine = x.page == curPage && !cur.isNull() && std::abs(x.rect.center().y() - cur.center().y()) < 0.5 * std::min(x.rect.height(), cur.height());
        if (sameLine) cur = cur.united(x.rect);
        else {
            if (curPage >= 0) out[curPage].push_back(cur);
            cur = x.rect;
            curPage = x.page;
        }
    }
    if (curPage >= 0) out[curPage].push_back(cur);
    return out;
}

// A thin bar after word `i` (or before word `next` when there is no word before).
void anchorBar(const QVector<Word>& w, int before, int after, int* page, QMap<int, QVector<QRectF>>* rects) {
    const Word* x = nullptr;
    bool atEnd = false;
    if (before >= 0 && before < w.size()) {
        x = &w[before];
        atEnd = true;
    } else if (after >= 0 && after < w.size()) {
        x = &w[after];
    } else {
        return;
    }
    const bool rtl = isRtlWord(x->text);
    // after a word: on its reading end (left for Hebrew); before a word: on its reading start
    const double edge = atEnd == rtl ? x->rect.left() : x->rect.right();
    *page = x->page;
    (*rects)[x->page].push_back(QRectF(edge - 1.5, x->rect.top(), 3, x->rect.height()));
}

QString joined(const QVector<Word>& w, int from, int to) {
    QStringList parts;
    for (int i = from; i < to; ++i) parts << w[i].text;
    return parts.join(' ');
}

QString shortened(const QString& s) { return s.size() > 90 ? s.left(87) + QStringLiteral("...") : s; }

}  // namespace

Result compare(const QVector<Word>& older, const QVector<Word>& newer, const Options& opt) {
    Result r;
    r.oldWords = older;
    r.newWords = newer;
    for (const Word& w : older) r.oldPages = std::max(r.oldPages, w.page + 1);
    for (const Word& w : newer) r.newPages = std::max(r.newPages, w.page + 1);
    QHash<QString, int> ids;
    auto id = [&](const QString& s) {
        const QString k = key(s, opt);
        auto it = ids.find(k);
        if (it == ids.end()) it = ids.insert(k, ids.size());
        return it.value();
    };
    Seq a, b;
    a.reserve(older.size());
    b.reserve(newer.size());
    for (const Word& w : older) a.push_back(id(w.text));
    for (const Word& w : newer) b.push_back(id(w.text));
    Matches m;
    diffRange(a, 0, int(a.size()), b, 0, int(b.size()), m, 0);
    m.push_back({int(a.size()), int(b.size())});  // sentinel
    int pa = 0, pb = 0;
    for (const auto& mt : m) {
        if (mt.first > pa || mt.second > pb) {
            Change c;
            c.oldFrom = pa;
            c.oldTo = mt.first;
            c.newFrom = pb;
            c.newTo = mt.second;
            c.kind = c.oldTo == c.oldFrom ? Change::Kind::Inserted : c.newTo == c.newFrom ? Change::Kind::Deleted : Change::Kind::Replaced;
            c.oldText = joined(older, c.oldFrom, c.oldTo);
            c.newText = joined(newer, c.newFrom, c.newTo);
            if (c.oldTo > c.oldFrom) {
                c.oldRects = wordRects(older, c.oldFrom, c.oldTo);
                c.oldPage = older[c.oldFrom].page;
            } else {
                anchorBar(older, c.oldFrom - 1, c.oldFrom, &c.oldPage, &c.oldRects);
            }
            if (c.newTo > c.newFrom) {
                c.newRects = wordRects(newer, c.newFrom, c.newTo);
                c.newPage = newer[c.newFrom].page;
            } else {
                anchorBar(newer, c.newFrom - 1, c.newFrom, &c.newPage, &c.newRects);
            }
            switch (c.kind) {
            case Change::Kind::Inserted: ++r.inserted; break;
            case Change::Kind::Deleted: ++r.deleted; break;
            case Change::Kind::Replaced: ++r.replaced; break;
            }
            r.changes.push_back(c);
        }
        pa = mt.first + 1;
        pb = mt.second + 1;
    }
    return r;
}

// Lines that stand at the top or the bottom of nearly every page ("עמוד 2 מתוך 4"): word -> the line, its digits
// written as #. When a paragraph moves to another page they come between other words, and that is not a change.
static QHash<int, QString> runningLines(const PdfDocument& doc, const QVector<Word>& words) {
    struct L {
        int page;
        double y;
        QString text;
        QVector<int> words;
    };
    QVector<L> lines;
    for (int i = 0; i < words.size(); ++i) {
        const Word& w = words[i];
        const double h = doc.pageSizeQuick(w.page).height(), y = w.rect.center().y();
        if (h <= 0 || (y > h * 0.11 && y < h * 0.89)) continue;
        auto it = std::find_if(lines.rbegin(), lines.rend(), [&](const L& l) { return l.page == w.page && std::abs(l.y - y) < 4; });
        if (it == lines.rend()) {
            lines << L{w.page, y, {}, {}};
            it = lines.rbegin();
        }
        for (QChar c : w.text) it->text += c.isDigit() ? QChar('#') : c;
        it->words << i;
    }
    QHash<QString, QSet<int>> pages;
    for (L& l : lines) {
        l.text.replace(QRegularExpression(QStringLiteral("#+")), QStringLiteral("#"));
        pages[l.text].insert(l.page);
    }
    const int n = doc.pageCount(), enough = std::max(2, int(std::ceil((n - 1) * 0.6)));
    QHash<int, QString> out;
    for (const L& l : std::as_const(lines))
        if (pages[l.text].size() >= enough)
            for (int i : l.words) out.insert(i, l.text);
    return out;
}

Result compare(PdfDocument& older, PdfDocument& newer, const Options& opt) {
    QVector<Word> a = documentWords(older), b = documentWords(newer);
    const auto ra = runningLines(older, a), rb = runningLines(newer, b);
    // (what is the same in both; a header that was changed is a change)
    auto without = [](const QVector<Word>& w, const QHash<int, QString>& mine, const QHash<int, QString>& others) {
        const auto values = others.values();
        const QSet<QString> also(values.begin(), values.end());
        QVector<Word> out;
        for (int i = 0; i < w.size(); ++i)
            if (const auto it = mine.constFind(i); it == mine.cend() || !also.contains(*it)) out << w[i];
        return out;
    };
    Result r = compare(without(a, ra, rb), without(b, rb, ra), opt);
    r.oldPages = older.pageCount();
    r.newPages = newer.pageCount();
    return r;
}

QString describe(const Change& c) {
    switch (c.kind) {
    case Change::Kind::Inserted: return tr("Added: “%1”").arg(shortened(c.newText));
    case Change::Kind::Deleted: return tr("Deleted: “%1”").arg(shortened(c.oldText));
    case Change::Kind::Replaced: break;
    }
    return tr("Changed: “%1” to “%2”").arg(shortened(c.oldText), shortened(c.newText));
}

QString report(const Result& r, const QString& oldName, const QString& newName) {
    QString out = tr("Comparison of %1 (older) and %2 (newer)").arg(oldName, newName) + '\n';
    if (r.changes.isEmpty()) return out + tr("The text of the two documents is the same.") + '\n';
    out += QCoreApplication::translate("Compare", "%n change(s): ", nullptr, int(r.changes.size()));
    out += tr("%1 added, %2 deleted, %3 changed").arg(r.inserted).arg(r.deleted).arg(r.replaced) + '\n';
    if (r.oldPages != r.newPages) out += tr("Pages: %1 in the older, %2 in the newer").arg(r.oldPages).arg(r.newPages) + '\n';
    out += '\n';
    for (const Change& c : r.changes)
        out += tr("Page %1 (older page %2): ").arg(c.newPage + 1).arg(c.oldPage + 1) + describe(c) + '\n';
    return out;
}

int markChanges(PdfDocument& newer, const Result& r) {
    int marks = 0;
    const QString author = newer.author();
    newer.setAuthor(tr("Comparison"));
    for (const Change& c : r.changes) {
        if (c.newPage < 0) continue;
        if (c.kind == Change::Kind::Deleted) {
            const QVector<QRectF> rs = c.newRects.value(c.newPage);
            const QPointF at = rs.isEmpty() ? QPointF(10, 10) : rs.first().topLeft();
            if (newer.addNote(c.newPage, at, tr("Deleted: “%1”").arg(c.oldText), QColor(220, 40, 40))) ++marks;
            continue;
        }
        const QString text = c.kind == Change::Kind::Inserted ? tr("Added") : tr("Changed. It was: “%1”").arg(c.oldText);
        const QColor color = c.kind == Change::Kind::Inserted ? QColor(80, 200, 120) : QColor(255, 170, 40);
        bool first = true;
        for (auto it = c.newRects.cbegin(); it != c.newRects.cend(); ++it) {
            if (newer.addMarkup(it.key(), FPDF_ANNOT_HIGHLIGHT, it.value(), color, first ? text : QString())) ++marks;
            first = false;
        }
    }
    newer.setAuthor(author);
    return marks;
}

}  // namespace yeria::compare
