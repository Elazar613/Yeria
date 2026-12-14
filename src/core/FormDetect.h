// Yeria - finding where a printed form expects writing ("Prepare form" in Acrobat):
// underscores after a label, a drawn line beside a label, empty boxes in a ruled table,
// small check boxes, and empty room after "Label:".
#pragma once

#include <QRectF>
#include <QString>
#include <QVector>
#include <functional>

namespace yeria {

class PdfDocument;

namespace formdetect {

struct Guess {
    enum class Kind { Text, CheckBox };
    Kind kind = Kind::Text;
    int page = 0;
    QRectF rect;          // view coordinates (points, top-left origin)
    QString label;        // the words that name the field ("שם משפחה", "Date")
    double fontSize = 0;  // the size of the label's text (0: not known)
    bool rtl = false;     // the label is right-to-left: the text is typed from the right
    QString source;       // how it was found: underscore, line, box, check, colon (for tests)
};

// Fields for the given pages (all when empty). Places that already have a form field are skipped.
// `progress(done, total)` may return false to stop.
QVector<Guess> detect(PdfDocument& doc, const QList<int>& pages = {},
                      const std::function<bool(int, int)>& progress = {});

// The document with a form field for each guess: named after its label (also its tooltip, which
// screen readers say), right-aligned for Hebrew labels. `added` gets how many were made.
QByteArray makeFields(PdfDocument& doc, const QVector<Guess>& guesses, int* added,
                      const std::function<void(int, int)>& progress = {});

}  // namespace formdetect
}  // namespace yeria
