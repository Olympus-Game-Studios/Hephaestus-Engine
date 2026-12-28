#include "Gfx/FrameBenchmark.h"

#include <cmath>
#include <iostream>

using namespace Hephaestus;

namespace {

bool Check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "[FAIL] " << message << '\n';
    }
    return condition;
}

bool Near(double a, double b) { return std::fabs(a - b) < 1e-6; }

} // namespace

int main() {
    bool pass = true;

    pass &= Check(SummarizeFrameTimes({}).frames == 0, "an empty run summarises to nothing");

    // 1000 frames at 16 ms with ten 50 ms spikes.
    std::vector<double> frames(1000, 16.0);
    for (int i = 0; i < 10; ++i) frames[static_cast<size_t>(i) * 97] = 50.0;
    const FrameTimeSummary s = SummarizeFrameTimes(frames);
    pass &= Check(s.frames == 1000, "every frame is counted");
    pass &= Check(Near(s.p50Ms, 16.0) && Near(s.p95Ms, 16.0), "the median and p95 ignore ten spikes in a thousand");
    pass &= Check(Near(s.p99Ms, 16.0) && Near(s.maxMs, 50.0), "p99 is the 990th frame and max the worst");
    pass &= Check(Near(s.meanMs, (990.0 * 16.0 + 10.0 * 50.0) / 1000.0), "the mean includes the spikes");
    pass &= Check(Near(s.onePercentLowFps, 20.0), "the 1% low is the frame rate of the slowest ten frames");
    pass &= Check(Near(s.pointOnePercentLowFps, 20.0), "the 0.1% low uses at least one frame");
    pass &= Check(s.hitches == 10, "frames over twice the median are hitches");

    std::cout << (pass ? "FrameBenchmarkTests passed\n" : "FrameBenchmarkTests FAILED\n");
    return pass ? 0 : 1;
}
