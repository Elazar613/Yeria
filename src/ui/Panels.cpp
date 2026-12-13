#include "ui/Panels.h"

#include "app/Icons.h"
#include "core/RenderWorker.h"
#include "core/Tools.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QDragEnterEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QMimeData>
#include <QPainter>
#include <QPushButton>
#include <QSaveFile>
#include <QScrollBar>
#include <QTextBrowser>
#include <QToolBar>
#include <QVBoxLayout>

#include <fpdf_annot.h>

#include <windows.h>
#include <wincrypt.h>
#include <cryptuiapi.h>

namespace yeria {

// =============================================================== ThumbnailPanel
ThumbnailPanel::ThumbnailPanel(QWidget* parent) : QListWidget(parent) {
    setViewMode(QListView::IconMode);
    setFlow(QListView::LeftToRight);
    setWrapping(true);
    setResizeMode(QListView::Adjust);
    setMovement(QListView::Snap);
    setSelectionMode(QAbstractItemView::ExtendedSelection);
    setDragDropMode(QAbstractItemView::DragDrop);
    setDefaultDropAction(Qt::MoveAction);
    setAcceptDrops(true);
    setDropIndicatorShown(true);
    setUniformItemSizes(true);
    setSpacing(6);
    setIconSize(QSize(m_thumbWidth, int(m_thumbWidth * 1.41)));
    setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);
    setFrameShape(QFrame::NoFrame);
    m_timer.setSingleShot(true);
    m_timer.setInterval(40);
    connect(&m_timer, &QTimer::timeout, this, &ThumbnailPanel::requestVisible);
    connect(RenderWorker::instance(), &RenderWorker::rendered, this, &ThumbnailPanel::onRendered, Qt::QueuedConnection);
    connect(this, &QListWidget::itemClicked, this, [this](QListWidgetItem* it) { emit pageActivated(row(it)); });
    connect(this, &QListWidget::itemActivated, this, [this](QListWidgetItem* it) { emit pageActivated(row(it)); });
}

ThumbnailPanel::~ThumbnailPanel() { RenderWorker::instance()->clear(quintptr(this)); }

void ThumbnailPanel::setDocument(PdfDocument* doc) {
    if (m_doc) disconnect(m_doc, nullptr, this, nullptr);
    m_doc = doc;
    if (m_doc) {
        connect(m_doc, &PdfDocument::structureChanged, this, &ThumbnailPanel::rebuild);
        connect(m_doc, &PdfDocument::pageChanged, this, &ThumbnailPanel::onPageChanged);
    }
    rebuild();
}

void ThumbnailPanel::rebuild() {
    RenderWorker::instance()->clear(quintptr(this));
    m_have.clear();
    clear();
    if (!m_doc) return;
    const int n = m_doc->pageCount();
    QPixmap blank(iconSize());
    blank.fill(Qt::white);
    for (int i = 0; i < n; ++i) {
        auto* it = new QListWidgetItem(QIcon(blank), m_doc->pageLabel(i).isEmpty() ? QString::number(i + 1) : m_doc->pageLabel(i));
        it->setTextAlignment(Qt::AlignHCenter);
        it->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable | Qt::ItemIsDragEnabled);
        it->setToolTip(tr("Page %1").arg(i + 1));
        addItem(it);
    }
    setGridSize(QSize(m_thumbWidth + 24, int(m_thumbWidth * 1.41) + fontMetrics().height() + 20));
    m_timer.start();
}

void ThumbnailPanel::onPageChanged(int page) {
    m_have.remove(page);
    m_timer.start();
}

void ThumbnailPanel::setCurrentPage(int page) {
    if (page < 0 || page >= count()) return;
    if (selectedPages().size() <= 1) {
        QSignalBlocker b(this);
        setCurrentRow(page, QItemSelectionModel::ClearAndSelect);
    }
    scrollToItem(item(page), QAbstractItemView::EnsureVisible);
}

QList<int> ThumbnailPanel::selectedPages() const {
    QList<int> out;
    for (const QModelIndex& i : selectionModel()->selectedIndexes()) out << i.row();
    std::sort(out.begin(), out.end());
    return out;
}

void ThumbnailPanel::requestVisible() {
    if (!m_doc) return;
    QRect vr = viewport()->rect();
    const double dpr = devicePixelRatioF();
    for (int i = 0; i < count(); ++i) {
        if (m_have.value(i)) continue;
        QRect r = visualItemRect(item(i));
        if (!r.intersects(vr.adjusted(0, -vr.height(), 0, vr.height()))) continue;
        QSizeF ps = m_doc->pageSizeQuick(i);
        double s = std::min(m_thumbWidth / ps.width(), m_thumbWidth * 1.41 / ps.height()) * dpr;
        RenderWorker::instance()->request({quintptr(this), m_doc->core(), i, s, true});
        m_have[i] = true;
    }
}

void ThumbnailPanel::onRendered(quintptr client, const void* core, int page, double, const QImage& img, const QRect& clip) {
    if (!clip.isEmpty()) return;
    if (client != quintptr(this) || !m_doc || core != m_doc->core().get() || page >= count()) return;
    QPixmap pm(iconSize() * devicePixelRatioF());
    pm.setDevicePixelRatio(devicePixelRatioF());
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    QSizeF s = QSizeF(img.size()) / devicePixelRatioF();
    QRectF target((iconSize().width() - s.width()) / 2, (iconSize().height() - s.height()) / 2, s.width(), s.height());
    p.fillRect(target.translated(1.5, 2), QColor(0, 0, 0, 60));
    p.drawImage(target, img);
    p.setPen(QColor(0, 0, 0, 80));
    p.drawRect(target);
    p.end();
    item(page)->setIcon(QIcon(pm));
}

void ThumbnailPanel::resizeEvent(QResizeEvent* e) {
    QListWidget::resizeEvent(e);
    m_timer.start();
}

void ThumbnailPanel::scrollContentsBy(int dx, int dy) {
    QListWidget::scrollContentsBy(dx, dy);
    m_timer.start();
}

static QStringList pdfUrls(const QMimeData* md) {
    QStringList out;
    if (!md->hasUrls()) return out;
    for (const QUrl& u : md->urls()) {
        QString f = u.toLocalFile();
        QString ext = QFileInfo(f).suffix().toLower();
        if (ext == "pdf" || ext == "png" || ext == "jpg" || ext == "jpeg" || ext == "bmp" || ext == "tif" || ext == "tiff") out << f;
    }
    return out;
}

void ThumbnailPanel::dragEnterEvent(QDragEnterEvent* e) {
    if (e->source() == this || !pdfUrls(e->mimeData()).isEmpty()) {
        e->acceptProposedAction();
        if (e->source() == this) QListWidget::dragEnterEvent(e);
    }
}

void ThumbnailPanel::dragMoveEvent(QDragMoveEvent* e) {
    if (e->source() == this) {
        QListWidget::dragMoveEvent(e);
        e->accept();
    } else if (!pdfUrls(e->mimeData()).isEmpty()) {
        e->acceptProposedAction();
    }
}

void ThumbnailPanel::dropEvent(QDropEvent* e) {
    QPoint pos = e->position().toPoint();
    QModelIndex idx = indexAt(pos);
    int target = idx.isValid() ? idx.row() : count();
    if (idx.isValid()) {
        QRect r = visualRect(idx);
        bool after = isRightToLeft() ? pos.x() < r.center().x() : pos.x() > r.center().x();
        if (after) ++target;
    }
    if (e->source() == this) {
        QList<int> sel = selectedPages();
        int before = int(std::count_if(sel.begin(), sel.end(), [target](int p) { return p < target; }));
        int dest = target - before;
        e->setDropAction(Qt::IgnoreAction);
        e->accept();
        if (!sel.isEmpty()) emit requestMove(sel, dest);
        return;
    }
    QStringList files = pdfUrls(e->mimeData());
    if (!files.isEmpty()) {
        e->acceptProposedAction();
        emit requestInsertFiles(files, target);
    }
}

void ThumbnailPanel::keyPressEvent(QKeyEvent* e) {
    if (e->key() == Qt::Key_Delete && !selectedPages().isEmpty()) {
        emit requestDelete(selectedPages());
        return;
    }
    QListWidget::keyPressEvent(e);
}

void ThumbnailPanel::contextMenuEvent(QContextMenuEvent* e) {
    if (!m_doc) return;
    QList<int> sel = selectedPages();
    QModelIndex idx = indexAt(e->pos());
    if (idx.isValid() && !sel.contains(idx.row())) {
        setCurrentRow(idx.row(), QItemSelectionModel::ClearAndSelect);
        sel = {idx.row()};
    }
    int at = sel.isEmpty() ? count() : sel.last() + 1;
    QMenu m(this);
    if (!sel.isEmpty()) {
        m.addAction(Icons::get("rotate-clockwise"), tr("Rotate right"), this, [=, this] { emit requestRotate(sel, 1); });
        m.addAction(Icons::get("rotate"), tr("Rotate left"), this, [=, this] { emit requestRotate(sel, -1); });
        m.addSeparator();
        m.addAction(Icons::get("file-export"), tr("Extract pages..."), this, [=, this] { emit requestExtract(sel); });
        m.addAction(Icons::get("printer"), tr("Print pages..."), this, [=, this] { emit requestPrint(sel); });
        m.addAction(Icons::get("trash"), tr("Delete pages"), this, [=, this] { emit requestDelete(sel); });
        m.addSeparator();
    }
    m.addAction(Icons::get("file-plus"), tr("Insert blank page"), this, [=, this] { emit requestInsertBlank(at); });
    m.addAction(Icons::get("file-import"), tr("Insert pages from file..."), this, [=, this] { emit requestInsertFile(at); });
    m.exec(e->globalPos());
}

// =============================================================== OutlinePanel
OutlinePanel::OutlinePanel(QWidget* parent) : QTreeWidget(parent) {
    setHeaderHidden(true);
    setFrameShape(QFrame::NoFrame);
    setUniformRowHeights(true);
    setExpandsOnDoubleClick(false);
    connect(this, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* it) {
        int p = it->data(0, Qt::UserRole).toInt();
        if (p >= 0) emit pageActivated(p);
    });
}

void OutlinePanel::setDocument(PdfDocument* doc) {
    if (m_doc) disconnect(m_doc, nullptr, this, nullptr);
    m_doc = doc;
    if (m_doc) connect(m_doc, &PdfDocument::structureChanged, this, &OutlinePanel::rebuild);
    rebuild();
}

void OutlinePanel::rebuild() {
    clear();
    if (!m_doc) return;
    std::function<void(QTreeWidgetItem*, const QVector<OutlineNode>&)> add = [&](QTreeWidgetItem* parent, const QVector<OutlineNode>& nodes) {
        for (const auto& n : nodes) {
            auto* it = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(this);
            it->setText(0, n.title);
            it->setToolTip(0, n.page >= 0 ? tr("%1 (page %2)").arg(n.title).arg(n.page + 1) : n.title);
            it->setData(0, Qt::UserRole, n.page);
            add(it, n.children);
        }
    };
    add(nullptr, m_doc->outline());
    if (topLevelItemCount() < 15) expandToDepth(0);
}

// =============================================================== AnnotationPanel
AnnotationPanel::AnnotationPanel(QWidget* parent) : QTreeWidget(parent) {
    setHeaderHidden(true);
    setFrameShape(QFrame::NoFrame);
    setWordWrap(true);
    m_timer.setSingleShot(true);
    m_timer.setInterval(300);
    connect(&m_timer, &QTimer::timeout, this, &AnnotationPanel::rebuild);
    connect(this, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* it) {
        int page = it->data(0, Qt::UserRole).toInt();
        int idx = it->data(0, Qt::UserRole + 1).toInt();
        if (idx >= 0) emit pageActivated(page);
    });
    connect(this, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* it) {
        int idx = it->data(0, Qt::UserRole + 1).toInt();
        if (idx >= 0) emit annotationActivated(it->data(0, Qt::UserRole).toInt(), idx);
    });
}

void AnnotationPanel::setDocument(PdfDocument* doc) {
    if (m_doc) disconnect(m_doc, nullptr, this, nullptr);
    m_doc = doc;
    if (m_doc) {
        connect(m_doc, &PdfDocument::structureChanged, &m_timer, qOverload<>(&QTimer::start));
        connect(m_doc, &PdfDocument::pageChanged, &m_timer, qOverload<>(&QTimer::start));
    }
    rebuild();
}

static QString annotIcon(int subtype) {
    switch (subtype) {
    case FPDF_ANNOT_HIGHLIGHT: return "highlight";
    case FPDF_ANNOT_UNDERLINE: return "underline";
    case FPDF_ANNOT_STRIKEOUT: return "strikethrough";
    case FPDF_ANNOT_INK: return "pencil";
    case FPDF_ANNOT_SQUARE: return "square";
    case FPDF_ANNOT_CIRCLE: return "circle";
    case FPDF_ANNOT_LINE: return "line";
    case FPDF_ANNOT_FREETEXT: return "typography";
    case FPDF_ANNOT_STAMP: return "certificate";
    case FPDF_ANNOT_FILEATTACHMENT: return "paperclip";
    default: return "message";
    }
}

void AnnotationPanel::rebuild() {
    clear();
    if (!m_doc) return;
    const int n = m_doc->pageCount();
    if (n > 3000) return;  // avoid loading huge documents just for the list
    for (int p = 0; p < n; ++p) {
        QTreeWidgetItem* pageItem = nullptr;
        for (const auto& a : m_doc->annotations(p)) {
            if (a.subtype == FPDF_ANNOT_LINK || a.subtype == FPDF_ANNOT_POPUP || a.subtype == FPDF_ANNOT_WIDGET) continue;
            if (!pageItem) {
                pageItem = new QTreeWidgetItem(this);
                pageItem->setText(0, tr("Page %1").arg(p + 1));
                pageItem->setData(0, Qt::UserRole, p);
                pageItem->setData(0, Qt::UserRole + 1, -1);
                pageItem->setFirstColumnSpanned(true);
            }
            auto* it = new QTreeWidgetItem(pageItem);
            QString text = annotSubtypeName(a.subtype);
            if (!a.author.isEmpty()) text += QStringLiteral(" · ") + a.author;
            if (!a.contents.isEmpty()) text += QStringLiteral("\n") + a.contents.left(200);
            it->setText(0, text);
            it->setIcon(0, a.color.isValid() ? Icons::colored(annotIcon(a.subtype), a.color.darker(110)) : Icons::get(annotIcon(a.subtype)));
            it->setData(0, Qt::UserRole, p);
            it->setData(0, Qt::UserRole + 1, a.index);
        }
        if (m_doc->core()->pages.size() > 64) m_doc->core()->closePage(p);
    }
    expandAll();
}

void AnnotationPanel::contextMenuEvent(QContextMenuEvent* e) {
    QTreeWidgetItem* it = itemAt(e->pos());
    if (!it || it->data(0, Qt::UserRole + 1).toInt() < 0 || !m_doc) return;
    int page = it->data(0, Qt::UserRole).toInt(), idx = it->data(0, Qt::UserRole + 1).toInt();
    QMenu m(this);
    m.addAction(Icons::get("pencil"), tr("Edit text..."), this, [=, this] { emit annotationActivated(page, idx); });
    m.addAction(Icons::get("trash"), tr("Delete"), this, [=, this] { m_doc->removeAnnotation(page, idx); });
    m.exec(e->globalPos());
}

void AnnotationPanel::keyPressEvent(QKeyEvent* e) {
    QTreeWidgetItem* it = currentItem();
    if (e->key() == Qt::Key_Delete && it && it->data(0, Qt::UserRole + 1).toInt() >= 0 && m_doc) {
        m_doc->removeAnnotation(it->data(0, Qt::UserRole).toInt(), it->data(0, Qt::UserRole + 1).toInt());
        return;
    }
    QTreeWidget::keyPressEvent(e);
}

// =============================================================== AttachmentPanel
AttachmentPanel::AttachmentPanel(QWidget* parent) : QWidget(parent) {
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(0, 0, 0, 0);
    auto* tb = new QToolBar(this);
    tb->setIconSize(QSize(16, 16));
    tb->addAction(Icons::get("plus"), tr("Add file"), this, &AttachmentPanel::addFile);
    tb->addAction(Icons::get("device-floppy"), tr("Save attachment"), this, &AttachmentPanel::saveSelected);
    tb->addAction(Icons::get("trash"), tr("Remove attachment"), this, &AttachmentPanel::removeSelected);
    lay->addWidget(tb);
    m_list = new QTreeWidget(this);
    m_list->setHeaderLabels({tr("Name"), tr("Size")});
    m_list->setRootIsDecorated(false);
    m_list->setFrameShape(QFrame::NoFrame);
    lay->addWidget(m_list);
    connect(m_list, &QTreeWidget::itemDoubleClicked, this, &AttachmentPanel::saveSelected);
}

void AttachmentPanel::setDocument(PdfDocument* doc) {
    m_doc = doc;
    rebuild();
}

int AttachmentPanel::count() const { return m_list->topLevelItemCount(); }

void AttachmentPanel::rebuild() {
    m_list->clear();
    if (!m_doc) return;
    for (const auto& a : m_doc->attachments()) {
        auto* it = new QTreeWidgetItem(m_list);
        it->setText(0, a.name);
        it->setText(1, a.size >= 0 ? QLocale().formattedDataSize(a.size) : QString());
        it->setIcon(0, Icons::get("paperclip"));
        it->setData(0, Qt::UserRole, a.index);
    }
    m_list->resizeColumnToContents(0);
}

void AttachmentPanel::saveSelected() {
    QTreeWidgetItem* it = m_list->currentItem();
    if (!it || !m_doc) return;
    QString name = it->text(0);
    QString path = QFileDialog::getSaveFileName(this, tr("Save attachment"), name);
    if (path.isEmpty()) return;
    QSaveFile f(path);
    QByteArray data = m_doc->attachmentData(it->data(0, Qt::UserRole).toInt());
    if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size() || !f.commit())
        QMessageBox::warning(this, tr("Save attachment"), f.errorString());
}

void AttachmentPanel::addFile() {
    if (!m_doc) return;
    QString path = QFileDialog::getOpenFileName(this, tr("Attach file"));
    if (path.isEmpty()) return;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return;
    m_doc->addAttachment(QFileInfo(path).fileName(), f.readAll());
    rebuild();
}

void AttachmentPanel::removeSelected() {
    QTreeWidgetItem* it = m_list->currentItem();
    if (!it || !m_doc) return;
    m_doc->removeAttachment(it->data(0, Qt::UserRole).toInt());
    rebuild();
}

// =============================================================== SignaturePanel
SignaturePanel::SignaturePanel(QWidget* parent) : QWidget(parent) {
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(4, 4, 4, 4);
    m_summary = new QLabel(this);
    m_summary->setWordWrap(true);
    lay->addWidget(m_summary);
    m_list = new QTreeWidget(this);
    m_list->setHeaderHidden(true);
    m_list->setFrameShape(QFrame::NoFrame);
    m_list->setWordWrap(true);
    lay->addWidget(m_list, 1);
    auto* refresh = new QPushButton(Icons::get("refresh"), tr("Verify again"), this);
    lay->addWidget(refresh);
    connect(refresh, &QPushButton::clicked, this, &SignaturePanel::verify);
    connect(m_list, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* it) {
        int i = it->data(0, Qt::UserRole).toInt();
        if (i >= 0 && i < m_results.size() && m_results[i].page >= 0) emit pageActivated(m_results[i].page);
    });
    connect(m_list, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* it) { showDetails(it->data(0, Qt::UserRole).toInt()); });
}

void SignaturePanel::setDocument(PdfDocument* doc) {
    m_doc = doc;
    verify();
}

void SignaturePanel::verify() {
    m_list->clear();
    m_results.clear();
    if (!m_doc || m_doc->filePath().isEmpty() || m_doc->signatureCount() == 0) {
        m_summary->setText(tr("This document is not digitally signed."));
        emit verified(m_results);
        return;
    }
    QFile f(m_doc->filePath());
    if (!f.open(QIODevice::ReadOnly)) return;
    m_results = verifySignatures(f.readAll());
    int good = 0;
    for (int i = 0; i < m_results.size(); ++i) {
        const auto& s = m_results[i];
        bool ok = s.integrityOk && s.certificateTrusted;
        if (ok) ++good;
        auto* it = new QTreeWidgetItem(m_list);
        QString status = !s.integrityOk ? tr("INVALID - %1").arg(s.error)
                         : !s.certificateTrusted ? tr("Valid, but the signer's identity is not verified")
                                                 : tr("Valid signature");
        if (s.integrityOk && !s.coversWholeDocument) status += QStringLiteral("\n") + tr("The document was changed after this signature");
        QString title = s.isDocumentTimestamp ? tr("Document timestamp") : (s.isCertification ? tr("Certified by %1") : tr("Signed by %1")).arg(s.signerName);
        it->setText(0, QStringLiteral("%1\n%2\n%3").arg(title, QLocale().toString(s.signingTime, QLocale::ShortFormat), status));
        it->setIcon(0, !s.integrityOk ? Icons::colored("circle-x", QColor(200, 30, 30))
                       : (ok && s.coversWholeDocument) ? Icons::colored("circle-check", QColor(20, 150, 60))
                                                      : Icons::colored("alert-triangle", QColor(220, 150, 0)));
        it->setData(0, Qt::UserRole, i);
    }
    m_summary->setText(tr("%n signature(s); %1 valid and trusted.", "", int(m_results.size())).arg(good));
    emit verified(m_results);
}

void SignaturePanel::showDetails(int index) {
    if (index < 0 || index >= m_results.size()) return;
    const auto& s = m_results[index];
    QDialog d(this);
    d.setWindowTitle(tr("Signature details"));
    auto* lay = new QVBoxLayout(&d);
    auto* tb = new QTextBrowser(&d);
    QString html = QStringLiteral("<h3>%1</h3><table cellspacing=4>").arg(s.fieldName.toHtmlEscaped());
    auto row = [&](const QString& k, const QString& v) {
        if (!v.isEmpty()) html += QStringLiteral("<tr><td><b>%1</b></td><td>%2</td></tr>").arg(k.toHtmlEscaped(), v.toHtmlEscaped());
    };
    row(tr("Signer"), s.signerName);
    row(tr("Certificate"), s.signerSubject);
    row(tr("Issued by"), s.issuer);
    row(tr("Signing time"), QLocale().toString(s.signingTime, QLocale::LongFormat));
    if (s.hasTimestamp) row(tr("Trusted timestamp"), QLocale().toString(s.timestampTime, QLocale::LongFormat));
    row(tr("Reason"), s.reason);
    row(tr("Location"), s.location);
    row(tr("Format"), s.subFilter);
    row(tr("Integrity"), s.integrityOk ? tr("The signed content has not been modified") : s.error);
    row(tr("Identity"), s.certificateTrusted ? tr("The certificate is trusted by Windows") : s.certificateProblem);
    row(tr("Coverage"), s.coversWholeDocument ? tr("The signature covers the entire document")
                                             : tr("Changes were added after signing. Use \"View signed version\" to see what was signed."));
    if (s.isCertification) row(tr("Certification"), tr("Allowed changes level %1").arg(s.docMdpPermission));
    html += QStringLiteral("</table>");
    tb->setHtml(html);
    lay->addWidget(tb);
    auto* bb = new QDialogButtonBox(QDialogButtonBox::Close, &d);
    if (!s.signerCertDer.isEmpty()) {
        auto* certBtn = bb->addButton(tr("Show certificate"), QDialogButtonBox::ActionRole);
        connect(certBtn, &QPushButton::clicked, &d, [&] {
            PCCERT_CONTEXT c = CertCreateCertificateContext(X509_ASN_ENCODING, reinterpret_cast<const BYTE*>(s.signerCertDer.constData()),
                                                            DWORD(s.signerCertDer.size()));
            if (c) {
                CryptUIDlgViewContext(CERT_STORE_CERTIFICATE_CONTEXT, c, reinterpret_cast<HWND>(d.winId()), nullptr, 0, nullptr);
                CertFreeCertificateContext(c);
            }
        });
    }
    if (!s.coversWholeDocument && s.signedRevisionLength > 0) {
        auto* revBtn = bb->addButton(tr("View signed version"), QDialogButtonBox::ActionRole);
        connect(revBtn, &QPushButton::clicked, &d, [&] {
            QFile f(m_doc->filePath());
            if (f.open(QIODevice::ReadOnly)) {
                emit openSignedRevision(signedRevision(f.readAll(), s), tr("%1 (signed version)").arg(m_doc->displayName()));
                d.accept();
            }
        });
    }
    connect(bb, &QDialogButtonBox::rejected, &d, &QDialog::reject);
    lay->addWidget(bb);
    d.resize(560, 420);
    d.exec();
}

}  // namespace yeria
