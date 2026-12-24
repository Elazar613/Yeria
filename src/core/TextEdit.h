// Yeria - editing existing text on a page.
//
// A "line" is a run of text objects on the same baseline with the same font,
// size and colour (PDF writers often split one line into many objects).
// Editing keeps the document's own font when it has every needed glyph;
// otherwise the line is redrawn with the closest installed font.
#pragma once

#include <QColor>
#include <QRectF>
#include <QString>
#include <QVector>
#include <functional>

namespace yeria {

class PdfDocument;

namespace textedit {

struct TextLine {
    int page = -1;
    QVector<int> objects;  // page object indices, left to right
    QString text;          // logical (reading) order
    QRectF viewRect;       // view coordinates (points)
    double baselineY = 0;  // view coordinates
    double fontSize = 12;  // effective size in points
    QColor color = Qt::black;
    bool rtl = false;
    QString fontFamily;  // as named in the PDF (subset prefix removed)
    bool bold = false;
    bool italic = false;
    bool serif = false;
    QVector<int> underlines;  // drawn lines under the words (page object indices)
    QVector<QRectF> wordRects;  // PDF coordinates, one per word of the visual text (left to right), when known
    QVector<QVector<int>> wordObjects;  // the page objects that draw each of these words
    bool valid() const { return page >= 0 && !objects.isEmpty(); }
};

// Consecutive lines of one paragraph (same size, even line spacing, aligned on the reading side).
struct Paragraph {
    QVector<TextLine> lines;  // top to bottom
    QString text;             // logical order, lines joined with spaces; "\n" after a line that ends early
                              // (a heading's lines, the items of a list)
    QRectF viewRect;
    double lineSpacing = 0;   // baseline to baseline (points)
    bool rtl = false;
    bool alignRight = false;  // lines share their right edge (else their left edge)
    bool centered = false;    // lines share their middle (a heading)
    bool list = false;        // the items of a bulleted or numbered list, edited together
    double itemSpacing = 0;   // a list: baseline of one item's last line to the next item (points)
    bool valid() const { return !lines.isEmpty(); }
    int page() const { return lines.isEmpty() ? -1 : lines.first().page; }
};

enum class EditResult { Failed, SameFont, NewFont, Later };  // Later: only while gathering, when the page has to be put together first

// The editable line under `viewPos`, or an invalid line. With anyFont, words in other fonts
// on the same baseline (bold, italic ...) belong to the line too.
TextLine lineAt(PdfDocument& doc, int page, QPointF viewPos, bool anyFont = false);

// The paragraph around `viewPos` (a single line when the text around it is not a paragraph).
Paragraph paragraphAt(PdfDocument& doc, int page, QPointF viewPos);

// Text recognized in a scan (invisible, over the picture of the words): it cannot be changed so
// that the change is seen, so editing refuses it.
bool isScanText(PdfDocument& doc, int page, int objectIndex);

// Replaces the line's text (logical order) as one undoable step.
EditResult replaceLine(PdfDocument& doc, const TextLine& line, const QString& newText);

// Replaces a paragraph, re-wrapping the text to the paragraph's width ("\n" = new line).
EditResult replaceParagraph(PdfDocument& doc, const Paragraph& para, const QString& newText);

// How a paragraph looks, for changing it like in a word processor (Acrobat's "Format text").
// Some of the words look different from the rest (bold, another colour ...): `start` and `length`
// count in the text given to replaceParagraph (a new line is one character).
struct TextRun {
    int start = 0, length = 0;
    QString family;  // empty: the paragraph's
    double size = 0;  // 0: the paragraph's
    QColor color;     // invalid: the paragraph's
    bool bold = false, italic = false, underline = false;
};

struct ParagraphFormat {
    QString family;            // an installed font
    double size = 12;          // points
    QColor color = Qt::black;
    bool bold = false, italic = false, underline = false;
    Qt::Alignment align = Qt::AlignLeft;  // AlignLeft, AlignHCenter, AlignRight or AlignJustify (on the page, not mirrored)
    double lineSpacing = 0;    // baseline to baseline, points (0: the paragraph's own)
    QPointF offset;            // moves the paragraph (points)
    double width = 0;          // the width lines wrap at (0: the paragraph's own)
    double letterSpacing = 0;  // extra space after each letter (points; may be negative)
    int stretch = 100;         // the width of the letters (percent)
    double itemSpacing = 0;    // between the lines the text starts anew ("\n"); 0: the line spacing
    QVector<TextRun> runs;     // words that look different from the rest
    int direction = 0;         // 0: the paragraph's own, 1: left to right, 2: right to left (a translation)
    bool fit = false;          // smaller letters (to 65%) so a longer text keeps to the paragraph's place
    double inkScale = 0;       // the installed font's size for the same height of letters (0: measured on the paragraph)
    bool keepOld = false;      // the old text stays (the caller removes it: many paragraphs changed at once)
    double room = 0, roomHeight = 0;  // with fit: the free space around the paragraph (points; 0: about its own size)
};
// The marker that starts an item of a list ("1. ", "• ", "א. "), or an empty string.
QString listMarker(const QString& line);
// The marker of the item after `marker` (2. after 1., ב. after א., the same bullet).
QString nextListMarker(const QString& marker);
// What the paragraph looks like now (the closest installed font when its own is not installed).
ParagraphFormat formatOf(const Paragraph& para);
// The installed font that a PDF calls by this name ("TimesNewRomanPS", "MyriadHebrew-Light"); empty: it is not on this computer
QString installedFamily(const QString& pdfName);
// Rewrites the paragraph with `text` in `format` (one undoable step). Text that is not changed
// keeps its place when only the format changes.
EditResult replaceParagraph(PdfDocument& doc, const Paragraph& para, const QString& newText, const ParagraphFormat& format);

// Word's format painter: `target` gets the look of `source` (font, size, colour, bold ...), its
// words staying where they are. The source's own font (the document's) is used where it has
// the letters, so the document looks the same throughout. One undoable step.
EditResult copyLook(PdfDocument& doc, const Paragraph& source, const Paragraph& target);

// Replaces every `find` in the document's text with `replaceWith` (all pages, or one page), as one
// undo step. Returns how many were replaced; `pagesChanged` gets the pages.
struct ReplaceOptions {
    bool matchCase = false;
    bool wholeWord = false;
    int onlyPage = -1;
};
int replaceAll(PdfDocument& doc, const QString& find, const QString& replaceWith, const ReplaceOptions& opt = {},
               QList<int>* pagesChanged = nullptr, const std::function<bool(int, int)>& progress = {});
// How many times `find` is in the document (what Replace all would change).
int countMatches(PdfDocument& doc, const QString& find, const ReplaceOptions& opt = {});

// Bidi helpers for text stored in visual order (as PDF text objects are).
// `rtlBase` is the paragraph direction; the conversion is its own inverse.
QString reorder(const QString& s, bool rtlBase);
inline QString visualToLogical(const QString& visual, bool rtlBase) { return reorder(visual, rtlBase); }
inline QString logicalToVisual(const QString& logical, bool rtlBase) { return reorder(logical, rtlBase); }
// A visual line reads right to left when its right-most strong character is right-to-left.
bool visualLineIsRtl(const QString& visual);
// PDFium reports some brackets of a Hebrew line as their mirror images: turns a pair that is plainly the
// wrong way round, ")4 נק'(".
QString turnBrackets(const QString& logical);
// The same in a line as it is drawn, where it is plain: whatever the language, "(" has its words at its
// right and ")" at its left.
void turnDrawnBrackets(QString& visual);

}  // namespace textedit
}  // namespace yeria
