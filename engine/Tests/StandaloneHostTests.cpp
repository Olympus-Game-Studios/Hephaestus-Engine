// An application that links HephaestusFoundation alone: no ECS, scripting, physics, editor or Qt. It describes its scene
// as a FrameScene each frame, from data that is gone by the time the renderer draws, and as writer calls; both give the
// same picture in every renderer. Unchanged frames upload nothing and compile nothing; an edit costs what it changes.
// Needs a Vulkan device and a (hidden) window; skipped (77) without one.
#define GLFW_INCLUDE_VULKAN
#include <GLFW/glfw3.h>

#include "Core/ApplicationIdentity.h"
#include "Assets/MeshAsset.h"
#include "Gfx/BuiltinMeshes.h"
#include "Gfx/GpuMeshLibrary.h"
#include "Gfx/RenderProfiling.h"
#include "Gfx/VulkanDevice.h"
#include "Gfx/VulkanSwapchain.h"
#include "Render/FrameSync.h"
#include "Render/Renderer.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

using namespace Hephaestus;

namespace {

constexpr int kSkip = 77;
int g_failures = 0;

void Check(bool condition, const std::string& what)
{
    std::cout << (condition ? "[PASS] " : "[FAIL] ") << what << '\n';
    if (!condition) ++g_failures;
}

/// The application's document.
struct Object {
    RenderId id = 0;
    size_t mesh = 0;
    Vec3 position;
    Vec3 color;
    MaterialBlendMode blend = MaterialBlendMode::Opaque;
    float glow = 0.0f;
    std::string glowMap;
};
struct Document {
    uint64_t generation = 1;
    std::vector<Object> objects;
};

struct View {
    Renderer& renderer;
    RenderScene scene;
    RenderCamera camera;
    FrameRenderConfig config;

    explicit View(Renderer& r) : renderer(r)
    {
        camera.positionY = 3.0f, camera.positionZ = 9.0f;
        camera.yawDeg = -90.0f, camera.pitchDeg = -15.0f;
        config.isPlaying = true;
    }

    /// Everything the description points at lives in this function only.
    void Synchronize(const Document& document, bool writer)
    {
        const RenderSceneSyncOptions options = renderer.SceneSyncOptions(false);
        const RenderLight sun = RenderLight::CreateDirectional(Vec3(-0.4f, -1.0f, -0.5f), Vec3(1, 1, 1), 2.0f, true);
        std::vector<RenderMesh> meshes(document.objects.size());
        std::vector<RenderMaterial> materials(document.objects.size());
        FrameScene frame;
        frame.key = {5, document.generation};
        frame.name = "Document";
        if (writer) scene.Begin(5, document.generation, "Document", options);
        for (size_t i = 0; i < document.objects.size(); ++i) {
            const Object& object = document.objects[i];
            meshes[i].SetMesh(object.mesh, renderer.Meshes().GetMesh(object.mesh)->bounds);
            materials[i].albedo = object.color;
            materials[i].blendMode = object.blend;
            materials[i].emissive = Vec3(object.glow, object.glow * 0.5f, 0);
            materials[i].emissiveStrength = 1.0f;
            materials[i].useEmissiveTexture = !object.glowMap.empty();
            materials[i].emissiveTexturePath = object.glowMap;
            FrameMesh mesh;
            mesh.id = object.id;
            mesh.mesh = &meshes[i];
            mesh.material = &materials[i];
            mesh.world = mesh.model = Mat4::Translation(object.position);
            mesh.probeStatic = true;
            frame.meshes.push_back(mesh);
            if (writer) {
                RenderObjectInput input;
                input.id = object.id;
                input.mesh = &meshes[i];
                input.material = &materials[i];
                input.world = input.model = &mesh.world;
                scene.Upsert(input);
            }
        }
        FrameLight light;
        light.id = 1000;
        light.light = &sun;
        light.direction = vnorm(sun.direction);
        if (writer) {
            scene.RemoveMissing();
            scene.Details().lights = {{light.id, sun, true, light.position, light.direction, light.right, light.world}};
            scene.End();
        } else {
            frame.lights.push_back(light);
            SyncFrameScene(frame, scene, options);
        }
    }

    const FrameSample* Frame(const Document& document, bool writer = false)
    {
        glfwPollEvents();
        Synchronize(document, writer);
        renderer.RenderFrame(&scene, camera, config, 1.0f / 60.0f);
        return &renderer.GetLastFrameStats().sample;
    }

    std::vector<uint8_t> Picture(const Document& document, bool writer = false)
    {
        for (int i = 0; i < 6; ++i) Frame(document, writer);
        std::string error;
        RendererFrameCapture capture;
        if (!renderer.RequestFrameCapture(error)) return {};
        for (int i = 0; i < 8; ++i) {
            Frame(document, writer);
            if (renderer.PollFrameCapture(capture, error)) return std::move(capture.rgba);
        }
        return {};
    }
};

/// A 4x4 image of one grey.
std::string GreyImage(const char* name, unsigned char grey)
{
    const std::filesystem::path path = std::filesystem::current_path() / name;
    std::ofstream file(path, std::ios::binary);
    const unsigned char header[18] = {0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 4, 0, 4, 0, 24, 0}; // TGA
    file.write(reinterpret_cast<const char*>(header), sizeof(header));
    file << std::string(4 * 4 * 3, static_cast<char>(grey));
    return path.string();
}

MeshData Quad(float height)
{
    MeshData data;
    data.vertices.resize(4);
    for (int i = 0; i < 4; ++i) {
        Vertex& v = data.vertices[i];
        v = {};
        v.pos[0] = i & 1 ? 1.0f : -1.0f;
        v.pos[1] = i & 2 ? height : 0.0f;
        v.normal[2] = 1.0f;
        v.color[0] = v.color[1] = v.color[2] = 1.0f;
    }
    data.indices = {0, 1, 2, 2, 1, 3, 0, 2, 1, 2, 3, 1};
    data.bounds = AABB(Vec3(-1, 0, 0), Vec3(1, height, 0));
    return data;
}

void RunChecks(Renderer& renderer)
{
    AddBuiltinMeshes(renderer.Meshes());
    const size_t cube = renderer.Meshes().GetMeshHandle("builtin://cube");
    const size_t dynamic = renderer.Meshes().UploadDynamicMesh(RenderMesh::InvalidMesh, "edited", Quad(1.0f));
    Document document;
    document.objects = {{1, cube, Vec3(-2, 0, 0), Vec3(1, 0.2f, 0.2f)},
                        {2, cube, Vec3(0, 0, -1), Vec3(0.2f, 1, 0.2f)},
                        {3, dynamic, Vec3(2, 0, 0), Vec3(0.2f, 0.2f, 1)}};

    View described(renderer);
    const std::vector<uint8_t> first = described.Picture(document);
    Check(!first.empty(), "a FrameScene is drawn");
    {
        View written(renderer);
        Check(written.Picture(document, true) == first, "the writer gives the same picture");
    }
    Check(described.Picture(document) == first, "and the FrameScene again after it");

    const uint64_t pipelines = Costs().graphicsPipelines.count;
    const auto idle = [&](const char* when) {
        uint64_t resources = 0, materials = 0, objects = 0, created = 0, builds = 0;
        const FrameSample* sample = described.Frame(document);
        const uint64_t before = sample->materialsCreated;
        for (int i = 0; i < 20; ++i) {
            sample = described.Frame(document);
            resources += sample->resourceUploadBytes;
            materials += sample->materialUploadBytes;
            objects += described.scene.ChangedObjects().size() + described.scene.DestroyedObjects().size();
            builds += sample->accelerationStructureBuilds;
            created = sample->materialsCreated - before;
        }
        Check(resources == 0 && materials == 0 && objects == 0 && created == 0 && builds == 0,
              std::string("20 unchanged frames ") + when + " upload no geometry, texture or material, change no record");
        std::cout << "       per-frame data " << sample->uploadBytes << " bytes, of it instances " << sample->instanceUploadBytes
                  << '\n';
    };
    for (int i = 0; i < 6; ++i) described.Frame(document); // every swapchain image has seen the scene
    idle("after opening");

    document.objects[0].position.y = 1.0f;
    const FrameSample* sample = described.Frame(document);
    Check(sample->resourceUploadBytes == 0 && described.scene.ChangedObjects().size() == 1 &&
              described.scene.Stats().contentChanged == 0,
          "a moved object is one transform");
    const std::vector<uint8_t> moved = described.Picture(document);
    Check(!moved.empty() && moved != first, "and the picture follows");

    document.objects[1].color = Vec3(1, 1, 0);
    described.Frame(document);
    Check(described.scene.ChangedObjects().size() == 1 && described.scene.Stats().contentChanged == 1, "a recoloured one is one record");
    const std::vector<uint8_t> recoloured = described.Picture(document);
    Check(!recoloured.empty() && recoloured != moved, "and the picture follows");

    // Cut out with nothing to cut away: another surface pipeline, the same picture. Both are there from the start.
    for (const MaterialBlendMode blend : {MaterialBlendMode::Masked, MaterialBlendMode::Opaque}) {
        for (Object& object : document.objects) object.blend = blend;
        described.Frame(document);
        Check(described.scene.ChangedObjects().size() == document.objects.size(), "a material changes its kind");
        Check(described.Picture(document) == recoloured, "and both surface pipelines draw the same picture");
    }

    // A glow map scales the glow: white leaves it, black takes it away.
    const auto settlesTo = [&](const std::vector<uint8_t>& picture) {
        for (int i = 0; i < 40; ++i) { // the image loads in the background
            if (described.Picture(document) == picture) return true;
        }
        return false;
    };
    document.objects[1].glow = 0.4f;
    const std::vector<uint8_t> glowing = described.Picture(document);
    Check(!glowing.empty() && glowing != recoloured, "a glowing material is brighter");
    document.objects[1].glowMap = GreyImage("standalone-host-black.tga", 0);
    Check(settlesTo(recoloured), "a black glow map takes the glow away");
    document.objects[1].glowMap = GreyImage("standalone-host-white.tga", 255);
    Check(settlesTo(glowing), "a white one leaves it as it is");
    document.objects[1].glow = 0.0f;
    document.objects[1].glowMap.clear();
    Check(settlesTo(recoloured), "and without glow the first picture is back");

    const MeshData edited = Quad(2.0f);
    renderer.Meshes().UploadDynamicMesh(dynamic, "edited", edited);
    sample = described.Frame(document);
    Check(sample->resourceUploadBytes == edited.vertices.size() * sizeof(Vertex) + edited.indices.size() * sizeof(uint32_t),
          "a geometry edit uploads that mesh only");
    Check(described.scene.FindByHostId(3)->historyValid, "and keeps the object's history");
    const std::vector<uint8_t> grown = described.Picture(document);
    Check(!grown.empty() && grown != recoloured, "and the picture follows");

    document.objects.push_back({4, cube, Vec3(0, 2, 0), Vec3(1, 0.2f, 0.2f)}); // duplicated from the first
    sample = described.Frame(document);
    Check(sample->resourceUploadBytes == 0 && described.scene.Stats().created == 1, "a duplicate shares geometry");
    document.objects.erase(document.objects.begin());
    described.Frame(document);
    Check(described.scene.DestroyedObjects().size() == 1 && described.scene.Objects().size() == 3, "a deleted object goes");
    for (int i = 0; i < 6; ++i) described.Frame(document);
    idle("after the edits");
    Check(Costs().graphicsPipelines.count == pipelines, "no pipeline is compiled after the first picture");

    ++document.generation; // another document with the same ids
    document.objects.resize(1);
    described.Frame(document);
    Check(described.scene.Stats().fullRebuild && described.scene.Objects().size() == 1, "another document starts over");
    renderer.Meshes().ReleaseDynamicMesh(dynamic);
    document.objects.clear();
    Check(!described.Picture(document).empty(), "an empty document is drawn");
}

} // namespace

int main()
{
    // An application of its own keeps its pipeline cache in its own folder. CTest turns the cache off, so on again.
#ifdef _WIN32
    _putenv_s("HEPHAESTUS_PIPELINE_CACHE", "1");
#else
    setenv("HEPHAESTUS_PIPELINE_CACHE", "1", 1);
#endif
    const std::filesystem::path cache = std::filesystem::current_path() / "standalone-host-cache";
    std::filesystem::remove_all(cache);
    ApplicationIdentity identity;
    identity.name = "Standalone Host";
    identity.cacheDirectory = cache;
    SetApplicationIdentity(identity);

    if (!glfwInit()) return kSkip;
    glfwWindowHint(GLFW_CLIENT_API, GLFW_NO_API);
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    glfwWindowHint(GLFW_RESIZABLE, GLFW_FALSE);
    GLFWwindow* window = glfwCreateWindow(320, 240, "StandaloneHostTests", nullptr, nullptr);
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
        glfwTerminate();
        return kSkip;
    }
    bool skipped = false;
    {
        VulkanDevice device;
        try {
            device.Init(window, instance);
        } catch (const std::exception& e) {
            std::cout << "StandaloneHostTests skipped: " << e.what() << '\n';
            skipped = true;
        }
        for (size_t i = 0; !skipped && i < RegisteredRenderers().size(); ++i) {
            const RendererRegistration& registered = RegisteredRenderers()[i];
            std::cout << registered.profile().name << ":\n";
            VulkanSwapchain target;
            PrepareRendererTarget(registered.profile().id, device, target);
            target.Init(device.physicalDevice, device.device, device.surface, window, device.allocator, true);
            const std::unique_ptr<Renderer> renderer = registered.create();
            if (renderer->Init({&device, &target, false, false, BuiltInQuality(registered.profile(), "high")})) {
                RunChecks(*renderer);
            } else {
                Check(false, "the renderer starts");
            }
            vkDeviceWaitIdle(device.device);
            renderer->Shutdown();
            target.Cleanup();
        }
        if (!skipped) {
            device.Cleanup();
            Check(std::filesystem::exists(cache) && !std::filesystem::is_empty(cache),
                  "the pipeline cache is in the application's cache folder");
            std::filesystem::remove_all(cache);
        }
    }
    vkDestroyInstance(instance, nullptr);
    glfwDestroyWindow(window);
    glfwTerminate();
    if (skipped) return kSkip;
    std::cout << "StandaloneHostTests: " << (g_failures ? "FAILED\n" : "passed\n");
    return g_failures ? 1 : 0;
}
