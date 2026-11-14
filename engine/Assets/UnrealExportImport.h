/**
 * @file UnrealExportImport.h
 * @brief Imports a folder written by the Hephaestus Bridge Unreal Editor plugin: textures, materials and static
 *        meshes keyed by their Unreal paths, updated in place on re-import without touching files the user edited.
 */

#pragma once

#include <filesystem>
#include <string>

namespace Hephaestus {

struct AssetIntakeResult;

namespace UnrealExportImport {

inline constexpr const char* kManifestFile = "hephaestus-export.json";
inline constexpr const char* kImportRoot = "assets/Imported/Unreal";

/// True when folder holds a Hephaestus Bridge export manifest.
bool IsExport(const std::filesystem::path& folder);

/// Imports the export into <project>/assets/Imported/Unreal/<Unreal path>. An asset already there is replaced only
/// when the file is still exactly what the last import wrote; otherwise it is kept and a warning says so.
bool Import(const std::filesystem::path& projectRoot, const std::filesystem::path& exportFolder,
            AssetIntakeResult& outResult, std::string& outError);

} // namespace UnrealExportImport
} // namespace Hephaestus
