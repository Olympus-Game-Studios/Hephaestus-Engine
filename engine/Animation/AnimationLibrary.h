/**
 * @file AnimationLibrary.h
 * @brief Loads, caches and saves the project's animation assets (.heanim clips and .hesequence sequences) by their
 *        portable paths ("assets/cinematics/Launch.hesequence"), in the editor and in packaged games. Players share
 *        one loaded copy per file; a file changed on disk is read again the next time it is asked for.
 */

#pragma once

#include "AnimationAsset.h"

#include <filesystem>
#include <memory>
#include <string>

namespace Hephaestus::AnimationLibrary {

/// The folder portable paths are relative to; set when a project opens (editor) or a game starts.
void SetProjectRoot(const std::filesystem::path& projectRoot);
const std::filesystem::path& ProjectRoot();

/// Absolute file for a portable path (or an absolute path as given).
std::filesystem::path Resolve(const std::string& path);

/// The asset at `path`, or null with `error` when it cannot be read. Cached; re-read when the file changed.
std::shared_ptr<const AnimationAsset> Load(const std::string& path, std::string* error = nullptr);

/// Writes the asset and updates the cached copy, so players pick it up when they next load.
bool Save(const std::string& path, const AnimationAsset& asset, std::string& error);

/// Drops every cached asset (project closed).
void Clear();

/// Appends `from`'s bindings, tracks and layers to the sequence `into`, renumbering slots. A clip's single slot
/// becomes a `self` slot (the object playing it). A slot whose name matches one in `overrides` binds as the
/// override says instead (a scene's own binding for a shared sequence). Layers that name a clip file load it.
void AppendAsset(AnimationAsset& into, const AnimationAsset& from, const std::vector<BindingSlot>* overrides = nullptr);

} // namespace Hephaestus::AnimationLibrary
