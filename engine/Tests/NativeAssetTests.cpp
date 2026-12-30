// Native mesh and texture assets: imported data owned by the asset (usable with the source gone), IDs and settings kept
// on reimport, legacy sidecar settings carried over, and every loader reading the asset like its source.
#include "Assets/MeshSettings.h"
#include "Assets/ModelImporter.h"
#include "Assets/NativeAssets.h"
#include "Assets/TextureBuild.h"
#include "Gfx/HdrImage.h"

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../extern/glfw/deps/stb_image_write.h"
#include "../../extern/tinyusdz/src/external/tinyexr.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;
using namespace Hephaestus;

namespace {

bool Check(bool condition, const std::string& message)
{
    std::cout << (condition ? "[PASS] " : "[FAIL] ") << message << '\n';
    return condition;
}

bool SameMesh(const MeshData& a, const MeshData& b)
{
    if (a.vertices.size() != b.vertices.size() || a.indices != b.indices || a.submeshes.size() != b.submeshes.size()) return false;
    for (size_t i = 0; i < a.vertices.size(); ++i) {
        if (std::memcmp(&a.vertices[i], &b.vertices[i], sizeof(Vertex)) != 0) return false;
    }
    for (size_t i = 0; i < a.submeshes.size(); ++i) {
        if (a.submeshes[i].indexOffset != b.submeshes[i].indexOffset || a.submeshes[i].indexCount != b.submeshes[i].indexCount ||
            a.submeshes[i].materialSlot != b.submeshes[i].materialSlot || a.submeshes[i].name != b.submeshes[i].name) {
            return false;
        }
    }
    return true;
}

} // namespace

int main()
{
    bool ok = true;
    const fs::path dir = fs::temp_directory_path() / "hephaestus_native_asset_test";
    fs::remove_all(dir);
    fs::create_directories(dir);
    std::string error;

    // A mesh: a two-material quad as OBJ, with a legacy settings file.
    std::ofstream(dir / "Crate.obj") << "v 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nvn 0 0 1\n"
                                        "usemtl A\nf 1/1/1 2/2/1 3/3/1\nusemtl B\nf 1/1/1 3/3/1 4/4/1\n";
    std::ofstream(dir / "Crate.obj.hpmesh") << R"({"schema":"HephaestusMesh","appliedMaterialPaths":["assets/m/A.hematerial"],"optimise":{"enabled":false}})";
    MeshData source;
    ok &= Check(ModelImporter::LoadModel(dir / "Crate.obj", source, error), "the source model loads");
    const fs::path mesh = NativeAssets::NativePathForSource(dir / "Crate.obj");
    ok &= Check(mesh == dir / "Crate.hemesh" && NativeAssets::ImportMesh(dir / "Crate.obj", mesh, error),
                "the model imports to Crate.hemesh: " + error);
    ok &= Check(fs::exists(NativeAssets::PayloadPath(mesh)) && NativeAssets::AssetIdOf(mesh).size() == 32 &&
                    NativeAssets::SourceOf(mesh) == fs::absolute(dir / "Crate.obj").lexically_normal(),
                "it has a payload, an ID and its source");
    ok &= Check(MeshSettings::LoadDefaultMaterials(mesh) == std::vector<std::string>{"assets/m/A.hematerial"} &&
                    MeshSettings::LoadDefaultMaterials(dir / "Crate.obj") == std::vector<std::string>{"assets/m/A.hematerial"},
                "the legacy sidecar's settings carried over, read through the asset and through its source");
    MeshData loaded;
    ok &= Check(ModelImporter::LoadModel(mesh, loaded, error) && SameMesh(source, loaded),
                "the asset loads as the same geometry its source does");
    const std::string id = NativeAssets::AssetIdOf(mesh);
    std::string saveError;
    MeshLodSettings lod = MeshSettings::LoadLodSettings(mesh);
    lod.maxLevels = 2;
    ok &= Check(MeshSettings::SaveLodSettings(mesh, lod, saveError), "Optimise settings save into the asset");
    std::ofstream(dir / "Crate.obj", std::ios::app) << "v 2 2 0\nf 2/2/1 5/3/1 3/3/1\n";
    ok &= Check(NativeAssets::ImportMesh(dir / "Crate.obj", mesh, error) && NativeAssets::AssetIdOf(mesh) == id &&
                    MeshSettings::LoadLodSettings(mesh).maxLevels == 2 && ModelImporter::LoadModel(mesh, loaded, error) &&
                    loaded.indices.size() == 9,
                "reimporting a changed source keeps the ID and settings and takes the new geometry");
    fs::remove(dir / "Crate.obj");
    fs::remove(dir / "Crate.obj.hpmesh");
    ok &= Check(ModelImporter::LoadModel(mesh, loaded, error) && loaded.indices.size() == 9,
                "the asset works with its source gone");
    {
        std::vector<uint8_t> bytes = NativeAssets::EncodeMeshPayload(loaded);
        bytes.resize(bytes.size() - 3);
        MeshData broken;
        ok &= Check(!NativeAssets::DecodeMeshPayload(bytes, broken), "a truncated payload is rejected");
    }

    // A texture with a legacy settings file, imported, then its source deleted.
    std::vector<uint8_t> rgba(64 * 32 * 4);
    for (size_t i = 0; i < rgba.size(); ++i) rgba[i] = static_cast<uint8_t>(i * 7);
    stbi_write_png((dir / "Hull.png").string().c_str(), 64, 32, 4, rgba.data(), 64 * 4);
    TextureSettings legacy;
    legacy.maxSize = 32;
    SaveTextureSettings(dir / "Hull.png", legacy);
    const fs::path texture = NativeAssets::NativePathForSource(dir / "Hull.png");
    ok &= Check(texture == dir / "Hull.hetexture" && NativeAssets::ImportTexture(dir / "Hull.png", texture, error),
                "the image imports to Hull.hetexture: " + error);
    ok &= Check(LoadTextureSettings(texture).maxSize == 32, "the legacy .hptex settings carried over");
    TextureSettings changed = LoadTextureSettings(texture);
    changed.quality = TextureQuality::High;
    ok &= Check(SaveTextureSettings(texture, changed) && LoadTextureSettings(texture).quality == TextureQuality::High &&
                    NativeAssets::AssetIdOf(texture).size() == 32,
                "settings save into the asset, keeping its ID");
    fs::remove(dir / "Hull.png");
    fs::remove(dir / "Hull.png.hptex");
    PreparedTexture prepared;
    ok &= Check(BuildPreparedTexture(texture, TextureUsage::Colour, LoadTextureSettings(texture), prepared, error) &&
                    prepared.width == 32 && prepared.sourceWidth == 64,
                "the texture is prepared from the asset with its source gone: " + error);
    ok &= Check(!PreparedTextureCacheKey(texture, TextureUsage::Colour, {}).empty(), "its derived-data key comes from its payload");

    // HDR stays HDR.
    std::vector<float> hdr(16 * 8 * 4, 0.0f);
    for (size_t i = 0; i < hdr.size(); i += 4) hdr[i] = hdr[i + 1] = hdr[i + 2] = 10.0f + static_cast<float>(i), hdr[i + 3] = 1.0f;
    const char* exrError = nullptr;
    SaveEXR(hdr.data(), 16, 8, 4, 0, (dir / "Sky.exr").string().c_str(), &exrError);
    const fs::path sky = NativeAssets::NativePathForSource(dir / "Sky.exr");
    std::vector<float> back;
    int w = 0, h = 0;
    ok &= Check(NativeAssets::ImportTexture(dir / "Sky.exr", sky, error) && NativeAssets::TextureIsHdr(sky) &&
                    LoadHdrImageRgba(sky.string(), back, w, h) && w == 16 && h == 8 && back[0] > 400.0f && back[(7 * 16) * 4] < 20.0f,
                "an HDR image keeps its values and orientation in its asset: " + error);
    ok &= Check(NativeAssets::PreferNativeAsset(dir / "Sky.exr") == sky && NativeAssets::PreferNativeAsset(sky) == sky,
                "a source path finds its asset");

    fs::remove_all(dir);
    return ok ? 0 : 1;
}
