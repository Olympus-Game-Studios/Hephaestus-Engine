#pragma once

// The one reader and writer of `.hematerial` material assets: file format, format versions, default values (those
// of MaterialComponent), type checks and diagnostics. The editor, the renderers, automation and tools read material
// files only through it (docs/universal-rendering/UNIVERSAL_MATERIALS_A4.md).

#include "../Scene/Components.h"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <string>
#include <vector>

namespace Hephaestus {

/// Newest `.hematerial` format this build reads. Files without "formatVersion" are version 1: every file written
/// before A4. A newer file is refused rather than read in part, so saving it cannot drop what this build ignores.
inline constexpr int kMaterialAssetFormatVersion = 1;

struct MaterialAssetDocument {
    std::string name;           ///< "name", or the file stem
    MaterialComponent material; ///< the surface values; MaterialComponent's defaults for keys that are absent
    int formatVersion = 1;
    /// The file as read, unknown keys and the node graph included, so a resave keeps what this build does not edit.
    nlohmann::json root = nlohmann::json::object();
    /// Recoverable problems: keys ignored because of their type, values out of their encoding range.
    std::vector<std::string> warnings;

    /// The authored node graph ("graph"), or null. The graph model that interprets it is the editor's.
    const nlohmann::json* Graph() const;
};

/// Reads a material document from parsed JSON. False (with error) when root is not an object or its format is newer
/// than this build reads; individual keys of the wrong type are skipped with a warning and keep their default.
bool ParseMaterialAsset(nlohmann::json root, MaterialAssetDocument& out, std::string& error);
/// ParseMaterialAsset on a file. name defaults to the file stem.
bool ReadMaterialAsset(const std::filesystem::path& path, MaterialAssetDocument& out, std::string& error);

/// Whether the material format defines this top-level key: name, formatVersion, every surface value, "graph",
/// "extensions" (A4.3) and "compatibility" (A4.6). Other keys are kept on resave and in UniversalMaterial::preserved.
bool IsMaterialAssetKey(const std::string& key);

/// Writes name and every surface value into root, keeping its other keys. Texture paths are written as portable keys.
void StoreMaterialAssetValues(const MaterialComponent& material, const std::string& name, nlohmann::json& root);
/// Writes root (two-space indented, trailing newline) to path.
bool WriteMaterialAssetFile(const std::filesystem::path& path, const nlohmann::json& root, std::string& error);

/// The file a material path names: an absolute path as it is; a relative one under projectRoot/assets, else under
/// projectRoot, else as it is (lexically normalized in every case).
std::filesystem::path ResolveMaterialAssetPath(const std::string& projectRoot, const std::string& materialPath);

} // namespace Hephaestus
