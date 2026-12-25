#pragma once

// Async primitives for the Qt-free controllers: deadline debounce driven
// by poll(), a thread-safe completion queue drained on the host thread,
// and a small worker pool. Workers never call host code directly — they
// post results to a CompletionQueue that poll() drains.

#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace async_core {

using Clock = std::chrono::steady_clock;

// One-shot deadline timer, checked via expired(now) from poll().
// Testable with a fake clock.
class Debounce {
public:
    void arm(std::chrono::milliseconds delay, Clock::time_point now) {
        m_deadline = now + delay;
    }
    void disarm() { m_deadline.reset(); }
    bool armed() const { return m_deadline.has_value(); }
    // True exactly once, at/after the deadline; disarms itself.
    bool expired(Clock::time_point now) {
        if (m_deadline && now >= *m_deadline) {
            m_deadline.reset();
            return true;
        }
        return false;
    }

private:
    std::optional<Clock::time_point> m_deadline;
};

// Thread-safe FIFO. Workers post; the host thread drains in poll().
template <typename T>
class CompletionQueue {
public:
    void post(T value) {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_items.push_back(std::move(value));
    }
    std::vector<T> drain() {
        std::vector<T> out;
        std::lock_guard<std::mutex> lock(m_mutex);
        out.reserve(m_items.size());
        for (auto& item : m_items) out.push_back(std::move(item));
        m_items.clear();
        return out;
    }
    bool empty() const {
        std::lock_guard<std::mutex> lock(m_mutex);
        return m_items.empty();
    }

private:
    mutable std::mutex m_mutex;
    std::vector<T> m_items;
};

// Minimal fixed-size pool. Destruction stops accepting work, drains the
// pending queue (tasks are finite CPU jobs), and joins workers.
class ThreadPool {
public:
    explicit ThreadPool(int workers);
    ~ThreadPool();
    ThreadPool(const ThreadPool&) = delete;
    ThreadPool& operator=(const ThreadPool&) = delete;

    void submit(std::function<void()> fn);

private:
    void workerLoop();

    std::vector<std::thread> m_workers;
    std::deque<std::function<void()>> m_tasks;
    std::mutex m_mutex;
    std::condition_variable m_cv;
    bool m_stopping = false;
};

} // namespace async_core
