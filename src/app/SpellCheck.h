// Yeria - spelling, with the dictionaries of Windows (Hebrew and English are part of Windows):
// a red wavy line under a word that is not in the dictionary, and suggestions on right-click.
#pragma once

#include <QHash>
#include <QStringList>
#include <QSyntaxHighlighter>

class QMenu;
class QPlainTextEdit;
class QTextEdit;

namespace yeria {

class SpellCheck {
public:
    static SpellCheck& instance();
    ~SpellCheck();
    bool available();
    // the language is taken from the word itself (Hebrew letters, else English)
    bool isCorrect(const QString& word);
    QStringList suggestions(const QString& word, int max = 6);
    void addToDictionary(const QString& word);  // the user's own Windows dictionary
    void ignore(const QString& word);            // for this run of Yeria

private:
    SpellCheck() = default;
    struct Impl;
    Impl* d = nullptr;
    bool init();
};

// underlines misspelled words in a text box
class SpellHighlighter : public QSyntaxHighlighter {
public:
    explicit SpellHighlighter(QTextDocument* doc);

protected:
    void highlightBlock(const QString& text) override;
};

// puts suggestions for the word under `pos` (viewport coordinates) at the top of `menu`;
// returns true when the word is misspelled
bool addSpellingSuggestions(QPlainTextEdit* edit, const QPoint& pos, QMenu* menu);
bool addSpellingSuggestions(QTextEdit* edit, const QPoint& pos, QMenu* menu);

}  // namespace yeria
