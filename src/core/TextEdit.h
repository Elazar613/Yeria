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

namespace yeria {

class PdfDocument;

namespace textedit {

struct TextLine {
    int page = -1;
    QVector<int> objects;  // page object indices, left to right
    QString text;          // logical (reading) order
    QRectF viewRect;       // view coordinates (points)
    double fontSize = 12;  // effective size in points
    QColor color = Qt::black;
    bool rtl = false;
    QString fontFamily;  // as named in the PDF (subset prefix removed)
    bool bold = false;
    bool italic = false;
    bool serif = false;
    bool valid() const { return page >= 0 && !objects.isEmpty(); }
};

enum class EditResult { Failed, SameFont, NewFont };

// The editable line under `viewPos`, or an invalid line.
TextLine lineAt(PdfDocument& doc, int page, QPointF viewPos);

// Replaces the line's text (logical order) as one undoable step.
EditResult replaceLine(PdfDocument& doc, const TextLine& line, const QString& newText);

// Bidi helpers for text stored in visual order (as PDF text objects are).
// `rtlBase` is the paragraph direction; the conversion is its own inverse.
QString reorder(const QString& s, bool rtlBase);
inline QString visualToLogical(const QString& visual, bool rtlBase) { return reorder(visual, rtlBase); }
inline QString logicalToVisual(const QString& logical, bool rtlBase) { return reorder(logical, rtlBase); }
// A visual line reads right to left when its right-most strong character is right-to-left.
bool visualLineIsRtl(const QString& visual);

}  // namespace textedit
}  // namespace yeria
