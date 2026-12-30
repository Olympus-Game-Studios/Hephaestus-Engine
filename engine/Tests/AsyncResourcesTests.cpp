// Asynchronous resources on a real device: meshes and textures load on workers and are uploaded in frames; asking
// twice loads once; a mesh dropped while loading is not uploaded; scenes read ahead are activated without reading
// them again, repeatedly; and shutting down with work in flight neither hangs nor crashes. Every renderer this build
// provides, in a hidden window.

#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include "Core/BackgroundJobs.h"
#include "Gfx/GpuMeshLibrary.h"
#include "Gfx/VulkanDevice.h"
#include "Gfx/VulkanSwapchain.h"
#include "Render/Renderer.h"
#include "Scene/Components.h"
#include "Scene/Entity.h"
#include "Scene/Scene.h"
#include "Scene/SceneSync.h"
#include "Scene/ScenePreparation.h"
#include "Scene/SceneSerializer.h"

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../extern/glfw/deps/stb_image_write.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

bool Check(bool condition, const std::string& message)
{
    std::cout << (condition ? "[PASS] " : "[FAIL] ") << message << '\n';
    return condition;
}

void WriteCube(const fs::path& file)
{
    std::ofstream out(file);
    out << "v -1 -1 -1\nv 1 -1 -1\nv 1 1 -1\nv -1 1 -1\nv -1 -1 1\nv 1 -1 1\nv 1 1 1\nv -1 1 1\nvt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\n"
           "f 1/1 2/2 3/3 4/4\nf 5/1 8/4 7/3 6/2\nf 1/1 5/2 6/3 2/4\nf 2/1 6/2 7/3 3/4\nf 3/1 7/2 8/3 4/4\nf 5/1 1/2 4/3 8/4\n";
}

// Renders until `done` holds (or ten seconds pass).
bool RenderUntil(Hephaestus::Renderer& renderer, Hephaestus::SceneSync& records, Scene& scene, const std::function<bool()>& done)
{
    Hephaestus::FrameRenderConfig config;
    config.isPlaying = true;
    const auto frame = [&] {
        records.Synchronize(scene, renderer.SceneSyncOptions(false));
        renderer.RenderFrame(&records, Hephaestus::RenderCamera{}, config, 1.0f / 60.0f);
    };
    const auto start = std::chrono::steady_clock::now();
    while (!done()) {
        glfwPollEvents();
        frame();
        if (std::chrono::steady_clock::now() - start > std::chrono::seconds(10)) return false;
    }
    frame();
    return true;
}

} // namespace

int main()
{
    if (!glfwInit()) {
        std::cout << "AsyncResourcesTests skipped: no window system\n";
        return 0;
    }
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE); // never shown, never takes focus
    GLFWwindow* window = glfwCreateWindow(256, 256, "AsyncResourcesTests", nullptr, nullptr);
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
        std::cout << "AsyncResourcesTests skipped: no Vulkan instance\n";
        glfwTerminate();
        return 0;
    }

    bool ok = true;
    const fs::path dir = fs::temp_directory_path() / "hephaestus_async_resources_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    const fs::path cube = dir / "cube.obj";
    WriteCube(cube);
    const fs::path texture = dir / "checker.png";
    std::vector<unsigned char> pixels(64 * 64 * 4);
    for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = static_cast<unsigned char>((i / 4 + i / 256) % 2 ? 255 : 30);
    stbi_write_png(texture.string().c_str(), 64, 64, 4, pixels.data(), 64 * 4);
    for (const Hephaestus::RendererRegistration& registration : Hephaestus::RegisteredRenderers()) {
        std::cout << "--- " << registration.profile().name << '\n';
        VulkanDevice device;
        VulkanSwapchain swap;
        try {
            device.Init(window, instance);
            Hephaestus::PrepareRendererTarget(registration.profile().id, device, swap);
            swap.Init(device.physicalDevice, device.device, device.surface, window, device.allocator, true);
        } catch (const std::exception& e) {
            std::cout << "AsyncResourcesTests skipped: " << e.what() << '\n';
            vkDestroyInstance(instance, nullptr);
            glfwDestroyWindow(window);
            glfwTerminate();
            return 0;
        }
        const std::unique_ptr<Hephaestus::Renderer> created = registration.create();
        Hephaestus::Renderer& renderer = *created;
        ok &= Check(renderer.Init({&device, &swap, false, false, {}}), "the renderer starts");
        renderer.SetProjectRoot(dir.string()); // a saved scene names its texture relative to it
        renderer.SetAsyncResources(true);

        Scene scene;
        Hephaestus::SceneSync records;
        const auto request = [&] {
            records.Synchronize(scene, renderer.SceneSyncOptions(false));
            renderer.PrepareScene(records);
        };
        auto addCube = [&](Scene& into, const std::string& key) {
            Entity e = into.CreateEntity("Cube");
            auto& mesh = e.AddComponent<MeshRendererComponent>();
            mesh.meshAssetPath = key;
            mesh.meshHandle = renderer.Meshes().RequestStaticMesh(key, cube);
            auto& material = e.AddComponent<MaterialComponent>();
            material.albedoTexturePath = texture.string();
            material.useAlbedoTexture = true;
            return mesh.meshHandle;
        };

        // Asking twice loads once; both renderers get the same mesh once it is ready.
        const size_t first = addCube(scene, "test/cube.obj");
        const size_t again = addCube(scene, "test/cube.obj");
        ok &= Check(first == again && first != MeshRendererComponent::InvalidMesh, "asking for a mesh twice gives one handle");
        ok &= Check(renderer.Meshes().GetMesh(first)->indexCount == 0, "a requested mesh is not drawn before it is loaded");
        request();
        ok &= Check(renderer.PendingResources() >= 2, "the mesh and its texture are pending");
        ok &= Check(RenderUntil(renderer, records, scene, [&] { return renderer.PendingResources() == 0; }), "they load within frames");
        ok &= Check(renderer.Meshes().GetMesh(first)->indexCount == 36, "the mesh is uploaded");
        ok &= Check(renderer.MaterialTextures().size() == 1 && renderer.MaterialTextures()[0].width == 64, "and its texture, once");
        const std::vector<size_t> loaded = renderer.Meshes().TakeLoaded();
        ok &= Check(loaded.size() == 1 && loaded[0] == first, "it is reported loaded once");

        // A mesh dropped while it loads is not uploaded, and nothing waits for it.
        const size_t dropped = addCube(scene, "test/dropped.obj");
        renderer.Meshes().InvalidateMesh("test/dropped.obj");
        ok &= Check(RenderUntil(renderer, records, scene, [&] { return renderer.PendingResources() == 0; }) &&
                        renderer.Meshes().GetMesh(dropped)->indexCount == 0,
                    "a cancelled mesh is not uploaded and leaves nothing pending");

        // Repeated scene changes: each scene read ahead once (asking again does nothing) and activated as it is.
        const fs::path sceneFile = dir / "level.hescene";
        ok &= Check(SceneSerializer(scene).Serialize(sceneFile), "the test scene is saved");
        Hephaestus::ScenePreparation preparation;
        for (int round = 0; round < 5; ++round) {
            preparation.Prepare(sceneFile);
            preparation.Prepare(sceneFile);
            ok &= Check(preparation.Count() == 1, "round " + std::to_string(round) + ": one read per scene");
            const auto start = std::chrono::steady_clock::now();
            while (preparation.GetState(sceneFile) == Hephaestus::ScenePreparation::State::Reading &&
                   std::chrono::steady_clock::now() - start < std::chrono::seconds(10)) {
                preparation.Poll();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            std::shared_ptr<Scene> prepared = preparation.Take(sceneFile);
            ok &= Check(prepared != nullptr, "round " + std::to_string(round) + ": the scene is read ahead");
            if (!prepared) break;
            const size_t before = scene.GetEntitiesWith<MeshRendererComponent>().size();
            scene.TakeContents(*prepared);
            for (auto entity : scene.GetEntitiesWith<MeshRendererComponent>()) {
                auto& mesh = scene.GetRegistry().get<MeshRendererComponent>(entity);
                mesh.meshHandle = renderer.Meshes().RequestStaticMesh(mesh.meshAssetPath, cube);
            }
            ok &= Check(scene.GetEntitiesWith<MeshRendererComponent>().size() == before &&
                            prepared->GetEntitiesWith<MeshRendererComponent>().size() == 0,
                        "round " + std::to_string(round) + ": the active scene takes the prepared one's contents");
            request();
            ok &= Check(RenderUntil(renderer, records, scene, [&] { return renderer.PendingResources() == 0; }),
                        "round " + std::to_string(round) + ": it renders with nothing left loading");
        }
        // A read that is cancelled never arrives; one of a missing file fails without touching anything.
        preparation.Prepare(sceneFile);
        preparation.Cancel(sceneFile);
        preparation.Prepare(dir / "missing.hescene");
        const auto start = std::chrono::steady_clock::now();
        while (preparation.GetState(dir / "missing.hescene") == Hephaestus::ScenePreparation::State::Reading &&
               std::chrono::steady_clock::now() - start < std::chrono::seconds(10)) {
            preparation.Poll();
        }
        ok &= Check(preparation.GetState(sceneFile) == Hephaestus::ScenePreparation::State::None, "a cancelled read is gone");
        ok &= Check(preparation.GetState(dir / "missing.hescene") == Hephaestus::ScenePreparation::State::Failed &&
                        !preparation.Take(dir / "missing.hescene"),
                    "a scene that cannot be read fails and is never handed out");

        // Shutting down with loads in flight: they are cancelled, uploads recorded are waited for, nothing hangs.
        for (int i = 0; i < 24; ++i) addCube(scene, "test/many_" + std::to_string(i) + ".obj");
        preparation.Prepare(sceneFile);
        const auto shutdown = std::chrono::steady_clock::now();
        renderer.Shutdown();
        ok &= Check(std::chrono::steady_clock::now() - shutdown < std::chrono::seconds(10), "shutting down mid-load finishes promptly");
        swap.Cleanup();
        device.Cleanup();
    }
    vkDestroyInstance(instance, nullptr);
    glfwDestroyWindow(window);
    glfwTerminate();
    fs::remove_all(dir);
    return ok ? 0 : 1;
}
