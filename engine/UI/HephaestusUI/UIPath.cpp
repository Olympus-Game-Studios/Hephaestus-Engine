#include "UIPath.h"

#include "UIRenderer.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace Hephaestus::HephaestusUI {

namespace {

float Cross(const UIVec2& a, const UIVec2& b, const UIVec2& c) {
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

float Length(const UIVec2& a, const UIVec2& b) {
    return std::hypot(b.x - a.x, b.y - a.y);
}

// Inclusive of the edges, so a reflex vertex touching a candidate ear blocks it.
bool InTriangle(const UIVec2& p, const UIVec2& a, const UIVec2& b, const UIVec2& c, float sign) {
    return Cross(a, b, p) * sign >= 0.0f && Cross(b, c, p) * sign >= 0.0f && Cross(c, a, p) * sign >= 0.0f;
}

bool Same(const UIVec2& a, const UIVec2& b) {
    return a.x == b.x && a.y == b.y;
}

std::vector<UIVec2> Clean(const std::vector<UIVec2>& contour) {
    std::vector<UIVec2> points;
    points.reserve(contour.size());
    for (const UIVec2& p : contour) {
        if (!std::isfinite(p.x) || !std::isfinite(p.y)) continue;
        if (points.empty() || Length(points.back(), p) > 1e-5f) points.push_back(p);
    }
    while (points.size() > 1 && Length(points.back(), points.front()) <= 1e-5f) points.pop_back();

    // Drop points on a straight line (and spikes that double back): they add no area and stall ear clipping.
    bool removed = true;
    while (removed && points.size() >= 3) {
        removed = false;
        for (std::size_t i = 0; i < points.size() && points.size() >= 3; ++i) {
            const UIVec2& prev = points[(i + points.size() - 1) % points.size()];
            const UIVec2& next = points[(i + 1) % points.size()];
            const float scale = Length(prev, points[i]) * Length(points[i], next);
            if (std::abs(Cross(prev, points[i], next)) <= 1e-5f * scale) {
                points.erase(points.begin() + static_cast<std::ptrdiff_t>(i));
                removed = true;
                --i;
            }
        }
    }
    return points;
}

} // namespace

float PolygonSignedArea(const std::vector<UIVec2>& points) {
    double sum = 0.0;
    for (std::size_t i = 0; i < points.size(); ++i) {
        const UIVec2& a = points[i];
        const UIVec2& b = points[(i + 1) % points.size()];
        sum += static_cast<double>(a.x) * b.y - static_cast<double>(b.x) * a.y;
    }
    return static_cast<float>(sum * 0.5);
}

namespace {

// Ear clipping of a polygon already cleaned; indices into `cleaned`. A polygon joined to its holes by bridges has
// points repeated at each bridge's ends, which never block an ear (Same).
std::vector<uint32_t> EarClip(const std::vector<UIVec2>& cleaned) {
    std::vector<uint32_t> triangles;
    if (cleaned.size() < 3) return triangles;
    const float area = PolygonSignedArea(cleaned);
    if (area == 0.0f) return triangles;
    const float sign = area > 0.0f ? 1.0f : -1.0f;

    std::vector<uint32_t> remaining(cleaned.size());
    for (uint32_t i = 0; i < remaining.size(); ++i) remaining[i] = i;
    triangles.reserve((cleaned.size() - 2) * 3);

    const auto clip = [&](std::size_t k, bool emit) {
        const std::size_t m = remaining.size();
        if (emit) {
            triangles.push_back(remaining[(k + m - 1) % m]);
            triangles.push_back(remaining[k]);
            triangles.push_back(remaining[(k + 1) % m]);
        }
        remaining.erase(remaining.begin() + static_cast<std::ptrdiff_t>(k));
    };

    while (remaining.size() > 3) {
        const std::size_t m = remaining.size();
        std::size_t ear = m;
        for (std::size_t k = 0; k < m && ear == m; ++k) {
            const uint32_t i0 = remaining[(k + m - 1) % m];
            const uint32_t i1 = remaining[k];
            const uint32_t i2 = remaining[(k + 1) % m];
            const UIVec2& a = cleaned[i0];
            const UIVec2& b = cleaned[i1];
            const UIVec2& c = cleaned[i2];
            if (Cross(a, b, c) * sign <= 0.0f) continue; // reflex or flat
            bool blocked = false;
            for (const uint32_t j : remaining) {
                if (j == i0 || j == i1 || j == i2) continue;
                const UIVec2& p = cleaned[j];
                if (Same(p, a) || Same(p, b) || Same(p, c)) continue;
                if (InTriangle(p, a, b, c, sign)) {
                    blocked = true;
                    break;
                }
            }
            if (!blocked) ear = k;
        }
        if (ear != m) {
            clip(ear, true);
            continue;
        }
        // No clean ear: rounding, or an outline that crosses itself. Drop a flat corner if there is one, otherwise
        // clip any convex corner, so a bad outline still terminates with a best-effort fill.
        std::size_t fallback = m;
        bool emit = true;
        for (std::size_t k = 0; k < m && fallback == m; ++k) {
            const UIVec2& a = cleaned[remaining[(k + m - 1) % m]];
            const UIVec2& b = cleaned[remaining[k]];
            const UIVec2& c = cleaned[remaining[(k + 1) % m]];
            if (std::abs(Cross(a, b, c)) <= 1e-5f * Length(a, b) * Length(b, c)) {
                fallback = k;
                emit = false;
            }
        }
        for (std::size_t k = 0; k < m && fallback == m; ++k) {
            if (Cross(cleaned[remaining[(k + m - 1) % m]], cleaned[remaining[k]], cleaned[remaining[(k + 1) % m]]) *
                    sign > 0.0f) {
                fallback = k;
            }
        }
        clip(fallback == m ? 0 : fallback, emit);
    }
    if (remaining.size() == 3 && Cross(cleaned[remaining[0]], cleaned[remaining[1]], cleaned[remaining[2]]) != 0.0f) {
        triangles.insert(triangles.end(), remaining.begin(), remaining.end());
    }
    return triangles;
}

// Signed crossings of `ring` around p: +1 or -1 per edge crossing the horizontal through p to its right.
int Winding(const UIVec2& p, const std::vector<UIVec2>& ring) {
    int w = 0;
    for (std::size_t i = 0; i < ring.size(); ++i) {
        const UIVec2& a = ring[i];
        const UIVec2& b = ring[(i + 1) % ring.size()];
        if (a.y <= p.y) {
            if (b.y > p.y && Cross(a, b, p) > 0.0f) ++w;
        } else if (b.y <= p.y && Cross(a, b, p) < 0.0f) {
            --w;
        }
    }
    return w;
}

struct Ring {
    std::vector<UIVec2> points;
    float area = 0.0f;
    bool hole = false;
    int parent = -1;
};

// Joins `hole` (opposite winding to `polygon`) into `polygon` by a bridge from its leftmost point to the nearest
// visible point of the polygon to its left (as earcut does). `ids` runs alongside `polygon`: each point's index into
// the geometry. False when no bridge is found (a hole not inside the polygon).
bool Bridge(std::vector<UIVec2>& polygon, std::vector<uint32_t>& ids, const std::vector<UIVec2>& hole, uint32_t holeBase) {
    std::size_t h = 0;
    for (std::size_t i = 1; i < hole.size(); ++i)
        if (hole[i].x < hole[h].x || (hole[i].x == hole[h].x && hole[i].y < hole[h].y)) h = i;
    const UIVec2 hp = hole[h];
    const std::size_t n = polygon.size();
    std::size_t m = n;
    float qx = -INFINITY;
    for (std::size_t i = 0; i < n; ++i) {
        const UIVec2& a = polygon[i];
        const UIVec2& b = polygon[(i + 1) % n];
        if (a.y == b.y || hp.y > std::max(a.y, b.y) || hp.y < std::min(a.y, b.y)) continue;
        const float x = a.x + (hp.y - a.y) * (b.x - a.x) / (b.y - a.y);
        if (x <= hp.x && x > qx) {
            qx = x;
            m = a.x < b.x ? i : (i + 1) % n;
        }
    }
    if (m == n) return false;
    // A point of the polygon inside the triangle (hole point, ray hit, m) would block the bridge: take the one at the
    // smallest angle to the ray instead.
    const UIVec2 mp = polygon[m];
    const UIVec2 hit{qx, hp.y};
    float best = INFINITY;
    for (std::size_t i = 0; i < n; ++i) {
        const UIVec2& p = polygon[i];
        if (i == m || p.x > hp.x || p.x < mp.x || Same(p, mp)) continue;
        const float sign = Cross(hp, hit, mp) >= 0.0f ? 1.0f : -1.0f;
        if (!InTriangle(p, hp, hit, mp, sign)) continue;
        const float tan = std::abs(hp.y - p.y) / std::max(hp.x - p.x, 1e-12f);
        if (tan < best || (tan == best && p.x > polygon[m].x)) best = tan, m = i;
    }
    std::vector<UIVec2> joined;
    std::vector<uint32_t> joinedIds;
    joined.reserve(n + hole.size() + 2);
    joinedIds.reserve(n + hole.size() + 2);
    for (std::size_t i = 0; i <= m; ++i) joined.push_back(polygon[i]), joinedIds.push_back(ids[i]);
    for (std::size_t k = 0; k <= hole.size(); ++k) {
        const std::size_t i = (h + k) % hole.size();
        joined.push_back(hole[i]), joinedIds.push_back(holeBase + static_cast<uint32_t>(i));
    }
    joined.push_back(polygon[m]), joinedIds.push_back(ids[m]);
    for (std::size_t i = m + 1; i < n; ++i) joined.push_back(polygon[i]), joinedIds.push_back(ids[i]);
    polygon = std::move(joined);
    ids = std::move(joinedIds);
    return true;
}

// Appends a cleaned contour and its outward miters (`sign` +1 when its positive side is outside the fill).
uint32_t AddContour(UIPathGeometry& geometry, const std::vector<UIVec2>& cleaned, float sign) {
    const auto base = static_cast<uint32_t>(geometry.points.size());
    const std::size_t n = cleaned.size();
    std::vector<UIVec2> normals(n);
    for (std::size_t i = 0; i < n; ++i) {
        const UIVec2& a = cleaned[i];
        const UIVec2& b = cleaned[(i + 1) % n];
        const float length = std::max(Length(a, b), 1e-12f);
        normals[i] = {sign * (b.y - a.y) / length, -sign * (b.x - a.x) / length};
    }
    for (std::size_t i = 0; i < n; ++i) {
        const UIVec2& n0 = normals[(i + n - 1) % n];
        const UIVec2& n1 = normals[i];
        UIVec2 miter{(n0.x + n1.x) * 0.5f, (n0.y + n1.y) * 0.5f};
        const float length2 = miter.x * miter.x + miter.y * miter.y;
        if (length2 > 1e-6f) {
            // Reaches the offset edges at the corner; capped so a needle-sharp corner does not shoot out.
            const float scale = std::min(1.0f / length2, 100.0f);
            miter = {miter.x * scale, miter.y * scale};
        }
        geometry.points.push_back(cleaned[i]);
        geometry.outward.push_back(miter);
    }
    geometry.contourStarts.push_back(base);
    geometry.contourSizes.push_back(static_cast<uint32_t>(n));
    return base;
}

UIPathGeometry BuildFilled(const std::vector<std::vector<UIVec2>>& contours, UIFillRule rule) {
    std::vector<Ring> rings;
    for (const std::vector<UIVec2>& contour : contours) {
        Ring ring;
        ring.points = Clean(contour);
        if (ring.points.size() < 3) continue;
        ring.area = PolygonSignedArea(ring.points);
        if (ring.area != 0.0f) rings.push_back(std::move(ring));
    }
    const auto filled = [&](const UIVec2& p) {
        int w = 0;
        for (const Ring& ring : rings) w += Winding(p, ring.points);
        return rule == UIFillRule::EvenOdd ? (w & 1) != 0 : w != 0;
    };
    // Which side of each contour fills: sampled a hair either side of the middle of its longest edge.
    std::vector<Ring> kept;
    for (Ring ring : rings) {
        const std::size_t n = ring.points.size();
        std::size_t longest = 0;
        for (std::size_t i = 1; i < n; ++i)
            if (Length(ring.points[i], ring.points[(i + 1) % n]) > Length(ring.points[longest], ring.points[(longest + 1) % n]))
                longest = i;
        const UIVec2& a = ring.points[longest];
        const UIVec2& b = ring.points[(longest + 1) % n];
        const float length = Length(a, b), sign = ring.area > 0.0f ? 1.0f : -1.0f;
        const float step = std::min(length, std::sqrt(std::abs(ring.area))) * 1e-3f;
        const UIVec2 mid{(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f};
        const UIVec2 out{sign * (b.y - a.y) / length, -sign * (b.x - a.x) / length};
        const bool inside = filled({mid.x - out.x * step, mid.y - out.y * step});
        const bool outside = filled({mid.x + out.x * step, mid.y + out.y * step});
        if (inside == outside) continue; // fill, or no fill, on both sides: not an edge
        ring.hole = !inside;
        // Outlines run positive (clockwise on screen), holes negative.
        if ((ring.area > 0.0f) == ring.hole) std::reverse(ring.points.begin(), ring.points.end()), ring.area = -ring.area;
        kept.push_back(std::move(ring)); // a copy of `rings`, whose windings the later contours still read
    }
    // Each hole belongs to the smallest outline around it.
    for (Ring& ring : kept) {
        if (!ring.hole) continue;
        for (int o = 0; o < static_cast<int>(kept.size()); ++o) {
            const Ring& outline = kept[static_cast<std::size_t>(o)];
            if (outline.hole || Winding(ring.points.front(), outline.points) == 0) continue;
            if (ring.parent < 0 || outline.area < kept[static_cast<std::size_t>(ring.parent)].area) ring.parent = o;
        }
    }
    UIPathGeometry geometry;
    geometry.fillRule = rule;
    std::vector<uint32_t> bases(kept.size());
    for (std::size_t i = 0; i < kept.size(); ++i)
        if (!kept[i].hole || kept[i].parent >= 0) bases[i] = AddContour(geometry, kept[i].points, 1.0f);
    for (std::size_t o = 0; o < kept.size(); ++o) {
        if (kept[o].hole) continue;
        std::vector<UIVec2> polygon = kept[o].points;
        std::vector<uint32_t> ids(polygon.size());
        for (std::size_t i = 0; i < ids.size(); ++i) ids[i] = bases[o] + static_cast<uint32_t>(i);
        std::vector<std::size_t> holes;
        for (std::size_t i = 0; i < kept.size(); ++i)
            if (kept[i].hole && kept[i].parent == static_cast<int>(o)) holes.push_back(i);
        const auto leftmost = [&](std::size_t i) {
            float x = INFINITY;
            for (const UIVec2& p : kept[i].points) x = std::min(x, p.x);
            return x;
        };
        std::sort(holes.begin(), holes.end(), [&](std::size_t a, std::size_t b) { return leftmost(a) < leftmost(b); });
        for (const std::size_t i : holes) Bridge(polygon, ids, kept[i].points, bases[i]);
        for (const uint32_t index : EarClip(polygon)) geometry.indices.push_back(ids[index]);
    }
    return geometry;
}

} // namespace

std::vector<uint32_t> TriangulatePolygon(const std::vector<UIVec2>& contour, std::vector<UIVec2>& cleaned) {
    cleaned = Clean(contour);
    return EarClip(cleaned);
}

UIPathGeometry BuildPathGeometry(const std::vector<std::vector<UIVec2>>& contours, UIFillRule rule) {
    if (rule != UIFillRule::Union) return BuildFilled(contours, rule);
    UIPathGeometry geometry;
    for (const std::vector<UIVec2>& contour : contours) {
        std::vector<UIVec2> cleaned;
        const std::vector<uint32_t> triangles = TriangulatePolygon(contour, cleaned);
        if (triangles.empty()) continue;

        const uint32_t base = AddContour(geometry, cleaned, PolygonSignedArea(cleaned) > 0.0f ? 1.0f : -1.0f);
        for (const uint32_t index : triangles) geometry.indices.push_back(base + index);
    }
    return geometry;
}

void UIPath::SetContours(std::vector<std::vector<UIVec2>> contours) {
    m_Contours = std::move(contours);
    m_Geometry = std::make_shared<const UIPathGeometry>(BuildPathGeometry(m_Contours, m_FillRule));
}

void UIPath::SetFillRule(UIFillRule rule) {
    if (rule == m_FillRule) return;
    m_FillRule = rule;
    m_Geometry = std::make_shared<const UIPathGeometry>(BuildPathGeometry(m_Contours, m_FillRule));
}

void UIPath::OnEmitDrawCommands(UIRenderer& renderer) const {
    if (!m_Geometry || m_Geometry->indices.empty() || m_FillColor.a <= 0.0f) {
        return;
    }
    const UIRect& rect = GetLayoutRect();
    renderer.DrawPath({
        .geometry = m_Geometry,
        .origin = {rect.x, rect.y},
        .scale = 1.0f,
        .color = m_FillColor,
        .opacity = ResolveOpacity(),
        .zOrder = GetZOrder()
    });
}

} // namespace Hephaestus::HephaestusUI
