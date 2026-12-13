#include "core/RenderWorker.h"

#include "core/PdfDocument.h"

namespace yeria {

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
        && m_current.scale == job.scale && m_current.clip == job.clip)
        return;  // already being rendered; the result is on its way
    for (auto it = m_jobs.begin(); it != m_jobs.end(); ++it) {
        if (it->client == job.client && it->core == job.core && it->page == job.page && it->scale == job.scale && it->clip == job.clip) {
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
            m_current = {job.client, nullptr, job.page, job.scale, job.annots, job.clip};
            m_currentCore = job.core.get();
        }
        QImage img = job.core->render(job.page, job.scale, job.annots, job.annots, false, job.clip);
        emit rendered(job.client, job.core.get(), job.page, job.scale, img, job.clip);
        {
            QMutexLocker l(&m_mutex);
            m_currentCore = nullptr;
        }
        job.core.reset();  // may destroy the core here; PdfCore locks PDFium itself
    }
}

}  // namespace yeria
