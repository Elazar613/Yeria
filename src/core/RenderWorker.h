// Yeria - background page rendering thread.
#pragma once

#include <QImage>
#include <QRect>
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
    QRect clip;  // device pixels at `scale`; empty = whole page
    int colors = 0;  // PageColors: 0 normal, 1 dark, 2 sepia
};

// Eye-comfort page colours, applied to a rendered page.
enum PageColors { kColorsNormal = 0, kColorsDark = 1, kColorsSepia = 2 };
void applyPageColors(QImage& img, int mode);

class RenderWorker : public QThread {
    Q_OBJECT
public:
    static RenderWorker* instance();
    static void shutdown();

    void request(const RenderJob& job);
    void clear(quintptr client);

signals:
    void rendered(quintptr client, const void* core, int page, double scale, const QImage& image, const QRect& clip);

protected:
    void run() override;

private:
    RenderWorker() = default;
    QMutex m_mutex;
    QWaitCondition m_cond;
    std::deque<RenderJob> m_jobs;
    RenderJob m_current;  // being rendered right now (core not held)
    const void* m_currentCore = nullptr;
    bool m_stop = false;
};

}  // namespace yeria
