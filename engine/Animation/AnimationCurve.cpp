#include "AnimationCurve.h"

#include <algorithm>
#include <cstdint>
#include <string_view>
#include <cmath>

namespace Hephaestus {
namespace {

constexpr double kSameTime = 5e-4; // keys closer than this are the same key

float Lerp(float a, float b, float t) { return a + (b - a) * t; }

// Unit cubic Hermite with slopes already scaled to the segment.
float Hermite(float v0, float m0, float v1, float m1, float u)
{
    const float u2 = u * u, u3 = u2 * u;
    return (2.0f * u3 - 3.0f * u2 + 1.0f) * v0 + (u3 - 2.0f * u2 + u) * m0 + (3.0f * u2 - 2.0f * u3) * v1 +
           (u3 - u2) * m1;
}

float Bezier(float p0, float p1, float p2, float p3, float s)
{
    const float r = 1.0f - s;
    return r * r * r * p0 + 3.0f * r * r * s * p1 + 3.0f * r * s * s * p2 + s * s * s * p3;
}

float EvaluateSegment(const CurveKey& a, const CurveKey& b, double time)
{
    const double dt = b.time - a.time;
    if (dt <= 0.0 || a.interpolation == CurveInterpolation::Constant) return a.value;
    const float u = static_cast<float>(std::clamp((time - a.time) / dt, 0.0, 1.0));
    if (a.interpolation == CurveInterpolation::Linear) return Lerp(a.value, b.value, u);
    const float span = static_cast<float>(dt);
    if (!a.weighted && !b.weighted) return Hermite(a.value, a.outSlope * span, b.value, b.inSlope * span, u);
    // Weighted handles: x(s) is no longer s, so find the curve parameter whose time is `u`.
    const float w0 = std::clamp(a.weighted ? a.outWeight : 1.0f / 3.0f, 0.0f, 1.0f);
    const float w1 = std::clamp(b.weighted ? b.inWeight : 1.0f / 3.0f, 0.0f, 1.0f);
    const float x1 = w0, x2 = 1.0f - w1;
    float lo = 0.0f, hi = 1.0f, s = u;
    for (int i = 0; i < 24; ++i) {
        const float x = Bezier(0.0f, x1, x2, 1.0f, s) - u;
        if (std::fabs(x) < 1e-6f) break;
        if (x > 0.0f) hi = s; else lo = s;
        const float r = 1.0f - s;
        const float dx = 3.0f * r * r * x1 + 6.0f * r * s * (x2 - x1) + 3.0f * s * s * (1.0f - x2);
        const float next = dx > 1e-6f ? s - x / dx : 0.5f * (lo + hi);
        s = next > lo && next < hi ? next : 0.5f * (lo + hi);
    }
    return Bezier(a.value, a.value + a.outSlope * w0 * span, b.value - b.inSlope * w1 * span, b.value, s);
}

// Slope used to continue the curve past an end key: the end segment's if it is linear, the key's tangent if cubic.
float EndSlope(const CurveKey& end, const CurveKey& neighbour, bool atStart)
{
    const CurveKey& segmentStart = atStart ? end : neighbour;
    if (segmentStart.interpolation == CurveInterpolation::Constant) return 0.0f;
    if (segmentStart.interpolation == CurveInterpolation::Linear) {
        const double dt = atStart ? neighbour.time - end.time : end.time - neighbour.time;
        return dt > 0.0 ? static_cast<float>((atStart ? neighbour.value - end.value : end.value - neighbour.value) / dt)
                        : 0.0f;
    }
    return atStart ? end.inSlope : end.outSlope;
}

void ApplyLegacySmoothing(const std::vector<CurveKey>& keys, float amount, double time, float& value)
{
    const float s = std::clamp(amount / 100.0f, 0.0f, 1.0f);
    const size_t n = keys.size();
    if (s <= 0.0f || n < 2) return;
    const CurveKey& first = keys.front();
    const CurveKey& last = keys.back();
    if (last.time <= first.time || time <= first.time || time >= last.time) return;
    size_t i = 0;
    while (i + 2 < n && keys[i + 1].time <= time) ++i;
    const CurveKey& a = keys[i];
    const CurveKey& b = keys[i + 1];
    const double dt = b.time - a.time;
    const float u = dt > 0.0 ? static_cast<float>((time - a.time) / dt) : 0.0f;
    auto tangent = [&](size_t k) {
        const CurveKey& prev = keys[k == 0 ? 0 : k - 1];
        const CurveKey& next = keys[k + 1 >= n ? n - 1 : k + 1];
        const double span = next.time - prev.time;
        return span > 0.0 ? static_cast<float>((next.value - prev.value) / span) : 0.0f;
    };
    const float span = static_cast<float>(dt);
    const float curve = Hermite(a.value, tangent(i) * span, b.value, tangent(i + 1) * span, u);
    const float line = Lerp(first.value, last.value, static_cast<float>((time - first.time) / (last.time - first.time)));
    value = s <= 0.5f ? Lerp(value, curve, s * 2.0f) : Lerp(curve, line, s * 2.0f - 1.0f);
}

} // namespace

float AnimationCurve::EvaluateKeys(double time) const
{
    const size_t n = keys.size();
    if (n == 0) return 0.0f;
    if (n == 1) return keys[0].value;
    const CurveKey& first = keys.front();
    const CurveKey& last = keys.back();
    const double period = last.time - first.time;

    const bool before = time < first.time;
    if (before || time > last.time) {
        const Extrapolation mode = before ? pre : post;
        if (mode == Extrapolation::Constant || period <= 0.0) return before ? first.value : last.value;
        if (mode == Extrapolation::Linear) {
            return before ? first.value + EndSlope(first, keys[1], true) * static_cast<float>(time - first.time)
                          : last.value + EndSlope(last, keys[n - 2], false) * static_cast<float>(time - last.time);
        }
        const double cycles = std::floor((time - first.time) / period);
        double local = time - cycles * period;
        if (mode == Extrapolation::PingPong && std::fmod(std::fabs(cycles), 2.0) == 1.0) {
            local = last.time - (local - first.time);
        }
        float value = EvaluateKeys(std::clamp(local, first.time, last.time));
        if (mode == Extrapolation::CycleWithOffset) value += static_cast<float>(cycles) * (last.value - first.value);
        return value;
    }

    const auto next = std::upper_bound(keys.begin(), keys.end(), time,
                                       [](double t, const CurveKey& key) { return t < key.time; });
    if (next == keys.end()) return last.value;
    if (next == keys.begin()) return first.value;
    return EvaluateSegment(*(next - 1), *next, time);
}

namespace {

// Smooth 1D noise in -1..1: random gradients at whole numbers, blended with a quintic (Perlin's).
float Gradient(int i, float seed)
{
    uint32_t h = static_cast<uint32_t>(i) * 0x27d4eb2du ^ static_cast<uint32_t>(seed * 1000.0f) * 0x165667b1u;
    h ^= h >> 15;
    h *= 0x85ebca6bu;
    h ^= h >> 13;
    return static_cast<float>(h & 0xFFFF) / 32767.5f - 1.0f;
}

float Noise1D(double x, float seed)
{
    const double f = std::floor(x);
    const int i = static_cast<int>(f);
    const float t = static_cast<float>(x - f);
    const float a = Gradient(i, seed) * t, b = Gradient(i + 1, seed) * (t - 1.0f);
    const float u = t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f);
    return std::clamp((a + (b - a) * u) * 2.0f, -1.0f, 1.0f);
}

constexpr double kSpringStep = 1.0 / 240.0;

} // namespace

const char* CurveModifierName(CurveModifierType type)
{
    switch (type) {
    case CurveModifierType::Noise: return "noise";
    case CurveModifierType::Oscillate: return "oscillate";
    case CurveModifierType::Drift: return "drift";
    case CurveModifierType::Stepped: return "stepped";
    case CurveModifierType::Spring: return "spring";
    default: return "legacySmoothing";
    }
}

bool ParseCurveModifier(const char* name, CurveModifierType& out)
{
    for (CurveModifierType t : {CurveModifierType::LegacySmoothing, CurveModifierType::Noise, CurveModifierType::Oscillate,
                                CurveModifierType::Drift, CurveModifierType::Stepped, CurveModifierType::Spring}) {
        if (std::string_view(name) == CurveModifierName(t)) {
            out = t;
            return true;
        }
    }
    return false;
}

bool AnimationCurve::HasLiveModifiers() const
{
    return !modifiers.empty();
}

float AnimationCurve::Evaluate(double time) const
{
    // Stepped holds the curve at the start of each step, so it changes the time the keys are read at.
    double sampleTime = time;
    for (const CurveModifier& m : modifiers) {
        if (m.type == CurveModifierType::Stepped && m.frequency > 0.0f) {
            sampleTime = std::floor(sampleTime * m.frequency + 1e-9) / m.frequency;
        }
    }
    float value = EvaluateKeys(sampleTime);
    const double start = StartTime();
    for (const CurveModifier& m : modifiers) {
        switch (m.type) {
        case CurveModifierType::LegacySmoothing: ApplyLegacySmoothing(keys, m.amount, sampleTime, value); break;
        case CurveModifierType::Noise: value += m.amount * Noise1D(sampleTime * m.frequency, m.phase); break;
        case CurveModifierType::Oscillate:
            value += m.amount * static_cast<float>(std::sin(6.283185307179586 * m.frequency * sampleTime + m.phase));
            break;
        case CurveModifierType::Drift: value += m.amount * static_cast<float>(std::max(0.0, sampleTime - start)); break;
        case CurveModifierType::Spring: {
            // A damped spring chasing the keyed value from the first key, stepped at a fixed rate so it is the same
            // at any frame rate and when scrubbed.
            const double omega = 6.283185307179586 * std::max(0.01f, m.frequency);
            const double zeta = std::max(0.0f, m.damping);
            double x = EvaluateKeys(start), v = 0.0;
            for (double t = start; t < sampleTime; t += kSpringStep) {
                const double step = std::min(kSpringStep, sampleTime - t);
                const double target = EvaluateKeys(t + step);
                v += (omega * omega * (target - x) - 2.0 * zeta * omega * v) * step;
                x += v * step;
            }
            value = sampleTime <= start ? value : static_cast<float>(x);
            break;
        }
        case CurveModifierType::Stepped: break;
        }
    }
    return value;
}

void AnimationCurve::Normalize()
{
    std::stable_sort(keys.begin(), keys.end(), [](const CurveKey& a, const CurveKey& b) { return a.time < b.time; });
    const size_t n = keys.size();
    for (size_t k = 0; k < n; ++k) {
        CurveKey& key = keys[k];
        if (key.tangentMode != TangentMode::Auto && key.tangentMode != TangentMode::AutoClamped) continue;
        float slope = 0.0f;
        if (n > 1) {
            const CurveKey& prev = keys[k == 0 ? 0 : k - 1];
            const CurveKey& next = keys[k + 1 >= n ? n - 1 : k + 1];
            const double span = next.time - prev.time;
            const bool end = k == 0 || k + 1 == n;
            if (span > 0.0 && !(end && key.tangentMode == TangentMode::AutoClamped)) {
                slope = static_cast<float>((next.value - prev.value) / span);
            }
            if (key.tangentMode == TangentMode::AutoClamped && !end) {
                // Flat at a peak or trough, and never steep enough to overshoot a neighbour (Fritsch-Carlson).
                const double inDt = key.time - prev.time, outDt = next.time - key.time;
                const float inRate = inDt > 0.0 ? static_cast<float>((key.value - prev.value) / inDt) : 0.0f;
                const float outRate = outDt > 0.0 ? static_cast<float>((next.value - key.value) / outDt) : 0.0f;
                if (inRate * outRate <= 0.0f) {
                    slope = 0.0f;
                } else {
                    const float limit = 3.0f * std::min(std::fabs(inRate), std::fabs(outRate));
                    slope = std::clamp(slope, -limit, limit);
                }
            }
        }
        key.inSlope = key.outSlope = slope;
    }
}

size_t AnimationCurve::SetKey(double time, float value, CurveInterpolation interpolation)
{
    for (size_t i = 0; i < keys.size(); ++i) {
        if (std::fabs(keys[i].time - time) < kSameTime) {
            keys[i].value = value;
            Normalize();
            return i;
        }
    }
    CurveKey key;
    key.time = time;
    key.value = value;
    key.interpolation = interpolation;
    keys.push_back(key);
    Normalize();
    for (size_t i = 0; i < keys.size(); ++i) {
        if (keys[i].time == time) return i;
    }
    return keys.size() - 1;
}

void AnimationCurve::RemoveKey(size_t index)
{
    if (index >= keys.size()) return;
    keys.erase(keys.begin() + static_cast<std::ptrdiff_t>(index));
    Normalize();
}

} // namespace Hephaestus
