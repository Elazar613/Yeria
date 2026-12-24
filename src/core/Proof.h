// Yeria - proofreading marks: replace, insert, delete, underline, highlight, comment, note.
//
// They are ordinary PDF annotations, built the way Acrobat builds them, so that a correction made
// here is seen (and carried out by a typesetter's tools) there, and the other way round:
//   replace = a caret that holds the new text + a strike-out over the old text, in one group;
//   insert  = a caret that holds the text;  delete = a strike-out.
// The text of a correction is kept to the letter: nothing is trimmed or added.
#pragma once

#include <QColor>
#include <QDateTime>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QVector>

namespace yeria {

class PdfDocument;

namespace proof {

enum class Kind { Highlight, Underline, Strike, Replace, Insert, CommentOn, Note, Other };

// The colours that proof-readers and typesetters know
QColor standardColor(Kind k);

// A mark to be put on a page (view coordinates, points)
struct Mark {
    Kind kind = Kind::Highlight;
    int page = -1;
    QVector<QRectF> rects;     // the marked text, a rectangle for every line
    QPointF caret;             // insert, replace: the point between two letters, in the middle of the line's height
    double lineHeight = 12;    // of the line with the caret
    QString text;
    QString rich;              // the same with its formatting (XHTML, see the /RC entry); empty: plain
    QColor color;              // invalid: the standard colour
};

struct Comment {
    Kind kind = Kind::Other;
    int page = -1;
    int index = -1;            // the annotation that holds the text
    QVector<int> parts;        // the others of its group (the strike-out of a replacement)
    int subtype = 0;
    QRectF rect;               // everything that is marked (view coordinates)
    QRectF start;              // where it begins in the text
    QString id;                // its /NM
    QString author, text, rich;
    QDateTime when;
    QColor color;
    QString layer;             // something Yeria put on the page (a text box, a shape)
    QString marked;            // the page's own text under it
    QString before, after;     // insert: the words on both sides
    bool insideWord = false;   // ... or the two parts of one word
    double order = 0;          // its place in the text of the page, for sorting
    bool done = false;         // ticked off
    struct Reply {
        int index = -1;
        QString author, text;
        QDateTime when;
    };
    QVector<Reply> replies;
};

// The comments of a page, in the order of its text. Links, form fields and pop-up windows are not among them.
QVector<Comment> comments(PdfDocument& doc, int page);

// Each of these is one undo step. `add` returns the annotation that holds the text (-1: failed).
int add(PdfDocument& doc, const Mark& mark);
int reply(PdfDocument& doc, int page, int index, const QString& text);
bool setText(PdfDocument& doc, int page, int index, const QString& text, const QString& rich);
bool setColor(PdfDocument& doc, int page, int index, const QColor& color);
bool setDone(PdfDocument& doc, int page, int index, bool done);
// with its group, its replies and its pop-up window; nothing of them stays in the file
bool remove(PdfDocument& doc, int page, int index);

// "D:20261224101500+02'00'"
QDateTime parseDate(const QString& pdfDate);

}  // namespace proof
}  // namespace yeria
