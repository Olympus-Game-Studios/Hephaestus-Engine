/**
 * @file AnimationCurve.h
 * @brief One animated float over time: keys, interpolation, tangents and extrapolation. Every animated value
 *        (transforms, camera, light, material and UI properties, layer weights) is one or more of these.
 */

#pragma once

#include <vector>

namespace Hephaestus {

/// How a key moves on to the next key.
enum class CurveInterpolation { Constant, Linear, Cubic };

/// How a key's slopes are set. Auto and AutoClamped are recomputed from the neighbouring keys whenever keys change;
/// User keeps in and out equal as set; Broken lets them differ.
enum class TangentMode { Auto, AutoClamped, User, Broken };

/// What the curve does before its first key and after its last.
enum class Extrapolation { Constant, Linear, Cycle, CycleWithOffset, PingPong };

/// A change applied on top of the keyed value, in list order, live (keys stay as keyed; Bake turns the result
/// into keys):
/// - LegacySmoothing reproduces the old Timeline's track smoothing (amount 0-100): toward a Catmull-Rom curve
///   through every key up to 50, then toward the straight line from the first key to the last.
/// - Noise adds smooth random motion of up to `amount`, `frequency` wiggles a second, `phase` picking the pattern
///   (camera shake, flicker, drift in water).
/// - Oscillate adds amount * sin(2 pi (frequency t) + phase): bobbing, swaying, pulsing.
/// - Drift adds `amount` per second since the first key.
/// - Stepped holds the value for 1/frequency seconds at a time (animation on twos, a stop-motion look).
/// - Spring follows the keyed value like a mass on a spring of `frequency` Hz and `damping` (1 settles without
///   overshoot, lower wobbles), so moves overshoot and settle.
enum class CurveModifierType { LegacySmoothing, Noise, Oscillate, Drift, Stepped, Spring };

struct CurveModifier {
    CurveModifierType type = CurveModifierType::LegacySmoothing;
    float amount = 0.0f;
    float frequency = 1.0f;
    float phase = 0.0f;
    float damping = 0.5f;
};

const char* CurveModifierName(CurveModifierType type);
bool ParseCurveModifier(const char* name, CurveModifierType& out);

struct CurveKey {
    double time = 0.0; ///< seconds
    float value = 0.0f;
    CurveInterpolation interpolation = CurveInterpolation::Cubic;
    TangentMode tangentMode = TangentMode::AutoClamped;
    float inSlope = 0.0f;  ///< value per second arriving at the key
    float outSlope = 0.0f; ///< value per second leaving the key
    /// Handle lengths as a fraction of the neighbouring segment's duration; only used when `weighted`.
    float inWeight = 1.0f / 3.0f;
    float outWeight = 1.0f / 3.0f;
    bool weighted = false;
};

struct AnimationCurve {
    std::vector<CurveKey> keys; ///< sorted by time, no two at the same time
    Extrapolation pre = Extrapolation::Constant;
    Extrapolation post = Extrapolation::Constant;
    std::vector<CurveModifier> modifiers;

    bool Empty() const { return keys.empty(); }
    double StartTime() const { return keys.empty() ? 0.0 : keys.front().time; }
    double EndTime() const { return keys.empty() ? 0.0 : keys.back().time; }

    /// The value at `time` (0 when there are no keys).
    float Evaluate(double time) const;
    /// The keyed value at `time`, before modifiers.
    float EvaluateKeys(double time) const;
    /// What the modifiers add at `time`: Evaluate minus EvaluateKeys.
    float ModifierOffset(double time) const { return Evaluate(time) - EvaluateKeys(time); }
    bool HasLiveModifiers() const;

    /// Adds a key, or replaces the value of the key already at `time` (within half a millisecond), keeping the
    /// existing key's interpolation and tangents; recomputes automatic tangents. Returns the key's index.
    size_t SetKey(double time, float value, CurveInterpolation interpolation = CurveInterpolation::Cubic);
    /// Removes the key at `index` and recomputes automatic tangents.
    void RemoveKey(size_t index);
    /// Sorts keys by time and recomputes the slopes of Auto and AutoClamped keys.
    void Normalize();
};

} // namespace Hephaestus
