#include "ui/CompareWindow.h"

#include "app/Icons.h"
#include "app/Settings.h"
#include "core/Convert.h"
#include "core/PdfDocument.h"
#include "ui/DocumentTab.h"
#include "ui/MainWindow.h"
#include "ui/PdfView.h"

#include <QApplication>
#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEventLoop>
#include <QFileDialog>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QPainter>
#include <QProgressDialog>
#include <QPushButton>
#include <QSaveFile>
#include <QShortcut>
#include <QSplitter>
#include <QVBoxLayout>
#include <QtConcurrent>

namespace yeria {

namespace {

// colours of the three kinds of change, light enough to read the text under them
QColor kindColor(compare::Change::Kind k, int alpha) {
    switch (k) {
    case compare::Change::Kind::Inserted: return QColor(30, 170, 80, alpha);
    case compare::Change::Kind::Deleted: return QColor(225, 45, 45, alpha);
    case compare::Change::Kind::Replaced: break;
    }
    return QColor(245, 150, 0, alpha);
}

QIcon kindIcon(compare::Change::Kind k) {
    QPixmap pm(32, 32);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing);
    p.setPen(Qt::NoPen);
    p.setBrush(kindColor(k, 255));
    p.drawEllipse(QRectF(5, 5, 22, 22));
    return QIcon(pm);
}

template <class F>
auto busy(QWidget* parent, const QString& text, F fn) -> decltype(fn()) {
    QProgressDialog dlg(text, QString(), 0, 0, parent);
    dlg.setWindowTitle(QStringLiteral("Yeria"));
    dlg.setWindowModality(Qt::WindowModal);
    dlg.setCancelButton(nullptr);
    dlg.setMinimumDuration(300);
    dlg.setWindowFlag(Qt::WindowCloseButtonHint, false);
    QFutureWatcher<decltype(fn())> watcher;
    QEventLoop loop;
    QObject::connect(&watcher, &QFutureWatcherBase::finished, &loop, &QEventLoop::quit);
    watcher.setFuture(QtConcurrent::run(fn));
    if (!watcher.isFinished()) loop.exec();
    return watcher.result();
}

// A PDF, or a Word / Excel / PowerPoint file turned into one through Office.
std::unique_ptr<PdfDocument> openForCompare(QWidget* parent, const QString& path, QString* error) {
    QString pdf = path;
    if (QFileInfo(path).suffix().compare(QLatin1String("pdf"), Qt::CaseInsensitive) != 0) {
        if (!convert::officeSuffixes().contains(QFileInfo(path).suffix().toLower())) {
            *error = CompareWindow::tr("This kind of file cannot be compared: %1").arg(QFileInfo(path).fileName());
            return nullptr;
        }
        const QString dir = QDir::temp().filePath(QStringLiteral("Yeria-convert"));
        QDir().mkpath(dir);
        pdf = QDir(dir).filePath(QStringLiteral("compare-%1-%2.pdf").arg(QCoreApplication::applicationPid()).arg(QDateTime::currentMSecsSinceEpoch()));
        QString err;
        const bool ok = busy(parent, CompareWindow::tr("Converting \"%1\" to PDF...").arg(QFileInfo(path).fileName()),
                             [&] { return convert::officeToPdf(path, pdf, &err); });
        if (!ok) {
            *error = err;
            return nullptr;
        }
    }
    return DocumentTab::openDocument(pdf, parent, error);
}

}  // namespace

// ===================================================================== start
void CompareWindow::start(QWidget* parent, const QString& suggestedOld) {
    QDialog dlg(parent);
    dlg.setWindowTitle(tr("Compare two versions"));
    auto* lay = new QVBoxLayout(&dlg);
    auto* intro = new QLabel(tr("Choose the older and the newer version of the document. Yeria shows what was added, deleted and changed in the text."), &dlg);
    intro->setWordWrap(true);
    lay->addWidget(intro);
    auto* grid = new QGridLayout;
    const QString filter = tr("Documents (*.pdf *.doc *.docx *.rtf *.odt);;PDF files (*.pdf);;All files (*)");
    QLineEdit* edits[2];
    const QString labels[2] = {tr("&Older version:"), tr("&Newer version:")};
    for (int i = 0; i < 2; ++i) {
        auto* label = new QLabel(labels[i], &dlg);
        edits[i] = new QLineEdit(&dlg);
        edits[i]->setMinimumWidth(420);
        label->setBuddy(edits[i]);
        auto* browse = new QPushButton(tr("Choose..."), &dlg);
        browse->setAccessibleName(tr("Choose the file: %1").arg(QString(labels[i]).remove('&').remove(':')));
        QLineEdit* e = edits[i];
        QObject::connect(browse, &QPushButton::clicked, &dlg, [&dlg, e, filter] {
            const QString start = e->text().isEmpty() ? Settings::instance().lastDirectory() : QFileInfo(e->text()).absolutePath();
            const QString f = QFileDialog::getOpenFileName(&dlg, CompareWindow::tr("Choose a file"), start, filter);
            if (!f.isEmpty()) e->setText(QDir::toNativeSeparators(f));
        });
        grid->addWidget(label, i, 0);
        grid->addWidget(edits[i], i, 1);
        grid->addWidget(browse, i, 2);
    }
    if (!suggestedOld.isEmpty()) edits[0]->setText(QDir::toNativeSeparators(suggestedOld));
    lay->addLayout(grid);
    auto* ignoreCase = new QCheckBox(tr("Ignore capital and small letters"), &dlg);
    auto* ignorePunct = new QCheckBox(tr("Ignore punctuation"), &dlg);
    lay->addWidget(ignoreCase);
    lay->addWidget(ignorePunct);
    auto* box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    box->button(QDialogButtonBox::Ok)->setText(tr("&Compare"));
    lay->addWidget(box);
    QObject::connect(box, &QDialogButtonBox::accepted, &dlg, [&] {
        for (QLineEdit* e : edits)
            if (!QFileInfo(e->text().trimmed()).isFile()) {
                QMessageBox::warning(&dlg, dlg.windowTitle(), tr("Choose two existing files."));
                e->setFocus();
                return;
            }
        if (QFileInfo(edits[0]->text().trimmed()) == QFileInfo(edits[1]->text().trimmed())) {
            QMessageBox::warning(&dlg, dlg.windowTitle(), tr("Choose two different files."));
            return;
        }
        dlg.accept();
    });
    QObject::connect(box, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    (suggestedOld.isEmpty() ? edits[0] : edits[1])->setFocus();
    if (dlg.exec() != QDialog::Accepted) return;

    const QString oldPath = QDir::fromNativeSeparators(edits[0]->text().trimmed());
    const QString newPath = QDir::fromNativeSeparators(edits[1]->text().trimmed());
    Settings::instance().setLastDirectory(QFileInfo(newPath).absolutePath());
    compare::Options opt;
    opt.ignoreCase = ignoreCase->isChecked();
    opt.ignorePunctuation = ignorePunct->isChecked();
    compareFiles(parent, oldPath, newPath, opt);
}

void CompareWindow::compareFiles(QWidget* parent, const QString& oldPath, const QString& newPath, const compare::Options& opt) {
    QString err;
    auto older = openForCompare(parent, oldPath, &err);
    if (!older) {
        if (!err.isEmpty()) QMessageBox::warning(parent, tr("Compare two versions"), QStringLiteral("%1\n\n%2").arg(QDir::toNativeSeparators(oldPath), err));
        return;
    }
    auto newer = openForCompare(parent, newPath, &err);
    if (!newer) {
        if (!err.isEmpty()) QMessageBox::warning(parent, tr("Compare two versions"), QStringLiteral("%1\n\n%2").arg(QDir::toNativeSeparators(newPath), err));
        return;
    }
    PdfDocument* a = older.get();
    PdfDocument* b = newer.get();
    compare::Result result = busy(parent, tr("Comparing the documents..."), [a, b, opt] { return compare::compare(*a, *b, opt); });
    if (result.oldWords.isEmpty() && result.newWords.isEmpty()) {
        QMessageBox::information(parent, tr("Compare two versions"),
                                 tr("There is no text in these documents to compare. If they are scans, use Tools > Recognize text (OCR) on both first."));
        return;
    }
    auto* w = new CompareWindow(std::move(older), std::move(newer), QFileInfo(oldPath).fileName(), QFileInfo(newPath).fileName(), std::move(result), parent);
    w->showMaximized();
}

// ===================================================================== window
CompareWindow::CompareWindow(std::unique_ptr<PdfDocument> older, std::unique_ptr<PdfDocument> newer, const QString& oldName, const QString& newName,
                             compare::Result result, QWidget* parent)
    : QWidget(parent, Qt::Window), m_old(std::move(older)), m_new(std::move(newer)), m_oldName(oldName), m_newName(newName), m_result(std::move(result)) {
    setAttribute(Qt::WA_DeleteOnClose);
    setWindowTitle(tr("Comparison: %1 and %2").arg(oldName, newName) + QStringLiteral(" - Yeria"));
    resize(1200, 800);
    auto* lay = new QVBoxLayout(this);
    lay->setContentsMargins(8, 8, 8, 8);

    // summary and actions
    auto* bar = new QHBoxLayout;
    m_summary = new QLabel(this);
    QFont sf = m_summary->font();
    sf.setPointSizeF(sf.pointSizeF() * 1.25);
    sf.setBold(true);
    m_summary->setFont(sf);
    m_summary->setWordWrap(true);
    const compare::Result& r = m_result;
    if (r.changes.isEmpty()) m_summary->setText(tr("No differences in the text."));
    else
        m_summary->setText(tr("%n change(s)", nullptr, int(r.changes.size())) + QStringLiteral(": ") +
                           tr("%1 added, %2 deleted, %3 changed").arg(r.inserted).arg(r.deleted).arg(r.replaced));
    bar->addWidget(m_summary, 1);
    m_prev = new QPushButton(Icons::get(QStringLiteral("chevron-up")), tr("&Previous change"), this);
    m_next = new QPushButton(Icons::get(QStringLiteral("chevron-down")), tr("Ne&xt change"), this);
    m_prev->setToolTip(tr("Previous change (Shift+F8)"));
    m_next->setToolTip(tr("Next change (F8)"));
    auto* mark = new QPushButton(Icons::get(QStringLiteral("highlight")), tr("&Mark the changes in a copy..."), this);
    mark->setToolTip(tr("Saves a copy of the newer version with every change marked and explained in a comment"));
    auto* report = new QPushButton(Icons::get(QStringLiteral("file-text")), tr("Save a &report..."), this);
    for (QPushButton* b : {m_prev, m_next, mark, report}) bar->addWidget(b);
    lay->addLayout(bar);
    if (r.oldPages != r.newPages) {
        auto* pages = new QLabel(tr("The older version has %1 pages and the newer one %2.").arg(r.oldPages).arg(r.newPages), this);
        lay->addWidget(pages);
    }

    // list | older | newer
    auto* split = new QSplitter(Qt::Horizontal, this);
    m_list = new QListWidget(split);
    m_list->setAccessibleName(tr("Changes"));
    m_list->setWordWrap(true);
    m_list->setIconSize(QSize(18, 18));
    m_list->setSpacing(2);
    m_list->setUniformItemSizes(false);
    for (int i = 0; i < r.changes.size(); ++i) {
        const compare::Change& c = r.changes[i];
        auto* item = new QListWidgetItem(kindIcon(c.kind), compare::describe(c) + '\n' + tr("Page %1 (in the older: page %2)").arg(c.newPage + 1).arg(c.oldPage + 1));
        m_list->addItem(item);
    }
    if (r.changes.isEmpty()) {
        auto* item = new QListWidgetItem(tr("The text of the two versions is the same."));
        item->setFlags(Qt::ItemIsEnabled);
        m_list->addItem(item);
    }
    auto side = [&](const QString& title, PdfDocument* doc, PdfView** view) {
        auto* w = new QWidget(split);
        auto* v = new QVBoxLayout(w);
        v->setContentsMargins(0, 0, 0, 0);
        auto* label = new QLabel(title, w);
        label->setTextFormat(Qt::PlainText);
        QFont lf = label->font();
        lf.setBold(true);
        label->setFont(lf);
        v->addWidget(label);
        *view = new PdfView(w);
        (*view)->setAccessibleName(title);
        (*view)->setDocument(doc);
        (*view)->setZoomMode(PdfView::ZoomMode::FitWidth);
        v->addWidget(*view, 1);
    };
    side(tr("Older: %1").arg(oldName), m_old.get(), &m_oldView);
    side(tr("Newer: %1").arg(newName), m_new.get(), &m_newView);
    split->setStretchFactor(0, 0);
    split->setStretchFactor(1, 1);
    split->setStretchFactor(2, 1);
    split->setSizes({320, 600, 600});
    lay->addWidget(split, 1);

    // the marks on both sides
    QVector<PdfView::Mark> oldMarks, newMarks;
    for (int i = 0; i < r.changes.size(); ++i) {
        const compare::Change& c = r.changes[i];
        const QColor col = kindColor(c.kind, 80);
        for (auto it = c.oldRects.cbegin(); it != c.oldRects.cend(); ++it)
            for (const QRectF& rc : it.value()) oldMarks.push_back({it.key(), rc, col, i});
        for (auto it = c.newRects.cbegin(); it != c.newRects.cend(); ++it)
            for (const QRectF& rc : it.value()) newMarks.push_back({it.key(), rc, col, i});
    }
    m_oldView->setMarks(oldMarks);
    m_newView->setMarks(newMarks);

    connect(m_list, &QListWidget::currentRowChanged, this, &CompareWindow::showChange);
    connect(m_prev, &QPushButton::clicked, this, [this] { step(-1); });
    connect(m_next, &QPushButton::clicked, this, [this] { step(1); });
    connect(mark, &QPushButton::clicked, this, &CompareWindow::markCopy);
    connect(report, &QPushButton::clicked, this, &CompareWindow::saveReport);
    auto* f8 = new QShortcut(QKeySequence(Qt::Key_F8), this);
    connect(f8, &QShortcut::activated, this, [this] { step(1); });
    auto* sf8 = new QShortcut(QKeySequence(Qt::SHIFT | Qt::Key_F8), this);
    connect(sf8, &QShortcut::activated, this, [this] { step(-1); });
    auto* esc = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    connect(esc, &QShortcut::activated, this, &QWidget::close);
    m_prev->setEnabled(!r.changes.isEmpty());
    m_next->setEnabled(!r.changes.isEmpty());
    mark->setEnabled(!r.changes.isEmpty());
    if (!r.changes.isEmpty()) m_list->setCurrentRow(0);
    m_list->setFocus();
}

CompareWindow::~CompareWindow() {
    // the views go before the documents they show
    delete m_oldView;
    delete m_newView;
}

void CompareWindow::showChange(int index) {
    if (index < 0 || index >= m_result.changes.size()) return;
    const compare::Change& c = m_result.changes[index];
    m_oldView->setCurrentMarkGroup(index);
    m_newView->setCurrentMarkGroup(index);
    auto go = [](PdfView* v, int page, const QMap<int, QVector<QRectF>>& rects) {
        if (page < 0) return;
        const QVector<QRectF> rs = rects.value(page);
        v->goToPage(page, rs.isEmpty() ? -1 : std::max(0.0, rs.first().top() - 60));
    };
    go(m_oldView, c.oldPage, c.oldRects);
    go(m_newView, c.newPage, c.newRects);
}

void CompareWindow::step(int delta) {
    const int n = m_result.changes.size();
    if (n == 0) return;
    int row = m_list->currentRow();
    row = row < 0 ? 0 : (row + delta + n) % n;
    m_list->setCurrentRow(row);
}

void CompareWindow::markCopy() {
    QString err;
    auto doc = DocumentTab::openDocument(m_new->filePath(), this, &err);
    if (!doc) {
        if (!err.isEmpty()) QMessageBox::warning(this, windowTitle(), err);
        return;
    }
    const int marks = compare::markChanges(*doc, m_result);
    const QString base = QFileInfo(m_newName).completeBaseName();
    const QString dir = Settings::instance().lastDirectory();
    QString path = QFileDialog::getSaveFileName(this, tr("Save the marked copy"), QDir(dir).filePath(tr("%1 - changes.pdf").arg(base)), tr("PDF files (*.pdf)"));
    if (path.isEmpty()) return;
    if (!path.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) path += QStringLiteral(".pdf");
    if (!doc->saveAs(path, &err)) {
        QMessageBox::warning(this, windowTitle(), err);
        return;
    }
    QMessageBox box(QMessageBox::Information, windowTitle(), tr("%n change(s) marked. Saved to:\n%1", nullptr, marks).arg(QDir::toNativeSeparators(path)),
                    QMessageBox::NoButton, this);
    QPushButton* open = box.addButton(tr("Open the copy"), QMessageBox::AcceptRole);
    box.addButton(QMessageBox::Close);
    box.exec();
    if (box.clickedButton() == open)
        if (auto* mw = qobject_cast<MainWindow*>(parentWidget())) mw->openFiles({path});
}

void CompareWindow::saveReport() {
    const QString dir = Settings::instance().lastDirectory();
    QString path = QFileDialog::getSaveFileName(this, tr("Save a report"), QDir(dir).filePath(tr("Comparison report.txt")), tr("Text files (*.txt)"));
    if (path.isEmpty()) return;
    QSaveFile f(path);
    // with a byte order mark, so that every editor shows the Hebrew correctly
    if (!f.open(QIODevice::WriteOnly) || f.write("\xEF\xBB\xBF") < 0 ||
        f.write(compare::report(m_result, m_oldName, m_newName).replace('\n', QLatin1String("\r\n")).toUtf8()) < 0 || !f.commit()) {
        QMessageBox::warning(this, windowTitle(), f.errorString());
        return;
    }
    QMessageBox::information(this, windowTitle(), tr("Saved to:\n%1").arg(QDir::toNativeSeparators(path)));
}

}  // namespace yeria
