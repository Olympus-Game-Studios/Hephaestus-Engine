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

float LightImportance(const RenderLight& renderLight, const LightView& view)
{
    const LightComponent& light = renderLight.light;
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
        case LightComponent::ShadowPriority::Low: importance *= 0.25f; break;
        case LightComponent::ShadowPriority::High: importance *= 4.0f; break;
        case LightComponent::ShadowPriority::Always: importance += 1e20f; break;
        default: break;
    }
    return importance;
}

void LocalShadowSlots::Assign(bool points, const std::vector<const RenderLight*>& candidates, uint32_t limit,
                              const LightView& view)
{
    Holder* const first = m_holders.data() + (points ? 0 : kPointLights);
    Holder* const last = first + (points ? kPointLights : kSpotLights);
    limit = std::min(limit, points ? kPointLights : kSpotLights);
    const auto holderOf = [&](const RenderLight& light) {
        return std::find_if(first, last, [&](const Holder& holder) { return holder.light == light.entityId; });
    };

    m_ranked.clear();
    for (const RenderLight* light : candidates) m_ranked.emplace_back(0.0f, light);
    if (m_ranked.size() > limit) {
        for (auto& [importance, light] : m_ranked) {
            const Holder* holder = holderOf(*light);
            importance = LightImportance(*light, view) * (holder != last && holder->active ? 1.5f : 1.0f);
        }
        std::stable_sort(m_ranked.begin(), m_ranked.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
        m_ranked.resize(limit);
    }

    for (Holder* holder = first; holder != last; ++holder) holder->active = false;
    // Lights that have tiles first, so a new one never takes them.
    for (auto& [importance, light] : m_ranked) {
        if (Holder* holder = holderOf(*light); holder != last) {
            holder->active = true;
            light = nullptr;
        }
    }
    for (const auto& [importance, light] : m_ranked) {
        if (!light) continue;
        Holder* free = std::find_if(first, last, [](const Holder& holder) { return holder.light == UINT32_MAX; });
        if (free == last) free = std::find_if(first, last, [](const Holder& holder) { return !holder.active; });
        *free = {light->entityId, true};
    }
}

int LocalShadowSlots::Tile(const RenderLight& light) const
{
    const bool point = light.light.type == LightType::Point;
    const uint32_t first = point ? 0 : kPointLights, last = point ? kPointLights : kPointLights + kSpotLights;
    for (uint32_t slot = first; slot < last; ++slot) {
        if (m_holders[slot].active && m_holders[slot].light == light.entityId) {
            return static_cast<int>(point ? slot * 6 : kPointLights * 6 + slot - kPointLights);
        }
    }
    return -1;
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
