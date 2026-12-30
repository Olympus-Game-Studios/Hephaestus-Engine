// Renderer profiling: percentile summaries, frame history, command counters and the renderer.* automation tools.
#include "Automation/AutomationService.h"
#include "Automation/ViewportAutomation.h"
#include "Gfx/RenderProfiling.h"

#include <chrono>
#include <cmath>
#include <future>
#include <iostream>
#include <string>
#include <thread>

namespace A = Hephaestus::Automation;
using Hephaestus::FrameSample;
using Hephaestus::FrameSampleHistory;
using Hephaestus::SummarizeTimes;

namespace {
class Backend final : public A::AutomationBackend {
public:
    A::HostMask host = A::HostMask::Editor;
    bool rendererAvailable = true;
    std::uint64_t rendered = 0;
    std::uint64_t profiledFirst = 0;
    std::uint64_t profiledCount = 0;
    bool lastDetailed = false;

    A::HostMask Host() const noexcept override { return host; }
    A::SceneAccess ActiveScene() noexcept override { return {}; }
    Hephaestus::PlayState GetPlayState() const noexcept override { return Hephaestus::PlayState::Editor; }
    A::Json GetRendererDiagnostics(bool detailed) const override
    {
        const_cast<Backend*>(this)->lastDetailed = detailed;
        return {{"available", rendererAvailable}, {"renderedFrames", rendered}};
    }
    std::uint64_t RenderedFrameCount() const override { return rendered; }
    A::Json GetRendererProfile(std::uint64_t firstFrame, std::uint64_t frameCount) const override
    {
        auto* self = const_cast<Backend*>(this);
        self->profiledFirst = firstFrame;
        self->profiledCount = frameCount;
        return {{"firstFrame", firstFrame}, {"frames", frameCount}};
    }
};
} // namespace

int main()
{
    bool ok = true;
    auto check = [&](bool value, const char* message) {
        if (!value) std::cerr << "[FAIL] " << message << '\n';
        ok &= value;
    };

    // Nearest-rank percentiles over 1..100: p95 is 95, p99 is 99; unknown (negative) samples are ignored.
    std::vector<float> values;
    for (int i = 100; i >= 1; --i) values.push_back(static_cast<float>(i));
    values.push_back(-1.0f);
    const auto summary = SummarizeTimes(values);
    check(summary.count == 100, "Negative samples are excluded from the count");
    check(summary.median == 50.0 && summary.p95 == 95.0 && summary.p99 == 99.0, "Nearest-rank percentiles");
    check(summary.min == 1.0 && summary.max == 100.0 && std::abs(summary.mean - 50.5) < 1e-9, "Min, max and mean");
    check(SummarizeTimes({}).count == 0 && SummarizeTimes({-1.0f}).count == 0, "Empty input summarizes to nothing");
    const auto single = SummarizeTimes({7.0f});
    check(single.median == 7.0 && single.p99 == 7.0, "A single sample is every percentile");

    // History keeps the newest frames and refuses overwritten or unknown ones.
    FrameSampleHistory history;
    check(history.Find(1) == nullptr && history.Collect(1, 10).empty(), "Empty history finds nothing");
    for (std::uint64_t frame = 1; frame <= FrameSampleHistory::kCapacity + 10; ++frame) {
        FrameSample sample;
        sample.frame = frame;
        sample.cpuFrameMs = static_cast<float>(frame);
        history.Push(sample);
    }
    check(history.Find(5) == nullptr, "Overwritten frames are gone");
    const std::uint64_t newest = FrameSampleHistory::kCapacity + 10;
    check(history.Find(newest) && history.Find(newest)->cpuFrameMs == static_cast<float>(newest), "Newest frame held");
    const auto collected = history.Collect(newest - 2, 5);
    check(collected.size() == 3 && collected.front().frame == newest - 2 && collected.back().frame == newest,
          "Collect returns held frames in order and skips frames not yet rendered");
    check(history.Find(0) == nullptr, "Frame 0 is never a valid frame");
    FrameSample fresh;
    check(fresh.gpuFrameMs < 0.0f && fresh.gpuPassMs[0] < 0.0f, "GPU times start unknown");

    // Counters: indexed draws add triangles per instance; costs track count, total and maximum.
    auto& counters = Hephaestus::CommandCounters();
    counters.draws = 0;
    counters.indexedTriangles = 0;
    Hephaestus::CountIndexedDraw(36, 2);
    Hephaestus::CountDraw();
    check(counters.draws == 2 && counters.indexedTriangles == 24, "Indexed draws count triangles times instances");
    std::thread other([] { Hephaestus::CountDraw(); Hephaestus::CountDispatch(); });
    other.join();
    check(counters.draws == 2 && counters.dispatches == 0, "Another thread's recording does not reach this frame");
    Hephaestus::RenderCost cost;
    cost.Add(5);
    cost.Add(20);
    cost.Add(10, 3);
    check(cost.count == 5 && cost.nanoseconds == 35 && cost.maxNanoseconds == 20, "Cost count, total and max");

    // renderer.profile waits for warmup, the requested frames and the GPU timestamp latency.
    Backend backend;
    A::AutomationService service(backend);
    A::RegisterRendererDiagnostics(service);
    auto call = [&](std::string name, A::Json args = A::Json::object()) {
        auto posted = service.Post({std::move(name), std::move(args)});
        service.Tick();
        return posted.result.get();
    };

    const auto stats = call("renderer.get_stats", {{"detailed", true}});
    check(stats.Ok() && stats.value["renderedFrames"] == 0 && backend.lastDetailed, "get_stats forwards detailed");
    check(!call("renderer.get_stats", {{"detailed", 1}}).Ok(), "get_stats rejects a non-boolean detailed");

    backend.rendered = 100;
    auto pending = service.Post({"renderer.profile", {{"frames", 10}, {"warmupFrames", 5}}});
    service.Tick();
    check(pending.result.wait_for(std::chrono::seconds(0)) == std::future_status::timeout, "Profile waits");
    // First profiled frame is 106 (after 5 warmup frames); it ends at 115 and needs 4 more for GPU results.
    backend.rendered = 118;
    service.Tick();
    check(pending.result.wait_for(std::chrono::seconds(0)) == std::future_status::timeout,
          "Profile waits for GPU results of its last frame");
    backend.rendered = 119;
    service.Tick();
    const auto profiled = pending.result.get();
    check(profiled.Ok() && backend.profiledFirst == 106 && backend.profiledCount == 10 &&
              profiled.value["warmupFrames"] == 5,
          "Profile summarizes the frames after warmup");

    check(!call("renderer.profile", {{"frames", 0}}).Ok(), "Zero frames is rejected");
    check(!call("renderer.profile", {{"frames", 5000}}).Ok(), "Frames above the request deadline are rejected");
    check(!call("renderer.profile", {{"warmupFrames", -1}}).Ok(), "Negative warmup is rejected");

    // firstFrame summarizes from an earlier frame still in the history (a change made between two calls is included).
    backend.rendered = 200;
    auto since = service.Post({"renderer.profile", {{"frames", 20}, {"firstFrame", 190}}});
    service.Tick();
    check(since.result.wait_for(std::chrono::seconds(0)) == std::future_status::timeout, "firstFrame waits for its frames");
    backend.rendered = 213; // 190..209 plus 4 frames of GPU latency
    service.Tick();
    const auto sinceResult = since.result.get();
    check(sinceResult.Ok() && backend.profiledFirst == 190 && backend.profiledCount == 20, "Profile starts at firstFrame");
    check(!call("renderer.profile", {{"firstFrame", 0}}).Ok(), "firstFrame 0 is rejected");
    check(!call("renderer.profile", {{"firstFrame", 300}}).Ok(), "A frame not rendered yet is rejected");
    backend.rendered = 10000;
    check(!call("renderer.profile", {{"frames", 10}, {"firstFrame", 100}}).Ok(), "A frame no longer in the history is rejected");
    backend.rendered = 213;

    // A renderer that stops presenting fails instead of hanging.
    auto stalled = service.Post({"renderer.profile", {{"frames", 1}}});
    for (int i = 0; i < 302; ++i) service.Tick();
    const auto stalledResult = stalled.result.get();
    check(!stalledResult.Ok() && stalledResult.error->code == A::ErrorCode::ToolUnavailable,
          "Profile fails when no frame renders");

    backend.rendererAvailable = false;
    const auto unavailable = call("renderer.get_stats");
    check(!unavailable.Ok() && unavailable.error->code == A::ErrorCode::ToolUnavailable,
          "get_stats fails without a renderer");
    check(!call("renderer.profile").Ok(), "profile fails without a renderer");

    backend.rendererAvailable = true;
    backend.host = A::HostMask::Runtime;
    check(call("renderer.get_stats").Ok(), "Packaged runtime host has renderer.get_stats");

    if (!ok) return 1;
    std::cout << "RenderProfilingTests passed\n";
    return 0;
}
