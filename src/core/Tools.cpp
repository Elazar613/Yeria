#include "core/Tools.h"

#include "core/PageEdit.h"
#include "core/Layout.h"

#include "core/PdfDocument.h"
#include "core/Pdfium.h"
#include "core/Stamper.h"

#include <QBuffer>
#include <QFontMetricsF>
#include <QLocale>
#include <QSet>
#include <QCoreApplication>
#include <QDateTime>
#include <QFileInfo>
#include <QImageReader>
#include <QImageWriter>
#include <QJsonArray>
#include <QDate>
#include <QUuid>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPageSize>
#include <QPdfWriter>
#include <QRegularExpression>
#include <QTextDocument>
#include <QTextOption>
#include <QtMath>

#include <fpdf_edit.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace yeria::tools {

static QString tr(const char* s) { return QCoreApplication::translate("yeria::tools", s); }

static Qt::LayoutDirection directionOf(const QString& text) {
    return text.isRightToLeft() ? Qt::RightToLeft : Qt::LeftToRight;
}

QString encodeTextStyle(const TextStyle& st, const QSizeF& own) {
    QJsonObject o;
    o[QStringLiteral("font")] = st.font.toString();
    o[QStringLiteral("color")] = st.color.name(QColor::HexArgb);
    o[QStringLiteral("background")] = st.background.name(QColor::HexArgb);
    o[QStringLiteral("border")] = st.border.name(QColor::HexArgb);
    o[QStringLiteral("align")] = int(st.align);
    o[QStringLiteral("opacity")] = st.opacity;
    if (!st.repeat.isEmpty()) {
        o[QStringLiteral("repeat")] = st.repeat;
        o[QStringLiteral("group")] = st.group;
    }
    if (st.watermark) o[QStringLiteral("wm")] = true;
    if (std::abs(st.rotation) > 0.01) {
        o[QStringLiteral("rot")] = st.rotation;
        o[QStringLiteral("box")] = QJsonArray{own.width(), own.height()};
    }
    if (st.direction != Qt::LayoutDirectionAuto) o[QStringLiteral("dir")] = st.direction == Qt::RightToLeft ? QStringLiteral("rtl") : QStringLiteral("ltr");
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

QString imageLayerTag() { return QStringLiteral("{\"kind\":\"image\"}"); }

bool isTextLayer(const QString& layer) {
    if (layer.isEmpty()) return false;
    const QString kind = QJsonDocument::fromJson(layer.toUtf8()).object().value(QStringLiteral("kind")).toString();
    return kind != QLatin1String("image") && kind != QLatin1String("line") && kind != QLatin1String("shape");
}

bool isImageLayer(const QString& layer) {
    return !layer.isEmpty() && QJsonDocument::fromJson(layer.toUtf8()).object().value(QStringLiteral("kind")).toString() == QLatin1String("image");
}

double layerRotation(const QString& layer) {
    return QJsonDocument::fromJson(layer.toUtf8()).object().value(QStringLiteral("rot")).toDouble(0);
}

QRectF layerOwnRect(const QString& layer, const QRectF& bound) {
    const QJsonObject o = QJsonDocument::fromJson(layer.toUtf8()).object();
    const double rot = o.value(QStringLiteral("rot")).toDouble(0);
    const QJsonArray box = o.value(QStringLiteral("box")).toArray();
    if (std::abs(rot) < 0.01 || box.size() != 2) return bound;
    QSizeF own(box.at(0).toDouble(), box.at(1).toDouble());
    // the layer may have been stretched since: its own box follows
    QTransform t;
    t.rotate(rot);
    const QRectF expected = t.mapRect(QRectF(QPointF(0, 0), own));
    if (expected.width() > 0 && expected.height() > 0)
        own = QSizeF(own.width() * bound.width() / expected.width(), own.height() * bound.height() / expected.height());
    return QRectF(bound.center() - QPointF(own.width() / 2, own.height() / 2), own);
}

bool layerContains(const QString& layer, const QRectF& bound, QPointF pos) {
    const double rot = layerRotation(layer);
    if (std::abs(rot) < 0.01) return bound.contains(pos);
    const QRectF own = layerOwnRect(layer, bound);
    QTransform t;
    t.translate(own.center().x(), own.center().y());
    t.rotate(rot);
    t.translate(-own.center().x(), -own.center().y());
    return t.map(QPolygonF(own)).containsPoint(pos, Qt::OddEvenFill);
}

StampItem turned(StampItem it, double deg) {
    if (std::abs(deg) < 0.01) return it;
    const QRectF own = it.viewRect;
    QTransform t;
    t.translate(own.center().x(), own.center().y());
    t.rotate(deg);
    t.translate(-own.center().x(), -own.center().y());
    const QRectF bound = t.mapRect(own);
    const auto inner = it.paint;
    const QSizeF size = own.size();
    it.viewRect = bound;
    it.paint = [inner, size, bound, deg](QPainter& p, const QSizeF&) {
        p.translate(bound.width() / 2, bound.height() / 2);
        p.rotate(deg);
        p.translate(-size.width() / 2, -size.height() / 2);
        inner(p, size);
    };
    return it;
}

// the angle and own size of a turned layer, added to its data
static QString withTurn(QJsonObject o, double rot, const QSizeF& own) {
    if (std::abs(rot) > 0.01) {
        o[QStringLiteral("rot")] = rot;
        o[QStringLiteral("box")] = QJsonArray{own.width(), own.height()};
    }
    return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact));
}

int addImageLayer(PdfDocument& doc, int page, const QRectF& ownRect, const QImage& image, double rotation, int replace, const QString& description) {
    if (image.isNull()) return -1;
    StampItem it;
    it.page = page;
    it.viewRect = ownRect;
    it.paint = [image](QPainter& p, const QSizeF& size) {
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(QRectF(QPointF(0, 0), size), image);
    };
    it = turned(it, rotation);
    const QByteArray pdf = paintToPdf({it});
    if (pdf.isEmpty()) return -1;
    QJsonObject o;
    o[QStringLiteral("kind")] = QStringLiteral("image");
    return doc.addTextLayer(page, it.viewRect, pdf, description, withTurn(o, rotation, ownRect.size()), replace,
                            replace >= 0 ? tr("Turn picture") : tr("Add image"));
}

int addShapeLayer(PdfDocument& doc, int page, const QRectF& ownRect, const ShapeStyle& st, int replace) {
    StampItem it;
    it.page = page;
    it.viewRect = ownRect;
    it.paint = [st](QPainter& p, const QSizeF& size) {
        const double w = st.stroke.alpha() > 0 ? st.width : 0;
        const QRectF r = QRectF(QPointF(0, 0), size).adjusted(w / 2, w / 2, -w / 2, -w / 2);
        p.setPen(w > 0 ? QPen(st.stroke, w, Qt::SolidLine, Qt::SquareCap, Qt::MiterJoin) : QPen(Qt::NoPen));
        p.setBrush(st.fill.alpha() > 0 ? QBrush(st.fill) : QBrush(Qt::NoBrush));
        if (st.shape == QLatin1String("ellipse")) p.drawEllipse(r);
        else p.drawRect(r);
    };
    it = turned(it, st.rotation);
    const QByteArray pdf = paintToPdf({it});
    if (pdf.isEmpty()) return -1;
    QJsonObject o;
    o[QStringLiteral("kind")] = QStringLiteral("shape");
    o[QStringLiteral("shape")] = st.shape;
    o[QStringLiteral("stroke")] = st.stroke.name(QColor::HexArgb);
    o[QStringLiteral("fill")] = st.fill.name(QColor::HexArgb);
    o[QStringLiteral("width")] = st.width;
    const bool whiteOut = st.fill == QColor(Qt::white) && st.stroke.alpha() == 0;
    return doc.addTextLayer(page, it.viewRect, pdf, QString(), withTurn(o, st.rotation, ownRect.size()), replace,
                            replace >= 0 ? tr("Change shape") : whiteOut ? tr("White-out") : tr("Add shape"));
}

bool decodeShapeLayer(const QString& layer, ShapeStyle* st) {
    const QJsonObject o = QJsonDocument::fromJson(layer.toUtf8()).object();
    if (o.value(QStringLiteral("kind")).toString() != QLatin1String("shape")) return false;
    st->shape = o.value(QStringLiteral("shape")).toString(QStringLiteral("rect"));
    st->stroke = QColor::fromString(o.value(QStringLiteral("stroke")).toString());
    st->fill = QColor::fromString(o.value(QStringLiteral("fill")).toString());
    st->width = o.value(QStringLiteral("width")).toDouble(2);
    st->rotation = o.value(QStringLiteral("rot")).toDouble(0);
    return true;
}

int turnLayer(PdfDocument& doc, int page, int index, double degrees) {
    AnnotInfo info;
    for (const auto& a : doc.annotations(page))
        if (a.index == index) info = a;
    if (info.index < 0 || info.layer.isEmpty()) return -1;
    const QRectF own = layerOwnRect(info.layer, info.rect);
    const double rot = std::fmod(layerRotation(info.layer) + degrees, 360.0);
    TextStyle ts;
    ShapeStyle ss;
    LineShape ln;
    if (decodeLineLayer(info.layer, info.rect, &ln)) {  // a line: its ends turn around its middle
        QTransform t;
        const QPointF c = (ln.a + ln.b) / 2;
        t.translate(c.x(), c.y());
        t.rotate(degrees);
        t.translate(-c.x(), -c.y());
        ln.a = t.map(ln.a);
        ln.b = t.map(ln.b);
        return addLineLayer(doc, page, ln, index);
    }
    if (decodeShapeLayer(info.layer, &ss)) {
        ss.rotation = rot;
        return addShapeLayer(doc, page, own, ss, index);
    }
    if (isImageLayer(info.layer)) return addImageLayer(doc, page, own, doc.annotationImage(page, index), rot, index, info.contents);
    if (decodeTextStyle(info.layer, &ts)) {
        ts.rotation = rot;
        return addTextBox(doc, page, own, info.contents, ts, index);
    }
    return -1;
}

bool decodeTextStyle(const QString& data, TextStyle* st) {
    const QJsonObject o = QJsonDocument::fromJson(data.toUtf8()).object();
    if (o.isEmpty() || o.value(QStringLiteral("kind")).toString() == QLatin1String("image") ||
        o.value(QStringLiteral("kind")).toString() == QLatin1String("line"))
        return false;
    st->font.fromString(o.value(QStringLiteral("font")).toString());
    st->color = QColor::fromString(o.value(QStringLiteral("color")).toString());
    st->background = QColor::fromString(o.value(QStringLiteral("background")).toString());
    st->border = QColor::fromString(o.value(QStringLiteral("border")).toString());
    st->align = Qt::Alignment(o.value(QStringLiteral("align")).toInt(int(Qt::AlignLeading | Qt::AlignTop)));
    st->opacity = o.value(QStringLiteral("opacity")).toDouble(1.0);
    st->rotation = o.value(QStringLiteral("rot")).toDouble(0);
    st->watermark = o.value(QStringLiteral("wm")).toBool();
    st->repeat = o.value(QStringLiteral("repeat")).toString();
    st->group = o.value(QStringLiteral("group")).toString();
    const QString dir = o.value(QStringLiteral("dir")).toString();
    st->direction = dir == QLatin1String("rtl") ? Qt::RightToLeft : dir == QLatin1String("ltr") ? Qt::LeftToRight : Qt::LayoutDirectionAuto;
    return true;
}

QString expandRepeat(const QString& tpl, int page, int pages) {
    QString s = tpl;
    s.replace(QLatin1String("{page}"), QString::number(page));
    s.replace(QLatin1String("{pages}"), QString::number(pages));
    s.replace(QLatin1String("{date}"), QDate::currentDate().toString(QStringLiteral("dd.MM.yyyy")));
    return s;
}

int addRepeatedText(PdfDocument& doc, int page, const QRectF& rect, const QString& tpl, TextStyle st) {
    if (tpl.trimmed().isEmpty()) return 0;
    st.repeat = tpl;
    if (st.group.isEmpty() || st.group == QLatin1String("pending")) st.group = QUuid::createUuid().toString(QUuid::WithoutBraces);
    const QSizeF ref = doc.pageSize(page);
    const int n = doc.pageCount();
    doc.beginUndoGroup(tr("Header or footer"));
    int added = 0;
    for (int p = 0; p < n; ++p) {
        const QSizeF sz = doc.pageSize(p);
        // the same place: from the same edge (a footer stays at the bottom of a longer page)
        QRectF r = rect;
        if (ref.width() > 0 && std::abs(sz.width() - ref.width()) > 1) r.moveLeft(rect.left() * sz.width() / ref.width());
        if (rect.center().y() > ref.height() / 2) r.moveBottom(sz.height() - (ref.height() - rect.bottom()));
        added += addTextBox(doc, p, r, expandRepeat(tpl, p + 1, n), st) >= 0 ? 1 : 0;
    }
    doc.endUndoGroup();
    return added;
}

QRectF removeRepeated(PdfDocument& doc, const QString& group, int page) {
    QRectF where;
    if (group.isEmpty()) return where;
    for (int p = 0; p < doc.pageCount(); ++p) {
        const auto annots = doc.annotations(p);
        for (int i = int(annots.size()) - 1; i >= 0; --i) {
            TextStyle st;
            if (annots[i].layer.isEmpty() || !decodeTextStyle(annots[i].layer, &st) || st.group != group) continue;
            if (p == page) where = annots[i].rect;
            doc.removeAnnotation(p, annots[i].index);
        }
    }
    return where;
}

Qt::LayoutDirection textDirection(const TextStyle& st, const QString& text) {
    if (st.direction != Qt::LayoutDirectionAuto) return st.direction;
    // by the first letter that has a direction; no letters yet: right to left
    for (QChar c : text) {
        const auto d = c.direction();
        if (d == QChar::DirL) return Qt::LeftToRight;
        if (d == QChar::DirR || d == QChar::DirAL) return Qt::RightToLeft;
    }
    return Qt::RightToLeft;
}

double textBoxBaseline(const TextStyle& st) {
    QFont f = st.font;
    const double pt = st.font.pointSizeF() > 0 ? st.font.pointSizeF() : 12;
    f.setPointSizeF(pt * 10);
    f.setHintingPreference(QFont::PreferNoHinting);
    const QFontMetricsF fm(f);
    return 1 + fm.ascent() * 72.0 / fm.fontDpi() / 10.0;  // the box draws its text 1 point below its top
}

TextPlace placeText(PdfDocument& doc, int page, QPointF click, const TextStyle& style) {
    TextPlace out;
    out.box = QRectF(click, QSizeF());
    // a line of text beside the click, at the same height
    const QVector<layout::Line> lines = layout::pageLines(doc, page);
    const layout::Line* best = nullptr;
    double bestDist = 1e9;
    for (const layout::Line& l : lines) {
        if (l.size <= 0 || l.size > 40) continue;
        const double pad = l.size * 0.45;
        if (click.y() < l.rect.top() - pad || click.y() > l.rect.bottom() + pad) continue;
        // how far across: inside the line (on underscores) or beside it
        const double dx = click.x() < l.rect.left() ? l.rect.left() - click.x() : click.x() > l.rect.right() ? click.x() - l.rect.right() : 0;
        if (dx > std::max(260.0, l.size * 25)) continue;
        const double dy = std::abs(click.y() - (l.rect.top() + l.rect.bottom()) / 2);
        const double d = dy * 4 + dx * 0.05;
        if (d < bestDist) {
            bestDist = d;
            best = &l;
        }
    }
    auto onBaseline = [&](double baseline, double size) {
        TextStyle st = style;
        st.font.setPointSizeF(size);
        out.size = size;
        out.box.moveTop(baseline - textBoxBaseline(st));
        out.snapped = true;
    };
    if (best) {
        const double size = std::clamp(std::round(best->size * 2) / 2, 7.0, 28.0);
        onBaseline(best->baseline, size);
        if (click.x() < best->rect.left()) out.growLeft = best->rtl ? 1 : -1;        // left of the line
        else if (click.x() > best->rect.right()) out.growLeft = best->rtl ? -1 : 0;  // right of it
        else out.growLeft = best->rtl ? 1 : 0;                                     // on the line itself
        return out;
    }
    const QVector<QLineF> rules = layout::pageRules(doc, page);
    auto spans = [&](const QLineF& r) { return r.length() >= 30 && click.x() >= std::min(r.x1(), r.x2()) - 4 && click.x() <= std::max(r.x1(), r.x2()) + 4; };
    // a table cell (a line above and a line below, not far apart): the text in its middle
    {
        double above = -1e9, below = 1e9;
        for (const QLineF& r : rules) {
            if (!spans(r)) continue;
            if (r.y1() <= click.y() && r.y1() > above) above = r.y1();
            if (r.y1() > click.y() && r.y1() < below) below = r.y1();
        }
        const double userSize = style.font.pointSizeF() > 0 ? style.font.pointSizeF() : 11;
        const double h = below - above;
        if (above > -1e8 && below < 1e8 && h >= userSize * 1.3 && h <= 60) {
            // the size of the text in the row's other cells, else the user's, and never too big for the cell
            double size = 0;
            for (const layout::Line& l : lines)
                if (l.rect.top() >= above - 1 && l.rect.bottom() <= below + 1 && l.size > 0 && l.size <= 28) size = l.size;
            if (size <= 0) size = userSize;
            size = std::clamp(std::min(size, h * 0.62), 7.0, 28.0);
            size = std::round(size * 2) / 2;
            onBaseline((above + below) / 2 + size * 0.35, size);
            return out;
        }
    }
    // a drawn line just below the click: write on it
    for (const QLineF& r : rules) {
        const double y = r.y1();
        if (r.length() < 30 || click.x() < std::min(r.x1(), r.x2()) - 4 || click.x() > std::max(r.x1(), r.x2()) + 4) continue;
        if (y < click.y() - 6 || y > click.y() + 22) continue;
        // the size of the text near the line (the label), else the user's size
        double size = 0;
        for (const layout::Line& l : lines)
            if (std::abs(l.baseline - y) < 14 && l.size > 0 && l.size <= 28) size = l.size;
        if (size <= 0) size = style.font.pointSizeF() > 0 ? style.font.pointSizeF() : 11;
        onBaseline(y - std::max(1.5, size * 0.18), std::clamp(std::round(size * 2) / 2, 7.0, 28.0));
        return out;
    }
    return out;
}

QSizeF textBoxSize(const QString& text, const TextStyle& st, double width) {
    // measured at a large size and scaled down, so the result is in points without rounding
    QFont f = st.font;
    const double pt = st.font.pointSizeF() > 0 ? st.font.pointSizeF() : 12;
    f.setPointSizeF(pt * 10);
    f.setHintingPreference(QFont::PreferNoHinting);
    const QFontMetricsF fm(f);
    const double scale = 72.0 / fm.fontDpi() / 10.0;  // measured pixels -> points
    const int flags = Qt::TextWordWrap;
    QRectF r;
    if (width > 0) r = fm.boundingRect(QRectF(0, 0, (width - 4) / scale, 1e7), flags, text);
    else r = fm.boundingRect(QRectF(0, 0, 1e7, 1e7), 0, text);
    return {width > 0 ? width : r.width() * scale + 8, r.height() * scale + 6};
}

int addTextBox(PdfDocument& doc, int page, const QRectF& viewRect, const QString& text, const TextStyle& st, int replace) {
    if (text.isEmpty()) return -1;
    StampItem it;
    it.page = page;
    it.viewRect = viewRect;
    it.paint = [text, st](QPainter& p, const QSizeF& size) {
        p.setOpacity(st.opacity);
        QRectF r(QPointF(0, 0), size);
        if (st.background.alpha() > 0) p.fillRect(r, st.background);
        if (st.border.alpha() > 0) {
            p.setPen(QPen(st.border, 0.75));
            p.drawRect(r.adjusted(0.4, 0.4, -0.4, -0.4));
        }
        p.setLayoutDirection(textDirection(st, text));
        p.setFont(stampFont(st.font, st.font.pointSizeF() > 0 ? st.font.pointSizeF() : 12));
        p.setPen(st.color);
        QTextOption opt(st.align);
        opt.setUseDesignMetrics(true);
        opt.setWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        opt.setTextDirection(textDirection(st, text));
        p.drawText(r.adjusted(2, 1, -2, -1), text, opt);
    };
    it = turned(it, st.rotation);
    const QByteArray pdf = paintToPdf({it});
    if (pdf.isEmpty()) return -1;
    return doc.addTextLayer(page, it.viewRect, pdf, text, encodeTextStyle(st, viewRect.size()), replace, replace >= 0 ? tr("Edit text box") : tr("Add text"));
}

bool addImage(PdfDocument& doc, int page, const QRectF& viewRect, const QImage& image, double opacity) {
    if (image.isNull()) return false;
    if (opacity >= 0.999) return addImageLayer(doc, page, viewRect, image) >= 0;
    StampItem it;
    it.page = page;
    it.viewRect = viewRect;
    it.paint = [image, opacity](QPainter& p, const QSizeF& size) {
        p.setOpacity(opacity);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(QRectF(QPointF(0, 0), size), image);
    };
    const QByteArray pdf = paintToPdf({it});
    if (pdf.isEmpty()) return false;
    return doc.addTextLayer(page, viewRect, pdf, QString(), imageLayerTag(), -1, tr("Add image")) >= 0;
}

int addLineLayer(PdfDocument& doc, int page, const LineShape& ln, int replace) {
    const double pad = ln.width * 4 + 6;
    const QRectF bounds = QRectF(ln.a, ln.b).normalized().adjusted(-pad, -pad, pad, pad);
    const QPointF la = ln.a - bounds.topLeft(), lb = ln.b - bounds.topLeft();
    StampItem it;
    it.page = page;
    it.viewRect = bounds;
    it.paint = [=](QPainter& p, const QSizeF&) {
        p.setPen(QPen(ln.color, ln.width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        p.drawLine(la, lb);
        if (ln.arrow) {
            const double ang = std::atan2(lb.y() - la.y(), lb.x() - la.x());
            const double len = 6 + ln.width * 3;
            const QPointF p1 = lb - QPointF(std::cos(ang - 0.45) * len, std::sin(ang - 0.45) * len);
            const QPointF p2 = lb - QPointF(std::cos(ang + 0.45) * len, std::sin(ang + 0.45) * len);
            p.setBrush(ln.color);
            p.drawPolygon(QPolygonF({lb, p1, p2}));
        }
    };
    const QByteArray pdf = paintToPdf({it});
    if (pdf.isEmpty()) return -1;
    // the ends as parts of the box, so they follow when the layer is moved or stretched
    QJsonObject o;
    o[QStringLiteral("kind")] = QStringLiteral("line");
    o[QStringLiteral("a")] = QJsonArray{la.x() / bounds.width(), la.y() / bounds.height()};
    o[QStringLiteral("b")] = QJsonArray{lb.x() / bounds.width(), lb.y() / bounds.height()};
    o[QStringLiteral("color")] = ln.color.name(QColor::HexArgb);
    o[QStringLiteral("width")] = ln.width;
    o[QStringLiteral("arrow")] = ln.arrow;
    return doc.addTextLayer(page, bounds, pdf, QString(), QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)), replace,
                            replace >= 0 ? tr("Change line") : ln.arrow ? tr("Add arrow") : tr("Add line"));
}

bool decodeLineLayer(const QString& layer, const QRectF& rect, LineShape* ln) {
    const QJsonObject o = QJsonDocument::fromJson(layer.toUtf8()).object();
    if (o.value(QStringLiteral("kind")).toString() != QLatin1String("line")) return false;
    const QJsonArray a = o.value(QStringLiteral("a")).toArray(), b = o.value(QStringLiteral("b")).toArray();
    ln->a = rect.topLeft() + QPointF(a.at(0).toDouble() * rect.width(), a.at(1).toDouble() * rect.height());
    ln->b = rect.topLeft() + QPointF(b.at(0).toDouble() * rect.width(), b.at(1).toDouble() * rect.height());
    ln->color = QColor::fromString(o.value(QStringLiteral("color")).toString());
    ln->width = o.value(QStringLiteral("width")).toDouble(2);
    ln->arrow = o.value(QStringLiteral("arrow")).toBool();
    return true;
}

bool addLine(PdfDocument& doc, int page, QPointF a, QPointF b, const QColor& color, double width, bool arrow) {
    return addLineLayer(doc, page, {a, b, color, width, arrow}) >= 0;
}

[[maybe_unused]] static bool addLineStamped(PdfDocument& doc, int page, QPointF a, QPointF b, const QColor& color, double width, bool arrow) {
    double pad = width * 4 + 6;
    QRectF bounds = QRectF(a, b).normalized().adjusted(-pad, -pad, pad, pad);
    QPointF la = a - bounds.topLeft(), lb = b - bounds.topLeft();
    StampItem it;
    it.page = page;
    it.viewRect = bounds;
    it.paint = [=](QPainter& p, const QSizeF&) {
        QPen pen(color, width, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
        p.setPen(pen);
        p.drawLine(la, lb);
        if (arrow) {
            double ang = std::atan2(lb.y() - la.y(), lb.x() - la.x());
            double len = 6 + width * 3;
            QPointF p1 = lb - QPointF(std::cos(ang - 0.45) * len, std::sin(ang - 0.45) * len);
            QPointF p2 = lb - QPointF(std::cos(ang + 0.45) * len, std::sin(ang + 0.45) * len);
            p.setBrush(color);
            p.drawPolygon(QPolygonF({lb, p1, p2}));
        }
    };
    return applyStamps(doc, {it}, arrow ? tr("Add arrow") : tr("Add line"));
}

static QList<int> allPagesIfEmpty(const QList<int>& pages, int count) {
    if (!pages.isEmpty()) return pages;
    QList<int> all;
    for (int i = 0; i < count; ++i) all << i;
    return all;
}

bool addWatermark(PdfDocument& doc, const WatermarkOptions& o) {
    QVector<StampItem> items;
    for (int pg : allPagesIfEmpty(o.pages, doc.pageCount())) {
        StampItem it;
        it.page = pg;
        QSizeF ps = doc.pageSize(pg);
        it.viewRect = QRectF(QPointF(0, 0), ps);
        it.background = o.behind;
        it.paint = [o](QPainter& p, const QSizeF& size) {
            p.setOpacity(o.opacity);
            p.translate(size.width() / 2, size.height() / 2);
            p.rotate(-o.angle);
            if (!o.text.isEmpty()) {
                double diag = std::hypot(size.width(), size.height());
                QFont f = o.font;
                // measure at 100pt and scale so the text spans relativeSize of the diagonal
                QFont probe = f;
                probe.setPointSizeF(100);
                QFontMetricsF fm(probe);
                double w = std::max(1.0, fm.horizontalAdvance(o.text));
                double pt = std::clamp(100.0 * diag * o.relativeSize / w, 6.0, 400.0);
                p.setFont(stampFont(f, pt));
                p.setPen(o.color);
                p.setLayoutDirection(directionOf(o.text));
                QRectF r(-diag, -pt, 2 * diag, 2 * pt);
                p.drawText(r, Qt::AlignCenter, o.text);
            } else if (!o.image.isNull()) {
                double w = size.width() * o.relativeSize;
                double h = w * o.image.height() / std::max(1, o.image.width());
                p.setRenderHint(QPainter::SmoothPixmapTransform);
                p.drawImage(QRectF(-w / 2, -h / 2, w, h), o.image);
            }
        };
        items.push_back(std::move(it));
    }
    return applyStamps(doc, items, tr("Watermark"));
}

int addWatermarkLayers(PdfDocument& doc, const WatermarkOptions& o) {
    if (o.text.trimmed().isEmpty()) return 0;
    static QImage probe = [] {  // metrics in points
        QImage img(1, 1, QImage::Format_ARGB32);
        img.setDotsPerMeterX(int(std::lround(72 / 0.0254)));
        img.setDotsPerMeterY(int(std::lround(72 / 0.0254)));
        return img;
    }();
    const QString group = QUuid::createUuid().toString(QUuid::WithoutBraces);
    doc.beginUndoGroup(tr("Watermark"));
    int added = 0;
    for (int pg : allPagesIfEmpty(o.pages, doc.pageCount())) {
        const QSizeF ps = doc.pageSize(pg);
        const double diag = std::hypot(ps.width(), ps.height());
        QFont f = o.font;
        f.setPointSizeF(100);
        const double w = std::max(1.0, QFontMetricsF(f, &probe).horizontalAdvance(o.text));
        const double pt = std::clamp(100.0 * diag * o.relativeSize / w, 6.0, 400.0);
        TextStyle st;
        st.font = o.font;
        st.font.setPointSizeF(pt);
        st.color = o.color;
        st.opacity = o.opacity;
        st.rotation = -o.angle;
        st.align = Qt::AlignHCenter | Qt::AlignVCenter;
        st.direction = Qt::LayoutDirectionAuto;
        st.repeat = o.text;
        st.group = group;
        st.watermark = true;
        const QSizeF sz = textBoxSize(o.text, st) + QSizeF(pt * 0.4, 4);
        const QRectF own(QPointF(ps.width() / 2 - sz.width() / 2, ps.height() / 2 - sz.height() / 2), sz);
        added += addTextBox(doc, pg, own, o.text, st) >= 0 ? 1 : 0;
    }
    doc.endUndoGroup();
    return added;
}

QString expandTokens(const QString& t, int n, int total, const QString& file, const QString& title, const QString& bates) {
    QString s = t;
    s.replace(QLatin1String("{page}"), QString::number(n));
    s.replace(QLatin1String("{pages}"), QString::number(total));
    s.replace(QLatin1String("{date}"), QLocale().toString(QDate::currentDate(), QLocale::ShortFormat));
    s.replace(QLatin1String("{time}"), QLocale().toString(QTime::currentTime(), QLocale::ShortFormat));
    s.replace(QLatin1String("{file}"), file);
    s.replace(QLatin1String("{title}"), title);
    s.replace(QLatin1String("{bates}"), bates);
    return s;
}

bool addHeaderFooter(PdfDocument& doc, const HeaderFooterOptions& o) {
    QVector<StampItem> items;
    const QList<int> pages = allPagesIfEmpty(o.pages, doc.pageCount());
    const int total = doc.pageCount();
    const QString file = QFileInfo(doc.filePath()).completeBaseName();
    const QString title = doc.metadata("Title");
    int seq = 0;
    for (int pg : pages) {
        int number = o.startNumber + pg;
        QString bates = o.batesPrefix + QStringLiteral("%1").arg(o.startNumber + seq, o.batesDigits, 10, QChar('0')) + o.batesSuffix;
        ++seq;
        auto ex = [&](const QString& s) { return expandTokens(s, number, total + o.startNumber - 1, file, title, bates); };
        QStringList texts = {ex(o.headerLeft), ex(o.headerCenter), ex(o.headerRight),
                             ex(o.footerLeft), ex(o.footerCenter), ex(o.footerRight)};
        bool any = std::any_of(texts.begin(), texts.end(), [](const QString& s) { return !s.isEmpty(); });
        if (!any) continue;
        StampItem it;
        it.page = pg;
        it.viewRect = QRectF(QPointF(0, 0), doc.pageSize(pg));
        it.paint = [o, texts](QPainter& p, const QSizeF& size) {
            double pt = o.font.pointSizeF() > 0 ? o.font.pointSizeF() : 10;
            p.setFont(stampFont(o.font, pt));
            p.setPen(o.color);
            double m = o.margin, lh = pt * 1.6;
            QRectF header(m, m * 0.6, size.width() - 2 * m, lh);
            QRectF footer(m, size.height() - m * 0.6 - lh, size.width() - 2 * m, lh);
            const Qt::Alignment al[3] = {Qt::AlignLeft, Qt::AlignHCenter, Qt::AlignRight};
            for (int i = 0; i < 6; ++i) {
                if (texts[i].isEmpty()) continue;
                // (absolute: in Hebrew Qt would take "right" for the side where a line ends)
                QTextOption opt(Qt::Alignment(al[i % 3]) | Qt::AlignVCenter | Qt::AlignAbsolute);
                opt.setUseDesignMetrics(true);
                opt.setTextDirection(directionOf(texts[i]));
                p.drawText(i < 3 ? header : footer, texts[i], opt);
            }
        };
        items.push_back(std::move(it));
    }
    if (items.isEmpty()) return false;
    return applyStamps(doc, items, tr("Header and footer"));
}

// ------------------------------------------------------------------ image compression
namespace {
struct MemAccess {
    QByteArray data;
    static int getBlock(void* param, unsigned long pos, unsigned char* buf, unsigned long size) {
        auto* self = static_cast<MemAccess*>(param);
        if (qint64(pos) + qint64(size) > qint64(self->data.size())) return 0;
        std::memcpy(buf, self->data.constData() + pos, size);
        return 1;
    }
};

QImage bitmapToImage(FPDF_BITMAP bmp) {
    if (!bmp) return {};
    int w = FPDFBitmap_GetWidth(bmp), h = FPDFBitmap_GetHeight(bmp), stride = FPDFBitmap_GetStride(bmp);
    int fmt = FPDFBitmap_GetFormat(bmp);
    const uchar* src = static_cast<const uchar*>(FPDFBitmap_GetBuffer(bmp));
    QImage out;
    switch (fmt) {
    case FPDFBitmap_Gray: out = QImage(src, w, h, stride, QImage::Format_Grayscale8).copy(); break;
    case FPDFBitmap_BGR: {
        out = QImage(w, h, QImage::Format_RGB32);
        for (int y = 0; y < h; ++y) {
            const uchar* s = src + y * stride;
            QRgb* d = reinterpret_cast<QRgb*>(out.scanLine(y));
            for (int x = 0; x < w; ++x) d[x] = qRgb(s[x * 3 + 2], s[x * 3 + 1], s[x * 3]);
        }
        break;
    }
    case FPDFBitmap_BGRx: out = QImage(src, w, h, stride, QImage::Format_RGB32).copy(); break;
    case FPDFBitmap_BGRA: out = QImage(src, w, h, stride, QImage::Format_ARGB32).copy(); break;
    default: break;
    }
    return out;
}
}  // namespace

int compressImages(PdfDocument& doc, const CompressImagesOptions& o) {
    doc.checkpoint(tr("Compress images"));
    int changed = 0;
    QSet<int> touched;
    {
        YERIA_PDFIUM_LOCK;
        const int n = doc.pageCount();
        for (int pg = 0; pg < n; ++pg) {
            PageEdit edit(doc, pg);
            auto core = doc.core();
            FPDF_PAGE page = edit.page();
            if (!page) continue;
            const int count = FPDFPage_CountObjects(page);
            for (int i = 0; i < count; ++i) {
                FPDF_PAGEOBJECT obj = FPDFPage_GetObject(page, i);
                if (!obj || FPDFPageObj_GetType(obj) != FPDF_PAGEOBJ_IMAGE) continue;
                unsigned int pw = 0, ph = 0;
                if (!FPDFImageObj_GetImagePixelSize(obj, &pw, &ph) || pw < 16 || ph < 16) continue;
                float l, b, r, t;
                if (!FPDFPageObj_GetBounds(obj, &l, &b, &r, &t)) continue;
                double wIn = std::max(0.01, double(r - l) / 72.0), hIn = std::max(0.01, double(t - b) / 72.0);
                double dpi = std::max(pw / wIn, ph / hIn);
                if (dpi <= o.maxDpi * 1.15 && !o.grayscale) continue;
                // skip images with transparency (soft masks would be lost)
                FPDF_BITMAP rendered = FPDFImageObj_GetRenderedBitmap(core->doc, page, obj);
                bool hasAlpha = false;
                if (rendered) {
                    QImage ri = bitmapToImage(rendered);
                    FPDFBitmap_Destroy(rendered);
                    if (ri.hasAlphaChannel()) {
                        QImage a = ri.convertToFormat(QImage::Format_ARGB32);
                        for (int y = 0; y < a.height() && !hasAlpha; y += 3) {
                            const QRgb* line = reinterpret_cast<const QRgb*>(a.constScanLine(y));
                            for (int x = 0; x < a.width(); x += 3)
                                if (qAlpha(line[x]) < 250) { hasAlpha = true; break; }
                        }
                    }
                }
                if (hasAlpha) continue;
                FPDF_BITMAP bmp = FPDFImageObj_GetBitmap(obj);
                QImage img = bitmapToImage(bmp);
                if (bmp) FPDFBitmap_Destroy(bmp);
                if (img.isNull()) continue;
                double factor = std::min(1.0, o.maxDpi / dpi);
                if (factor < 1.0)
                    img = img.scaled(std::max(1, int(img.width() * factor)), std::max(1, int(img.height() * factor)),
                                     Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
                if (o.grayscale) img = img.convertToFormat(QImage::Format_Grayscale8);
                else if (img.format() != QImage::Format_Grayscale8) img = img.convertToFormat(QImage::Format_RGB32);
                MemAccess acc;
                QBuffer buf(&acc.data);
                buf.open(QIODevice::WriteOnly);
                QImageWriter wr(&buf, "jpg");
                wr.setQuality(o.jpegQuality);
                wr.setOptimizedWrite(true);
                if (!wr.write(img)) continue;
                buf.close();
                FPDF_FILEACCESS fa{};
                fa.m_FileLen = (unsigned long)acc.data.size();
                fa.m_GetBlock = &MemAccess::getBlock;
                fa.m_Param = &acc;
                FPDF_PAGE pages[1] = {page};
                if (FPDFImageObj_LoadJpegFileInline(pages, 1, obj, &fa)) {
                    ++changed;
                    edit.imageChanged(obj);
                    touched.insert(pg);
                }
            }
            if (touched.contains(pg)) edit.commit();
            else core->closePage(pg);
        }
    }
    for (int pg : std::as_const(touched)) doc.notifyPageChanged(pg);
    return changed;
}

// ------------------------------------------------------------------ creation
std::unique_ptr<PdfDocument> imagesToPdf(const QStringList& files, QSizeF pageSizePt, double marginPt, QString* error) {
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    QPdfWriter w(&buf);
    w.setResolution(300);
    w.setCreator(QStringLiteral("Yeria"));
    QPainter p;
    bool first = true;
    for (const QString& f : files) {
        QImageReader rd(f);
        rd.setAutoTransform(true);
        QImage img = rd.read();
        if (img.isNull()) {
            if (error) *error = tr("Cannot read image: %1").arg(f);
            continue;
        }
        QSizeF ps = pageSizePt;
        if (ps.isEmpty()) {
            double dx = img.dotsPerMeterX() > 0 ? img.dotsPerMeterX() * 0.0254 : 96;
            double dy = img.dotsPerMeterY() > 0 ? img.dotsPerMeterY() * 0.0254 : 96;
            ps = QSizeF(img.width() * 72.0 / dx + 2 * marginPt, img.height() * 72.0 / dy + 2 * marginPt);
        }
        w.setPageSize(QPageSize(ps, QPageSize::Point, QString(), QPageSize::ExactMatch));
        w.setPageMargins(QMarginsF(0, 0, 0, 0), QPageLayout::Point);
        if (first) {
            if (!p.begin(&w)) return nullptr;
            first = false;
        } else {
            w.newPage();
        }
        double k = 300.0 / 72.0;
        QRectF area(marginPt * k, marginPt * k, (ps.width() - 2 * marginPt) * k, (ps.height() - 2 * marginPt) * k);
        QSizeF s = QSizeF(img.size()).scaled(area.size(), Qt::KeepAspectRatio);
        QRectF target(area.center() - QPointF(s.width() / 2, s.height() / 2), s);
        p.setRenderHint(QPainter::SmoothPixmapTransform);
        p.drawImage(target, img);
    }
    if (first) return nullptr;
    p.end();
    PdfDocument::OpenStatus st;
    return PdfDocument::fromData(out, {}, &st);
}

std::unique_ptr<PdfDocument> textToPdf(const QString& text, const QFont& font, QSizeF pageSizePt, double marginPt) {
    QByteArray out;
    QBuffer buf(&out);
    buf.open(QIODevice::WriteOnly);
    QPdfWriter w(&buf);
    w.setCreator(QStringLiteral("Yeria"));
    w.setPageSize(QPageSize(pageSizePt, QPageSize::Point, QString(), QPageSize::ExactMatch));
    w.setPageMargins(QMarginsF(marginPt, marginPt, marginPt, marginPt), QPageLayout::Point);
    QTextDocument td;
    td.setDefaultFont(embeddable(font));
    QTextOption opt = td.defaultTextOption();
    opt.setTextDirection(directionOf(text));
    opt.setAlignment(Qt::AlignAbsolute | (text.isRightToLeft() ? Qt::AlignRight : Qt::AlignLeft));
    td.setDefaultTextOption(opt);
    td.setPlainText(text);
    td.print(&w);
    buf.close();
    PdfDocument::OpenStatus st;
    return PdfDocument::fromData(out, {}, &st);
}

std::unique_ptr<PdfDocument> mergeFiles(const QStringList& files, QString* error) {
    auto out = PdfDocument::createEmpty();
    for (const QString& f : files) {
        PdfDocument::OpenStatus st;
        auto src = PdfDocument::open(f, {}, &st);
        if (!src) {
            if (error) *error = tr("Cannot open %1").arg(f);
            return nullptr;
        }
        QList<int> all;
        for (int i = 0; i < src->pageCount(); ++i) all << i;
        out->importPages(*src, all, out->pageCount());
    }
    out->setModified(true);
    return out;
}

// ------------------------------------------------------------------ page ranges
QList<int> parsePageRange(const QString& specIn, int count, bool* ok) {
    QList<int> out;
    bool good = true;
    QString spec = specIn.trimmed().toLower();
    if (spec.isEmpty() || spec == QLatin1String("all")) {
        for (int i = 0; i < count; ++i) out << i;
        if (ok) *ok = true;
        return out;
    }
    if (spec == QLatin1String("odd") || spec == QLatin1String("even")) {
        for (int i = (spec == QLatin1String("odd") ? 0 : 1); i < count; i += 2) out << i;
        if (ok) *ok = true;
        return out;
    }
    static const QRegularExpression sep(QStringLiteral("[,;\\s]+"));
    for (const QString& partRaw : spec.split(sep, Qt::SkipEmptyParts)) {
        QString part = partRaw;
        part.replace(QLatin1String("last"), QString::number(count));
        int dash = part.indexOf('-');
        bool a = true, b = true;
        int from, to;
        if (dash < 0) {
            from = to = part.toInt(&a);
        } else {
            QString l = part.left(dash), r = part.mid(dash + 1);
            from = l.isEmpty() ? 1 : l.toInt(&a);
            to = r.isEmpty() ? count : r.toInt(&b);
        }
        if (!a || !b || from < 1 || to < 1 || from > count || to > count) {
            good = false;
            continue;
        }
        if (from <= to)
            for (int i = from; i <= to; ++i) out << i - 1;
        else
            for (int i = from; i >= to; --i) out << i - 1;
    }
    if (ok) *ok = good && !out.isEmpty();
    return out;
}

QString formatPageRange(QList<int> pages) {
    std::sort(pages.begin(), pages.end());
    pages.erase(std::unique(pages.begin(), pages.end()), pages.end());
    QStringList parts;
    for (int i = 0; i < pages.size();) {
        int j = i;
        while (j + 1 < pages.size() && pages[j + 1] == pages[j] + 1) ++j;
        parts << (i == j ? QString::number(pages[i] + 1) : QStringLiteral("%1-%2").arg(pages[i] + 1).arg(pages[j] + 1));
        i = j + 1;
    }
    return parts.join(QStringLiteral(", "));
}

}  // namespace yeria::tools
