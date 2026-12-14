#include "ui/ReportDialog.h"

#include "app/SendMail.h"
#include "app/Settings.h"
#include "core/PdfDocument.h"

#include <QApplication>
#include <QCheckBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QGuiApplication>
#include <QLabel>
#include <QLocale>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QSaveFile>
#include <QScreen>
#include <QStandardPaths>
#include <QSysInfo>
#include <QVBoxLayout>
#include <QtConcurrent>

namespace yeria {

QString ReportDialog::technicalDetails() {
    QStringList t;
    t << QStringLiteral("Yeria %1 (Qt %2)").arg(QApplication::applicationVersion(), QString::fromLatin1(qVersion()));
    t << QStringLiteral("Windows: %1 (%2, %3)").arg(QSysInfo::prettyProductName(), QSysInfo::kernelVersion(), QSysInfo::currentCpuArchitecture());
    if (const QScreen* s = QGuiApplication::primaryScreen())
        t << QStringLiteral("Screen: %1x%2, scale %3%").arg(s->size().width()).arg(s->size().height()).arg(qRound(s->devicePixelRatio() * 100));
    const auto& st = Settings::instance();
    t << QStringLiteral("Language: %1, display size %2%, theme %3").arg(st.language()).arg(st.uiScale()).arg(st.theme());
    t << QStringLiteral("Windows language: %1").arg(QLocale::system().name());
    // when Yeria closed unexpectedly lately (Windows keeps a crash file for each time)
    const QDir dumps(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) + QStringLiteral("/CrashDumps"));
    QStringList crashes;
    for (const QFileInfo& f : dumps.entryInfoList({QStringLiteral("yeria.exe.*.dmp")}, QDir::Files, QDir::Time).mid(0, 5))
        crashes << f.lastModified().toString(Qt::ISODate);
    t << QStringLiteral("Recent crashes: %1").arg(crashes.isEmpty() ? QStringLiteral("none") : crashes.join(QStringLiteral(", ")));
    return t.join(QLatin1Char('\n'));
}

ReportDialog::ReportDialog(PdfDocument* doc, QWidget* parent) : QDialog(parent), m_doc(doc) {
    setWindowTitle(tr("Report a problem"));
    auto* lay = new QVBoxLayout(this);
    auto* whatLabel = new QLabel(tr("&What did you do, and what happened? (the more detail, the easier it is to fix)"), this);
    whatLabel->setWordWrap(true);
    lay->addWidget(whatLabel);
    m_what = new QPlainTextEdit(this);
    m_what->setAccessibleName(tr("What happened"));
    whatLabel->setBuddy(m_what);
    lay->addWidget(m_what, 2);
    auto* detailsLabel = new QLabel(tr("Technical details that will be sent (no documents and no personal information):"), this);
    detailsLabel->setWordWrap(true);
    lay->addWidget(detailsLabel);
    m_details = new QPlainTextEdit(technicalDetails(), this);
    m_details->setReadOnly(true);
    m_details->setAccessibleName(tr("Technical details"));
    lay->addWidget(m_details, 1);
    m_attach = new QCheckBox(tr("Attach the open document (only if it may be shared)"), this);
    m_attach->setEnabled(m_doc != nullptr);
    lay->addWidget(m_attach);
    auto* note = new QLabel(tr("An e-mail message is prepared; you choose who to send it to (whoever gave you Yeria) and send it yourself."), this);
    note->setWordWrap(true);
    lay->addWidget(note);
    auto* bb = new QDialogButtonBox(this);
    QPushButton* make = bb->addButton(tr("Prepare the e-mail"), QDialogButtonBox::AcceptRole);
    make->setDefault(true);
    bb->addButton(tr("Cancel"), QDialogButtonBox::RejectRole);
    lay->addWidget(bb);
    connect(bb, &QDialogButtonBox::accepted, this, &ReportDialog::createMail);
    connect(bb, &QDialogButtonBox::rejected, this, &QDialog::reject);
    resize(560, 520);
    m_what->setFocus();
}

void ReportDialog::createMail() {
    if (m_what->toPlainText().trimmed().isEmpty()) {
        QMessageBox::information(this, windowTitle(), tr("Write a few words about what happened."));
        m_what->setFocus();
        return;
    }
    const QString dir = QDir::temp().filePath(QStringLiteral("Yeria-report/%1").arg(QDateTime::currentMSecsSinceEpoch()));
    QDir().mkpath(dir);
    const QString body = m_what->toPlainText().trimmed() + QStringLiteral("\n\n---\n") + m_details->toPlainText();
    QStringList files;
    {
        const QString report = QDir(dir).filePath(QStringLiteral("yeria-report.txt"));
        QSaveFile f(report);
        if (f.open(QIODevice::WriteOnly)) {
            f.write(body.toUtf8());
            if (f.commit()) files << report;
        }
    }
    if (m_attach->isChecked() && m_doc) {
        QString name = m_doc->displayName();
        if (!name.endsWith(QLatin1String(".pdf"), Qt::CaseInsensitive)) name += QStringLiteral(".pdf");
        const QString path = QDir(dir).filePath(name);
        QSaveFile f(path);
        const QByteArray bytes = m_doc->saveToBytes();
        if (!bytes.isEmpty() && f.open(QIODevice::WriteOnly) && f.write(bytes) == bytes.size() && f.commit()) files << path;
    }
    const QString subject = tr("Yeria - a problem");
    accept();
    auto* watcher = new QFutureWatcher<MailResult>(parentWidget());
    QWidget* owner = parentWidget();
    QObject::connect(watcher, &QFutureWatcher<MailResult>::finished, owner, [watcher, owner, dir] {
        const MailResult r = watcher->result();
        watcher->deleteLater();
        if (r == MailResult::Opened || r == MailResult::Cancelled) return;
        QMessageBox::information(owner, tr("Report a problem"),
                                 tr("No e-mail program is set up on this computer. The report is in the folder that opens now: "
                                    "attach its files to an e-mail (Gmail, Outlook.com) and send it to whoever gave you Yeria."));
        QProcess::startDetached(QStringLiteral("explorer.exe"), {QDir::toNativeSeparators(dir)});
    });
    watcher->setFuture(QtConcurrent::run([files, subject, body] { return sendFilesByMail(files, subject, body); }));
}

}  // namespace yeria
