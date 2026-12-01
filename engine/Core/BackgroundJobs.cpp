#include "BackgroundJobs.h"

#include <algorithm>

namespace Hephaestus {

BackgroundJobs::BackgroundJobs(unsigned threads)
{
    if (threads == 0) threads = std::max(1u, std::thread::hardware_concurrency() > 1 ? std::thread::hardware_concurrency() - 1 : 1u);
    m_threads.reserve(threads);
    for (unsigned i = 0; i < threads; ++i) m_threads.emplace_back([this] { Run(); });
}

BackgroundJobs::~BackgroundJobs()
{
    CancelAll();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_stop = true;
    }
    m_wake.notify_all();
    for (std::thread& thread : m_threads) thread.join();
}

BackgroundJobs::Token BackgroundJobs::Submit(int priority, Work work, std::function<void()> done)
{
    Job job;
    job.priority = priority;
    job.work = std::move(work);
    job.done = std::move(done);
    job.cancelled = std::make_shared<std::atomic<bool>>(false);
    Token token = job.cancelled;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        job.order = m_order++;
        const auto at = std::upper_bound(m_queue.begin(), m_queue.end(), job, [](const Job& a, const Job& b) {
            return a.priority != b.priority ? a.priority > b.priority : a.order < b.order;
        });
        m_queue.insert(at, std::move(job));
    }
    m_wake.notify_one();
    return token;
}

void BackgroundJobs::Run()
{
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_wake.wait(lock, [this] { return m_stop || !m_queue.empty(); });
            if (m_stop && m_queue.empty()) return;
            job = std::move(m_queue.front());
            m_queue.pop_front();
            ++m_running;
            m_runningTokens.push_back(job.cancelled);
        }
        if (!job.cancelled->load()) job.work(*job.cancelled);
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            --m_running;
            m_runningTokens.erase(std::find(m_runningTokens.begin(), m_runningTokens.end(), job.cancelled));
            if (!job.cancelled->load()) m_finished.emplace_back(job.cancelled, std::move(job.done));
        }
        m_idle.notify_all();
    }
}

size_t BackgroundJobs::Poll(size_t maxDone)
{
    std::vector<std::pair<Token, std::function<void()>>> finished;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        const size_t n = std::min(maxDone, m_finished.size());
        finished.assign(std::make_move_iterator(m_finished.begin()), std::make_move_iterator(m_finished.begin() + n));
        m_finished.erase(m_finished.begin(), m_finished.begin() + n);
    }
    size_t ran = 0;
    for (auto& [token, done] : finished) {
        if (token->load()) continue; // cancelled after it finished
        if (done) done();
        ++ran;
    }
    return ran;
}

size_t BackgroundJobs::Pending() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    size_t n = m_running + m_finished.size();
    for (const Job& job : m_queue) n += job.cancelled->load() ? 0 : 1;
    return n;
}

void BackgroundJobs::CancelAll()
{
    std::unique_lock<std::mutex> lock(m_mutex);
    for (Job& job : m_queue) job.cancelled->store(true);
    for (const Token& token : m_runningTokens) token->store(true);
    m_queue.clear();
    m_finished.clear();
    m_idle.wait(lock, [this] { return m_running == 0; });
    m_finished.clear(); // what the running jobs finished meanwhile
}

} // namespace Hephaestus
