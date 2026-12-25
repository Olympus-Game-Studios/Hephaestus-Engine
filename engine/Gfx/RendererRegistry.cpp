#include "../Render/Renderer.h"

#include "EngineFrameRenderer.h"
#include "GpuMeshLibrary.h"

namespace Hephaestus {

RenderSceneSyncOptions Renderer::SceneSyncOptions(bool editorData) const
{
    return {editorData, &Meshes(), Materials()};
}

const std::vector<RendererRegistration>& RegisteredRenderers()
{
    static const std::vector<RendererRegistration> registrations{
        {&StandardRendererProfile, []() -> std::unique_ptr<Renderer> { return std::make_unique<EngineFrameRenderer>(); }},
    };
    return registrations;
}

std::unique_ptr<Renderer> CreateRenderer(std::string_view id)
{
    const std::vector<RendererRegistration>& registrations = RegisteredRenderers();
    if (id.empty()) {
        return registrations.front().create();
    }
    for (const RendererRegistration& registration : registrations) {
        if (registration.profile().id == id) {
            return registration.create();
        }
    }
    return nullptr;
}

} // namespace Hephaestus
