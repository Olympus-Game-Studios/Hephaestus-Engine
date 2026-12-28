#pragma once

#include "../Core/Math.h"

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace Hephaestus {

/// The camera a view's frame was drawn with, compared with its next frame's: everything kept from one frame to the next
/// (temporal history, last frame's reflections, camera motion) only holds while the view moves continuously.
struct ViewKey {
    uint64_t scene = 0, generation = 0; ///< RenderScene::SceneIdentity, Generation
    uint32_t camera = UINT32_MAX;       ///< the active camera's entity; UINT32_MAX without one
    Vec3 position{};
    Vec3 forward{};
    float focalScale = 1.0f;            ///< the projection's vertical scale
    bool perspective = true;
};

/// A cut: another scene, a jump, a turn or a zoom no player makes in one frame, or a change to a camera that is not
/// where the last one was (a sequence blending to its first camera is).
inline bool IsCameraCut(const ViewKey& last, const ViewKey& now)
{
    if (last.scene != now.scene || last.generation != now.generation || last.perspective != now.perspective) return true;
    const bool otherCamera = last.camera != now.camera;
    const Vec3 moved = vsub(now.position, last.position);
    const float reach = otherCamera ? 0.5f : 5.0f;            // metres
    const float turn = otherCamera ? 0.984808f : 0.5f;        // cosine: 10 or 60 degrees
    const float zoom = now.focalScale / std::max(last.focalScale, 1e-6f);
    return vdot(moved, moved) > reach * reach || vdot(last.forward, now.forward) < turn || zoom > 1.5f || zoom < 1.0f / 1.5f;
}

/// Where in the pixel frame n is sampled, from its centre: Halton (2, 3) over phases positions.
inline Vec2 FrameJitter(uint64_t n, uint32_t phases)
{
    const auto halton = [](uint32_t i, uint32_t base) {
        float f = 1.0f, r = 0.0f;
        for (; i > 0; i /= base) {
            f /= static_cast<float>(base);
            r += f * static_cast<float>(i % base);
        }
        return r;
    };
    const uint32_t i = static_cast<uint32_t>(n % std::max(phases, 1u)) + 1u;
    return Vec2(halton(i, 2) - 0.5f, halton(i, 3) - 0.5f);
}

/// Dynamic resolution's next scale: down quickly over the budget, up slowly once well under it, still in between, so it
/// settles instead of pumping.
inline float NextRenderScale(float scale, float gpuMs, float targetFps, float lowest, float highest)
{
    const float budget = 1000.0f / std::max(targetFps, 1.0f) * 0.9f;
    if (gpuMs > budget) scale -= 0.04f;
    else if (gpuMs < budget * 0.75f) scale += 0.02f;
    return std::clamp(scale, std::min(lowest, highest), highest);
}

} // namespace Hephaestus
