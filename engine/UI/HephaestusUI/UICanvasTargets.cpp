#include "UICanvasTargets.h"

namespace Hephaestus::HephaestusUI {

UICanvasTargets& UICanvasTargets::Instance() {
    static UICanvasTargets instance;
    return instance;
}

void UICanvasTargets::Publish(const std::string& imageId, uint32_t width, uint32_t height,
                              std::vector<UIDrawCommand> commands) {
    std::lock_guard lock(m_Mutex);
    Content& content = m_Targets[imageId];
    content.commands = std::move(commands);
    content.width = width;
    content.height = height;
    content.version = m_NextVersion++;
}

void UICanvasTargets::Remove(const std::string& imageId) {
    std::lock_guard lock(m_Mutex);
    m_Targets.erase(imageId);
}

bool UICanvasTargets::Empty() const {
    std::lock_guard lock(m_Mutex);
    return m_Targets.empty();
}

std::vector<std::string> UICanvasTargets::Ids() const {
    std::lock_guard lock(m_Mutex);
    std::vector<std::string> ids;
    ids.reserve(m_Targets.size());
    for (const auto& [id, content] : m_Targets) ids.push_back(id);
    return ids;
}

bool UICanvasTargets::CopyIfNewer(const std::string& imageId, uint64_t knownVersion, Content& out) const {
    std::lock_guard lock(m_Mutex);
    const auto found = m_Targets.find(imageId);
    if (found == m_Targets.end() || found->second.version == knownVersion) return false;
    out = found->second;
    return true;
}

} // namespace Hephaestus::HephaestusUI
