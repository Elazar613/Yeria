// Yeria - reading-order structure of a page: headings, paragraphs, list items, tables and images.
// Used by the Word and Markdown converters. Works for right-to-left text (Hebrew, Arabic):
// all text is returned in logical (reading) order.
#pragma once

#include <QImage>
#include <functional>
#include <QLineF>
#include <QRectF>
#include <QString>
#include <QVector>

namespace yeria {

class PdfDocument;

namespace layout {

struct WordBox {
    QString text;  // logical order
    QRectF rect;   // view coordinates
};

struct Line {
    QString text;  // logical order
    QRectF rect;   // view coordinates (points, top-left origin)
    double baseline = 0;
    double size = 0;  // font size in points
    bool bold = false;
    bool italic = false;
    bool rtl = false;
    QVector<WordBox> words;  // in reading order
};

struct TableCell {
    int row = 0, col = 0;  // logical column order (for a right-to-left table the first column is the rightmost)
    int rowSpan = 1, colSpan = 1;
    QString text;  // paragraphs separated by a line break
    bool bold = false;
    bool rtl = false;
};

struct Block {
    enum class Kind { Paragraph, Heading, ListItem, Image, Table };
    Kind kind = Kind::Paragraph;
    int level = 0;         // heading 1..3
    bool ordered = false;  // numbered list item
    QString text;          // logical order; lines joined with spaces (list marker removed)
    QRectF rect;
    double size = 0;
    bool bold = false;
    bool italic = false;
    bool rtl = false;
    QImage image;  // Kind::Image
    bool background = false;  // Kind::Image: a picture behind the text of the page (a designed page)
    // Kind::Table (text holds all cell text, for searching and counting)
    int rows = 0, cols = 0;
    QVector<double> colWidths;  // points, logical order
    QVector<TableCell> cells;   // row by row; cells covered by a span are not listed
    bool ruled = false;         // drawn with lines (else found from the text alignment)
};

struct Page {
    QSizeF size;  // points
    QVector<Block> blocks;
};

struct Options {
    bool images = true;          // include pictures (rendered at about 150 dpi)
    double minImageSize = 24;    // points; smaller pictures are ornaments
    bool tables = true;
};

// Analyzes the given pages (all when empty).
QVector<Page> analyze(PdfDocument& doc, const QList<int>& pages = {}, const Options& opt = {});

// The words of a page in reading order (lines top to bottom, Hebrew lines right to left),
// each with its place on the page. Used to compare documents.
QVector<WordBox> pageWords(PdfDocument& doc, int page);
// The lines of a page in reading order (no tables or blocks).
QVector<Line> pageLines(PdfDocument& doc, int page);
// Which letters of the page's text cannot be seen (clipped away, or off the page): a test by the
// letter's index in the page text. Call with the PDFium lock held.
std::function<bool(int)> hiddenLetters(PdfDocument& doc, int page);

// Puts lines (sorted top to bottom) in the order people read them: columns of running text one
// after the other (the right one first on a Hebrew page), the pieces of a row from the right on a
// Hebrew page. pageLines and analyze already do this.
void readingOrder(QVector<Line>& lines, double pageWidth);

// The horizontal lines drawn on a page (rules, underlines, table borders), view coordinates.
QVector<QLineF> pageRules(PdfDocument& doc, int page);
// Both kinds: horizontal and vertical lines (boxes, table grids), view coordinates.
void pageRuleLines(PdfDocument& doc, int page, QVector<QLineF>* horizontal, QVector<QLineF>* vertical);

// The most common font size of running text (for deciding what a heading is).
double bodySize(const QVector<Page>& pages);

}  // namespace layout
}  // namespace yeria
