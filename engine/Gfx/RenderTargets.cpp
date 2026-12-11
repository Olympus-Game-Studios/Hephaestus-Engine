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
    m_Readbacks.erase(imageId);
    m_Pixels.erase(imageId);
}

void RenderTargetRequests::Clear() {
    std::lock_guard lock(m_Mutex);
    m_Requests.clear();
    m_Readbacks.clear();
    m_Pixels.clear();
}

std::map<std::string, RenderTargetRequest> RenderTargetRequests::Snapshot() const {
    std::lock_guard lock(m_Mutex);
    return m_Requests;
}

bool RenderTargetRequests::RequestReadback(const std::string& imageId, const std::string& pngPath) {
    std::lock_guard lock(m_Mutex);
    if (!m_Requests.count(imageId)) return false;
    m_Readbacks.emplace(imageId, pngPath);
    return true;
}

std::vector<std::pair<std::string, std::string>> RenderTargetRequests::TakeReadbackRequests() {
    std::lock_guard lock(m_Mutex);
    std::vector<std::pair<std::string, std::string>> out(m_Readbacks.begin(), m_Readbacks.end());
    m_Readbacks.clear();
    return out;
}

void RenderTargetRequests::StorePixels(const std::string& imageId, RenderTargetPixels pixels) {
    std::lock_guard lock(m_Mutex);
    if (m_Requests.count(imageId)) m_Pixels[imageId] = std::move(pixels);
}

bool RenderTargetRequests::TakePixels(const std::string& imageId, RenderTargetPixels& out) {
    std::lock_guard lock(m_Mutex);
    const auto found = m_Pixels.find(imageId);
    if (found == m_Pixels.end()) return false;
    out = std::move(found->second);
    m_Pixels.erase(found);
    return true;
}

} // namespace Hephaestus
