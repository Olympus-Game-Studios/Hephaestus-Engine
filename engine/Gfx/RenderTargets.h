#pragma once

#include "../Core/Math.h"

#include <cstdint>
#include <map>
#include <mutex>
#include <string>

namespace Hephaestus {

/// An off-screen image game code asks for: drawn each frame from a camera at `eye` looking at `target` (engine
/// units, +Y up), over a transparent background, with only the meshes sent to it (MeshRendererComponent::renderTarget).
/// The UI shows it as an image by its id.
struct RenderTargetRequest {
    uint32_t width = 256;
    uint32_t height = 256;
    Vec3 eye{0.0f, 0.0f, 1.0f};
    Vec3 target{0.0f, 0.0f, 0.0f};
    float fovDegrees = 30.0f;
    float nearPlane = 0.01f;
    float farPlane = 100.0f;
};

/// The render targets asked for, by UI image id. Every frame renderer draws them, so an editor's Play window and a
/// packaged game both show them.
class RenderTargetRequests {
public:
    static RenderTargetRequests& Instance();

    void Set(const std::string& imageId, const RenderTargetRequest& request);
    void Remove(const std::string& imageId);
    void Clear();
    std::map<std::string, RenderTargetRequest> Snapshot() const;

private:
    mutable std::mutex m_Mutex;
    std::map<std::string, RenderTargetRequest> m_Requests;
};

} // namespace Hephaestus
