#include "AssetAutoImport.h"

#include "AssetTypes.h"
#include "FbxDocument.h"
#include "MeshSettings.h"
#include "ModelImporter.h"
#include "ModelMaterialImport.h"
#include "NativeAssets.h"
#include "TextureFormat.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <fstream>

namespace Hephaestus {
namespace {

namespace fs = std::filesystem;

std::string Lower(std::string text)
{
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

std::string Fingerprint(const fs::path& file)
{
    std::error_code ec;
    const auto size = fs::file_size(file, ec);
    if (ec) return {};
    const auto time = fs::last_write_time(file, ec);
    return std::to_string(size) + ":" + std::to_string(time.time_since_epoch().count());
}

bool IsMesh(const fs::path& file)
{
    return AssetTypeFromExtension(file.extension().string()) == AssetType::StaticMesh && ModelImporter::IsSupportedExtension(file) &&
           !HasNativeExtension(file, NativeAssets::kMeshExtension);
}

bool IsImage(const fs::path& file)
{
    return AssetTypeFromExtension(file.extension().string()) == AssetType::Texture && LowerExtension(file) != ".dds" &&
           !HasNativeExtension(file, NativeAssets::kTextureExtension);
}

nlohmann::json ReadJson(const fs::path& file)
{
    std::ifstream in(file);
    if (!in) return nlohmann::json::object();
    nlohmann::json json = nlohmann::json::parse(in, nullptr, false);
    return json.is_object() ? json : nlohmann::json::object();
}

// A legacy settings sidecar beside an imported source (written again by a tool or game module): its settings go into
// the asset and the sidecar is removed. Returns whether there was one.
bool FoldLegacySidecar(const fs::path& source, const fs::path& asset)
{
    std::error_code ec;
    const fs::path mesh = source.string() + ".hpmesh";
    if (HasNativeExtension(asset, NativeAssets::kMeshExtension) && fs::exists(mesh, ec)) {
        nlohmann::ordered_json target;
        {
            std::ifstream in(asset);
            target = nlohmann::ordered_json::parse(in, nullptr, false);
        }
        if (!target.is_object()) return false;
        const nlohmann::json legacy = ReadJson(mesh);
        for (const auto& [key, value] : legacy.items()) {
            if (key != "schema") target[key] = value;
        }
        std::ofstream(asset, std::ios::trunc) << target.dump(2) << "\n";
        fs::remove(mesh, ec);
        return true;
    }
    if (HasNativeExtension(asset, NativeAssets::kTextureExtension) && fs::exists(TextureSettingsPath(source), ec)) {
        SaveTextureSettings(asset, LoadTextureSettings(source));
        fs::remove(TextureSettingsPath(source), ec);
        return true;
    }
    return false;
}

} // namespace

bool WriteModelMaterials(const fs::path& projectRoot, const fs::path& model, const fs::path& asset, std::string& error)
{
    const std::string ext = LowerExtension(model);
    MeshData mesh;
    std::vector<int> slots;
    std::vector<SourceMaterial> gltfMaterials;
    std::vector<FbxMaterialInfo> fbxMaterials;
    const bool gltf = ext == ".gltf" || ext == ".glb";
    if (gltf) {
        if (!ModelImporter::LoadGLTF(model, mesh, error, &slots) || !ReadGltfMaterials(model, gltfMaterials, error)) return false;
    } else if (ext == ".fbx") {
        if (!ModelImporter::LoadModel(model, mesh, error) || !ReadFbxMaterials(model, fbxMaterials, error)) return false;
    } else {
        return true; // OBJ and others carry no materials the engine reads
    }
    MaterialAssetWriter writer(projectRoot, model.parent_path() / "Materials");
    writer.SetNativeInPlace(true);
    const std::string modelStem = model.stem().string();
    std::map<std::string, std::string> written;
    std::vector<std::string> applied;
    const size_t slotCount = std::max<size_t>(mesh.submeshes.size(), 1);
    for (size_t s = 0; s < slotCount; ++s) {
        SourceMaterial material;
        if (gltf) {
            const int index = s < slots.size() ? slots[s] : -1;
            if (index >= 0 && index < static_cast<int>(gltfMaterials.size())) material = gltfMaterials[static_cast<size_t>(index)];
        } else if (s < mesh.submeshes.size()) {
            const auto found = std::find_if(fbxMaterials.begin(), fbxMaterials.end(),
                                            [&](const FbxMaterialInfo& m) { return m.name == mesh.submeshes[s].name; });
            if (found != fbxMaterials.end()) material = SourceMaterialFromFbx(*found);
        }
        if (material.name.empty()) {
            material.name = s < mesh.submeshes.size() && !mesh.submeshes[s].name.empty() ? mesh.submeshes[s].name : modelStem;
        }
        if (const auto done = written.find(material.name); done != written.end()) {
            applied.push_back(done->second);
            continue;
        }
        std::string materialError;
        const std::string path = writer.Write(material, SanitizeAssetName(modelStem + "_" + material.name), materialError);
        if (path.empty()) {
            error = materialError;
            return false;
        }
        written[material.name] = path;
        applied.push_back(path);
    }
    return MeshSettings::SaveDefaultMaterials(asset, applied, error);
}

AssetAutoImport::AssetAutoImport(fs::path projectRoot) : m_root(std::move(projectRoot))
{
    LoadFailures();
    m_thread = std::thread([this] { Worker(); });
}

AssetAutoImport::~AssetAutoImport()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_running = false;
        m_queue.clear();
    }
    m_wake.notify_all();
    if (m_thread.joinable()) m_thread.join();
}

void AssetAutoImport::SetExtraImporters(std::vector<ExtraImporter> importers)
{
    m_extra = std::move(importers);
}

fs::path AssetAutoImport::FailuresPath(const fs::path& projectRoot)
{
    return projectRoot / ".hephaestus" / "import_failures.json";
}

void AssetAutoImport::LoadFailures()
{
    const nlohmann::json failures = ReadJson(FailuresPath(m_root)); // kept alive: items() refers into it
    for (const auto& [source, fingerprint] : failures.items()) {
        if (fingerprint.is_string()) m_failed[source] = fingerprint.get<std::string>();
    }
}

void AssetAutoImport::SaveFailures()
{
    nlohmann::json json = nlohmann::json::object();
    for (const auto& [source, fingerprint] : m_failed) json[source] = fingerprint;
    std::error_code ec;
    fs::create_directories(FailuresPath(m_root).parent_path(), ec);
    std::ofstream(FailuresPath(m_root), std::ios::trunc) << json.dump(2);
}

void AssetAutoImport::Request(const fs::path& source)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    const std::string key = fs::absolute(source).lexically_normal().generic_string();
    if (!m_pending.insert(key).second) return;
    m_queue.push_back({fs::absolute(source).lexically_normal(), fs::exists(NativeAssets::FindNativeAssetForSource(source))});
    m_wake.notify_one();
}

bool AssetAutoImport::Busy() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return !m_pending.empty();
}

std::vector<AutoImportEvent> AssetAutoImport::Poll()
{
    const auto now = std::chrono::steady_clock::now();
    std::error_code ec;
    // Native assets first, so a source whose asset was moved or renamed is still known as imported.
    std::map<std::string, fs::path> assetFor; // source (generic, lowercase) -> asset
    std::vector<fs::path> sources;
    const fs::path assets = m_root / "assets";
    for (auto it = fs::recursive_directory_iterator(assets, fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
        const std::string name = it->path().filename().string();
        if (it->is_directory(ec)) {
            if (name == ".source" || (!name.empty() && name[0] == '.')) it.disable_recursion_pending(); // characters' own sources
            continue;
        }
        if (!it->is_regular_file(ec)) continue;
        if (HasNativeExtension(it->path(), NativeAssets::kMeshExtension) || HasNativeExtension(it->path(), NativeAssets::kTextureExtension)) {
            const fs::path source = NativeAssets::SourceOf(it->path());
            if (!source.empty()) assetFor[Lower(source.generic_string())] = it->path();
            continue;
        }
        const std::string ext = LowerExtension(it->path());
        const bool extra = std::any_of(m_extra.begin(), m_extra.end(), [&](const ExtraImporter& i) { return i.extensions.count(ext) > 0; });
        if (IsMesh(it->path()) || IsImage(it->path()) || extra) sources.push_back(fs::absolute(it->path()).lexically_normal());
    }
    bool failuresChanged = false;
    for (const fs::path& source : sources) {
        const std::string key = source.generic_string();
        const std::string fingerprint = Fingerprint(source);
        if (fingerprint.empty()) continue;
        Seen& seen = m_seen[key];
        if (seen.fingerprint != fingerprint) { // new or still changing: wait for it to settle
            seen = {fingerprint, now};
            continue;
        }
        if (now - seen.since < m_stability) continue;
        const std::string portable = source.lexically_relative(m_root).generic_string();
        if (const auto failed = m_failed.find(portable); failed != m_failed.end()) {
            if (failed->second == fingerprint) continue; // failed before and unchanged
            m_failed.erase(failed);
            failuresChanged = true;
        }
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            if (m_pending.count(key)) continue;
        }
        const auto asset = assetFor.find(Lower(key));
        const std::string ext = LowerExtension(source);
        if (asset == assetFor.end() && !IsMesh(source) && !IsImage(source)) {
            // A plugin's format: its importer runs here, on the editor's thread, once per version of the file.
            if (m_handled[key] == fingerprint) continue;
            m_handled[key] = fingerprint;
            for (const ExtraImporter& importer : m_extra) {
                if (!importer.extensions.count(ext)) continue;
                const bool ok = importer.import(source, source.parent_path());
                std::lock_guard<std::mutex> lock(m_mutex);
                m_done.push_back({source, {}, ok, false, ok ? "imported by " + importer.id : importer.id + " could not import it"});
                break;
            }
            continue;
        }
        bool queue = asset == assetFor.end();
        bool reimport = false;
        if (!queue) {
            const nlohmann::json json = ReadJson(asset->second);
            const std::string recorded = json.contains("source") && json["source"].is_object()
                ? json["source"].value("fingerprint", std::string()) : std::string();
            reimport = recorded != fingerprint;
            queue = reimport || fs::exists(source.string() + ".hpmesh", ec) || fs::exists(TextureSettingsPath(source), ec);
        }
        if (!queue) continue;
        std::lock_guard<std::mutex> lock(m_mutex);
        m_pending.insert(key);
        // Images before models, so a model's materials find its textures' assets.
        Job job{source, reimport};
        if (IsImage(source)) m_queue.push_front(job); else m_queue.push_back(job);
        m_wake.notify_one();
    }
    std::vector<AutoImportEvent> done;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        done.swap(m_done);
    }
    for (const AutoImportEvent& event : done) {
        const std::string portable = event.source.lexically_relative(m_root).generic_string();
        if (!event.success && !event.asset.empty()) {
            m_failed[portable] = Fingerprint(event.source);
            failuresChanged = true;
        }
    }
    if (failuresChanged) SaveFailures();
    return done;
}

void AssetAutoImport::Worker()
{
    for (;;) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_wake.wait(lock, [&] { return !m_running || !m_queue.empty(); });
            if (!m_running) return;
            job = m_queue.front();
            m_queue.pop_front();
        }
        AutoImportEvent event = Run(job);
        std::lock_guard<std::mutex> lock(m_mutex);
        m_pending.erase(job.source.generic_string());
        m_done.push_back(std::move(event));
    }
}

AutoImportEvent AssetAutoImport::Run(const Job& job)
{
    AutoImportEvent event;
    event.source = job.source;
    event.reimport = job.reimport;
    const bool mesh = IsMesh(job.source);
    fs::path asset = NativeAssets::FindNativeAssetForSource(job.source);
    if (asset.empty()) {
        for (const fs::path& found : NativeAssets::FindNativeAssetsForSourceIn(job.source, m_root / "assets")) asset = found;
    }
    const bool fresh = asset.empty();
    if (fresh) asset = NativeAssets::NativePathForSource(job.source);
    event.asset = asset; // also marks a failure as this source's (recorded, not retried until it changes)
    std::error_code ec;
    const bool changed = fresh || NativeAssets::SourceOf(asset) != job.source ||
                         ReadJson(asset).value("source", nlohmann::json::object()).value("fingerprint", std::string()) !=
                             Fingerprint(job.source);
    if (changed) {
        std::string error;
        if (!(mesh ? NativeAssets::ImportMesh(job.source, asset, error) : NativeAssets::ImportTexture(job.source, asset, error))) {
            event.message = error;
            return event;
        }
        if (mesh && fresh && !fs::exists(job.source.string() + ".hpmesh", ec)) {
            std::string materialError;
            if (!WriteModelMaterials(m_root, job.source, asset, materialError)) {
                event.message = "imported; its materials could not be read: " + materialError;
            }
        }
    }
    const bool folded = FoldLegacySidecar(job.source, asset);
    event.success = true;
    if (event.message.empty()) {
        event.message = !changed ? "settings updated" : fresh ? "imported" : "reimported";
        if (folded && changed) event.message += ", settings updated";
    }
    return event;
}

} // namespace Hephaestus
