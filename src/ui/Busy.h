// Yeria - runs slow work on a worker thread while the window stays painted.
#pragma once

#include <QElapsedTimer>
#include <QEventLoop>
#include <QFutureWatcher>
#include <QProgressDialog>
#include <QString>
#include <QTimer>
#include <QWidget>
#include <QtConcurrent/QtConcurrentRun>

namespace yeria {

// Runs `fn` on a worker thread. Quick work shows no window at all: a window that pops up and
// vanishes a moment later looks like a black flash (in dark mode). Longer work gets a "please
// wait" window, drawn before it appears, that stays long enough to be read. It cannot be closed:
// the work cannot be interrupted safely.
template <class F>
auto runBusy(QWidget* parent, const QString& text, F fn) -> decltype(fn()) {
    QFutureWatcher<decltype(fn())> watcher;
    QEventLoop loop;
    QObject::connect(&watcher, &QFutureWatcherBase::finished, &loop, &QEventLoop::quit);
    QTimer late;
    late.setSingleShot(true);
    QObject::connect(&late, &QTimer::timeout, &loop, &QEventLoop::quit);
    watcher.setFuture(QtConcurrent::run(fn));
    late.start(600);
    // (clicks wait until the work is done: nothing else may start meanwhile)
    if (!watcher.isFinished()) loop.exec(QEventLoop::ExcludeUserInputEvents);
    late.stop();
    if (!watcher.isFinished()) {
        QProgressDialog dlg(text, QString(), 0, 0, parent);
        dlg.setWindowTitle(QStringLiteral("Yeria"));
        dlg.setWindowModality(Qt::WindowModal);
        dlg.setCancelButton(nullptr);
        dlg.setMinimumDuration(0);
        dlg.setAutoClose(false);
        dlg.setAutoReset(false);
        dlg.setWindowFlag(Qt::WindowCloseButtonHint, false);
        dlg.ensurePolished();
        dlg.adjustSize();
        dlg.show();
        dlg.repaint();  // drawn at once, never an empty (black) window
        QElapsedTimer shown;
        shown.start();
        if (!watcher.isFinished()) loop.exec();
        if (const qint64 left = 700 - shown.elapsed(); left > 0) {  // no flicker
            late.start(int(left));
            loop.exec(QEventLoop::ExcludeUserInputEvents);
        }
    }
    return watcher.result();
}

}  // namespace yeria
