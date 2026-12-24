// Yeria - true redaction (content removal, not just black boxes).
#pragma once

#include <QColor>
#include <QMap>
#include <QRectF>
#include <QVector>

namespace yeria {
class PdfDocument;

enum class RedactMode {
    RemoveObjects,  // removes text / images / vector content under the marks, keeps the rest editable
    Rasterize,      // replaces the whole page with an image (strongest, loses text on that page)
};

struct RedactionResult {
    int removedText = 0;
    int removedImages = 0;
    int maskedImages = 0;
    int removedPaths = 0;
    int removedAnnots = 0;
    int rasterizedPages = 0;
};

// marks: page -> rectangles in view coordinates. False: nothing to do, or the file could not be written
// anew, so copies of what was removed may still be inside it.
bool applyRedactions(PdfDocument& doc, const QMap<int, QVector<QRectF>>& marks, RedactMode mode,
                     const QColor& fill, RedactionResult* result = nullptr);

}  // namespace yeria
