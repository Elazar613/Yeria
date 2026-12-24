#include "ui/PreferencesDialog.h"

#include "app/Settings.h"
#include "app/ShellIntegration.h"
#include "app/Updater.h"
#include "ui/ShortcutsDialog.h"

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
    auto* themeBtn = new QPushButton(tr("Choose a theme..."), gen);
    connect(themeBtn, &QPushButton::clicked, this, [this] {
        ThemeDialog d(this);
        if (d.exec() == QDialog::Accepted) Settings::instance().setTheme(d.chosen());
    });
    gf->addRow(tr("Theme:"), themeBtn);
    m_author = new QLineEdit(s.author(), gen);
    gf->addRow(tr("Author name (for comments):"), m_author);
    m_session = new QCheckBox(tr("Reopen documents from the last session"), gen);
    m_session->setChecked(s.restoreSession());
    gf->addRow(m_session);
    m_updates = new QCheckBox(tr("Tell me when there is a new version of Yeria"), gen);
    m_updates->setToolTip(tr("Once a day Yeria asks GitHub for the number of the latest version. Nothing about your documents is sent."));
    m_updates->setChecked(Updater::automatic());
    gf->addRow(m_updates);
    auto* keysBtn = new QPushButton(tr("Keyboard shortcuts..."), gen);
    connect(keysBtn, &QPushButton::clicked, this, [this] { ShortcutsDialog(this).exec(); });
    gf->addRow(keysBtn);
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
    s.setAuthor(m_author->text());
    s.setRestoreSession(m_session->isChecked());
    Updater::setAutomatic(m_updates->isChecked());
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
