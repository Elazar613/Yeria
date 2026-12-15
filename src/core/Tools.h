// Yeria - higher level editing tools built on PdfDocument + Stamper.
#pragma once

#include "core/Stamper.h"

#include <QColor>
#include <QFont>
#include <QImage>
#include <QList>
#include <QRectF>
#include <QString>
#include <QStringList>

#include <memory>

namespace yeria {
class PdfDocument;
}

namespace yeria::tools {

struct TextStyle {
    QFont font = QFont(QStringLiteral("Arial"), 12);
    QColor color = Qt::black;
    QColor background = Qt::transparent;
    QColor border = Qt::transparent;
    Qt::Alignment align = Qt::AlignLeading | Qt::AlignTop;
    double opacity = 1.0;
    // the writing direction: right to left unless chosen otherwise (Auto: by the letters, for old boxes)
    Qt::LayoutDirection direction = Qt::RightToLeft;
    // a header or footer: the same text box on every page; `repeat` is its text with {page},
    // {pages} and {date}, `group` ties the boxes of all the pages together
    QString repeat, group;
    double rotation = 0;  // degrees, clockwise on the page
    QSizeF box;           // its size before it was turned (when turned)
    bool watermark = false;  // words across the page: a click on the page's text under it is for the text
};
// Whether `viewPos` is on the layer itself (a turned layer: inside its turned box, not its corners).
bool layerContains(const QString& layer, const QRectF& bound, QPointF viewPos);
// The text of a repeated box on one page ({page} = 1-based page number).
QString expandRepeat(const QString& tpl, int page, int pages);
// Adds the text on every page at `rect` (of page `page`; other pages: at the same place, by their
// size), as one undo step. Returns how many boxes were added.
int addRepeatedText(PdfDocument& doc, int page, const QRectF& rect, const QString& tpl, TextStyle style);
// Removes the boxes of a header or footer from all pages; returns where it was on `page`.
QRectF removeRepeated(PdfDocument& doc, const QString& group, int page);
// The direction a text box is written in.
Qt::LayoutDirection textDirection(const TextStyle& st, const QString& text);

// Adds text as a box above the page (an annotation layer) that can be moved, resized and edited
// again; `replace` is the index of the text box it replaces, or -1. Returns the box's index.
int addTextBox(PdfDocument& doc, int page, const QRectF& viewRect, const QString& text, const TextStyle& style, int replace = -1);
// Where typed text goes for a click on the page, like Acrobat's Fill & Sign: next to a line of
// text (a label such as "Date:", or a line of underscores) the text sits on that line's baseline
// in its size; above a drawn line (a field to write on) it sits on the line. `box` has the
// top-left corner of the new text (no size yet); growLeft says which way it grows: 1 to the
// left (the field is left of a Hebrew label), 0 to the right, -1 as the typed text decides.
struct TextPlace {
    QRectF box;
    double size = 0;  // 0: keep the user's size
    int growLeft = -1;
    bool snapped = false;
};
TextPlace placeText(PdfDocument& doc, int page, QPointF click, const TextStyle& style);
// Points from the top of a text box to the baseline of its first line
double textBoxBaseline(const TextStyle& style);

// The style kept in a text box (AnnotInfo::layer).
QString encodeTextStyle(const TextStyle& style, const QSizeF& ownSize = QSizeF());
bool decodeTextStyle(const QString& data, TextStyle* style);
// The size a text box needs: `width` > 0 keeps the width and finds the height; 0 fits the longest line.
QSizeF textBoxSize(const QString& text, const TextStyle& style, double width = 0);
// A picture as a layer the hand tool can move and resize (a stamp comment, like Acrobat's
// image stamps); the page content is not changed.
bool addImage(PdfDocument& doc, int page, const QRectF& viewRect, const QImage& image, double opacity = 1.0);
// The layer data of a picture layer, and whether a layer is a text box (else a picture)
QString imageLayerTag();
bool isTextLayer(const QString& layer);
bool isImageLayer(const QString& layer);
// A layer turned by `degrees`: the box it is drawn in now (bigger than its own), and its own box
// (the box it was made in, centred in `bound`), from the angle and size it keeps.
double layerRotation(const QString& layer);
QRectF layerOwnRect(const QString& layer, const QRectF& bound);
// Draws `it` turned around its middle: its box becomes the box around the turned drawing.
StampItem turned(StampItem it, double degrees);
// A picture layer (also turned); returns its index or -1
int addImageLayer(PdfDocument& doc, int page, const QRectF& ownRect, const QImage& image, double rotation = 0, int replace = -1,
                  const QString& description = QString());
// A rectangle, an ellipse, or a white-out (a white box covering what is under it), as a layer
struct ShapeStyle {
    QString shape = QStringLiteral("rect");  // "rect", "ellipse"
    QColor stroke = Qt::black, fill = Qt::transparent;
    double width = 2;
    double rotation = 0;
};
int addShapeLayer(PdfDocument& doc, int page, const QRectF& ownRect, const ShapeStyle& st, int replace = -1);
bool decodeShapeLayer(const QString& layer, ShapeStyle* st);
// Turns any layer Yeria made (text box, picture, shape, line) by `degrees` more; returns its new index
int turnLayer(PdfDocument& doc, int page, int index, double degrees);
bool addLine(PdfDocument& doc, int page, QPointF a, QPointF b, const QColor& color, double width, bool arrow);
// A line or an arrow is a layer above the page too: selected, moved, its ends dragged, its colour
// and width changed.
struct LineShape {
    QPointF a, b;  // view coordinates (b: the arrow's head)
    QColor color = Qt::black;
    double width = 2;
    bool arrow = false;
};
// Adds (or with `replace`, redraws) a line layer; returns its index or -1.
int addLineLayer(PdfDocument& doc, int page, const LineShape& line, int replace = -1);
// The line of a line layer drawn in `rect` (the layer's place now), or false.
bool decodeLineLayer(const QString& layer, const QRectF& rect, LineShape* line);

struct WatermarkOptions {
    QString text;
    QImage image;  // used when text is empty
    QFont font = QFont(QStringLiteral("Arial"), 72, QFont::Bold);
    QColor color = QColor(200, 0, 0);
    double opacity = 0.25;
    double angle = 45.0;      // degrees counter-clockwise
    double relativeSize = 0.6;  // fraction of page diagonal (text) or width (image)
    bool behind = false;
    QList<int> pages;  // empty = all
};
bool addWatermark(PdfDocument& doc, const WatermarkOptions& opt);
// A text watermark as a layer on each page (above the content): grabbed, moved, turned, and its
// words changed on one page for all of them. Returns how many pages got it.
int addWatermarkLayers(PdfDocument& doc, const WatermarkOptions& opt);

struct HeaderFooterOptions {
    QString headerLeft, headerCenter, headerRight;
    QString footerLeft, footerCenter, footerRight;
    QFont font = QFont(QStringLiteral("Arial"), 10);
    QColor color = Qt::black;
    double margin = 24.0;  // points from page edge
    int startNumber = 1;
    QString batesPrefix, batesSuffix;
    int batesDigits = 6;
    QList<int> pages;  // empty = all
};
// Tokens: {page} {pages} {date} {time} {file} {title} {bates}
QString expandTokens(const QString& tmpl, int pageNumber, int pageTotal, const QString& fileName, const QString& title,
                     const QString& bates);
bool addHeaderFooter(PdfDocument& doc, const HeaderFooterOptions& opt);

struct CompressImagesOptions {
    int maxDpi = 150;
    int jpegQuality = 70;
    bool grayscale = false;
};
// Downsamples and re-encodes large images. Returns number of images changed, -1 on error.
int compressImages(PdfDocument& doc, const CompressImagesOptions& opt);

// Builds a new document from image files (one image per page).
// pageSizePt empty => page size equals image size at its DPI (or 96 dpi).
std::unique_ptr<PdfDocument> imagesToPdf(const QStringList& files, QSizeF pageSizePt, double marginPt, QString* error);

// Builds a new document from plain text (any language, auto RTL).
std::unique_ptr<PdfDocument> textToPdf(const QString& text, const QFont& font, QSizeF pageSizePt, double marginPt);

// Merges files into a new document.
std::unique_ptr<PdfDocument> mergeFiles(const QStringList& files, QString* error);

// Parses a page range like "1-3, 5, 8-" (1-based) into 0-based indices.
QList<int> parsePageRange(const QString& spec, int pageCount, bool* ok = nullptr);
QString formatPageRange(QList<int> pages);

}  // namespace yeria::tools
