/**
 * @file LegacyTimeline.h
 * @brief Converts a Timeline component's tracks (scenes saved before animation assets) into an AnimationAsset
 *        that plays the same: transform keys become position, Spin rotation and scale curves, smoothing becomes the
 *        LegacySmoothing curve modifier, and clip, event and effect keys keep their fields.
 */

#pragma once

#include "AnimationAsset.h"

namespace Hephaestus {

struct TimelineComponent;

/// A sequence whose slots are the tracks' targets (an empty target is the timeline's own entity, a `self` slot),
/// followed by the timeline's own `sequence` and then the asset file `animationPath` names (bound with the
/// timeline's `bindingOverrides`).
AnimationAsset ConvertLegacyTimeline(const TimelineComponent& timeline);

} // namespace Hephaestus
