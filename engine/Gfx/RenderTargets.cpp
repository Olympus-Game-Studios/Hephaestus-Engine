#include "RenderTargets.h"

namespace Hephaestus {

RenderTargetRequests& RenderTargetRequests::Instance() {
    static RenderTargetRequests instance;
    return instance;
}

void RenderTargetRequests::Set(const std::string& imageId, const RenderTargetRequest& request) {
    std::lock_guard lock(m_Mutex);
    m_Requests[imageId] = request;
}

void RenderTargetRequests::Remove(const std::string& imageId) {
    std::lock_guard lock(m_Mutex);
    m_Requests.erase(imageId);
}

void RenderTargetRequests::Clear() {
    std::lock_guard lock(m_Mutex);
    m_Requests.clear();
}

std::map<std::string, RenderTargetRequest> RenderTargetRequests::Snapshot() const {
    std::lock_guard lock(m_Mutex);
    return m_Requests;
}

} // namespace Hephaestus
