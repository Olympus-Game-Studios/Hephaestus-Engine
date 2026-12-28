#include "../Render/Renderer.h"

#include "EngineFrameRenderer.h"
#include "GpuMeshLibrary.h"
#include "VulkanDevice.h"
#include "VulkanSwapchain.h"

namespace Hephaestus {

RenderSceneSyncOptions Renderer::SceneSyncOptions(bool editorData) const
{
    return {editorData, &Meshes(), Materials()};
}

std::vector<std::string> ApplyGraphicsChoice(const GraphicsSession& session, Renderer& renderer,
                                             std::vector<std::string>& messages)
{
    const GraphicsRequest& request = session.request;
    RendererQualitySettings wanted =
        ResolveQuality(request.config, renderer.Profile(), session.profile, request.user, messages);
    ApplyQualityOverrides(wanted, request.settingOverrides, messages);
    renderer.SetQuality(wanted);
    std::vector<std::string> restart = QualityChangesNeedingRestart(renderer.GetQuality(), wanted);
    const GraphicsSelection next = ResolveGraphics(request);
    if (next.renderer && next.renderer->id != renderer.Profile().id) restart.push_back("renderer");
    if (std::string error; !session.userPath.empty() && !SaveUserGraphicsSettings(session.userPath, request.user, error)) {
        messages.push_back(error);
    }
    return restart;
}

namespace {
/// Standard Performance's scene colour: half the memory and bandwidth of the default. It holds no negative values or
/// alpha, and neither is read (the tone map clamps, blending uses the source's alpha).
void PreparePerformanceTarget(const VulkanDevice& device, VulkanSwapchain& target)
{
    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(device.physicalDevice, VK_FORMAT_B10G11R11_UFLOAT_PACK32, &properties);
    constexpr VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT |
                                            VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if ((properties.optimalTilingFeatures & needed) == needed) target.hdrFormat = VK_FORMAT_B10G11R11_UFLOAT_PACK32;
}

const RendererRegistration* FindRegistration(std::string_view id)
{
    const std::vector<RendererRegistration>& registrations = RegisteredRenderers();
    if (id.empty()) return &registrations.front();
    const RendererProfile* profile = FindRendererProfile(std::string(id)); // resolves aliases
    for (const RendererRegistration& registration : registrations) {
        if (profile == &registration.profile()) return &registration;
    }
    return nullptr;
}
} // namespace

const std::vector<RendererRegistration>& RegisteredRenderers()
{
    static const std::vector<RendererRegistration> registrations{
        {&StandardRendererProfile,
         []() -> std::unique_ptr<Renderer> { return std::make_unique<EngineFrameRenderer>(StandardFidelityFeatures()); },
         nullptr},
        {&StandardPerformanceRendererProfile,
         []() -> std::unique_ptr<Renderer> { return std::make_unique<EngineFrameRenderer>(StandardPerformanceFeatures()); },
         &PreparePerformanceTarget},
    };
    return registrations;
}

std::unique_ptr<Renderer> CreateRenderer(std::string_view id)
{
    const RendererRegistration* registration = FindRegistration(id);
    return registration ? registration->create() : nullptr;
}

void PrepareRendererTarget(std::string_view id, const VulkanDevice& device, VulkanSwapchain& target)
{
    target.hdrFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
    const RendererRegistration* registration = FindRegistration(id);
    if (registration && registration->prepareTarget) registration->prepareTarget(device, target);
}

DeviceProfile DescribeDevice(const VulkanDevice& device)
{
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(device.physicalDevice, &properties);
    // VulkanDevice creates no device without anisotropy and dynamic indexing.
    DeviceProfile profile{properties.deviceName, uint32_t(DeviceCapability::SamplerAnisotropy) |
                                                     uint32_t(DeviceCapability::SampledImageArrayDynamicIndexing)};
    if (device.SupportsRayQuery()) profile.capabilities |= uint32_t(DeviceCapability::RayQuery);
    return profile;
}

} // namespace Hephaestus
