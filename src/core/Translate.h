// Yeria - translating a document in place: every paragraph is replaced by its translation, in
// the same place and look (like Acrobat's or DeepL's document translation). The translation
// comes from a local AI (Ollama): nothing leaves the computer.
#pragma once

#include <QHash>
#include <QPair>
#include <QString>
#include <QVector>
#include <QStringList>
#include <functional>

namespace yeria {

class PdfDocument;

namespace translate {

// Translates `texts` (one paragraph each) into `language` ("English", "Russian" ...); returns
// as many translations, or an empty list and `error`.
using Translator = std::function<QStringList(const QStringList& texts, QString* error)>;

// Where Ollama answers on this computer (OLLAMA_HOST, as Ollama itself reads it; 0.0.0.0 - "all
// addresses", which a server listens on - is reached at 127.0.0.1).
QString ollamaUrl();
// A translator that asks Ollama at `url` with `model` (empty: the best installed one).
Translator ollama(const QString& url, const QString& model, const QString& language);
// The installed Ollama model best for translating (multilingual ones first), or empty.
// Some Ollama models run on the servers of Ollama ("gpt-oss:120b-cloud"): what is asked leaves the computer.
inline bool runsElsewhere(const QString& model) { return model.contains(QLatin1String("cloud"), Qt::CaseInsensitive); }
QString bestModel(const QString& url, QString* error = nullptr);

// The paragraphs that would be translated, in reading order, with about how much text fits in
// their place (a translator can choose a shorter wording, as a person would for a form's labels).
struct ParagraphInfo {
    int page = 0;
    QString text;
    int lettersPerLine = 0;  // at the smallest size a translation is set in
    int lines = 1;
};
QVector<ParagraphInfo> paragraphs(PdfDocument& doc, int onlyPage = -1);
// A translator from translations already made (another AI, or a person): original -> translation.
// Paragraphs not in the table stay as they are.
Translator fromTable(const QHash<QString, QString>& table);

struct Options {
    QString language = QStringLiteral("English");
    bool rightToLeft = false;  // the language is written right to left (Hebrew, Arabic)
    int onlyPage = -1;
};

// Translates the whole document (one undo step). `progress(done, total)` returns false to stop.
// Returns how many paragraphs were translated; -1 and `error` when the translator failed.
int translateDocument(PdfDocument& doc, const Translator& translator, const Options& opt, QString* error = nullptr,
                      const std::function<bool(int, int)>& progress = {});

}  // namespace translate
}  // namespace yeria
