#include "Core/BackgroundJobs.h"

#include <atomic>
#include <chrono>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

using Hephaestus::BackgroundJobs;

namespace {

bool Check(bool condition, const std::string& message)
{
    std::cout << (condition ? "[PASS] " : "[FAIL] ") << message << '\n';
    return condition;
}

void PollUntilIdle(BackgroundJobs& jobs)
{
    for (int i = 0; i < 2000 && jobs.Pending() > 0; ++i) {
        jobs.Poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    jobs.Poll();
}

} // namespace

int main()
{
    bool ok = true;
    {
        // Results come back on the polling thread, in order of priority when one worker takes them.
        BackgroundJobs jobs(1);
        std::atomic<bool> gate{false};
        jobs.Submit(0, [&](const std::atomic<bool>&) { while (!gate.load()) std::this_thread::yield(); });
        std::vector<int> order;
        const auto main = std::this_thread::get_id();
        bool onMain = true;
        for (int i = 0; i < 3; ++i) {
            jobs.Submit(i == 2 ? 10 : 0, [](const std::atomic<bool>&) {}, [&order, &onMain, main, i] {
                order.push_back(i);
                onMain = onMain && std::this_thread::get_id() == main;
            });
        }
        ok &= Check(jobs.Pending() == 4, "queued and running jobs are pending");
        gate = true;
        PollUntilIdle(jobs);
        ok &= Check(order == std::vector<int>({2, 0, 1}), "higher priority first, then in order");
        ok &= Check(onMain, "done callbacks run on the polling thread");
        ok &= Check(jobs.Pending() == 0, "nothing pending once polled");
    }
    {
        // A cancelled job does not run (queued) or report (running).
        BackgroundJobs jobs(1);
        std::atomic<bool> gate{false}, sawCancel{false};
        bool doneRan = false, laterRan = false;
        auto running = jobs.Submit(0, [&](const std::atomic<bool>& cancelled) {
            while (!gate.load()) std::this_thread::yield();
            sawCancel = cancelled.load();
        }, [&] { doneRan = true; });
        auto queued = jobs.Submit(0, [&](const std::atomic<bool>&) { laterRan = true; });
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        running->store(true);
        queued->store(true);
        gate = true;
        PollUntilIdle(jobs);
        ok &= Check(sawCancel && !doneRan, "a running job sees its cancellation and does not report");
        ok &= Check(!laterRan, "a queued job that was cancelled never runs");
    }
    {
        // Shutting down with work queued cancels it and waits for the running job.
        std::atomic<int> ran{0};
        {
            BackgroundJobs jobs(2);
            for (int i = 0; i < 100; ++i) {
                jobs.Submit(0, [&](const std::atomic<bool>&) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(2));
                    ++ran;
                });
            }
        }
        ok &= Check(ran.load() < 100, "shutting down drops queued jobs");
    }
    return ok ? 0 : 1;
}
