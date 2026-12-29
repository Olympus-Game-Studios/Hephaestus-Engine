#pragma once

/**
 * @file FrameSync.h
 * @brief A FrameScene as a RenderScene, for applications without an ECS.
 *
 * The application describes its whole scene in a FrameScene each frame and keeps one RenderScene per view, which it
 * hands to the renderer. Describing is cheap (ids, pointers and matrices). What the renderer keeps, GPU buffers,
 * materials, motion history and the ray-traced scene, follows the records, which change only where the description did.
 */

#include "RenderScene.h"

namespace Hephaestus {

/// Brings `scene` up to date with `frame`. Records are matched by FrameMesh::id, which must be unique among the meshes
/// and stay with its object; a mesh no longer described is removed, and another FrameScene::key starts over. Reads
/// `frame`, and everything it points at, during the call only.
void SyncFrameScene(const FrameScene& frame, RenderScene& scene, const RenderSceneSyncOptions& options = {});

} // namespace Hephaestus
