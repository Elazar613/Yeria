// Yeria - draw arbitrary vector content (text in any language, images, shapes)
// onto PDF pages. Content is painted with QPainter into a temporary PDF via
// QPdfWriter (which handles Unicode, bidi, shaping and font embedding) and then
// placed on the page as a Form XObject.
#pragma once

#include "core/FontRights.h"

#include <QFont>
#include <QPainter>
#include <QRectF>
#include <QString>
#include <QVector>

#include <functional>

namespace yeria {

class PdfDocument;

struct StampItem {
    int page = 0;
    QRectF viewRect;  // where to place it, in view coordinates (points, top-left origin)
    std::function<void(QPainter& p, const QSizeF& size)> paint;  // paint in points, origin top-left
    bool background = false;  // insert below existing content
};

// The paint callback works in points, but QPdfWriter converts font point sizes
// with its device resolution; use stampFont() to get a font of `pt` points.
// Hinting is off: hinted advances are whole device pixels, which at this scale means whole
// points, and spaces and letter spacing would come out visibly wrong.
// (a font whose maker does not allow it to be put in files is replaced: see FontRights.h)
inline QFont stampFont(const QFont& font, double pt) {
    QFont f = embeddable(font);
    f.setPointSizeF(pt / 10.0);
    f.setHintingPreference(QFont::PreferNoHinting);
    return f;
}

// Applies all stamps as a single undoable step. Returns false on failure.
bool applyStamps(PdfDocument& doc, const QVector<StampItem>& items, const QString& undoLabel);

// Paints items into a standalone PDF (one page per item). Used by applyStamps and by signing.
QByteArray paintToPdf(const QVector<StampItem>& items);

}  // namespace yeria
