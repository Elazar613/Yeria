// Yeria - themed SVG icons (Tabler icons, MIT).
#pragma once

#include <QColor>
#include <QIcon>
#include <QString>

namespace yeria {

class Icons {
public:
    // Returns an icon tinted for the current palette (light/dark aware).
    static QIcon get(const QString& name);
    static QIcon colored(const QString& name, const QColor& color);
    static QIcon colorSwatch(const QColor& c);
    static QIcon appIcon();
    static void clearCache();
};

}  // namespace yeria
