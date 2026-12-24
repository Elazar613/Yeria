#include "core/ComposeMarks.h"

#include <QHash>
#include <QRegularExpression>

#include <algorithm>
#include <cmath>

namespace yeria::compose {

namespace {

// Signs that look alike are one sign, and what is not seen is nothing
QChar alike(QChar c) {
    switch (c.unicode()) {
    case 0x05F4: case 0x201C: case 0x201D: case 0x201E: return '"';
    case 0x05F3: case 0x2019: case 0x2018: return '\'';
    case 0x05BE: case 0x2010: case 0x2011: case 0x2013: case 0x2014: case 0x2212: return '-';
    default: return c;
    }
}
bool seen(QChar c) { return !c.isSpace() && c.category() != QChar::Other_Format && c.category() != QChar::Other_Control && c != QChar(0x00A0); }

// (a point at the end of a line with a number is read on either side of it: "סעיף 4." and "סעיף .4")
bool isPoint(QChar c) { return QStringLiteral(".,:;").contains(c); }

QString bare(const QString& s, bool points = false) {
    QString out;
    for (QChar c : s)
        if (seen(c) && (points || !isPoint(c))) out += alike(c);
    return out;
}

// The words of a piece of the source as they are on the page, without spaces; each letter knows where it stands
struct Words {
    QString text;
    QVector<QPair<int, int>> at;
    bool points = false;
    void add(QChar c, int from, int to) {
        if (!seen(c) || (!points && isPoint(c))) return;
        text += alike(c);
        at << qMakePair(from, to);
    }
};

Words wordsOf(const QString& body, int from, int to, const QHash<QString, QString>& numbers, bool points) {
    static const QRegularExpression start(QStringLiteral("^(?:#{1,4}\\s+|\\s*(?:[-•]|\\d{1,3}[.)]|\\p{L}{1,3}[.)])\\s+|\\s*\\|)")), options(QStringLiteral("^\\{(?::|/|[A-Za-z])[^{}]*\\}")), ref(QStringLiteral("^\\[\\[([^\\]]+)\\]\\]"));
    Words w;
    w.points = points;
    bool lineStart = true;
    for (int i = from; i < to;) {
        const QString rest = body.mid(i, std::min(400, to - i));
        if (lineStart) {
            lineStart = false;
            if (const auto m = start.match(rest); m.hasMatch()) {
                i += int(m.capturedLength());
                continue;
            }
        }
        const QChar c = body[i];
        if (c == '\n') {
            lineStart = true;
            ++i;
        } else if (const auto m = c == '{' ? options.match(rest) : QRegularExpressionMatch(); m.hasMatch()) i += int(m.capturedLength());
        else if (const auto r = c == '[' ? ref.match(rest) : QRegularExpressionMatch(); r.hasMatch()) {
            for (QChar d : numbers.value(r.captured(1), QStringLiteral("?"))) w.add(d, i, i + int(r.capturedLength()));
            i += int(r.capturedLength());
        } else if (rest.startsWith(QLatin1String("**")) || rest.startsWith(QLatin1String("__"))) i += 2;
        else if (rest.startsWith(QLatin1String("^["))) i += 2;
        else if (c == '\\' && i + 1 < to && !body[i + 1].isLetterOrNumber()) ++i;
        else if (c == '|') ++i;
        else if (c == '*' && !(i > from && body[i - 1].isDigit())) ++i;
        else w.add(c, i, i + 1), ++i;
    }
    return w;
}

}  // namespace

QVector<Correction> locate(const QString& body, int firstLine, const QVector<Place>& placesIn, const QVector<Clause>& clauses, const QVector<proof::Comment>& comments) {
    QHash<QString, QString> numbers;
    for (const Clause& c : clauses)
        if (!c.id.isEmpty()) numbers.insert(c.id, c.number);
    QVector<int> starts{0};  // of the lines
    for (int i = 0; i < body.size(); ++i)
        if (body[i] == '\n') starts << i + 1;
    auto offset = [&](int line) { return starts.value(std::clamp(line - firstLine, 0, int(starts.size())), int(body.size())); };
    QVector<Place> places;
    for (const Place& p : placesIn)
        if (p.line >= firstLine) places << p;
    std::stable_sort(places.begin(), places.end(), [](const Place& a, const Place& b) { return a.line < b.line; });

    QVector<Correction> out;
    for (const proof::Comment& c : comments) {
        Correction r;
        const bool replace = c.kind == proof::Kind::Replace, strike = c.kind == proof::Kind::Strike, insert = c.kind == proof::Kind::Insert;
        r.change = replace || strike || insert;
        const QString marked = insert ? c.before + c.after : c.marked;
        const bool points = bare(marked).isEmpty();  // only signs
        const QString wanted = bare(marked, points);
        // the paragraph that the mark is on
        const QRectF spot = c.start.isValid() ? c.start : c.rect;
        const double y = spot.center().y(), x = spot.center().x();
        int best = -1;
        for (int i = 0; i < places.size(); ++i) {
            const Place& p = places[i];
            const bool above = p.page < c.page || (p.page == c.page && p.y <= y + 1 && x >= p.x - 6 && x <= p.x + p.width + 6);
            if (!above) continue;
            if (best < 0 || p.page > places[best].page || (p.page == places[best].page && p.y >= places[best].y)) best = i;
        }
        if (best < 0 || wanted.isEmpty()) {
            if (best >= 0) r.from = r.to = offset(places[best].line);
            r.change = false;
            out << r;
            continue;
        }
        // there, then a little around it, then anywhere
        for (int around : {0, 1, 3, 100000}) {
            const int a = std::max(0, best - around), b = std::min(int(places.size()) - 1, best + around);
            const int from = offset(places[a].line), to = b + 1 < places.size() ? offset(places[b + 1].line) : int(body.size());
            const Words w = wordsOf(body, from, to, numbers, points);
            QVector<int> hits;
            for (qsizetype k = w.text.indexOf(wanted); k >= 0; k = w.text.indexOf(wanted, k + 1)) hits << int(k);
            if (hits.isEmpty()) continue;
            // several: the one as far down in the paragraph as the mark is
            int k = hits.first();
            if (hits.size() > 1 && around == 0) {
                const Place& p = places[best];
                double end = p.y + 40;
                for (const Place& q : places)
                    if (q.page == p.page && q.y > p.y && std::abs(q.x - p.x) < 4) {
                        end = q.y;
                        break;
                    }
                const double part = p.page == c.page ? std::clamp((y - p.y) / std::max(1.0, end - p.y), 0.0, 1.0) : 1.0;
                for (int h : hits)
                    if (std::abs(h - part * w.text.size()) < std::abs(k - part * w.text.size())) k = h;
            }
            r.sure = hits.size() == 1;
            if (insert) {
                const int before = int(bare(c.before, points).size());
                const int at = before > 0 ? w.at[k + before - 1].second : w.at[k].first;
                r.from = r.to = at;
                r.put = c.text;
                // (after "דואר" and before its point: words that are added there are words by themselves)
                const bool signNext = !c.after.isEmpty() && !c.after[0].isLetterOrNumber() && c.after[0] != '"' && c.after[0] != '\'' && c.text.trimmed().contains(' ');
                if (!c.insideWord || signNext) {
                    const QString t = c.text.trimmed();
                    static const QString tight = QStringLiteral(",.;:!?)");
                    r.put = before > 0 ? (!t.isEmpty() && tight.contains(t[0]) ? t : ' ' + t) : t + ' ';
                }
            } else {
                r.from = w.at[k].first;
                r.to = w.at[k + wanted.size() - 1].second;
                if (!points && !marked.isEmpty()) {  // the point after it, if it was marked too
                    const QString end = marked.trimmed().right(4);
                    if (r.to < body.size() && isPoint(body[r.to]) && end.contains(body[r.to])) ++r.to;
                }
                r.put = replace ? c.text : QString();
                if (strike) {
                    if (wanted.size() == w.text.size() && around == 0) {  // the whole paragraph or item: its lines go
                        r.from = from;
                        r.to = to;
                    } else if (r.from > 1 && body[r.from - 1] == ' ' && isPoint(body[r.from - 2]) && r.to < body.size() && isPoint(body[r.to])) r.from -= 2;  // "מתקפה, .": one sign is enough
                    else if (r.from > 0 && body[r.from - 1] == ' ' && (r.to >= body.size() || !body[r.to].isLetterOrNumber())) --r.from;  // one of the two spaces
                }
            }
            break;
        }
        if (r.from < 0) {
            r.from = r.to = offset(places[best].line);
            r.change = false;
        }
        out << r;
    }
    return out;
}

}  // namespace yeria::compose
