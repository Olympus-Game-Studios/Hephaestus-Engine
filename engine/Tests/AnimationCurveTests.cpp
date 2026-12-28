#include "Animation/AnimationCurve.h"

#include <cmath>
#include <iostream>

using namespace Hephaestus;

namespace {

bool Check(bool condition, const char* message) {
    if (!condition) std::cerr << "[FAIL] " << message << '\n';
    return condition;
}

bool Near(float a, float b, float eps = 1e-4f) { return std::fabs(a - b) <= eps; }

AnimationCurve Curve(std::initializer_list<std::pair<double, float>> points, CurveInterpolation interpolation,
                     TangentMode mode = TangentMode::AutoClamped) {
    AnimationCurve curve;
    for (const auto& [time, value] : points) {
        CurveKey key;
        key.time = time;
        key.value = value;
        key.interpolation = interpolation;
        key.tangentMode = mode;
        curve.keys.push_back(key);
    }
    curve.Normalize();
    return curve;
}

} // namespace

int main() {
    bool pass = true;

    pass &= Check(AnimationCurve{}.Evaluate(3.0) == 0.0f, "an empty curve is 0");

    const AnimationCurve linear = Curve({{0.0, 0.0f}, {2.0, 4.0f}}, CurveInterpolation::Linear);
    pass &= Check(Near(linear.Evaluate(0.5), 1.0f) && Near(linear.Evaluate(2.0), 4.0f), "linear keys interpolate linearly");
    pass &= Check(Near(linear.Evaluate(-1.0), 0.0f) && Near(linear.Evaluate(9.0), 4.0f), "constant extrapolation holds the end keys");

    const AnimationCurve step = Curve({{0.0, 1.0f}, {1.0, 5.0f}}, CurveInterpolation::Constant);
    pass &= Check(Near(step.Evaluate(0.99), 1.0f) && Near(step.Evaluate(1.0), 5.0f), "constant keys hold until the next key");

    // Two auto-clamped keys have flat ends: the Hermite curve is smoothstep, the old Timeline's Smooth ease.
    const AnimationCurve ease = Curve({{0.0, 0.0f}, {1.0, 1.0f}}, CurveInterpolation::Cubic);
    pass &= Check(Near(ease.Evaluate(0.25), 0.15625f) && Near(ease.Evaluate(0.5), 0.5f), "flat cubic keys ease in and out");

    // Auto tangents through collinear keys make a straight line.
    const AnimationCurve autoLine = Curve({{0.0, 0.0f}, {1.0, 1.0f}, {2.0, 2.0f}}, CurveInterpolation::Cubic, TangentMode::Auto);
    pass &= Check(Near(autoLine.Evaluate(0.5), 0.5f) && Near(autoLine.Evaluate(1.5), 1.5f), "auto tangents follow collinear keys");

    // Auto-clamped: a peak is flat and the curve never overshoots its keys.
    const AnimationCurve peak = Curve({{0.0, 0.0f}, {1.0, 1.0f}, {2.0, 0.0f}}, CurveInterpolation::Cubic);
    pass &= Check(peak.keys[1].inSlope == 0.0f && peak.keys[1].outSlope == 0.0f, "a peak key gets flat tangents");
    float highest = -1.0f;
    for (int i = 0; i <= 200; ++i) highest = std::max(highest, peak.Evaluate(i * 0.01));
    pass &= Check(Near(highest, 1.0f), "an auto-clamped curve does not overshoot its peak");
    const AnimationCurve rising = Curve({{0.0, 0.0f}, {1.0, 0.1f}, {2.0, 10.0f}}, CurveInterpolation::Cubic);
    bool monotone = true;
    float previous = rising.Evaluate(0.0);
    for (int i = 1; i <= 200; ++i) {
        const float v = rising.Evaluate(i * 0.01);
        monotone &= v >= previous - 1e-5f;
        previous = v;
    }
    pass &= Check(monotone, "auto-clamped keys that rise keep rising between them");

    // Weighted handles at the default one third match the unweighted curve; longer handles change the shape.
    AnimationCurve weighted = Curve({{0.0, 0.0f}, {1.0, 1.0f}, {3.0, 0.0f}}, CurveInterpolation::Cubic, TangentMode::User);
    weighted.keys[0].outSlope = 2.0f;
    weighted.keys[1].inSlope = 0.5f;
    AnimationCurve unweighted = weighted;
    for (CurveKey& key : weighted.keys) key.weighted = true;
    pass &= Check(Near(weighted.Evaluate(0.3), unweighted.Evaluate(0.3)) && Near(weighted.Evaluate(0.8), unweighted.Evaluate(0.8)),
                  "weighted keys at one-third handles match unweighted keys");
    weighted.keys[0].outWeight = 0.9f;
    pass &= Check(!Near(weighted.Evaluate(0.3), unweighted.Evaluate(0.3), 1e-3f), "a longer handle changes the curve");
    pass &= Check(Near(weighted.Evaluate(0.0), 0.0f) && Near(weighted.Evaluate(1.0), 1.0f), "weighted curves still pass through their keys");

    // Extrapolation.
    AnimationCurve cycle = Curve({{0.0, 0.0f}, {1.0, 1.0f}}, CurveInterpolation::Linear);
    cycle.post = Extrapolation::Cycle;
    pass &= Check(Near(cycle.Evaluate(2.25), 0.25f), "cycle repeats the keys");
    cycle.post = Extrapolation::CycleWithOffset;
    pass &= Check(Near(cycle.Evaluate(2.25), 2.25f), "cycle with offset keeps climbing");
    cycle.post = Extrapolation::PingPong;
    pass &= Check(Near(cycle.Evaluate(1.25), 0.75f) && Near(cycle.Evaluate(2.25), 0.25f), "ping-pong reverses every other cycle");
    cycle.pre = Extrapolation::Linear;
    pass &= Check(Near(cycle.Evaluate(-0.5), -0.5f), "linear extrapolation continues the first segment");

    // SetKey replaces the key at the same time and keeps the keys sorted.
    AnimationCurve edit;
    edit.SetKey(1.0, 5.0f);
    edit.SetKey(0.0, 1.0f);
    const size_t index = edit.SetKey(1.0002, 7.0f);
    pass &= Check(edit.keys.size() == 2 && index == 1 && edit.keys[1].value == 7.0f && edit.keys[0].time == 0.0,
                  "setting a key at an existing time replaces its value");
    edit.RemoveKey(0);
    pass &= Check(edit.keys.size() == 1 && Near(edit.Evaluate(0.0), 7.0f), "removing a key leaves the rest");

    // Legacy smoothing at 100 is the straight line from the first key to the last.
    AnimationCurve smoothed = Curve({{0.0, 0.0f}, {1.0, 5.0f}, {2.0, 2.0f}}, CurveInterpolation::Linear);
    smoothed.modifiers.push_back({CurveModifierType::LegacySmoothing, 100.0f});
    pass &= Check(Near(smoothed.Evaluate(1.0), 1.0f) && Near(smoothed.EvaluateKeys(1.0), 5.0f),
                  "legacy smoothing at 100 is the first-to-last line; the keys are unchanged");

    std::cout << (pass ? "AnimationCurveTests passed\n" : "AnimationCurveTests FAILED\n");
    return pass ? 0 : 1;
}
