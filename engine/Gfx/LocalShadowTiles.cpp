#include "LocalShadowTiles.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace Hephaestus {

namespace {

bool Same(const Mat4& a, const Mat4& b)
{
    return std::memcmp(a.m, b.m, sizeof(a.m)) == 0;
}

} // namespace

float LightImportance(const RenderLightRecord& renderLight, const LightView& view)
{
    const RenderLight& light = renderLight.light;
    const float range = std::max(light.range, 0.01f);
    const Vec3 toLight = vsub(renderLight.position, view.position);
    const float distance = vlen(toLight);
    float coverage = 1.0f;
    if (distance > range) {
        const float angle = std::acos(std::clamp(vdot(vscale(toLight, 1.0f / distance), view.forward), -1.0f, 1.0f));
        const float share = range / distance;
        coverage = angle - std::asin(share) > view.halfFov ? 0.0f : share * share;
    }
    float importance =
        std::max(light.intensity, 0.0f) * std::max({light.color.x, light.color.y, light.color.z, 0.0f}) * coverage;
    switch (light.shadowPriority) {
        case RenderLight::ShadowPriority::Low: importance *= 0.25f; break;
        case RenderLight::ShadowPriority::High: importance *= 4.0f; break;
        case RenderLight::ShadowPriority::Always: importance += 1e20f; break;
        default: break;
    }
    return importance;
}

void LocalShadowSlots::Assign(bool points, const std::vector<const RenderLightRecord*>& candidates, uint32_t limit,
                              const LightView& view, float fade)
{
    Holder* const first = m_holders.data() + (points ? 0 : kPointLights);
    Holder* const last = first + (points ? kPointLights : kSpotLights);
    limit = std::min(limit, points ? kPointLights : kSpotLights);
    std::vector<uint32_t>& chosen = m_chosen[!points];
    std::vector<uint32_t>& bare = m_bare[!points];
    const auto in = [](const std::vector<uint32_t>& list, uint32_t light) {
        return std::find(list.begin(), list.end(), light) != list.end();
    };

    m_ranked.clear();
    const bool contested = candidates.size() > limit;
    for (const RenderLightRecord* light : candidates) {
        m_ranked.emplace_back(contested ? LightImportance(*light, view) * (in(chosen, light->entityId) ? 1.5f : 1.0f) : 1.0f,
                              light);
    }
    if (contested) {
        std::stable_sort(m_ranked.begin(), m_ranked.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    }
    const size_t wanted = std::min<size_t>(m_ranked.size(), limit);
    chosen.clear();
    for (size_t i = 0; i < wanted; ++i) chosen.push_back(m_ranked[i].second->entityId);

    uint32_t held = 0;
    for (Holder* holder = first; holder != last; ++holder) {
        if (in(chosen, holder->light)) {
            holder->strength = std::min(holder->strength + fade, 1.0f);
        } else {
            // Nobody sees the shadow of a light that is gone or lights nothing in view: no need to fade it.
            const bool seen = std::any_of(m_ranked.begin(), m_ranked.end(), [&](const auto& entry) {
                return entry.second->entityId == holder->light && entry.first > 0.0f;
            });
            holder->strength = seen ? holder->strength - fade : 0.0f;
            if (holder->strength <= 0.0f) *holder = {};
        }
        held += holder->light != UINT32_MAX;
    }
    for (const uint32_t light : chosen) {
        if (held >= limit) break; // the others wait for the tiles that are fading out
        if (std::any_of(first, last, [&](const Holder& holder) { return holder.light == light; })) continue;
        Holder* free = std::find_if(first, last, [](const Holder& holder) { return holder.light == UINT32_MAX; });
        *free = {light, in(bare, light) ? std::min(fade, 1.0f) : 1.0f};
        ++held;
    }
    bare.clear();
    for (const auto& [importance, light] : m_ranked) {
        if (importance > 0.0f && !find(*light)) bare.push_back(light->entityId);
    }
}

const LocalShadowSlots::Holder* LocalShadowSlots::find(const RenderLightRecord& light) const
{
    const bool point = light.light.type == LightType::Point;
    const auto first = m_holders.begin() + (point ? 0 : kPointLights);
    const auto last = point ? m_holders.begin() + kPointLights : m_holders.end();
    const auto holder = std::find_if(first, last, [&](const Holder& h) { return h.light == light.entityId; });
    return holder == last ? nullptr : &*holder;
}

int LocalShadowSlots::Tile(const RenderLightRecord& light) const
{
    const Holder* holder = find(light);
    if (!holder) return -1;
    const uint32_t slot = static_cast<uint32_t>(holder - m_holders.data());
    return static_cast<int>(slot < kPointLights ? slot * 6 : kPointLights * 6 + slot - kPointLights);
}

float LocalShadowSlots::Strength(const RenderLightRecord& light) const
{
    const Holder* holder = find(light);
    return holder ? holder->strength : 0.0f;
}

bool LocalShadowTileCache::reaches(const Tile& tile, const RenderScene& scene) const
{
    for (const RenderObjectId id : scene.DestroyedObjects()) {
        if (tile.casters.IsVisible(id.index)) return true;
    }
    for (const RenderObjectId id : scene.ChangedObjects()) {
        if (!tile.casters.IsVisible(id.index)) continue;
        // The set holds whatever is in the light's reach; what never cast a shadow does not count.
        const RenderObject* object = scene.Find(id);
        if (!object || object->ShadowEligible() || object->contentSync > m_content) return true;
    }
    return std::any_of(m_near.begin(), m_near.end(), [&](const RenderObject* object) {
        return object->boundsUnknown || !tile.frustum.valid || tile.frustum.Intersects(object->worldBounds);
    });
}

void LocalShadowTileCache::Update(const RenderScene& scene, Sources sources, const std::vector<uint32_t>& redrawn)
{
    const uint64_t sync = scene.SyncSerial();
    // A synchronization this cache did not see may have changed anything.
    const bool missed = m_sync == 0 || sync < m_sync || sync > m_sync + 1;
    if (missed || sources != m_sources || (sync != m_sync && scene.Stats().fullRebuild)) {
        for (Tile& tile : m_tiles) tile.valid = false;
    } else if (sync != m_sync && !(scene.ChangedObjects().empty() && scene.DestroyedObjects().empty())) {
        const Tile* last = nullptr; // a point light's faces share what is near it
        for (Tile& tile : m_tiles) {
            if (!tile.valid) continue;
            if (!last || std::memcmp(&last->range, &tile.range, sizeof(tile.range)) != 0) {
                m_near.clear();
                for (const RenderObjectId id : scene.ChangedObjects()) {
                    const RenderObject* object = scene.Find(id);
                    if (object && object->ShadowEligible() &&
                        (object->boundsUnknown ||
                         AabbIntersectsSphere(object->worldBounds, tile.range.center, tile.range.radius))) {
                        m_near.push_back(object);
                    }
                }
                last = &tile;
            }
            if (reaches(tile, scene)) tile.valid = false;
        }
    }
    for (const uint32_t slot : redrawn) {
        for (Tile& tile : m_tiles) {
            if (tile.valid && tile.casters.IsVisible(slot)) tile.valid = false;
        }
    }
    m_sources = std::move(sources);
    m_sync = sync;
    m_content = scene.ContentStamp();
}

bool LocalShadowTileCache::Keeps(uint32_t tile, const Mat4& viewProj) const
{
    return m_tiles[tile].valid && Same(m_tiles[tile].viewProj, viewProj);
}

void LocalShadowTileCache::Drawn(uint32_t index, const Mat4& viewProj, const ShadowLightRange& range,
                                 RenderVisibilitySet& casters)
{
    Tile& tile = m_tiles[index];
    tile.valid = true;
    tile.viewProj = viewProj;
    tile.frustum = Frustum::FromViewProjection(Mat4::Identity(), viewProj);
    tile.range = range;
    std::swap(tile.casters, casters);
}

void LocalShadowTileCache::Clear()
{
    for (Tile& tile : m_tiles) tile.valid = false;
}

bool LocalShadowTileCache::Any() const
{
    return std::any_of(m_tiles.begin(), m_tiles.end(), [](const Tile& tile) { return tile.valid; });
}

} // namespace Hephaestus
