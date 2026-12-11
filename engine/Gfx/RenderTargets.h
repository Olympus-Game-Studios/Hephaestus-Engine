#pragma once

#include "../Core/Math.h"

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace Hephaestus {

/// An off-screen image game code asks for: drawn each frame from a camera at `eye` looking at `target` (engine
/// units, +Y up), over a transparent background, with only the meshes sent to it (MeshRendererComponent::renderTarget).
/// The UI shows it as an image by its id, and a material texture path equal to the id samples it.
/// A `ui` target is drawn by the UI overlay instead (a UI screen drawn off-screen, UICanvasTargets), only when its
/// content changes; it keeps its last picture in between.
struct RenderTargetRequest {
    uint32_t width = 256;
    uint32_t height = 256;
    Vec3 eye{0.0f, 0.0f, 1.0f};
    Vec3 target{0.0f, 0.0f, 0.0f};
    float fovDegrees = 30.0f;
    float nearPlane = 0.01f;
    float farPlane = 100.0f;
    bool ui = false;
};

/// A render target's pixels read back from the GPU: RGBA8, rows top to bottom, straight (not premultiplied) alpha,
/// colours sRGB encoded as the UI and materials see them.
struct RenderTargetPixels {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> rgba;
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

    /// Asks for a target's pixels as they are after the next frame draws it: written as a PNG at `pngPath` (keeping
    /// transparency; its folder is made), or with an empty path kept for TakePixels. Asking again before it is read
    /// back changes nothing. Returns false for an id with no target.
    bool RequestReadback(const std::string& imageId, const std::string& pngPath);
    /// The readbacks asked for (id and PNG path), taken off the list; the frame renderer services them.
    std::vector<std::pair<std::string, std::string>> TakeReadbackRequests();
    /// Called by the frame renderer with pixels read back for an empty-path request.
    void StorePixels(const std::string& imageId, RenderTargetPixels pixels);
    /// Pixels read back for `imageId`, handed over once; false until they are back.
    bool TakePixels(const std::string& imageId, RenderTargetPixels& out);

private:
    mutable std::mutex m_Mutex;
    std::map<std::string, RenderTargetRequest> m_Requests;
    std::map<std::string, std::string> m_Readbacks; // id -> PNG path (empty: keep the pixels)
    std::map<std::string, RenderTargetPixels> m_Pixels;
};

} // namespace Hephaestus
