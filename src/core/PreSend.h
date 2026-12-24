// Yeria - what a careful person looks at before a PDF is sent: words under a black box that can still be read,
// comments that were meant for the office only, fields that were not filled in, the name of the writer, files inside.
#pragma once

#include <QMap>
#include <QRectF>
#include <QString>
#include <QVector>

namespace yeria {

class PdfDocument;

namespace presend {

enum class What {
    Covered,      // words under a box or a black marker: they are still in the file
    Unapplied,    // places marked to be blacked out, and it was not done
    Comments,
    EmptyFields,
    Files,        // attached, also the text that a document written in Yeria carries
    Writer,       // the name in the details of the file
    BlankPages,
    NoText,       // a scan that cannot be searched or read out
    Large,        // for e-mail
    Draft,        // the word "draft" on a page
    Signature,    // changed after it was signed, or not valid
};

struct Finding {
    What what = What::Comments;
    bool serious = false;  // something may leak, or the document is not what it seems
    QString text;          // in plain words
    int page = -1;         // the first place
    QRectF rect;
    QList<int> pages;
    QMap<int, QVector<QRectF>> marks;  // Covered, Unapplied: what to black out in truth
};

// `size`: of the file, bytes (0: not known)
QVector<Finding> check(PdfDocument& doc, qint64 size = 0);
// Only what may leak; quick enough to be done whenever a file is sent
QVector<Finding> leaks(PdfDocument& doc);

}  // namespace presend
}  // namespace yeria
