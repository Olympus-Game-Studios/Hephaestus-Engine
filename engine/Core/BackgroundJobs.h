#pragma once

/**
 * @file BackgroundJobs.h
 * @brief Worker threads for preparing resources off the main thread: importing models, decoding images, building
 *        derived data. Gameplay and cinematics share them through whoever owns the resources (the frame renderer).
 */

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace Hephaestus {

class BackgroundJobs {
public:
    /// Set to cancel a job: one not started is dropped; a running one sees it through its `cancelled` argument and
    /// its `done` is not called.
    using Token = std::shared_ptr<std::atomic<bool>>;
    using Work = std::function<void(const std::atomic<bool>& cancelled)>;

    /// `threads` workers, started with the first job; 0 uses the hardware's threads less one (at least one), leaving
    /// the main thread its core.
    explicit BackgroundJobs(unsigned threads = 0);
    /// Cancels what has not started and waits for running jobs.
    ~BackgroundJobs();
    BackgroundJobs(const BackgroundJobs&) = delete;
    BackgroundJobs& operator=(const BackgroundJobs&) = delete;

    /// Runs `work` on a worker (higher priority first, then in order) and `done` on the thread that calls Poll. Work
    /// that throws is logged and its `done` still runs, so nobody waits for it for ever.
    Token Submit(int priority, Work work, std::function<void()> done = {});
    /// Runs up to `maxDone` finished jobs' `done` callbacks here; returns how many ran.
    size_t Poll(size_t maxDone = static_cast<size_t>(-1));
    /// Jobs queued, running, or finished but not yet polled (cancelled ones are not counted once they end).
    size_t Pending() const;
    /// Cancels every job and waits for the running ones; their `done` callbacks are dropped.
    void CancelAll();
    unsigned ThreadCount() const { return m_threadCount; }

private:
    struct Job {
        int priority = 0;
        uint64_t order = 0;
        Work work;
        std::function<void()> done;
        Token cancelled;
    };
    void Run();

    mutable std::mutex m_mutex;
    std::condition_variable m_wake;
    std::condition_variable m_idle;
    std::deque<Job> m_queue;                     // sorted: priority, then order
    std::vector<std::pair<Token, std::function<void()>>> m_finished;
    size_t m_running = 0;
    std::vector<Token> m_runningTokens;
    uint64_t m_order = 0;
    bool m_stop = false;
    unsigned m_threadCount = 1;
    std::vector<std::thread> m_threads;
};

} // namespace Hephaestus
