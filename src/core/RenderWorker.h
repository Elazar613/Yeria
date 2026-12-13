// Yeria - background page rendering thread.
#pragma once

#include <QImage>
#include <QMutex>
#include <QObject>
#include <QThread>
#include <QWaitCondition>

#include <deque>
#include <memory>

namespace yeria {

class PdfCore;

struct RenderJob {
    quintptr client = 0;
    std::shared_ptr<PdfCore> core;
    int page = 0;
    double scale = 1.0;
    bool annots = true;
};

class RenderWorker : public QThread {
    Q_OBJECT
public:
    static RenderWorker* instance();
    static void shutdown();

    void request(const RenderJob& job);
    void clear(quintptr client);

signals:
    void rendered(quintptr client, const void* core, int page, double scale, const QImage& image);

protected:
    void run() override;

private:
    RenderWorker() = default;
    QMutex m_mutex;
    QWaitCondition m_cond;
    std::deque<RenderJob> m_jobs;
    bool m_stop = false;
};

}  // namespace yeria
