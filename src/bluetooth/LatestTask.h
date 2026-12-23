// WSA-Next © 2026 Marek Wesołowski - wesmar
// Windows usually starts or stops a Bluetooth watcher in milliseconds, but up to 15 s were measured
// on a busy PC. Android's stack gives an HCI command 2 s and then aborts (#270), so whatever answers
// Android never waits for Windows itself: it hands the work to a thread of its own here. Only the
// latest request counts, one that did not begin before the next came is left out.
#pragma once
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>
#include <utility>

namespace WN::Bt {

class LatestTask {
public:
    LatestTask() : m_thread([this] { Run(); }) {}
    // The last request is still carried out.
    ~LatestTask() {
        {
            const std::lock_guard guard(m_lock);
            m_closing = true;
        }
        m_ready.notify_one();
        m_thread.join();
    }
    LatestTask(const LatestTask&) = delete;
    LatestTask& operator=(const LatestTask&) = delete;

    void Post(std::function<void()> task) {
        {
            const std::lock_guard guard(m_lock);
            m_next = std::move(task);
        }
        m_ready.notify_one();
    }

private:
    void Run() {
        std::unique_lock guard(m_lock);
        for (;;) {
            m_ready.wait(guard, [this] { return m_closing || m_next; });
            if (!m_next) return;
            std::function<void()> task = std::exchange(m_next, nullptr);
            guard.unlock();
            task();
            task = nullptr;
            guard.lock();
        }
    }

    std::mutex m_lock;
    std::condition_variable m_ready;
    std::function<void()> m_next;
    bool m_closing = false;
    std::thread m_thread;  // last: starts once everything above exists
};

}  // namespace WN::Bt
