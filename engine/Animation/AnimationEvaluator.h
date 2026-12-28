/**
 * @file AnimationEvaluator.h
 * @brief Values of animation tracks at a time, without a scene: property curves and rotation in Smooth or Spin
 *        mode. The sequence player applies these to entities; tools use them for previews and key edits.
 */

#pragma once

#include "AnimatableProperties.h"
#include "AnimationAsset.h"

#include <array>

namespace Hephaestus {

using EulerDegrees = std::array<float, 3>; ///< engine order: R = Rx * Ry * Rz

/// A Property track's value at `time`: each of the first `channels` curves that has keys sets its channel; the
/// rest of `out` is left as given (the property's current value).
void SampleTrack(const AnimationTrack& track, double time, int channels, AnimValue& out);

/// A Rotation track's Euler angles at `time`. Spin evaluates the three curves as keyed (multi-turn values spin);
/// Smooth turns between the key orientations on the shortest path (squad through several keys, no gimbal
/// flips), with the result unwound to sit nearest the keyed angles.
EulerDegrees SampleRotation(const AnimationTrack& track, double time);

/// The Euler angles for the same orientation as `value` that are nearest `reference`, axis by axis. Keys set
/// from a gizmo are unwound with this against the previous key so Smooth and Spin agree on them.
EulerDegrees NearestEquivalentEuler(const EulerDegrees& value, const EulerDegrees& reference);

/// Euler angles (engine order, degrees) that turn an object's +X to `forward` and its +Y as near `up` as possible,
/// nearest `reference`. Both are unit vectors in the object's parent space.
EulerDegrees EulerFromAxes(const float forward[3], const float up[3], const EulerDegrees& reference);

/// Blends from one orientation to another by `weight` on the shortest turn (for clip cross-fades), as Euler
/// angles near the straight blend of the two.
EulerDegrees BlendRotation(const EulerDegrees& from, const EulerDegrees& to, float weight);

} // namespace Hephaestus
