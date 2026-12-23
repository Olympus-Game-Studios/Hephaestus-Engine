#pragma once

// Loaded `.hematerial` assets with their MaterialIds (A4.1/A4.2): resolves material paths against the project,
// reads files through the shared reader (MaterialAsset.h), reloads them in place when they change on disk and keeps
// each asset's id across reloads. Renderer-independent; a renderer keeps only what it derives (GPU data, programs).

#include "MaterialAsset.h"
#include "MaterialCompatibility.h"
#include "MaterialStore.h"
#include "UniversalMaterial.h"

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace Hephaestus {

class MaterialAssetLibrary {
public:
    struct Asset {
        MaterialId id;
        std::filesystem::path path; ///< resolved file
        std::string name;
        MaterialComponent values;
        std::filesystem::file_time_type fileTime{};
        /// The compiled graph beside it (`<name>.hemshader`), a derived product whose change also reloads the asset.
        std::filesystem::file_time_type shaderTime{};
        /// The asset's renderer-independent semantics (A4.3), lowered from the same file version as values. Its
        /// revision is the id's: it changes exactly when values do.
        UniversalMaterial universal;
        std::vector<std::string> loweringDiagnostics; ///< what lowering kept without interpreting (not logged)
        LoweredMaterialGraph graph; ///< its graph's IR (A4.6), lowered with universal; ir null without a graph
        /// Compatibility with the library's target renderer (SetCompatibilityTarget), evaluated when the asset loads
        /// or the target changes: never per frame. Anything short of compatible is logged once per evaluation. A
        /// reload whose CompatibilityInputKey is unchanged (a colour, roughness or parameter value edit) keeps it.
        MaterialCompatibility compatibility;
        uint64_t compatibilityKey = 0;
    };
    /// Since construction: compatibility evaluations run, and reloads that kept their result.
    struct EvaluationStats {
        uint64_t evaluated = 0;
        uint64_t kept = 0;
    };
    enum class LoadResult { Unchanged, Loaded, Reloaded, Missing };

    explicit MaterialAssetLibrary(std::shared_ptr<MaterialStore> store);
    ~MaterialAssetLibrary();
    MaterialAssetLibrary(const MaterialAssetLibrary&) = delete;
    MaterialAssetLibrary& operator=(const MaterialAssetLibrary&) = delete;

    /// Relative material paths resolve under this folder (ResolveMaterialAssetPath).
    void SetProjectRoot(std::string projectRoot) { m_projectRoot = std::move(projectRoot); }

    /// The renderer, device and project configuration assets are evaluated against (Standard, no device and the
    /// default policy until set). Changing it re-evaluates every loaded asset, which is an event, not frame work.
    void SetCompatibilityTarget(const RendererProfile& renderer, std::optional<DeviceProfile> device,
                                MaterialCompatibilityPolicy policy);

    /**
     * The asset a material path names, read the first time and read again whenever its file or compiled shader
     * changed since. A reload updates the asset in place: same id, new revision. Null when the file does not exist or
     * cannot be read (logged once per file version). Assets are kept until Clear or destruction, so values and
     * ids handed out stay valid even if the file is deleted; a deleted file only makes Load return null.
     */
    const Asset* Load(const std::string& materialPath, LoadResult* result = nullptr);
    const Asset* Find(MaterialId id) const;
    size_t Count() const { return m_assets.size(); }
    const EvaluationStats& GetEvaluationStats() const { return m_evaluations; }
    /// Forgets every asset and destroys its id (renderer shutdown); the next Load reads files again.
    void Clear();

private:
    /// keepUnchanged: skip the evaluation when the asset's inputs have the key of its current result.
    void evaluate(Asset& asset, bool keepUnchanged);

    std::shared_ptr<MaterialStore> m_store;
    std::string m_projectRoot;
    RendererProfile m_renderer = StandardRendererProfile(); ///< a copy: callers may pass temporaries
    std::optional<DeviceProfile> m_device;
    MaterialCompatibilityPolicy m_policy;
    std::unordered_map<std::string, std::unique_ptr<Asset>> m_assets;        ///< by resolved path; stable addresses
    std::unordered_map<std::string, std::filesystem::file_time_type> m_failed; ///< unreadable files by resolved path
    std::unordered_map<MaterialId, Asset*, MaterialIdHash> m_byId;
    EvaluationStats m_evaluations;
};

} // namespace Hephaestus
