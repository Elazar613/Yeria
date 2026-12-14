#pragma once

#include <QHash>
#include <QList>
#include <QLockFile>
#include <QObject>
#include <QPointer>
#include <QTimer>
#include <memory>

namespace yeria {

class DocumentTab;
class MainWindow;

// Keeps a quiet copy of every document with unsaved changes, so a crash or a power cut does
// not lose the work: the next start offers to bring the documents back (like Word and Acrobat).
//
// Each running Yeria keeps its copies in its own folder, held by a lock file; a folder whose
// lock is no longer held belongs to a Yeria that ended without closing properly.
class Recovery : public QObject {
    Q_OBJECT
public:
    static Recovery& instance();

    void watch(DocumentTab* tab);
    // the program is closing normally: nothing to recover
    void finish();
    // asks (once per run) about documents left by a Yeria that closed unexpectedly
    void offer(MainWindow* w);

    void flushNow();  // writes the copies right away (tests, and before risky operations)
    static QString rootFolder();

private:
    Recovery();
    struct Watched {
        QPointer<DocumentTab> tab;
        QString id;
        bool dirty = false;
        bool written = false;
    };
    void flush();
    void forget(const QString& id);
    QString folder();

    QString m_folder;
    std::unique_ptr<QLockFile> m_lock;
    QHash<DocumentTab*, Watched> m_tabs;
    QTimer m_timer;
    bool m_offered = false;
    bool m_finished = false;
};

}  // namespace yeria
