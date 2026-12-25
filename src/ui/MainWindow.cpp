#include "ui/BatchDialog.h"
#include "ui/Recovery.h"
#include "ui/ReportDialog.h"
#include "ui/MainWindow.h"
#include "app/ShellIntegration.h"
#include "app/Shortcuts.h"
#include "app/Updater.h"
#include "app/ShownPath.h"
#include "app/Speech.h"

#include "core/Convert.h"
#include "core/RenderWorker.h"
#include "core/WordAddin.h"
#include "ui/PdfView.h"

#include "app/Icons.h"
#include "app/Settings.h"
#include "core/Ocr.h"
#include "core/Pdfium.h"
#include "core/Scanner.h"
#include "core/Signer.h"
#include "core/Tools.h"
#include "core/Translate.h"
#include "ui/Busy.h"
#include "ui/CompareWindow.h"
#include "ui/Dialogs.h"
#include "ui/FolderSearchDialog.h"
#include "ui/CommentsPanel.h"
#include "ui/DocumentTab.h"
#include "ui/HomePage.h"
#include "ui/PreferencesDialog.h"
#include "ui/ShortcutsDialog.h"
#include "ui/WhatsNew.h"
#include "ui/WriterWindow.h"
#include "ui/WritingPage.h"

#include <QActionGroup>
#include <QHash>
#include <cstdio>
#include <QApplication>
#include <QKeyEvent>
#include <QGridLayout>
#include <cmath>
#include <QSlider>
#include <QDateTime>
#include <QtConcurrent>
#include <QProgressDialog>
#include <QTemporaryDir>
#include <QFutureWatcher>
#include <QEventLoop>
#include <QClipboard>
#include <QCloseEvent>
#include <QColorDialog>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QSaveFile>
#include <QShortcut>
#include <QSpinBox>
#include <QStandardPaths>
#include <QRadioButton>
#include <QStatusBar>
#include <QTabBar>
#include <QTimer>
#include <QTabWidget>
#include <QToolBar>
#include <QToolButton>
#include <QUrl>
#include <QVBoxLayout>

namespace yeria {

namespace {
// With a Hebrew (or Russian) keyboard, Ctrl+Z arrives as Ctrl+"ז": the shortcuts of the window and of
// the widgets would not answer. The key is taken by its place on the keyboard, as in Word.
class LatinShortcuts : public QObject {
public:
    using QObject::QObject;

protected:
    bool eventFilter(QObject* o, QEvent* e) override {
        if (e->type() != QEvent::KeyPress) return QObject::eventFilter(o, e);
        auto* k = static_cast<QKeyEvent*>(e);
        if (qEnvironmentVariableIsSet("YERIA_DEBUG_KEYS")) {
            QFile log(QDir::temp().filePath(QStringLiteral("yeria-keys.txt")));
            if (log.open(QIODevice::Append))
                log.write(QStringLiteral("press key=%1 vk=%2 mods=%3 obj=%4\n").arg(k->key(), 0, 16).arg(k->nativeVirtualKey(), 0, 16).arg(int(k->modifiers()), 0, 16).arg(o->metaObject()->className()).toUtf8());
        }
        const Qt::KeyboardModifiers mods = k->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier | Qt::MetaModifier);
        if (!(mods & (Qt::ControlModifier | Qt::AltModifier)) || m_busy) return false;
        // once per key, where it enters the window: a key press with Ctrl that gets this far was not
        // taken by any shortcut (with a Hebrew keyboard Qt matches none, even when the key reads "Z")
        if (!o->isWindowType()) return false;
        const int key = k->key();
        if (key >= Qt::Key_Escape && key != Qt::Key_unknown) return false;  // keys that are the same in every language
        const quint32 vk = k->nativeVirtualKey();
        const int latin = Shortcuts::latinKey(k);
        if (!latin) return false;
        m_busy = true;
        // the widget with the focus first (a text field's own Ctrl+Z, the paragraph editor's Ctrl+B)
        QWidget* focus = QApplication::focusWidget();
        bool done = false;
        if (focus) {
            QKeyEvent over(QEvent::ShortcutOverride, latin, k->modifiers(), k->nativeScanCode(), vk, k->nativeModifiers(), QString());
            over.ignore();
            QApplication::sendEvent(focus, &over);
            if (over.isAccepted()) {
                QKeyEvent press(QEvent::KeyPress, latin, k->modifiers(), k->nativeScanCode(), vk, k->nativeModifiers(), QString());
                QApplication::sendEvent(focus, &press);
                done = true;
            }
        }
        // then the window's commands
        if (!done) {
            const QKeySequence seq(QKeyCombination(mods, Qt::Key(latin)));
            QWidget* win = QApplication::activeWindow();
            QList<QAction*> acts;
            if (win) acts = win->findChildren<QAction*>() + win->actions();
            // (a document that is written has keys of its own, and they are not those of the document in the next tab)
            auto here = [focus](const QAction* a) {
                if (a->shortcutContext() != Qt::WidgetWithChildrenShortcut) return true;
                const auto* of = qobject_cast<QWidget*>(a->parent());
                return of && focus && (of == focus || of->isAncestorOf(focus));
            };
            std::stable_partition(acts.begin(), acts.end(), [](const QAction* a) { return a->shortcutContext() == Qt::WidgetWithChildrenShortcut; });
            for (QAction* a : acts)
                if (a->isEnabled() && a->shortcuts().contains(seq) && here(a)) {
                    a->trigger();
                    done = true;
                    break;
                }
        }
        m_busy = false;
        return done;
    }

private:
    bool m_busy = false;
};
}  // namespace

MainWindow::MainWindow() {
    qApp->installEventFilter(new LatinShortcuts(this));
    setWindowTitle(QStringLiteral("Yeria"));
    setWindowIcon(Icons::appIcon());
    setAcceptDrops(true);
    setUnifiedTitleAndToolBarOnMac(true);

    m_tabs = new QTabWidget(this);
    m_tabs->setAccessibleName(tr("Open documents"));
    m_tabs->setDocumentMode(true);
    m_tabs->setTabsClosable(true);
    m_tabs->setMovable(true);
    m_tabs->setElideMode(Qt::ElideMiddle);
    connect(m_tabs, &QTabWidget::tabCloseRequested, this, &MainWindow::closeTab);
    connect(m_tabs, &QTabWidget::currentChanged, this, &MainWindow::onTabChanged);
    createWelcome();
    {
        const QSignalBlocker quiet(m_tabs);  // (the buttons are not there yet)
        m_tabs->addTab(m_welcome, Icons::get("layout-grid"), tr("Home"));
    }
    m_tabs->setTabToolTip(0, tr("Everything that Yeria can do: open, write, convert, combine..."));
    m_tabs->setTabBarAutoHide(true);  // (alone it needs no tab)
    connect(m_tabs->tabBar(), &QTabBar::tabMoved, this, &MainWindow::keepHomeFirst);
    keepHomeFirst();
    setCentralWidget(m_tabs);

    createActions();
    createToolBar();
    createMenus();
    if (qEnvironmentVariableIsSet("YERIA_CHECK_SHORTCUTS")) {  // developer check: ambiguous shortcuts never fire
        QHash<QString, QStringList> seen;
        for (QAction* a : findChildren<QAction*>())
            for (const QKeySequence& k : a->shortcuts())
                seen[k.toString(QKeySequence::PortableText)] << a->text();
        int dup = 0;
        for (auto it = seen.cbegin(); it != seen.cend(); ++it)
            if (it.value().size() > 1) {
                fprintf(stderr, "ambiguous shortcut %s: %s\n", qPrintable(it.key()), qPrintable(it.value().join(" | ")));
                ++dup;
            }
        fprintf(stderr, "shortcut check: %d ambiguous\n", dup);
        fflush(stderr);
    }
    Shortcuts::instance().load();  // the person's own keys

    m_pageLabel = new QLabel(this);
    m_zoomLabel = new QLabel(this);
    statusBar()->addPermanentWidget(m_pageLabel);
    // zoom: large buttons and a slider, easy to hit (also with a shaky hand)
    m_zoomOutBtn = new QToolButton(this);
    m_zoomInBtn = new QToolButton(this);
    m_zoomOutBtn->setText(QStringLiteral("\u2212"));
    m_zoomInBtn->setText(QStringLiteral("+"));
    m_zoomOutBtn->setAccessibleName(tr("Zoom out"));
    m_zoomInBtn->setAccessibleName(tr("Zoom in"));
    auto zoomTips = [this] {
        const auto tip = [](const QString& what, const char* id) {
            const QString keys = Shortcuts::instance().shownFor(QLatin1String(id));
            return keys.isEmpty() ? what : QStringLiteral("%1 (%2)").arg(what, keys);
        };
        m_zoomOutBtn->setToolTip(tip(tr("Zoom out"), "view.zoomOut"));
        m_zoomInBtn->setToolTip(tip(tr("Zoom in"), "view.zoomIn"));
    };
    zoomTips();
    Shortcuts::instance().onChanged = zoomTips;
    for (QToolButton* b : {m_zoomOutBtn, m_zoomInBtn}) {
        QFont f = b->font();
        f.setBold(true);
        f.setPointSizeF(f.pointSizeF() * 1.3);
        b->setFont(f);
        b->setMinimumSize(30, 24);
        b->setAutoRaise(true);
    }
    m_zoomSlider = new QSlider(Qt::Horizontal, this);
    m_zoomSlider->setRange(0, 1000);
    m_zoomSlider->setFixedWidth(160);
    m_zoomSlider->setAccessibleName(tr("Zoom"));
    m_zoomSlider->setToolTip(tr("Zoom (Ctrl+mouse wheel)"));
    statusBar()->addPermanentWidget(m_zoomOutBtn);
    statusBar()->addPermanentWidget(m_zoomSlider);
    statusBar()->addPermanentWidget(m_zoomInBtn);
    statusBar()->addPermanentWidget(m_zoomLabel);
    m_zoomLabel->setMinimumWidth(m_zoomLabel->fontMetrics().horizontalAdvance(QStringLiteral("8888%")));
    connect(m_zoomOutBtn, &QToolButton::clicked, this, [this] {
        if (DocumentTab* t = currentTab()) t->view()->zoomOut();
    });
    connect(m_zoomInBtn, &QToolButton::clicked, this, [this] {
        if (DocumentTab* t = currentTab()) t->view()->zoomIn();
    });
    // the slider is logarithmic: 10% .. 800%
    connect(m_zoomSlider, &QSlider::valueChanged, this, [this](int v) {
        if (DocumentTab* t = currentTab()) t->view()->setZoom(0.1 * std::pow(80.0, v / 1000.0));
    });

    if (!restoreGeometry(Settings::instance().windowGeometry())) resize(1200, 820);
    restoreState(Settings::instance().windowState());
    updateActions();
    if (Settings::instance().restoreSession()) {
        QStringList files;
        for (const QString& f : Settings::instance().sessionFiles())
            if (QFileInfo::exists(f)) files << f;
        if (!files.isEmpty()) QMetaObject::invokeMethod(this, [this, files] { openFiles(files); }, Qt::QueuedConnection);
    }
    // documents left by a Yeria that closed unexpectedly (once the window is on the screen)
    QTimer::singleShot(400, this, [this] {
        Recovery::instance().offer(this);
        for (WriterWindow* w : WriterWindow::bringBack(this)) addWriter(w);
        // the first time after installing: how Yeria should look (not in a test without a screen)
        auto& raw = Settings::instance().raw();
        const bool oldUser = raw.value("ui/themeChosen", false).toBool();
        const bool quiet = qEnvironmentVariableIsSet("YERIA_UISCRIPT") && !qEnvironmentVariableIsSet("YERIA_TEST_FIRSTRUN");
        if (!oldUser && !quiet) {
            raw.setValue("ui/themeChosen", true);
            ThemeDialog d(this, true);
            if (d.exec() == QDialog::Accepted) Settings::instance().setTheme(d.chosen());
        }
        if (!quiet) WhatsNewDialog::showOnce(this, oldUser);  // after installing, and after every update
        askToBeDefault();
    });
    // a newer version: a button appears at the top (nothing opens by itself)
    m_updater = new Updater(this);
    connect(m_updater, &Updater::finished, this, [this] { refreshUpdateButton(); });
    refreshUpdateButton();
    if (!qEnvironmentVariableIsSet("YERIA_UISCRIPT") || qEnvironmentVariableIsSet("YERIA_UPDATE_URL"))
        QTimer::singleShot(4000, m_updater, &Updater::checkIfDue);
}

WriterWindow* MainWindow::currentWriter() const { return qobject_cast<WriterWindow*>(m_tabs->currentWidget()); }

// the home page stays the first, and has nothing to close it with
void MainWindow::keepHomeFirst() {
    const int at = m_tabs->indexOf(m_welcome);
    if (at > 0) m_tabs->tabBar()->moveTab(at, 0);
    for (auto side : {QTabBar::LeftSide, QTabBar::RightSide})
        if (QWidget* b = m_tabs->tabBar()->tabButton(0, side)) b->hide(), m_tabs->tabBar()->setTabButton(0, side, nullptr);
}

DocumentTab* MainWindow::currentTab() const { return qobject_cast<DocumentTab*>(m_tabs->currentWidget()); }

QAction* MainWindow::act(const QString& icon, const QString& text, const QKeySequence& key, const QString& tip) {
    auto* a = new QAction(icon.isEmpty() ? QIcon() : Icons::get(icon), text, this);
    if (!key.isEmpty()) a->setShortcut(key);
    if (!tip.isEmpty()) a->setStatusTip(tip);
    a->setToolTip(key.isEmpty() ? text : QStringLiteral("%1 (%2)").arg(text, key.toString(QKeySequence::NativeText)));
    a->setProperty("autoTip", a->toolTip());  // (see Shortcuts: the keys in it may change)
    return a;
}

// Toolbar twins of menu commands: show the shortcut in the tooltip but do not own it.
// Two actions with the same shortcut make Qt treat it as ambiguous and fire neither.
static QAction* hintOnly(QAction* a, const char* command) {
    a->setShortcut(QKeySequence());
    Shortcuts::instance().addTwin(QLatin1String(command), a);
    return a;
}

template <typename F>
void MainWindow::onTab(QAction* a, F&& fn) {
    m_docActions << a;
    connect(a, &QAction::triggered, this, [this, fn = std::forward<F>(fn)] {
        if (DocumentTab* t = currentTab()) fn(t);
    });
}

QAction* MainWindow::toolAction(PdfView::Tool t, const QString& icon, const QString& text, const QKeySequence& key) {
    QAction* a = act(icon, text, key);
    a->setCheckable(true);
    a->setActionGroup(m_toolGroup);
    m_toolActions[int(t)] = a;
    onTab(a, [this, t](DocumentTab* tab) {
        // words that are selected already are marked at once (as in Acrobat), and the arrow stays in the hand
        if (tab->view()->applyToSelection(t)) updateActions();
        else tab->view()->setTool(t);
    });
    return a;
}

// ------------------------------------------------------------------ actions / menus
void MainWindow::createActions() {
    m_toolGroup = new QActionGroup(this);
    m_toolGroup->setExclusive(true);
    toolAction(PdfView::Tool::Hand, "hand-stop", tr("Hand"), QKeySequence(Qt::Key_H));
    toolAction(PdfView::Tool::Select, "cursor-text", tr("Select text"), QKeySequence(Qt::Key_V));
    toolAction(PdfView::Tool::Highlight, "highlight", tr("Highlight"), QKeySequence(Qt::SHIFT | Qt::CTRL | Qt::Key_H));
    toolAction(PdfView::Tool::Underline, "underline", tr("Underline"));
    toolAction(PdfView::Tool::Strikeout, "proof-delete", tr("Delete (strike out)"))->setIconText(tr("Delete"));
    toolAction(PdfView::Tool::ReplaceText, "proof-replace", tr("Replace text"))
        ->setToolTip(tr("Replace text: select the wrong words, and write the right ones beside the page"));
    toolAction(PdfView::Tool::InsertText, "proof-insert", tr("Insert text"))
        ->setToolTip(tr("Insert text: click between two letters, and write what is missing"));
    toolAction(PdfView::Tool::CommentText, "proof-comment", tr("Comment on text"))
        ->setToolTip(tr("Comment on text: select words, and write what to do with them (bold, larger, move ...)"));
    m_toolActions[int(PdfView::Tool::ReplaceText)]->setIconText(tr("Replace"));
    m_toolActions[int(PdfView::Tool::InsertText)]->setIconText(tr("Insert"));
    m_toolActions[int(PdfView::Tool::CommentText)]->setIconText(tr("Comment"));
    toolAction(PdfView::Tool::Note, "note", tr("Note"), QKeySequence(Qt::SHIFT | Qt::CTRL | Qt::Key_N));
    toolAction(PdfView::Tool::TextBox, "typography", tr("Add text"), QKeySequence(Qt::SHIFT | Qt::CTRL | Qt::Key_T));
    toolAction(PdfView::Tool::Ink, "pencil", tr("Draw"), QKeySequence(Qt::SHIFT | Qt::CTRL | Qt::Key_D));
    toolAction(PdfView::Tool::Rect, "square", tr("Rectangle"));
    toolAction(PdfView::Tool::Ellipse, "circle", tr("Ellipse"));
    toolAction(PdfView::Tool::Line, "line", tr("Line"));
    toolAction(PdfView::Tool::Arrow, "arrow-narrow-right", tr("Arrow"));
    toolAction(PdfView::Tool::Image, "photo", tr("Add image"));
    toolAction(PdfView::Tool::Signature, "certificate", tr("Sign with a digital ID"));
    toolAction(PdfView::Tool::Redact, "redact", tr("Black out for good (redaction)"))
        ->setToolTip(tr("Black out for good: mark what must not be seen; after \"Apply\" it is blacked out and removed from the file"));
    toolAction(PdfView::Tool::Whiteout, "eraser", tr("Eraser (white-out)"))
        ->setToolTip(tr("Eraser: drag over what to hide; it is covered with white, like correction fluid. Can be moved or deleted."));
    toolAction(PdfView::Tool::EditObjects, "pointer", tr("Edit objects (move/delete)"));
    toolAction(PdfView::Tool::EditText, "file-pencil", tr("Edit text"), QKeySequence(Qt::SHIFT | Qt::CTRL | Qt::Key_E))
        ->setToolTip(tr("Edit text: click a line of text on the page and type"));
    toolAction(PdfView::Tool::Crop, "crop", tr("Crop"));
    toolAction(PdfView::Tool::Snapshot, "scan", tr("Snapshot"));
    toolAction(PdfView::Tool::FormField, "forms", tr("Add form field"))
        ->setToolTip(tr("Add form field: draw a box on the page. Click a field to delete it."));
    m_toolActions[int(PdfView::Tool::Select)]->setChecked(true);
    // the everyday signature: drawn once, kept, placed with a click (no digital ID needed)
    m_mySignatureAct = act("signature", tr("My signature..."), QKeySequence(Qt::SHIFT | Qt::CTRL | Qt::Key_G));
    m_mySignatureAct->setToolTip(tr("My signature: place your handwritten signature on the page"));
    onTab(m_mySignatureAct, [](DocumentTab* t) { t->placeMySignature(); });
    m_stampAct = act("stamp", tr("Stamp..."));
    m_stampAct->setToolTip(tr("Stamp: Received, Approved, True copy... with the date"));
    onTab(m_stampAct, [](DocumentTab* t) { t->placeStamp(); });
}

void MainWindow::createToolBar() {
    auto* tb = addToolBar(tr("Main"));
    m_mainToolbar = tb;
    tb->setObjectName("mainToolbar");
    tb->setMovable(false);
    tb->setIconSize(QSize(26, 26));  // (bigger than the usual 20: easy to see and to hit)
    tb->setToolButtonStyle(Qt::ToolButtonIconOnly);

    QAction* open = hintOnly(act("folder-open", tr("Open..."), QKeySequence::Open), "file.open");
    connect(open, &QAction::triggered, this, &MainWindow::openDialog);
    tb->addAction(open);
    m_save = act("device-floppy", tr("Save"), QKeySequence::Save);
    onTab(m_save, [](DocumentTab* t) { t->save(); });
    tb->addAction(m_save);
    QAction* print = hintOnly(act("printer", tr("Print..."), QKeySequence::Print), "file.print");
    onTab(print, [](DocumentTab* t) { t->print(); });
    tb->addAction(print);
    tb->addSeparator();
    m_undo = act("arrow-back-up", tr("Undo"), QKeySequence::Undo);
    onTab(m_undo, [](DocumentTab* t) { t->doc()->undo(); });
    m_redo = act("arrow-forward-up", tr("Redo"), QKeySequence::Redo);
    onTab(m_redo, [](DocumentTab* t) { t->doc()->redo(); });
    tb->addAction(m_undo);
    tb->addAction(m_redo);
    tb->addSeparator();
    tb->addAction(m_toolActions[int(PdfView::Tool::Hand)]);
    tb->addAction(m_toolActions[int(PdfView::Tool::Select)]);
    tb->addAction(m_toolActions[int(PdfView::Tool::EditText)]);
    tb->addSeparator();

    QAction* zoomOut = hintOnly(act("zoom-out", tr("Zoom out"), QKeySequence::ZoomOut), "view.zoomOut");
    onTab(zoomOut, [](DocumentTab* t) { t->view()->zoomOut(); });
    QAction* zoomIn = hintOnly(act("zoom-in", tr("Zoom in"), QKeySequence::ZoomIn), "view.zoomIn");
    onTab(zoomIn, [](DocumentTab* t) { t->view()->zoomIn(); });
    tb->addAction(zoomOut);
    m_zoomCombo = new QComboBox(this);
    m_zoomCombo->setEditable(true);
    m_zoomCombo->setAccessibleName(tr("Zoom"));  // screen readers say what the box is for
    m_zoomCombo->setToolTip(tr("Zoom"));
    if (m_zoomCombo->lineEdit()) m_zoomCombo->lineEdit()->setAccessibleName(tr("Zoom"));
    m_zoomCombo->setInsertPolicy(QComboBox::NoInsert);
    m_zoomCombo->setMinimumContentsLength(6);
    m_zoomCombo->addItem(tr("Fit width"), "fit-width");
    m_zoomCombo->addItem(tr("Fit page"), "fit-page");
    for (int z : {50, 75, 100, 125, 150, 200, 300, 400}) m_zoomCombo->addItem(QStringLiteral("%1%").arg(z), z);
    m_docActions << tb->addWidget(m_zoomCombo);
    auto applyZoom = [this] {
        DocumentTab* t = currentTab();
        if (!t) return;
        QVariant d = m_zoomCombo->currentData();
        QString text = m_zoomCombo->currentText();
        if (m_zoomCombo->currentIndex() >= 0 && m_zoomCombo->itemText(m_zoomCombo->currentIndex()) == text) {
            if (d.toString() == "fit-width") return t->view()->setZoomMode(PdfView::ZoomMode::FitWidth);
            if (d.toString() == "fit-page") return t->view()->setZoomMode(PdfView::ZoomMode::FitPage);
        }
        QString num = text;
        num.remove('%');
        bool ok;
        double v = num.trimmed().toDouble(&ok);
        if (ok && v > 0) t->view()->setZoom(v / 100.0);
        t->view()->setFocus();
    };
    connect(m_zoomCombo, &QComboBox::activated, this, applyZoom);
    connect(m_zoomCombo->lineEdit(), &QLineEdit::returnPressed, this, applyZoom);
    tb->addAction(zoomIn);
    tb->addSeparator();

    QAction* prev = act("chevron-up", tr("Previous page"), QKeySequence(Qt::CTRL | Qt::Key_PageUp));
    prev->setObjectName(QStringLiteral("view.previousPage"));
    onTab(prev, [](DocumentTab* t) { t->view()->prevPage(); });
    QAction* next = act("chevron-down", tr("Next page"), QKeySequence(Qt::CTRL | Qt::Key_PageDown));
    next->setObjectName(QStringLiteral("view.nextPage"));
    onTab(next, [](DocumentTab* t) { t->view()->nextPage(); });
    tb->addAction(prev);
    m_pageSpin = new QSpinBox(this);
    m_pageSpin->setRange(1, 1);
    m_pageSpin->setButtonSymbols(QAbstractSpinBox::NoButtons);
    m_pageSpin->setAlignment(Qt::AlignCenter);
    m_pageSpin->setMinimumWidth(50);
    m_pageSpin->setKeyboardTracking(false);
    m_pageSpin->setAccessibleName(tr("Page number"));
    m_pageSpin->setToolTip(tr("Page number: type a page and press Enter"));
    m_docActions << tb->addWidget(m_pageSpin);
    m_pageCountLabel = new QLabel(this);
    tb->addWidget(m_pageCountLabel);
    connect(m_pageSpin, &QSpinBox::valueChanged, this, [this](int v) {
        if (DocumentTab* t = currentTab())
            if (t->view()->currentPage() != v - 1) t->view()->goToPage(v - 1);
    });
    tb->addAction(next);
    tb->addSeparator();

    for (auto t : {PdfView::Tool::Highlight, PdfView::Tool::Note, PdfView::Tool::TextBox, PdfView::Tool::Ink})
        tb->addAction(m_toolActions[int(t)]);
    auto* shapes = new QToolButton(this);
    shapes->setPopupMode(QToolButton::MenuButtonPopup);
    shapes->setAccessibleName(tr("Shapes"));
    auto* shapesMenu = new QMenu(shapes);
    for (auto t : {PdfView::Tool::Rect, PdfView::Tool::Ellipse, PdfView::Tool::Line, PdfView::Tool::Arrow, PdfView::Tool::Underline,
                   PdfView::Tool::Strikeout})
        shapesMenu->addAction(m_toolActions[int(t)]);
    shapes->setMenu(shapesMenu);
    shapes->setDefaultAction(m_toolActions[int(PdfView::Tool::Rect)]);
    connect(shapesMenu, &QMenu::triggered, shapes, &QToolButton::setDefaultAction);
    tb->addWidget(shapes);
    tb->addAction(m_toolActions[int(PdfView::Tool::Image)]);

    m_colorBtn = new QToolButton(this);
    m_colorBtn->setIcon(Icons::colorSwatch(Settings::instance().annotationColor()));
    m_colorBtn->setToolTip(tr("Color"));
    m_colorBtn->setAccessibleName(tr("Color"));
    m_colorBtn->setPopupMode(QToolButton::InstantPopup);
    auto* colorMenu = new QMenu(m_colorBtn);
    const QList<QPair<QColor, QString>> colors = {{QColor(255, 220, 0), tr("Yellow")}, {QColor(120, 220, 90), tr("Green")},
                                                  {QColor(90, 180, 255), tr("Blue")},   {QColor(255, 120, 180), tr("Pink")},
                                                  {QColor(230, 30, 30), tr("Red")},     {QColor(0, 0, 0), tr("Black")}};
    for (const auto& [c, name] : colors) {
        QColor col = c;
        colorMenu->addAction(Icons::colorSwatch(c), name, this, [this, col] {
            Settings::instance().setAnnotationColor(col);
            m_colorBtn->setIcon(Icons::colorSwatch(col));
            if (DocumentTab* t = currentTab()) t->view()->setColor(col);
        });
    }
    colorMenu->addSeparator();
    colorMenu->addAction(tr("Other color..."), this, [this] {
        QColor c = QColorDialog::getColor(Settings::instance().annotationColor(), this);
        if (!c.isValid()) return;
        Settings::instance().setAnnotationColor(c);
        m_colorBtn->setIcon(Icons::colorSwatch(c));
        if (DocumentTab* t = currentTab()) t->view()->setColor(c);
    });
    colorMenu->addSeparator();
    for (double w : {1.0, 2.0, 3.0, 5.0, 8.0}) {
        colorMenu->addAction(tr("Line width %1 pt").arg(w), this, [this, w] {
            Settings::instance().setStrokeWidth(w);
            if (DocumentTab* t = currentTab()) t->view()->setStrokeWidth(w);
        });
    }
    m_colorBtn->setMenu(colorMenu);
    tb->addWidget(m_colorBtn);
    tb->addSeparator();
    tb->addAction(m_mySignatureAct);
    tb->addAction(m_stampAct);
    tb->addAction(m_toolActions[int(PdfView::Tool::Whiteout)]);
    tb->addAction(m_toolActions[int(PdfView::Tool::Redact)]);
    QAction* find = hintOnly(act("search", tr("Find"), QKeySequence::Find), "edit.find");
    onTab(find, [](DocumentTab* t) { t->showSearch(); });
    tb->addAction(find);

    // ---- proof-reading: a bar of its own under this one
    m_proofAct = act("proofread", tr("Proof-reading"), QKeySequence(Qt::Key_F7));
    m_proofAct->setCheckable(true);
    m_proofAct->setToolTip(tr("Proof-reading: corrections that a typesetter can carry out - replace, insert, delete, comment"));
    connect(m_proofAct, &QAction::triggered, this, [this](bool on) {
        setProofing(on);
        if (DocumentTab* t = currentTab(); t && on) t->showSidebarPage(2);
    });
    if (QAction* note = m_toolActions[int(PdfView::Tool::Note)]) tb->insertAction(note, m_proofAct);
    addToolBarBreak();
    m_proofBar = addToolBar(tr("Proof-reading"));
    m_proofBar->setObjectName("proofToolbar");
    m_proofBar->setMovable(false);
    m_proofBar->setIconSize(QSize(24, 24));
    m_proofBar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    m_proofBar->toggleViewAction()->setVisible(false);  // (it is turned on and off with its button)
    for (auto t : {PdfView::Tool::Select, PdfView::Tool::ReplaceText, PdfView::Tool::InsertText, PdfView::Tool::Strikeout, PdfView::Tool::CommentText,
                   PdfView::Tool::Underline, PdfView::Tool::Highlight, PdfView::Tool::Note})
        m_proofBar->addAction(m_toolActions[int(t)]);
    m_proofBar->addSeparator();
    QAction* prevComment = act("chevron-up", tr("Previous comment"), QKeySequence(Qt::SHIFT | Qt::Key_F9));
    prevComment->setObjectName(QStringLiteral("comment.previous"));
    onTab(prevComment, [](DocumentTab* t) { t->comments()->step(-1); });
    QAction* nextComment = act("chevron-down", tr("Next comment"), QKeySequence(Qt::Key_F9));
    nextComment->setObjectName(QStringLiteral("comment.next"));
    onTab(nextComment, [](DocumentTab* t) { t->comments()->step(1); });
    m_proofBar->addActions({prevComment, nextComment});
    for (QAction* a : {prevComment, nextComment, m_toolActions[int(PdfView::Tool::Select)]})
        if (auto* b = qobject_cast<QToolButton*>(m_proofBar->widgetForAction(a))) b->setToolButtonStyle(Qt::ToolButtonIconOnly);
    m_proofAct->setChecked(Settings::instance().raw().value(QStringLiteral("proof/on"), false).toBool());

    // ---- with words, so they are noticed: Yeria can be added to Word; there is a newer version
    m_addWordAct = act("file-word", tr("Add to Word"));
    m_addWordAct->setObjectName(QStringLiteral("toolbar.addToWord"));
    m_addWordAct->setToolTip(tr("Add a \"Yeria\" tab to Word: open the document as a PDF, sign it, or save it"));
    connect(m_addWordAct, &QAction::triggered, this, &MainWindow::offerWordAddin);
    m_updateAct = act("download", tr("Update"));
    m_updateAct->setObjectName(QStringLiteral("toolbar.update"));
    connect(m_updateAct, &QAction::triggered, this, [this] {
        const Updater::Release r = Updater::known();
        if (r.isValid()) showUpdate(this, r);
        refreshUpdateButton();
    });
    // (after Open, Save and Print: at the end of a full bar they would hide behind its arrow)
    QAction* before = tb->actions().value(tb->actions().indexOf(print) + 1);
    tb->insertAction(before, m_addWordAct);
    tb->insertAction(before, m_updateAct);
    for (QAction* a : {m_updateAct, m_addWordAct})
        if (auto* b = qobject_cast<QToolButton*>(tb->widgetForAction(a))) {
            b->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
            if (a != m_updateAct) continue;
            // the one coloured button of the bar; white on this green is easy to read in every theme
            a->setIcon(Icons::colored(QStringLiteral("download"), Qt::white));
            b->setStyleSheet(QStringLiteral("QToolButton { background: #1d7a46; color: white; font-weight: bold; border: none; border-radius: 5px; padding: 4px 8px; }"
                                            "QToolButton:hover { background: #23925a; } QToolButton:focus { border: 2px solid white; }"));
        }
    m_updateAct->setVisible(false);
    refreshAddWordButton();
}

void MainWindow::setProofing(bool on) {
    Settings::instance().raw().setValue(QStringLiteral("proof/on"), on);
    m_proofAct->setChecked(on);
    for (int i = 0; i < m_tabs->count(); ++i)
        if (auto* t = qobject_cast<DocumentTab*>(m_tabs->widget(i))) t->view()->setProofing(on);
    updateActions();
    if (on) statusBar()->showMessage(tr("Select words and type the right ones; Delete strikes them out. Click between letters and type to add words."), 12000);
}

// Shown while Word is on this computer without Yeria's tab in it, and the person did not hide it.
void MainWindow::refreshAddWordButton() {
    const bool test = qEnvironmentVariableIsSet("YERIA_TEST_NO_ADDIN");  // (a test on a computer that has it)
    m_addWordAct->setVisible(!Settings::instance().raw().value("ui/hideAddToWord", false).toBool() &&
                             (test || (wordaddin::wordBitness() != 0 && !wordaddin::isInstalled())));
}

void MainWindow::refreshUpdateButton() {
    const Updater::Release r = Updater::known();
    m_updateAct->setVisible(r.isValid());
    m_updateAct->setText(tr("Update to %1").arg(r.version));
    m_updateAct->setToolTip(tr("A new version of Yeria is out: what is new in it, and the download"));
}

void MainWindow::checkForUpdates() {
    connect(m_updater, &Updater::finished, this, [this](Updater::Outcome o) {
        QApplication::restoreOverrideCursor();
        const QString title = tr("Check for updates");
        switch (o) {
        case Updater::Outcome::Newer: {
            Settings::instance().raw().remove("update/skipped");  // (asked for: also one that was skipped)
            refreshUpdateButton();
            const Updater::Release r = Updater::known();
            if (r.isValid()) showUpdate(this, r);
            refreshUpdateButton();
            break;
        }
        case Updater::Outcome::UpToDate:
            QMessageBox::information(this, title, tr("You have the latest version (%1).").arg(QStringLiteral(YERIA_VERSION)));
            break;
        case Updater::Outcome::NonePublished:
            QMessageBox::information(this, title, tr("No version was published for download yet. You have version %1.").arg(QStringLiteral(YERIA_VERSION)));
            break;
        case Updater::Outcome::Failed:
            QMessageBox::warning(this, title, tr("Could not ask whether there is a new version. Check the internet connection and try again."));
            break;
        }
    }, Qt::SingleShotConnection);
    QApplication::setOverrideCursor(Qt::BusyCursor);
    m_updater->check();
}

void MainWindow::editShortcuts() {
    ShortcutsDialog d(this);
    d.exec();
}

void MainWindow::createMenus() {
    // ---- File
    QMenu* file = menuBar()->addMenu(tr("&File"));
    QAction* open = act("folder-open", tr("&Open..."), QKeySequence::Open);
    connect(open, &QAction::triggered, this, &MainWindow::openDialog);
    file->addAction(open);
    m_recentMenu = file->addMenu(Icons::get("files"), tr("Open &recent"));
    connect(m_recentMenu, &QMenu::aboutToShow, this, &MainWindow::updateRecentMenu);
    QMenu* create = file->addMenu(Icons::get("file-plus"), tr("&Create"));
    QAction* blank = act("file", tr("Blank document"), QKeySequence::New);
    connect(blank, &QAction::triggered, this, &MainWindow::newBlank);
    QAction* write = act("pencil", tr("&Write a new document..."), QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_N), tr("Headings, tables, pictures, formulas and fields, written on the page itself"));
    connect(write, &QAction::triggered, this, &MainWindow::writeNew);
    create->addAction(write);
    create->addAction(blank);
    QAction* fromImg = act("photo", tr("PDF from images..."));
    connect(fromImg, &QAction::triggered, this, &MainWindow::createFromImages);
    create->addAction(fromImg);
    QAction* fromScanner = act("scan", tr("PDF from &scanner..."));
    connect(fromScanner, &QAction::triggered, this, &MainWindow::scanToPdf);
    create->addAction(fromScanner);
    QAction* fromClip = act("clipboard-text", tr("PDF from clipboard"));
    connect(fromClip, &QAction::triggered, this, &MainWindow::createFromClipboard);
    create->addAction(fromClip);
    QAction* combine = act("files", tr("Combine files..."));
    connect(combine, &QAction::triggered, this, &MainWindow::combineFiles);
    create->addAction(combine);
    QAction* goOn = act({}, tr("Go on writing this document..."));
    goOn->setToolTip(tr("Open the text of a document that was written in Yeria; of another PDF, a copy of its words"));
    onTab(goOn, [this](DocumentTab*) { continueWriting(); });
    file->addAction(goOn);
    file->addSeparator();
    file->addAction(m_save);
    QAction* saveAs = act("device-floppy", tr("Save &as..."), QKeySequence::SaveAs);
    onTab(saveAs, [](DocumentTab* t) { t->saveAs(); });
    file->addAction(saveAs);
    QAction* saveCopy = act({}, tr("Save a copy..."));
    onTab(saveCopy, [](DocumentTab* t) { t->saveCopy(); });
    file->addAction(saveCopy);
    QAction* saveArchive = act("archive", tr("Save as PDF/&A (archive)..."));
    saveArchive->setToolTip(tr("A copy for long-term keeping: fonts and colours inside the file, nothing that runs"));
    onTab(saveArchive, [](DocumentTab* t) { t->saveAsPdfA(); });
    file->addAction(saveArchive);
    QAction* reload = act("refresh", tr("Reload from disk"));
    onTab(reload, [](DocumentTab* t) { t->reloadFromDisk(); });
    file->addAction(reload);
    QMenu* exportMenu = file->addMenu(Icons::get("file-export"), tr("&Export"));
    QAction* exImg = act("photo-down", tr("Pages as images..."));
    onTab(exImg, [](DocumentTab* t) { t->exportImages(); });
    QAction* exTxt = act("file-text", tr("Text..."));
    onTab(exTxt, [](DocumentTab* t) { t->exportText(); });
    QAction* exHtml = act("world", tr("HTML..."));
    onTab(exHtml, [](DocumentTab* t) { t->exportHtml(); });
    QAction* exImages = act("photo", tr("Extract all images..."));
    onTab(exImages, [](DocumentTab* t) { t->extractImagesAction(); });
    exportMenu->addActions({exImg, exTxt, exHtml, exImages});
    file->addSeparator();
    QAction* print = act("printer", tr("&Print..."), QKeySequence::Print);
    onTab(print, [](DocumentTab* t) { t->print(); });
    file->addAction(print);
    QAction* sendCheck = act("circle-check", tr("Check &before sending..."));
    sendCheck->setToolTip(tr("Words under a black box, comments, empty fields, your name: what should not leave the office"));
    onTab(sendCheck, [](DocumentTab* t) { t->checkBeforeSending(); });
    file->addAction(sendCheck);
    QAction* mail = act("mail", tr("Send by e-&mail..."));
    mail->setToolTip(tr("A new e-mail message with this document attached"));
    onTab(mail, [](DocumentTab* t) { t->sendByMail(); });
    file->addAction(mail);
    QAction* props = act("file-info", tr("P&roperties..."), QKeySequence(Qt::CTRL | Qt::Key_D));
    onTab(props, [](DocumentTab* t) { t->properties(); });
    file->addAction(props);
    file->addSeparator();
    QAction* closeAct = act("x", tr("&Close"), QKeySequence(Qt::CTRL | Qt::Key_W));
    connect(closeAct, &QAction::triggered, this, [this] {
        if (m_tabs->currentIndex() > 0) closeTab(m_tabs->currentIndex());
    });
    m_closeAct = closeAct;
    auto* alsoClose = new QShortcut(QKeySequence(Qt::CTRL | Qt::Key_F4), this);  // (Windows' own keys for it)
    connect(alsoClose, &QShortcut::activated, closeAct, &QAction::trigger);
    file->addAction(closeAct);
    QAction* quit = act({}, tr("E&xit"), QKeySequence(Qt::CTRL | Qt::Key_Q));
    connect(quit, &QAction::triggered, this, &QWidget::close);
    file->addAction(quit);

    // ---- Edit
    QMenu* edit = menuBar()->addMenu(tr("&Edit"));
    edit->addAction(m_undo);
    edit->addAction(m_redo);
    edit->addSeparator();
    QAction* copy = act("copy", tr("&Copy"), QKeySequence::Copy);
    onTab(copy, [](DocumentTab* t) { t->view()->copySelection(); });
    copy->setShortcutContext(Qt::WidgetShortcut);  // the view handles Ctrl+C itself
    edit->addAction(copy);
    QAction* selAll = act({}, tr("Select all on page"), QKeySequence::SelectAll);
    onTab(selAll, [](DocumentTab* t) { t->view()->selectAllOnPage(); });
    edit->addAction(selAll);
    QAction* del = act("trash", tr("Delete selected"), QKeySequence());
    onTab(del, [](DocumentTab* t) { t->view()->deleteSelected(); });
    edit->addAction(del);
    edit->addSeparator();
    QAction* find = act("search", tr("&Find..."), QKeySequence::Find);
    onTab(find, [](DocumentTab* t) { t->showSearch(); });
    QAction* findNext = act({}, tr("Find next"), QKeySequence::FindNext);
    onTab(findNext, [](DocumentTab* t) { t->findNext(); });
    QAction* findPrev = act({}, tr("Find previous"), QKeySequence::FindPrevious);
    onTab(findPrev, [](DocumentTab* t) { t->findPrev(); });
    QAction* findFolder = act("folder-search", tr("Search in a &folder..."), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_F));
    findFolder->setToolTip(tr("Find words in all the documents of a folder, without opening them"));
    connect(findFolder, &QAction::triggered, this, &MainWindow::searchInFolder);
    QAction* replace = act("file-pencil", tr("Find and &replace..."), QKeySequence(Qt::CTRL | Qt::Key_H));
    replace->setToolTip(tr("Change a word, a name or a date everywhere in the document at once"));
    onTab(replace, [](DocumentTab* t) { t->findReplace(); });
    edit->addActions({find, findNext, findPrev, replace, findFolder});
    edit->addSeparator();
    QAction* bookmark = act("bookmark-plus", tr("Add &bookmark"), QKeySequence(Qt::CTRL | Qt::Key_B));
    bookmark->setToolTip(tr("A bookmark to this page, named after the selected text"));
    onTab(bookmark, [](DocumentTab* t) { t->addBookmark(); });
    edit->addAction(bookmark);
    edit->addSeparator();
    QAction* editObj = m_toolActions[int(PdfView::Tool::EditObjects)];
    edit->addAction(m_toolActions[int(PdfView::Tool::EditText)]);
    QAction* painter = act("brush", tr("Format &painter"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_C));
    painter->setToolTip(tr("Format painter: give text the look of other text, so the document looks the same throughout"));
    onTab(painter, [](DocumentTab* t) { t->view()->formatPainter(); });
    edit->addAction(painter);
    edit->addAction(editObj);
    edit->addAction(m_toolActions[int(PdfView::Tool::Snapshot)]);
    edit->addAction(m_toolActions[int(PdfView::Tool::Whiteout)]);
    edit->addSeparator();
    QAction* prefs = act("settings", tr("&Preferences..."), QKeySequence(Qt::CTRL | Qt::Key_Comma));
    connect(prefs, &QAction::triggered, this, &MainWindow::preferences);
    QAction* keysAct = act("keyboard", tr("&Keyboard shortcuts..."));
    keysAct->setToolTip(tr("Choose the keys of every command"));
    connect(keysAct, &QAction::triggered, this, &MainWindow::editShortcuts);
    edit->addAction(keysAct);
    edit->addAction(prefs);

    // ---- View
    QMenu* view = menuBar()->addMenu(tr("&View"));
    m_scaleMenu = view->addMenu(Icons::get("zoom-in"), tr("Display size (menus and buttons)"));
    {
        auto* group = new QActionGroup(m_scaleMenu);
        for (int pct : uiScaleSteps()) {
            QAction* a = m_scaleMenu->addAction(pct == 100 ? tr("%1% (normal)").arg(pct) : QStringLiteral("%1%").arg(pct));
            a->setCheckable(true);
            a->setData(pct);
            a->setChecked(pct == Settings::instance().uiScale());
            group->addAction(a);
            connect(a, &QAction::triggered, this, [this, pct] { setUiScale(pct); });
        }
    }
    view->addSeparator();
    QAction* zin = act("zoom-in", tr("Zoom in"), QKeySequence::ZoomIn);
    onTab(zin, [](DocumentTab* t) { t->view()->zoomIn(); });
    QAction* zout = act("zoom-out", tr("Zoom out"), QKeySequence::ZoomOut);
    onTab(zout, [](DocumentTab* t) { t->view()->zoomOut(); });
    QAction* actual = act({}, tr("Actual size"), QKeySequence(Qt::CTRL | Qt::Key_1));
    onTab(actual, [](DocumentTab* t) { t->view()->setZoom(1.0); });
    QAction* fitW = act("arrows-horizontal", tr("Fit width"), QKeySequence(Qt::CTRL | Qt::Key_2));
    onTab(fitW, [](DocumentTab* t) { t->view()->setZoomMode(PdfView::ZoomMode::FitWidth); });
    QAction* fitP = act("arrows-maximize", tr("Fit page"), QKeySequence(Qt::CTRL | Qt::Key_0));
    onTab(fitP, [](DocumentTab* t) { t->view()->setZoomMode(PdfView::ZoomMode::FitPage); });
    fitP->setToolTip(tr("Fit page: the whole page fills the window, and the wheel turns whole pages"));
    view->addActions({zin, zout, fitP, actual, fitW});
    view->addSeparator();
    auto* layoutGroup = new QActionGroup(this);
    m_continuous = act({}, tr("Continuous"), QKeySequence(Qt::CTRL | Qt::Key_3));
    m_continuous->setCheckable(true);
    m_continuous->setChecked(true);
    m_facing = act("columns", tr("Two pages (book)"), QKeySequence(Qt::CTRL | Qt::Key_4));
    m_facing->setCheckable(true);
    layoutGroup->addAction(m_continuous);
    layoutGroup->addAction(m_facing);
    using PageView = DocumentTab::PageView;
    onTab(m_continuous, [](DocumentTab* t) { t->setPageView(PageView::Continuous); });
    onTab(m_facing, [](DocumentTab* t) { t->setPageView(t->view()->coverAlone() ? PageView::BookWithCover : PageView::Book); });
    view->addActions({m_continuous, m_facing});
    QMenu* book = view->addMenu(Icons::get("book"), tr("Book: binding and cover"));
    auto* bindingGroup = new QActionGroup(this);
    m_bookRtl = act({}, tr("Hebrew book (bound on the right)"));
    m_bookLtr = act({}, tr("Foreign book (bound on the left)"));
    for (QAction* a : {m_bookRtl, m_bookLtr}) {
        a->setCheckable(true);
        bindingGroup->addAction(a);
    }
    m_bookRtl->setToolTip(tr("Two pages side by side, the first of them on the right"));
    m_bookLtr->setToolTip(tr("Two pages side by side, the first of them on the left"));
    onTab(m_bookRtl, [](DocumentTab* t) { t->setBookRtl(true); });
    onTab(m_bookLtr, [](DocumentTab* t) { t->setBookRtl(false); });
    m_cover = act({}, tr("First page alone (cover)"));
    m_cover->setCheckable(true);
    m_cover->setToolTip(tr("The first page is the cover: the pages after it stand in the pairs of the printed book"));
    onTab(m_cover, [this](DocumentTab* t) { t->setPageView(m_cover->isChecked() ? PageView::BookWithCover : PageView::Book); });
    book->addActions({m_bookRtl, m_bookLtr});
    book->addSeparator();
    book->addAction(m_cover);
    QAction* switchView = act({}, tr("Switch page view"), QKeySequence(Qt::Key_F8));
    switchView->setToolTip(tr("Switch page view: one page, two pages, two pages with a cover"));
    onTab(switchView, [](DocumentTab* t) {
        const PageView v = t->pageView();
        t->setPageView(v == PageView::Continuous ? PageView::Book : v == PageView::Book ? PageView::BookWithCover : PageView::Continuous);
    });
    view->addAction(switchView);
    view->addSeparator();
    m_sidebar = act("layout-sidebar", tr("Sidebar"), QKeySequence(Qt::Key_F4));
    m_sidebar->setCheckable(true);
    m_sidebar->setChecked(true);
    onTab(m_sidebar, [this](DocumentTab* t) { t->setSidebarVisible(m_sidebar->isChecked()); });
    view->addAction(m_sidebar);
    QAction* full = act("arrows-maximize", tr("Full screen"), QKeySequence::FullScreen);
    connect(full, &QAction::triggered, this, [this] { isFullScreen() ? showNormal() : showFullScreen(); });
    view->addAction(full);
    m_reading = act("book", tr("Reading view (large text)"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_R));
    m_reading->setCheckable(true);
    m_reading->setToolTip(tr("Reading view: the text in large letters that fit the window, without sideways scrolling"));
    onTab(m_reading, [this](DocumentTab* t) { t->setReadingView(m_reading->isChecked()); });
    view->addSeparator();
    view->addAction(m_reading);
    m_readAloud = act("volume", tr("Read aloud"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Space));
    m_readAloud->setCheckable(true);
    m_readAloud->setToolTip(tr("Read aloud: the selected text, or the document from this page on, in the voice of Windows"));
    onTab(m_readAloud, [](DocumentTab* t) { t->toggleReadAloud(); });
    view->addAction(m_readAloud);
    QMenu* speed = view->addMenu(tr("Reading speed"));
    {
        auto* group = new QActionGroup(speed);
        const int now = Settings::instance().raw().value("speech/rate", 0).toInt();
        for (auto [rate, name] : {std::pair<int, QString>{-4, tr("Slow")}, {0, tr("Normal")}, {3, tr("Fast")}}) {
            QAction* a = speed->addAction(name);
            a->setCheckable(true);
            a->setChecked(rate == now);
            group->addAction(a);
            connect(a, &QAction::triggered, this, [rate] {
                Settings::instance().raw().setValue("speech/rate", rate);
                Speech::instance().setRate(rate);
            });
        }
    }
    QMenu* colors = view->addMenu(Icons::get("droplet"), tr("Page colours"));
    {
        auto* group = new QActionGroup(colors);
        const int current = Settings::instance().raw().value("view/pageColors", 0).toInt();
        for (auto [mode, name] : {std::pair<int, QString>{kColorsNormal, tr("Normal")}, {kColorsDark, tr("Dark (light text on black)")},
                                  {kColorsSepia, tr("Warm (easier on the eyes)")}}) {
            QAction* a = colors->addAction(name);
            a->setCheckable(true);
            a->setChecked(mode == current);
            group->addAction(a);
            connect(a, &QAction::triggered, this, [this, mode] {
                Settings::instance().raw().setValue("view/pageColors", mode);
                for (int i = 0; i < m_tabs->count(); ++i)
                    if (auto* t = qobject_cast<DocumentTab*>(m_tabs->widget(i))) t->setPageColors(mode);
            });
        }
    }
    QAction* themeAct = view->addAction(Icons::get("palette"), tr("Theme..."));
    themeAct->setToolTip(tr("How Yeria looks: classic, office, notebook, wooden desk, colourful - light, dark or soft"));
    connect(themeAct, &QAction::triggered, this, [this] {
        ThemeDialog d(this);
        if (d.exec() == QDialog::Accepted) Settings::instance().setTheme(d.chosen());
    });

    // ---- Pages
    QMenu* pages = menuBar()->addMenu(tr("&Pages"));
    QAction* rr = act("rotate-clockwise", tr("Rotate right"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Plus));
    onTab(rr, [](DocumentTab* t) { t->rotateCurrent(1); });
    QAction* rl = act("rotate", tr("Rotate left"), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_Minus));
    onTab(rl, [](DocumentTab* t) { t->rotateCurrent(-1); });
    QAction* rot = act({}, tr("Rotate pages..."));
    onTab(rot, [](DocumentTab* t) { t->rotatePagesDialog(); });
    pages->addActions({rr, rl, rot});
    pages->addSeparator();
    QAction* ib = act("file-plus", tr("Insert blank page..."));
    onTab(ib, [](DocumentTab* t) { t->insertBlank(); });
    QAction* iff = act("file-import", tr("Insert from file..."));
    onTab(iff, [](DocumentTab* t) { t->insertFromFile(); });
    QAction* ex = act("file-export", tr("Extract pages..."));
    onTab(ex, [](DocumentTab* t) { t->extractPagesDialog(); });
    QAction* dl = act("trash", tr("Delete pages..."));
    onTab(dl, [](DocumentTab* t) { t->deletePagesDialog(); });
    QAction* sp = act("scissors", tr("Split document..."));
    onTab(sp, [](DocumentTab* t) { t->splitDialog(); });
    QAction* rev = act({}, tr("Reverse page order"));
    onTab(rev, [](DocumentTab* t) { t->reversePages(); });
    pages->addActions({ib, iff, ex, dl, sp, rev});
    pages->addSeparator();
    pages->addAction(m_toolActions[int(PdfView::Tool::Crop)]);
    QAction* nup = act("layout-grid", tr("Pages per sheet..."));
    onTab(nup, [](DocumentTab* t) { t->nUp(); });
    pages->addAction(nup);
    QAction* booklet = act("book", tr("Booklet (to fold)..."));
    booklet->setToolTip(tr("Two pages on each side of a sheet, in order for folding into a booklet"));
    onTab(booklet, [](DocumentTab* t) { t->makeBooklet(); });
    pages->addAction(booklet);
    pages->addSeparator();
    QAction* hf = act("list-numbers", tr("Header, footer and page numbers..."));
    onTab(hf, [](DocumentTab* t) { t->headerFooterOnPage(); });
    QAction* bates = act({}, tr("Bates numbering..."));
    onTab(bates, [](DocumentTab* t) { t->batesNumbering(); });
    QAction* wm = act("droplet", tr("Watermark..."));
    onTab(wm, [](DocumentTab* t) { t->addWatermark(); });
    QAction* fl = act("layers-intersect", tr("Flatten forms and comments..."));
    onTab(fl, [](DocumentTab* t) { t->flatten(); });
    pages->addActions({hf, bates, wm, fl});

    // ---- Comment
    QMenu* comment = menuBar()->addMenu(tr("&Comment"));
    comment->addAction(m_proofAct);
    comment->addSeparator();
    for (auto t : {PdfView::Tool::ReplaceText, PdfView::Tool::InsertText, PdfView::Tool::Strikeout, PdfView::Tool::CommentText}) comment->addAction(m_toolActions[int(t)]);
    comment->addSeparator();
    for (auto t : {PdfView::Tool::Highlight, PdfView::Tool::Underline, PdfView::Tool::Note, PdfView::Tool::TextBox,
                   PdfView::Tool::Ink, PdfView::Tool::Rect, PdfView::Tool::Ellipse, PdfView::Tool::Line, PdfView::Tool::Arrow, PdfView::Tool::Image})
        comment->addAction(m_toolActions[int(t)]);
    comment->addAction(m_mySignatureAct);
    comment->addAction(m_stampAct);
    comment->addSeparator();
    QAction* list = act("message", tr("Comments list"));
    onTab(list, [](DocumentTab* t) { t->showSidebarPage(2); });
    comment->addAction(list);
    for (const char* id : {"comment.next", "comment.previous"}) comment->addAction(findChild<QAction*>(QLatin1String(id)));

    // ---- Forms
    QMenu* forms = menuBar()->addMenu(tr("F&orms"));
    QAction* prepare = act("wand", tr("Prepare form automatically..."));
    prepare->setToolTip(tr("Finds the places to fill in (lines, boxes, check boxes) and makes them fields you can type in"));
    onTab(prepare, [](DocumentTab* t) { t->prepareForm(); });
    QAction* mine = act("id-badge", tr("Fill in my &details..."));
    mine->setToolTip(tr("Name, ID number, address and phone: written once, and put into every form"));
    onTab(mine, [](DocumentTab* t) { t->fillMyDetails(); });
    forms->addAction(mine);
    forms->addAction(prepare);
    forms->addAction(m_toolActions[int(PdfView::Tool::FormField)]);
    forms->addSeparator();
    QAction* flForms = act("layers-intersect", tr("Flatten forms and comments..."));
    onTab(flForms, [](DocumentTab* t) { t->flatten(); });
    forms->addAction(flForms);

    // ---- Convert
    QMenu* conv = menuBar()->addMenu(tr("Con&vert"));
    QAction* toWord = act("file-text", tr("PDF to Word (.docx)..."));
    onTab(toWord, [this](DocumentTab*) { convertPdfToWord(); });
    QAction* toExcel = act("table-export", tr("PDF tables to Excel (.xlsx)..."));
    onTab(toExcel, [this](DocumentTab*) { convertPdfToExcel(); });
    QAction* toMd = act("file-description", tr("PDF to Markdown (.md)..."));
    onTab(toMd, [this](DocumentTab*) { convertPdfToMarkdown(); });
    conv->addActions({toWord, toExcel, toMd});
    conv->addSeparator();
    QAction* fromOffice = act("file-import", tr("Create PDF from Word, Excel or PowerPoint..."));
    connect(fromOffice, &QAction::triggered, this, &MainWindow::createPdfFromOffice);
    QAction* filesMd = act("file-export", tr("Convert Word, Excel, PowerPoint or PDF files to Markdown..."));
    connect(filesMd, &QAction::triggered, this, &MainWindow::convertFilesToMarkdown);
    conv->addActions({fromOffice, filesMd});

    // ---- Protect
    QMenu* protect = menuBar()->addMenu(tr("P&rotect"));
    QAction* enc = act("lock", tr("Protect with password..."));
    onTab(enc, [](DocumentTab* t) { t->encrypt(); });
    QAction* dec = act("lock-open", tr("Remove security..."));
    onTab(dec, [](DocumentTab* t) { t->decrypt(); });
    protect->addActions({enc, dec});
    protect->addSeparator();
    protect->addAction(m_toolActions[int(PdfView::Tool::Redact)]);
    QAction* findRedact = act("file-search", tr("Find and redact..."));
    onTab(findRedact, [](DocumentTab* t) { t->searchAndRedact(); });
    QAction* applyRedact = act("eraser", tr("Apply redactions"));
    onTab(applyRedact, [](DocumentTab* t) { t->applyRedactions(); });
    QAction* san = act("spray", tr("Sanitize document..."));
    onTab(san, [](DocumentTab* t) { t->sanitize(); });
    protect->addActions({findRedact, applyRedact, san});
    protect->addSeparator();
    QAction* signVis = act("signature", tr("Sign document..."));
    onTab(signVis, [](DocumentTab* t) { t->startSignature(); });
    QAction* signInv = act("fingerprint", tr("Sign invisibly..."));
    onTab(signInv, [](DocumentTab* t) { t->signInvisible(); });
    QAction* verify = act("circle-check", tr("Verify signatures"));
    onTab(verify, [](DocumentTab* t) { t->verifySignatures(); });
    protect->addAction(m_mySignatureAct);
    protect->addActions({signVis, signInv, verify});
    QAction* ids = act("id-badge", tr("My digital IDs folder"));
    connect(ids, &QAction::triggered, this, [] {
        QDesktopServices::openUrl(QUrl::fromLocalFile(Certificate::userCertificateFolder()));
    });
    protect->addAction(ids);

    // ---- Tools
    QMenu* tools = menuBar()->addMenu(tr("&Tools"));
    QAction* accessAct = act("accessible", tr("&Accessibility check..."));
    accessAct->setToolTip(tr("Check whether people with screen readers can use this document, and fix it"));
    onTab(accessAct, [](DocumentTab* t) { t->accessibilityCheck(); });
    tools->addAction(accessAct);
    QAction* compareAct = act("git-compare", tr("&Compare two versions..."));
    compareAct->setToolTip(tr("Show what was added, deleted and changed between two versions of a document"));
    connect(compareAct, &QAction::triggered, this, &MainWindow::compareDocuments);
    tools->addAction(compareAct);
    tools->addSeparator();
    QAction* ocr = act("text-recognition", tr("Recognize text (OCR)..."), QKeySequence(Qt::CTRL | Qt::SHIFT | Qt::Key_O));
    onTab(ocr, [](DocumentTab* t) { t->ocr(); });
    QAction* comp = act("file-zip", tr("Reduce file size..."));
    onTab(comp, [](DocumentTab* t) { t->compress(); });
    tools->addActions({ocr, comp});
    tools->addAction(combine);
    QAction* batch = act("files", tr("Work on many files at once..."));
    batch->setToolTip(tr("Compress, convert, number or protect a whole list or folder of files in one go"));
    connect(batch, &QAction::triggered, this, &MainWindow::batchFiles);
    tools->addAction(batch);
    QAction* translateAct = act("language", tr("Translate the document..."));
    translateAct->setToolTip(tr("A copy of the document in another language, every paragraph in its place"));
    connect(translateAct, &QAction::triggered, this, &MainWindow::translateDocument);
    tools->addAction(translateAct);
    QAction* ai = act("robot", tr("AI assistant (local)"));
    onTab(ai, [](DocumentTab* t) { t->showSidebarPage(5); });
    tools->addAction(ai);
    tools->addSeparator();
    QAction* addin = act("file-text", tr("Install the Word add-in..."));
    connect(addin, &QAction::triggered, this, &MainWindow::toggleWordAddin);
    tools->addAction(addin);
    connect(tools, &QMenu::aboutToShow, addin, [addin] {
        addin->setText(wordaddin::isInstalled() ? tr("Remove the Word add-in...") : tr("Install the Word add-in..."));
        addin->setEnabled(wordaddin::wordBitness() != 0);
    });
    QAction* mcp = act("link", tr("Connect AI programs (Claude, Gemini, Cursor)..."));
    connect(mcp, &QAction::triggered, this, &MainWindow::mcpSetup);
    tools->addAction(mcp);
    QMenu* lang = tools->addMenu(Icons::get("language"), QStringLiteral("Language / שפה / Язык"));
    for (auto [id, name] : {std::pair<const char*, const char*>{"he", "עברית"}, {"en", "English"}, {"ru", "Русский"}}) {
        QAction* a = lang->addAction(QString::fromUtf8(name));
        a->setCheckable(true);
        a->setChecked(Settings::instance().language() == id);
        QString lid = id;
        connect(a, &QAction::triggered, this, [this, lid] {
            Settings::instance().setLanguage(lid);
            if (QMessageBox::question(this, QStringLiteral("Yeria"), tr("Restart Yeria now to change the language?")) == QMessageBox::Yes) {
                QStringList files;
                for (int i = 0; i < m_tabs->count(); ++i)
                    if (auto* t = qobject_cast<DocumentTab*>(m_tabs->widget(i)); t && !t->doc()->filePath().isEmpty()) files << t->doc()->filePath();
                if (close()) QProcess::startDetached(QCoreApplication::applicationFilePath(), files);
            }
        });
    }

    // ---- Help
    QMenu* help = menuBar()->addMenu(tr("&Help"));
    QAction* report = act("alert-triangle", tr("Report a problem..."));
    report->setToolTip(tr("Something went wrong? Prepare an e-mail with what happened and the technical details"));
    connect(report, &QAction::triggered, this, [this] {
        DocumentTab* t = currentTab();
        ReportDialog d(t ? t->doc() : nullptr, this);
        d.exec();
    });
    QAction* news = act("sparkles", tr("What's &new..."));
    connect(news, &QAction::triggered, this, [this] { WhatsNewDialog({}, true, this).exec(); });
    QAction* updates = act("download", tr("Check for &updates..."));
    connect(updates, &QAction::triggered, this, &MainWindow::checkForUpdates);
    help->addActions({news, updates});
    help->addSeparator();
    help->addAction(report);
    help->addSeparator();
    QAction* about = act("info-circle", tr("About Yeria"));
    connect(about, &QAction::triggered, this, [this] { showAbout(this); });
    help->addAction(about);
    QAction* aboutQt = act({}, tr("About Qt"));
    connect(aboutQt, &QAction::triggered, qApp, &QApplication::aboutQt);
    help->addAction(aboutQt);

    // ---- a name for every command: its keys are kept under it (never change one that was released)
    for (const auto& [a, id] : std::initializer_list<std::pair<QAction*, const char*>>{
        {open, "file.open"}, {blank, "file.new"}, {write, "file.write"}, {goOn, "file.continueWriting"}, {fromImg, "file.fromImages"}, {fromScanner, "file.fromScanner"}, {fromClip, "file.fromClipboard"},
        {combine, "file.combine"}, {m_save, "file.save"}, {saveAs, "file.saveAs"}, {saveCopy, "file.saveCopy"}, {saveArchive, "file.saveArchive"},
        {reload, "file.reload"}, {exImg, "file.exportImages"}, {exTxt, "file.exportText"}, {exHtml, "file.exportHtml"},
        {exImages, "file.extractImages"}, {print, "file.print"}, {mail, "file.mail"}, {sendCheck, "file.checkBeforeSending"}, {props, "file.properties"}, {closeAct, "file.close"},
        {quit, "file.exit"}, {m_undo, "edit.undo"}, {m_redo, "edit.redo"}, {selAll, "edit.selectAll"}, {del, "edit.delete"}, {find, "edit.find"},
        {findNext, "edit.findNext"}, {findPrev, "edit.findPrevious"}, {replace, "edit.replace"}, {findFolder, "edit.findInFolder"},
        {bookmark, "edit.bookmark"}, {painter, "edit.formatPainter"}, {keysAct, "edit.shortcuts"}, {prefs, "edit.preferences"}, {zin, "view.zoomIn"},
        {zout, "view.zoomOut"}, {actual, "view.actualSize"}, {fitW, "view.fitWidth"}, {fitP, "view.fitPage"}, {m_continuous, "view.continuous"},
        {m_facing, "view.facing"}, {m_bookRtl, "view.bookRight"}, {m_bookLtr, "view.bookLeft"}, {m_cover, "view.bookCover"},
        {switchView, "view.switchLayout"}, {m_sidebar, "view.sidebar"}, {full, "view.fullScreen"}, {m_reading, "view.reading"},
        {m_readAloud, "view.readAloud"}, {themeAct, "view.theme"}, {rr, "pages.rotateRight"}, {rl, "pages.rotateLeft"}, {rot, "pages.rotate"},
        {ib, "pages.insertBlank"}, {iff, "pages.insertFile"}, {ex, "pages.extract"}, {dl, "pages.delete"}, {sp, "pages.split"},
        {rev, "pages.reverse"}, {nup, "pages.perSheet"}, {booklet, "pages.booklet"}, {hf, "pages.headerFooter"}, {bates, "pages.bates"},
        {wm, "pages.watermark"}, {fl, "pages.flatten"}, {list, "comment.list"}, {m_mySignatureAct, "comment.mySignature"},
        {m_stampAct, "comment.stamp"}, {m_proofAct, "comment.proofread"}, {prepare, "forms.prepare"}, {mine, "forms.myDetails"}, {toWord, "convert.toWord"}, {toExcel, "convert.toExcel"},
        {toMd, "convert.toMarkdown"}, {fromOffice, "convert.fromOffice"}, {filesMd, "convert.filesToMarkdown"}, {enc, "protect.password"},
        {dec, "protect.removeSecurity"}, {findRedact, "protect.findAndRedact"}, {applyRedact, "protect.applyRedactions"}, {san, "protect.sanitize"},
        {signVis, "protect.sign"}, {signInv, "protect.signInvisibly"}, {verify, "protect.verify"}, {ids, "protect.idsFolder"},
        {accessAct, "tools.accessibility"}, {compareAct, "tools.compare"}, {ocr, "tools.ocr"}, {comp, "tools.compress"}, {batch, "tools.batch"},
        {translateAct, "tools.translate"}, {ai, "tools.ai"}, {addin, "tools.wordAddin"}, {mcp, "tools.connectAi"}, {news, "help.whatsNew"},
        {updates, "help.updates"}, {report, "help.report"}, {about, "help.about"},
    })
        a->setObjectName(QLatin1String(id));
    static const QHash<int, const char*> toolIds{
        {int(PdfView::Tool::Hand), "tool.hand"},           {int(PdfView::Tool::Select), "tool.select"},
        {int(PdfView::Tool::Highlight), "tool.highlight"}, {int(PdfView::Tool::Underline), "tool.underline"},
        {int(PdfView::Tool::Strikeout), "tool.strikeout"}, {int(PdfView::Tool::Note), "tool.note"},
        {int(PdfView::Tool::TextBox), "tool.textBox"},     {int(PdfView::Tool::Ink), "tool.ink"},
        {int(PdfView::Tool::Rect), "tool.rectangle"},      {int(PdfView::Tool::Ellipse), "tool.ellipse"},
        {int(PdfView::Tool::Line), "tool.line"},           {int(PdfView::Tool::Arrow), "tool.arrow"},
        {int(PdfView::Tool::Image), "tool.image"},         {int(PdfView::Tool::Signature), "tool.signature"},
        {int(PdfView::Tool::Redact), "tool.redact"},       {int(PdfView::Tool::Whiteout), "tool.whiteout"},
        {int(PdfView::Tool::EditObjects), "tool.editObjects"}, {int(PdfView::Tool::EditText), "tool.editText"},
        {int(PdfView::Tool::Crop), "tool.crop"},           {int(PdfView::Tool::Snapshot), "tool.snapshot"},
        {int(PdfView::Tool::FormField), "tool.formField"},
        {int(PdfView::Tool::ReplaceText), "tool.replaceText"}, {int(PdfView::Tool::InsertText), "tool.insertText"},
        {int(PdfView::Tool::CommentText), "tool.commentText"}};
    for (auto it = m_toolActions.cbegin(); it != m_toolActions.cend(); ++it) it.value()->setObjectName(QLatin1String(toolIds.value(it.key(), "")));

    Shortcuts& keys = Shortcuts::instance();
    const std::function<void(const QString&, QMenu*)> walk = [&](const QString& group, QMenu* m) {
        for (QAction* a : m->actions()) {
            if (a->menu()) walk(group, a->menu());
            else keys.add(group, a);
        }
    };
    for (QAction* top : menuBar()->actions())
        if (top->menu()) {
            walk(top->text(), top->menu());
            if (top->menu() == view)  // (only on the toolbar)
                for (const char* id : {"view.previousPage", "view.nextPage"}) keys.add(top->text(), findChild<QAction*>(QLatin1String(id)));
            if (top->menu() == edit)
                for (auto t : {PdfView::Tool::Hand, PdfView::Tool::Select}) keys.add(top->text(), m_toolActions[int(t)]);
        }
}

// Opens a PDF the user picks, then runs `fn` on it (a task tile on the start screen).
void MainWindow::runOnPdf(const QString& title, const std::function<void(DocumentTab*)>& fn) {
    const QString f = QFileDialog::getOpenFileName(this, title, Settings::instance().lastDirectory(), tr("PDF files (*.pdf)"));
    if (f.isEmpty()) return;
    openFiles({f});
    DocumentTab* t = currentTab();
    if (t && QFileInfo(t->doc()->filePath()) == QFileInfo(f) && fn) fn(t);
}

void MainWindow::createWelcome() {
    m_home = new HomePage(this);
    m_welcome = m_home;
    // colours by kind of task; white icons on them keep a contrast of at least 5:1
    const QColor view("#2a5bd7"), convert("#1d7a46"), pages("#7b3fb8"), secure("#b9400c"), tools("#0f6e66");
    using T = HomePage::Task;
    QVector<T> tasks{
        {"folder-open", view, tr("Open a file"), tr("PDF, Word, Excel, PowerPoint or pictures"), [this] { openDialog(); }},
        {"pencil", view, tr("Write a document"), tr("A letter, a report, a form or a book, from the first word"), [this] { writeNew(); }},
        {"file-pencil", view, tr("Edit text"), tr("Change words and paragraphs in a PDF"),
         [this] { runOnPdf(tr("Edit text"), [](DocumentTab* t) { t->view()->setTool(PdfView::Tool::EditText); }); }},
        {"signature", view, tr("Fill and sign"), tr("Fill in a form and add a signature"),
         [this] { runOnPdf(tr("Fill and sign"), [](DocumentTab* t) { t->view()->setTool(PdfView::Tool::Select); t->placeMySignature(); }); }},
        {"file-text", convert, tr("PDF to Word"), tr("An editable Word document"),
         [this] { runOnPdf(tr("PDF to Word"), [this](DocumentTab*) { convertPdfToWord(); }); }},
        {"table-export", convert, tr("PDF tables to Excel"), tr("Tables become a spreadsheet you can calculate with"),
         [this] { runOnPdf(tr("PDF tables to Excel"), [this](DocumentTab*) { convertPdfToExcel(); }); }},
        {"file-import", convert, tr("Word or Excel to PDF"), tr("Also PowerPoint, through your Office"), [this] { createPdfFromOffice(); }},
        {"photo", convert, tr("Pictures to PDF"), tr("Scans and photos become one PDF"), [this] { createFromImages(); }},
        {"scan", convert, tr("Scan to PDF"), tr("Paper from the scanner, page after page"), [this] { scanToPdf(); }},
        {"file-description", convert, tr("To Markdown"), tr("Text for AI tools and websites"), [this] { convertFilesToMarkdown(); }},
        {"accessible", tools, tr("Accessibility check"), tr("Make the document readable with a screen reader"),
         [this] { runOnPdf(tr("Accessibility check"), [](DocumentTab* t) { t->accessibilityCheck(); }); }},
        {"archive", tools, tr("Archive copy (PDF/A)"), tr("For keeping for years, as archives require"),
         [this] { runOnPdf(tr("Archive copy (PDF/A)"), [](DocumentTab* t) { t->saveAsPdfA(); }); }},
        {"git-compare", tools, tr("Compare two versions"), tr("What was added, deleted or changed"), [this] { compareDocuments(); }},
        {"folder-search", view, tr("Search in a folder"), tr("Find a word in all the documents of a folder"), [this] { searchInFolder(); }},
        {"files", pages, tr("Combine files"), tr("Several files into one PDF"), [this] { combineFiles(); }},
        {"scissors", pages, tr("Split or extract pages"), tr("Take pages out into a new file"),
         [this] { runOnPdf(tr("Split or extract pages"), [](DocumentTab* t) { t->splitDialog(); }); }},
        {"lock-open", secure, tr("Remove a password"), tr("Open a protected PDF and save it without the password"),
         [this] { runOnPdf(tr("Remove a password"), [](DocumentTab* t) { t->decrypt(); }); }},
        {"lock", secure, tr("Protect with a password"), tr("Only people with the password can open it"),
         [this] { runOnPdf(tr("Protect with a password"), [](DocumentTab* t) { t->encrypt(); }); }},
        {"eraser", secure, tr("Black out (redact)"), tr("Remove private details for good"),
         [this] { runOnPdf(tr("Black out (redact)"), [](DocumentTab* t) { t->view()->setTool(PdfView::Tool::Redact); }); }},
        {"file-zip", tools, tr("Make the file smaller"), tr("For sending by e-mail"),
         [this] { runOnPdf(tr("Make the file smaller"), [](DocumentTab* t) { t->compress(); }); }},
        {"text-recognition", tools, tr("Recognize text in a scan"), tr("Make a scanned page searchable"),
         [this] { runOnPdf(tr("Recognize text in a scan"), [](DocumentTab* t) { t->ocr(); }); }},
        {"circle-check", secure, tr("Check before sending"), tr("Hidden words, comments, empty fields and names"),
         [this] { runOnPdf(tr("Check before sending"), [](DocumentTab* t) { t->checkBeforeSending(); }); }},
        {"mail", tools, tr("Send by e-mail"), tr("A new message with the document attached"),
         [this] { runOnPdf(tr("Send by e-mail"), [](DocumentTab* t) { t->sendByMail(); }); }},
        {"files", tools, tr("Many files at once"), tr("Compress, convert or number a whole folder"), [this] { batchFiles(); }},
    };
    m_home->setTasks(tasks);
    m_home->setScale(Settings::instance().uiScale());
    connect(m_home, &HomePage::openRecent, this, [this](const QString& f) { openFiles({f}); });
    connect(m_home, &HomePage::scaleRequested, this, &MainWindow::setUiScale);
    updateRecentMenu();
}

// Once, after installing: open PDF files with Yeria? (Like Acrobat. A copy run without
// installing does not ask; Preferences has the same button any time.)
void MainWindow::askToBeDefault() {
    auto& s = Settings::instance().raw();
    if (s.value("shell/askedDefault", false).toBool()) return;
    const QString installed = QDir::cleanPath(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/Programs/Yeria"));
    if (!QDir::cleanPath(QCoreApplication::applicationDirPath()).startsWith(installed, Qt::CaseInsensitive)) return;
    s.setValue("shell/askedDefault", true);
    if (shell::isDefaultForPdf()) return;
    QMessageBox box(QMessageBox::Question, tr("PDF files"), tr("Open PDF files with Yeria from now on?"), QMessageBox::NoButton, this);
    box.setInformativeText(tr("Windows will ask you to confirm it in its settings. You can change this later in Edit > Preferences."));
    QPushButton* yes = box.addButton(tr("Yes, open them with Yeria"), QMessageBox::AcceptRole);
    box.addButton(tr("Not now"), QMessageBox::RejectRole);
    box.setDefaultButton(yes);
    box.exec();
    if (box.clickedButton() != yes) return;
    shell::registerApp();
    shell::openDefaultAppsSettings();
}

// A copy of the document in another language (like DeepL or Acrobat): by an AI program connected to
// Yeria (Claude ...: nothing heavy runs here), or by the AI on this computer (Ollama).
void MainWindow::translateDocument() {
    DocumentTab* t = currentTab();
    if (!t || !t->doc()) return;
    QDialog d(this);
    d.setWindowTitle(tr("Translate the document"));
    auto* lay = new QVBoxLayout(&d);
    lay->addWidget(new QLabel(tr("Into which language?"), &d));
    auto* lang = new QComboBox(&d);
    // shown in its own language; the AI is told the English name
    const QList<std::pair<QString, QString>> langs{{"English", "English"}, {"Русский", "Russian"},   {"עברית", "Hebrew"},
                                                   {"العربية", "Arabic"},  {"Français", "French"},   {"Español", "Spanish"},
                                                   {"Deutsch", "German"},  {"Amharic", "Amharic"}};
    for (const auto& [shown, name] : langs) lang->addItem(shown, name);
    lay->addWidget(lang);
    lay->addWidget(new QLabel(tr("Who translates?"), &d));
    auto* byClaude = new QRadioButton(tr("Claude, or another AI program connected to Yeria (nothing heavy runs on this computer)"), &d);
    auto* byLocal = new QRadioButton(tr("The AI on this computer (Ollama: private, but it uses the graphics card for some minutes)"), &d);
    byClaude->setChecked(true);
    lay->addWidget(byClaude);
    lay->addWidget(byLocal);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &d);
    connect(bb, &QDialogButtonBox::accepted, &d, &QDialog::accept);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    lay->addWidget(bb);
    if (d.exec() != QDialog::Accepted) return;
    const QString language = lang->currentData().toString();
    static const QStringList rtl{"Hebrew", "Arabic"};

    // the translation is a new file beside the document
    if (t->doc()->isModified() || t->doc()->filePath().isEmpty()) {
        QMessageBox::information(this, tr("Translate the document"), tr("First the document is saved, so the translation is made from what you see."));
        if (!t->save()) return;
    }
    const QFileInfo fi(t->doc()->filePath());
    QString out = fi.absolutePath() + '/' + fi.completeBaseName() + " - " + lang->currentText() + ".pdf";
    for (int n = 2; QFileInfo::exists(out); ++n) out = fi.absolutePath() + '/' + fi.completeBaseName() + " - " + lang->currentText() + QStringLiteral(" (%1).pdf").arg(n);

    if (byClaude->isChecked()) {
        const QString ask = tr("With Yeria, translate the document \"%1\" into %2: read its paragraphs (pdf_list_paragraphs), translate "
                               "them, and save the translation with pdf_translate as \"%3\".")
                                .arg(QDir::toNativeSeparators(fi.absoluteFilePath()), language, QDir::toNativeSeparators(out));
        QMessageBox box(QMessageBox::Information, tr("Translate the document"),
                        tr("Paste this request into Claude (or another AI program connected to Yeria). When the translation is "
                           "saved, it opens here from the folder of the document."),
                        QMessageBox::NoButton, this);
        box.setDetailedText(ask);
        box.setInformativeText(ask);
        QPushButton* copy = box.addButton(tr("Copy the request"), QMessageBox::AcceptRole);
        QPushButton* connectBtn = box.addButton(tr("Connect AI programs..."), QMessageBox::ActionRole);
        box.addButton(QMessageBox::Close);
        box.exec();
        if (box.clickedButton() == copy) {
            QGuiApplication::clipboard()->setText(ask);
            statusBar()->showMessage(tr("The request was copied. Paste it into Claude."), 8000);
            // the translation opens when it is saved
            auto* watch = new QTimer(this);
            int tries = 0;
            connect(watch, &QTimer::timeout, this, [this, watch, out, tries]() mutable {
                if (QFileInfo::exists(out) && QFileInfo(out).size() > 0) {
                    watch->deleteLater();
                    QTimer::singleShot(1500, this, [this, out] { openFiles({out}); });
                } else if (++tries > 600) {  // (half an hour)
                    watch->deleteLater();
                }
            });
            watch->start(3000);
        } else if (box.clickedButton() == connectBtn) {
            mcpSetup();
        }
        return;
    }

    PdfDocument::OpenStatus st;
    auto copy = PdfDocument::fromData(t->doc()->saveToBytes(), t->doc()->password(), &st);
    if (!copy) return;
    QProgressDialog progress(tr("Translating... (the AI on this computer: about a minute a page)"), tr("Stop"), 0, 100, this);
    progress.setWindowModality(Qt::WindowModal);
    progress.setMinimumDuration(0);
    progress.setValue(0);
    translate::Options o;
    o.language = language;
    o.rightToLeft = rtl.contains(language);
    QString err;
    const int n = translate::translateDocument(*copy, translate::ollama(Settings::instance().ollamaUrl(), Settings::instance().ollamaModel(), language), o, &err,
                                               [&progress](int done, int total) {
                                                   progress.setMaximum(std::max(1, total));
                                                   progress.setValue(done);
                                                   QCoreApplication::processEvents();
                                                   return !progress.wasCanceled();
                                               });
    progress.close();
    if (n < 0) {
        QMessageBox::warning(this, tr("Translate the document"),
                             tr("The AI on this computer did not translate: %1\n\nIs Ollama installed and running? Or choose Claude.").arg(err));
        return;
    }
    QString saveErr;
    if (!copy->saveAs(out, &saveErr)) {
        QMessageBox::warning(this, tr("Translate the document"), saveErr);
        return;
    }
    openFiles({out});
    statusBar()->showMessage(tr("Translated %1 paragraphs. Saved as %2").arg(n).arg(QDir::toNativeSeparators(out)), 10000);
}

void MainWindow::batchFiles() {
    auto* d = new BatchDialog(this);
    d->setAttribute(Qt::WA_DeleteOnClose);
    // the open document is a likely first file
    if (DocumentTab* t = currentTab(); t && !t->doc()->filePath().isEmpty()) d->addFiles({t->doc()->filePath()});
    d->show();
}

void MainWindow::setUiScale(int percent) {
    Settings::instance().setUiScale(percent);
    applyUiScale(percent);
    if (m_home) m_home->setScale(percent);
    if (m_scaleMenu)
        for (QAction* a : m_scaleMenu->actions()) a->setChecked(a->data().toInt() == percent);
}

// ------------------------------------------------------------------ state
void MainWindow::updateRecentMenu() {
    QStringList files = Settings::instance().recentFiles();
    if (m_recentMenu) {
        m_recentMenu->clear();
        for (const QString& f : files) {
            QAction* a = m_recentMenu->addAction(shownPath(f));
            connect(a, &QAction::triggered, this, [this, f] { openFiles({f}); });
        }
        if (!files.isEmpty()) {
            m_recentMenu->addSeparator();
            m_recentMenu->addAction(tr("Clear list"), this, [this] {
                Settings::instance().clearRecentFiles();
                updateRecentMenu();
            });
        }
        m_recentMenu->setEnabled(!files.isEmpty());
    }
    if (m_home) m_home->setRecentFiles(files);
}

void MainWindow::updateActions() {
    DocumentTab* t = currentTab();
    for (QAction* a : std::as_const(m_docActions)) a->setEnabled(t != nullptr);
    m_toolGroup->setEnabled(t != nullptr);
    m_proofBar->setVisible(t && m_proofAct->isChecked());
    WriterWindow* w = currentWriter();
    m_closeAct->setEnabled(m_tabs->currentIndex() > 0);
    m_mainToolbar->setVisible(!w);  // (a document that is written has its own buttons)
    statusBar()->setVisible(!w);
    if (!t) {
        setWindowTitle(w ? QStringLiteral("%1 - Yeria").arg(w->name()) : QStringLiteral("Yeria"));
        m_pageLabel->clear();
        m_zoomLabel->clear();
        if (m_reading) m_reading->setChecked(false);
        if (m_readAloud) m_readAloud->setChecked(false);
        m_pageCountLabel->clear();
        return;
    }
    if (m_readAloud) m_readAloud->setChecked(t->isReadingAloud());
    m_undo->setEnabled(t->doc()->canUndo());
    m_redo->setEnabled(t->doc()->canRedo());
    m_undo->setText(t->doc()->canUndo() ? tr("Undo %1").arg(t->doc()->undoLabel()) : tr("Undo"));
    m_redo->setText(t->doc()->canRedo() ? tr("Redo %1").arg(t->doc()->redoLabel()) : tr("Redo"));
    m_save->setEnabled(true);
    setWindowTitle(QStringLiteral("%1 - Yeria").arg(t->title()));
    m_tabs->setTabText(m_tabs->currentIndex(), t->title());
    int page = t->view()->currentPage(), count = t->doc()->pageCount();
    {
        QSignalBlocker b(m_pageSpin);
        m_pageSpin->setRange(1, std::max(1, count));
        m_pageSpin->setValue(page + 1);
    }
    m_pageCountLabel->setText(QStringLiteral(" ") + tr("of %1", "page number of pages").arg(count) + QStringLiteral(" "));
    m_pageLabel->setText(tr("Page %1 of %2").arg(page + 1).arg(count));
    QString z = QStringLiteral("%1%").arg(qRound(t->view()->zoom() * 100));
    m_zoomLabel->setText(z);
    {
        QSignalBlocker b(m_zoomSlider);
        m_zoomSlider->setValue(int(std::lround(1000 * std::log(t->view()->zoom() / 0.1) / std::log(80.0))));
    }
    if (m_reading) m_reading->setChecked(t->readingView());
    if (!m_zoomCombo->hasFocus()) m_zoomCombo->setEditText(z);
    if (QAction* a = m_toolActions.value(int(t->view()->tool()))) a->setChecked(true);
    m_sidebar->setChecked(t->sidebarVisible());
    m_facing->setChecked(t->view()->layoutMode() == PdfView::LayoutMode::Facing);
    m_continuous->setChecked(t->view()->layoutMode() != PdfView::LayoutMode::Facing);
    (t->view()->bookRtl() ? m_bookRtl : m_bookLtr)->setChecked(true);
    m_cover->setChecked(t->view()->coverAlone());
}

void MainWindow::onTabChanged() {
    if (DocumentTab* t = currentTab()) {
        t->view()->setColor(Settings::instance().annotationColor());
        t->view()->setStrokeWidth(Settings::instance().strokeWidth());
    }
    if (WriterWindow* w = currentWriter()) w->page()->setFocus();
    updateActions();
}

void MainWindow::addTab(DocumentTab* tab) {
    tab->setPageColors(Settings::instance().raw().value("view/pageColors", 0).toInt());
    tab->view()->setProofing(m_proofAct->isChecked());
    int idx = m_tabs->addTab(tab, Icons::get("file"), tab->title());
    m_tabs->setTabToolTip(idx, shownPath(tab->doc()->filePath()));
    m_tabs->setCurrentIndex(idx);
    connect(tab, &DocumentTab::titleChanged, this, [this, tab] {
        int i = m_tabs->indexOf(tab);
        if (i >= 0) {
            m_tabs->setTabText(i, tab->title());
            m_tabs->setTabToolTip(i, shownPath(tab->doc()->filePath()));
        }
        updateActions();
    });
    connect(tab, &DocumentTab::stateChanged, this, &MainWindow::updateActions);
    connect(tab, &DocumentTab::pageInfoChanged, this, &MainWindow::updateActions);
    connect(tab, &DocumentTab::zoomInfoChanged, this, &MainWindow::updateActions);
    connect(tab->view(), &PdfView::toolChanged, this, &MainWindow::updateActions);
    // (a moment later: a menu that closes clears the status bar, and the message must outlive it)
    connect(tab, &DocumentTab::statusMessage, this, [this](const QString& m) {
        QTimer::singleShot(120, this, [this, m] { statusBar()->showMessage(m, 6000); });
    });
    connect(tab, &DocumentTab::openDataRequested, this, &MainWindow::openData);
    connect(tab, &DocumentTab::writeRequested, this, &MainWindow::continueWriting);
    connect(tab, &DocumentTab::openFileRequested, this, [this](const QString& f) { openFiles({f}); });
    Recovery::instance().watch(tab);
    tab->view()->setFocus();
    updateActions();
}


// Converts an Office file (Word, Excel, PowerPoint ...) to PDF and opens it as a new document.
static DocumentTab* openOfficeFile(MainWindow* w, const QString& path) {
    const QString tmpDir = QDir::temp().filePath(QStringLiteral("Yeria-convert"));
    QDir().mkpath(tmpDir);
    const QString out = QDir(tmpDir).filePath(QStringLiteral("%1-%2.pdf").arg(QCoreApplication::applicationPid()).arg(QDateTime::currentMSecsSinceEpoch()));
    QString err;
    const bool ok = runBusy(w, MainWindow::tr("Converting \"%1\" to PDF...").arg(QFileInfo(path).fileName()),
                            [&] { return convert::officeToPdf(path, out, &err); });
    QByteArray data;
    if (ok) {
        QFile f(out);
        if (f.open(QIODevice::ReadOnly)) data = f.readAll();
    }
    QFile::remove(out);
    PdfDocument::OpenStatus st;
    auto doc = data.isEmpty() ? nullptr : PdfDocument::fromData(data, {}, &st);
    if (!doc) {
        QMessageBox::warning(w, MainWindow::tr("Create PDF"), QStringLiteral("%1\n\n%2").arg(shownPath(path), err));
        return nullptr;
    }
    doc->setSuggestedName(QFileInfo(path).completeBaseName());
    doc->setModified(true);
    return new DocumentTab(std::move(doc), w);
}

void MainWindow::openFiles(const QStringList& files) {
    QStringList images;
    for (const QString& f : files) {
        if (f.startsWith(QLatin1String("yeria-import:"))) {
            importFromAddin(f.mid(13));
            continue;
        }
        if (f.startsWith(QLatin1String("yeria-compare:"))) {  // yeria --compare old new
            const QStringList p = f.mid(14).split('\t');
            if (p.size() == 2) CompareWindow::compareFiles(this, p[0], p[1]);
            continue;
        }
        if (f.startsWith(QLatin1String("yeria-search:"))) {  // yeria --search-folder folder [words]
            const QStringList p = f.mid(13).split('\t');
            searchInFolder();
            m_folderSearch->setFolder(p.value(0));
            if (!p.value(1).isEmpty()) m_folderSearch->search(p.value(1));
            continue;
        }
        QString abs = QFileInfo(f).absoluteFilePath();
        QString ext = QFileInfo(f).suffix().toLower();
        if (ext != "pdf" && QStringList{"png", "jpg", "jpeg", "bmp", "gif", "tif", "tiff", "webp"}.contains(ext)) {
            images << abs;
            continue;
        }
        if (ext != "pdf" && convert::officeSuffixes().contains(ext)) {
            Settings::instance().setLastDirectory(QFileInfo(abs).absolutePath());
            if (DocumentTab* t = openOfficeFile(this, abs)) addTab(t);
            continue;
        }
        // already open?
        bool found = false;
        for (int i = 0; i < m_tabs->count(); ++i) {
            auto* t = qobject_cast<DocumentTab*>(m_tabs->widget(i));
            if (t && QFileInfo(t->doc()->filePath()) == QFileInfo(abs)) {
                m_tabs->setCurrentIndex(i);
                t->checkDisk();  // (comments that were added to it elsewhere in the meantime)
                found = true;
            }
        }
        if (found) continue;
        QString err;
        QApplication::setOverrideCursor(Qt::WaitCursor);
        DocumentTab* tab = DocumentTab::openFile(abs, this, &err);
        QApplication::restoreOverrideCursor();
        if (!tab) {
            if (!err.isEmpty()) QMessageBox::warning(this, tr("Open"), QStringLiteral("%1\n\n%2").arg(shownPath(abs), err));
            if (!QFileInfo::exists(abs)) Settings::instance().removeRecentFile(abs);
            continue;
        }
        Settings::instance().addRecentFile(abs);
        Settings::instance().setLastDirectory(QFileInfo(abs).absolutePath());
        addTab(tab);
    }
    if (!images.isEmpty()) {
        QString err;
        auto doc = tools::imagesToPdf(images, paperSize("A4"), 18, &err);
        if (doc) {
            doc->setModified(true);
            addTab(new DocumentTab(std::move(doc), this));
        }
    }
    updateRecentMenu();
}

void MainWindow::openData(const QByteArray& data, const QString& title) {
    PdfDocument::OpenStatus st;
    auto doc = PdfDocument::fromData(data, {}, &st);
    if (!doc) return;
    auto* tab = new DocumentTab(std::move(doc), this);
    addTab(tab);
    m_tabs->setTabText(m_tabs->indexOf(tab), title);
}

void MainWindow::openDialog() {
    QStringList files = QFileDialog::getOpenFileNames(this, tr("Open"), Settings::instance().lastDirectory(),
                                                      tr("All supported files (*.pdf *.doc *.docx *.rtf *.odt *.xls *.xlsx *.ods *.csv *.ppt *.pptx *.odp "
                                                         "*.png *.jpg *.jpeg *.bmp *.tif *.tiff *.webp);;"
                                                         "PDF files (*.pdf);;Word, Excel and PowerPoint files (*.doc *.docx *.rtf *.odt *.xls *.xlsx *.ods *.csv *.ppt *.pptx *.odp);;"
                                                         "Images (*.png *.jpg *.jpeg *.bmp *.tif *.tiff *.webp);;All files (*)"));
    if (!files.isEmpty()) openFiles(files);
}

// ------------------------------------------------------------------ conversion
static void offerToOpen(QWidget* parent, const QString& title, const QString& path) {
    QMessageBox box(QMessageBox::Information, title, MainWindow::tr("Saved to:\n%1").arg(shownFileAndFolder(path)), QMessageBox::NoButton, parent);
    QPushButton* open = box.addButton(MainWindow::tr("Open the file"), QMessageBox::AcceptRole);
    QPushButton* folder = box.addButton(MainWindow::tr("Show in folder"), QMessageBox::ActionRole);
    box.addButton(QMessageBox::Close);
    box.exec();
    if (box.clickedButton() == open) QDesktopServices::openUrl(QUrl::fromLocalFile(path));
    else if (box.clickedButton() == folder) QProcess::startDetached(QStringLiteral("explorer.exe"), {QStringLiteral("/select,"), QDir::toNativeSeparators(path)});
}

static QString saveTarget(QWidget* parent, const QString& title, DocumentTab* t, const QString& suffix, const QString& filter) {
    const QString base = t->doc()->filePath().isEmpty() ? QDir(Settings::instance().lastDirectory()).filePath(t->doc()->displayName())
                                                        : QFileInfo(t->doc()->filePath()).absoluteDir().filePath(QFileInfo(t->doc()->filePath()).completeBaseName());
    QString path = QFileDialog::getSaveFileName(parent, title, base + suffix, filter);
    if (!path.isEmpty() && !path.endsWith(suffix, Qt::CaseInsensitive)) path += suffix;
    return path;
}

void MainWindow::convertPdfToWord() {
    DocumentTab* t = currentTab();
    if (!t || !t->mayCopyOut()) return;
    const QString path = saveTarget(this, tr("Convert to Word"), t, QStringLiteral(".docx"), tr("Word documents (*.docx)"));
    if (path.isEmpty()) return;
    QString err;
    PdfDocument* doc = t->doc();
    const bool ok = runBusy(this, tr("Converting to Word..."), [&] { return convert::pdfToDocx(*doc, path, &err); });
    if (!ok) {
        QMessageBox::warning(this, tr("Convert to Word"), err);
        return;
    }
    offerToOpen(this, tr("Convert to Word"), path);
}

void MainWindow::convertPdfToExcel() {
    DocumentTab* t = currentTab();
    if (!t || !t->mayCopyOut()) return;
    const QString path = saveTarget(this, tr("Convert to Excel"), t, QStringLiteral(".xlsx"), tr("Excel workbooks (*.xlsx)"));
    if (path.isEmpty()) return;
    QString err;
    int tables = 0;
    PdfDocument* doc = t->doc();
    const bool ok = runBusy(this, tr("Converting to Excel..."), [&] { return convert::pdfToXlsx(*doc, path, &err, {}, &tables); });
    if (!ok) {
        QMessageBox::warning(this, tr("Convert to Excel"), err);
        return;
    }
    if (tables == 0)
        QMessageBox::information(this, tr("Convert to Excel"),
                                 tr("No tables were found in this document, so its text was put in one column. "
                                    "If it is a scan, use Tools > Recognize text (OCR) first."));
    offerToOpen(this, tr("Convert to Excel"), path);
}

void MainWindow::compareDocuments() {
    DocumentTab* t = currentTab();
    CompareWindow::start(this, t && !t->doc()->filePath().isEmpty() ? t->doc()->filePath() : QString());
}

void MainWindow::searchInFolder() {
    if (!m_folderSearch) {
        m_folderSearch = new FolderSearchDialog(this);
        m_folderSearch->setAttribute(Qt::WA_DeleteOnClose);
        connect(m_folderSearch, &FolderSearchDialog::openRequested, this, &MainWindow::openSearchResult);
        if (DocumentTab* t = currentTab(); t && !t->doc()->filePath().isEmpty()) m_folderSearch->setFolder(QFileInfo(t->doc()->filePath()).absolutePath());
    }
    m_folderSearch->show();
    m_folderSearch->raise();
    m_folderSearch->activateWindow();
}

void MainWindow::openSearchResult(const QString& path, int page, const QString& query) {
    if (QFileInfo(path).suffix().compare(QLatin1String("pdf"), Qt::CaseInsensitive) != 0) {
        // Word, Excel and PowerPoint files open in their own program
        QDesktopServices::openUrl(QUrl::fromLocalFile(path));
        return;
    }
    openFiles({path});
    DocumentTab* t = currentTab();
    if (!t || QFileInfo(t->doc()->filePath()) != QFileInfo(path)) return;
    raise();
    activateWindow();
    t->searchFor(query);
    if (page >= 0) t->view()->goToPage(page);
}

void MainWindow::convertPdfToMarkdown() {
    DocumentTab* t = currentTab();
    if (!t || !t->mayCopyOut()) return;
    const QString path = saveTarget(this, tr("Convert to Markdown"), t, QStringLiteral(".md"), tr("Markdown files (*.md)"));
    if (path.isEmpty()) return;
    PdfDocument* doc = t->doc();
    const QString md = runBusy(this, tr("Converting to Markdown..."), [&] { return convert::pdfToMarkdown(*doc); });
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(md.toUtf8()) < 0 || !f.commit()) {
        QMessageBox::warning(this, tr("Convert to Markdown"), f.errorString());
        return;
    }
    offerToOpen(this, tr("Convert to Markdown"), path);
}

void MainWindow::createPdfFromOffice() {
    const QStringList files = QFileDialog::getOpenFileNames(
        this, tr("Create PDF from Word, Excel or PowerPoint"), Settings::instance().lastDirectory(),
        tr("Word, Excel and PowerPoint files (*.doc *.docx *.rtf *.odt *.txt *.xls *.xlsx *.ods *.csv *.ppt *.pptx *.odp);;All files (*)"));
    if (!files.isEmpty()) openFiles(files);
}

void MainWindow::convertFilesToMarkdown() {
    const QStringList files = QFileDialog::getOpenFileNames(this, tr("Convert to Markdown"), Settings::instance().lastDirectory(),
                                                            tr("Documents (*.pdf *.docx *.xlsx *.pptx *.csv *.txt);;All files (*)"));
    if (files.isEmpty()) return;
    Settings::instance().setLastDirectory(QFileInfo(files.first()).absolutePath());
    QString target;
    if (files.size() == 1) {
        const QFileInfo fi(files.first());
        target = QFileDialog::getSaveFileName(this, tr("Convert to Markdown"), fi.absoluteDir().filePath(fi.completeBaseName() + QStringLiteral(".md")),
                                              tr("Markdown files (*.md)"));
        if (target.isEmpty()) return;
    } else {
        target = QFileDialog::getExistingDirectory(this, tr("Folder for the Markdown files"), QFileInfo(files.first()).absolutePath());
        if (target.isEmpty()) return;
    }
    QStringList failed, written;
    for (const QString& f : files) {
        QString err;
        const QString md = runBusy(this, tr("Converting \"%1\"...").arg(QFileInfo(f).fileName()), [&] { return convert::toMarkdown(f, &err); });
        const QString out = files.size() == 1 ? target : QDir(target).filePath(QFileInfo(f).completeBaseName() + QStringLiteral(".md"));
        QSaveFile sf(out);
        if (md.isEmpty() || !sf.open(QIODevice::WriteOnly) || sf.write(md.toUtf8()) < 0 || !sf.commit()) {
            failed << QFileInfo(f).fileName() + (err.isEmpty() ? QString() : QStringLiteral(": ") + err);
            continue;
        }
        written << out;
    }
    if (!failed.isEmpty()) QMessageBox::warning(this, tr("Convert to Markdown"), tr("Some files could not be converted:\n\n%1").arg(failed.join('\n')));
    if (written.size() == 1) offerToOpen(this, tr("Convert to Markdown"), written.first());
    else if (!written.isEmpty()) offerToOpen(this, tr("Convert to Markdown"), written.first());
}

// A PDF the Word add-in made: opened as a new, unsaved document named after the Word file.
void MainWindow::importFromAddin(const QString& spec) {
    const QStringList parts = spec.split('\t');
    const QString path = parts.value(0);
    const QString name = parts.value(1);
    const bool sign = parts.value(2) == QLatin1String("sign");
    // only files in the add-in's own temporary folder are taken (and removed afterwards)
    const QString allowed = QDir(QDir::tempPath()).filePath(QStringLiteral("Yeria-import"));
    const QFileInfo fi(path);
    if (QDir::cleanPath(fi.absolutePath()).compare(QDir::cleanPath(allowed), Qt::CaseInsensitive) != 0 || fi.suffix().toLower() != QLatin1String("pdf")) {
        openFiles({path});
        return;
    }
    QFile f(path);
    QByteArray data = f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    f.close();
    QFile::remove(path);
    PdfDocument::OpenStatus st;
    auto doc = data.isEmpty() ? nullptr : PdfDocument::fromData(data, {}, &st);
    if (!doc) {
        QMessageBox::warning(this, QStringLiteral("Yeria"), tr("The document from Word could not be opened."));
        return;
    }
    doc->setSuggestedName(name.isEmpty() ? fi.completeBaseName() : name);
    doc->setModified(true);
    auto* tab = new DocumentTab(std::move(doc), this);
    addTab(tab);
    if (sign) tab->view()->setTool(PdfView::Tool::Signature);
}

// The button at the top: what it is, before anything is changed in Word.
void MainWindow::offerWordAddin() {
    QMessageBox box(QMessageBox::Question, tr("Word add-in"), tr("Add Yeria to Word?"), QMessageBox::NoButton, this);
    box.setInformativeText(tr("Word gets a \"Yeria\" tab with large buttons: open the document as a PDF, sign it, or save it. "
                              "It can be removed at any time in Tools > Remove the Word add-in."));
    QPushButton* yes = box.addButton(tr("Add to Word"), QMessageBox::AcceptRole);
    QPushButton* hide = box.addButton(tr("No, and hide this button"), QMessageBox::DestructiveRole);
    box.addButton(tr("Not now"), QMessageBox::RejectRole);
    box.setDefaultButton(yes);
    box.exec();
    if (box.clickedButton() == hide) {
        Settings::instance().raw().setValue("ui/hideAddToWord", true);
        refreshAddWordButton();
        statusBar()->showMessage(tr("The button is hidden. The add-in is still in the Tools menu."), 8000);
    } else if (box.clickedButton() == yes) {
        if (!wordaddin::isInstalled()) toggleWordAddin();
        refreshAddWordButton();
    }
}

void MainWindow::toggleWordAddin() {
    QString err;
    if (wordaddin::isInstalled()) {
        if (QMessageBox::question(this, tr("Word add-in"), tr("Remove the Yeria add-in from Word?")) != QMessageBox::Yes) return;
        if (!wordaddin::uninstall(&err)) QMessageBox::warning(this, tr("Word add-in"), err);
        else QMessageBox::information(this, tr("Word add-in"), tr("The add-in was removed. It disappears from Word the next time Word starts."));
        refreshAddWordButton();
        return;
    }
    if (!wordaddin::install(&err)) {
        QMessageBox::warning(this, tr("Word add-in"), err);
        return;
    }
    QString msg = tr("The add-in is installed.\n\nIn Word you will find a new \"Yeria\" tab with large buttons: open the document as a PDF in Yeria, "
                     "sign it, or save it as Markdown.");
    if (wordaddin::wordRunning()) msg += QStringLiteral("\n\n") + tr("Close Word and open it again to see the new tab.");
    QMessageBox::information(this, tr("Word add-in"), msg);
    refreshAddWordButton();
}

void MainWindow::newBlank() {
    auto doc = PdfDocument::createEmpty();
    doc->insertBlankPage(0, paperSize("A4"));
    doc->setModified(true);
    addTab(new DocumentTab(std::move(doc), this));
}

// ---- writing a document: a tab beside the others
void MainWindow::addWriter(WriterWindow* w) {
    if (!w) return;
    const int at = m_tabs->addTab(w, Icons::get("pencil"), w->name());
    auto named = [this, w] {
        const int i = m_tabs->indexOf(w);
        if (i < 0) return;
        m_tabs->setTabText(i, QString(w->name()).replace('&', QLatin1String("&&")) + (w->isDirty() ? QStringLiteral(" *") : QString()));
        m_tabs->setTabToolTip(i, w->path().isEmpty() ? tr("A document that is being written") : shownPath(w->path()));
        if (i == m_tabs->currentIndex()) updateActions();
    };
    connect(w, &WriterWindow::nameChanged, this, named);
    connect(w, &WriterWindow::showPdf, this, [this](const QString& path) {
        openFiles({path});
        if (DocumentTab* t = currentTab(); t && QFileInfo(t->doc()->filePath()) == QFileInfo(path)) t->reloadFromDisk();  // (it was written anew)
    });
    named();
    m_tabs->setCurrentIndex(at);
    w->show();
    w->page()->setFocus();
    updateActions();
}

void MainWindow::writeNew() { addWriter(WriterWindow::start(this)); }

void MainWindow::continueWriting() {
    DocumentTab* t = currentTab();
    if (!t) return;
    for (int i = 0; i < m_tabs->count(); ++i)  // it is open already
        if (auto* w = qobject_cast<WriterWindow*>(m_tabs->widget(i)); w && !t->doc()->filePath().isEmpty() && w->path() == t->doc()->filePath()) return m_tabs->setCurrentIndex(i);
    if (WriterWindow* w = WriterWindow::continueDocument(*t->doc(), t->doc()->filePath())) return addWriter(w);
    if (QMessageBox::question(this, tr("Go on writing"), tr("This PDF was not written in Yeria, so it has no text to go on with.\n\nTake the words out of it, and write a new document from them? The PDF itself does not change, and the new document will look different.\n(To change a few words in this PDF, use Edit text.)"),
                              QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes) != QMessageBox::Yes)
        return;
    PdfDocument* d = t->doc();
    QString words = runBusy(this, tr("Reading the document..."), [d] { return convert::pdfToMarkdown(*d); });
    if (words.trimmed().isEmpty()) {
        QMessageBox::information(this, tr("Go on writing"), tr("There are no words in this PDF. If it is a scan, use Tools > Recognize text (OCR) first."));
        return;
    }
    compose::Parts p = compose::split(compose::templates(Settings::instance().language()).first().source);
    p.body = words;
    addWriter(WriterWindow::fromText(compose::join(p), QFileInfo(t->doc()->displayName()).completeBaseName()));
}

void MainWindow::createFromImages() {
    QStringList files = QFileDialog::getOpenFileNames(this, tr("Choose images"), Settings::instance().lastDirectory(),
                                                      tr("Images (*.png *.jpg *.jpeg *.bmp *.gif *.tif *.tiff *.webp)"));
    if (files.isEmpty()) return;
    QMessageBox box(this);
    box.setWindowTitle(tr("PDF from images"));
    box.setText(tr("Page size:"));
    auto* a4 = box.addButton(tr("A4"), QMessageBox::AcceptRole);
    auto* fit = box.addButton(tr("Same as each image"), QMessageBox::AcceptRole);
    box.addButton(tr("Cancel"), QMessageBox::RejectRole);
    box.exec();
    if (box.clickedButton() != a4 && box.clickedButton() != fit) return;
    QString err;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    auto doc = tools::imagesToPdf(files, box.clickedButton() == a4 ? paperSize("A4") : QSizeF(), box.clickedButton() == a4 ? 18 : 0, &err);
    QApplication::restoreOverrideCursor();
    if (!doc) {
        QMessageBox::warning(this, tr("PDF from images"), err);
        return;
    }
    doc->setModified(true);
    addTab(new DocumentTab(std::move(doc), this));
}

void MainWindow::scanToPdf() {
    const QString title = tr("PDF from scanner");
    QTemporaryDir dir;
    QStringList pages;
    for (;;) {
        const QString image = dir.filePath(QStringLiteral("page%1.png").arg(pages.size() + 1));
        QString err;
        const scanner::Outcome o = scanner::scanPage(image, &err);
        if (o == scanner::Outcome::Failed) QMessageBox::warning(this, title, err);
        if (o != scanner::Outcome::Scanned) {
            if (pages.isEmpty()) return;
            break;
        }
        pages << image;
        // like Acrobat: another page, or done
        QMessageBox ask(QMessageBox::Question, title, tr("Page %1 was scanned.").arg(pages.size()), QMessageBox::NoButton, this);
        ask.setInformativeText(tr("To add a page, put it on the scanner and choose \"Scan another page\"."));
        QPushButton* more = ask.addButton(tr("Scan another page"), QMessageBox::AcceptRole);
        QPushButton* done = ask.addButton(tr("Done - make the PDF"), QMessageBox::RejectRole);
        ask.setDefaultButton(done);
        ask.setEscapeButton(done);
        ask.exec();
        if (ask.clickedButton() != more) break;
    }
    QString err;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    auto doc = tools::imagesToPdf(pages, QSizeF(), 0, &err);
    QApplication::restoreOverrideCursor();
    if (!doc) {
        QMessageBox::warning(this, title, err);
        return;
    }
    // the text of the scan is recognized right away, so it can be searched, copied and read aloud
    QList<int> all;
    for (int i = 0; i < doc->pageCount(); ++i) all << i;
    QProgressDialog prog(tr("Recognizing the text of the scan..."), tr("Skip"), 0, int(all.size()), this);
    prog.setWindowModality(Qt::WindowModal);
    prog.setMinimumDuration(500);
    int words = 0;
    const bool ocrOk = ocrDocument(*doc, all, defaultOcrLanguage(), 300, [&](int d, int total) {
        prog.setMaximum(total);
        prog.setValue(d);
        QApplication::processEvents();
        return !prog.wasCanceled();
    }, &err, &words);
    prog.close();
    doc->setModified(true);
    addTab(new DocumentTab(std::move(doc), this));
    statusBar()->showMessage(ocrOk && words > 0 ? tr("%n page(s) scanned; the text was recognized", "", int(pages.size()))
                                                : tr("%n page(s) scanned", "", int(pages.size())), 8000);
}

void MainWindow::createFromClipboard() {
    const QMimeData* md = QApplication::clipboard()->mimeData();
    std::unique_ptr<PdfDocument> doc;
    if (md->hasImage()) {
        QImage img = qvariant_cast<QImage>(md->imageData());
        QString tmp = QDir::temp().filePath("yeria-clipboard.png");
        img.save(tmp);
        QString err;
        doc = tools::imagesToPdf({tmp}, paperSize("A4"), 18, &err);
        QFile::remove(tmp);
    } else if (md->hasText()) {
        doc = tools::textToPdf(md->text(), QFont("Arial", 12), paperSize("A4"), 56);
    }
    if (!doc) {
        QMessageBox::information(this, tr("PDF from clipboard"), tr("The clipboard contains no text or image."));
        return;
    }
    doc->setModified(true);
    addTab(new DocumentTab(std::move(doc), this));
}

void MainWindow::combineFiles() {
    QStringList initial;
    for (int i = 0; i < m_tabs->count(); ++i)
        if (auto* t = qobject_cast<DocumentTab*>(m_tabs->widget(i)); t && !t->doc()->filePath().isEmpty() && !t->doc()->isEncrypted())
            initial << t->doc()->filePath();
    MergeDialog d(initial.size() > 1 ? initial : QStringList(), this);
    if (d.exec() != QDialog::Accepted) return;
    QStringList files = d.files();
    if (files.isEmpty()) return;
    auto out = PdfDocument::createEmpty();
    QApplication::setOverrideCursor(Qt::WaitCursor);
    for (const QString& f : files) {
        std::unique_ptr<PdfDocument> src;
        if (f.endsWith(".pdf", Qt::CaseInsensitive)) {
            QApplication::restoreOverrideCursor();
            QString err;
            src = DocumentTab::openDocument(f, this, &err);
            QApplication::setOverrideCursor(Qt::WaitCursor);
            if (!src) continue;
        } else {
            QString err;
            src = tools::imagesToPdf({f}, paperSize("A4"), 18, &err);
            if (!src) continue;
        }
        QList<int> all;
        for (int i = 0; i < src->pageCount(); ++i) all << i;
        out->importPages(*src, all, out->pageCount());
    }
    QApplication::restoreOverrideCursor();
    if (out->pageCount() == 0) return;
    out->setModified(true);
    addTab(new DocumentTab(std::move(out), this));
}

bool MainWindow::closeTab(int index) {
    if (auto* w = qobject_cast<WriterWindow*>(m_tabs->widget(index))) {
        m_tabs->setCurrentIndex(index);
        if (!w->close()) return false;  // (it asks whether to save)
        if (const int i = m_tabs->indexOf(w); i >= 0) m_tabs->removeTab(i);
        updateActions();
        return true;
    }
    auto* t = qobject_cast<DocumentTab*>(m_tabs->widget(index));
    if (!t) return true;
    m_tabs->setCurrentIndex(index);
    if (!t->maybeSave()) return false;
    m_tabs->removeTab(index);
    t->deleteLater();
    updateActions();
    return true;
}

void MainWindow::preferences() {
    PreferencesDialog d(this);
    if (d.exec() != QDialog::Accepted) return;
    for (int i = 0; i < m_tabs->count(); ++i)
        if (auto* t = qobject_cast<DocumentTab*>(m_tabs->widget(i))) {
            t->doc()->setAuthor(Settings::instance().author());
            t->doc()->setFormHighlight(Settings::instance().highlightForms());
            t->view()->refresh();
        }
    if (d.languageChanged() &&
        QMessageBox::question(this, QStringLiteral("Yeria"), tr("Restart Yeria now to change the language?")) == QMessageBox::Yes) {
        QStringList files;
        for (int i = 0; i < m_tabs->count(); ++i)
            if (auto* t = qobject_cast<DocumentTab*>(m_tabs->widget(i)); t && !t->doc()->filePath().isEmpty()) files << t->doc()->filePath();
        if (close()) QProcess::startDetached(QCoreApplication::applicationFilePath(), files);
    }
}

void MainWindow::mcpSetup() {
    const QString cli = QDir::toNativeSeparators(QCoreApplication::applicationDirPath() + "/yeria-cli.exe");
    const QString docs = QDir::toNativeSeparators(QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation));
    const QString desktop = QDir::toNativeSeparators(QStandardPaths::writableLocation(QStandardPaths::DesktopLocation));
    const QString downloads = QDir::toNativeSeparators(QStandardPaths::writableLocation(QStandardPaths::DownloadLocation));
    const QJsonObject server{{"command", cli}, {"args", QJsonArray{"mcp", "--root", docs, "--root", desktop, "--root", downloads}}};
    const QJsonObject snippet{{"mcpServers", QJsonObject{{"yeria", server}}}};
    const QString home = QDir::homePath();
    const QString appData = qEnvironmentVariable("APPDATA");

    // the AI programs that take Yeria the same way (an "mcpServers" list in their settings file)
    struct App {
        QString name, config, folder;  // folder: exists when the program is installed
    };
    QString claudeDesktop = QDir(appData).filePath("Claude/claude_desktop_config.json");
    {  // Claude from the Microsoft Store keeps its settings in its own package folder
        QDir pk(QDir(qEnvironmentVariable("LOCALAPPDATA")).filePath("Packages"));
        const QStringList store = pk.entryList({"Claude_*"}, QDir::Dirs);
        if (!QFileInfo::exists(QFileInfo(claudeDesktop).absolutePath()) && !store.isEmpty())
            claudeDesktop = pk.filePath(store.first() + "/LocalCache/Roaming/Claude/claude_desktop_config.json");
    }
    const QVector<App> apps = {
        {QStringLiteral("Claude Desktop"), claudeDesktop, QFileInfo(claudeDesktop).absolutePath()},
        {QStringLiteral("Google Antigravity"), QDir(home).filePath(".gemini/antigravity/mcp_config.json"), QDir(home).filePath(".gemini/antigravity")},
        {QStringLiteral("Gemini CLI"), QDir(home).filePath(".gemini/settings.json"), QDir(home).filePath(".gemini")},
        {QStringLiteral("Cursor"), QDir(home).filePath(".cursor/mcp.json"), QDir(home).filePath(".cursor")},
        {QStringLiteral("Windsurf"), QDir(home).filePath(".codeium/windsurf/mcp_config.json"), QDir(home).filePath(".codeium/windsurf")},
    };
    auto readCfg = [](const QString& path, QJsonObject* cfg) {
        QFile f(path);
        if (!f.exists()) return true;
        if (!f.open(QIODevice::ReadOnly)) return false;
        const QByteArray bytes = f.readAll();
        if (bytes.trimmed().isEmpty()) return true;
        QJsonParseError pe;
        const QJsonDocument jd = QJsonDocument::fromJson(bytes, &pe);
        if (pe.error != QJsonParseError::NoError || !jd.isObject()) return false;
        *cfg = jd.object();
        return true;
    };
    auto connected = [&](const QString& path) {
        QJsonObject cfg;
        return readCfg(path, &cfg) && cfg.value("mcpServers").toObject().contains("yeria");
    };

    QDialog d(this);
    d.setWindowTitle(tr("Connect AI programs to Yeria"));
    auto* lay = new QVBoxLayout(&d);
    auto* info = new QLabel(tr("<p><b>What is this?</b> AI programs such as Claude, Gemini (Antigravity) or Cursor can read, search, "
                               "merge, split, sign-check and convert your PDFs with Yeria's tools, when you ask them to.</p>"
                               "<p>Click <b>Connect</b> next to your program, then close it and open it again. That is all: nothing has to "
                               "keep running, the AI program opens Yeria by itself when it needs it.</p>"
                               "<p>For safety Yeria only reaches your Documents, Desktop and Downloads folders, never changes the original "
                               "files, and cannot sign in your name.</p>"),
                            &d);
    info->setWordWrap(true);
    info->setTextFormat(Qt::RichText);
    lay->addWidget(info);
    auto* grid = new QGridLayout;
    lay->addLayout(grid);
    int row = 0;
    for (const App& app : apps) {
        auto* name = new QLabel(QStringLiteral("<b>%1</b>").arg(app.name), &d);
        auto* state = new QLabel(&d);
        auto* btn = new QPushButton(&d);
        btn->setMinimumHeight(30);
        auto refresh = [=] {
            const bool installed = QFileInfo::exists(app.folder);
            const bool on = connected(app.config);
            state->setText(on ? tr("Connected") : installed ? tr("Installed, not connected") : tr("Not installed on this computer"));
            btn->setText(on ? tr("Disconnect") : tr("Connect"));
            btn->setEnabled(installed || on);
        };
        refresh();
        connect(btn, &QPushButton::clicked, &d, [=, &d] {
            QJsonObject cfg;
            if (!readCfg(app.config, &cfg)) {
                QMessageBox::warning(&d, d.windowTitle(), tr("The settings file of %1 could not be read, so it was not changed:\n%2").arg(app.name, shownPath(app.config)));
                return;
            }
            QJsonObject servers = cfg.value("mcpServers").toObject();
            const bool on = servers.contains("yeria");
            if (on) servers.remove("yeria");
            else servers["yeria"] = server;
            cfg["mcpServers"] = servers;
            QDir().mkpath(QFileInfo(app.config).absolutePath());
            QSaveFile out(app.config);
            const QByteArray bytes = QJsonDocument(cfg).toJson();
            if (out.open(QIODevice::WriteOnly) && out.write(bytes) == bytes.size() && out.commit())
                QMessageBox::information(&d, d.windowTitle(), on ? tr("%1 is no longer connected to Yeria.").arg(app.name)
                                                                 : tr("Done. Close %1 and open it again; then ask it, for example: \"merge the PDFs in my Downloads folder\".").arg(app.name));
            else
                QMessageBox::warning(&d, d.windowTitle(), out.errorString());
            refresh();
        });
        grid->addWidget(name, row, 0);
        grid->addWidget(state, row, 1);
        grid->addWidget(btn, row, 2);
        ++row;
    }
    // Claude Code takes it with a command of its own
    {
        const QString claude = QStandardPaths::findExecutable(QStringLiteral("claude"));
        auto* name = new QLabel(QStringLiteral("<b>Claude Code</b>"), &d);
        auto* state = new QLabel(claude.isEmpty() ? tr("Not installed on this computer") : tr("Installed"), &d);
        auto* btn = new QPushButton(tr("Connect"), &d);
        btn->setMinimumHeight(30);
        btn->setEnabled(!claude.isEmpty());
        connect(btn, &QPushButton::clicked, &d, [=, &d] {
            QProcess pr;
            pr.start(claude, {"mcp", "add", "--scope", "user", "yeria", "--", cli, "mcp", "--root", docs, "--root", desktop, "--root", downloads});
            const bool ok = pr.waitForFinished(30000) && pr.exitCode() == 0;
            if (ok) state->setText(tr("Connected"));
            QMessageBox::information(&d, d.windowTitle(), ok ? tr("Done. Claude Code can use Yeria in new sessions.")
                                                             : tr("Claude Code did not take it:\n%1").arg(QString::fromLocal8Bit(pr.readAllStandardError() + pr.readAllStandardOutput()).trimmed()));
        });
        grid->addWidget(name, row, 0);
        grid->addWidget(state, row, 1);
        grid->addWidget(btn, row, 2);
    }
    // the details, for another program or for people who know
    auto* more = new QPushButton(tr("Technical details (for another program)"), &d);
    more->setCheckable(true);
    more->setFlat(true);
    lay->addWidget(more, 0, Qt::AlignLeading);
    auto* details = new QWidget(&d);
    auto* dl = new QVBoxLayout(details);
    dl->setContentsMargins(0, 0, 0, 0);
    auto* expl = new QLabel(tr("Programs that take MCP servers need these lines in their settings (\"mcpServers\"):"), details);
    expl->setWordWrap(true);
    dl->addWidget(expl);
    auto* text = new QPlainTextEdit(QString::fromUtf8(QJsonDocument(snippet).toJson()), details);
    text->setLayoutDirection(Qt::LeftToRight);
    text->setReadOnly(true);
    dl->addWidget(text);
    auto* copy = new QPushButton(tr("Copy"), details);
    connect(copy, &QPushButton::clicked, &d, [text] { QApplication::clipboard()->setText(text->toPlainText()); });
    dl->addWidget(copy, 0, Qt::AlignLeading);
    details->hide();
    connect(more, &QPushButton::toggled, details, &QWidget::setVisible);
    lay->addWidget(details);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Close, &d);
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    lay->addWidget(bb);
    d.resize(640, 460);
    d.exec();
}

// ------------------------------------------------------------------ events
void MainWindow::closeEvent(QCloseEvent* e) {
    QStringList session;
    for (int i = 0; i < m_tabs->count(); ++i)
        if (auto* t = qobject_cast<DocumentTab*>(m_tabs->widget(i)); t && !t->doc()->filePath().isEmpty()) session << t->doc()->filePath();
    while (m_tabs->count() > 1) {  // (the home page stays)
        if (!closeTab(m_tabs->count() - 1)) {
            e->ignore();
            return;
        }
    }
    Settings::instance().setSessionFiles(session);
    Recovery::instance().finish();
    Settings::instance().setWindowGeometry(saveGeometry());
    Settings::instance().setWindowState(saveState());
    e->accept();
}

void MainWindow::dragEnterEvent(QDragEnterEvent* e) {
    if (e->mimeData()->hasUrls()) e->acceptProposedAction();
}

void MainWindow::dropEvent(QDropEvent* e) {
    QStringList files;
    for (const QUrl& u : e->mimeData()->urls())
        if (u.isLocalFile()) files << u.toLocalFile();
    if (!files.isEmpty()) {
        e->acceptProposedAction();
        openFiles(files);
    }
}

void MainWindow::changeEvent(QEvent* e) {
    QMainWindow::changeEvent(e);
    if (e->type() == QEvent::PaletteChange || e->type() == QEvent::ThemeChange) {
        for (QWidget* w : findChildren<QWidget*>()) w->update();
    }
}

}  // namespace yeria
