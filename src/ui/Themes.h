// Yeria - how the program looks: a theme is a whole look (colours, shapes, paper, tiles) in three
// shades - light, dark and soft. "classic" (the platform's own look) is the main one.
// Settings keep "<theme>:<shade>", e.g. "notebook:dark"; the older names still work.
#pragma once

#include <QColor>
#include <QDialog>
#include <QPixmap>
#include <QString>
#include <QStringList>

class QListWidget;
class QLabel;
class QRadioButton;

namespace yeria {

enum class TileStyle { Rounded, Sticky, Flat, Card, Bubble };

// What the program's own drawings need to know about the look in use
struct Look {
    QString theme = QStringLiteral("classic");
    QString shade = QStringLiteral("system");
    TileStyle tiles = TileStyle::Rounded;
    QColor desk;     // under the pages (invalid: the usual grey)
    QColor tile;     // the tiles' paper (invalid: the usual)
    bool dark = false;
};
const Look& currentLook();

// Applies "<theme>:<shade>" (or an older name: "light", "dark", "notebook" ...).
void applyTheme(const QString& theme);

struct ThemeInfo {
    QString id, name, description;
    QStringList shades;  // "light", "dark", "soft" (classic also "system")
};
QList<ThemeInfo> themeList();
QString shadeName(const QString& shade);

// A small picture of the program in a look, for choosing
QPixmap themePreview(const QString& theme, const QString& shade, QSize size);

// Choosing the look: the themes, the shade, a preview and what the theme is like. Applies it on OK.
class ThemeDialog : public QDialog {
    Q_OBJECT
public:
    explicit ThemeDialog(QWidget* parent = nullptr, bool firstRun = false);
    QString chosen() const;

private:
    void update();
    QListWidget* m_list;
    QRadioButton *m_system, *m_light, *m_dark, *m_soft;
    QLabel *m_preview, *m_about;
};

}  // namespace yeria
