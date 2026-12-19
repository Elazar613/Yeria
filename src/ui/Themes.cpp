#include "ui/Themes.h"

#include <QApplication>
#include <QButtonGroup>
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QListWidget>
#include <QPainter>
#include <QPainterPath>
#include <QPushButton>
#include <QRadioButton>
#include <QStandardPaths>
#include <QStyle>
#include <QStyleHints>
#include <QVBoxLayout>

namespace yeria {

namespace {


// The colours of a look: the window, the lists and fields, the text, the bars, the marking colour
struct Colors {
    QColor window, base, alt, text, bar, highlight, highlightText, link, mid, desk;
};

QColor mixed(const QColor& a, const QColor& b, double t) {
    return QColor::fromRgbF(a.redF() * (1 - t) + b.redF() * t, a.greenF() * (1 - t) + b.greenF() * t, a.blueF() * (1 - t) + b.blueF() * t);
}

Colors colorsOf(const QString& theme, const QString& shade) {
    auto C = [](const char* w, const char* b, const char* a, const char* t, const char* bar, const char* h, const char* ht, const char* l,
                const char* m, const char* d) {
        return Colors{QColor(w), QColor(b), QColor(a), QColor(t), QColor(bar), QColor(h), QColor(ht), QColor(l), QColor(m), QColor(d)};
    };
    const bool dark = shade == QLatin1String("dark"), soft = shade == QLatin1String("soft");
    if (theme == QLatin1String("office"))
        return dark ? C("#1f2630", "#262e3a", "#2b3441", "#e3e8ee", "#2b3441", "#4d8fe0", "#ffffff", "#8ab8f0", "#6b7a8c", "#161b22")
               : soft ? C("#e9edf1", "#f6f8fa", "#e2e7ec", "#3b4756", "#dfe5eb", "#7d9cc0", "#ffffff", "#4f73a0", "#9aa6b4", "#cfd6de")
                      : C("#eef2f6", "#ffffff", "#e6ecf2", "#1e2a38", "#e2e8ef", "#2f6db5", "#ffffff", "#1f5aa6", "#8794a5", "#c3ccd6");
    if (theme == QLatin1String("notebook"))
        return dark ? C("#22303a", "#2a3a45", "#30424e", "#e8eef2", "#1c2830", "#e8c547", "#1c2830", "#9fd0ff", "#7f929e", "#14191d")
               : soft ? C("#f5f4f0", "#fbfaf7", "#ecebe5", "#45506a", "#ecebe4", "#f3e7a0", "#45506a", "#4d6aa8", "#a5a494", "#d6d1c4")
                      : C("#fbf7ea", "#fffdf5", "#f3ead3", "#1d2f6f", "#f1e8d0", "#ffe56b", "#1d2f6f", "#2f4f9e", "#9c8d6c", "#cdb48a");
    if (theme == QLatin1String("wood"))
        return dark ? C("#2b2118", "#352a20", "#3d3026", "#f0e4d2", "#241b13", "#c98a4b", "#1a120b", "#e8b27c", "#8a7660", "#1d160f")
               : soft ? C("#f3ece1", "#fbf8f2", "#ece3d5", "#5a4836", "#e9dfcf", "#b9895c", "#ffffff", "#8a5a2e", "#b3a28c", "#cdb595")
                      : C("#efe3cf", "#fbf6ec", "#e8dcc6", "#3a2a1a", "#d9c4a0", "#9a5b2a", "#ffffff", "#7a4316", "#a8957a", "#a87f53");
    if (theme == QLatin1String("colorful"))
        return dark ? C("#1d1630", "#261d3d", "#2e2448", "#f3eaff", "#2a2045", "#ff7eb0", "#1d1630", "#8fd3ff", "#7d6f9c", "#130e22")
               : soft ? C("#f8f4fb", "#fdfbff", "#f1eaf7", "#4a4060", "#efe6f6", "#c9a3e6", "#2a1f3d", "#7a5ab0", "#ab9fc0", "#e0d5ec")
                      : C("#fdf6ff", "#ffffff", "#f7ecfd", "#2a1f3d", "#ffe7f0", "#ff5c93", "#ffffff", "#6c3fd1", "#b49cc8", "#e9d8f7");
    if (theme == QLatin1String("contrast"))
        return C("#000000", "#000000", "#141414", "#ffffff", "#0a0a0a", "#ffd400", "#000000", "#7fd4ff", "#b0b0b0", "#000000");
    // classic, soft (light and dark are the platform's own)
    return C("#f2f1ee", "#fafaf8", "#ebeae6", "#3a3a3a", "#ebeae6", "#7a9cc6", "#ffffff", "#3f6ea8", "#a3a29e", "#d9d7d2");
}

QPalette paletteOf(const Colors& k) {
    QPalette p;
    for (auto g : {QPalette::Active, QPalette::Inactive}) {
        p.setColor(g, QPalette::Window, k.window);
        p.setColor(g, QPalette::WindowText, k.text);
        p.setColor(g, QPalette::Base, k.base);
        p.setColor(g, QPalette::AlternateBase, k.alt);
        p.setColor(g, QPalette::Text, k.text);
        p.setColor(g, QPalette::Button, k.bar);
        p.setColor(g, QPalette::ButtonText, k.text);
        p.setColor(g, QPalette::ToolTipBase, k.base);
        p.setColor(g, QPalette::ToolTipText, k.text);
        p.setColor(g, QPalette::PlaceholderText, k.mid);
        p.setColor(g, QPalette::Highlight, k.highlight);
        p.setColor(g, QPalette::HighlightedText, k.highlightText);
        p.setColor(g, QPalette::Accent, k.highlight);
        p.setColor(g, QPalette::Link, k.link);
        p.setColor(g, QPalette::BrightText, k.highlightText);
        p.setColor(g, QPalette::Light, k.base.lighter(110));
        p.setColor(g, QPalette::Midlight, k.bar.lighter(105));
        p.setColor(g, QPalette::Mid, k.mid);
        p.setColor(g, QPalette::Dark, k.mid.darker(130));
        p.setColor(g, QPalette::Shadow, Qt::black);
    }
    for (auto r : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText}) p.setColor(QPalette::Disabled, r, k.mid);
    for (auto r : {QPalette::Window, QPalette::Base, QPalette::Button}) p.setColor(QPalette::Disabled, r, p.color(QPalette::Active, r));
    p.setColor(QPalette::Disabled, QPalette::Highlight, k.mid);
    return p;
}

// The paper of a notebook: its lines, drawn once into a small picture the style sheet repeats
QString paperLines(const Colors& k, bool dark) {
    const QString name = QStringLiteral("yeria-lines-%1.png").arg(k.window.name().mid(1));
    const QString path = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation)).filePath(name);
    if (!QFileInfo::exists(path)) {
        QImage img(8, 30, QImage::Format_ARGB32);
        img.fill(k.window);
        const QColor line = dark ? k.window.lighter(135) : mixed(k.window, QColor("#7fa3d6"), 0.35);
        for (int x = 0; x < img.width(); ++x) img.setPixelColor(x, img.height() - 1, line);
        img.save(path);
    }
    return QDir::fromNativeSeparators(path);
}

QString styleOf(const QString& theme, const QString& shade, const Colors& k) {
    const bool dark = shade == QLatin1String("dark");
    const QString W = k.window.name(), B = k.base.name(), T = k.text.name(), BAR = k.bar.name(), H = k.highlight.name(),
                  M = k.mid.name(), HS = mixed(k.highlight, k.base, 0.7).name(), HS2 = mixed(k.highlight, k.base, 0.45).name();
    const int radius = theme == QLatin1String("colorful") ? 14 : theme == QLatin1String("office") ? 4 : 8;
    QString css = QStringLiteral(R"(
QMainWindow, QDialog { background: %1; }
QToolBar { background: %4; border: none; border-bottom: 1px solid %6; padding: 3px; spacing: 2px; }
QToolButton { border-radius: %9px; padding: 3px; }
QToolButton:hover { background: %7; }
QToolButton:checked, QToolButton:pressed { background: %8; border: 1px solid %5; }
QMenuBar { background: %4; color: %3; }
QMenuBar::item:selected { background: %7; color: %3; }
QMenu { background: %2; color: %3; border: 1px solid %6; }
QMenu::item:selected { background: %7; color: %3; }
QPushButton { background: %2; color: %3; border: 2px solid %5; border-radius: %9px; padding: 5px 14px; }
QPushButton:hover { background: %7; }
QPushButton:default { border-width: 3px; }
QPushButton:disabled { color: %6; border-color: %6; }
QTabBar::tab { background: %4; color: %3; border: 1px solid %6; border-bottom: none;
               border-top-left-radius: %9px; border-top-right-radius: %9px; padding: 5px 12px; margin: 0 2px; }
QTabBar::tab:selected { background: %2; border-top: 3px solid %5; }
QStatusBar { background: %4; color: %3; border-top: 1px solid %6; }
QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox { background: %2; color: %3; border: 1px solid %6; border-radius: 6px; padding: 2px 6px; }
QListWidget, QTreeWidget, QTreeView, QListView, QTextEdit, QPlainTextEdit { background: %2; color: %3; border: 1px solid %6; border-radius: 6px; }
QToolTip { background: %2; color: %3; border: 1px solid %5; }
)")
                      .arg(W, B, T, BAR, H, M, HS, HS2)
                      .arg(radius);
    if (theme == QLatin1String("notebook"))
        css += QStringLiteral(R"(
QToolBar { border-bottom: 2px dashed %2; }
#homePaper { background-color: %1; background-image: url("%3"); background-repeat: repeat-xy; }
#paperMargin { background: %4; }
)").arg(W, M, paperLines(k, dark), dark ? QStringLiteral("#a0525a") : QStringLiteral("#eba3a3"));
    if (theme == QLatin1String("wood"))  // a wooden frame around the page of tools
        css += QStringLiteral("QToolBar, QMenuBar { background: qlineargradient(x1:0, y1:0, x2:0, y2:1, stop:0 %1, stop:1 %2); }\n")
                   .arg(k.bar.lighter(108).name(), k.bar.darker(106).name());
    if (theme == QLatin1String("colorful"))  // buttons filled with the colour
        css += QStringLiteral("QPushButton { background: %1; color: %2; border: none; } QPushButton:hover { background: %3; }\n")
                   .arg(H, k.highlightText.name(), k.highlight.lighter(112).name());
    return css;
}

Look g_look;

}  // namespace

const Look& currentLook() { return g_look; }

QString shadeName(const QString& shade) {
    if (shade == QLatin1String("system")) return QCoreApplication::translate("Theme", "Same as Windows");
    if (shade == QLatin1String("dark")) return QCoreApplication::translate("Theme", "Dark");
    if (shade == QLatin1String("soft")) return QCoreApplication::translate("Theme", "Soft");
    return QCoreApplication::translate("Theme", "Light");
}

QList<ThemeInfo> themeList() {
    const QStringList three{"light", "dark", "soft"};
    return {{"classic", QCoreApplication::translate("Theme", "Classic"), QCoreApplication::translate("Theme", "The look of Windows itself: clean and familiar. The main look of Yeria."),
             {"system", "light", "dark", "soft"}},
            {"office", QCoreApplication::translate("Theme", "Office"), QCoreApplication::translate("Theme", "Grey-blue and tidy, with straight corners: an office program, calm for long work."), three},
            {"notebook", QCoreApplication::translate("Theme", "Notebook"), QCoreApplication::translate("Theme", "Lined paper, the tools as sticky notes, buttons in ink blue and marking like a highlighter."), three},
            {"wood", QCoreApplication::translate("Theme", "Wooden desk"), QCoreApplication::translate("Theme", "Warm wood and paper: the document lies on a desk, the bars are a wooden frame."), three},
            {"colorful", QCoreApplication::translate("Theme", "Colourful"), QCoreApplication::translate("Theme", "Bright colours and round shapes: cheerful and easy to tell apart."), three},
            {"contrast", QCoreApplication::translate("Theme", "High contrast"), QCoreApplication::translate("Theme", "White and yellow on black, for low vision: everything stands out as much as it can."), {"dark"}}};
}

void applyTheme(const QString& themeIn) {
    // the older names
    static const QHash<QString, QString> older{{"system", "classic:system"}, {"light", "classic:light"},   {"dark", "classic:dark"},
                                               {"blue", "office:light"},     {"green", "classic:soft"},   {"warm", "wood:soft"},
                                               {"contrast", "contrast:dark"}, {"notebook", "notebook:light"}};
    const QString full = older.value(themeIn, themeIn);
    QString theme = full.section(':', 0, 0), shade = full.section(':', 1, 1);
    if (theme.isEmpty()) theme = QStringLiteral("classic");
    if (shade.isEmpty()) shade = theme == QLatin1String("classic") ? QStringLiteral("system") : QStringLiteral("light");

    auto* hints = QGuiApplication::styleHints();
    const bool platformOwn = theme == QLatin1String("classic") && shade != QLatin1String("soft");
    const bool dark = shade == QLatin1String("dark");
    if (theme == QLatin1String("classic") && shade == QLatin1String("system")) hints->unsetColorScheme();
    else hints->setColorScheme(dark ? Qt::ColorScheme::Dark : Qt::ColorScheme::Light);

    const Colors k = colorsOf(theme, shade);
    g_look = Look{};
    g_look.theme = theme;
    g_look.shade = shade;
    g_look.dark = dark;
    if (!platformOwn) {
        g_look.desk = k.desk;
        g_look.tile = k.base;
    }
    g_look.tiles = theme == QLatin1String("notebook") ? TileStyle::Sticky
                   : theme == QLatin1String("office")   ? TileStyle::Flat
                   : theme == QLatin1String("wood")     ? TileStyle::Card
                   : theme == QLatin1String("colorful") ? TileStyle::Bubble
                                                        : TileStyle::Rounded;
    static bool custom = false;
    if (platformOwn) {
        qApp->setStyleSheet(QString());
        if (custom) QApplication::setPalette(QPalette());  // (nothing set: the platform's and the style's own colours again)
        custom = false;
    } else {
        QApplication::setPalette(paletteOf(k));
        const bool sheet = theme != QLatin1String("classic") && theme != QLatin1String("contrast");
        qApp->setStyleSheet(sheet ? styleOf(theme, shade, k) : QString());
        custom = true;
    }
    for (QWidget* w : QApplication::allWidgets()) w->update();  // (the tiles and the desk are drawn by the program)
}

QPixmap themePreview(const QString& theme, const QString& shade, QSize size) {
    Colors k = colorsOf(theme, shade);
    if (theme == QLatin1String("classic") && shade != QLatin1String("soft")) {
        const bool dark = shade == QLatin1String("dark");
        k = dark ? Colors{QColor("#202020"), QColor("#2b2b2b"), QColor("#303030"), QColor("#f0f0f0"), QColor("#2b2b2b"), QColor("#4ca0e0"),
                          QColor("#ffffff"), QColor("#8ab8f0"), QColor("#6e6e6e"), QColor("#181818")}
                 : Colors{QColor("#f3f3f3"), QColor("#ffffff"), QColor("#f0f0f0"), QColor("#1b1b1b"), QColor("#f3f3f3"), QColor("#0067c0"),
                          QColor("#ffffff"), QColor("#0067c0"), QColor("#c8c8c8"), QColor("#d6d6d6")};
    }
    QPixmap pm(size * 2);
    pm.setDevicePixelRatio(2);
    pm.fill(k.window);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    const double w = size.width(), h = size.height();
    // the bar of tools
    p.fillRect(QRectF(0, 0, w, 28), k.bar);
    p.setPen(QPen(k.mid, theme == QLatin1String("notebook") ? 1.5 : 1, theme == QLatin1String("notebook") ? Qt::DashLine : Qt::SolidLine));
    p.drawLine(QPointF(0, 28), QPointF(w, 28));
    p.setPen(Qt::NoPen);
    for (int i = 0; i < 7; ++i) {
        p.setBrush(i == 1 ? k.highlight : k.text);
        p.setOpacity(i == 1 ? 1.0 : 0.55);
        p.drawRoundedRect(QRectF(w - 22 - i * 20, 8, 12, 12), 3, 3);
    }
    p.setOpacity(1);
    // the paper of a notebook
    if (theme == QLatin1String("notebook")) {
        p.setPen(QPen(shade == QLatin1String("dark") ? k.window.lighter(135) : mixed(k.window, QColor("#7fa3d6"), 0.35), 1));
        for (double y = 44; y < h; y += 14) p.drawLine(QPointF(0, y), QPointF(w, y));
        p.setPen(QPen(QColor(shade == QLatin1String("dark") ? "#a0525a" : "#eba3a3"), 1.5));
        p.drawLine(QPointF(w - 16, 29), QPointF(w - 16, h));
    }
    // the tiles of the home page
    const QColor tileColors[] = {QColor("#2f6fd6"), QColor("#2e8b57"), QColor("#7b4fc9"), QColor("#d9541e")};
    const TileStyle style = theme == QLatin1String("notebook") ? TileStyle::Sticky
                            : theme == QLatin1String("office")   ? TileStyle::Flat
                            : theme == QLatin1String("wood")     ? TileStyle::Card
                            : theme == QLatin1String("colorful") ? TileStyle::Bubble
                                                                 : TileStyle::Rounded;
    const bool darkish = k.window.lightness() < 128;
    for (int i = 0; i < 4; ++i) {
        const double tw = (w - 60) / 4, th = h * 0.42;
        const QRectF r(w - 24 - (i + 1) * tw - i * 4, 44, tw, th);
        QColor bg = darkish ? k.base.lighter(130) : k.base;
        double radius = 8;
        if (style == TileStyle::Sticky) {
            bg = darkish ? mixed(k.base, tileColors[i], 0.18) : mixed(QColor("#fff8c4"), tileColors[i], 0.10);
            radius = 2;
        } else if (style == TileStyle::Flat) {
            radius = 2;
        } else if (style == TileStyle::Bubble) {
            bg = mixed(darkish ? k.base : QColor(Qt::white), tileColors[i], darkish ? 0.35 : 0.22);
            radius = 14;
        }
        p.setPen(Qt::NoPen);
        if (style == TileStyle::Sticky || style == TileStyle::Card) {
            p.setBrush(QColor(0, 0, 0, 40));
            p.drawRoundedRect(r.translated(1.5, 2), radius, radius);
        }
        p.setBrush(bg);
        p.setPen(style == TileStyle::Bubble ? Qt::NoPen : QPen(k.mid, 0.8));
        p.drawRoundedRect(r, radius, radius);
        if (style == TileStyle::Flat) p.fillRect(QRectF(r.left(), r.top(), r.width(), 4), tileColors[i]);
        if (style == TileStyle::Sticky) p.fillRect(QRectF(r.center().x() - 10, r.top() - 3, 20, 6), QColor(255, 255, 255, 150));
        p.setPen(Qt::NoPen);
        p.setBrush(tileColors[i]);
        p.drawEllipse(QPointF(r.center().x(), r.top() + th * 0.38), th * 0.2, th * 0.2);
        p.setBrush(k.text);
        p.setOpacity(0.6);
        p.drawRoundedRect(QRectF(r.center().x() - tw * 0.3, r.top() + th * 0.7, tw * 0.6, 4), 2, 2);
        p.setOpacity(1);
    }
    // a document on the desk, and a button in the marking colour
    p.fillRect(QRectF(10, h * 0.62, w * 0.55, h * 0.38 - 8), k.desk);
    p.fillRect(QRectF(22, h * 0.62 + 8, w * 0.55 - 24, h * 0.38 - 16), Qt::white);
    p.setBrush(QColor("#9aa0a6"));
    for (int i = 0; i < 4; ++i) p.drawRect(QRectF(30, h * 0.62 + 16 + i * 8, w * 0.55 - 44 - (i == 3 ? 30 : 0), 3));
    const QRectF btn(w * 0.62, h * 0.74, w * 0.3, 22);
    if (theme == QLatin1String("colorful")) {
        p.setBrush(k.highlight);
        p.setPen(Qt::NoPen);
    } else {
        p.setBrush(k.base);
        p.setPen(QPen(k.highlight, 2));
    }
    p.drawRoundedRect(btn, theme == QLatin1String("colorful") ? 11 : 6, theme == QLatin1String("colorful") ? 11 : 6);
    return pm;
}

// ===================================================================== choosing
ThemeDialog::ThemeDialog(QWidget* parent, bool firstRun) : QDialog(parent) {
    setWindowTitle(firstRun ? tr("Welcome to Yeria") : tr("Theme"));
    auto* lay = new QVBoxLayout(this);
    if (firstRun) {
        auto* hello = new QLabel(tr("How should Yeria look? Choose a theme and a shade; you can change it any time in View > Theme."), this);
        hello->setWordWrap(true);
        QFont f = hello->font();
        f.setPointSizeF(f.pointSizeF() * 1.15);
        hello->setFont(f);
        lay->addWidget(hello);
    }
    auto* row = new QHBoxLayout;
    auto* left = new QVBoxLayout;
    m_list = new QListWidget(this);
    m_list->setAccessibleName(tr("Themes"));
    for (const ThemeInfo& t : themeList()) {
        auto* it = new QListWidgetItem(t.name, m_list);
        it->setData(Qt::UserRole, t.id);
        it->setIcon(QIcon(themePreview(t.id, t.shades.contains(QStringLiteral("light")) ? QStringLiteral("light") : t.shades.first(), QSize(64, 40))));
    }
    m_list->setIconSize(QSize(64, 40));
    m_list->setMinimumWidth(220);
    left->addWidget(m_list, 1);
    auto* shades = new QGroupBox(tr("Shade"), this);
    auto* sl = new QHBoxLayout(shades);
    m_system = new QRadioButton(shadeName("system"), shades);
    m_light = new QRadioButton(shadeName("light"), shades);
    m_dark = new QRadioButton(shadeName("dark"), shades);
    m_soft = new QRadioButton(shadeName("soft"), shades);
    auto* group = new QButtonGroup(this);
    for (QRadioButton* b : {m_system, m_light, m_dark, m_soft}) {
        sl->addWidget(b);
        group->addButton(b);
        connect(b, &QRadioButton::toggled, this, [this](bool on) {
            if (on) update();
        });
    }
    left->addWidget(shades);
    row->addLayout(left, 1);
    auto* right = new QVBoxLayout;
    m_preview = new QLabel(this);
    m_preview->setFixedSize(380, 240);
    m_preview->setFrameShape(QFrame::StyledPanel);
    right->addWidget(m_preview);
    m_about = new QLabel(this);
    m_about->setWordWrap(true);
    m_about->setFixedWidth(380);
    m_about->setMinimumHeight(60);
    m_about->setAlignment(Qt::AlignTop | Qt::AlignLeading);
    right->addWidget(m_about);
    right->addStretch(1);
    row->addLayout(right);
    lay->addLayout(row);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | (firstRun ? QDialogButtonBox::NoButton : QDialogButtonBox::Cancel), this);
    bb->button(QDialogButtonBox::Ok)->setText(firstRun ? tr("Start") : tr("Apply"));
    connect(bb, &QDialogButtonBox::accepted, this, [this] {
        applyTheme(chosen());
        accept();
    });
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    lay->addWidget(bb);

    // what is in use now
    const Look& now = currentLook();
    for (int i = 0; i < m_list->count(); ++i)
        if (m_list->item(i)->data(Qt::UserRole).toString() == now.theme) m_list->setCurrentRow(i);
    if (m_list->currentRow() < 0) m_list->setCurrentRow(0);
    (now.shade == QLatin1String("system") ? m_system : now.shade == QLatin1String("dark") ? m_dark : now.shade == QLatin1String("soft") ? m_soft : m_light)
        ->setChecked(true);
    connect(m_list, &QListWidget::currentRowChanged, this, [this] { update(); });
    update();
}

QString ThemeDialog::chosen() const {
    const QString theme = m_list->currentItem() ? m_list->currentItem()->data(Qt::UserRole).toString() : QStringLiteral("classic");
    const QString shade = m_system->isChecked() && m_system->isEnabled() ? QStringLiteral("system")
                          : m_dark->isChecked() && m_dark->isEnabled()  ? QStringLiteral("dark")
                          : m_soft->isChecked() && m_soft->isEnabled()  ? QStringLiteral("soft")
                          : m_light->isEnabled()                        ? QStringLiteral("light")
                                                                        : QStringLiteral("dark");
    return theme + ':' + shade;
}

void ThemeDialog::update() {
    const QString theme = m_list->currentItem() ? m_list->currentItem()->data(Qt::UserRole).toString() : QStringLiteral("classic");
    ThemeInfo info;
    for (const ThemeInfo& t : themeList())
        if (t.id == theme) info = t;
    // only the shades the theme has
    m_system->setVisible(info.shades.contains(QStringLiteral("system")));
    m_system->setEnabled(m_system->isVisible());
    m_light->setEnabled(info.shades.contains(QStringLiteral("light")));
    m_dark->setEnabled(info.shades.contains(QStringLiteral("dark")));
    m_soft->setEnabled(info.shades.contains(QStringLiteral("soft")));
    const QString full = chosen();
    m_preview->setPixmap(themePreview(theme, full.section(':', 1, 1), m_preview->size()));
    m_about->setText(QStringLiteral("<b>%1 - %2</b><br>%3").arg(info.name.toHtmlEscaped(), shadeName(full.section(':', 1, 1)).toHtmlEscaped(),
                                                                 info.description.toHtmlEscaped()));
}

}  // namespace yeria
