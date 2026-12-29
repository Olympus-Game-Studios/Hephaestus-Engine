#pragma once

#include "../Render/RenderScene.h"

#include <array>
#include <cstdint>
#include <vector>

namespace Hephaestus {

/// What a light's importance is judged from.
struct LightView {
    Vec3 position;
    Vec3 forward;           ///< normalized
    float halfFov = 3.14159265f; ///< half the diagonal field of view, radians; pi: every direction counts
};

/// How much a local light adds to what the view sees: its brightness times how much of the view its reach covers (all of
/// it with the camera inside, its angular size squared from outside, nothing when its reach is wholly out of view),
/// weighted by the artist's shadow priority.
float LightImportance(const RenderLightRecord& light, const LightView& view);

/**
 * Which lights hold the shadow atlas's tiles: up to 4 point lights with six tiles each (0 to 23), then up to 8 spot and
 * area lights with one each (24 to 31). A light keeps its tiles from frame to frame, so what they hold can be kept too.
 */
class LocalShadowSlots {
public:
    static constexpr uint32_t kPointLights = 4, kSpotLights = 8;
    static constexpr uint32_t kTiles = kPointLights * 6 + kSpotLights;

    /// Gives the most important of the candidates (at most limit of them) their tiles. A light that had tiles keeps them
    /// until another is clearly more important, so shadows do not come and go as a camera moves between similar lights.
    /// When one does take over, the old shadow fades out before its tiles are handed on and the new one fades in.
    /// fade: the share of a fade that passes with this call; 1: at once (a camera cut).
    void Assign(bool points, const std::vector<const RenderLightRecord*>& candidates, uint32_t limit, const LightView& view,
                float fade = 1.0f);
    /// The light's first tile since the last Assign of its kind; -1: it has none.
    int Tile(const RenderLightRecord& light) const;
    /// How far that shadow is faded in, 0 to 1.
    float Strength(const RenderLightRecord& light) const;

private:
    struct Holder {
        uint32_t light = UINT32_MAX; ///< RenderLightRecord::entityId; UINT32_MAX: free
        float strength = 0.0f;
    };
    const Holder* find(const RenderLightRecord& light) const;

    std::array<Holder, kPointLights + kSpotLights> m_holders;
    std::vector<uint32_t> m_chosen[2]; ///< [spot]: the lights the last Assign wanted to have tiles
    std::vector<uint32_t> m_bare[2];   ///< [spot]: those that lit the view without a shadow then
    std::vector<std::pair<float, const RenderLightRecord*>> m_ranked;
};

/**
 * Which shadow tiles still show what drawing them again would. A tile is kept while its light, the casters drawn into it
 * and everything their look comes from stay the same; the render scene's change lists say which casters changed, so a
 * scene at rest costs nothing here however large it is.
 */
class LocalShadowTileCache {
public:
    /// Everything that can change a caster without the render scene listing it.
    struct Sources {
        uint64_t scene = 0, generation = 0, meshes = 0, materials = 0;
        bool playing = false;
        std::vector<uint32_t> hidden, isolated; ///< the editor's lists
        bool operator==(const Sources&) const = default;
    };

    /// Once per frame, before Keeps: drops the tiles that this synchronization's changes reach. redrawn: records whose
    /// drawn geometry changed without the scene changing (another level of detail).
    void Update(const RenderScene& scene, Sources sources, const std::vector<uint32_t>& redrawn);
    /// The tile holds what this light view would draw.
    bool Keeps(uint32_t tile, const Mat4& viewProj) const;
    /// The tile is drawn this frame with these casters. Takes the set (and leaves another one to reuse).
    void Drawn(uint32_t tile, const Mat4& viewProj, const ShadowLightRange& range, RenderVisibilitySet& casters);
    void Drop(uint32_t tile) { m_tiles[tile].valid = false; }
    /// The atlas is new.
    void Clear();
    bool Any() const;

private:
    struct Tile {
        bool valid = false;
        Mat4 viewProj;
        Frustum frustum;
        ShadowLightRange range;
        RenderVisibilitySet casters;
    };
    bool reaches(const Tile& tile, const RenderScene& scene) const;

    std::array<Tile, LocalShadowSlots::kTiles> m_tiles;
    std::vector<const RenderObject*> m_near; ///< changed casters within the light last looked at
    Sources m_sources;
    uint64_t m_sync = 0; ///< RenderScene::SyncSerial the tiles are up to date with; 0: none
    uint64_t m_content = 0; ///< RenderScene::ContentStamp then
};

} // namespace Hephaestus
