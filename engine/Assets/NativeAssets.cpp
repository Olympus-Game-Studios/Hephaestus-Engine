#include "NativeAssets.h"

#include "AssetTypes.h"
#include "MeshSettings.h"
#include "ModelImporter.h"
#include "../Gfx/HdrImage.h"

#include <nlohmann/json.hpp>

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "../../extern/glfw/deps/stb_image_write.h"
#include "stb_image.h"
#include "../../extern/tinyusdz/src/external/tinyexr.h" // SaveEXR; implemented in HdrImage.cpp

#include <algorithm>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>
#include <sstream>

namespace Hephaestus::NativeAssets {
namespace {

namespace fs = std::filesystem;

constexpr char kMeshMagic[4] = {'H', 'M', 'S', 'H'};
constexpr uint32_t kMeshVersion = 1;

template <typename T>
void Put(std::vector<uint8_t>& bytes, const T& value)
{
    const auto* p = reinterpret_cast<const uint8_t*>(&value);
    bytes.insert(bytes.end(), p, p + sizeof(T));
}

template <typename T>
bool Get(const std::vector<uint8_t>& bytes, size_t& at, T& value)
{
    if (at + sizeof(T) > bytes.size()) return false;
    std::memcpy(&value, bytes.data() + at, sizeof(T));
    at += sizeof(T);
    return true;
}

bool ReadBytes(const fs::path& file, std::vector<uint8_t>& out)
{
    std::ifstream in(file, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), {});
    return true;
}

bool WriteBytes(const fs::path& file, const void* data, size_t size)
{
    const fs::path temp = file.string() + ".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
        if (!out) return false;
    }
    std::error_code ec;
    fs::rename(temp, file, ec);
    if (ec) fs::remove(temp, ec);
    return !ec;
}

nlohmann::ordered_json ReadJson(const fs::path& file)
{
    std::ifstream in(file);
    if (!in) return nlohmann::ordered_json::object();
    nlohmann::ordered_json json = nlohmann::ordered_json::parse(in, nullptr, false);
    return json.is_object() ? json : nlohmann::ordered_json::object();
}

bool WriteJson(const fs::path& file, const nlohmann::ordered_json& json)
{
    const std::string text = json.dump(2) + "\n";
    return WriteBytes(file, text.data(), text.size());
}

std::string NewAssetId()
{
    std::random_device device;
    std::mt19937_64 random((static_cast<uint64_t>(device()) << 32) ^ device());
    char text[33];
    std::snprintf(text, sizeof text, "%016llx%016llx", static_cast<unsigned long long>(random()),
                  static_cast<unsigned long long>(random()));
    return text;
}

// The path of `source` as the asset records it: beside the asset, so moving both together keeps it.
std::string RecordedSource(const fs::path& source, const fs::path& asset)
{
    return source.lexically_normal().lexically_relative(asset.parent_path().lexically_normal()).generic_string();
}

std::string Fingerprint(const fs::path& file)
{
    std::error_code ec;
    const auto size = fs::file_size(file, ec);
    const auto time = fs::last_write_time(file, ec);
    return std::to_string(size) + ":" + std::to_string(time.time_since_epoch().count());
}

// The asset's JSON with its identity and source set (ID kept when it already exists).
nlohmann::ordered_json Header(const fs::path& source, const fs::path& asset, const char* schema, const char* importer)
{
    nlohmann::ordered_json json = ReadJson(asset);
    json["schema"] = schema;
    json["version"] = 2;
    if (!json.contains("assetId") || !json["assetId"].is_string() || json["assetId"].get<std::string>().empty()) {
        json["assetId"] = NewAssetId();
    }
    json["source"] = {{"path", RecordedSource(source, asset)}, {"fingerprint", Fingerprint(source)}, {"importer", importer}};
    json["payload"] = PayloadPath(asset).filename().generic_string();
    return json;
}

} // namespace

fs::path PayloadPath(const fs::path& asset)
{
    fs::path p = asset;
    p += ".hedata";
    return p;
}

fs::path NativePathForSource(const fs::path& source)
{
    const AssetType type = AssetTypeFromExtension(source.extension().string());
    const char* ext = type == AssetType::Texture ? kTextureExtension : kMeshExtension;
    fs::path asset = source;
    asset.replace_extension(ext);
    std::error_code ec;
    if (!fs::exists(asset, ec) || SourceOf(asset) == fs::absolute(source, ec).lexically_normal()) return asset;
    std::string suffix = LowerExtension(source);
    if (!suffix.empty()) suffix.erase(0, 1);
    return source.parent_path() / (source.stem().string() + "_" + suffix + ext);
}

fs::path SourceOf(const fs::path& asset)
{
    const nlohmann::ordered_json json = ReadJson(asset);
    if (!json.contains("source") || !json["source"].is_object()) return {};
    const std::string path = json["source"].value("path", std::string());
    if (path.empty()) return {};
    std::error_code ec;
    const fs::path p(path);
    return (p.is_absolute() ? p : fs::absolute(asset.parent_path() / p, ec)).lexically_normal();
}

std::string AssetIdOf(const fs::path& asset)
{
    return ReadJson(asset).value("assetId", std::string());
}

bool SetSource(const fs::path& asset, const fs::path& source)
{
    nlohmann::ordered_json json = ReadJson(asset);
    if (!json.contains("source") || !json["source"].is_object()) return false;
    json["source"]["path"] = RecordedSource(source, asset);
    return WriteJson(asset, json);
}

bool KeepSourceAfterMove(const fs::path& asset, const fs::path& oldAsset)
{
    const nlohmann::ordered_json json = ReadJson(asset);
    if (!json.contains("source") || !json["source"].is_object()) return false;
    const fs::path recorded(json["source"].value("path", std::string()));
    if (recorded.empty()) return false;
    std::error_code ec;
    const fs::path source = recorded.is_absolute() ? recorded : fs::absolute(oldAsset.parent_path() / recorded, ec).lexically_normal();
    return SetSource(asset, source);
}

fs::path FindNativeAssetForSource(const fs::path& source)
{
    std::error_code ec;
    const fs::path wanted = fs::absolute(source, ec).lexically_normal();
    for (const fs::path& candidate : {NativePathForSource(source), [&] {
                                          fs::path p = source;
                                          return p.replace_extension(AssetTypeFromExtension(source.extension().string()) ==
                                                                             AssetType::Texture
                                                                         ? kTextureExtension
                                                                         : kMeshExtension);
                                      }()}) {
        if (fs::exists(candidate, ec) && SourceOf(candidate) == wanted) return candidate;
    }
    return {};
}

std::vector<fs::path> FindNativeAssetsForSourceIn(const fs::path& source, const fs::path& root)
{
    std::vector<fs::path> found;
    std::error_code ec;
    const fs::path wanted = fs::absolute(source, ec).lexically_normal();
    for (auto it = fs::recursive_directory_iterator(root, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (it->is_directory(ec) && (name == ".hephaestus" || name == ".git" || name == "Builds")) {
            it.disable_recursion_pending();
            continue;
        }
        if ((HasNativeExtension(it->path(), kMeshExtension) || HasNativeExtension(it->path(), kTextureExtension)) &&
            SourceOf(it->path()) == wanted) {
            found.push_back(it->path());
        }
    }
    return found;
}

std::vector<uint8_t> EncodeMeshPayload(const MeshData& mesh)
{
    std::vector<uint8_t> bytes;
    bytes.reserve(64 + mesh.vertices.size() * sizeof(Vertex) + mesh.indices.size() * 4);
    bytes.insert(bytes.end(), kMeshMagic, kMeshMagic + 4);
    Put(bytes, kMeshVersion);
    Put(bytes, static_cast<uint32_t>(sizeof(Vertex)));
    Put(bytes, static_cast<uint64_t>(mesh.vertices.size()));
    Put(bytes, static_cast<uint64_t>(mesh.indices.size()));
    Put(bytes, static_cast<uint32_t>(mesh.submeshes.size()));
    Put(bytes, mesh.bounds);
    const auto* v = reinterpret_cast<const uint8_t*>(mesh.vertices.data());
    bytes.insert(bytes.end(), v, v + mesh.vertices.size() * sizeof(Vertex));
    const auto* i = reinterpret_cast<const uint8_t*>(mesh.indices.data());
    bytes.insert(bytes.end(), i, i + mesh.indices.size() * sizeof(uint32_t));
    for (const MeshData::Submesh& s : mesh.submeshes) {
        Put(bytes, s.indexOffset);
        Put(bytes, s.indexCount);
        Put(bytes, static_cast<int32_t>(s.materialSlot));
        Put(bytes, s.bounds);
        Put(bytes, static_cast<uint32_t>(s.name.size()));
        bytes.insert(bytes.end(), s.name.begin(), s.name.end());
    }
    return bytes;
}

bool DecodeMeshPayload(const std::vector<uint8_t>& bytes, MeshData& out)
{
    if (bytes.size() < 4 || std::memcmp(bytes.data(), kMeshMagic, 4) != 0) return false;
    size_t at = 4;
    uint32_t version = 0, vertexSize = 0, submeshCount = 0;
    uint64_t vertexCount = 0, indexCount = 0;
    MeshData mesh;
    if (!Get(bytes, at, version) || version != kMeshVersion || !Get(bytes, at, vertexSize) || vertexSize != sizeof(Vertex) ||
        !Get(bytes, at, vertexCount) || !Get(bytes, at, indexCount) || !Get(bytes, at, submeshCount) ||
        !Get(bytes, at, mesh.bounds)) {
        return false;
    }
    const uint64_t geometry = vertexCount * sizeof(Vertex) + indexCount * sizeof(uint32_t);
    if (geometry > bytes.size() - at) return false;
    mesh.vertices.resize(static_cast<size_t>(vertexCount));
    std::memcpy(mesh.vertices.data(), bytes.data() + at, mesh.vertices.size() * sizeof(Vertex));
    at += mesh.vertices.size() * sizeof(Vertex);
    mesh.indices.resize(static_cast<size_t>(indexCount));
    std::memcpy(mesh.indices.data(), bytes.data() + at, mesh.indices.size() * sizeof(uint32_t));
    at += mesh.indices.size() * sizeof(uint32_t);
    for (uint32_t n = 0; n < submeshCount; ++n) {
        MeshData::Submesh s;
        int32_t slot = 0;
        uint32_t nameLength = 0;
        if (!Get(bytes, at, s.indexOffset) || !Get(bytes, at, s.indexCount) || !Get(bytes, at, slot) || !Get(bytes, at, s.bounds) ||
            !Get(bytes, at, nameLength) || nameLength > bytes.size() - at) {
            return false;
        }
        s.materialSlot = slot;
        s.name.assign(reinterpret_cast<const char*>(bytes.data() + at), nameLength);
        at += nameLength;
        if (static_cast<uint64_t>(s.indexOffset) + s.indexCount > indexCount) return false;
        mesh.submeshes.push_back(std::move(s));
    }
    for (uint32_t index : mesh.indices) {
        if (index >= vertexCount) return false;
    }
    if (at != bytes.size()) return false;
    out = std::move(mesh);
    return true;
}

bool ImportMesh(const fs::path& source, const fs::path& asset, std::string& error)
{
    MeshData mesh;
    if (!ModelImporter::LoadModel(source, mesh, error)) return false;
    if (mesh.vertices.empty() || mesh.indices.empty()) {
        error = "no geometry in " + source.string();
        return false;
    }
    std::error_code ec;
    const bool fresh = !fs::exists(asset, ec);
    nlohmann::ordered_json json = Header(source, asset, "HephaestusMesh", "ModelImporter@1");
    if (fresh) {
        // A legacy settings file's default materials and Optimise settings carry over; it is left in place.
        const nlohmann::ordered_json legacy = ReadJson(fs::path(source.string() + ".hpmesh"));
        for (const auto& [key, value] : legacy.items()) {
            if (key != "schema") json[key] = value;
        }
    }
    const std::vector<uint8_t> payload = EncodeMeshPayload(mesh);
    if (!WriteBytes(PayloadPath(asset), payload.data(), payload.size()) || !WriteJson(asset, json)) {
        error = "could not write " + asset.string();
        return false;
    }
    return true;
}

bool LoadMesh(const fs::path& asset, MeshData& out, std::string& error)
{
    std::vector<uint8_t> bytes;
    if (!ReadBytes(PayloadPath(asset), bytes)) {
        error = "missing mesh data " + PayloadPath(asset).string();
        return false;
    }
    if (!DecodeMeshPayload(bytes, out)) {
        error = "unreadable mesh data " + PayloadPath(asset).string();
        return false;
    }
    return true;
}

bool ImportTexture(const fs::path& source, const fs::path& asset, std::string& error)
{
    std::error_code ec;
    const bool fresh = !fs::exists(asset, ec);
    const bool hdr = IsHdrImageExtension(source.extension().string());
    const fs::path payload = PayloadPath(asset);
    const fs::path temp = payload.string() + ".tmp";
    if (hdr) {
        std::vector<float> pixels;
        int w = 0, h = 0;
        if (!LoadHdrImageRgba(source.string(), pixels, w, h)) {
            error = "cannot read " + source.string();
            return false;
        }
        // LoadHdrImageRgba gives the bottom row first; EXR stores the top row first.
        const size_t row = static_cast<size_t>(w) * 4;
        std::vector<float> top(pixels.size());
        for (int y = 0; y < h; ++y) std::memcpy(&top[row * y], &pixels[row * (h - 1 - y)], row * sizeof(float));
        const char* exrError = nullptr;
        if (SaveEXR(top.data(), w, h, 4, 0 /* half */, temp.string().c_str(), &exrError) != TINYEXR_SUCCESS) {
            error = std::string("cannot write ") + temp.string() + (exrError ? std::string(": ") + exrError : std::string());
            if (exrError) FreeEXRErrorMessage(exrError);
            return false;
        }
    } else {
        int w = 0, h = 0, channels = 0;
        stbi_uc* pixels = stbi_load(source.string().c_str(), &w, &h, &channels, 0);
        if (!pixels) {
            error = "cannot read " + source.string();
            return false;
        }
        const bool written = stbi_write_png(temp.string().c_str(), w, h, channels, pixels, w * channels) != 0;
        stbi_image_free(pixels);
        if (!written) {
            error = "cannot write " + temp.string();
            return false;
        }
    }
    fs::rename(temp, payload, ec);
    if (ec) {
        error = "cannot write " + payload.string() + ": " + ec.message();
        return false;
    }
    nlohmann::ordered_json json = Header(source, asset, "HephaestusTexture", "TextureImporter@1");
    json["hdr"] = hdr;
    if (fresh) {
        // A legacy `.hptex` beside the source carries over.
        const TextureSettings legacy = LoadTextureSettings(source);
        json["usage"] = TextureUsageName(legacy.usage);
        json["quality"] = TextureQualityName(legacy.quality);
        json["maxSize"] = legacy.maxSize;
    }
    if (!WriteJson(asset, json)) {
        error = "cannot write " + asset.string();
        return false;
    }
    return true;
}

fs::path TextureImagePath(const fs::path& path)
{
    return HasNativeExtension(path, kTextureExtension) ? PayloadPath(path) : path;
}

bool TextureIsHdr(const fs::path& asset)
{
    return HasNativeExtension(asset, kTextureExtension) && ReadJson(asset).value("hdr", false);
}

fs::path PreferNativeAsset(const fs::path& path)
{
    if (HasNativeExtension(path, kMeshExtension) || HasNativeExtension(path, kTextureExtension)) return path;
    const AssetType type = AssetTypeFromExtension(path.extension().string());
    if (type != AssetType::StaticMesh && type != AssetType::Texture) return path;
    const fs::path native = FindNativeAssetForSource(path);
    return native.empty() ? path : native;
}

} // namespace Hephaestus::NativeAssets
