// Pictures of a small scene in motion, against a reference drawn 4 times larger and filtered down. The temporal resolve
// must stay closer to that reference than drawing without it does, by the margins below. Both runs happen on the same
// machine, so the limits do not depend on the GPU. Needs a Vulkan device; without one the test is skipped (77).
//
//   TemporalMotionTests <HephaestusGame> <work folder> <engine folder> [case...]
#include <vulkan/vulkan.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <string>
#include <tuple>
#include <vector>

#include "stb_image.h"

namespace fs = std::filesystem;

namespace {
constexpr int kWidth = 480, kHeight = 270, kReferenceScale = 4;
constexpr int kEvent = 60; // the frame at which cuts, stops and removals happen
// Frames compared. A capture that comes while the previous one is still being read would slip to a later frame.
constexpr int kCompared[] = {50, 55, 60, 65, 70, 75, 80};
constexpr int kLast = 80;

struct Case {
    const char* name;
    const char* entity;  // whose script moves it (rotations are in radians)
    const char* body;    // Lua run every frame; n counts from 1
    double limit;        // largest mean error, as a share of the error without temporal
    double worst;        // the same for the worst single frame
};

// Measured on an RTX 4090 at each of the 8 jitter phases a run can start from (which one depends on how many frames
// loading took); each limit leaves about 5% over the worst of them.
const Case kCases[] = {
    {"still", "Camera", "", 0.64, 0.66},
    {"sideways", "Camera", "t:Translate(0.03, 0, 0)", 0.87, 0.99},
    {"forward", "Camera", "t:Translate(0, 0, -0.03)", 0.95, 1.04},
    {"turn", "Camera", "t:Rotate(0, 0.007, 0)", 0.94, 1.06},
    {"stop", "Camera", "if n < EVENT then t:Translate(0.03, 0, 0) end", 0.78, 0.96},
    {"cut", "Camera", "if n == EVENT then t:SetPosition(-7, 3, 6) t:Rotate(0, 0.8, 0) end", 0.76, 1.13},
    {"moving object", "Ball", "t:SetPosition(-3 + n * 0.07, 1.2, 4)", 0.82, 0.99},
    {"spinning object", "Spinner", "t:Rotate(0, 0.09, 0.05)", 0.73, 0.80},
    {"object removed", "Ball", "if n == EVENT then Mesh.setVisible(false) end", 0.66, 0.68},
    {"glass", "Glass", "t:SetPosition(-2 + n * 0.05, 1.5, 5)", 0.92, 1.21},
    // A skinned character three metres away: a is its animator, cam the camera's transform.
    {"walking", "YBot", "clip('Walk') t:SetPosition(-1.6 + n * 0.025, 0, 6)", 0.75, 0.84},
    {"running", "YBot", "clip('Jog') t:SetPosition(-3.6 + n * 0.055, 0, 6)", 0.78, 0.91},
    {"limbs", "YBot", "clip('Punch') t:SetRotation(0, 0.5, 0)", 0.70, 0.81},
    {"idle pose", "YBot", "clip('Idle') t:SetRotation(0, 0, 0)", 0.61, 0.62},
    {"tracked", "YBot", "clip('Walk') t:SetPosition(-1.6 + n * 0.025, 0, 6) cam:SetPosition(-1.6 + n * 0.025, 2.5, 9)", 0.89, 1.02},
    {"entering view", "YBot", "clip('Walk') t:SetPosition(-3.9 + (n - 50) * 0.1, 0, 6)", 0.73, 0.81},
    {"leaving view", "YBot", "clip('Walk') t:SetPosition(1.6 + (n - 50) * 0.08, 0, 6)", 0.80, 0.90},
    {"behind object", "YBot", "clip('Walk') t:SetPosition(1.9 + (n - 50) * 0.08, 0, 2.6)", 0.81, 0.89},
    {"clip change", "YBot", "if n < EVENT then clip('Walk') elseif n == EVENT then a:CrossFade('Jog', 0.3) end", 0.74, 0.81},
    {"teleport", "YBot", "clip('Walk') t:SetPosition(n < EVENT and -1.3 or 1.3, 0, 6)", 0.75, 0.91},
    {"fast turn", "YBot", "clip('Walk') t:SetPosition(-0.5 + n * 0.01, 0, 6) cam:Rotate(0, n % 14 < 7 and 0.07 or -0.07, 0)", 0.92, 1.07},
};

void Write(const fs::path& path, const std::string& text)
{
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

// A 128 x 128 32-bit TGA.
void WriteTexture(const fs::path& path, const std::function<uint32_t(int, int)>& argb)
{
    std::string data(18, '\0');
    data[2] = 2;
    data[12] = data[14] = static_cast<char>(128);
    data[16] = 32;
    data[17] = 0x28; // top left origin, 8 bits of alpha
    for (int y = 0; y < 128; ++y) {
        for (int x = 0; x < 128; ++x) {
            const uint32_t c = argb(x, y);
            for (int shift = 0; shift < 32; shift += 8) data += static_cast<char>(c >> shift);
        }
    }
    Write(path, data);
}

std::string Entity(int id, const std::string& name, const std::string& at, const std::string& rotation, const std::string& scale,
                   const std::string& components, const std::string& script)
{
    std::string text = "{\"id\":" + std::to_string(id) + ",\"name\":\"" + name + "\",\"parent\":null,\"components\":{\"Transform\":{\"position\":[" +
                       at + "],\"rotation\":[" + rotation + "],\"scale\":[" + scale + "]}," + components;
    if (!script.empty()) {
        text += ",\"LuaScript\":{\"scriptPath\":\"" + script + "\",\"enabled\":true,\"variables\":{}}";
    }
    return text + "}}";
}

std::string Mesh(const char* shape, const char* material)
{
    return std::string("\"MeshRenderer\":{\"visible\":true,\"meshSource\":\"builtin://") + shape +
           "\",\"meshImported\":false,\"materials\":[],\"appliedMaterialPaths\":[\"assets/materials/" + material + ".hematerial\"]},\"Material\":{}";
}

void WriteProject(const fs::path& root, const fs::path& engine)
{
    const fs::path ybot = engine / "assets/Character/YBot", copy = root / "assets/characters/.source";
    fs::create_directories(copy);
    std::string clips;
    for (const auto& [id, file, end] : {std::tuple{"Walk", "Anims/YBot-Walking.fbx", "1.033333"}, std::tuple{"Jog", "Anims/YBot-Jog-Forward.fbx", "0"},
                                        std::tuple{"Punch", "Anims/YBot-Punching.fbx", "0"}, std::tuple{"Idle", "Anims/YBot-Idle.fbx", "0"}}) {
        fs::copy_file(ybot / file, copy / (std::string(id) + ".fbx"));
        clips += std::string(clips.empty() ? "" : ",") + "{\"id\":\"" + id + "\",\"displayName\":\"" + id +
                 "\",\"source\":\"assets/characters/.source/" + id + ".fbx\",\"sourceClip\":\"mixamo.com\",\"loop\":true,\"speed\":1,\"startTime\":0,\"endTime\":" + end + "}";
    }
    fs::copy_file(ybot / "Y-Bot.fbx", copy / "mesh.fbx");
    Write(root / "assets/characters/YBot.hecharacter",
          R"({"schema":"HephaestusCharacter","assetVersion":1,"name":"YBot","import":{"unitScale":1,"fbxSpaceConversion":"auto"},
"skeleton":{"source":"assets/characters/.source/mesh.fbx","skin":"Skin Alpha_Joints","signature":""},
"mesh":{"source":"assets/characters/.source/mesh.fbx","submeshes":[
{"name":"Alpha_Body_MAT","material":"assets/materials/check.hematerial","meshPart":"Alpha_Surface"},
{"name":"Alpha_Joints_MAT","material":"assets/materials/metal.hematerial","meshPart":"Alpha_Joints"}]},
"animations":{"folders":[],"clips":[)" + clips + R"(]},"sockets":[],"controller":{"scriptPath":"","enabled":false},
"defaults":{"animation":"Walk","playbackSpeed":1}})");
    const auto material = [&](const char* name, const std::string& rest) {
        Write(root / "assets/materials" / (std::string(name) + ".hematerial"),
              std::string("{\"name\":\"") + name + "\"," + rest + "}");
    };
    WriteTexture(root / "assets/textures/check.tga",
                 [](int x, int y) { return (x / 16 + y / 16) % 2 ? 0xFFF0DCB4u : 0xFFC8783Cu; });
    WriteTexture(root / "assets/textures/bars.tga", [](int x, int) { return x % 32 < 14 ? 0xFF28C850u : 0x0028C850u; });
    material("check", R"("roughness":0.8,"useAlbedoTexture":true,"albedoTexturePath":"assets/textures/check.tga")");
    material("bars", R"("roughness":0.8,"useAlbedoTexture":true,"albedoTexturePath":"assets/textures/bars.tga","blendMode":"masked","opacityMask":0.5)");
    material("ground", R"("roughness":0.6,"albedo":[0.6,0.6,0.6])");
    material("wall", R"("roughness":0.9,"albedo":[0.8,0.1,0.1])");
    material("metal", R"("roughness":0.45,"metallic":1.0,"albedo":[0.9,0.8,0.5])");
    material("glass", R"("roughness":0.2,"albedo":[0.4,0.8,0.9],"opacity":0.4,"blendMode":"alphaBlend")");
    Write(root / "project.heproject", R"({"name":"TemporalMotion","formatVersion":1,"engineVersion":"*"})");

    for (const Case& test : kCases) {
        std::string body = test.body;
        for (size_t at; (at = body.find("EVENT")) != std::string::npos;) body.replace(at, 5, std::to_string(kEvent));
        const std::string file = std::string("assets/scripts/") + test.name + ".lua";
        std::string locals = "  local t = this:GetTransform()\n";
        if (std::string(test.entity) == "YBot") {
            locals += "  local a = this:GetAnimator()\n  local cam = Scene.findAllWithPrefix('Camera')[1]:GetTransform()\n"
                      "  local function clip(name) if n == 1 then a:Play(name) t:SetRotation(0, 1.57, 0) end end\n";
        }
        Write(root / file, "local n = 0\nfunction onUpdate(dt)\n  if dt == 0 then return end -- while the scene loads\n  n = n + 1\n" + locals + "  " + body + "\nend\n");
        const auto script = [&](const char* entity) { return std::string(entity) == test.entity ? file : std::string(); };
        std::string scene = R"({"scene":{"name":"Motion","version":"1.0"},"environment":{"skybox":"","ambientColor":[0.12,0.13,0.16],"ambientIntensity":0.4},"entities":[)";
        scene += Entity(1, "Sun", "0,20,0", "-0.9,0.6,0", "1,1,1",
                        R"("Light":{"type":"Directional","color":[1,0.97,0.9],"intensity":2,"direction":[-0.4,-0.8,-0.45],"shadow":{"castShadows":true}})", "");
        scene += "," + Entity(2, "Camera", "0,2.5,9", "-0.2,-1.5707963,0", "1,1,1",
                              R"("Camera":{"fov":60,"nearPlane":0.1,"farPlane":1000,"projection":"Perspective","isActive":true})", script("Camera"));
        scene += "," + Entity(3, "Ground", "0,-0.5,0", "0,0,0", "40,1,40", Mesh("cube", "ground"), "");
        scene += "," + Entity(4, "Wall", "0,2,-4", "0,0,0", "14,6,0.2", Mesh("cube", "wall"), "");
        scene += "," + Entity(5, "Left", "-5,0.75,0", "0,0,0", "1.4,1.4,1.4", Mesh("cube", "check"), "");
        scene += "," + Entity(6, "Bars", "3,0.75,0", "0,0,0", "1.4,1.4,1.4", Mesh("cube", "bars"), "");
        scene += "," + Entity(7, "Upper", "-2,2.8,-2", "0,0.3,0", "1.4,1.4,1.4", Mesh("cube", "check"), "");
        scene += "," + Entity(8, "Spinner", "2,2.8,-2", "0,0,0", "1.4,1.4,1.4", Mesh("cube", "check"), script("Spinner"));
        scene += "," + Entity(9, "Ball", "3.5,0.8,4", "0,0,0", "1.6,1.6,1.6", Mesh("sphere", "metal"), script("Ball"));
        if (std::string(test.entity) == "Glass") {
            scene += "," + Entity(10, "Glass", "0,1.5,5", "0,0,0", "1.6,1.6,1.6", Mesh("sphere", "glass"), script("Glass"));
        }
        if (std::string(test.entity) == "YBot") {
            scene += "," + Entity(11, "YBot", "0,0,6", "0,0,0", "1,1,1",
                                  R"("Character":{"characterPath":"assets/characters/YBot.hecharacter","defaultAnimation":"Walk","playbackSpeed":1,"runController":false})", script("YBot"));
        }
        Write(root / "assets/scenes" / (std::string(test.name) + ".hescene"), scene + "]}");
    }
}

using Picture = std::vector<float>; // RGB, 0 to 255

// Pictures of the compared frames as the player would see them: frames follow each other without waiting for a file.
bool Draw(const fs::path& game, const fs::path& root, const Case& test, const std::string& settings, int scale,
          std::vector<Picture>& pictures)
{
    const fs::path out = root / "frames";
    fs::remove_all(out);
    fs::create_directories(out);
    Write(root / ".hephaestus/graphics.json", R"({"defaultRenderer":"standard.fidelity","profiles":{"high":{"settings":{)" + settings + "}}}}");
    const fs::path log = root / (std::string(test.name) + ".log");
    const auto file = [&](int frame) { return (out / (std::to_string(frame) + ".png")).string(); };
    std::string command = "\"" + game.string() + "\" --scene \"" + (root / "assets/scenes" / (std::string(test.name) + ".hescene")).string() +
                          "\" --renderer standard.fidelity --quality high --windowed --no-vsync --width " + std::to_string(kWidth * scale) +
                          " --height " + std::to_string(kHeight * scale) + " --benchmark \"" + (out / "run.csv").string() +
                          "\" --benchmark-fixed-step 0.0166667 --benchmark-seconds " + std::to_string((kLast + 20) / 60.0);
    for (const int frame : kCompared) {
        command += " --capture " + std::to_string((frame + 0.5) / 60.0) + " \"" + file(frame) + "\"";
    }
    command += " > \"" + log.string() + "\" 2>&1";
#ifdef _WIN32
    command = "\"" + command + "\""; // cmd removes the outer pair
#endif
    const int code = std::system(command.c_str());
    pictures.clear();
    for (const int frame : kCompared) {
        int width = 0, height = 0, channels = 0;
        unsigned char* data = stbi_load(file(frame).c_str(), &width, &height, &channels, 3);
        if (!data || width != kWidth * scale || height != kHeight * scale) {
            std::cerr << test.name << ": the game (exit " << code << ") saved " << (data ? "a picture of the wrong size" : "no picture")
                      << " for frame " << frame << ", see " << log.string() << "\n";
            stbi_image_free(data);
            return false;
        }
        Picture picture(static_cast<size_t>(kWidth) * kHeight * 3);
        for (int y = 0; y < kHeight; ++y) {
            for (int x = 0; x < kWidth * 3; ++x) {
                int sum = 0;
                for (int sy = 0; sy < scale; ++sy) {
                    for (int sx = 0; sx < scale; ++sx) {
                        sum += data[((y * scale + sy) * width + x / 3 * scale + sx) * 3 + x % 3];
                    }
                }
                picture[static_cast<size_t>(y) * kWidth * 3 + x] = static_cast<float>(sum) / static_cast<float>(scale * scale);
            }
        }
        pictures.push_back(std::move(picture));
        stbi_image_free(data);
    }
    fs::remove_all(out);
    return true;
}

double Error(const Picture& a, const Picture& b)
{
    double sum = 0.0;
    for (size_t i = 0; i < a.size(); ++i) {
        const double d = static_cast<double>(a[i]) - b[i];
        sum += d * d;
    }
    return std::sqrt(sum / static_cast<double>(a.size()));
}

bool HasVulkanDevice()
{
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    VkInstance instance = VK_NULL_HANDLE;
    if (vkCreateInstance(&info, nullptr, &instance) != VK_SUCCESS) return false;
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance, &count, nullptr);
    vkDestroyInstance(instance, nullptr);
    return count > 0;
}
} // namespace

int main(int argc, char** argv)
{
    if (argc < 4) {
        std::cerr << "Usage: TemporalMotionTests <HephaestusGame> <work folder> <engine folder> [case...]\n";
        return 2;
    }
    if (!HasVulkanDevice()) {
        std::cout << "SKIP: no Vulkan device\n";
        return 77;
    }
    const fs::path game = fs::absolute(argv[1]), root = fs::absolute(argv[2]);
    fs::remove_all(root);
    WriteProject(root, argv[3]);

    bool ok = true;
    std::printf("%-16s %8s %8s %7s %7s   error per frame, temporal / without\n", "case", "without", "temporal", "share", "worst");
    for (const Case& test : kCases) {
        if (argc > 4 && std::none_of(argv + 4, argv + argc, [&](const char* name) { return std::string(name) == test.name; })) continue;
        std::vector<Picture> reference, without, temporal;
        if (!Draw(game, root, test, "", kReferenceScale, reference) || !Draw(game, root, test, "", 1, without) ||
            !Draw(game, root, test, "\"temporal\":true", 1, temporal)) {
            ok = false;
            continue;
        }
        double off = 0.0, on = 0.0, worst = 0.0;
        std::string frames;
        for (size_t i = 0; i < reference.size(); ++i) {
            const double a = Error(without[i], reference[i]), b = Error(temporal[i], reference[i]);
            off += a;
            on += b;
            worst = std::max(worst, b / a);
            char text[32];
            std::snprintf(text, sizeof text, " %.2f/%.2f", b, a);
            frames += text;
        }
        const double count = static_cast<double>(reference.size());
        const bool passed = on <= off * test.limit && worst <= test.worst;
        std::printf("%-16s %8.3f %8.3f %7.3f %7.3f  %s%s\n", test.name, off / count, on / count, on / off, worst, frames.c_str(),
                    passed ? "" : "  FAIL");
        std::fflush(stdout);
        ok &= passed;
    }
    if (ok) fs::remove_all(root);
    return ok ? 0 : 1;
}
