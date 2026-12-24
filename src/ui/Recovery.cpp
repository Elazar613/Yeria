#include "ui/Recovery.h"

#include "app/Settings.h"
#include "app/ShownPath.h"
#include "core/PdfDocument.h"
#include "ui/DocumentTab.h"
#include "ui/MainWindow.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QUuid>

namespace yeria {

namespace {
constexpr int kIntervalMs = 2 * 60 * 1000;  // a copy every two minutes at most
constexpr qint64 kMaxBytes = 300LL * 1024 * 1024;

struct Left {  // one document left by a Yeria that closed unexpectedly
    QString pdf;
    QString path;   // where it was opened from (empty: never saved)
    QString name;
    QDateTime when;
};

QString lockName() { return QStringLiteral("running.lock"); }
}  // namespace

Recovery& Recovery::instance() {
    static Recovery r;
    return r;
}

Recovery::Recovery() {
    const int testSeconds = qEnvironmentVariableIntValue("YERIA_RECOVERY_SECONDS");  // tests only
    m_timer.setInterval(testSeconds > 0 ? testSeconds * 1000 : kIntervalMs);
    connect(&m_timer, &QTimer::timeout, this, &Recovery::flush);
}

QString Recovery::rootFolder() {
    // beside the settings, so a portable copy keeps its copies with it
    return QFileInfo(Settings::instance().raw().fileName()).absolutePath() + QStringLiteral("/recovery");
}

QString Recovery::folder() {
    if (m_folder.isEmpty()) {
        m_folder = QStringLiteral("%1/%2-%3").arg(rootFolder()).arg(QCoreApplication::applicationPid()).arg(QDateTime::currentMSecsSinceEpoch());
        QDir().mkpath(m_folder);
        m_lock = std::make_unique<QLockFile>(m_folder + QLatin1Char('/') + lockName());
        m_lock->setStaleLockTime(0);
        m_lock->tryLock(0);
    }
    return m_folder;
}

void Recovery::watch(DocumentTab* tab) {
    if (!tab || m_tabs.contains(tab)) return;
    Watched w;
    w.tab = tab;
    w.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    w.dirty = tab->doc()->isModified();
    m_tabs.insert(tab, w);
    PdfDocument* doc = tab->doc();
    auto mark = [this, tab] {
        auto it = m_tabs.find(tab);
        if (it != m_tabs.end()) it->dirty = true;
    };
    connect(doc, &PdfDocument::pageChanged, this, mark);
    connect(doc, &PdfDocument::structureChanged, this, mark);
    connect(doc, &PdfDocument::historyChanged, this, mark);
    connect(doc, &PdfDocument::formInvalidated, this, mark);
    connect(doc, &PdfDocument::modifiedChanged, this, [this, tab](bool modified) {
        auto it = m_tabs.find(tab);
        if (it == m_tabs.end()) return;
        if (modified) {
            it->dirty = true;
        } else {  // saved: the copy is no longer needed
            forget(it->id);
            it->dirty = false;
            it->written = false;
        }
    });
    connect(tab, &QObject::destroyed, this, [this, tab] {
        auto it = m_tabs.find(tab);
        if (it == m_tabs.end()) return;
        forget(it->id);
        m_tabs.erase(it);
    });
    if (!m_timer.isActive() && !m_finished) m_timer.start();
}

void Recovery::forget(const QString& id) {
    if (m_folder.isEmpty()) return;
    QFile::remove(m_folder + QStringLiteral("/%1.pdf").arg(id));
    QFile::remove(m_folder + QStringLiteral("/%1.json").arg(id));
}

void Recovery::flushNow() { flush(); }

void Recovery::flush() {
    if (m_finished) return;
    for (auto it = m_tabs.begin(); it != m_tabs.end(); ++it) {
        DocumentTab* tab = it->tab;
        if (!tab || !it->dirty) continue;
        PdfDocument* doc = tab->doc();
        // a password-protected document is never kept in the open on the disk
        if (!doc->isModified() || doc->isEncrypted()) continue;
        const QByteArray bytes = doc->bytesWhileTyping();  // (a person may be typing in a form)
        if (bytes.isEmpty() || bytes.size() > kMaxBytes) continue;
        const QString base = folder() + QLatin1Char('/') + it->id;
        QSaveFile f(base + QStringLiteral(".pdf"));
        if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size() || !f.commit()) continue;
        QJsonObject meta{{"path", doc->filePath()},
                         {"name", doc->filePath().isEmpty() ? tab->title() : doc->displayName()},
                         {"time", QDateTime::currentDateTime().toString(Qt::ISODate)}};
        QSaveFile j(base + QStringLiteral(".json"));
        if (j.open(QIODevice::WriteOnly)) {
            j.write(QJsonDocument(meta).toJson());
            j.commit();
        }
        it->dirty = false;
        it->written = true;
    }
}

void Recovery::finish() {
    m_finished = true;
    m_timer.stop();
    if (m_folder.isEmpty()) return;
    m_lock.reset();
    QDir(m_folder).removeRecursively();
    m_folder.clear();
}

void Recovery::offer(MainWindow* w) {
    if (m_offered) return;
    m_offered = true;
    // folders of a Yeria that is no longer running; their lock is taken so that another
    // Yeria starting at the same moment does not offer the same documents again
    std::vector<std::unique_ptr<QLockFile>> held;
    QStringList folders;
    QList<Left> left;
    const QDir root(rootFolder());
    for (const QFileInfo& d : root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        if (d.absoluteFilePath() == QFileInfo(m_folder).absoluteFilePath()) continue;
        auto lock = std::make_unique<QLockFile>(d.absoluteFilePath() + QLatin1Char('/') + lockName());
        lock->setStaleLockTime(0);
        if (!lock->tryLock(0)) continue;  // that Yeria is still open
        QList<Left> mine;
        for (const QFileInfo& j : QDir(d.absoluteFilePath()).entryInfoList({QStringLiteral("*.json")}, QDir::Files)) {
            QFile f(j.absoluteFilePath());
            if (!f.open(QIODevice::ReadOnly)) continue;
            const QJsonObject o = QJsonDocument::fromJson(f.readAll()).object();
            const QString pdf = j.absolutePath() + QLatin1Char('/') + j.completeBaseName() + QStringLiteral(".pdf");
            if (!QFileInfo::exists(pdf)) continue;
            mine << Left{pdf, o.value("path").toString(), o.value("name").toString(), QDateTime::fromString(o.value("time").toString(), Qt::ISODate)};
        }
        if (mine.isEmpty()) {  // nothing in it worth keeping
            lock.reset();
            QDir(d.absoluteFilePath()).removeRecursively();
            continue;
        }
        left << mine;
        folders << d.absoluteFilePath();
        held.push_back(std::move(lock));
    }
    if (left.isEmpty()) return;

    QStringList lines;
    for (const Left& l : left)
        lines << tr("• %1 (kept at %2)").arg(l.name.isEmpty() ? QFileInfo(l.path).fileName() : l.name,
                                            QLocale().toString(l.when, QLocale::ShortFormat));
    QMessageBox box(QMessageBox::Question, tr("Recover documents"),
                    tr("Yeria closed unexpectedly while %n document(s) had changes that were not saved.", "", int(left.size())),
                    QMessageBox::NoButton, w);
    box.setInformativeText(tr("A copy was kept of:\n%1\n\nOpen them now? After checking them, save them as usual.").arg(lines.join(QLatin1Char('\n'))));
    QPushButton* restore = box.addButton(tr("Open the documents"), QMessageBox::AcceptRole);
    QPushButton* later = box.addButton(tr("Not now"), QMessageBox::RejectRole);
    QPushButton* drop = box.addButton(tr("Delete the copies"), QMessageBox::DestructiveRole);
    box.setDetailedText(tr("To help fix what happened: Help > Report a problem."));
    box.setDefaultButton(restore);
    box.setEscapeButton(later);
    box.exec();
    if (box.clickedButton() == later || !box.clickedButton()) return;  // asked again at the next start
    if (box.clickedButton() == drop) {
        if (QMessageBox::question(w, tr("Recover documents"), tr("The copies will be deleted and the unsaved changes will be lost. Delete them?"),
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes)
            return;
    } else {
        Q_ASSERT(box.clickedButton() == restore);
        int opened = 0;
        for (const Left& l : left) {
            QFile f(l.pdf);
            if (!f.open(QIODevice::ReadOnly)) continue;
            PdfDocument::OpenStatus st;
            auto doc = PdfDocument::fromData(f.readAll(), {}, &st);
            if (!doc) continue;
            // "Save" goes back to where the document came from, as it would have before the crash
            if (!l.path.isEmpty() && QFileInfo(QFileInfo(l.path).absolutePath()).isDir()) doc->setFilePath(l.path);
            else doc->setSuggestedName(l.name.isEmpty() ? tr("Recovered document") : l.name);
            doc->setModified(true);
            w->addRecoveredTab(new DocumentTab(std::move(doc), w));
            ++opened;
        }
        if (opened < left.size() &&
            QMessageBox::warning(w, tr("Recover documents"), tr("Some of the documents could not be opened. Keep their copies for another try?"),
                                 QMessageBox::Yes | QMessageBox::No, QMessageBox::Yes) == QMessageBox::Yes)
            return;
    }
    held.clear();
    for (const QString& d : folders) QDir(d).removeRecursively();
}

}  // namespace yeria
