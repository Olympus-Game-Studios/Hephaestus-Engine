#pragma once

/**
 * @file TextureBuild.h
 * @brief Preparing textures for the GPU in the editor and when a game is built: mip levels made from the source
 *        (in the right colour space, normals renormalised), then block compression chosen by use (BC7 colour, BC5
 *        tangent normals, BC4 grey masks, BC7 other data and object-space normals, BC6H HDR) with AMD Compressonator's
 *        CMP_Core. The source file is never changed. Not linked into packaged games: they load what was prepared.
 */

#include "TextureFormat.h"

class DerivedDataCache;

namespace Hephaestus {

/// Mips and compression for `source` as `usage` (TextureUsage::Automatic means Colour).
bool BuildPreparedTexture(const std::filesystem::path& source, TextureUsage usage, const TextureSettings& settings,
                          PreparedTexture& out, std::string& error);

/// From the cache when it has this source, usage and settings, else built (and stored when `writable`). The usage
/// is resolved here (settings file included).
bool PrepareTexture(const std::filesystem::path& source, TextureUsage requested, DerivedDataCache* cache, bool writable,
                    PreparedTexture& out, std::string& error, bool* fromCache = nullptr);

/// The build's step for one texture (BuildRequest::prepareTexture): `source` prepared for `usage` (a TextureUsage
/// name) with the project's derived data, written beside its package copy `staged` (PackagedTexturePath).
bool CookPackagedTexture(const std::filesystem::path& source, const std::string& usage, const std::filesystem::path& projectRoot,
                         const std::filesystem::path& staged, std::string& error);

struct EnvironmentResources;

/// An environment built uncompressed (half floats) as BC6H: the sky and every reflection level (an EnvironmentCompressor).
bool CompressEnvironmentResources(EnvironmentResources& resources, std::string& error);

/// The build's step for one HDRI: its compressed environment for every quality profile the project ships (CompressedEnvironmentSettings),
/// with the project's derived data, written beside its package copy `staged` (PackagedEnvironmentPath).
bool CookPackagedEnvironment(const std::filesystem::path& source, const std::filesystem::path& projectRoot,
                             const std::filesystem::path& staged, std::string& error);

} // namespace Hephaestus
