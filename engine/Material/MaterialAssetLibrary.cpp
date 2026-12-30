#include "MaterialAssetLibrary.h"

#include "../Assets/CompiledMaterialShader.h"

#include <iostream>

namespace Hephaestus {

MaterialAssetLibrary::MaterialAssetLibrary(std::shared_ptr<MaterialStore> store) : m_store(std::move(store)) {}

MaterialAssetLibrary::~MaterialAssetLibrary() { Clear(); }

void MaterialAssetLibrary::SetCompatibilityTarget(const RendererProfile& renderer, std::optional<DeviceProfile> device,
                                                  MaterialCompatibilityPolicy policy)
{
    m_renderer = renderer;
    m_device = std::move(device);
    m_policy = policy;
    for (const auto& [key, asset] : m_assets) evaluate(*asset, false);
}

void MaterialAssetLibrary::evaluate(Asset& asset, bool keepUnchanged)
{
    MaterialCompatibilityRequest request;
    request.material = &asset.universal;
    request.graph = asset.graph.ir.get();
    request.renderer = &m_renderer;
    request.device = m_device ? &*m_device : nullptr;
    request.policy = m_policy;
    request.graphNeedsProgram = asset.graph.needsProgram;
    request.programAvailable = asset.shaderTime != std::filesystem::file_time_type{};
    const uint64_t key = CompatibilityInputKey(request);
    if (keepUnchanged && key == asset.compatibilityKey) {
        ++m_evaluations.kept;
        return;
    }
    asset.compatibilityKey = key;
    ++m_evaluations.evaluated;
    asset.compatibility = EvaluateMaterialCompatibility(request);
    if (asset.compatibility.level >= CompatibilityLevel::OptionalDisabled &&
        asset.compatibility.level != CompatibilityLevel::Unverified) {
        std::cerr << "[MaterialCompatibility] " << asset.path.generic_string() << ": "
                  << CompatibilityLevelName(asset.compatibility.level) << " on " << m_renderer.name << "\n"
                  << DescribeCompatibility(asset.compatibility);
    }
}

void MaterialAssetLibrary::Clear()
{
    for (const auto& [key, asset] : m_assets) m_store->Destroy(asset->id);
    m_assets.clear();
    m_failed.clear();
    m_byId.clear();
}

const MaterialAssetLibrary::Asset* MaterialAssetLibrary::Load(const std::string& materialPath, LoadResult* result)
{
    namespace fs = std::filesystem;
    LoadResult ignored;
    LoadResult& outcome = result ? *result : ignored;
    outcome = LoadResult::Missing;
    const fs::path path = ResolveMaterialAssetPath(m_projectRoot, materialPath);
    const std::string key = path.generic_string();

    std::error_code timeError;
    const fs::file_time_type fileTime = fs::exists(path, timeError) ? fs::last_write_time(path, timeError)
                                                                    : fs::file_time_type{};
    if (timeError) return nullptr;
    const fs::path shaderPath = CompiledMaterialShaderPath(path);
    std::error_code shaderError;
    const fs::file_time_type shaderTime = fs::exists(shaderPath, shaderError)
                                              ? fs::last_write_time(shaderPath, shaderError)
                                              : fs::file_time_type{};

    const auto known = m_assets.find(key);
    if (known != m_assets.end() && known->second->fileTime == fileTime && known->second->shaderTime == shaderTime) {
        outcome = LoadResult::Unchanged;
        return known->second.get();
    }
    if (const auto failed = m_failed.find(key); failed != m_failed.end()) {
        if (failed->second == fileTime) return nullptr;
        m_failed.erase(failed);
    }

    MaterialAssetDocument document;
    std::string error;
    if (!ReadMaterialAsset(path, document, error)) {
        std::cerr << "[MaterialAssets] " << key << ": " << error << "\n";
        m_failed[key] = fileTime;
        return nullptr;
    }
    for (const std::string& warning : document.warnings) {
        std::cerr << "[MaterialAssets] " << key << ": " << warning << "\n";
    }

    // Lowered once per file version, beside the values it is derived from; never per frame.
    std::vector<std::string> lowering;
    LoweredMaterialGraph graph;
    UniversalMaterial universal = LowerMaterialAsset(document, &lowering, &graph);

    Asset* asset;
    if (known == m_assets.end()) {
        asset = m_assets.emplace(key, std::make_unique<Asset>()).first->second.get();
        asset->values = std::move(document.material);
        asset->id = m_store->Create(MaterialKind::Asset, &asset->values);
        m_byId[asset->id] = asset;
        outcome = LoadResult::Loaded;
    } else {
        asset = known->second.get();
        asset->values = std::move(document.material);
        m_store->Changed(asset->id, &asset->values);
        outcome = LoadResult::Reloaded;
    }
    asset->path = path;
    asset->name = std::move(document.name);
    asset->fileTime = fileTime;
    asset->shaderTime = shaderTime;
    asset->universal = std::move(universal);
    asset->loweringDiagnostics = std::move(lowering);
    asset->graph = std::move(graph);
    evaluate(*asset, outcome == LoadResult::Reloaded);
    return asset;
}

const MaterialAssetLibrary::Asset* MaterialAssetLibrary::Find(MaterialId id) const
{
    const auto it = m_byId.find(id);
    return it != m_byId.end() ? it->second : nullptr;
}

} // namespace Hephaestus
