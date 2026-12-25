// Reading a document once more before it is sent (compose::review): what a tired eye does not see.
#include "core/Compose.h"

#include <QCoreApplication>
#include <QHash>
#include <QRegularExpression>
#include <QSet>

namespace yeria::compose {

QVector<Problem> review(const QString& source) {
    QVector<Problem> out;
    auto say = [&](int line, const QString& what) { out << Problem{line, what}; };

    const Parts parts = split(source);
    const QStringList lines = parts.body.split('\n');

    // the words, without the signs; drawings are not read
    QStringList words;
    bool drawing = false;
    static const QRegularExpression options(QStringLiteral("\\{[^{}]*\\}")), rule(QStringLiteral("^\\s*\\|(\\s*:?-+:?\\s*\\|)+\\s*$")), picture(QStringLiteral("^!\\[.*$")), clauseName(QStringLiteral("\\[\\[[^\\]]*\\]\\]"));
    for (const QString& raw : lines) {
        const QString t = raw.trimmed();
        if (t.startsWith(QLatin1String("```"))) {
            drawing = !drawing && t != QLatin1String("```");
            words << QString();
            continue;
        }
        QString w = raw;
        if (drawing || rule.match(t).hasMatch() || picture.match(t).hasMatch() || t.startsWith(QLatin1String("---")) || t.startsWith(QLatin1String("[toc")) || t.startsWith(QLatin1String("[space")) || t.startsWith(QLatin1String("[columns"))) w.clear();
        w.replace(QRegularExpression(QStringLiteral("\\{line[^{}]*\\}|\\{field[^{}]*\\}|\\{cell[^{}]*\\}|\\{digits[^{}]*\\}|\\{check[^{}]*\\}")), QStringLiteral(" "));
        w.remove(options).remove(QRegularExpression(QStringLiteral("\\\\(?=[^\\w\\s])"))).replace(clauseName, QStringLiteral("1")).remove(QStringLiteral("**")).remove(QRegularExpression(QStringLiteral("(?<!_)__(?!_)")));
        words << w;
    }
    const QString all = words.join('\n');
    const int first = parts.bodyLine;

    static const QRegularExpression letter(QStringLiteral("[\\p{L}\\p{N}]"));
    static const QRegularExpression blank(QStringLiteral("_{3,}|\\.{5,}|\\[\\s*(?!\\[)[^\\]\\[]{0,40}\\](?!\\()|(?<![\\p{L}])(?:XX+|xx+|TBD|להשלים|למלא כאן)(?![\\p{L}])"));
    static const QRegularExpression twice(QStringLiteral("(?<![\\p{L}\\p{M}\"'־-])([\\p{L}\\p{M}]{2,}) +\\1(?![\\p{L}\\p{M}\"'־-])"));
    static const QRegularExpression before(QStringLiteral("[\\p{L}\\p{N}] +([,.;:!?])(?!\\S)"));
    static const QRegularExpression clause(QStringLiteral("(?<![\\p{L}])[בלמכו]*(?:סעיף|סעיפים|clause|Clause|section|Section)\\s+(\\d+(?:\\.\\d+)+)"));
    // often written twice on purpose
    static const QSet<QString> doubled{QStringLiteral("לאט"), QStringLiteral("מאוד"), QStringLiteral("יום"), QStringLiteral("איש"), QStringLiteral("אחד"), QStringLiteral("שנה"), QStringLiteral("שניים"), QStringLiteral("לך"), QStringLiteral("אבל"), QStringLiteral("very"), QStringLiteral("that"), QStringLiteral("had")};

    // the numbers that there are
    Options o;
    o.draft = true;
    o.byName = true;
    QSet<QString> numbers;
    const bool contract = parts.value(QStringLiteral("clauses")) == QLatin1String("yes");
    if (contract)
        for (const Clause& c : write(source, o).clauses) numbers.insert(c.number);

    for (int i = 0; i < words.size(); ++i) {
        const QString& w = words[i];
        const int line = first + i;
        if (const auto m = blank.match(w); m.hasMatch()) say(line, QCoreApplication::translate("Compose", "a place that was not filled in: %1").arg(m.captured().left(30)));
        for (auto it = twice.globalMatch(w); it.hasNext();)
            if (const auto m = it.next(); !doubled.contains(m.captured(1))) say(line, QCoreApplication::translate("Compose", "a word is written twice: %1").arg(m.captured(1)));
        if (const auto m = before.match(w); m.hasMatch() && !w.trimmed().startsWith('|')) say(line, QCoreApplication::translate("Compose", "a space before \"%1\"").arg(m.captured(1)));
        if (contract)
            for (auto it = clause.globalMatch(w); it.hasNext();)
                if (const auto m = it.next(); !numbers.contains(m.captured(1)))
                    say(line, QCoreApplication::translate("Compose", "clause %1 is mentioned here, and there is no such clause").arg(m.captured(1)));
                else say(line, QCoreApplication::translate("Compose", "the number %1 is typed by hand, and will be wrong when clauses move: Insert > Number of a clause").arg(m.captured(1)));
        // brackets and quotes, in each paragraph (a letter with a bracket, "א)", is a marker)
        int open = 0;
        QString plain = w;
        plain.remove(QRegularExpression(QStringLiteral("^\\s*(?:\\d{1,3}|\\p{L}{1,3})\\)\\s"))).remove(QRegularExpression(QStringLiteral("\\$[^$]*\\$")));
        for (QChar c : plain) open += c == '(' ? 1 : c == ')' ? -1 : 0;
        if (open != 0 && letter.match(plain).hasMatch()) say(line, open > 0 ? QCoreApplication::translate("Compose", "a bracket is opened and not closed") : QCoreApplication::translate("Compose", "a bracket is closed and was not opened"));
        // (a quote inside a word is an abbreviation: תשפ"ז)
        static const QRegularExpression inside(QStringLiteral("(?<=\\p{L})[\"״](?=\\p{L})"));
        if (QString(plain).remove(inside).count(QRegularExpression(QStringLiteral("[\"״“”]"))) % 2) say(line, QCoreApplication::translate("Compose", "a quotation mark is opened and not closed"));
    }

    // words that were defined: (להלן: "המדינה"), "המדינה" - ..., ("the State")
    static const QRegularExpression defined(QStringLiteral("(?:להלן|ייקרא|תיקרא|ייקראו|hereinafter|the)\\s*[:–-]?\\s*(?:the\\s+)?[\"“״]([^\"”״\\n]{2,40})[\"”״]|^\\s*(?:[-•]|\\d{1,3}[.)])?\\s*[\"“״]([^\"”״\\n]{2,40})[\"”״]\\s*[-–:]"), QRegularExpression::MultilineOption);
    QHash<QString, int> seen;
    for (auto it = defined.globalMatch(all); it.hasNext();) {
        const auto m = it.next();
        const QString term = (m.captured(1).isEmpty() ? m.captured(2) : m.captured(1)).trimmed();
        const int line = first + int(QStringView(all).left(m.capturedStart(m.captured(1).isEmpty() ? 2 : 1)).count('\n'));
        if (seen.contains(term)) say(line, QCoreApplication::translate("Compose", "\"%1\" is defined twice").arg(term));
        else seen.insert(term, line);
        // with the letters that Hebrew puts before a word: בהסכם, להסכם, והמדינה
        QString core = term;
        const bool the = core.startsWith(QChar(0x05D4)) && core.size() > 3;
        const QString stem = QRegularExpression::escape(the ? core.mid(1) : core);
        const QRegularExpression used(QStringLiteral("(?<![\\p{L}\\p{M}])[ושהבלמכ]{0,4}") + stem + QStringLiteral("(?![\\p{L}\\p{M}])"));
        // ("ימי עסקים" is a use of "יום עסקים")
        const QString tail = term.section(' ', -1);
        const bool again = term.contains(' ') && tail.size() > 2 && all.count(QRegularExpression(QStringLiteral("(?<![\\p{L}\\p{M}])[ושהבלמכ]{0,4}") + QRegularExpression::escape(tail) + QStringLiteral("(?![\\p{L}\\p{M}])"))) > 1;
        if (!again && all.count(used) < 2) say(line, QCoreApplication::translate("Compose", "\"%1\" is defined and never used").arg(term));
    }
    std::stable_sort(out.begin(), out.end(), [](const Problem& a, const Problem& b) { return a.line < b.line; });
    return out;
}

}  // namespace yeria::compose
