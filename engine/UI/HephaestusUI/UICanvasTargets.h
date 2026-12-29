#pragma once

#include "UIRenderer.h"

#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace Hephaestus::HephaestusUI {

/**
 * UI drawn off-screen into render targets instead of onto the screen (a UIScreen with a render target). The UI
 * system publishes a target's draw commands, in the target's pixels, whenever its picture should change; the Vulkan
 * backend draws each new version into the matching render target (RenderTargetRequests, ui = true) and leaves it
 * alone otherwise.
 *
 * One process-wide store, as for UIDynamicImages: the producer (the script host's UI) and the frame renderer's
 * backend do not share an owner. Access is locked.
 */
class UICanvasTargets {
public:
    struct Content {
        std::vector<UIDrawCommand> commands;
        uint32_t width = 0;
        uint32_t height = 0;
        uint64_t version = 0; // bumped by every Publish
    };

    static UICanvasTargets& Instance();

    /** Replaces the picture of `imageId`: drawn the next frame. */
    void Publish(const std::string& imageId, uint32_t width, uint32_t height, std::vector<UIDrawCommand> commands);
    void Remove(const std::string& imageId);
    [[nodiscard]] bool Empty() const;
    [[nodiscard]] std::vector<std::string> Ids() const;
    /** Copies the content out when its version differs from `knownVersion`; false when unchanged or missing. */
    bool CopyIfNewer(const std::string& imageId, uint64_t knownVersion, Content& out) const;

private:
    mutable std::mutex m_Mutex;
    std::unordered_map<std::string, Content> m_Targets;
    uint64_t m_NextVersion = 1;
};

} // namespace Hephaestus::HephaestusUI
