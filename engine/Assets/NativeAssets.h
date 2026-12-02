#pragma once

/**
 * @file NativeAssets.h
 * @brief Native mesh and texture assets. A `.hemesh` or `.hetexture` is a small JSON file (its ID, where it was
 *        imported from, its settings) beside a `<asset>.hedata` payload holding the imported data: the mesh's geometry
 *        as the engine uses it, or the texture's image stored losslessly (PNG, or EXR when it is HDR). The asset works
 *        without its source and with the derived-data cache cleared; the source is needed only to import it again.
 *        Meshes keep the settings `.hpmesh` sidecars held (MeshSettings reads both), textures those `.hptex` held.
 */

#include "MeshAsset.h"
#include "TextureFormat.h"

#include <filesystem>
#include <string>

namespace Hephaestus::NativeAssets {

inline constexpr const char* kMeshExtension = ".hemesh";
inline constexpr const char* kTextureExtension = ".hetexture";

/// `<asset>.hedata`, beside the asset.
std::filesystem::path PayloadPath(const std::filesystem::path& asset);

/// The native asset made for a source file beside it: `Crate.fbx` -> `Crate.hemesh`, `Hull.png` -> `Hull.hetexture`.
/// When that name belongs to another source (Crate.fbx beside Crate.glb), `Crate_glb.hemesh`.
std::filesystem::path NativePathForSource(const std::filesystem::path& source);
/// The native asset beside `source` that was imported from it (under the name importing gives it), or empty. Quick:
/// used on every load.
std::filesystem::path FindNativeAssetForSource(const std::filesystem::path& source);
/// Every native asset under `root` imported from `source`, wherever it was moved or renamed to (a full scan).
std::vector<std::filesystem::path> FindNativeAssetsForSourceIn(const std::filesystem::path& source, const std::filesystem::path& root);

/// The source a native asset was imported from (absolute; it may no longer exist), or empty.
std::filesystem::path SourceOf(const std::filesystem::path& asset);
std::string AssetIdOf(const std::filesystem::path& asset);
/// Points an asset at its source in a new place (the source was moved).
bool SetSource(const std::filesystem::path& asset, const std::filesystem::path& source);
/// After an asset moved from `oldAsset` to `asset` (its source did not): keeps it pointing at the same source file.
bool KeepSourceAfterMove(const std::filesystem::path& asset, const std::filesystem::path& oldAsset);

/// The binary payload of a mesh: every vertex, index and submesh, and the bounds. Versioned; checked when read.
std::vector<uint8_t> EncodeMeshPayload(const MeshData& mesh);
bool DecodeMeshPayload(const std::vector<uint8_t>& bytes, MeshData& out);

/// Imports `source` (any model ModelImporter reads) into `asset` (.hemesh): payload, ID (kept when the asset exists,
/// so references and settings survive a reimport), source, and the settings of a legacy `<source>.hpmesh` when there
/// is one and the asset is new.
bool ImportMesh(const std::filesystem::path& source, const std::filesystem::path& asset, std::string& error);
/// A `.hemesh`'s geometry, from its payload.
bool LoadMesh(const std::filesystem::path& asset, MeshData& out, std::string& error);

/// Imports `source` (any image the engine reads, HDR included) into `asset` (.hetexture): the image stored losslessly,
/// ID kept on reimport, and the settings of a legacy `.hptex` when the asset is new.
bool ImportTexture(const std::filesystem::path& source, const std::filesystem::path& asset, std::string& error);
/// The file holding a texture's pixels: a `.hetexture`'s payload, else `path` itself (a source image).
std::filesystem::path TextureImagePath(const std::filesystem::path& path);
/// Whether a `.hetexture`'s image is HDR (its payload is EXR).
bool TextureIsHdr(const std::filesystem::path& asset);

/// A model or image path as the engine should use it: the native asset imported from it when one sits beside it,
/// else the path unchanged. Legacy references to sources find their native asset this way.
std::filesystem::path PreferNativeAsset(const std::filesystem::path& path);

} // namespace Hephaestus::NativeAssets
