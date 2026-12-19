#include "ui/PreferencesDialog.h"

#include "app/Settings.h"
#include "app/ShellIntegration.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFormLayout>
#include <QGroupBox>
#include <QHash>
#include <QFileInfo>
#include <QImage>
#include <QStandardPaths>
#include <QStyle>
#include <QLabel>
#include <QLineEdit>
#include <QEvent>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QStyleHints>
#include <QUrl>
#include <QVBoxLayout>

#include <windows.h>
#include <shlobj.h>

namespace yeria {

QList<std::pair<QString, QString>> themes() {
    return {{"system", QCoreApplication::translate("Theme", "Same as Windows")},
            {"light", QCoreApplication::translate("Theme", "Light")},
            {"dark", QCoreApplication::translate("Theme", "Dark")},
            {"blue", QCoreApplication::translate("Theme", "Calm blue")},
            {"green", QCoreApplication::translate("Theme", "Green")},
            {"warm", QCoreApplication::translate("Theme", "Warm (easy on the eyes)")},
            {"contrast", QCoreApplication::translate("Theme", "High contrast (for low vision)")},
            {"notebook", QCoreApplication::translate("Theme", "Notebook")}};
}

static QString g_skin;
QString uiSkin() { return g_skin; }

namespace {
// A whole look (not only colours): lined paper, ink-blue buttons, highlighter marking
QString notebookStyle() {
    // the lines of the paper, drawn once into a small picture the style sheet repeats
    const QString lines = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation)).filePath(QStringLiteral("yeria-notebook-lines.png"));
    if (!QFileInfo::exists(lines)) {
        QImage img(8, 30, QImage::Format_ARGB32);
        img.fill(QColor("#fbf7ea"));
        for (int x = 0; x < img.width(); ++x) img.setPixelColor(x, img.height() - 1, QColor("#c9d8ee"));
        img.save(lines);
    }
    QString url = QDir::fromNativeSeparators(lines);
    return QStringLiteral(R"(
QMainWindow, QDialog { background: #fbf7ea; }
#homePaper { background-color: #fbf7ea; background-image: url("%1"); background-repeat: repeat-xy; }
#paperMargin { background: #eba3a3; }
QToolBar { background: #f1e8d0; border: none; border-bottom: 2px dashed #c9b88f; padding: 3px; spacing: 2px; }
QToolButton { border-radius: 8px; padding: 3px; }
QToolButton:hover { background: #fff2a8; }
QToolButton:checked, QToolButton:pressed { background: #ffe56b; border: 1px solid #d4b300; }
QMenuBar { background: #f1e8d0; color: #1d2f6f; }
QMenuBar::item:selected { background: #fff2a8; color: #1d2f6f; }
QMenu { background: #fffdf5; color: #1d2f6f; border: 1px solid #c9b88f; }
QMenu::item:selected { background: #fff2a8; color: #1d2f6f; }
QPushButton { background: #fffdf5; color: #1d2f6f; border: 2px solid #3554a5; border-radius: 10px; padding: 5px 14px; }
QPushButton:hover { background: #fff2a8; }
QPushButton:default { border-width: 3px; }
QPushButton:disabled { color: #9c8d6c; border-color: #c9b88f; }
QTabBar::tab { background: #efe3c4; color: #1d2f6f; border: 1px solid #c9b88f; border-bottom: none;
               border-top-left-radius: 9px; border-top-right-radius: 9px; padding: 5px 12px; margin: 0 2px; }
QTabBar::tab:selected { background: #fffdf5; border-top: 3px solid #e0564f; }
QStatusBar { background: #f1e8d0; color: #1d2f6f; border-top: 1px solid #c9b88f; }
QLineEdit, QComboBox, QSpinBox, QDoubleSpinBox { background: #fffdf5; color: #1d2f6f; border: 1px solid #9aa9cf;
               border-radius: 6px; padding: 2px 6px; }
QListWidget, QTreeWidget, QTreeView, QListView, QTextEdit, QPlainTextEdit { background: #fffdf5; color: #1d2f6f;
               border: 1px solid #c9b88f; border-radius: 6px; }
QToolTip { background: #fff7c2; color: #1d2f6f; border: 1px solid #d4b300; }
)").arg(url);
}
}  // namespace

namespace {
// The colours of a theme: the window, the lists and fields, the text, and the marking colour
struct Colors {
    QColor window, base, alt, text, button, highlight, highlightText, link, mid;
};
QPalette paletteOf(const Colors& k) {
    QPalette p;
    for (auto g : {QPalette::Active, QPalette::Inactive}) {
        p.setColor(g, QPalette::Window, k.window);
        p.setColor(g, QPalette::WindowText, k.text);
        p.setColor(g, QPalette::Base, k.base);
        p.setColor(g, QPalette::AlternateBase, k.alt);
        p.setColor(g, QPalette::Text, k.text);
        p.setColor(g, QPalette::Button, k.button);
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
        p.setColor(g, QPalette::Midlight, k.button.lighter(105));
        p.setColor(g, QPalette::Mid, k.mid);
        p.setColor(g, QPalette::Dark, k.mid.darker(130));
        p.setColor(g, QPalette::Shadow, Qt::black);
    }
    const QColor off = k.mid;
    for (auto r : {QPalette::WindowText, QPalette::Text, QPalette::ButtonText}) p.setColor(QPalette::Disabled, r, off);
    for (auto r : {QPalette::Window, QPalette::Base, QPalette::Button}) p.setColor(QPalette::Disabled, r, p.color(QPalette::Active, r));
    p.setColor(QPalette::Disabled, QPalette::Highlight, k.mid);
    return p;
}
}  // namespace

void applyTheme(const QString& theme) {
    auto* hints = QGuiApplication::styleHints();
    static bool custom = false;
    // colours of their own on top of light or dark
    static const QHash<QString, Colors> own{
        {"blue", {QColor("#eef4fb"), QColor("#ffffff"), QColor("#e3edf8"), QColor("#14213d"), QColor("#dde9f6"), QColor("#2f6db5"),
                  QColor("#ffffff"), QColor("#1f5aa6"), QColor("#7d8da3")}},
        {"green", {QColor("#eff6ef"), QColor("#ffffff"), QColor("#e2efe3"), QColor("#16301c"), QColor("#dcebdd"), QColor("#2e7d4f"),
                   QColor("#ffffff"), QColor("#1f6b3f"), QColor("#7f9784")}},
        {"warm", {QColor("#f6efe2"), QColor("#fdf8ef"), QColor("#efe5d2"), QColor("#3b2f22"), QColor("#ebe0cc"), QColor("#a5622a"),
                  QColor("#ffffff"), QColor("#8a4b17"), QColor("#a1937c")}},
        {"notebook", {QColor("#fbf7ea"), QColor("#fffdf5"), QColor("#f3ead3"), QColor("#1d2f6f"), QColor("#f1e8d0"), QColor("#ffe56b"),
                      QColor("#1d2f6f"), QColor("#2f4f9e"), QColor("#9c8d6c")}},
        {"contrast", {QColor("#000000"), QColor("#000000"), QColor("#141414"), QColor("#ffffff"), QColor("#1a1a1a"), QColor("#ffd400"),
                      QColor("#000000"), QColor("#7fd4ff"), QColor("#b0b0b0")}}};
    if (theme == QLatin1String("dark") || theme == QLatin1String("contrast")) hints->setColorScheme(Qt::ColorScheme::Dark);
    else if (theme == QLatin1String("system")) hints->unsetColorScheme();
    else hints->setColorScheme(Qt::ColorScheme::Light);
    g_skin = theme == QLatin1String("notebook") ? theme : QString();
    qApp->setStyleSheet(g_skin == QLatin1String("notebook") ? notebookStyle() : QString());
    if (own.contains(theme)) {
        QApplication::setPalette(paletteOf(own.value(theme)));
        custom = true;
    } else if (custom) {  // back to the style's own colours
        QApplication::setPalette(QPalette());  // (nothing set: the platform's and the style's own colours again)
        custom = false;
    }
}

PreferencesDialog::PreferencesDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Preferences"));
    auto& s = Settings::instance();
    auto* lay = new QVBoxLayout(this);

    auto* gen = new QGroupBox(tr("General"), this);
    auto* gf = new QFormLayout(gen);
    m_lang = new QComboBox(gen);
    m_lang->addItem(QStringLiteral("עברית"), "he");
    m_lang->addItem(QStringLiteral("English"), "en");
    m_lang->addItem(QStringLiteral("Русский"), "ru");
    m_lang->setCurrentIndex(std::max(0, m_lang->findData(s.language())));
    gf->addRow(tr("Language:"), m_lang);
    m_theme = new QComboBox(gen);
    for (const auto& [id, name] : themes()) m_theme->addItem(name, id);
    m_theme->setCurrentIndex(std::max(0, m_theme->findData(s.theme())));
    gf->addRow(tr("Theme:"), m_theme);
    m_author = new QLineEdit(s.author(), gen);
    gf->addRow(tr("Author name (for comments):"), m_author);
    m_session = new QCheckBox(tr("Reopen documents from the last session"), gen);
    m_session->setChecked(s.restoreSession());
    gf->addRow(m_session);
    m_default = new QPushButton(gen);
    gf->addRow(m_default);
    connect(m_default, &QPushButton::clicked, this, [this] {
        shell::registerApp();  // also "Edit with Yeria" on the right-click menu
        if (shell::isDefaultForPdf())
            QMessageBox::information(this, windowTitle(),
                                     tr("Windows Settings opens now. Next to \".pdf\", choose another program (for example Microsoft Edge)."));
        else
            QMessageBox::information(this, windowTitle(),
                                     tr("Windows does not let a program make itself the default: Windows Settings opens now. "
                                        "Click \"Set default\" at the top (or next to \".pdf\" choose Yeria)."));
        shell::openDefaultAppsSettings();
    });
    auto* menuBtn = new QPushButton(tr("Add \"Edit with Yeria\" to the right-click menu of PDF files"), gen);
    gf->addRow(menuBtn);
    connect(menuBtn, &QPushButton::clicked, this, [this] {
        shell::registerApp();
        QMessageBox::information(this, windowTitle(),
                                 tr("Done. Right-click a PDF file: \"Edit with Yeria\" is there (in Windows 11, under \"Show more options\"), "
                                    "and so is Yeria in \"Open with\"."));
    });
    updateDefaultButton();
    lay->addWidget(gen);

    auto* view = new QGroupBox(tr("View"), this);
    auto* vf = new QFormLayout(view);
    m_zoom = new QComboBox(view);
    m_zoom->addItem(tr("Fit width"), "fit-width");
    m_zoom->addItem(tr("Fit page"), "fit-page");
    m_zoom->addItem("75%", "75");
    m_zoom->addItem("100%", "100");
    m_zoom->addItem("125%", "125");
    m_zoom->addItem("150%", "150");
    m_zoom->setCurrentIndex(std::max(0, m_zoom->findData(s.defaultZoom())));
    vf->addRow(tr("Default zoom:"), m_zoom);
    m_forms = new QCheckBox(tr("Highlight form fields"), view);
    m_forms->setChecked(s.highlightForms());
    vf->addRow(m_forms);
    m_cache = new QSpinBox(view);
    m_cache->setRange(32, 4096);
    m_cache->setSuffix(tr(" MB"));
    m_cache->setValue(s.cacheMegabytes());
    vf->addRow(tr("Page cache memory:"), m_cache);
    lay->addWidget(view);

    auto* sec = new QGroupBox(tr("Security"), this);
    auto* sf = new QFormLayout(sec);
    m_links = new QCheckBox(tr("Ask before opening web links from documents"), sec);
    m_links->setChecked(s.confirmLinks());
    sf->addRow(m_links);
    auto* jsNote = new QLabel(tr("JavaScript in documents is never executed."), sec);
    jsNote->setWordWrap(true);
    sf->addRow(jsNote);
    lay->addWidget(sec);

    auto* ai = new QGroupBox(tr("Local AI assistant (Ollama)"), this);
    auto* af = new QFormLayout(ai);
    m_ollamaUrl = new QLineEdit(s.ollamaUrl(), ai);
    m_ollamaUrl->setLayoutDirection(Qt::LeftToRight);
    af->addRow(tr("Server address:"), m_ollamaUrl);
    m_ollamaModel = new QLineEdit(s.ollamaModel(), ai);
    m_ollamaModel->setPlaceholderText(tr("automatic"));
    m_ollamaModel->setLayoutDirection(Qt::LeftToRight);
    af->addRow(tr("Model:"), m_ollamaModel);
    lay->addWidget(ai);

    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    bb->button(QDialogButtonBox::Ok)->setText(tr("OK"));
    bb->button(QDialogButtonBox::Cancel)->setText(tr("Cancel"));
    connect(bb, &QDialogButtonBox::accepted, this, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    lay->addWidget(bb);
}

void PreferencesDialog::accept() {
    auto& s = Settings::instance();
    QString lang = m_lang->currentData().toString();
    m_languageChanged = lang != s.language();
    s.setLanguage(lang);
    s.setTheme(m_theme->currentData().toString());
    applyTheme(s.theme());
    s.setAuthor(m_author->text());
    s.setRestoreSession(m_session->isChecked());
    s.setDefaultZoom(m_zoom->currentData().toString());
    s.setHighlightForms(m_forms->isChecked());
    s.setCacheMegabytes(m_cache->value());
    s.setConfirmLinks(m_links->isChecked());
    s.setOllamaUrl(m_ollamaUrl->text().trimmed());
    s.setOllamaModel(m_ollamaModel->text().trimmed());
    QDialog::accept();
}

void PreferencesDialog::updateDefaultButton() {
    m_default->setText(shell::isDefaultForPdf() ? tr("Stop opening PDF files with Yeria...") : tr("Open PDF files with Yeria (set as default)..."));
}

void PreferencesDialog::changeEvent(QEvent* e) {
    QDialog::changeEvent(e);
    // back from Windows Settings: say what is true now
    if (e->type() == QEvent::ActivationChange && isActiveWindow() && m_default) updateDefaultButton();
}

void PreferencesDialog::registerFileAssociation() { shell::registerApp(); }

}  // namespace yeria
