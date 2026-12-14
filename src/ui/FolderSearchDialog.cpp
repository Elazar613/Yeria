#include "ui/FolderSearchDialog.h"
#include "app/ShownPath.h"

#include "app/Icons.h"
#include "app/Settings.h"

#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QCheckBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QShortcut>
#include <QStyledItemDelegate>
#include <QTextDocument>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QPointer>
#include <QtConcurrent>

namespace yeria {

namespace {

enum Roles { PathRole = Qt::UserRole + 1, PageRole, HtmlRole };

// A result line with the found words marked.
class HitDelegate : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* p, const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        const QString html = index.data(HtmlRole).toString();
        if (html.isEmpty()) return QStyledItemDelegate::paint(p, option, index);
        QStyleOptionViewItem opt = option;
        initStyleOption(&opt, index);
        opt.text.clear();
        const QWidget* w = opt.widget;
        QStyle* style = w ? w->style() : QApplication::style();
        style->drawControl(QStyle::CE_ItemViewItem, &opt, p, w);
        QTextDocument doc;
        doc.setDefaultFont(opt.font);
        doc.setHtml(html);
        doc.setTextWidth(opt.rect.width() - 8);
        QAbstractTextDocumentLayout::PaintContext ctx;
        ctx.palette = opt.palette;
        ctx.palette.setColor(QPalette::Text, opt.state & QStyle::State_Selected ? opt.palette.color(QPalette::HighlightedText) : opt.palette.color(QPalette::Text));
        p->save();
        p->translate(opt.rect.topLeft() + QPoint(4, 2));
        p->setClipRect(QRect(QPoint(0, 0), opt.rect.size()));
        doc.documentLayout()->draw(p, ctx);
        p->restore();
    }

    QSize sizeHint(const QStyleOptionViewItem& option, const QModelIndex& index) const override {
        const QString html = index.data(HtmlRole).toString();
        if (html.isEmpty()) return QStyledItemDelegate::sizeHint(option, index);
        QTextDocument doc;
        doc.setDefaultFont(option.font);
        doc.setHtml(html);
        const int width = option.widget ? option.widget->width() - 60 : 600;
        doc.setTextWidth(std::max(200, width));
        return QSize(int(doc.idealWidth()), int(doc.size().height()) + 4);
    }
};

}  // namespace

FolderSearchDialog::FolderSearchDialog(QWidget* parent) : QWidget(parent, Qt::Window) {
    setWindowTitle(tr("Search in a folder") + QStringLiteral(" - Yeria"));
    setWindowIcon(Icons::get(QStringLiteral("folder-search")));
    resize(900, 680);
    auto* lay = new QVBoxLayout(this);
    auto* grid = new QGridLayout;
    auto* folderLabel = new QLabel(tr("&Folder:"), this);
    m_folder = new QLineEdit(this);
    folderLabel->setBuddy(m_folder);
    auto* browse = new QPushButton(Icons::get(QStringLiteral("folder-open")), tr("C&hoose..."), this);
    browse->setAccessibleName(tr("Choose the folder"));
    auto* queryLabel = new QLabel(tr("&Words to find:"), this);
    m_query = new QLineEdit(this);
    m_query->setClearButtonEnabled(true);
    queryLabel->setBuddy(m_query);
    m_go = new QPushButton(Icons::get(QStringLiteral("search")), tr("&Search"), this);
    m_go->setDefault(true);
    grid->addWidget(folderLabel, 0, 0);
    grid->addWidget(m_folder, 0, 1);
    grid->addWidget(browse, 0, 2);
    grid->addWidget(queryLabel, 1, 0);
    grid->addWidget(m_query, 1, 1);
    grid->addWidget(m_go, 1, 2);
    lay->addLayout(grid);
    auto* opts = new QHBoxLayout;
    m_sub = new QCheckBox(tr("Include su&bfolders"), this);
    m_case = new QCheckBox(tr("Match &case"), this);
    m_whole = new QCheckBox(tr("&Whole words only"), this);
    m_office = new QCheckBox(tr("Also &Word, Excel and PowerPoint files"), this);
    m_sub->setChecked(Settings::instance().raw().value(QStringLiteral("folderSearch/subfolders"), true).toBool());
    m_office->setChecked(Settings::instance().raw().value(QStringLiteral("folderSearch/office"), true).toBool());
    for (QCheckBox* c : {m_sub, m_case, m_whole, m_office}) opts->addWidget(c);
    opts->addStretch(1);
    lay->addLayout(opts);
    m_status = new QLabel(tr("Files are searched without opening them. Choose a result to open the file at that page."), this);
    m_status->setWordWrap(true);
    lay->addWidget(m_status);
    m_tree = new QTreeWidget(this);
    m_tree->setHeaderHidden(true);
    m_tree->setColumnCount(1);
    m_tree->setAccessibleName(tr("Search results"));
    m_tree->setItemDelegate(new HitDelegate(m_tree));
    m_tree->setUniformRowHeights(false);
    m_tree->setWordWrap(true);
    m_tree->header()->setStretchLastSection(true);
    lay->addWidget(m_tree, 1);

    QString folder = Settings::instance().raw().value(QStringLiteral("folderSearch/folder")).toString();
    if (folder.isEmpty() || !QFileInfo(folder).isDir()) folder = Settings::instance().lastDirectory();
    m_folder->setText(QDir::toNativeSeparators(folder));

    connect(browse, &QPushButton::clicked, this, [this] {
        const QString d = QFileDialog::getExistingDirectory(this, tr("Choose the folder"), m_folder->text());
        if (!d.isEmpty()) m_folder->setText(QDir::toNativeSeparators(d));
    });
    connect(m_go, &QPushButton::clicked, this, [this] { m_running ? stop() : start(); });
    connect(m_query, &QLineEdit::returnPressed, this, [this] {
        if (!m_running) start();
    });
    connect(m_folder, &QLineEdit::returnPressed, this, [this] {
        if (!m_running) start();
    });
    connect(m_tree, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem* it) { activate(it); });
    auto* esc = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    connect(esc, &QShortcut::activated, this, [this] {
        if (m_running) stop();
        else close();
    });
    m_query->setFocus();
}

FolderSearchDialog::~FolderSearchDialog() {
    if (m_cancel) *m_cancel = true;
    m_future.waitForFinished();
}

void FolderSearchDialog::setFolder(const QString& folder) {
    if (!folder.isEmpty() && !m_running) m_folder->setText(QDir::toNativeSeparators(folder));
}

void FolderSearchDialog::search(const QString& query) {
    if (m_running) return;
    m_query->setText(query);
    start();
}

void FolderSearchDialog::start() {
    const QString folder = QDir::fromNativeSeparators(m_folder->text().trimmed());
    const QString query = m_query->text().trimmed();
    if (!QFileInfo(folder).isDir()) {
        m_status->setText(tr("This folder does not exist. Choose a folder."));
        m_folder->setFocus();
        return;
    }
    if (query.isEmpty()) {
        m_status->setText(tr("Type the words to find."));
        m_query->setFocus();
        return;
    }
    auto& ini = Settings::instance().raw();
    ini.setValue(QStringLiteral("folderSearch/folder"), folder);
    ini.setValue(QStringLiteral("folderSearch/subfolders"), m_sub->isChecked());
    ini.setValue(QStringLiteral("folderSearch/office"), m_office->isChecked());
    m_tree->clear();
    m_done = m_total = m_files = m_hits = m_skipped = 0;
    m_runQuery = query;
    m_running = true;
    m_go->setText(tr("&Stop"));
    m_go->setIcon(Icons::get(QStringLiteral("x")));
    m_status->setText(tr("Looking for files..."));
    foldersearch::Options opt;
    opt.subfolders = m_sub->isChecked();
    opt.matchCase = m_case->isChecked();
    opt.wholeWord = m_whole->isChecked();
    opt.officeFiles = m_office->isChecked();
    m_cancel = std::make_shared<std::atomic<bool>>(false);
    auto cancel = m_cancel;
    QPointer<FolderSearchDialog> self(this);
    m_future = QtConcurrent::run([self, cancel, folder, query, opt] {
        const QStringList files = foldersearch::files(folder, opt, [cancel] { return cancel->load(); });
        const int total = int(files.size());
        int done = 0;
        for (const QString& f : files) {
            if (cancel->load()) break;
            const foldersearch::FileResult r = foldersearch::searchFile(f, query, opt);
            ++done;
            if (!self) return;
            QMetaObject::invokeMethod(self.data(), [self, r, done, total] {
                if (self) self->addResult(r, done, total);
            }, Qt::QueuedConnection);
        }
        const bool cancelled = cancel->load();
        if (self)
            QMetaObject::invokeMethod(self.data(), [self, cancelled, total] {
                if (!self) return;
                self->m_total = total;
                self->finished(cancelled);
            }, Qt::QueuedConnection);
    });
}

void FolderSearchDialog::stop() {
    if (m_cancel) *m_cancel = true;
    m_status->setText(tr("Stopping..."));
}

void FolderSearchDialog::addResult(const foldersearch::FileResult& r, int done, int total) {
    m_done = done;
    m_total = total;
    using S = foldersearch::FileResult::Status;
    if (r.status == S::Locked || r.status == S::Failed) ++m_skipped;
    if (!r.hits.isEmpty()) {
        ++m_files;
        m_hits += r.hits.size();
        const QFileInfo fi(r.path);
        auto* top = new QTreeWidgetItem(m_tree);
        top->setText(0, tr("%1 (%n match(es))", nullptr, int(r.hits.size())).arg(fi.fileName()) + (r.truncated ? QStringLiteral(" +") : QString()));
        top->setToolTip(0, shownPath(r.path));
        top->setIcon(0, Icons::get(fi.suffix().compare(QLatin1String("pdf"), Qt::CaseInsensitive) == 0 ? QStringLiteral("file") : QStringLiteral("file-text")));
        QFont f = top->font(0);
        f.setBold(true);
        top->setFont(0, f);
        top->setData(0, PathRole, r.path);
        top->setData(0, PageRole, r.hits.first().page);
        for (const foldersearch::Hit& h : r.hits) {
            auto* item = new QTreeWidgetItem(top);
            const QString where = h.page >= 0 ? tr("Page %1").arg(h.page + 1) : QString();
            const QString plain = (where.isEmpty() ? QString() : where + QStringLiteral(": ")) + h.context;
            item->setText(0, plain);
            const QString before = h.context.left(h.at).toHtmlEscaped(), match = h.context.mid(h.at, h.length).toHtmlEscaped(),
                          after = h.context.mid(h.at + h.length).toHtmlEscaped();
            const bool rtl = h.context.isRightToLeft();
            item->setData(0, HtmlRole,
                          QStringLiteral("<div dir=\"%1\">%2<b style=\"background-color:#ffe066; color:#000000;\">%3</b>%4</div>")
                              .arg(rtl ? QStringLiteral("rtl") : QStringLiteral("ltr"),
                                   (where.isEmpty() ? QString() : QStringLiteral("<span style=\"color:gray;\">%1:</span> ").arg(where.toHtmlEscaped())) + before,
                                   match, after));
            item->setData(0, PathRole, r.path);
            item->setData(0, PageRole, h.page);
        }
        if (m_files <= 3) top->setExpanded(true);
    }
    updateStatus();
}

void FolderSearchDialog::updateStatus() {
    QString s = m_running ? tr("Searching: %1 of %2 files").arg(m_done).arg(m_total) : tr("%n file(s) searched", nullptr, m_total);
    s += QStringLiteral(" · ");
    s += m_hits == 0 ? tr("nothing found yet") : tr("found in %n file(s)", nullptr, m_files) + QStringLiteral(" (") + tr("%n match(es)", nullptr, m_hits) + ')';
    if (m_skipped) s += QStringLiteral(" · ") + tr("%n file(s) could not be read (protected with a password or damaged)", nullptr, m_skipped);
    m_status->setText(s);
}

void FolderSearchDialog::finished(bool cancelled) {
    m_running = false;
    m_go->setText(tr("&Search"));
    m_go->setIcon(Icons::get(QStringLiteral("search")));
    updateStatus();
    if (m_hits == 0) {
        QString s = cancelled ? tr("Stopped.") : (m_total == 0 ? tr("There are no documents in this folder.") : tr("“%1” was not found.").arg(m_runQuery));
        if (!cancelled && m_total > 0)
            s += ' ' + tr("Scanned documents without text cannot be searched; use Tools > Recognize text (OCR) on them first.");
        m_status->setText(s);
    } else if (cancelled) {
        m_status->setText(tr("Stopped.") + ' ' + m_status->text());
    }
    if (m_tree->topLevelItemCount() > 0) {
        m_tree->setCurrentItem(m_tree->topLevelItem(0));
        m_tree->setFocus();
    }
}

void FolderSearchDialog::activate(QTreeWidgetItem* item) {
    if (!item) return;
    emit openRequested(item->data(0, PathRole).toString(), item->data(0, PageRole).toInt(), m_runQuery);
}

}  // namespace yeria
