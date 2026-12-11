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

std::vector<uint32_t> TriangulatePolygon(const std::vector<UIVec2>& contour, std::vector<UIVec2>& cleaned) {
    cleaned = Clean(contour);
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

UIPathGeometry BuildPathGeometry(const std::vector<std::vector<UIVec2>>& contours) {
    UIPathGeometry geometry;
    for (const std::vector<UIVec2>& contour : contours) {
        std::vector<UIVec2> cleaned;
        const std::vector<uint32_t> triangles = TriangulatePolygon(contour, cleaned);
        if (triangles.empty()) continue;

        const auto base = static_cast<uint32_t>(geometry.points.size());
        const std::size_t n = cleaned.size();
        const float sign = PolygonSignedArea(cleaned) > 0.0f ? 1.0f : -1.0f;

        // Outward unit normal of each edge i -> i + 1.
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
        for (const uint32_t index : triangles) geometry.indices.push_back(base + index);
    }
    return geometry;
}

void UIPath::SetContours(std::vector<std::vector<UIVec2>> contours) {
    m_Contours = std::move(contours);
    m_Geometry = std::make_shared<const UIPathGeometry>(BuildPathGeometry(m_Contours));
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
