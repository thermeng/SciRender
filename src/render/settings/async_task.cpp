#include "render/settings/async_task.h"

#include <algorithm>
#include <utility>

namespace async_core {

ThreadPool::ThreadPool(int workers) {
    const int n = std::max(1, workers);
    m_workers.reserve(static_cast<std::size_t>(n));
    for (int i = 0; i < n; ++i)
        m_workers.emplace_back([this] { workerLoop(); });
}

ThreadPool::~ThreadPool() {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stopping = true;
    }
    m_cv.notify_all();
    for (auto& t : m_workers)
        if (t.joinable()) t.join();
}

void ThreadPool::submit(std::function<void()> fn) {
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_stopping) return;
        m_tasks.push_back(std::move(fn));
    }
    m_cv.notify_one();
}

void ThreadPool::workerLoop() {
    for (;;) {
        std::function<void()> fn;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait(lock, [this] { return m_stopping || !m_tasks.empty(); });
            if (m_tasks.empty()) return; // stopping and drained
            fn = std::move(m_tasks.front());
            m_tasks.pop_front();
        }
        fn();
    }
}

} // namespace async_core
