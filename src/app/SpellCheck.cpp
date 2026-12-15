#include "app/SpellCheck.h"

#include <QAction>
#include <QCoreApplication>
#include <QMenu>
#include <QPlainTextEdit>
#include <QTextEdit>
#include <QRegularExpression>
#include <QSet>
#include <QTextBlock>
#include <QTextCursor>

#ifdef _WIN32
#include <windows.h>
#include <objbase.h>
#include <spellcheck.h>
#endif

namespace yeria {

namespace {
bool isHebrew(const QString& w) {
    for (QChar c : w)
        if (c.unicode() >= 0x0590 && c.unicode() <= 0x05FF) return true;
    return false;
}
// a word as the dictionaries know it: letters, and the geresh/gershayim of Hebrew abbreviations
const QRegularExpression& wordRe() {
    static const QRegularExpression re(QStringLiteral("[\\p{L}][\\p{L}\\x{05F3}\\x{05F4}'\"]*[\\p{L}]|[\\p{L}]"));
    return re;
}
}  // namespace

#ifdef _WIN32
struct SpellCheck::Impl {
    ISpellChecker* he = nullptr;
    ISpellChecker* en = nullptr;
    QHash<QString, bool> known;  // word -> correct
    QSet<QString> ignored;
    ~Impl() {
        if (he) he->Release();
        if (en) en->Release();
    }
    ISpellChecker* forWord(const QString& w) const { return isHebrew(w) ? he : en; }
};
#else
struct SpellCheck::Impl {};
#endif

SpellCheck& SpellCheck::instance() {
    static SpellCheck s;
    return s;
}

SpellCheck::~SpellCheck() { delete d; }

bool SpellCheck::init() {
#ifdef _WIN32
    if (d) return d->he || d->en;
    d = new Impl;
    ISpellCheckerFactory* f = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(SpellCheckerFactory), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))) || !f) return false;
    BOOL ok = FALSE;
    if (SUCCEEDED(f->IsSupported(L"he-IL", &ok)) && ok) f->CreateSpellChecker(L"he-IL", &d->he);
    ok = FALSE;
    if (SUCCEEDED(f->IsSupported(L"en-US", &ok)) && ok) f->CreateSpellChecker(L"en-US", &d->en);
    f->Release();
    return d->he || d->en;
#else
    return false;
#endif
}

bool SpellCheck::available() { return init(); }

bool SpellCheck::isCorrect(const QString& word) {
#ifdef _WIN32
    if (!init() || word.size() < 2) return true;
    if (d->ignored.contains(word)) return true;
    if (auto it = d->known.constFind(word); it != d->known.constEnd()) return it.value();
    ISpellChecker* sc = d->forWord(word);
    if (!sc) return true;  // no dictionary for it: say nothing
    bool correct = true;
    IEnumSpellingError* errors = nullptr;
    const std::wstring w = word.toStdWString();
    if (SUCCEEDED(sc->Check(w.c_str(), &errors)) && errors) {
        ISpellingError* e = nullptr;
        if (errors->Next(&e) == S_OK && e) {
            correct = false;
            e->Release();
        }
        errors->Release();
    }
    if (d->known.size() > 20000) d->known.clear();
    d->known.insert(word, correct);
    return correct;
#else
    Q_UNUSED(word);
    return true;
#endif
}

QStringList SpellCheck::suggestions(const QString& word, int max) {
    QStringList out;
#ifdef _WIN32
    if (!init()) return out;
    ISpellChecker* sc = d->forWord(word);
    if (!sc) return out;
    IEnumString* list = nullptr;
    const std::wstring w = word.toStdWString();
    if (SUCCEEDED(sc->Suggest(w.c_str(), &list)) && list) {
        LPOLESTR s = nullptr;
        while (out.size() < max && list->Next(1, &s, nullptr) == S_OK && s) {
            out << QString::fromWCharArray(s);
            CoTaskMemFree(s);
            s = nullptr;
        }
        list->Release();
    }
#else
    Q_UNUSED(word);
    Q_UNUSED(max);
#endif
    return out;
}

void SpellCheck::addToDictionary(const QString& word) {
#ifdef _WIN32
    if (!init()) return;
    if (ISpellChecker* sc = d->forWord(word)) sc->Add(word.toStdWString().c_str());
    d->known.insert(word, true);
#else
    Q_UNUSED(word);
#endif
}

void SpellCheck::ignore(const QString& word) {
#ifdef _WIN32
    if (init()) d->ignored.insert(word);
#else
    Q_UNUSED(word);
#endif
}

SpellHighlighter::SpellHighlighter(QTextDocument* doc) : QSyntaxHighlighter(doc) {}

void SpellHighlighter::highlightBlock(const QString& text) {
    if (!SpellCheck::instance().available()) return;
    QTextCharFormat bad;
    bad.setUnderlineStyle(QTextCharFormat::SpellCheckUnderline);
    bad.setUnderlineColor(QColor(220, 0, 0));
    auto it = wordRe().globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        const QString w = m.captured();
        if (w.size() < 2) continue;
        if (!SpellCheck::instance().isCorrect(w)) setFormat(int(m.capturedStart()), int(m.capturedLength()), bad);
    }
}

namespace {
template <typename Edit>
bool spellingSuggestions(Edit* edit, const QPoint& pos, QMenu* menu) {
    SpellCheck& sc = SpellCheck::instance();
    if (!sc.available()) return false;
    QTextCursor c = edit->cursorForPosition(pos);
    const QString line = c.block().text();
    const int at = c.positionInBlock();
    auto it = wordRe().globalMatch(line);
    while (it.hasNext()) {
        const auto m = it.next();
        if (at < m.capturedStart() || at > m.capturedEnd()) continue;
        const QString w = m.captured();
        if (sc.isCorrect(w)) return false;
        QAction* first = menu->actions().value(0);
        const QStringList sug = sc.suggestions(w);
        const int blockPos = c.block().position();
        const int start = blockPos + int(m.capturedStart()), len = int(m.capturedLength());
        auto replaceWith = [edit, start, len](const QString& by) {
            QTextCursor rc(edit->document());
            rc.setPosition(start);
            rc.setPosition(start + len, QTextCursor::KeepAnchor);
            rc.insertText(by);
        };
        if (sug.isEmpty()) {
            QAction* none = new QAction(QCoreApplication::translate("yeria", "(no suggestions)"), menu);
            none->setEnabled(false);
            menu->insertAction(first, none);
        }
        for (const QString& s : sug) {
            QAction* a = new QAction(s, menu);
            QFont f = a->font();
            f.setBold(true);
            a->setFont(f);
            QObject::connect(a, &QAction::triggered, edit, [replaceWith, s] { replaceWith(s); });
            menu->insertAction(first, a);
        }
        QAction* add = new QAction(QCoreApplication::translate("yeria", "Add \"%1\" to the dictionary").arg(w), menu);
        QObject::connect(add, &QAction::triggered, edit, [edit, w] {
            SpellCheck::instance().addToDictionary(w);
            if (auto* h = edit->document()->findChild<QSyntaxHighlighter*>()) h->rehighlight();
        });
        QAction* ign = new QAction(QCoreApplication::translate("yeria", "Ignore"), menu);
        QObject::connect(ign, &QAction::triggered, edit, [edit, w] {
            SpellCheck::instance().ignore(w);
            if (auto* h = edit->document()->findChild<QSyntaxHighlighter*>()) h->rehighlight();
        });
        menu->insertAction(first, add);
        menu->insertAction(first, ign);
        menu->insertSeparator(first);
        return true;
    }
    return false;
}
}  // namespace

bool addSpellingSuggestions(QPlainTextEdit* edit, const QPoint& pos, QMenu* menu) { return spellingSuggestions(edit, pos, menu); }
bool addSpellingSuggestions(QTextEdit* edit, const QPoint& pos, QMenu* menu) { return spellingSuggestions(edit, pos, menu); }

}  // namespace yeria
