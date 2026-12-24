#include "ui/SendCheckDialog.h"
#include "ui/DetailsDialog.h"
#include "ui/DocumentTab.h"
#include "app/SendMail.h"
#include "app/Speech.h"
#include "app/ShownPath.h"

#include "app/Icons.h"
#include "app/Settings.h"
#include "app/Shortcuts.h"
#include "core/Compose.h"
#include "core/PreSend.h"
#include "core/FormDetect.h"
#include "core/Layout.h"
#include "core/Exporter.h"
#include "core/Ocr.h"
#include "core/PdfA.h"
#include "core/QpdfTools.h"
#include "core/Redactor.h"
#include "core/Signer.h"
#include "core/Tools.h"
#include "ui/AiAssistant.h"
#include "core/Accessibility.h"
#include "ui/AccessibilityDialog.h"
#include "ui/Dialogs.h"
#include "ui/ReaderView.h"
#include "ui/CommentsPanel.h"
#include "ui/Panels.h"
#include "ui/SignDialog.h"
#include "ui/StampDialog.h"

#include <QApplication>
#include <QSlider>
#include <QDialog>
#include <QStandardPaths>
#include <QCheckBox>
#include <QClipboard>
#include <QColorDialog>
#include <QFile>
#include <QFileDialog>
#include <QFileSystemWatcher>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QImageReader>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPageRanges>
#include <QPainter>
#include <QPrintDialog>
#include <QPrinter>
#include <QProgressDialog>
#include <QProcess>
#include <QPushButton>
#include <QSaveFile>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QtConcurrent>
#include <QDateTime>
#include <QSet>
#include <QSettings>
#include <QShortcut>
#include <QSplitter>
#include <QTabBar>
#include <QTabWidget>
#include <QTimer>
#include <tuple>
#include <QToolButton>
#include <QVBoxLayout>
#include <QtConcurrent/QtConcurrentRun>

#include <fpdf_annot.h>

namespace yeria {

// PDF permission bits (PDF 32000-1, table 22)
static constexpr unsigned long kPermPrint = 1u << 2;
static constexpr unsigned long kPermModify = 1u << 3;
static constexpr unsigned long kPermFill = (1u << 8) | (1u << 5) | (1u << 3);  // any of them
static constexpr unsigned long kPermCopy = 1u << 4;
static constexpr unsigned long kPermAnnotate = 1u << 5;
static constexpr unsigned long kPermAssemble = 1u << 10;

DocumentTab* DocumentTab::openFile(const QString& path, QWidget* parent, QString* error) {
    auto doc = openDocument(path, parent, error);
    return doc ? new DocumentTab(std::move(doc), parent) : nullptr;
}

std::unique_ptr<PdfDocument> DocumentTab::openDocument(const QString& path, QWidget* parent, QString* error) {
    QByteArray password;
    PdfDocument::OpenStatus st;
    auto doc = PdfDocument::open(path, password, &st);
    int attempts = 0;
    while (!doc && st == PdfDocument::OpenStatus::PasswordRequired && attempts < 5) {
        bool ok;
        QString pw = askPassword(parent, QFileInfo(path).fileName(), attempts > 0, &ok);
        if (!ok) return nullptr;
        password = pw.toUtf8();
        doc = PdfDocument::open(path, password, &st);
        ++attempts;
    }
    if (!doc) {
        if (error) {
            switch (st) {
            case PdfDocument::OpenStatus::FileError: *error = tr("The file could not be opened."); break;
            case PdfDocument::OpenStatus::FormatError: *error = tr("The file is not a PDF or is damaged."); break;
            case PdfDocument::OpenStatus::SecurityError: *error = tr("The document uses an unsupported security method."); break;
            case PdfDocument::OpenStatus::PasswordRequired: *error = tr("Incorrect password."); break;
            default: *error = tr("Unknown error."); break;
            }
        }
        return nullptr;
    }
    return doc;
}

DocumentTab::DocumentTab(std::unique_ptr<PdfDocument> doc, QWidget* parent) : QWidget(parent), m_doc(std::move(doc)) {
    m_doc->setAuthor(Settings::instance().author());
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(0);

    // ---- info bar
    m_infoBar = new QWidget(this);
    m_infoBar->setAutoFillBackground(true);
    m_infoBar->setObjectName("infoBar");
    auto* il = new QHBoxLayout(m_infoBar);
    il->setContentsMargins(8, 4, 8, 4);
    m_infoText = new QLabel(m_infoBar);
    m_infoText->setWordWrap(true);
    m_infoAction1 = new QPushButton(m_infoBar);
    m_infoAction2 = new QPushButton(m_infoBar);
    il->addWidget(m_infoText, 1);
    il->addWidget(m_infoAction1);
    il->addWidget(m_infoAction2);
    m_infoBar->hide();
    lay->addWidget(m_infoBar);

    // ---- search bar
    m_searchBar = new QWidget(this);
    auto* sl = new QHBoxLayout(m_searchBar);
    sl->setContentsMargins(6, 3, 6, 3);
    m_searchEdit = new QLineEdit(m_searchBar);
    m_searchEdit->setPlaceholderText(tr("Find in document"));
    m_searchEdit->setClearButtonEnabled(true);
    auto* prev = new QToolButton(m_searchBar);
    prev->setIcon(Icons::get("chevron-up"));
    prev->setToolTip(tr("Previous (Shift+F3)"));
    auto* next = new QToolButton(m_searchBar);
    next->setIcon(Icons::get("chevron-down"));
    next->setToolTip(tr("Next (F3)"));
    m_matchCase = new QCheckBox(tr("Match case"), m_searchBar);
    m_wholeWord = new QCheckBox(tr("Whole words"), m_searchBar);
    m_searchStatus = new QLabel(m_searchBar);
    auto* close = new QToolButton(m_searchBar);
    close->setIcon(Icons::get("x"));
    close->setAutoRaise(true);
    sl->addWidget(m_searchEdit, 1);
    sl->addWidget(prev);
    sl->addWidget(next);
    sl->addWidget(m_matchCase);
    sl->addWidget(m_wholeWord);
    sl->addWidget(m_searchStatus);
    sl->addWidget(close);
    m_searchBar->hide();
    lay->addWidget(m_searchBar);
    connect(m_searchEdit, &QLineEdit::returnPressed, this, [this] {
        if (QApplication::keyboardModifiers() & Qt::ShiftModifier) findPrev();
        else findNext();
    });
    connect(next, &QToolButton::clicked, this, &DocumentTab::findNext);
    connect(prev, &QToolButton::clicked, this, &DocumentTab::findPrev);
    connect(m_matchCase, &QCheckBox::toggled, this, [this] { m_lastQuery.clear(); });
    connect(m_wholeWord, &QCheckBox::toggled, this, [this] { m_lastQuery.clear(); });
    connect(close, &QToolButton::clicked, this, [this] {
        m_searchBar->hide();
        m_hits.clear();
        m_view->setSearchHits({}, -1);
        m_view->setFocus();
    });
    auto* esc = new QShortcut(QKeySequence(Qt::Key_Escape), m_searchEdit, nullptr, nullptr, Qt::WidgetShortcut);
    connect(esc, &QShortcut::activated, close, &QToolButton::click);
    connect(&m_searchWatcher, &QFutureWatcher<QVector<SearchHit>>::finished, this, [this] {
        m_hits = m_searchWatcher.result();
        m_hitIndex = -1;
        // start from the current page
        for (int i = 0; i < m_hits.size(); ++i)
            if (m_hits[i].page >= m_view->currentPage()) {
                m_hitIndex = i;
                break;
            }
        if (m_hitIndex < 0 && !m_hits.isEmpty()) m_hitIndex = 0;
        m_view->setSearchHits(m_hits, m_hitIndex);
        m_searchStatus->setText(m_hits.isEmpty() ? tr("Not found") : tr("%1 of %2").arg(m_hitIndex + 1).arg(m_hits.size()));
        QApplication::restoreOverrideCursor();
    });

    // ---- main area
    m_splitter = new QSplitter(Qt::Horizontal, this);
    m_sidebar = new QTabWidget(m_splitter);
    m_sidebar->setDocumentMode(true);
    m_sidebar->setTabPosition(QTabWidget::North);
    m_thumbs = new ThumbnailPanel(m_sidebar);
    m_outline = new OutlinePanel(m_sidebar);
    m_annots = new CommentsPanel(m_sidebar);
    m_annots->setMayChange([this] { return checkPermission(kPermAnnotate, tr("add comments")); });
    m_attachments = new AttachmentPanel(m_sidebar);
    m_signatures = new SignaturePanel(m_sidebar);
    m_ai = new AiAssistant(m_sidebar);
    m_sidebar->addTab(m_thumbs, Icons::get("layout-grid"), QString());
    m_sidebar->addTab(m_outline, Icons::get("bookmark"), QString());
    m_sidebar->addTab(m_annots, Icons::get("message"), QString());
    m_sidebar->addTab(m_attachments, Icons::get("paperclip"), QString());
    m_sidebar->addTab(m_signatures, Icons::get("certificate"), QString());
    m_sidebar->addTab(m_ai, Icons::get("robot"), QString());
    m_sidebar->setTabToolTip(0, tr("Pages"));
    m_sidebar->setTabToolTip(1, tr("Bookmarks"));
    m_sidebar->setTabToolTip(2, tr("Comments"));
    m_sidebar->setTabToolTip(3, tr("Attachments"));
    m_sidebar->setTabToolTip(4, tr("Signatures"));
    m_sidebar->setTabToolTip(5, tr("AI assistant (local)"));
    // the tabs show only icons: their names for screen readers are the tool tips
    for (int i = 0; i < m_sidebar->count(); ++i) m_sidebar->tabBar()->setAccessibleTabName(i, m_sidebar->tabToolTip(i));
    m_sidebar->setAccessibleName(tr("Side panel"));
    m_thumbs->setAccessibleName(tr("Pages"));
    m_annots->setAccessibleName(tr("Comments"));
    m_view = new PdfView(m_splitter);
    m_view->setAccessibleName(tr("Document"));
    m_splitter->addWidget(m_sidebar);
    m_splitter->addWidget(m_view);
    m_splitter->setStretchFactor(1, 1);
    m_reader = new ReaderView(m_splitter);
    m_reader->hide();
    m_splitter->addWidget(m_reader);
    m_splitter->setStretchFactor(2, 1);
    connect(m_reader, &ReaderView::closeRequested, this, [this] {
        setReadingView(false);
        emit stateChanged();
    });
    m_splitter->setCollapsible(1, false);
    m_sidebar->tabBar()->setUsesScrollButtons(false);
    m_sidebar->tabBar()->setExpanding(true);
    m_sidebar->setIconSize(QSize(18, 18));
    // Icon-only tabs: keep them compact so all six fit, and never let the
    // sidebar shrink below the width of the tab row (tabs would be clipped).
    m_sidebar->tabBar()->setStyleSheet(QStringLiteral(
        "QTabBar::tab { min-width: 24px; padding: 5px 2px; margin: 0px; border: none;"
        " border-bottom: 2px solid transparent; background: transparent; }"
        "QTabBar::tab:hover { background: palette(midlight); }"
        "QTabBar::tab:selected { border-bottom: 2px solid palette(highlight); }"));
    m_sidebar->setMinimumWidth(qMax(150, m_sidebar->tabBar()->minimumSizeHint().width() + 4));
    {
        int w = Settings::instance().raw().value("ui/sidebarWidth", 250).toInt();
        m_splitter->setSizes({w, 1000});
        connect(m_splitter, &QSplitter::splitterMoved, this, [this] {
            if (m_sidebar->isVisible()) Settings::instance().raw().setValue("ui/sidebarWidth", m_splitter->sizes().value(0));
        });
    }
    // a button at the end of the panel's tabs hides it; a narrow strip at the edge of the window brings it back
    m_hidePanel = new QToolButton(m_sidebar);
    m_hidePanel->setAutoRaise(true);
    m_hidePanel->setIconSize(QSize(18, 18));
    m_hidePanel->setFixedWidth(26);
    m_sidebar->setCornerWidget(m_hidePanel, Qt::TopRightCorner);
    connect(m_hidePanel, &QToolButton::clicked, this, [this] {
        setSidebarVisible(false);
        m_view->setFocus();
        emit stateChanged();
    });
    m_showPanel = new QToolButton(this);
    m_showPanel->setIconSize(QSize(18, 18));
    m_showPanel->setFixedWidth(24);
    m_showPanel->setStyleSheet(QStringLiteral("QToolButton { border: 1px solid palette(mid); background: palette(button); }"
                                              "QToolButton:hover, QToolButton:focus { background: palette(highlight); }"));
    m_showPanel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);
    connect(m_showPanel, &QToolButton::clicked, this, [this] {
        setSidebarVisible(true);
        emit stateChanged();
    });
    m_sidebar->setMinimumWidth(m_sidebar->minimumWidth() + m_hidePanel->sizeHint().width());
    auto* row = new QHBoxLayout;
    row->setSpacing(0);
    row->addWidget(m_showPanel);
    row->addWidget(m_splitter, 1);
    lay->addLayout(row, 1);
    m_sidebar->setVisible(Settings::instance().raw().value(QStringLiteral("ui/sidebar"), true).toBool());
    panelButtons();

    m_view->setDocument(m_doc.get());
    m_thumbs->setDocument(m_doc.get());
    m_outline->setDocument(m_doc.get());
    m_annots->setDocument(m_doc.get());
    m_attachments->setDocument(m_doc.get());
    m_signatures->setDocument(m_doc.get());
    m_ai->setDocument(m_doc.get());
    m_ai->setSelectionProvider([this] { return m_view->selectedText(); });
    if (!m_outline->isEmpty()) m_sidebar->setCurrentIndex(1);
    if (m_doc->signatureCount() > 0) m_sidebar->setCurrentIndex(4);

    // ---- wiring
    connect(m_view, &PdfView::currentPageChanged, this, [this](int p) {
        m_thumbs->setCurrentPage(p);
        emit pageInfoChanged(p, m_doc->pageCount());
    });
    connect(m_view, &PdfView::zoomChanged, this, &DocumentTab::zoomInfoChanged);
    connect(m_view, &PdfView::statusMessage, this, &DocumentTab::statusMessage);
    connect(m_view, &PdfView::selectionChanged, this, &DocumentTab::stateChanged);
    connect(m_view, &PdfView::requestTextBox, this, &DocumentTab::onRequestTextBox);
    connect(m_view, &PdfView::scannedPageEdit, this, &DocumentTab::scannedPageEdit);
    connect(m_view, &PdfView::requestImage, this, &DocumentTab::onRequestImage);
    connect(m_view, &PdfView::toolChanged, this, [this] {
        if (m_view->tool() != PdfView::Tool::Image) m_pendingSignature = QImage();
    });
    connect(m_view, &PdfView::requestNote, this, &DocumentTab::onRequestNote);
    connect(m_view, &PdfView::requestSignature, this, &DocumentTab::onRequestSignature);
    connect(m_view, &PdfView::requestCrop, this, &DocumentTab::onRequestCrop);
    connect(m_view, &PdfView::requestSnapshot, this, &DocumentTab::onRequestSnapshot);
    connect(m_view, &PdfView::requestFormField, this, &DocumentTab::onRequestFormField);
    connect(m_view, &PdfView::formFieldClicked, this, &DocumentTab::onFormFieldClicked);
    connect(m_view, &PdfView::annotationActivated, this, &DocumentTab::onAnnotationActivated);
    connect(m_view, &PdfView::annotationGeometryRequested, this, &DocumentTab::onAnnotationGeometry);
    connect(m_view, &PdfView::annotationTurnRequested, this, [this](int page, int index, double deg) {
        if (!checkPermission(kPermAnnotate, tr("add comments"))) return;
        const int again = tools::turnLayer(*m_doc, page, index, deg);
        if (again >= 0) m_view->selectAnnotation(page, again);
    });
    connect(m_view, &PdfView::textBoxCommitted, this, &DocumentTab::onTextBoxCommitted);
    connect(m_view, &PdfView::contextMenuRequestedAt, this, &DocumentTab::onContextMenu);
    connect(m_view, &PdfView::redactionMarksChanged, this, &DocumentTab::updateInfoBar);
    connect(m_thumbs, &ThumbnailPanel::pageActivated, m_view, [this](int p) { m_view->goToPage(p); });
    connect(m_outline, &OutlinePanel::pageActivated, m_view, [this](int p, double top) {
        // a bookmark to a place on the page: that place near the top of the window
        const double h = m_doc->pageSize(p).height();
        m_view->goToPage(p, top >= 0 && top <= h ? h - top : -1);
    });
    m_outline->setPlaceProvider([this](int* page, double* top, QString* name) {
        *page = m_view->currentPage();
        const double y = m_view->viewTopPt();
        *top = y > 1 ? std::max(0.0, m_doc->pageSize(*page).height() - y) : -1;
        *name = m_view->selectedText().section(QLatin1Char('\n'), 0, 0).simplified();
    });
    connect(m_outline, &OutlinePanel::outlineEdited, this, [this](const QVector<OutlineNode>& outline, const QString& label) {
        if (!checkPermission(kPermModify, tr("edit the document"))) {
            m_outline->setDocument(m_doc.get());  // back to what the document has
            return;
        }
        const auto r = access::setOutline(m_doc->saveToBytes(), m_doc->password(), outline);
        if (!r.ok()) {
            QMessageBox::warning(this, label, r.error);
            return;
        }
        applyBytes(r.data, label);
    });
    connect(m_annots, &CommentsPanel::placeRequested, m_view, [this](int page, const QRectF& rect, int index) {
        m_view->showPlace(page, rect);
        m_view->selectAnnotation(page, index);
    });
    connect(m_annots, &CommentsPanel::layerActivated, this, &DocumentTab::onAnnotationActivated);
    connect(m_annots, &CommentsPanel::pendingChanged, m_view, &PdfView::setPendingMark);
    connect(m_annots, &CommentsPanel::finished, m_view, [this] { m_view->setFocus(); });
    connect(m_annots, &CommentsPanel::message, this, &DocumentTab::statusMessage);
    connect(m_view, &PdfView::proofRequested, this, &DocumentTab::onProof);
    connect(m_view, &PdfView::annotationPicked, m_annots, &CommentsPanel::select);
    m_diskTimer = new QTimer(this);
    m_diskTimer->setSingleShot(true);
    m_diskTimer->setInterval(900);  // (the other program may still be writing)
    connect(m_diskTimer, &QTimer::timeout, this, &DocumentTab::checkDisk);
    m_watch = new QFileSystemWatcher(this);
    connect(m_watch, &QFileSystemWatcher::fileChanged, this, [this] {
        m_diskTries = 0;
        m_diskTimer->start();
    });
    rememberDisk();
    connect(m_signatures, &SignaturePanel::pageActivated, m_view, [this](int p) { m_view->goToPage(p); });
    connect(m_signatures, &SignaturePanel::openSignedRevision, this, &DocumentTab::openDataRequested);
    connect(m_signatures, &SignaturePanel::verified, this, &DocumentTab::updateInfoBar);
    connect(m_thumbs, &ThumbnailPanel::requestRotate, this, [this](const QList<int>& p, int q) {
        if (checkPermission(kPermAssemble, tr("rotate pages"))) m_doc->rotatePages(p, q);
    });
    connect(m_thumbs, &ThumbnailPanel::requestDelete, this, [this](const QList<int>& p) {
        if (!checkPermission(kPermAssemble, tr("delete pages"))) return;
        if (p.size() >= m_doc->pageCount()) {
            QMessageBox::warning(this, tr("Delete pages"), tr("A document must keep at least one page."));
            return;
        }
        if (QMessageBox::question(this, tr("Delete pages"), tr("Delete %n page(s)?", "", int(p.size()))) == QMessageBox::Yes) m_doc->deletePages(p);
    });
    connect(m_thumbs, &ThumbnailPanel::requestExtract, this, [this](const QList<int>& p) { extractPagesDialog(p); });
    connect(m_thumbs, &ThumbnailPanel::requestInsertBlank, this, &DocumentTab::insertBlank);
    connect(m_thumbs, &ThumbnailPanel::requestInsertFile, this, &DocumentTab::insertFromFile);
    connect(m_thumbs, &ThumbnailPanel::requestInsertFiles, this, &DocumentTab::insertFiles);
    connect(m_thumbs, &ThumbnailPanel::requestPrint, this, [this](const QList<int>& p) { print(p); });
    connect(m_thumbs, &ThumbnailPanel::requestMove, this, [this](const QList<int>& p, int dest) {
        if (checkPermission(kPermAssemble, tr("move pages"))) m_doc->movePages(p, dest);
    });
    connect(m_doc.get(), &PdfDocument::modifiedChanged, this, &DocumentTab::titleChanged);
    // the first change to a digitally signed document: its signature will not be valid any more (as Acrobat warns)
    connect(m_doc.get(), &PdfDocument::modifiedChanged, this, [this](bool modified) {
        if (!modified || m_signedAsked || m_doc->signatureCount() == 0) return;
        m_signedAsked = true;
        QTimer::singleShot(0, this, [this] {  // after the change is done
            QMessageBox box(QMessageBox::Warning, tr("A signed document"),
                            tr("This document is digitally signed. Changing it cancels the signature: whoever gets the "
                               "document will see that it was changed after it was signed."),
                            QMessageBox::NoButton, this);
            box.setInformativeText(tr("Keep the change?"));
            QPushButton* keep = box.addButton(tr("Keep the change"), QMessageBox::AcceptRole);
            QPushButton* undo = box.addButton(tr("Undo the change"), QMessageBox::RejectRole);
            box.setDefaultButton(undo);
            box.exec();
            if (box.clickedButton() != keep) {
                m_doc->undo();
                m_signedAsked = false;  // asked again at the next change
            }
        });
    });
    connect(m_doc.get(), &PdfDocument::historyChanged, this, &DocumentTab::stateChanged);
    connect(m_doc.get(), &PdfDocument::editRefused, this, [this] {
        QMessageBox::information(this, tr("Edit"), tr("This page is built in an unusual way: the change would have spoiled other parts of it, so the page was left as it was. "
                                                      "You can cover the words with the eraser and write over them with \"Add text\"."));
    }, Qt::QueuedConnection);
    connect(m_doc.get(), &PdfDocument::structureChanged, this, [this] {
        emit pageInfoChanged(m_view->currentPage(), m_doc->pageCount());
        m_attachments->rebuild();
    });
    updateInfoBar();
    openAsBook();
    // back to the page where the document was left last time, like Acrobat
    const int lastPage = lastViewedPage(m_doc->filePath());
    if (lastPage > 0 && lastPage < m_doc->pageCount())
        QTimer::singleShot(0, this, [this, lastPage] {
            m_view->goToPage(lastPage);
            emit statusMessage(tr("Back to page %1, where you stopped last time").arg(lastPage + 1));
        });
}

// The page each document was left at (the last 200 documents)
int DocumentTab::lastViewedPage(const QString& path) {
    if (path.isEmpty()) return -1;
    const QVariantMap m = Settings::instance().raw().value(QStringLiteral("view/lastPages")).toMap();
    return m.value(QFileInfo(path).absoluteFilePath().toLower(), -1).toInt();
}

void DocumentTab::rememberViewedPage() {
    if (!m_doc || m_doc->filePath().isEmpty()) return;
    QSettings& s = Settings::instance().raw();
    QVariantMap m = s.value(QStringLiteral("view/lastPages")).toMap();
    QStringList order = s.value(QStringLiteral("view/lastPagesOrder")).toStringList();
    const QString key = QFileInfo(m_doc->filePath()).absoluteFilePath().toLower();
    order.removeAll(key);
    order.append(key);
    m[key] = m_view->currentPage();
    while (order.size() > 200) m.remove(order.takeFirst());
    s.setValue(QStringLiteral("view/lastPages"), m);
    s.setValue(QStringLiteral("view/lastPagesOrder"), order);
}

DocumentTab::~DocumentTab() {
    stopReading();
    rememberViewedPage();
    m_searchWatcher.waitForFinished();
    if (m_reader) m_reader->stop();
}

// ------------------------------------------------------------------ reading view / page colours
void DocumentTab::setReadingView(bool on) {
    if (on == readingView()) return;
    // the two views share one place in the splitter: hand over the width
    QList<int> sizes = m_splitter->sizes();  // sidebar, pages, reading view
    const int width = sizes.value(1) + sizes.value(2);
    if (on) {
        m_reader->setPageColors(m_view->pageColors());
        m_reader->load(m_doc.get(), m_view->currentPage());
        m_view->hide();
        m_reader->show();
        m_splitter->setSizes({sizes.value(0), 0, width});
    } else {
        const int page = m_reader->currentPage();
        m_reader->hide();
        m_view->show();
        m_splitter->setSizes({sizes.value(0), width, 0});
        m_view->goToPage(page);
        m_view->setFocus();
    }
}

bool DocumentTab::readingView() const { return m_reader && m_reader->isVisible(); }

void DocumentTab::setPageColors(int mode) {
    m_view->setPageColors(mode);
    m_reader->setPageColors(mode);
}

QString DocumentTab::title() const { return m_doc->displayName() + (m_doc->isModified() ? QStringLiteral(" *") : QString()); }

void DocumentTab::setSidebarVisible(bool on) {
    m_sidebar->setVisible(on);
    Settings::instance().raw().setValue(QStringLiteral("ui/sidebar"), on);
    panelButtons();
}
bool DocumentTab::sidebarVisible() const { return !m_sidebar->isHidden(); }

void DocumentTab::panelButtons() {
    m_showPanel->setVisible(m_sidebar->isHidden());
    const QString keys = Shortcuts::instance().shownFor(QStringLiteral("view.sidebar"));
    const bool rtl = isRightToLeft();  // the panel is on the right
    for (const auto& [b, icon, name] : {std::tuple<QToolButton*, const char*, QString>{m_hidePanel, rtl ? "chevron-right" : "chevron-left", tr("Hide the side panel")},
                                        {m_showPanel, rtl ? "chevron-left" : "chevron-right", tr("Show the side panel")}}) {
        b->setIcon(Icons::get(QLatin1String(icon)));
        b->setAccessibleName(name);
        b->setToolTip(keys.isEmpty() ? name : QStringLiteral("%1 (%2)").arg(name, keys));
    }
}

// ------------------------------------------------------------------ two pages, as an open book
DocumentTab::PageView DocumentTab::pageView() const {
    if (m_view->layoutMode() != PdfView::LayoutMode::Facing) return PageView::Continuous;
    return m_view->coverAlone() ? PageView::BookWithCover : PageView::Book;
}

void DocumentTab::setPageView(PageView v) {
    if (v == PageView::Continuous) m_view->setLayoutMode(PdfView::LayoutMode::Continuous);
    else {
        if (!m_bookKnown) m_view->setBook(m_doc->book(isRightToLeft()).rtl, false);
        m_bookKnown = true;
        m_view->setBook(m_view->bookRtl(), v == PageView::BookWithCover);
        m_view->setLayoutMode(PdfView::LayoutMode::Facing);
    }
    rememberBook();
    emit statusMessage(v == PageView::Continuous ? tr("One page under another")
                       : v == PageView::Book     ? tr("Two pages side by side")
                                                 : tr("Two pages side by side, the first page alone (cover)"));
    emit stateChanged();
}

void DocumentTab::setBookRtl(bool rtl) {
    m_bookKnown = true;
    m_view->setBook(rtl, m_view->coverAlone());
    m_view->setLayoutMode(PdfView::LayoutMode::Facing);
    rememberBook();
    emit statusMessage(rtl ? tr("A Hebrew book: bound on the right") : tr("A foreign book: bound on the left"));
    emit stateChanged();
}

// "facing,rtl,cover" of the last 200 documents where it was chosen
void DocumentTab::rememberBook() {
    if (m_doc->filePath().isEmpty()) return;
    QSettings& s = Settings::instance().raw();
    QStringList order = s.value(QStringLiteral("view/booksOrder")).toStringList();
    QVariantMap m = s.value(QStringLiteral("view/books")).toMap();
    const QString key = QFileInfo(m_doc->filePath()).absoluteFilePath().toLower();
    order.removeAll(key);
    order.append(key);
    m[key] = QStringLiteral("%1%2%3").arg(int(m_view->layoutMode() == PdfView::LayoutMode::Facing)).arg(int(m_view->bookRtl())).arg(int(m_view->coverAlone()));
    while (order.size() > 200) m.remove(order.takeFirst());
    s.setValue(QStringLiteral("view/books"), m);
    s.setValue(QStringLiteral("view/booksOrder"), order);
}

void DocumentTab::openAsBook() {
    QString was;
    if (!m_doc->filePath().isEmpty())
        was = Settings::instance().raw().value(QStringLiteral("view/books")).toMap().value(QFileInfo(m_doc->filePath()).absoluteFilePath().toLower()).toString();
    if (was.size() == 3) {
        m_bookKnown = was[0] == '1';
        m_view->setBook(was[1] == '1', was[2] == '1');
        if (was[0] == '1') m_view->setLayoutMode(PdfView::LayoutMode::Facing);
        return;
    }
    const PdfDocument::Book b = m_doc->book(isRightToLeft());
    m_bookKnown = true;
    m_view->setBook(b.rtl, b.cover);
    if (b.twoPages && m_doc->pageCount() > 1) m_view->setLayoutMode(PdfView::LayoutMode::Facing);
}
void DocumentTab::showSidebarPage(int index) {
    m_sidebar->show();
    panelButtons();
    m_sidebar->setCurrentIndex(index);
}

bool DocumentTab::mayCopyOut() { return checkPermission(kPermCopy, tr("copy content")); }

bool DocumentTab::checkPermission(unsigned long bit, const QString& what) {
    if (!m_doc->isEncrypted() || (m_doc->permissions() & bit)) return true;
    QMessageBox::warning(this, tr("Restricted document"),
                         tr("The author of this document does not allow you to %1.\nRemove the security (with the owner password) to make changes.").arg(what));
    return false;
}

// ------------------------------------------------------------------ save
bool DocumentTab::maybeSave() {
    m_annots->commit();  // a comment that is being written
    if (!m_doc->isModified()) return true;
    auto r = QMessageBox::question(this, tr("Unsaved changes"), tr("Save changes to \"%1\"?").arg(m_doc->displayName()),
                                   QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel, QMessageBox::Save);
    if (r == QMessageBox::Cancel) return false;
    if (r == QMessageBox::Discard) return true;
    return save();
}

bool DocumentTab::save() {
    m_annots->commit();
    if (m_doc->filePath().isEmpty()) return saveAs();
    if (!mayOverwrite()) return false;
    QString err;
    if (!m_doc->save(&err)) {
        // most often the file is open in another program, or the folder cannot be written to:
        // say so in plain words and offer to save it somewhere else, so no work is lost
        QMessageBox box(QMessageBox::Warning, tr("Save"),
                        tr("\"%1\" could not be saved. It may be open in another program, or the folder may not allow saving.")
                            .arg(m_doc->displayName()),
                        QMessageBox::NoButton, this);
        box.setInformativeText(tr("Save it under another name or in another folder?"));
        box.setDetailedText(err);
        QPushButton* other = box.addButton(tr("Save as..."), QMessageBox::AcceptRole);
        box.addButton(QMessageBox::Cancel);
        box.setDefaultButton(other);
        box.exec();
        return box.clickedButton() == other && saveAs();
    }
    rememberDisk();
    Settings::instance().addRecentFile(m_doc->filePath());
    emit statusMessage(tr("Saved"));
    emit titleChanged();
    m_signatures->verify();
    return true;
}

bool DocumentTab::saveAs() {
    m_annots->commit();
    QString suggested = m_doc->filePath().isEmpty() ? QDir(Settings::instance().lastDirectory()).filePath(m_doc->displayName() + ".pdf")
                                                    : m_doc->filePath();
    QString path = QFileDialog::getSaveFileName(this, tr("Save as"), suggested, tr("PDF files (*.pdf)"));
    if (path.isEmpty()) return false;
    if (!path.endsWith(".pdf", Qt::CaseInsensitive)) path += ".pdf";
    QString err;
    if (!m_doc->saveAs(path, &err)) {
        QMessageBox::critical(this, tr("Save"), tr("Could not save the file:\n%1").arg(err));
        return false;
    }
    Settings::instance().setLastDirectory(QFileInfo(path).absolutePath());
    Settings::instance().addRecentFile(path);
    rememberDisk();
    updateInfoBar();
    emit titleChanged();
    return true;
}

bool DocumentTab::saveCopy() {
    QString path = QFileDialog::getSaveFileName(this, tr("Save a copy"), QFileInfo(m_doc->filePath()).completeBaseName() + tr(" - copy") + ".pdf",
                                                tr("PDF files (*.pdf)"));
    if (path.isEmpty()) return false;
    QSaveFile f(path);
    QByteArray b = m_doc->saveToBytes();
    if (b.isEmpty() || !f.open(QIODevice::WriteOnly) || f.write(b) != b.size() || !f.commit()) {
        QMessageBox::critical(this, tr("Save"), tr("Could not save the file."));
        return false;
    }
    return true;
}

void DocumentTab::addBookmark() {
    // the panel shows, so the new bookmark can be named right away
    m_sidebar->setCurrentWidget(m_outline);
    if (m_splitter->sizes().value(0) == 0) m_splitter->setSizes({220, std::max(400, width() - 220)});
    m_outline->setFocus();
    m_outline->addBookmark();
}

void DocumentTab::saveAsPdfA() {
    const QString title = tr("Save as PDF/A (archive)");
    if (m_doc->isEncrypted()) {  // an archive copy cannot be encrypted
        if (!mayCopyOut()) return;
        if (QMessageBox::question(this, title, tr("This document is protected by a password. An archive copy (PDF/A) cannot have one: anyone will be able to open the copy.\n\nMake it anyway?")) != QMessageBox::Yes) return;
    }
    const QString base = m_doc->filePath().isEmpty() ? m_doc->displayName() : QFileInfo(m_doc->filePath()).completeBaseName();
    // next to the original, like Acrobat
    const QString folder = m_doc->filePath().isEmpty() ? Settings::instance().lastDirectory() : QFileInfo(m_doc->filePath()).absolutePath();
    QString path = QFileDialog::getSaveFileName(this, title, QDir(folder).filePath(base + tr(" - archive") + ".pdf"),
                                                tr("PDF files (*.pdf)"));
    if (path.isEmpty()) return;
    if (!path.endsWith(".pdf", Qt::CaseInsensitive)) path += ".pdf";
    QApplication::setOverrideCursor(Qt::WaitCursor);
    pdfa::Report rep;
    const qpdftools::Result r = pdfa::convert(*m_doc, &rep);
    QApplication::restoreOverrideCursor();
    if (!r.ok()) {
        QMessageBox::critical(this, title, tr("Could not make an archive copy:\n%1").arg(r.error));
        return;
    }
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(r.data) != r.data.size() || !f.commit()) {
        QMessageBox::critical(this, title, tr("Could not save the file."));
        return;
    }
    Settings::instance().setLastDirectory(QFileInfo(path).absolutePath());
    // what was done, in plain words; what could not be done stands out
    QMessageBox box(rep.problems.isEmpty() ? QMessageBox::Information : QMessageBox::Warning, title, QString(), QMessageBox::NoButton, this);
    const QString shown = shownFileAndFolder(path);
    box.setText(rep.problems.isEmpty() ? tr("The archive copy (PDF/A) was saved:\n%1").arg(shown)
                                       : tr("The copy was saved, but some things could not be made fit for an archive:\n%1").arg(shown));
    QString details;
    if (!rep.problems.isEmpty()) details += tr("Could not be fixed:") + QStringLiteral("\n• ") + rep.problems.join(QStringLiteral("\n• ")) + QStringLiteral("\n\n");
    if (!rep.changes.isEmpty()) details += tr("What was done:") + QStringLiteral("\n• ") + rep.changes.join(QStringLiteral("\n• "));
    box.setInformativeText(details);
    QPushButton* open = box.addButton(tr("Open the archive copy"), QMessageBox::AcceptRole);
    QPushButton* showFolder = box.addButton(tr("Show in folder"), QMessageBox::ActionRole);
    box.addButton(QMessageBox::Close);
    box.setDefaultButton(open);
    box.exec();
    if (box.clickedButton() == open) emit openFileRequested(path);
    else if (box.clickedButton() == showFolder)
        QProcess::startDetached(QStringLiteral("explorer.exe"), {QStringLiteral("/select,"), QDir::toNativeSeparators(path)});
}

void DocumentTab::reloadFromDisk() {
    if (m_doc->filePath().isEmpty()) return;
    if (m_doc->isModified() &&
        QMessageBox::question(this, tr("Reload"), tr("Discard your changes and reload the file from disk?")) != QMessageBox::Yes)
        return;
    if (!readAgain()) QMessageBox::warning(this, tr("Reload"), tr("The file could not be opened."));
}

// ------------------------------------------------------------------ changes made to the file by other programs
DocumentTab::DiskState DocumentTab::diskNow() const {
    DiskState d;
    const QFileInfo f(m_doc->filePath());
    if (m_doc->filePath().isEmpty() || !f.exists()) return d;
    d.when = f.lastModified();
    d.size = f.size();
    return d;
}

void DocumentTab::rememberDisk() {
    m_disk = diskNow();
    m_diskNewer = false;
    if (!m_watch) return;
    if (!m_watch->files().isEmpty()) m_watch->removePaths(m_watch->files());
    if (m_disk.size >= 0) m_watch->addPath(m_doc->filePath());
}

bool DocumentTab::readAgain() {
    QFile f(m_doc->filePath());
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QByteArray bytes = f.readAll();
    f.close();
    if (bytes.isEmpty() || !m_doc->reloadFromBytes(bytes)) return false;
    m_doc->forgetHistory();
    m_doc->setModified(false);
    rememberDisk();
    updateInfoBar();
    m_signatures->verify();
    return true;
}

void DocumentTab::checkDisk() {
    if (m_doc->filePath().isEmpty()) return;
    const DiskState now = diskNow();
    if (now == m_disk) return;
    if (now.size < 0) {  // taken away for a moment, while the other program writes it
        if (++m_diskTries < 8) m_diskTimer->start();
        return;
    }
    if (m_watch->files().isEmpty()) m_watch->addPath(m_doc->filePath());  // (a file that was replaced is not watched any more)
    if (m_doc->isModified() || m_view->textBoxOpen()) {
        m_diskNewer = true;
        updateInfoBar();
        return;
    }
    m_annots->commit();
    if (m_doc->isModified()) return checkDisk();
    if (readAgain()) emit statusMessage(tr("Another program changed this file; its new version is shown."));
    else if (++m_diskTries < 8) m_diskTimer->start();
}

// Saving over what another program wrote in the meantime would lose it
bool DocumentTab::mayOverwrite() {
    const DiskState now = diskNow();
    if (now.size < 0 || now == m_disk) return true;
    QMessageBox box(QMessageBox::Warning, tr("Save"),
                    tr("Another program changed \"%1\" after it was opened here (for example, comments were added to it). Saving will lose those changes.").arg(m_doc->displayName()),
                    QMessageBox::NoButton, this);
    QPushButton* other = box.addButton(tr("Save as..."), QMessageBox::AcceptRole);
    QPushButton* over = box.addButton(tr("Save anyway"), QMessageBox::DestructiveRole);
    box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(other);
    box.exec();
    if (box.clickedButton() == other) {
        saveAs();
        return false;
    }
    return box.clickedButton() == over;
}

bool DocumentTab::applyBytes(const QByteArray& bytes, const QString& label, const QByteArray& newPassword) {
    if (bytes.isEmpty()) return false;
    m_doc->checkpoint(label);
    if (!m_doc->reloadFromBytes(bytes, newPassword)) {
        m_doc->undo();
        QMessageBox::critical(this, label, tr("The result could not be loaded."));
        return false;
    }
    m_doc->setModified(true);
    return true;
}

// ------------------------------------------------------------------ info bar
void DocumentTab::updateInfoBar() {
    disconnect(m_infoAction1, nullptr, nullptr, nullptr);
    disconnect(m_infoAction2, nullptr, nullptr, nullptr);
    m_infoAction1->hide();
    m_infoAction2->hide();
    QPalette pal = m_infoBar->palette();
    auto show = [&](const QString& text, const QColor& bg) {
        m_infoText->setText(text);
        QColor c = bg;
        if (palette().color(QPalette::Window).lightness() < 128) c = c.darker(330);
        pal.setColor(QPalette::Window, c);
        m_infoBar->setPalette(pal);
        m_infoBar->show();
    };
    if (m_diskNewer) {
        show(tr("Another program changed this file while it was open here (for example, comments were added to it)."), QColor(255, 240, 205));
        m_infoAction1->setCheckable(false);
        m_infoAction1->setText(tr("Show the new version"));
        m_infoAction1->show();
        connect(m_infoAction1, &QPushButton::clicked, this, &DocumentTab::reloadFromDisk);
        m_infoAction2->setText(tr("Go on with mine"));
        m_infoAction2->show();
        connect(m_infoAction2, &QPushButton::clicked, this, [this] {
            m_diskNewer = false;
            updateInfoBar();
        });
        return;
    }
    int marks = 0;
    for (const auto& v : m_view->redactionMarks()) marks += int(v.size());
    if (marks > 0) {
        show(tr("%n area(s) marked for redaction. Applying removes the content permanently.", "", marks), QColor(255, 225, 225));
        m_infoAction1->setText(tr("Apply redactions"));
        m_infoAction1->show();
        connect(m_infoAction1, &QPushButton::clicked, this, &DocumentTab::applyRedactions);
        m_infoAction2->setText(tr("Clear marks"));
        m_infoAction2->show();
        connect(m_infoAction2, &QPushButton::clicked, m_view, &PdfView::clearRedactionMarks);
        return;
    }
    if (m_doc->signatureCount() > 0) {
        const auto& r = m_signatures->results();
        bool allOk = !r.isEmpty() && std::all_of(r.begin(), r.end(), [](const SignatureStatus& s) { return s.integrityOk && s.certificateTrusted; });
        bool anyBad = std::any_of(r.begin(), r.end(), [](const SignatureStatus& s) { return !s.integrityOk; });
        const bool changed = !r.isEmpty() && std::none_of(r.begin(), r.end(), [](const SignatureStatus& s) { return s.coversWholeDocument; });
        allOk = allOk && !changed;
        show(anyBad ? tr("At least one signature is INVALID.")
             : changed ? tr("This document was changed after it was signed. The signature does not cover the changes.")
             : allOk ? tr("Signed and all signatures are valid.")
                     : tr("This document is signed. Some signatures could not be fully verified."),
             anyBad ? QColor(255, 220, 220) : allOk ? QColor(220, 245, 220) : QColor(255, 245, 205));
        m_infoAction1->setText(tr("Signature panel"));
        m_infoAction1->show();
        connect(m_infoAction1, &QPushButton::clicked, this, [this] { showSidebarPage(4); });
        return;
    }
    const bool written = !m_hideWritten && !compose::sourceOf(*m_doc).isEmpty();
    if (written) {
        m_infoAction2->setText(tr("Go on writing it"));
        m_infoAction2->setToolTip(tr("This document was written in Yeria, and its text can be opened and changed"));
        connect(m_infoAction2, &QPushButton::clicked, this, &DocumentTab::writeRequested);
    }
    if (m_doc->hasForm()) {
        show(tr("This document contains form fields you can fill in."), QColor(225, 235, 255));
        disconnect(m_infoAction2, nullptr, nullptr, nullptr);
        m_infoAction2->setText(tr("Fill in my details..."));
        m_infoAction2->setToolTip(tr("Name, ID number, address and phone: written once, and put into every form"));
        m_infoAction2->show();
        connect(m_infoAction2, &QPushButton::clicked, this, &DocumentTab::fillMyDetails);
        m_infoAction1->setText(m_doc->isEncrypted() && !(m_doc->permissions() & (1 << 8)) ? QString() : tr("Highlight fields"));
        m_infoAction1->setCheckable(true);
        m_infoAction1->setChecked(Settings::instance().highlightForms());
        m_infoAction1->show();
        connect(m_infoAction1, &QPushButton::toggled, this, [this](bool on) {
            m_doc->setFormHighlight(on);
            m_view->refresh();
        });
        return;
    }
    if (m_doc->isEncrypted()) {
        show(tr("This document is protected. Some actions may be restricted by its author."), QColor(255, 245, 205));
        return;
    }
    if (written) {
        show(tr("This document was written in Yeria, and its text can be opened and changed."), QColor(225, 235, 255));
        m_infoAction2->show();
        m_infoAction1->setCheckable(false);
        m_infoAction1->setText(tr("Hide"));
        m_infoAction1->show();
        connect(m_infoAction1, &QPushButton::clicked, this, [this] {
            m_hideWritten = true;
            updateInfoBar();
        });
        return;
    }
    m_infoBar->hide();
}

// ------------------------------------------------------------------ search
void DocumentTab::showSearch() {
    m_searchBar->show();
    QString sel = m_view->selectedText().simplified();
    if (!sel.isEmpty() && sel.size() < 100) m_searchEdit->setText(sel);
    m_searchEdit->setFocus();
    m_searchEdit->selectAll();
}

void DocumentTab::searchFor(const QString& text) {
    showSearch();
    m_searchEdit->setText(text);
    runSearch();
}

void DocumentTab::runSearch() {
    QString q = m_searchEdit->text();
    if (q.isEmpty()) return;
    m_lastQuery = q;
    if (m_searchWatcher.isRunning()) return;
    QApplication::setOverrideCursor(Qt::BusyCursor);
    m_searchStatus->setText(tr("Searching..."));
    PdfDocument* d = m_doc.get();
    bool cs = m_matchCase->isChecked(), ww = m_wholeWord->isChecked();
    m_searchWatcher.setFuture(QtConcurrent::run([d, q, cs, ww] { return d->search(q, cs, ww); }));
}

void DocumentTab::findNext() {
    if (m_searchBar->isHidden()) return showSearch();
    if (m_searchEdit->text() != m_lastQuery) return runSearch();
    if (m_hits.isEmpty()) return;
    m_hitIndex = (m_hitIndex + 1) % m_hits.size();
    m_view->setCurrentHit(m_hitIndex);
    m_searchStatus->setText(tr("%1 of %2").arg(m_hitIndex + 1).arg(m_hits.size()));
}

void DocumentTab::findPrev() {
    if (m_searchBar->isHidden()) return showSearch();
    if (m_searchEdit->text() != m_lastQuery) return runSearch();
    if (m_hits.isEmpty()) return;
    m_hitIndex = (m_hitIndex - 1 + m_hits.size()) % m_hits.size();
    m_view->setCurrentHit(m_hitIndex);
    m_searchStatus->setText(tr("%1 of %2").arg(m_hitIndex + 1).arg(m_hits.size()));
}

// ------------------------------------------------------------------ print / export
void DocumentTab::print(const QList<int>& pagesIn) {
    if (!checkPermission(kPermPrint, tr("print"))) return;
    QPrinter printer(QPrinter::HighResolution);
    printer.setDocName(m_doc->displayName());
    printer.setFromTo(1, m_doc->pageCount());
    QPrintDialog dlg(&printer, this);
    dlg.setOption(QAbstractPrintDialog::PrintCurrentPage, true);
    dlg.setOption(QAbstractPrintDialog::PrintSelection, false);
    if (!pagesIn.isEmpty()) {  // the pages chosen in the thumbnails, exactly (2 and 5, not 2 to 5)
        printer.setPrintRange(QPrinter::PageRange);
        QPageRanges chosen;
        for (int p : pagesIn) chosen.addPage(p + 1);
        printer.setPageRanges(chosen);
    }
    if (dlg.exec() != QDialog::Accepted) return;
    QList<int> pages;
    switch (printer.printRange()) {
    case QPrinter::PageRange: {
        // "1,3,5-7" in the print window: only those pages (not everything from 1 to 7)
        const QList<QPageRanges::Range> ranges = printer.pageRanges().toRangeList();
        if (ranges.isEmpty())
            for (int i = printer.fromPage(); i <= printer.toPage(); ++i) pages << i - 1;
        for (const QPageRanges::Range& r : ranges)
            for (int i = r.from; i <= r.to; ++i)
                if (i >= 1 && i <= m_doc->pageCount()) pages << i - 1;
        break;
    }
    case QPrinter::CurrentPage: pages << m_view->currentPage(); break;
    default:
        for (int i = 0; i < m_doc->pageCount(); ++i) pages << i;
        break;
    }
    const int dpi = std::min(300, printer.resolution());
    QPainter p;
    if (!p.begin(&printer)) {
        QMessageBox::warning(this, tr("Print"), tr("Could not start printing."));
        return;
    }
    QProgressDialog prog(tr("Printing..."), tr("Cancel"), 0, int(pages.size()), this);
    prog.setWindowModality(Qt::WindowModal);
    prog.setMinimumDuration(400);
    for (int i = 0; i < pages.size(); ++i) {
        prog.setValue(i);
        if (prog.wasCanceled()) {
            printer.abort();
            break;
        }
        if (i > 0) printer.newPage();
        QRectF area = printer.pageLayout().paintRectPixels(printer.resolution());
        area.moveTo(0, 0);
        QSizeF ps = m_doc->pageSize(pages[i]);
        bool rotate = (ps.width() > ps.height()) != (area.width() > area.height());
        QSizeF fitted = (rotate ? ps.transposed() : ps).scaled(area.size(), Qt::KeepAspectRatio);
        double scaleToPrinter = fitted.width() / (rotate ? ps.height() : ps.width());
        QImage img = m_doc->render(pages[i], std::min(dpi / 72.0, scaleToPrinter), true);
        p.save();
        QRectF target(area.center() - QPointF(fitted.width() / 2, fitted.height() / 2), fitted);
        if (rotate) {
            p.translate(target.center());
            p.rotate(90);
            p.translate(-target.height() / 2, -target.width() / 2);
            p.drawImage(QRectF(0, 0, target.height(), target.width()), img);
        } else {
            p.drawImage(target, img);
        }
        p.restore();
        QApplication::processEvents();
    }
    p.end();
}

void DocumentTab::exportImages() {
    ExportImagesDialog d(m_doc->pageCount(), m_view->currentPage(), this);
    if (d.exec() != QDialog::Accepted) return;
    QString dir = QFileDialog::getExistingDirectory(this, tr("Choose folder"), Settings::instance().lastDirectory());
    if (dir.isEmpty()) return;
    QProgressDialog prog(tr("Exporting..."), tr("Cancel"), 0, 100, this);
    prog.setWindowModality(Qt::WindowModal);
    QStringList files = exportPagesAsImages(*m_doc, d.pages(), dir, QFileInfo(m_doc->displayName()).completeBaseName(), d.format(), d.dpi(),
                                            d.quality(), [&](int done, int total) {
                                                prog.setMaximum(total);
                                                prog.setValue(done);
                                                QApplication::processEvents();
                                                return !prog.wasCanceled();
                                            });
    emit statusMessage(tr("%n image(s) exported", "", int(files.size())));
}

void DocumentTab::exportText() {
    if (!checkPermission(kPermCopy, tr("copy content"))) return;
    QString path = QFileDialog::getSaveFileName(this, tr("Export text"), QFileInfo(m_doc->displayName()).completeBaseName() + ".txt",
                                                tr("Text files (*.txt)"));
    if (path.isEmpty()) return;
    if (!yeria::exportText(*m_doc, path)) QMessageBox::warning(this, tr("Export"), tr("Could not write the file."));
}

void DocumentTab::exportHtml() {
    if (!checkPermission(kPermCopy, tr("copy content"))) return;
    QString path = QFileDialog::getSaveFileName(this, tr("Export HTML"), QFileInfo(m_doc->displayName()).completeBaseName() + ".html",
                                                tr("Web pages (*.html)"));
    if (path.isEmpty()) return;
    if (!yeria::exportHtml(*m_doc, path)) QMessageBox::warning(this, tr("Export"), tr("Could not write the file."));
}

void DocumentTab::extractImagesAction() {
    if (!checkPermission(kPermCopy, tr("copy content"))) return;
    QString dir = QFileDialog::getExistingDirectory(this, tr("Choose folder"), Settings::instance().lastDirectory());
    if (dir.isEmpty()) return;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    QStringList files = extractImages(*m_doc, dir, QFileInfo(m_doc->displayName()).completeBaseName());
    QApplication::restoreOverrideCursor();
    QMessageBox::information(this, tr("Extract images"), tr("%n image(s) saved.", "", int(files.size())));
}

void DocumentTab::properties() {
    PropertiesDialog d(m_doc.get(), this);
    if (d.exec() != QDialog::Accepted) return;
    auto changed = d.changedInfo();
    if (changed.isEmpty() && !d.removeXmp()) return;
    if (!checkPermission(kPermModify, tr("edit the document"))) return;
    if (m_doc->signatureCount() > 0 &&
        QMessageBox::question(this, tr("Signed document"), tr("Changing the properties rewrites the file and invalidates the existing signatures. Continue?")) !=
            QMessageBox::Yes)
        return;
    auto r = qpdftools::setInfo(m_doc->saveToBytes(), m_doc->password(), changed, d.removeXmp());
    if (!r.ok()) {
        QMessageBox::critical(this, tr("Properties"), r.error);
        return;
    }
    applyBytes(r.data, tr("Document properties"));
}

// ------------------------------------------------------------------ pages
void DocumentTab::rotateCurrent(int q) {
    if (!checkPermission(kPermAssemble, tr("rotate pages"))) return;
    QList<int> sel = m_thumbs->selectedPages();
    if (sel.size() <= 1) sel = {m_view->currentPage()};
    m_doc->rotatePages(sel, q);
}

void DocumentTab::rotatePagesDialog() {
    if (!checkPermission(kPermAssemble, tr("rotate pages"))) return;
    PageRangeDialog d(tr("Rotate pages"), tr("Rotate 90° clockwise:"), m_doc->pageCount(), m_view->currentPage(), this, true);
    if (d.exec() == QDialog::Accepted && !d.pages().isEmpty()) m_doc->rotatePages(d.pages(), 1);
}

void DocumentTab::deletePagesDialog() {
    if (!checkPermission(kPermAssemble, tr("delete pages"))) return;
    PageRangeDialog d(tr("Delete pages"), tr("Pages to delete:"), m_doc->pageCount(), m_view->currentPage(), this);
    if (d.exec() != QDialog::Accepted) return;
    QList<int> p = d.pages();
    if (p.isEmpty()) return;
    if (p.size() >= m_doc->pageCount()) {
        QMessageBox::warning(this, tr("Delete pages"), tr("A document must keep at least one page."));
        return;
    }
    m_doc->deletePages(p);
}

void DocumentTab::insertBlank(int at) {
    if (!checkPermission(kPermAssemble, tr("insert pages"))) return;
    if (at < 0) at = m_view->currentPage() + 1;
    InsertBlankDialog d(m_doc->pageSize(m_view->currentPage()), this);
    if (d.exec() != QDialog::Accepted) return;
    for (int i = 0; i < d.count(); ++i) m_doc->insertBlankPage(at + i, d.pageSize());
    m_view->goToPage(at);
}

void DocumentTab::insertFromFile(int at) {
    if (!checkPermission(kPermAssemble, tr("insert pages"))) return;
    QStringList files = QFileDialog::getOpenFileNames(this, tr("Insert pages from"), Settings::instance().lastDirectory(),
                                                      tr("PDF and images (*.pdf *.png *.jpg *.jpeg *.bmp *.tif *.tiff *.webp)"));
    if (files.isEmpty()) return;
    insertFiles(files, at < 0 ? m_view->currentPage() + 1 : at);
}

void DocumentTab::insertFiles(const QStringList& files, int at) {
    if (!checkPermission(kPermAssemble, tr("insert pages"))) return;
    int pos = at;
    for (const QString& f : files) {
        std::unique_ptr<PdfDocument> src;
        if (f.endsWith(".pdf", Qt::CaseInsensitive)) {
            // only the document: a whole hidden window would start background work (thumbnails,
            // signature checks) on a document that is gone a moment later
            QString err;
            src = openDocument(f, this, &err);
            if (!src) {
                if (!err.isEmpty()) QMessageBox::warning(this, tr("Insert"), QStringLiteral("%1\n%2").arg(shownPath(f), err));
                continue;
            }
        } else {
            QString err;
            src = tools::imagesToPdf({f}, m_doc->pageSize(m_view->currentPage()), 18, &err);
        }
        if (!src) continue;
        QList<int> all;
        for (int i = 0; i < src->pageCount(); ++i) all << i;
        m_doc->importPages(*src, all, pos);
        pos += src->pageCount();
    }
}

void DocumentTab::extractPagesDialog(const QList<int>& preset) {
    if (!checkPermission(kPermCopy, tr("extract pages"))) return;
    QList<int> pages = preset;
    bool deleteAfter = false;
    if (pages.isEmpty()) {
        PageRangeDialog d(tr("Extract pages"), tr("Pages to extract into a new document:"), m_doc->pageCount(), m_view->currentPage(), this);
        auto* del = new QCheckBox(tr("Delete the pages from this document after extracting"));
        d.addCheckBox(del);
        if (d.exec() != QDialog::Accepted) return;
        pages = d.pages();
        deleteAfter = del->isChecked();
    }
    if (pages.isEmpty()) return;
    auto sub = m_doc->extractPages(pages);
    if (!sub) return;
    QString path = QFileDialog::getSaveFileName(this, tr("Save extracted pages"),
                                                QFileInfo(m_doc->displayName()).completeBaseName() + tr(" - pages %1").arg(tools::formatPageRange(pages)) + ".pdf",
                                                tr("PDF files (*.pdf)"));
    if (path.isEmpty()) return;
    QString err;
    if (!sub->saveAs(path, &err)) {
        QMessageBox::critical(this, tr("Extract pages"), err);
        return;
    }
    if (deleteAfter && pages.size() < m_doc->pageCount()) m_doc->deletePages(pages);
    if (QMessageBox::question(this, tr("Extract pages"), tr("Pages saved. Open the new file?")) == QMessageBox::Yes) emit openFileRequested(path);
}

void DocumentTab::splitDialog() {
    if (!checkPermission(kPermCopy, tr("extract pages"))) return;
    SplitDialog d(m_doc->pageCount(), !m_doc->outline().isEmpty(), this);
    if (d.exec() != QDialog::Accepted) return;
    QString dir = QFileDialog::getExistingDirectory(this, tr("Folder for the new files"), QFileInfo(m_doc->filePath()).absolutePath());
    if (dir.isEmpty()) return;
    QString base = QFileInfo(m_doc->displayName()).completeBaseName();
    QApplication::setOverrideCursor(Qt::WaitCursor);
    QStringList files;
    int oversized = 0;
    if (d.mode() == 0) files = splitEvery(*m_doc, d.every(), dir, base);
    else if (d.mode() == 2) files = splitByBookmarks(*m_doc, dir, base);
    else if (d.mode() == 3) files = splitBySize(*m_doc, d.maxBytes(), dir, base, &oversized);
    else {
        bool ok;
        auto ranges = d.ranges(m_doc->pageCount(), &ok);
        if (!ok) {
            QApplication::restoreOverrideCursor();
            QMessageBox::warning(this, tr("Split"), tr("Invalid page ranges."));
            return;
        }
        files = splitRanges(*m_doc, ranges, dir, base);
    }
    QApplication::restoreOverrideCursor();
    QMessageBox::information(this, tr("Split"), tr("%n file(s) created in:\n%1", "", int(files.size())).arg(shownPath(dir)));
    if (oversized > 0)
        QMessageBox::warning(this, tr("Split"),
                             tr("%n page(s) are bigger than the size asked for even alone, so their files are bigger too. "
                                "\"Make the file smaller\" (Tools) can shrink the pictures in them.", "", oversized));
}

void DocumentTab::cropDialog() {
    m_view->setTool(PdfView::Tool::Crop);
    emit statusMessage(tr("Drag a rectangle on the page to crop"));
}

void DocumentTab::nUp() {
    NUpDialog d(this);
    if (d.exec() != QDialog::Accepted) return;
    auto r = QMessageBox::question(this, tr("Pages per sheet"), tr("This replaces the pages of the current document. Continue?"));
    if (r == QMessageBox::Yes) m_doc->nUp(d.cols(), d.rows(), d.sheet());
}

void DocumentTab::makeBooklet() {
    const QString title = tr("Booklet");
    QMessageBox ask(QMessageBox::Question, title,
                    tr("A booklet of %n page(s), to print on both sides of A4 sheets and fold in the middle.", nullptr, m_doc->pageCount()),
                    QMessageBox::NoButton, this);
    ask.setInformativeText(tr("Which side is the binding (the fold) on?"));
    QPushButton* right = ask.addButton(tr("Right - Hebrew"), QMessageBox::AcceptRole);
    QPushButton* left = ask.addButton(tr("Left - English"), QMessageBox::AcceptRole);
    ask.addButton(QMessageBox::Cancel);
    ask.setDefaultButton(access::guessLanguage(*m_doc).startsWith(QLatin1String("en")) ? left : right);
    ask.exec();
    if (ask.clickedButton() != right && ask.clickedButton() != left) return;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    auto doc = m_doc->booklet(ask.clickedButton() == right, QSizeF(842, 595));  // A4 across
    QApplication::restoreOverrideCursor();
    if (!doc) {
        QMessageBox::warning(this, title, tr("The booklet could not be made."));
        return;
    }
    emit openDataRequested(doc->saveToBytes(), tr("%1 - booklet").arg(m_doc->displayName()));
    QMessageBox::information(this, title,
                             tr("The booklet is open in a new tab. To print it: choose printing on both sides, flipped on the short edge; "
                                "then fold the pile in the middle."));
}

void DocumentTab::flatten() {
    if (!checkPermission(kPermModify, tr("edit the document"))) return;
    PageRangeDialog d(tr("Flatten"), tr("Merge form fields and comments into the page content (they can no longer be edited):"),
                      m_doc->pageCount(), m_view->currentPage(), this, true);
    if (d.exec() == QDialog::Accepted && !d.pages().isEmpty()) m_doc->flattenPages(d.pages());
}

void DocumentTab::reversePages() {
    if (!checkPermission(kPermAssemble, tr("move pages"))) return;
    const int n = m_doc->pageCount();
    QList<int> order;
    for (int i = n - 1; i >= 0; --i) order << i;
    auto rev = m_doc->extractPages(order);
    if (rev) applyBytes(rev->saveToBytes(), tr("Reverse page order"));
}

// ------------------------------------------------------------------ content tools
void DocumentTab::addWatermark() {
    if (!checkPermission(kPermModify, tr("edit the document"))) return;
    // a picture of the page for the preview, about 300 pixels high
    const int cur = m_view->currentPage();
    const double h = m_doc->pageSize(cur).height();
    WatermarkDialog d(m_doc->pageCount(), cur, this, m_doc->render(cur, h > 0 ? 300.0 / h : 0.4, false));
    if (d.exec() != QDialog::Accepted) return;
    d.remember();
    auto o = d.options();
    if (o.text.isEmpty() && o.image.isNull()) return;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    // words above the page: a layer that is grabbed, moved, turned and changed; behind the page or
    // a picture: drawn into the page
    if (!o.text.isEmpty() && !o.behind) tools::addWatermarkLayers(*m_doc, o);
    else tools::addWatermark(*m_doc, o);
    QApplication::restoreOverrideCursor();
    if (!o.text.isEmpty() && !o.behind)
        emit statusMessage(tr("The watermark is on the pages. Click it to move, enlarge or turn it; double-click to change its words on all pages."));
}

// Header and footer as Acrobat's edit mode does it: typed on the page, shown on every page.
void DocumentTab::headerFooterOnPage() {
    if (!checkPermission(kPermModify, tr("edit the document"))) return;
    m_repeatNext = true;
    m_view->setTool(PdfView::Tool::TextBox);
    disconnect(m_infoAction1, nullptr, nullptr, nullptr);
    disconnect(m_infoAction2, nullptr, nullptr, nullptr);
    m_infoText->setText(tr("Click at the top of the page (header) or at its bottom (footer) and type. It will be on every page. "
                           "The buttons put in the page number, the number of pages or the date."));
    m_infoAction1->setText(tr("Cancel"));
    m_infoAction1->show();
    m_infoAction2->setText(tr("More settings..."));
    m_infoAction2->show();
    connect(m_infoAction1, &QPushButton::clicked, this, [this] {
        m_repeatNext = false;
        m_infoBar->hide();
        m_view->setTool(PdfView::Tool::Select);
    });
    connect(m_infoAction2, &QPushButton::clicked, this, [this] {
        m_repeatNext = false;
        m_infoBar->hide();
        m_view->setTool(PdfView::Tool::Select);
        headerFooter();
    });
    m_infoBar->show();
}

void DocumentTab::headerFooter() {
    if (!checkPermission(kPermModify, tr("edit the document"))) return;
    HeaderFooterDialog d(m_doc->pageCount(), m_view->currentPage(), this);
    if (d.exec() != QDialog::Accepted) return;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    tools::addHeaderFooter(*m_doc, d.options());
    QApplication::restoreOverrideCursor();
}

void DocumentTab::batesNumbering() {
    if (!checkPermission(kPermModify, tr("edit the document"))) return;
    HeaderFooterDialog d(m_doc->pageCount(), m_view->currentPage(), this, true);
    if (d.exec() != QDialog::Accepted) return;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    tools::addHeaderFooter(*m_doc, d.options());
    QApplication::restoreOverrideCursor();
}

void DocumentTab::compress() {
    CompressDialog d(this);
    if (d.exec() != QDialog::Accepted) return;
    if (m_doc->signatureCount() > 0 &&
        QMessageBox::question(this, tr("Signed document"), tr("Compressing rewrites the file and invalidates the existing signatures. Continue?")) !=
            QMessageBox::Yes)
        return;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    qint64 before = m_doc->filePath().isEmpty() ? m_doc->saveToBytes().size() : QFileInfo(m_doc->filePath()).size();
    int images = 0;
    if (d.compressImages()) images = tools::compressImages(*m_doc, d.imageOptions());
    auto r = qpdftools::optimize(m_doc->saveToBytes(), m_doc->password(), d.optimizeOptions());
    QApplication::restoreOverrideCursor();
    if (!r.ok()) {
        QMessageBox::critical(this, tr("Reduce file size"), r.error);
        return;
    }
    if (m_doc->isEncrypted()) {
        // qpdf preserves the encryption of the input
    }
    applyBytes(r.data, tr("Reduce file size"));
    qint64 after = r.data.size();
    QMessageBox::information(this, tr("Reduce file size"),
                             tr("Size: %1 → %2 (%3% smaller).\n%n image(s) recompressed.\nSave the document to keep the result.", "", images)
                                 .arg(QLocale().formattedDataSize(before), QLocale().formattedDataSize(after))
                                 .arg(before > 0 ? std::max<qint64>(0, (before - after) * 100 / before) : 0));
}

void DocumentTab::ocr() {
    if (!checkPermission(kPermModify, tr("edit the document"))) return;
    OcrDialog d(m_doc->pageCount(), m_view->currentPage(), this);
    if (d.exec() != QDialog::Accepted) return;
    QList<int> pages = d.pages();
    // skip pages that already have text
    QList<int> todo;
    for (int p : pages)
        if (m_doc->charCount(p) < 20) todo << p;
    if (todo.isEmpty()) {
        QMessageBox::information(this, tr("OCR"), tr("The selected pages already contain text."));
        return;
    }
    QProgressDialog prog(tr("Recognizing text..."), tr("Cancel"), 0, int(todo.size()), this);
    prog.setWindowModality(Qt::WindowModal);
    prog.setMinimumDuration(0);
    QString err;
    int words = 0;
    bool ok = ocrDocument(*m_doc, todo, d.language(), d.dpi(), [&](int done, int total) {
        prog.setMaximum(total);
        prog.setValue(done);
        prog.setLabelText(tr("Recognizing page %1 of %2...").arg(std::min(done + 1, total)).arg(total));
        QApplication::processEvents();
        return !prog.wasCanceled();
    }, &err, &words);
    prog.close();
    if (!ok) QMessageBox::warning(this, tr("OCR"), err);
    else emit statusMessage(tr("%n word(s) recognized", "", words));
}

// ------------------------------------------------------------------ protection
void DocumentTab::encrypt() {
    if (m_doc->signatureCount() > 0 &&
        QMessageBox::question(this, tr("Signed document"), tr("Adding a password rewrites the file and invalidates the existing signatures. Continue?")) !=
            QMessageBox::Yes)
        return;
    EncryptDialog d(this);
    if (d.exec() != QDialog::Accepted) return;
    auto o = d.options();
    auto r = qpdftools::encrypt(m_doc->saveToBytes(), m_doc->password(), o);
    if (!r.ok()) {
        QMessageBox::critical(this, tr("Protect"), r.error);
        return;
    }
    QString path = QFileDialog::getSaveFileName(this, tr("Save protected document"),
                                                m_doc->filePath().isEmpty() ? m_doc->displayName() + ".pdf" : m_doc->filePath(), tr("PDF files (*.pdf)"));
    if (path.isEmpty()) return;
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(r.data) != r.data.size() || !f.commit()) {
        QMessageBox::critical(this, tr("Protect"), f.errorString());
        return;
    }
    // whoever just set the passwords owns the document: keep it fully editable in this window
    QByteArray pw = (o.ownerPassword.isEmpty() ? o.userPassword : o.ownerPassword).toUtf8();
    m_doc->reloadFromBytes(r.data, pw);
    m_doc->setFilePath(path);
    m_doc->setModified(false);
    emit titleChanged();
    updateInfoBar();
    emit statusMessage(tr("The document is now protected with AES-256"));
}

void DocumentTab::decrypt() {
    if (!m_doc->isEncrypted()) {
        QMessageBox::information(this, tr("Remove security"), tr("This document is not protected."));
        return;
    }
    QByteArray pw = m_doc->password();
    auto r = qpdftools::decrypt(m_doc->saveToBytes(), pw);
    if (!r.ok()) {
        bool ok;
        QString owner = QInputDialog::getText(this, tr("Remove security"), tr("Enter the owner (permissions) password:"), QLineEdit::Password,
                                              QString(), &ok);
        if (!ok) return;
        QFile f(m_doc->filePath());
        QByteArray src = f.open(QIODevice::ReadOnly) ? f.readAll() : m_doc->saveToBytes();
        r = qpdftools::decrypt(src, owner.toUtf8());
        if (!r.ok()) {
            QMessageBox::critical(this, tr("Remove security"), tr("Could not remove the security: wrong password?"));
            return;
        }
    }
    applyBytes(r.data, tr("Remove security"), QByteArray());
    updateInfoBar();
    emit statusMessage(tr("Security removed - save the document to keep the change"));
}

void DocumentTab::sanitize() {
    SanitizeDialog d(this);
    if (d.exec() != QDialog::Accepted) return;
    int removed = 0;
    auto r = qpdftools::sanitize(m_doc->saveToBytes(), m_doc->password(), d.options(), &removed);
    if (!r.ok()) {
        QMessageBox::critical(this, tr("Sanitize"), r.error);
        return;
    }
    applyBytes(r.data, tr("Sanitize"));
    m_attachments->rebuild();
    QMessageBox::information(this, tr("Sanitize"), tr("%n item(s) removed. Save the document to keep the result.", "", removed));
}

void DocumentTab::applyRedactions() {
    auto marks = m_view->redactionMarks();
    if (marks.isEmpty()) {
        m_view->setTool(PdfView::Tool::Redact);
        emit statusMessage(tr("Drag rectangles over the content to remove, then apply"));
        return;
    }
    QMessageBox box(this);
    box.setWindowTitle(tr("Apply redactions"));
    box.setIcon(QMessageBox::Warning);
    box.setText(tr("The marked content will be removed permanently. This cannot be undone after saving."));
    box.setInformativeText(tr("\"Remove content\" deletes the text and images under the marks and keeps the rest of the page editable. "
                              "\"Flatten pages\" turns the marked pages into images - the safest option."));
    auto* remove = box.addButton(tr("Remove content"), QMessageBox::AcceptRole);
    auto* raster = box.addButton(tr("Flatten pages"), QMessageBox::AcceptRole);
    box.addButton(tr("Cancel"), QMessageBox::RejectRole);
    box.exec();
    if (box.clickedButton() != remove && box.clickedButton() != raster) return;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    RedactionResult res;
    const bool done = yeria::applyRedactions(*m_doc, marks, box.clickedButton() == raster ? RedactMode::Rasterize : RedactMode::RemoveObjects, Qt::black, &res);
    QApplication::restoreOverrideCursor();
    if (!done)
        QMessageBox::warning(this, tr("Apply redactions"), tr("The marked places are covered, but this file is damaged and copies of the text may remain inside it. "
                                                             "Do not send it. Print it to a new PDF and send that instead."));
    m_view->clearRedactionMarks();
    emit statusMessage(tr("Redaction applied: %1 text objects, %2 images removed, %3 images masked")
                           .arg(res.removedText).arg(res.removedImages).arg(res.maskedImages));
}

void DocumentTab::searchAndRedact() {
    bool ok;
    QString text = QInputDialog::getMultiLineText(this, tr("Find and redact"),
                                                  tr("Words or phrases to redact (one per line).\nFor example: names, ID numbers, phone numbers:"),
                                                  QString(), &ok);
    if (!ok || text.trimmed().isEmpty()) return;
    QMap<int, QVector<QRectF>> marks;
    int count = 0;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    for (const QString& line : text.split('\n', Qt::SkipEmptyParts)) {
        QString term = line.trimmed();
        if (term.isEmpty()) continue;
        for (const auto& h : m_doc->search(term, false, false)) {
            for (const QRectF& r : h.rects) marks[h.page] << r.adjusted(-0.5, -0.5, 0.5, 0.5);
            ++count;
        }
    }
    QApplication::restoreOverrideCursor();
    if (count == 0) {
        QMessageBox::information(this, tr("Find and redact"), tr("Nothing was found."));
        return;
    }
    m_view->addRedactionMarks(marks);
    emit statusMessage(tr("%n occurrence(s) marked. Review them and click \"Apply redactions\".", "", count));
}

bool DocumentTab::ensureSavedForSigning() {
    if (m_doc->isEncrypted()) {
        QMessageBox::warning(this, tr("Sign"), tr("Protected documents cannot be signed yet. Remove the security first; you can protect the document again after signing."));
        return false;
    }
    if (m_doc->isModified() || m_doc->filePath().isEmpty()) {
        if (QMessageBox::question(this, tr("Sign"), tr("The document must be saved before signing. Save now?")) != QMessageBox::Yes) return false;
        if (!save()) return false;
    }
    return true;
}

void DocumentTab::startSignature() {
    m_view->setTool(PdfView::Tool::Signature);
    emit statusMessage(tr("Drag a rectangle where the signature should appear"));
}

void DocumentTab::signInvisible() { sign(0, QRectF()); }

void DocumentTab::sign(int page, const QRectF& rect) {
    if (!ensureSavedForSigning()) return;
    SignDialog d(this, !rect.isEmpty());
    if (d.exec() != QDialog::Accepted) return;
    SignOptions o = d.options();
    o.page = page;
    o.viewRect = rect;
    QFile f(m_doc->filePath());
    if (!f.open(QIODevice::ReadOnly)) return;
    QByteArray original = f.readAll();
    f.close();
    QString err;
    QApplication::setOverrideCursor(Qt::WaitCursor);
    QByteArray signedBytes = signPdf(original, d.certificate(), o, &err);
    QApplication::restoreOverrideCursor();
    if (signedBytes.isEmpty()) {
        if (!err.isEmpty()) QMessageBox::critical(this, tr("Sign"), err);
        return;
    }
    if (!err.isEmpty()) QMessageBox::warning(this, tr("Sign"), err);
    QFileInfo fi(m_doc->filePath());
    QString path = QFileDialog::getSaveFileName(this, tr("Save signed document"),
                                                fi.absoluteDir().filePath(fi.completeBaseName() + tr(" (signed)") + ".pdf"), tr("PDF files (*.pdf)"));
    if (path.isEmpty()) return;
    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly) || out.write(signedBytes) != signedBytes.size() || !out.commit()) {
        QMessageBox::critical(this, tr("Sign"), out.errorString());
        return;
    }
    m_doc->reloadFromBytes(signedBytes);
    m_doc->setFilePath(path);
    m_doc->setModified(false);
    Settings::instance().addRecentFile(path);
    rememberDisk();
    updateInfoBar();
    emit titleChanged();
    m_signatures->verify();
    showSidebarPage(4);
    m_view->setTool(PdfView::Tool::Select);
}

void DocumentTab::accessibilityCheck() {
    auto runFix = [this](const QString& label, const std::function<qpdftools::Result()>& fn) {
        if (!checkPermission(kPermModify, tr("edit the document"))) return false;
        if (m_doc->signatureCount() > 0 &&
            QMessageBox::warning(this, label, tr("This document is signed. Changing it will invalidate the existing signatures.\n\nContinue?"),
                                 QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return false;
        // a long document takes a while: a progress window that can be cancelled, not a frozen one
        QProgressDialog prog(tr("Working on the document..."), tr("Cancel"), 0, 100, this);
        prog.setWindowTitle(label);
        prog.setWindowModality(Qt::WindowModal);
        prog.setMinimumDuration(800);
        access::setProgress([&prog](int done, int total) {
            prog.setMaximum(std::max(1, total));
            prog.setValue(std::min(done, total));
            if (total > 0) prog.setLabelText(tr("Working on the document... %1%").arg(int(100.0 * done / total)));
            QApplication::processEvents();
            return !prog.wasCanceled();
        });
        QApplication::setOverrideCursor(Qt::WaitCursor);
        const qpdftools::Result r = fn();
        QApplication::restoreOverrideCursor();
        access::setProgress({});
        const bool cancelled = prog.wasCanceled();
        prog.close();
        if (cancelled) return false;
        if (!r.ok()) {
            QMessageBox::warning(this, label, r.error);
            return false;
        }
        const bool ok = applyBytes(r.data, label);
        if (ok && !r.warnings.isEmpty()) QMessageBox::information(this, label, r.warnings.join('\n'));
        return ok;
    };
    auto check = [this] { return access::check(*m_doc); };
    auto fix = [this, runFix](const access::Item& item) -> bool {
        QString value;
        switch (item.fix) {
        case access::Fix::Security:
            QMessageBox::information(this, item.name,
                                     tr("Screen readers are blocked by the protection of this document. Remove the protection (you need its password), "
                                        "then protect it again if needed, with \"accessibility\" allowed."));
            decrypt();
            return true;
        case access::Fix::Ocr: ocr(); return true;
        case access::Fix::Title: {
            bool ok = false;
            value = QInputDialog::getText(this, tr("Document title"), tr("The title screen readers read out and the window shows:"), QLineEdit::Normal,
                                          access::suggestTitle(*m_doc), &ok).trimmed();
            if (!ok || value.isEmpty()) return false;
            break;
        }
        case access::Fix::Language: {
            const QStringList codes{QStringLiteral("he-IL"), QStringLiteral("en-US"), QStringLiteral("ru-RU"), QStringLiteral("ar")};
            const QStringList names{tr("Hebrew"), tr("English"), tr("Russian"), tr("Arabic")};
            const int guess = std::max(0, int(codes.indexOf(access::guessLanguage(*m_doc))));
            bool ok = false;
            const QString name = QInputDialog::getItem(this, tr("Document language"), tr("The language of the text:"), names, guess, false, &ok);
            if (!ok) return false;
            value = codes.value(names.indexOf(name));
            break;
        }
        default: break;
        }
        return runFix(item.name, [this, item, value] { return access::applyFix(*m_doc, item.fix, value); });
    };
    auto fixAll = [this, runFix](const access::Report& report) {
        return runFix(tr("Accessibility fixes"), [this, report] { return access::fixAll(*m_doc, report); });
    };
    auto* d = new AccessibilityDialog(check, fix, fixAll, this);
    d->setAttribute(Qt::WA_DeleteOnClose);
    d->show();
}

void DocumentTab::verifySignatures() {
    m_signatures->verify();
    showSidebarPage(4);
}

// ------------------------------------------------------------------ view requests
void DocumentTab::onRequestTextBox(int page, QRectF rect) {
    if (!checkPermission(kPermModify, tr("edit the document"))) return;
    // the look of the last text box, so a form is filled in one style
    tools::TextStyle st;
    tools::decodeTextStyle(Settings::instance().raw().value(QStringLiteral("textbox/style")).toString(), &st);
    st.background = Qt::transparent;
    st.border = Qt::transparent;
    st.repeat.clear();
    st.group.clear();
    if (m_repeatNext) {  // a header or footer: typed where it was clicked, the width of the page
        st.group = QStringLiteral("pending");
        const QSizeF ps = m_doc->pageSize(page);
        const QRectF box(36, rect.top(), std::max(100.0, ps.width() - 72), 30);
        st.align = Qt::AlignHCenter | Qt::AlignTop;
        m_view->beginTextBox(page, box, true, -1, QString(), st);
        return;
    }
    // a click (no box drawn): the box grows with the text from where the click was
    const bool clicked = rect.size() == QSizeF(200, 40);
    if (clicked) {
        // next to a label or on a line to write on, the text sits on that line in its size (like Fill & Sign)
        const tools::TextPlace place = tools::placeText(*m_doc, page, rect.topLeft(), st);
        if (place.snapped && place.size > 0) st.font.setPointSizeF(place.size);
        m_view->beginTextBox(page, place.box, true, -1, QString(), st, place.growLeft);
        return;
    }
    m_view->beginTextBox(page, rect, true, -1, QString(), st);
}

void DocumentTab::onTextBoxCommitted(int page, int replaceIndex, QRectF rect, QString text, QString style) {
    if (!checkPermission(kPermModify, tr("edit the document"))) return;
    if (text.trimmed().isEmpty()) {  // everything was deleted: the box goes
        if (replaceIndex >= 0) m_doc->removeAnnotation(page, replaceIndex);
        return;
    }
    tools::TextStyle st;
    tools::decodeTextStyle(style, &st);
    if (!st.group.isEmpty()) {  // a header or footer: on every page, with each page's number
        m_repeatNext = false;
        m_infoBar->hide();
        QRectF where = rect;
        if (st.group != QLatin1String("pending")) {
            // edited on one page: all the pages change (where it is on this page is kept)
            m_doc->beginUndoGroup(tr("Header or footer"));
            if (replaceIndex >= 0) {
                const AnnotInfo was = m_doc->annotations(page).value(replaceIndex);
                if (!was.rect.isNull()) where.moveTopLeft(was.rect.topLeft());
            }
            tools::removeRepeated(*m_doc, st.group, page);
            tools::addRepeatedText(*m_doc, page, where, text, st);
            m_doc->endUndoGroup();
        } else {
            tools::addRepeatedText(*m_doc, page, where, text, st);
        }
        m_view->setTool(PdfView::Tool::Select);
        emit statusMessage(tr("The header or footer is on every page. Click it to change it; the change goes to all the pages."));
        return;
    }
    Settings::instance().raw().setValue(QStringLiteral("textbox/style"), style);
    const int index = tools::addTextBox(*m_doc, page, rect, text, st, replaceIndex);
    if (index >= 0 && m_view->tool() != PdfView::Tool::TextBox) m_view->selectAnnotation(page, index);
}

void DocumentTab::textBoxFormatting(int page, int index) {
    AnnotInfo info;
    for (const auto& a : m_doc->annotations(page))
        if (a.index == index) info = a;
    tools::TextStyle st;
    if (info.index < 0 || !tools::decodeTextStyle(info.layer, &st)) return;
    if (!checkPermission(kPermModify, tr("edit the document"))) return;
    TextBoxDialog d(this);
    d.setContent(info.contents, st);
    if (d.exec() != QDialog::Accepted || d.text().isEmpty()) return;
    const tools::TextStyle ns = d.style();
    QRectF rect = info.rect;
    rect.setHeight(tools::textBoxSize(d.text(), ns, rect.width()).height());
    const int again = tools::addTextBox(*m_doc, page, rect, d.text(), ns, index);
    m_view->selectAnnotation(page, again);
}

void DocumentTab::onAnnotationGeometry(int page, int index, QRectF rect) {
    if (!checkPermission(kPermAnnotate, tr("add comments"))) return;
    AnnotInfo info;
    for (const auto& a : m_doc->annotations(page))
        if (a.index == index) info = a;
    if (info.index < 0) return;
    tools::TextStyle st;
    if (!info.layer.isEmpty() && tools::decodeTextStyle(info.layer, &st) && std::abs(st.rotation) < 0.01) {
        // a text box is laid out again in its new size (the lines wrap to the new width)
        if (std::abs(rect.width() - info.rect.width()) > 0.5)
            rect.setHeight(std::max(rect.height(), tools::textBoxSize(info.contents, st, rect.width()).height()));
        const int again = tools::addTextBox(*m_doc, page, rect, info.contents, st, index);
        m_view->selectAnnotation(page, again);
        return;
    }
    // a picture keeps its proportions when a corner is dragged
    if (tools::isImageLayer(info.layer) && tools::layerRotation(info.layer) == 0 && info.rect.width() > 0 && std::abs(rect.width() - info.rect.width()) > 0.5)
        rect.setHeight(rect.width() * info.rect.height() / info.rect.width());
    m_doc->setAnnotationRect(page, index, rect);
    m_view->selectAnnotation(page, index);
}

void DocumentTab::placeMySignature() {
    if (!checkPermission(kPermModify, tr("edit the document"))) return;
    MySignatureDialog d(this);
    if (d.exec() != QDialog::Accepted || d.image().isNull()) return;
    m_view->setTool(PdfView::Tool::Image);
    m_pendingSignature = d.image();
    m_pendingText = tr("Signature");
    m_pendingStamp = false;
    emit statusMessage(tr("Click on the signature line (or drag a rectangle) where the signature should go"));
}

// ------------------------------------------------------------------ reading aloud
void DocumentTab::toggleReadAloud() {
    if (m_readPage != -2) {
        stopReading(tr("Reading stopped"));
        return;
    }
    Speech& sp = Speech::instance();
    if (!sp.available()) {
        QMessageBox::information(this, tr("Read aloud"), tr("Windows has no voice to read with. Add one in Windows Settings > Time & language > Speech."));
        return;
    }
    sp.setRate(Settings::instance().raw().value("speech/rate", 0).toInt());
    showReadBar(true);
    if (!m_readTimer) {
        m_readTimer = new QTimer(this);
        m_readTimer->setInterval(300);
        connect(m_readTimer, &QTimer::timeout, this, [this] {
            if (Speech::instance().isSpeaking()) return;
            if (m_readPage < 0 || m_readPage + 1 >= m_doc->pageCount()) stopReading(tr("Finished reading"));
            else readPage(m_readPage + 1);
        });
    }
    const QString sel = m_view->selectedText().trimmed();
    if (!sel.isEmpty()) {  // only what is selected
        m_readPage = -1;
        if (textLanguage(sel) == QLatin1String("he") && sp.voiceName(QStringLiteral("he")).isEmpty())
            emit statusMessage(tr("Windows has no Hebrew voice: add one in Windows Settings > Time & language > Speech > Add voices."));
        sp.speak(sel);
        m_readTimer->start();
        emit statusMessage(tr("Reading the selected text aloud"));
        emit stateChanged();
        return;
    }
    readPage(m_view->currentPage());
}

void DocumentTab::readPage(int page) {
    // the words in reading order (Hebrew lines right to left), line by line
    QStringList lines;
    for (const auto& l : layout::pageLines(*m_doc, page)) lines << l.text;
    const QString text = lines.join(QLatin1Char('\n')).trimmed();
    m_readPage = page;
    if (m_view->currentPage() != page) m_view->goToPage(page);
    emit stateChanged();
    if (text.isEmpty()) {  // a scan without text, or an empty page: go on to the next one
        emit statusMessage(tr("Page %1 has no text to read (if it is a scan, use Tools > Recognize text)").arg(page + 1));
        if (m_readTimer) m_readTimer->start();
        return;
    }
    if (textLanguage(text) == QLatin1String("he") && Speech::instance().voiceName(QStringLiteral("he")).isEmpty())
        emit statusMessage(tr("Windows has no Hebrew voice: add one in Windows Settings > Time & language > Speech > Add voices."));
    else
        emit statusMessage(tr("Reading page %1 of %2 aloud").arg(page + 1).arg(m_doc->pageCount()));
    Speech::instance().speak(text);
    m_readTimer->start();
}

// A bar at the bottom while reading aloud, like a player: pause, stop, mute, volume and speed.
void DocumentTab::showReadBar(bool on) {
    if (!on) {
        if (m_readBar) m_readBar->hide();
        return;
    }
    if (!m_readBar) {
        m_readBar = new QWidget(this);
        m_readBar->setObjectName(QStringLiteral("readBar"));
        m_readBar->setAccessibleName(tr("Reading aloud"));
        m_readBar->setAutoFillBackground(true);
        auto* l = new QHBoxLayout(m_readBar);
        l->setContentsMargins(10, 4, 10, 4);
        auto* icon = new QLabel(m_readBar);
        icon->setPixmap(Icons::get("volume").pixmap(22, 22));
        auto* title = new QLabel(tr("Reading aloud"), m_readBar);
        auto* pause = new QToolButton(m_readBar);
        pause->setText(tr("Pause"));
        pause->setToolTip(tr("Pause / go on"));
        pause->setCheckable(true);
        auto* stop = new QToolButton(m_readBar);
        stop->setText(tr("Stop"));
        const QString keys = Shortcuts::instance().shownFor(QStringLiteral("view.readAloud"));
        stop->setToolTip(keys.isEmpty() ? tr("Stop reading") : QStringLiteral("%1 (%2)").arg(tr("Stop reading"), keys));
        auto* mute = new QToolButton(m_readBar);
        mute->setText(tr("Mute"));
        mute->setCheckable(true);
        auto* volLabel = new QLabel(tr("Volume:"), m_readBar);
        auto* vol = new QSlider(Qt::Horizontal, m_readBar);
        vol->setRange(0, 100);
        vol->setValue(Settings::instance().raw().value("speech/volume", 100).toInt());
        vol->setMaximumWidth(140);
        vol->setAccessibleName(tr("Volume"));
        auto* rateLabel = new QLabel(tr("Speed:"), m_readBar);
        auto* rate = new QSlider(Qt::Horizontal, m_readBar);
        rate->setRange(-10, 10);
        rate->setValue(Settings::instance().raw().value("speech/rate", 0).toInt());
        rate->setMaximumWidth(120);
        rate->setAccessibleName(tr("Reading speed"));
        for (QToolButton* b : {pause, stop, mute}) {
            b->setMinimumHeight(30);
            b->setToolButtonStyle(Qt::ToolButtonTextOnly);
        }
        l->addWidget(icon);
        l->addWidget(title);
        l->addSpacing(12);
        l->addWidget(pause);
        l->addWidget(stop);
        l->addSpacing(12);
        l->addWidget(mute);
        l->addWidget(volLabel);
        l->addWidget(vol);
        l->addSpacing(12);
        l->addWidget(rateLabel);
        l->addWidget(rate);
        l->addStretch();
        connect(pause, &QToolButton::toggled, this, [pause](bool on) {
            if (on) Speech::instance().pause();
            else Speech::instance().resume();
            pause->setText(on ? tr("Go on") : tr("Pause"));
        });
        connect(stop, &QToolButton::clicked, this, [this] { stopReading(tr("Reading stopped")); });
        auto applyVolume = [mute, vol] { Speech::instance().setVolume(mute->isChecked() ? 0 : vol->value()); };
        connect(mute, &QToolButton::toggled, this, applyVolume);
        connect(vol, &QSlider::valueChanged, this, [applyVolume](int v) {
            Settings::instance().raw().setValue("speech/volume", v);
            applyVolume();
        });
        connect(rate, &QSlider::valueChanged, this, [](int v) {
            Settings::instance().raw().setValue("speech/rate", v);
            Speech::instance().setRate(v);  // (takes effect from the next page)
        });
        static_cast<QVBoxLayout*>(layout())->addWidget(m_readBar);
        m_readBar->setProperty("pauseButton", QVariant::fromValue(static_cast<QObject*>(pause)));
        m_readBar->setProperty("muteButton", QVariant::fromValue(static_cast<QObject*>(mute)));
    }
    // a new reading starts unpaused, with the chosen volume
    if (auto* pause = qobject_cast<QToolButton*>(m_readBar->property("pauseButton").value<QObject*>())) pause->setChecked(false);
    const auto* mute = qobject_cast<QToolButton*>(m_readBar->property("muteButton").value<QObject*>());
    Speech::instance().setVolume(mute && mute->isChecked() ? 0 : Settings::instance().raw().value("speech/volume", 100).toInt());
    m_readBar->show();
}

void DocumentTab::stopReading(const QString& why) {
    if (m_readPage == -2) return;
    showReadBar(false);
    m_readPage = -2;
    if (m_readTimer) m_readTimer->stop();
    Speech::instance().stop();
    if (!why.isEmpty()) emit statusMessage(why);
    emit stateChanged();
}

void DocumentTab::fillMyDetails() {
    if (!checkPermission(kPermFill, tr("fill in the form"))) return;
    if (m_doc->formFields().isEmpty()) {
        if (QMessageBox::question(this, tr("Fill in my details"), tr("This document has no fields to type in. Look for the places to fill in, and make them fields?"), QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes) != QMessageBox::Yes) return;
        prepareForm();
        if (m_doc->formFields().isEmpty()) return;
    }
    DetailsDialog d(m_doc.get(), this);
    if (d.exec() != QDialog::Accepted) return;
    int again = 0;
    const auto what = details::plan(*m_doc, d.person(), &again);
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const int n = details::fill(*m_doc, what, tr("Fill in my details"));
    QApplication::restoreOverrideCursor();
    m_view->refresh();
    if (n == 0) return void(QMessageBox::information(this, tr("Fill in my details"), tr("Nothing was filled in: no empty field asks for these details.")));
    m_view->goToPage(what.first().page);
    emit stateChanged();
    emit statusMessage(tr("%n field(s) were filled in. Look them over; Ctrl+Z takes them back.", nullptr, n) + (again > 0 ? QStringLiteral(" ") + tr("Fields that ask for the same again (perhaps of another person) were left empty.") : QString()));
}

// What a careful person would look at before sending: words under a black box, comments, empty fields, names
void DocumentTab::checkBeforeSending() {
    auto allowed = [this] {
        if (!checkPermission(kPermModify, tr("edit the document"))) return false;
        return m_doc->signatureCount() == 0 ||
               QMessageBox::warning(this, tr("Check before sending"), tr("This document is signed. Changing it will invalidate the existing signatures.\n\nContinue?"), QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
    };
    auto cleaned = [this](bool files) {
        qpdftools::SanitizeOptions o;
        o.removeJavaScript = false;
        o.removeEmbeddedFiles = files;
        o.removeComments = !files;
        const auto r = qpdftools::sanitize(m_doc->saveToBytes(), m_doc->password(), o);
        if (!r.ok()) return QMessageBox::critical(this, tr("Check before sending"), r.error), false;
        applyBytes(r.data, tr("Check before sending"));
        m_attachments->rebuild();
        return true;
    };
    auto* d = new SendCheckDialog(
        [this] {
            auto found = presend::check(*m_doc, m_doc->filePath().isEmpty() ? 0 : QFileInfo(m_doc->filePath()).size());
            // marked here to be blacked out, and not done yet
            if (const auto marks = m_view->redactionMarks(); !marks.isEmpty()) {
                presend::Finding f;
                f.what = presend::What::Unapplied;
                f.serious = true;
                f.page = marks.firstKey();
                f.rect = marks.first().value(0);
                f.marks = marks;
                f.text = tr("There are places marked to be blacked out, and it was not done yet");
                found.prepend(f);
            }
            return found;
        },
        [this](const presend::Finding& f) {
            m_view->goToPage(f.page, std::max(0.0, f.rect.top() - 60));
            if (f.rect.isValid()) m_view->setMarks({{f.page, f.rect.adjusted(-3, -3, 3, 3), QColor(255, 140, 0), 0}}), m_view->setCurrentMarkGroup(0);
            if (f.what == presend::What::Signature) showSidebarPage(4);
        },
        [this, allowed, cleaned](const presend::Finding& f) {
            using presend::What;
            if (f.what == What::Large) return compress(), true;
            if (f.what == What::NoText) return ocr(), true;
            if (!allowed()) return false;
            m_view->setMarks({});
            switch (f.what) {
            case What::Covered:
            case What::Unapplied: {
                QApplication::setOverrideCursor(Qt::WaitCursor);
                RedactionResult res;
                const bool done = yeria::applyRedactions(*m_doc, f.marks, RedactMode::RemoveObjects, Qt::black, &res);
                QApplication::restoreOverrideCursor();
                if (done) m_view->clearRedactionMarks();
                updateInfoBar();
                return done;
            }
            case What::Comments: return cleaned(false);
            case What::Files: return cleaned(true);
            case What::BlankPages: return m_doc->deletePages(f.pages);
            case What::Writer: {
                const auto r = qpdftools::setInfo(m_doc->saveToBytes(), m_doc->password(), {{QStringLiteral("Author"), QString()}}, true);
                return r.ok() && applyBytes(r.data, tr("Check before sending"));
            }
            default: return false;
            }
        },
        [this] { sendByMail(); }, this);
    connect(d, &QObject::destroyed, m_view, [v = m_view] { v->setMarks({}); });
    d->show();
}

void DocumentTab::sendByMail() {
    // words that somebody thinks are hidden are the one thing that cannot be taken back after sending
    QApplication::setOverrideCursor(Qt::WaitCursor);
    const auto leaks = m_doc->pageCount() <= 400 ? presend::leaks(*m_doc) : QVector<presend::Finding>();
    QApplication::restoreOverrideCursor();
    if (!leaks.isEmpty() || !m_view->redactionMarks().isEmpty()) {
        QMessageBox box(QMessageBox::Warning, tr("Send by e-mail"), leaks.isEmpty() ? tr("There are places marked to be blacked out, and it was not done yet") : leaks.first().text, QMessageBox::NoButton, this);
        auto* look = box.addButton(tr("Look at it first"), QMessageBox::AcceptRole);
        auto* send = box.addButton(tr("Send anyway"), QMessageBox::DestructiveRole);
        box.addButton(tr("Cancel"), QMessageBox::RejectRole);
        box.setDefaultButton(look);
        box.exec();
        if (box.clickedButton() == look) return checkBeforeSending();
        if (box.clickedButton() != send) return;
    }
    // what is on the screen is sent, unsaved changes too, under the document's own name
    const QByteArray bytes = m_doc->saveToBytes();
    if (bytes.isEmpty()) {
        QMessageBox::warning(this, tr("Send by e-mail"), tr("The document could not be prepared for sending."));
        return;
    }
    QString name = m_doc->displayName();
    if (!name.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) name += QStringLiteral(".pdf");
    static const QRegularExpression bad(QStringLiteral("[\\\\/:*?\"<>|]"));
    name.replace(bad, QStringLiteral("_"));
    const QString dir = QDir::temp().filePath(QStringLiteral("Yeria-mail/%1").arg(QDateTime::currentMSecsSinceEpoch()));
    QDir().mkpath(dir);
    const QString path = QDir(dir).filePath(name);
    QSaveFile f(path);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size() || !f.commit()) {
        QMessageBox::warning(this, tr("Send by e-mail"), f.errorString());
        return;
    }
    emit statusMessage(tr("Opening a new e-mail with the document attached..."));
    const QString subject = QFileInfo(name).completeBaseName();
    // the e-mail program keeps its window open until the message is sent or closed: wait for
    // it away from this window, which stays usable
    auto* watcher = new QFutureWatcher<MailResult>(this);
    connect(watcher, &QFutureWatcher<MailResult>::finished, this, [this, watcher, path] {
        const MailResult r = watcher->result();
        watcher->deleteLater();
        if (r == MailResult::Opened || r == MailResult::Cancelled) return;
        // no e-mail program (Gmail or Outlook on the web): the file is shown, to drag into the message
        QMessageBox box(QMessageBox::Information, tr("Send by e-mail"),
                        tr("No e-mail program is set up on this computer."), QMessageBox::NoButton, this);
        box.setInformativeText(tr("If you send e-mail in the browser (Gmail, Outlook.com), open a new message there and drag the file into it. "
                                  "The file is shown in its folder."));
        QPushButton* show = box.addButton(tr("Show the file"), QMessageBox::AcceptRole);
        box.addButton(QMessageBox::Close);
        box.setDefaultButton(show);
        box.exec();
        if (box.clickedButton() == show)
            QProcess::startDetached(QStringLiteral("explorer.exe"), {QStringLiteral("/select,"), QDir::toNativeSeparators(path)});
    });
    watcher->setFuture(QtConcurrent::run([path, subject] { return sendFileByMail(path, subject); }));
}

void DocumentTab::placeStamp() {
    if (!checkPermission(kPermModify, tr("edit the document"))) return;
    StampDialog d(this);
    if (d.exec() != QDialog::Accepted || d.image().isNull()) return;
    m_view->setTool(PdfView::Tool::Image);
    m_pendingSignature = d.image();
    m_pendingText = d.text();
    m_pendingStamp = true;
    emit statusMessage(tr("Click on the page where the stamp should go"));
}

void DocumentTab::onRequestImage(int page, QRectF rect) {
    if (!checkPermission(kPermModify, tr("edit the document"))) return;
    if (!m_pendingSignature.isNull()) {
        const QImage img = m_pendingSignature;
        const QString alt = m_pendingText;
        const bool stamp = m_pendingStamp;
        m_pendingSignature = QImage();
        QSizeF s = QSizeF(img.size());
        QRectF target;
        if (stamp && rect.size() == QSizeF(150, 150)) {
            // a click: the stamp in its own size (drawn at 4 pixels a point), centred on the click
            s = s / 4.0;
            if (s.width() > 260) s.scale(QSizeF(260, 200), Qt::KeepAspectRatio);
            target = QRectF(rect.topLeft() - QPointF(s.width() / 2, s.height() / 2), s);
        } else if (rect.size() == QSizeF(150, 150)) {
            // a click: the signature sits on the line that was clicked, centred on the click,
            // about the size of a signature written by hand
            s.scale(QSizeF(150, 50), Qt::KeepAspectRatio);
            const QPointF at = rect.topLeft();
            target = QRectF(at.x() - s.width() / 2, at.y() - s.height() * 0.85, s.width(), s.height());
        } else {
            s.scale(rect.size(), Qt::KeepAspectRatio);
            target = QRectF(rect.center() - QPointF(s.width() / 2, s.height() / 2), s);
        }
        const int before = int(m_doc->annotations(page).size());
        tools::addImage(*m_doc, page, target, img);
        m_view->setTool(PdfView::Tool::Select);
        const int idx = int(m_doc->annotations(page).size()) - 1;
        if (idx >= before) {
            if (!alt.isEmpty()) m_doc->setAnnotationContents(page, idx, alt);  // what a screen reader says
            m_view->selectAnnotation(page, idx);
        }
        emit statusMessage(stamp ? tr("Stamp placed. Drag it to move it, or drag a corner to change its size.")
                                 : tr("Signature placed. Drag it to move it, or drag a corner to change its size."));
        return;
    }
    QString path = QFileDialog::getOpenFileName(this, tr("Insert image"), Settings::instance().lastDirectory(),
                                                tr("Images (*.png *.jpg *.jpeg *.bmp *.gif *.webp *.tif *.tiff)"));
    if (path.isEmpty()) return;
    QImageReader r(path);
    r.setAutoTransform(true);
    QImage img = r.read();
    if (img.isNull()) {
        QMessageBox::warning(this, tr("Insert image"), tr("Cannot read the image."));
        return;
    }
    QSizeF s = QSizeF(img.size()).scaled(rect.size(), Qt::KeepAspectRatio);
    QRectF target(rect.center() - QPointF(s.width() / 2, s.height() / 2), s);
    const int before = int(m_doc->annotations(page).size());
    tools::addImage(*m_doc, page, target, img);
    m_view->setTool(PdfView::Tool::Select);
    // selected, with its handles: it can be moved and sized right away
    if (int(m_doc->annotations(page).size()) > before) m_view->selectAnnotation(page, int(m_doc->annotations(page).size()) - 1);
}

void DocumentTab::onRequestNote(int page, QPointF pos) {
    proof::Mark m;
    m.kind = proof::Kind::Note;
    m.page = page;
    m.caret = pos;
    onProof(m, QString());
}

// What needs words is written in the comments panel; the rest is put on the page at once
void DocumentTab::onProof(const proof::Mark& mark, const QString& marked) {
    if (!checkPermission(kPermAnnotate, tr("add comments"))) return;
    using K = proof::Kind;
    if (mark.kind == K::Replace || mark.kind == K::Insert || mark.kind == K::CommentOn || mark.kind == K::Note) {
        showSidebarPage(2);
        m_annots->begin(mark, marked);
        return;
    }
    m_annots->commit();
    const int index = proof::add(*m_doc, mark);
    if (index >= 0) m_annots->select(mark.page, index);
    else emit statusMessage(tr("The comment could not be added."));
}

void DocumentTab::onRequestSignature(int page, QRectF rect) {
    if (rect.width() < 30 || rect.height() < 15) rect = QRectF(rect.topLeft(), QSizeF(180, 60));
    sign(page, rect);
}

// ------------------------------------------------------------------ form building
bool DocumentTab::confirmFormEditOnSigned() {
    if (m_doc->signatureCount() == 0) return true;
    return QMessageBox::warning(this, tr("Form field"),
                                tr("This document is signed. Changing its form fields will invalidate the existing signatures.\n\nContinue?"),
                                QMessageBox::Yes | QMessageBox::No, QMessageBox::No) == QMessageBox::Yes;
}

void DocumentTab::onRequestFormField(int page, QRectF rect) {
    if (!checkPermission(kPermModify, tr("add form fields")) || !confirmFormEditOnSigned()) return;
    const QByteArray bytes = m_doc->saveToBytes();
    QStringList names;
    for (const auto& f : qpdftools::listFields(bytes, m_doc->password()))
        names << (f.kind == qpdftools::FieldKind::Radio ? QStringLiteral("radio:") + f.name : f.name);
    auto& raw = Settings::instance().raw();
    FieldDialog d(qpdftools::FieldKind(raw.value("forms/lastKind", 0).toInt()), names, this);
    if (d.exec() != QDialog::Accepted) return;
    qpdftools::FieldSpec s = d.spec();
    raw.setValue("forms/lastKind", int(s.kind));
    // a click without dragging, or a tiny box: use a sensible default size
    if (rect.width() < 8 || rect.height() < 8) {
        const bool box = s.kind == qpdftools::FieldKind::CheckBox || s.kind == qpdftools::FieldKind::Radio;
        const QSizeF size = box ? QSizeF(14, 14) : s.kind == qpdftools::FieldKind::ListBox ? QSizeF(150, 60)
                                                 : s.multiline ? QSizeF(200, 60) : QSizeF(150, 20);
        rect = QRectF(rect.topLeft(), size);
    }
    s.page = page;
    s.rect = m_doc->pageGeom(page).toPdf(rect);
    s.rotation = m_doc->pageRotation(page) * 90;
    auto r = qpdftools::addField(bytes, m_doc->password(), s);
    if (!r.ok()) {
        QMessageBox::critical(this, tr("Form field"), r.error);
        return;
    }
    if (applyBytes(r.data, tr("Add form field"))) emit statusMessage(tr("Field \"%1\" added. Draw another box to add more fields.").arg(s.name));
}

// Find and replace in the text of the document itself (not only in comments), all at once:
// a name, a date or a number that appears in many places. One undo step.
void DocumentTab::scannedPageEdit(int page) {
    // a scan is a picture of the words: they can be recognized (to find, copy and read them
    // aloud), but changing a word means covering it, as on paper
    const bool recognized = m_doc->charCount(page) >= 20;
    QMessageBox box(QMessageBox::Information, tr("Edit text"),
                    recognized ? tr("This page is a scan: its words are a picture. The recognized text under it is only for finding, copying and reading aloud.")
                               : tr("This page is a picture (a scan): its words are not text yet."),
                    QMessageBox::NoButton, this);
    box.setInformativeText(tr("To change a word on a scan, cover it: Comment > Add text, and give the text box a white background. "
                              "It looks as if the word was changed, and the change can be removed again."));
    QPushButton* cover = box.addButton(tr("Add text over it"), QMessageBox::AcceptRole);
    QPushButton* ocrNow = recognized ? nullptr : box.addButton(tr("Recognize the text of this page"), QMessageBox::ActionRole);
    box.addButton(QMessageBox::Cancel);
    box.setDefaultButton(cover);
    box.exec();
    if (box.clickedButton() == cover) {
        m_view->setTool(PdfView::Tool::TextBox);
        emit statusMessage(tr("Drag a box over the word, type the new word, and choose a white background in the bar."));
        return;
    }
    if (!ocrNow || box.clickedButton() != ocrNow || !checkPermission(kPermModify, tr("edit the document"))) return;
    QProgressDialog prog(tr("Recognizing text..."), tr("Cancel"), 0, 1, this);
    prog.setWindowModality(Qt::WindowModal);
    prog.setMinimumDuration(0);
    QString err;
    int words = 0;
    // Hebrew and English, as most office papers here are
    const bool ok = ocrDocument(*m_doc, {page}, QStringLiteral("tess:heb+eng"), 300, [&](int done, int total) {
        prog.setMaximum(total);
        prog.setValue(done);
        QApplication::processEvents();
        return !prog.wasCanceled();
    }, &err, &words);
    prog.close();
    if (!ok) {
        QMessageBox::warning(this, tr("OCR"), err);
        return;
    }
    emit statusMessage(tr("%n word(s) recognized", "", words));
}

void DocumentTab::findReplace() {
    if (!checkPermission(kPermModify, tr("edit the document"))) return;
    QDialog d(this);
    d.setWindowTitle(tr("Find and replace"));
    auto* form = new QFormLayout(&d);
    auto* find = new QLineEdit(&d);
    find->setText(m_view->selectedText().trimmed().left(200));
    if (find->text().isEmpty()) find->setText(m_lastQuery);
    auto* with = new QLineEdit(&d);
    form->addRow(tr("&Find:"), find);
    form->addRow(tr("&Replace with:"), with);
    auto* matchCase = new QCheckBox(tr("Match capital and small letters"), &d);
    auto* whole = new QCheckBox(tr("Whole words only"), &d);
    whole->setChecked(true);
    auto* thisPage = new QCheckBox(tr("Only on this page"), &d);
    form->addRow(matchCase);
    form->addRow(whole);
    form->addRow(thisPage);
    auto* result = new QLabel(&d);
    result->setWordWrap(true);
    result->setAccessibleName(tr("Result"));
    form->addRow(result);
    auto* bb = new QDialogButtonBox(&d);
    QPushButton* count = bb->addButton(tr("How many?"), QDialogButtonBox::ActionRole);
    QPushButton* all = bb->addButton(tr("Replace all"), QDialogButtonBox::AcceptRole);
    QPushButton* close = bb->addButton(QDialogButtonBox::Close);
    close->setText(tr("Close"));
    all->setDefault(true);
    form->addRow(bb);
    auto options = [&] {
        textedit::ReplaceOptions o;
        o.matchCase = matchCase->isChecked();
        o.wholeWord = whole->isChecked();
        o.onlyPage = thisPage->isChecked() ? m_view->currentPage() : -1;
        return o;
    };
    connect(count, &QPushButton::clicked, &d, [&] {
        if (find->text().isEmpty()) return;
        QApplication::setOverrideCursor(Qt::WaitCursor);
        const int n = textedit::countMatches(*m_doc, find->text(), options());
        QApplication::restoreOverrideCursor();
        result->setText(n == 0 ? tr("\"%1\" is not in the text of the document.").arg(find->text())
                               : tr("Found %n time(s).", "", n));
    });
    connect(all, &QPushButton::clicked, &d, [&] {
        if (find->text().isEmpty()) {
            find->setFocus();
            return;
        }
        QProgressDialog prog(tr("Replacing..."), tr("Stop"), 0, m_doc->pageCount(), &d);
        prog.setWindowModality(Qt::WindowModal);
        prog.setMinimumDuration(500);
        QList<int> pages;
        const int n = textedit::replaceAll(*m_doc, find->text(), with->text(), options(), &pages, [&](int done, int total) {
            prog.setMaximum(total);
            prog.setValue(done);
            QApplication::processEvents();
            return !prog.wasCanceled();
        });
        prog.close();
        if (n == 0) {
            // there, but only in the recognized text of a scan (a picture of the words)
            if (textedit::countMatches(*m_doc, find->text(), options()) > 0)
                result->setText(tr("\"%1\" is only in scanned pages, where the words are a picture, so it cannot be replaced there. "
                                   "To change a word on a scan, cover it with Comment > Add text (white background).")
                                    .arg(find->text()));
            else
                result->setText(tr("\"%1\" is not in the text of the document, so nothing was replaced. "
                                   "(Text in a scanned page has to be recognized first: Tools > Recognize text.)")
                                    .arg(find->text()));
            return;
        }
        result->setText(tr("Replaced %n time(s)", "", n) + QStringLiteral(" ") + tr("on %n page(s). Ctrl+Z undoes all of it.", "", int(pages.size())));
        if (!pages.isEmpty()) m_view->goToPage(pages.first());
        emit statusMessage(tr("Replaced %n time(s)", "", n));
    });
    connect(close, &QPushButton::clicked, &d, &QDialog::accept);
    d.resize(460, d.sizeHint().height());
    d.exec();
}

void DocumentTab::prepareForm() {
    if (!checkPermission(kPermModify, tr("add form fields")) || !confirmFormEditOnSigned()) return;
    QProgressDialog prog(tr("Looking for places to fill in..."), tr("Cancel"), 0, m_doc->pageCount(), this);
    prog.setWindowModality(Qt::WindowModal);
    prog.setMinimumDuration(300);
    const auto found = formdetect::detect(*m_doc, {}, [&](int done, int total) {
        prog.setMaximum(total);
        prog.setValue(done);
        QApplication::processEvents();
        return !prog.wasCanceled();
    });
    const bool canceled = prog.wasCanceled();
    prog.close();
    if (canceled) return;
    if (found.isEmpty()) {
        QMessageBox::information(this, tr("Prepare form"),
                                 m_doc->charCount(m_view->currentPage()) < 20
                                     ? tr("No text was found in this document, so its labels cannot be read. If it is a scan, first run Tools > Recognize text (OCR).")
                                     : tr("No places to fill in were found. You can draw fields yourself with Forms > Add form field."));
        return;
    }
    int added = 0;
    QProgressDialog prog2(tr("Adding the fields..."), QString(), 0, int(found.size()), this);
    prog2.setWindowModality(Qt::WindowModal);
    prog2.setMinimumDuration(300);
    const QByteArray bytes = formdetect::makeFields(*m_doc, found, &added, [&](int done, int) {
        prog2.setValue(done);
        QApplication::processEvents();
    });
    prog2.close();
    if (added == 0 || !applyBytes(bytes, tr("Prepare form"))) return;
    m_doc->setFormHighlight(true);
    QMessageBox::information(this, tr("Prepare form"),
                             tr("%n field(s) were added. Click a field to type in it, and press Tab to go to the next one.", "", added) +
                                 QStringLiteral("\n\n") +
                                 tr("A field in the wrong place: choose Forms > Add form field and click it to delete it. "
                                    "Undo (Ctrl+Z) removes all the new fields at once."));
}

void DocumentTab::onFormFieldClicked(int page, QPointF pos, QPoint globalPos) {
    const QByteArray bytes = m_doc->saveToBytes();
    const QPointF pdfPt = m_doc->pageGeom(page).toPdf(pos);
    QString name;
    for (const auto& f : qpdftools::listFields(bytes, m_doc->password()))
        if (f.page == page && f.rect.contains(pdfPt)) name = f.name;
    QMenu menu(this);
    if (name.isEmpty()) {
        QAction* add = menu.addAction(Icons::get("forms"), tr("Add a field here..."));
        if (menu.exec(globalPos) == add) onRequestFormField(page, QRectF(pos, QSizeF()));
        return;
    }
    QAction* del = menu.addAction(Icons::get("trash"), tr("Delete field \"%1\"").arg(name));
    if (menu.exec(globalPos) != del) return;
    if (!checkPermission(kPermModify, tr("delete form fields")) || !confirmFormEditOnSigned()) return;
    auto r = qpdftools::removeFieldAt(bytes, m_doc->password(), page, pdfPt);
    if (!r.ok()) {
        QMessageBox::critical(this, tr("Form field"), r.error);
        return;
    }
    if (applyBytes(r.data, tr("Delete form field"))) emit statusMessage(tr("Field \"%1\" deleted").arg(name));
}

void DocumentTab::onRequestCrop(int page, QRectF rect) {
    if (!checkPermission(kPermAssemble, tr("crop pages"))) return;
    QMessageBox box(this);
    box.setWindowTitle(tr("Crop pages"));
    box.setText(tr("Crop to the selected area?"));
    auto* one = box.addButton(tr("This page"), QMessageBox::AcceptRole);
    auto* all = box.addButton(tr("All pages"), QMessageBox::AcceptRole);
    box.addButton(tr("Cancel"), QMessageBox::RejectRole);
    box.exec();
    QList<int> pages;
    if (box.clickedButton() == one) pages = {page};
    else if (box.clickedButton() == all)
        for (int i = 0; i < m_doc->pageCount(); ++i) pages << i;
    if (!pages.isEmpty()) m_doc->setCropBox(pages, rect);
    m_view->setTool(PdfView::Tool::Select);
}

void DocumentTab::onRequestSnapshot(int page, QRectF rect) {
    const double scale = 200.0 / 72.0;
    QImage img = m_doc->render(page, scale, true);
    QImage part = img.copy(QRectF(rect.topLeft() * scale, rect.size() * scale).toRect());
    QApplication::clipboard()->setImage(part);
    emit statusMessage(tr("Snapshot copied to the clipboard"));
    // show what was taken, and what can be done with it (a copy alone is easy to miss)
    QDialog dlg(this);
    dlg.setWindowTitle(tr("Snapshot"));
    auto* lay = new QVBoxLayout(&dlg);
    auto* msg = new QLabel(tr("The picture of this area was copied. Paste it (Ctrl+V) into Word, an e-mail or a chat, "
                              "or save it as a picture file."), &dlg);
    msg->setWordWrap(true);
    lay->addWidget(msg);
    auto* pic = new QLabel(&dlg);
    pic->setPixmap(QPixmap::fromImage(part.width() > 640 || part.height() > 420 ? part.scaled(640, 420, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                                                                               : part));
    pic->setAlignment(Qt::AlignCenter);
    pic->setFrameShape(QFrame::Box);
    pic->setAccessibleName(tr("The snapshot"));
    lay->addWidget(pic);
    auto* box = new QDialogButtonBox(&dlg);
    QPushButton* saveBtn = box->addButton(tr("Save as picture..."), QDialogButtonBox::ActionRole);
    box->addButton(QDialogButtonBox::Close);
    lay->addWidget(box);
    connect(box, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    connect(saveBtn, &QPushButton::clicked, &dlg, [&] {
        const QString base = QFileInfo(m_doc->filePath()).completeBaseName();
        const QString path = QFileDialog::getSaveFileName(&dlg, tr("Save the snapshot"),
                                                          QDir(QStandardPaths::writableLocation(QStandardPaths::PicturesLocation))
                                                              .filePath((base.isEmpty() ? tr("snapshot") : base) + QStringLiteral(".png")),
                                                          tr("Pictures (*.png *.jpg)"));
        if (path.isEmpty()) return;
        if (part.save(path)) {
            emit statusMessage(tr("Saved: %1").arg(QDir::toNativeSeparators(path)));
            dlg.accept();
        } else {
            QMessageBox::warning(&dlg, tr("Snapshot"), tr("The picture could not be saved there."));
        }
    });
    dlg.exec();
}

void DocumentTab::onAnnotationActivated(int page, int index) {
    AnnotInfo info;
    for (const auto& a : m_doc->annotations(page))
        if (a.index == index) info = a;
    if (info.index < 0) return;
    tools::TextStyle st;
    if (!info.layer.isEmpty() && tools::decodeTextStyle(info.layer, &st)) {  // a text box: type in it, on the page
        if (!checkPermission(kPermModify, tr("edit the document"))) return;
        // a header or footer is edited as it was typed: with {page} where the page number goes
        m_view->beginTextBox(page, tools::layerOwnRect(info.layer, info.rect), false, index, st.repeat.isEmpty() ? info.contents : st.repeat, st);
        return;
    }
    bool ok;
    if (tools::isImageLayer(info.layer)) {  // a picture: what a screen reader says for it
        const QString alt = QInputDialog::getText(this, tr("Picture description"),
                                                  tr("Describe the picture for people who cannot see it (a screen reader reads this):"),
                                                  QLineEdit::Normal, info.contents, &ok).trimmed();
        if (ok && alt != info.contents) m_doc->setAnnotationContents(page, index, alt);
        return;
    }
    if (info.subtype == FPDF_ANNOT_FREETEXT) {  // a text box of another program: from now on one of Yeria's, so that it shows what is typed
        if (!checkPermission(kPermModify, tr("edit the document"))) return;
        st.color = Qt::black;
        m_view->beginTextBox(page, info.rect, false, index, info.contents, st);
        return;
    }
    showSidebarPage(2);
    m_annots->edit(page, index);
}

void DocumentTab::onContextMenu(int page, QPointF pos, QPoint global) {
    QMenu m(this);
    int annotPage = -1;
    int annot = m_view->selectedAnnotation(&annotPage);
    if (annot >= 0 && annotPage == page) {
        const QString layer = m_doc->annotations(page).value(annot).layer;
        const bool textBox = tools::isTextLayer(layer);
        const bool picture = tools::isImageLayer(layer);
        const AnnotInfo info = m_doc->annotations(page).value(annot);
        tools::LineShape line;
        const bool isLine = tools::decodeLineLayer(layer, info.rect, &line);
        if (isLine) {  // a line or an arrow: its colour, width and head
            auto redraw = [=, this](const tools::LineShape& ln) {
                const int idx = tools::addLineLayer(*m_doc, page, ln, annot);
                Q_UNUSED(idx);
            };
            m.addAction(Icons::get("palette"), tr("Change color..."), this, [=, this] {
                const QColor c = QColorDialog::getColor(line.color, this);
                if (!c.isValid()) return;
                tools::LineShape ln = line;
                ln.color = c;
                redraw(ln);
            });
            QMenu* widths = m.addMenu(tr("Line width"));
            for (double w : {1.0, 2.0, 3.0, 5.0, 8.0}) {
                QAction* wa = widths->addAction(tr("%1 pt").arg(w), this, [=] {
                    tools::LineShape ln = line;
                    ln.width = w;
                    redraw(ln);
                });
                wa->setCheckable(true);
                wa->setChecked(std::abs(line.width - w) < 0.01);
            }
            m.addAction(line.arrow ? tr("Remove the arrow head") : tr("Add an arrow head"), this, [=] {
                tools::LineShape ln = line;
                ln.arrow = !ln.arrow;
                redraw(ln);
            });
            m.addAction(tr("Turn the arrow around"), this, [=] {
                tools::LineShape ln = line;
                std::swap(ln.a, ln.b);
                redraw(ln);
            });
        } else if (textBox) {
            m.addAction(Icons::get("pencil"), tr("Edit text"), this, [=, this] { onAnnotationActivated(page, annot); });
            m.addAction(Icons::get("typography"), tr("Text box formatting..."), this, [=, this] { textBoxFormatting(page, annot); });
        } else if (picture) {
            m.addAction(Icons::get("accessible"), tr("Picture description..."), this, [=, this] { onAnnotationActivated(page, annot); });
        } else {
            m.addAction(Icons::get("pencil"), tr("Edit comment..."), this, [=, this] { onAnnotationActivated(page, annot); });
            m.addAction(Icons::get("palette"), tr("Change color..."), this, [=, this] {
                QColor c = QColorDialog::getColor(m_view->color(), this);
                if (c.isValid()) proof::setColor(*m_doc, page, annot, c);
            });
        }
        tools::ShapeStyle shape;
        const bool isShape = tools::decodeShapeLayer(layer, &shape);
        if (isShape) {  // a rectangle, an ellipse, a white-out: its colour
            m.addAction(Icons::get("palette"), tr("Change color..."), this, [=, this] {
                const bool filled = shape.fill.alpha() > 0;
                const QColor c = QColorDialog::getColor(filled ? shape.fill : shape.stroke, this);
                if (!c.isValid()) return;
                tools::ShapeStyle ns = shape;
                if (filled) ns.fill = c;
                else ns.stroke = c;
                tools::addShapeLayer(*m_doc, page, tools::layerOwnRect(layer, info.rect), ns, annot);
            });
        }
        if (!layer.isEmpty()) {  // anything Yeria put on the page turns
            m.addAction(Icons::get("rotate-clockwise"), tr("Turn right (90 degrees)"), this, [=, this] {
                const int again = tools::turnLayer(*m_doc, page, annot, 90);
                if (again >= 0) m_view->selectAnnotation(page, again);
            });
            m.addAction(Icons::get("rotate"), tr("Turn left (90 degrees)"), this, [=, this] {
                const int again = tools::turnLayer(*m_doc, page, annot, -90);
                if (again >= 0) m_view->selectAnnotation(page, again);
            });
        }
        m.addAction(Icons::get("trash"), isShape ? tr("Delete") : isLine ? (line.arrow ? tr("Delete arrow") : tr("Delete line")) : textBox ? tr("Delete text box") : picture ? tr("Delete picture") : tr("Delete comment"), this,
                    [=, this] { m_doc->removeAnnotation(page, annot); });
        m.addSeparator();
    }
    if (m_view->hasSelection()) {
        m.addAction(Icons::get("copy"), tr("Copy"), m_view, &PdfView::copySelection);
        QVector<QRectF> rects = m_view->selectionRects();
        int sp = m_view->selectionPage();
        using Tool = PdfView::Tool;
        for (const auto& [tool, icon, name] : {std::tuple<Tool, const char*, QString>{Tool::Highlight, "highlight", tr("Highlight")},
                                               {Tool::Underline, "underline", tr("Underline")},
                                               {Tool::Strikeout, "proof-delete", tr("Delete (strike out)")},
                                               {Tool::ReplaceText, "proof-replace", tr("Replace with other words...")},
                                               {Tool::InsertText, "proof-insert", tr("Insert words after it...")},
                                               {Tool::CommentText, "proof-comment", tr("Comment on these words...")}}) {
            const Tool t = tool;
            m.addAction(Icons::get(QLatin1String(icon)), name, this, [this, t] { m_view->applyToSelection(t); });
        }
        m.addAction(Icons::get("eraser"), tr("Mark for redaction"), this, [=, this] {
            m_view->addRedactionMarks({{sp, rects}});
            m_view->clearSelection();
        });
        m.addAction(Icons::get("search"), tr("Search for this text"), this, [this] {
            showSearch();
            runSearch();
        });
        m.addSeparator();
    }
    m.addAction(tr("Select all text on page"), m_view, &PdfView::selectAllOnPage);
    if (page >= 0) {
        m.addSeparator();
        m.addAction(Icons::get("note"), tr("Add note here"), this, [=, this] { onRequestNote(page, pos); });
        m.addAction(Icons::get("rotate-clockwise"), tr("Rotate page right"), this, [=, this] { m_doc->rotatePages({page}, 1); });
        m.addAction(Icons::get("rotate"), tr("Rotate page left"), this, [=, this] { m_doc->rotatePages({page}, -1); });
        m.addAction(Icons::get("file-export"), tr("Extract page..."), this, [=, this] { extractPagesDialog({page}); });
        m.addAction(Icons::get("trash"), tr("Delete page"), this, [=, this] {
            if (m_doc->pageCount() > 1 && QMessageBox::question(this, tr("Delete page"), tr("Delete page %1?").arg(page + 1)) == QMessageBox::Yes)
                m_doc->deletePages({page});
        });
    }
    m.exec(global);
}

}  // namespace yeria
