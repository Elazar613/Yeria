#include "app/Icons.h"

#include <QApplication>
#include <QFile>
#include <QHash>
#include <QIconEngine>
#include <QPainter>
#include <QPalette>
#include <QPixmap>
#include <QSvgRenderer>

namespace yeria {

namespace {

QHash<QString, QByteArray>& svgCache() {
    static QHash<QString, QByteArray> c;
    return c;
}

QByteArray svgData(const QString& name) {
    auto& c = svgCache();
    auto it = c.constFind(name);
    if (it != c.constEnd()) return it.value();
    QFile f(QStringLiteral(":/icons/%1.svg").arg(name));
    QByteArray d = f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    c.insert(name, d);
    return d;
}

// Renders the SVG on demand with the palette's text color, so icons follow
// light/dark themes and look crisp at any DPI.
class TintedSvgEngine : public QIconEngine {
public:
    TintedSvgEngine(QString name, QColor fixed) : m_name(std::move(name)), m_fixed(fixed) {}
    void paint(QPainter* p, const QRect& rect, QIcon::Mode mode, QIcon::State) override {
        QColor c = m_fixed.isValid() ? m_fixed : QApplication::palette().color(QPalette::WindowText);
        if (mode == QIcon::Disabled) {
            c = QApplication::palette().color(QPalette::Disabled, QPalette::WindowText);
            c.setAlphaF(0.45);
        } else if (mode == QIcon::Selected) {
            c = QApplication::palette().color(QPalette::HighlightedText);
        }
        QByteArray svg = svgData(m_name);
        svg.replace("currentColor", c.name(QColor::HexRgb).toLatin1());
        if (c.alphaF() < 1.0) svg.replace("<svg", QByteArray("<svg opacity=\"") + QByteArray::number(c.alphaF()) + "\"");
        QSvgRenderer r(svg);
        r.render(p, QRectF(rect));
    }
    QPixmap pixmap(const QSize& size, QIcon::Mode mode, QIcon::State state) override {
        return scaledPixmap(size, mode, state, 1.0);
    }
    QPixmap scaledPixmap(const QSize& size, QIcon::Mode mode, QIcon::State state, qreal scale) override {
        QPixmap pm(size * scale);
        pm.fill(Qt::transparent);
        {
            QPainter p(&pm);
            p.setRenderHint(QPainter::Antialiasing);
            paint(&p, QRect(QPoint(0, 0), size * scale), mode, state);
        }
        pm.setDevicePixelRatio(scale);
        return pm;
    }
    QIconEngine* clone() const override { return new TintedSvgEngine(m_name, m_fixed); }
    QString key() const override { return QStringLiteral("yeria-tinted"); }

private:
    QString m_name;
    QColor m_fixed;
};

}  // namespace

QIcon Icons::get(const QString& name) { return QIcon(new TintedSvgEngine(name, QColor())); }

QIcon Icons::colored(const QString& name, const QColor& color) { return QIcon(new TintedSvgEngine(name, color)); }

QIcon Icons::colorSwatch(const QColor& c) {
    QPixmap pm(32, 32);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(QPen(QColor(0, 0, 0, 120), 1.5));
    p.setBrush(c);
    p.drawRoundedRect(QRectF(4, 4, 24, 24), 5, 5);
    return QIcon(pm);
}

QIcon Icons::appIcon() { return QIcon(QStringLiteral(":/app/yeria.svg")); }

void Icons::clearCache() { svgCache().clear(); }

}  // namespace yeria
