#include "core/RenderWorker.h"

#include "core/PdfDocument.h"

#include <algorithm>

namespace yeria {

// Dark: lightness is inverted (white paper becomes near black, black text near white) while
// colours keep their hue, so highlights and coloured text stay recognisable.
// Sepia: the paper becomes warm cream; black stays black.
void applyPageColors(QImage& img, int mode) {
    if (mode == kColorsNormal || img.isNull()) return;
    if (img.format() != QImage::Format_ARGB32_Premultiplied && img.format() != QImage::Format_ARGB32 && img.format() != QImage::Format_RGB32)
        img = img.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    const int h = img.height(), w = img.width();
    for (int y = 0; y < h; ++y) {
        QRgb* px = reinterpret_cast<QRgb*>(img.scanLine(y));
        for (int x = 0; x < w; ++x) {
            const int r = qRed(px[x]), g = qGreen(px[x]), b = qBlue(px[x]), a = qAlpha(px[x]);
            if (mode == kColorsDark) {
                const int lum = (r * 77 + g * 150 + b * 29) >> 8;
                const int target = 232 - lum * 204 / 255;  // paper -> 28, ink -> 232
                const int d = target - lum;
                px[x] = qRgba(std::clamp(r + d, 0, 255), std::clamp(g + d, 0, 255), std::clamp(b + d, 0, 255), a);
            } else {
                px[x] = qRgba(r * 245 / 255, g * 236 / 255, b * 214 / 255, a);
            }
        }
    }
}

static RenderWorker* g_worker = nullptr;

RenderWorker* RenderWorker::instance() {
    if (!g_worker) {
        g_worker = new RenderWorker;
        g_worker->start(QThread::LowPriority);
    }
    return g_worker;
}

void RenderWorker::shutdown() {
    if (!g_worker) return;
    {
        QMutexLocker l(&g_worker->m_mutex);
        g_worker->m_stop = true;
        g_worker->m_jobs.clear();
        g_worker->m_cond.wakeAll();
    }
    g_worker->wait();
    delete g_worker;
    g_worker = nullptr;
}

void RenderWorker::request(const RenderJob& job) {
    QMutexLocker l(&m_mutex);
    if (m_currentCore == job.core.get() && m_current.client == job.client && m_current.page == job.page
        && m_current.scale == job.scale && m_current.clip == job.clip && m_current.colors == job.colors)
        return;  // already being rendered; the result is on its way
    for (auto it = m_jobs.begin(); it != m_jobs.end(); ++it) {
        if (it->client == job.client && it->core == job.core && it->page == job.page && it->scale == job.scale && it->clip == job.clip && it->colors == job.colors) {
            m_jobs.erase(it);
            break;
        }
    }
    m_jobs.push_back(job);  // newest first (LIFO): what the user looks at now
    while (m_jobs.size() > 64) m_jobs.pop_front();
    m_cond.wakeOne();
}

void RenderWorker::clear(quintptr client) {
    QMutexLocker l(&m_mutex);
    std::erase_if(m_jobs, [client](const RenderJob& j) { return j.client == client; });
}

void RenderWorker::run() {
    for (;;) {
        RenderJob job;
        {
            QMutexLocker l(&m_mutex);
            while (!m_stop && m_jobs.empty()) m_cond.wait(&m_mutex);
            if (m_stop) return;
            job = std::move(m_jobs.back());
            m_jobs.pop_back();
            m_current = {job.client, nullptr, job.page, job.scale, job.annots, job.clip, job.colors};
            m_currentCore = job.core.get();
        }
        QImage img = job.core->render(job.page, job.scale, job.annots, job.annots, false, job.clip);
        applyPageColors(img, job.colors);
        emit rendered(job.client, job.core.get(), job.page, job.scale, img, job.clip);
        {
            QMutexLocker l(&m_mutex);
            m_currentCore = nullptr;
        }
        job.core.reset();  // may destroy the core here; PdfCore locks PDFium itself
    }
}

}  // namespace yeria
