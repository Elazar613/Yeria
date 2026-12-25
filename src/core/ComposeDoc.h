// Yeria - the document as a person writes it: a QTextDocument that looks like the page, made from the text that is kept in the
// PDF (core/Compose.h) and turned back into it. Nobody who writes sees the signs of that text.
//
// What a QTextDocument does not know is kept in properties: which paragraph is an item and of what kind, the options of a
// paragraph, a table or a box. Pictures, formulas, notes, fields, drawings and the like are single letters
// (QChar::ObjectReplacementCharacter) that carry their own piece of the text; ui/PageEdit draws them.
// The columns of a Hebrew table are kept in the opposite order: Qt has no tables that go from the right.
#pragma once

#include "core/Compose.h"
#include "core/ComposeTree.h"

#include <QColor>
#include <QHash>
#include <QString>
#include <QTextBlockFormat>
#include <QTextCharFormat>
#include <QVector>

class QTextBlock;
class QTextCursor;
class QTextDocument;
class QTextFrame;
class QTextTable;

namespace yeria::compose::page {

enum Property {
    kKind = QTextFormat::UserProperty + 100,  // of a paragraph: "" "heading" "item" "caption" "title" (of a box)
    kLevel,    // of a heading 1..4, of an item 0..
    kMarker,   // of an item: "-" "1." "1)" "(1)" "א." "a."
    kStart,    // of an item: the number that it begins again with; -1: it goes on from the item before the paragraphs above it
    kId,       // its name, for "as said in clause 7"
    kOpts,     // options that are not seen: before, after, keep, quiet ...
    kCode,     // of an object: its text
    kTable,    // options of a table
    kCell,     // options of a cell
    kBox,      // of a frame: "tip" "warn" "calc" "frame"
};
constexpr int kObject = QTextFormat::UserObject + 11;

struct Sheet {  // how the page looks, in points
    bool rtl = true;
    double width = 595, height = 842, top = 62, right = 57, bottom = 62, left = 57;
    QString family, headFamily;
    double size = 12, leading = 1.45, space = 6, indent = 0;
    double headSize[4] = {21, 15.4, 13.2, 12};
    bool justify = true, headCentre = false, clauses = false, hebrewNotes = false;
    QColor accent;
    bool mirrored = true;  // the columns of a Hebrew table are in the opposite order in the QTextDocument
    bool turned() const { return rtl && mirrored; }
    static Sheet of(const Parts& parts);
    double inner() const { return width - left - right; }
};

struct Face {  // how words look; what is not said is as the document
    QString family;
    double size = 12;
    bool bold = false, italic = false, underline = false;
    QColor color = Qt::black;
    bool operator==(const Face&) const = default;
};
Face faceOf(const QTextCharFormat& f, const Sheet& s);
Face expected(const QTextBlock& b, const Sheet& s);  // how the words of this paragraph look when nothing was changed in them
QTextCharFormat letters(const Face& f, const Sheet& s);

double unit();  // a point, in the units of a QTextDocument
bool fromRight(const QString& words, bool page);  // the direction of a paragraph

QTextBlockFormat paragraph(const Sheet& s);
QTextBlockFormat heading(const Sheet& s, int level);
QTextBlockFormat item(const Sheet& s, const QString& marker, int level, bool headed = false);  // (headed: a contract, under a heading)
QTextBlockFormat caption(const Sheet& s, bool above);
QTextBlockFormat cellParagraph(const Sheet& s, double size, char align);
Qt::Alignment side(char align, bool rtl);          // s start, e end, c centre, j justified
char sideOf(const QTextBlockFormat& f, bool rtl);
QTextCharFormat object(const QString& code, const QTextCharFormat& around = {});
bool standsAlone(const QString& code);             // a picture, a line across the page, a new page ...: a paragraph of its own
QString optsText(const tree::Opts& o);             // key=value key="two words" flag
tree::Opts pictureOpts(const QString& code);       // ![](name){...} and ```draw {...}
QString pictureName(const QString& code);
QString withOpts(const QString& code, const tree::Opts& o);  // the same picture or drawing, with these

void prepare(QTextDocument* doc, const Sheet& s);  // its font and the margins around it
void dress(QTextTable* table, const Sheet& s);     // lines, colours, widths, by its options
void dressBox(QTextFrame* box, const Sheet& s);
QString boxColour(const QString& kind);            // of its side and its title
int logicalColumn(const QTextTable* t, const Sheet& s, int column, int span = 1);  // and back

void write(QTextDocument* doc, const Parts& parts);
// a part of a text, where the cursor is; the cursor is after it then. Words of one paragraph go into the paragraph
void insert(QTextCursor& at, const QString& body, const Sheet& s);

struct Text {
    QString body;
    QVector<int> at;      // each letter of the body: its place in the document
    int documentAt(int offset) const { return at.isEmpty() ? 0 : at[qBound(0, offset, int(at.size()) - 1)]; }
    int offsetOfLine(int line) const;  // from 0
    int lineOf(int documentPosition) const;
};
Text read(const QTextDocument* doc, const Sheet& s);
QString inlineText(const QTextDocument* doc, const Sheet& s);  // only its words, in one line: for a note

struct Numbers {
    QHash<int, QString> markers;      // position of a block -> "3." "א." "1.2." "טבלה 2:"
    QHash<int, QString> notes;        // position of a note -> its number
    QHash<QString, QString> clauses;  // name -> number
    struct Line {
        int position = 0, level = 0;
        QString number, text, id;
    };
    QVector<Line> list;               // the clauses
    QVector<Line> headings;           // for the table of contents
};
Numbers number(const QTextDocument* doc, const Sheet& s);

}  // namespace yeria::compose::page
