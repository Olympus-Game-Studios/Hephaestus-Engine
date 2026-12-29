// A UI screen drawn off-screen into a render target on the GPU, then read back: a rectangle and a filled path land
// at their pixels, the background stays transparent, an on-demand target redraws only when asked, and the PNG
// readback writes a file. Needs a Vulkan device and a (hidden) window; skipped (77) without one.
#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include "Gfx/BuiltinMeshes.h"
#include "Gfx/GpuMeshLibrary.h"
#include "Gfx/RenderTargets.h"
#include "Gfx/VulkanDevice.h"
#include "Gfx/VulkanSwapchain.h"
#include "Render/Renderer.h"
#include "Scene/Components.h"
#include "Scene/Entity.h"
#include "Scene/Scene.h"
#include "Scene/SceneSync.h"
#include "UI/HephaestusUI/Rendering/HUIOverlay.h"
#include "UI/HephaestusUI/UICanvas.h"
#include "UI/HephaestusUI/UIContext.h"
#include "UI/HephaestusUI/UIPanel.h"
#include "UI/HephaestusUI/UIPath.h"
#include "UI/HephaestusUI/UIScreen.h"

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;
namespace HUI = Hephaestus::HephaestusUI;

namespace {

constexpr int kSkip = 77;
constexpr uint32_t kTargetWidth = 128;
constexpr uint32_t kTargetHeight = 64;
const char* const kTargetId = "test:ui-target";

int g_failures = 0;

void Check(bool condition, const std::string& what)
{
    std::cout << (condition ? "[PASS] " : "[FAIL] ") << what << '\n';
    if (!condition) ++g_failures;
}

struct Pixel {
    int r, g, b, a;
};

Pixel At(const Hephaestus::RenderTargetPixels& pixels, uint32_t x, uint32_t y)
{
    const size_t i = (static_cast<size_t>(y) * pixels.width + x) * 4;
    return {pixels.rgba[i], pixels.rgba[i + 1], pixels.rgba[i + 2], pixels.rgba[i + 3]};
}

bool Near(Pixel p, Pixel want, int tolerance = 2)
{
    return std::abs(p.r - want.r) <= tolerance && std::abs(p.g - want.g) <= tolerance &&
           std::abs(p.b - want.b) <= tolerance && std::abs(p.a - want.a) <= tolerance;
}

std::string Describe(Pixel p)
{
    return "(" + std::to_string(p.r) + ", " + std::to_string(p.g) + ", " + std::to_string(p.b) + ", " +
           std::to_string(p.a) + ")";
}


Hephaestus::RenderCamera g_camera; // at +Z looking down -Z (yaw -90)

bool RenderFrames(Hephaestus::Renderer& renderer, Scene& scene, int count)
{
    const Hephaestus::RenderCamera& camera = g_camera;
    Hephaestus::FrameRenderConfig config;
    config.isPlaying = true;
    static Hephaestus::SceneSync records;
    for (int i = 0; i < count; ++i) {
        glfwPollEvents();
        records.Synchronize(scene, renderer.SceneSyncOptions(false));
        if (!renderer.RenderFrame(&records, camera, config, 1.0f / 60.0f)) return false;
    }
    return true;
}

// Renders frames until the target's pixels are read back (or gives up after a few frames).
bool ReadPixels(Hephaestus::Renderer& renderer, Scene& scene, Hephaestus::RenderTargetPixels& out)
{
    auto& targets = Hephaestus::RenderTargetRequests::Instance();
    if (!targets.RequestReadback(kTargetId, "")) return false;
    for (int frame = 0; frame < 8; ++frame) {
        RenderFrames(renderer, scene, 1);
        if (targets.TakePixels(kTargetId, out)) return true;
    }
    return false;
}

void RunChecks(Hephaestus::Renderer& renderer, const fs::path& outDir)
{
    Scene scene;
    HUI::UIContext context;
    context.SetViewportSize({256.0f, 256.0f});

    HUI::UIScreen screen("RenderTargetScreen");
    Check(!screen.SetRenderTarget(kTargetId, 0, 64, false), "a zero-sized target is refused");
    Check(screen.SetRenderTarget(kTargetId, kTargetWidth, kTargetHeight, false), "the screen draws into a target");

    auto panel = std::make_unique<HUI::UIPanel>();
    HUI::UIStyle style;
    style.backgroundColor = {1.0f, 0.0f, 0.0f, 1.0f};
    panel->SetOwnedStyle(style);
    panel->SetPosition({8.0f, 8.0f});
    panel->SetSize({40.0f, 40.0f});
    HUI::UIPanel* rect = static_cast<HUI::UIPanel*>(screen.GetRootCanvas()->AddChild(std::move(panel)));

    // An L: a 16-wide leg down the left and a 16-tall bar along the top, with the notch at the bottom right empty.
    auto path = std::make_unique<HUI::UIPath>();
    path->SetPosition({64.0f, 8.0f});
    path->SetSize({48.0f, 48.0f});
    path->SetFillColor({0.0f, 1.0f, 0.0f, 1.0f});
    path->SetContours({{{0, 0}, {48, 0}, {48, 16}, {16, 16}, {16, 48}, {0, 48}}});
    screen.GetRootCanvas()->AddChild(std::move(path));

    screen.Update(context, {});
    Hephaestus::RenderTargetPixels pixels;
    const bool read = RenderFrames(renderer, scene, 2) && ReadPixels(renderer, scene, pixels);
    Check(read, "the target's pixels come back");
    if (!read) return;
    Check(pixels.width == kTargetWidth && pixels.height == kTargetHeight &&
              pixels.rgba.size() == static_cast<size_t>(kTargetWidth) * kTargetHeight * 4,
          "the pixels have the target's size");
    const Pixel inRect = At(pixels, 28, 28);
    Check(Near(inRect, {255, 0, 0, 255}), "inside the rectangle is red " + Describe(inRect));
    const Pixel inLeg = At(pixels, 64 + 8, 8 + 40);
    Check(Near(inLeg, {0, 255, 0, 255}), "inside the path's leg is green " + Describe(inLeg));
    const Pixel inBar = At(pixels, 64 + 40, 8 + 8);
    Check(Near(inBar, {0, 255, 0, 255}), "inside the path's bar is green " + Describe(inBar));
    const Pixel inNotch = At(pixels, 64 + 36, 8 + 36);
    Check(inNotch.a == 0, "the path's notch is transparent " + Describe(inNotch));
    const Pixel background = At(pixels, 2, 60);
    Check(background.a == 0, "the background is transparent " + Describe(background));
    // The leg's right edge lies on a pixel boundary: the antialiasing fringe leaves it crisp.
    const Pixel inside = At(pixels, 64 + 15, 8 + 30);
    const Pixel outside = At(pixels, 64 + 16, 8 + 30);
    Check(inside.a == 255 && outside.a == 0,
          "an edge on a pixel boundary stays crisp " + Describe(inside) + " " + Describe(outside));

    // On demand: a change shows only once the target is asked to draw again.
    HUI::UIStyle blue;
    blue.backgroundColor = {0.0f, 0.0f, 1.0f, 1.0f};
    rect->SetOwnedStyle(blue);
    screen.Update(context, {});
    bool ok = RenderFrames(renderer, scene, 2) && ReadPixels(renderer, scene, pixels);
    Check(ok && Near(At(pixels, 28, 28), {255, 0, 0, 255}),
          "an on-demand target keeps its picture until asked " + Describe(At(pixels, 28, 28)));
    screen.SetRenderTarget(kTargetId, kTargetWidth, kTargetHeight, false);
    screen.Update(context, {});
    ok = RenderFrames(renderer, scene, 2) && ReadPixels(renderer, scene, pixels);
    Check(ok && Near(At(pixels, 28, 28), {0, 0, 255, 255}), "asking again redraws it " + Describe(At(pixels, 28, 28)));

    // Every frame: changes show without asking.
    screen.SetRenderTarget(kTargetId, kTargetWidth, kTargetHeight, true);
    rect->SetOwnedStyle(style);
    screen.Update(context, {});
    ok = RenderFrames(renderer, scene, 2) && ReadPixels(renderer, scene, pixels);
    Check(ok && Near(At(pixels, 28, 28), {255, 0, 0, 255}),
          "an every-frame target follows its screen " + Describe(At(pixels, 28, 28)));

    // A material whose emissive texture path is the target's id glows with its picture. The rectangle now fills the
    // target behind the path, so the middle of a cube face (the texture's middle) is on the path's green leg.
    rect->SetPosition({0.0f, 0.0f});
    rect->SetSize({static_cast<float>(kTargetWidth), static_cast<float>(kTargetHeight)});
    screen.Update(context, {});
    Entity cube = scene.CreateEntity("Screen cube");
    const size_t mesh = renderer.Meshes().GetMeshHandle("builtin://cube");
    auto& meshRenderer = cube.AddComponent<MeshRendererComponent>();
    meshRenderer.SetMesh(mesh, renderer.Meshes().GetMesh(mesh)->bounds, "builtin://cube");
    auto& material = cube.AddComponent<MaterialComponent>();
    material.albedo = Vec3(0.0f, 0.0f, 0.0f);
    material.emissive = Vec3(1.0f, 1.0f, 1.0f);
    material.emissiveStrength = 2.0f;
    material.emissiveTexturePath = kTargetId;
    material.useEmissiveTexture = true;
    g_camera.positionZ = 2.0f;
    g_camera.yawDeg = -90.0f;
    g_camera.pitchDeg = 0.0f;
    RenderFrames(renderer, scene, 4);
    std::string error;
    Hephaestus::RendererFrameCapture frame;
    bool captured = renderer.RequestFrameCapture(error);
    for (int i = 0; i < 8 && captured; ++i) {
        RenderFrames(renderer, scene, 1);
        if (renderer.PollFrameCapture(frame, error)) break;
    }
    captured = captured && error.empty() && !frame.rgba.empty();
    Check(captured, "the view is captured " + error);
    if (captured) {
        // Right of the exact middle, which filtering blends with the red left of the leg.
        const size_t i = (static_cast<size_t>(frame.height / 2) * frame.width + frame.width / 2 + 6) * 4;
        const Pixel centre{frame.rgba[i], frame.rgba[i + 1], frame.rgba[i + 2], frame.rgba[i + 3]};
        Check(centre.g > 100 && centre.g > 3 * centre.r && centre.g > 3 * centre.b,
              "the cube's face glows with the target's picture (the path's green) " + Describe(centre));
    }
    scene.DestroyEntity(cube);

    const fs::path png = outDir / "ui_render_target.png";
    std::error_code ec;
    fs::remove(png, ec);
    Check(Hephaestus::RenderTargetRequests::Instance().RequestReadback(kTargetId, png.string()),
          "a PNG readback is accepted");
    RenderFrames(renderer, scene, 4);
    Check(fs::exists(png) && fs::file_size(png, ec) > 0, "the PNG is written: " + png.string());

    Check(!Hephaestus::RenderTargetRequests::Instance().RequestReadback("test:no-such-target", ""),
          "a readback of no target is refused");
    screen.SetRenderTarget("", 0, 0, false);
    Check(Hephaestus::RenderTargetRequests::Instance().Snapshot().count(kTargetId) == 0,
          "putting the screen back removes its target");
}

} // namespace

int main()
{
    if (!glfwInit()) {
        std::cout << "UIRenderTargetTests skipped: no window system\n";
        return kSkip;
    }
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_FALSE);
    GLFWwindow* window = glfwCreateWindow(256, 256, "UIRenderTargetTests", nullptr, nullptr);
    uint32_t extensionCount = 0;
    const char** extensions = glfwGetRequiredInstanceExtensions(&extensionCount);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo instanceInfo{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    instanceInfo.pApplicationInfo = &app;
    instanceInfo.enabledExtensionCount = extensionCount;
    instanceInfo.ppEnabledExtensionNames = extensions;
    VkInstance instance = VK_NULL_HANDLE;
    if (!window || !extensions || vkCreateInstance(&instanceInfo, nullptr, &instance) != VK_SUCCESS) {
        std::cout << "UIRenderTargetTests skipped: no Vulkan instance\n";
        glfwTerminate();
        return kSkip;
    }
    const fs::path outDir = fs::temp_directory_path() / "hephaestus_ui_render_target";
    bool skipped = false;
    {
        VulkanDevice device;
        VulkanSwapchain swap;
        try {
            device.Init(window, instance);
            swap.Init(device.physicalDevice, device.device, device.surface, window, device.allocator, true);
        } catch (const std::exception& e) {
            std::cout << "UIRenderTargetTests skipped: " << e.what() << '\n';
            skipped = true;
        }
        if (!skipped) {
            for (const Hephaestus::RendererRegistration& registered : Hephaestus::RegisteredRenderers()) {
                std::cout << registered.profile().name << ":\n";
                const std::unique_ptr<Hephaestus::Renderer> renderer = registered.create();
                if (!renderer->Init({&device, &swap, false})) {
                    Check(false, "the renderer starts");
                    continue;
                }
                Hephaestus::AddBuiltinMeshes(renderer->Meshes());
                HUI::AttachHUIOverlay(*renderer);
                RunChecks(*renderer, outDir);
                vkDeviceWaitIdle(device.device);
                renderer->Shutdown();
            }
            swap.Cleanup();
            device.Cleanup();
        }
    }
    vkDestroyInstance(instance, nullptr);
    glfwDestroyWindow(window);
    glfwTerminate();
    if (skipped) return kSkip;
    std::cout << (g_failures ? "UIRenderTargetTests: FAILED (" + std::to_string(g_failures) + ")\n"
                             : std::string("UIRenderTargetTests: ALL PASSED\n"));
    return g_failures ? 1 : 0;
}
