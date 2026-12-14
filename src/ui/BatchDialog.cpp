#include "ui/BatchDialog.h"

#include "app/Icons.h"
#include "app/Settings.h"
#include "app/ShownPath.h"
#include "core/Convert.h"
#include "core/McpServer.h"

#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDirIterator>
#include <QDragEnterEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QMimeData>
#include <QPlainTextEdit>
#include <QProgressBar>
#include <QPushButton>
#include <QStackedWidget>
#include <QUrl>
#include <QVBoxLayout>
#include <QtConcurrent>

namespace yeria {

namespace {
bool isPdf(const QString& f) { return QFileInfo(f).suffix().compare(QLatin1String("pdf"), Qt::CaseInsensitive) == 0; }
bool isOffice(const QString& f) { return convert::officeSuffixes().contains(QFileInfo(f).suffix().toLower()); }
}  // namespace

BatchDialog::BatchDialog(QWidget* parent) : QDialog(parent) {
    setWindowTitle(tr("Work on many files at once"));
    setAcceptDrops(true);
    auto* lay = new QVBoxLayout(this);

    // ---- 1. the files
    auto* filesLabel = new QLabel(tr("&1. The files (or drag them here):"), this);
    lay->addWidget(filesLabel);
    m_list = new QListWidget(this);
    m_list->setAccessibleName(tr("The files"));
    m_list->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_list->setMinimumHeight(140);
    filesLabel->setBuddy(m_list);
    lay->addWidget(m_list, 1);
    auto* fileRow = new QHBoxLayout;
    auto* addFilesBtn = new QPushButton(Icons::get("file-plus"), tr("Add files..."), this);
    auto* addFolderBtn = new QPushButton(Icons::get("folder-open"), tr("Add a folder..."), this);
    auto* removeBtn = new QPushButton(Icons::get("trash"), tr("Remove from the list"), this);
    m_count = new QLabel(this);
    fileRow->addWidget(addFilesBtn);
    fileRow->addWidget(addFolderBtn);
    fileRow->addWidget(removeBtn);
    fileRow->addStretch();
    fileRow->addWidget(m_count);
    lay->addLayout(fileRow);

    // ---- 2. what to do
    auto* form = new QFormLayout;
    m_action = new QComboBox(this);
    m_action->setAccessibleName(tr("What to do"));
    auto add = [&](const QString& icon, const QString& text, Action a) {
        m_action->addItem(Icons::get(icon), text);
        m_actions << a;
    };
    add("file-zip", tr("Make smaller (compress)"), {"pdf_compress", tr(" - small"), "pdf"});
    add("archive", tr("Archive copy (PDF/A)"), {"pdf_to_pdfa", tr(" - archive"), "pdf"});
    add("file-text", tr("Convert to Word"), {"pdf_to_word", QString(), "docx"});
    add("table-export", tr("Tables to Excel"), {"pdf_to_excel", QString(), "xlsx"});
    add("text-recognition", tr("Recognize text in scans (OCR)"), {"pdf_ocr", tr(" - searchable"), "pdf"});
    add("accessible", tr("Make accessible (automatic fixes)"), {"pdf_accessibility_check", tr(" - accessible"), "pdf"});
    add("list-numbers", tr("Add page numbers"), {"pdf_header_footer", tr(" - numbered"), "pdf"});
    add("droplet", tr("Add a watermark"), {"pdf_watermark", tr(" - watermark"), "pdf"});
    add("lock", tr("Protect with a password"), {"pdf_encrypt", tr(" - protected"), "pdf"});
    add("eraser", tr("Remove hidden information"), {"pdf_sanitize", tr(" - clean"), "pdf"});
    add("wand", tr("Prepare forms automatically"), {"pdf_prepare_form", tr(" - fillable"), "pdf"});
    add("file-import", tr("Word, Excel or PowerPoint to PDF"), {"office_to_pdf", QString(), "pdf", true});
    form->addRow(tr("&2. What to do:"), m_action);

    // options of some actions
    m_options = new QStackedWidget(this);
    m_options->addWidget(new QWidget(m_options));  // 0: nothing to ask
    auto* wm = new QWidget(m_options);  // 1: watermark text
    auto* wmL = new QFormLayout(wm);
    wmL->setContentsMargins(0, 0, 0, 0);
    m_watermark = new QLineEdit(tr("A copy"), wm);
    wmL->addRow(tr("Watermark text:"), m_watermark);
    m_options->addWidget(wm);
    auto* pw = new QWidget(m_options);  // 2: password
    auto* pwL = new QFormLayout(pw);
    pwL->setContentsMargins(0, 0, 0, 0);
    m_password = new QLineEdit(pw);
    m_password->setEchoMode(QLineEdit::Password);
    m_password2 = new QLineEdit(pw);
    m_password2->setEchoMode(QLineEdit::Password);
    pwL->addRow(tr("Password to open:"), m_password);
    pwL->addRow(tr("Again:"), m_password2);
    m_options->addWidget(pw);
    auto* nb = new QWidget(m_options);  // 3: page numbers
    auto* nbL = new QFormLayout(nb);
    nbL->setContentsMargins(0, 0, 0, 0);
    m_numbersAt = new QComboBox(nb);
    m_numbersAt->addItems({tr("Bottom, in the middle"), tr("Bottom, at the side"), tr("Top, in the middle")});
    nbL->addRow(tr("Where:"), m_numbersAt);
    m_options->addWidget(nb);
    form->addRow(QString(), m_options);

    // ---- 3. where to save
    auto* folderRow = new QHBoxLayout;
    m_folder = new QLineEdit(this);
    m_folder->setAccessibleName(tr("Folder for the results"));
    auto* browse = new QPushButton(tr("Choose..."), this);
    folderRow->addWidget(m_folder, 1);
    folderRow->addWidget(browse);
    auto* folderLabel = new QLabel(tr("&3. Save the results in:"), this);
    folderLabel->setBuddy(m_folder);
    form->addRow(folderLabel, folderRow);
    auto* note = new QLabel(tr("The original files are not changed."), this);
    form->addRow(QString(), note);
    lay->addLayout(form);

    // ---- progress and report
    m_progress = new QProgressBar(this);
    m_progress->setAccessibleName(tr("Progress"));
    m_progress->hide();
    lay->addWidget(m_progress);
    m_status = new QLabel(this);
    m_status->setWordWrap(true);
    lay->addWidget(m_status);
    m_report = new QPlainTextEdit(this);
    m_report->setReadOnly(true);
    m_report->setAccessibleName(tr("What was done"));
    m_report->hide();
    lay->addWidget(m_report, 1);

    auto* bb = new QDialogButtonBox(this);
    m_start = bb->addButton(tr("Start"), QDialogButtonBox::AcceptRole);
    m_start->setIcon(Icons::get("check"));
    m_start->setDefault(true);
    m_openFolder = bb->addButton(tr("Open the folder"), QDialogButtonBox::ActionRole);
    m_openFolder->hide();
    m_close = bb->addButton(QDialogButtonBox::Close);
    m_close->setText(tr("Close"));
    lay->addWidget(bb);

    connect(addFilesBtn, &QPushButton::clicked, this, [this] {
        const QStringList files = QFileDialog::getOpenFileNames(
            this, tr("Add files"), Settings::instance().lastDirectory(),
            tr("PDF, Word, Excel and PowerPoint files (*.pdf *.doc *.docx *.rtf *.odt *.xls *.xlsx *.ods *.csv *.ppt *.pptx *.odp);;All files (*)"));
        addFiles(files);
    });
    connect(addFolderBtn, &QPushButton::clicked, this, [this] {
        const QString d = QFileDialog::getExistingDirectory(this, tr("Add a folder"), Settings::instance().lastDirectory());
        if (!d.isEmpty()) addFiles({d});
    });
    connect(removeBtn, &QPushButton::clicked, this, [this] {
        qDeleteAll(m_list->selectedItems());
        updateState();
    });
    connect(browse, &QPushButton::clicked, this, [this] {
        const QString d = QFileDialog::getExistingDirectory(this, tr("Save the results in"), m_folder->text());
        if (!d.isEmpty()) m_folder->setText(QDir::toNativeSeparators(d));
    });
    connect(m_action, &QComboBox::currentIndexChanged, this, [this] { updateState(); });
    connect(m_start, &QPushButton::clicked, this, &BatchDialog::start);
    connect(m_openFolder, &QPushButton::clicked, this, [this] { QDesktopServices::openUrl(QUrl::fromLocalFile(QDir::fromNativeSeparators(m_folder->text()))); });
    connect(m_close, &QPushButton::clicked, this, &BatchDialog::reject);
    connect(&m_watcher, &QFutureWatcher<void>::finished, this, &BatchDialog::finished);
    resize(640, 600);
    updateState();
}

void BatchDialog::addFiles(const QStringList& paths) {
    QStringList found;
    for (const QString& p : paths) {
        if (QFileInfo(p).isDir()) {
            QDirIterator it(p, QDir::Files, QDirIterator::Subdirectories);
            while (it.hasNext()) {
                const QString f = it.next();
                if (isPdf(f) || isOffice(f)) found << f;
            }
        } else if (QFileInfo(p).isFile()) {
            found << p;
        }
    }
    found.sort(Qt::CaseInsensitive);
    QSet<QString> have;
    for (int i = 0; i < m_list->count(); ++i) have << m_list->item(i)->data(Qt::UserRole).toString();
    for (const QString& f : found) {
        const QString abs = QFileInfo(f).absoluteFilePath();
        if (have.contains(abs)) continue;
        have << abs;
        auto* it = new QListWidgetItem(Icons::get(isPdf(abs) ? "file-text" : "file"), QFileInfo(abs).fileName(), m_list);
        it->setData(Qt::UserRole, abs);
        it->setToolTip(shownPath(abs));
    }
    // the results go next to the files, in a folder of their own
    if (m_folder->text().isEmpty() && m_list->count() > 0) {
        const QString first = m_list->item(0)->data(Qt::UserRole).toString();
        m_folder->setText(QDir::toNativeSeparators(QDir(QFileInfo(first).absolutePath()).filePath(tr("Yeria results"))));
        Settings::instance().setLastDirectory(QFileInfo(first).absolutePath());
    }
    updateState();
}

void BatchDialog::updateState() {
    const int i = m_action->currentIndex();
    const Action& a = m_actions.value(i);
    m_options->setCurrentIndex(a.tool == QLatin1String("pdf_watermark") ? 1 : a.tool == QLatin1String("pdf_encrypt") ? 2
                               : a.tool == QLatin1String("pdf_header_footer")                                       ? 3
                                                                                                                    : 0);
    int usable = 0;
    for (int k = 0; k < m_list->count(); ++k) {
        const QString f = m_list->item(k)->data(Qt::UserRole).toString();
        const bool fits = a.office ? isOffice(f) : isPdf(f);
        m_list->item(k)->setForeground(fits ? palette().color(QPalette::Text) : palette().color(QPalette::PlaceholderText));
        usable += fits ? 1 : 0;
    }
    const int others = int(m_list->count()) - usable;
    m_count->setText(others > 0 ? tr("%n file(s) to work on", "", usable) + QStringLiteral(" (") +
                                      tr("%n not suitable for this action", "", others) + QLatin1Char(')')
                                : tr("%n file(s) to work on", "", usable));
    m_start->setEnabled(usable > 0 && !m_watcher.isRunning());
}

QString BatchDialog::resultPath(const QString& file, const Action& a) const {
    const QDir dir(QDir::fromNativeSeparators(m_folder->text()));
    const QString base = QFileInfo(file).completeBaseName() + a.suffix;
    QString p = dir.filePath(base + QLatin1Char('.') + a.ext);
    for (int n = 2; QFileInfo::exists(p); ++n) p = dir.filePath(QStringLiteral("%1 (%2).%3").arg(base).arg(n).arg(a.ext));
    return p;
}

void BatchDialog::start() {
    const Action a = m_actions.value(m_action->currentIndex());
    if (a.tool == QLatin1String("pdf_encrypt") && (m_password->text().isEmpty() || m_password->text() != m_password2->text())) {
        QMessageBox::warning(this, windowTitle(), m_password->text().isEmpty() ? tr("Type the password.") : tr("The two passwords are not the same."));
        m_password->setFocus();
        return;
    }
    if (a.tool == QLatin1String("pdf_watermark") && m_watermark->text().trimmed().isEmpty()) {
        QMessageBox::warning(this, windowTitle(), tr("Type the watermark text."));
        m_watermark->setFocus();
        return;
    }
    QString folder = QDir::fromNativeSeparators(m_folder->text().trimmed());
    // just a name ("results"): next to the files, not wherever Yeria happens to run from
    if (!folder.isEmpty() && QDir::isRelativePath(folder) && m_list->count() > 0) {
        folder = QDir::cleanPath(QDir(QFileInfo(m_list->item(0)->data(Qt::UserRole).toString()).absolutePath()).filePath(folder));
        m_folder->setText(QDir::toNativeSeparators(folder));
    }
    if (folder.isEmpty() || !QDir().mkpath(folder)) {
        QMessageBox::warning(this, windowTitle(), tr("The folder for the results cannot be created. Choose another folder."));
        return;
    }
    // the work list: file -> result, decided here so names do not collide
    QList<QPair<QString, QJsonObject>> jobs;
    QSet<QString> taken;
    for (int k = 0; k < m_list->count(); ++k) {
        const QString f = m_list->item(k)->data(Qt::UserRole).toString();
        if (a.office ? !isOffice(f) : !isPdf(f)) continue;
        QString out = resultPath(f, a);
        for (int n = 2; taken.contains(out); ++n)
            out = QDir(folder).filePath(QStringLiteral("%1%2 (%3).%4").arg(QFileInfo(f).completeBaseName(), a.suffix).arg(n).arg(a.ext));
        taken << out;
        QJsonObject args{{"path", f}, {"output", out}};
        if (a.tool == QLatin1String("pdf_watermark")) args["text"] = m_watermark->text().trimmed();
        if (a.tool == QLatin1String("pdf_encrypt")) {
            args["user_password"] = m_password->text();
            args["owner_password"] = m_password->text() + QStringLiteral("#owner");
            args["allow_copy"] = true;
        }
        if (a.tool == QLatin1String("pdf_header_footer")) {
            const QString n = QStringLiteral("{page} / {pages}");
            if (m_numbersAt->currentIndex() == 0) args["footer_center"] = n;
            else if (m_numbersAt->currentIndex() == 1) args[layoutDirection() == Qt::RightToLeft ? "footer_left" : "footer_right"] = n;
            else args["header_center"] = n;
        }
        jobs.append({f, args});
    }
    m_cancel = false;
    m_ok = 0;
    m_failed.clear();
    m_report->clear();
    m_report->hide();
    m_openFolder->hide();
    m_progress->setRange(0, int(jobs.size()));
    m_progress->setValue(0);
    m_progress->show();
    m_start->setEnabled(false);
    m_close->setText(tr("Stop"));
    const QString tool = a.tool;
    m_watcher.setFuture(QtConcurrent::run([this, jobs, tool] {
        McpServer server;  // the same tools an assistant uses, run here one file after another
        for (int i = 0; i < jobs.size() && !m_cancel; ++i) {
            const QString name = QFileInfo(jobs[i].first).fileName();
            QMetaObject::invokeMethod(this, [this, i, name, n = int(jobs.size())] {
                m_progress->setValue(i);
                m_status->setText(tr("File %1 of %2: %3").arg(i + 1).arg(n).arg(name));
            });
            const QJsonObject r = server.callTool(tool, jobs[i].second);
            const bool failed = r.value("isError").toBool();
            QString why = r.value("content").toArray().first().toObject().value("text").toString().trimmed();
            if (why.contains(QLatin1String("password"), Qt::CaseInsensitive)) why = tr("the file is protected by a password");
            QMetaObject::invokeMethod(this, [this, failed, name, why] {
                if (failed) m_failed << QStringLiteral("%1 - %2").arg(name, why.left(200));
                else ++m_ok;
            });
        }
    }));
}

void BatchDialog::finished() {
    m_progress->setValue(m_progress->maximum());
    m_close->setText(tr("Close"));
    m_start->setEnabled(true);
    QString text = tr("%n file(s) done.", "", m_ok);
    if (m_cancel) text += QLatin1Char(' ') + tr("Stopped before the end.");
    if (!m_failed.isEmpty()) text += QLatin1Char('\n') + tr("%n file(s) could not be done:", "", int(m_failed.size())) + QLatin1Char('\n') + m_failed.join(QLatin1Char('\n'));
    m_status->setText(m_failed.isEmpty() ? tr("Finished. The results are in the folder you chose.") : tr("Finished, with problems - see the list below."));
    m_report->setPlainText(text);
    m_report->show();
    m_report->setFocus();  // a screen reader reads the summary
    m_openFolder->setVisible(m_ok > 0);
}

void BatchDialog::reject() {
    if (m_watcher.isRunning()) {  // "Stop": the file in the works is finished first
        m_cancel = true;
        m_status->setText(tr("Stopping after this file..."));
        return;
    }
    QDialog::reject();
}

void BatchDialog::dragEnterEvent(QDragEnterEvent* e) {
    if (e->mimeData()->hasUrls()) e->acceptProposedAction();
}

void BatchDialog::dropEvent(QDropEvent* e) {
    QStringList files;
    for (const QUrl& u : e->mimeData()->urls())
        if (u.isLocalFile()) files << u.toLocalFile();
    addFiles(files);
    e->acceptProposedAction();
}

}  // namespace yeria
