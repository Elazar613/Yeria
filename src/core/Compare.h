// Yeria - comparing two versions of a document, word by word.
//
// The text of both documents is read in reading order (Hebrew right to left), the words are
// matched (unique words first, as anchors, then the rest between them), and what is left over
// becomes the changes: words added, deleted or replaced, each with its place on both documents.
#pragma once

#include <QMap>
#include <QRectF>
#include <QString>
#include <QVector>

#include <functional>

namespace yeria {

class PdfDocument;

namespace compare {

struct Word {
    QString text;
    int page = 0;
    QRectF rect;  // view coordinates
};

struct Change {
    enum class Kind { Inserted, Deleted, Replaced };
    Kind kind = Kind::Replaced;
    int oldFrom = 0, oldTo = 0;  // word ranges [from, to)
    int newFrom = 0, newTo = 0;
    QString oldText, newText;
    int oldPage = -1, newPage = -1;  // where it is; for words that are only on one side, where they would be on the other
    QMap<int, QVector<QRectF>> oldRects, newRects;  // page -> marks (one per line; a thin bar where words are missing)
};

struct Options {
    bool ignoreCase = false;
    bool ignorePunctuation = false;
};

struct Result {
    QVector<Word> oldWords, newWords;
    QVector<Change> changes;
    int oldPages = 0, newPages = 0;
    int inserted = 0, deleted = 0, replaced = 0;
};

QVector<Word> documentWords(PdfDocument& doc, const std::function<bool(int page)>& progress = {});
Result compare(const QVector<Word>& older, const QVector<Word>& newer, const Options& opt = {});
Result compare(PdfDocument& older, PdfDocument& newer, const Options& opt = {});

// "Changed: “x” to “y”" (translated, shortened)
QString describe(const Change& c);
// A plain-text summary with the page of every change.
QString report(const Result& r, const QString& oldName, const QString& newName);
// Adds a highlight (added or changed words) or a note (deleted words) for every change to the
// newer document; the caller saves it as a copy. Returns the number of marks added.
int markChanges(PdfDocument& newer, const Result& r);

}  // namespace compare
}  // namespace yeria
