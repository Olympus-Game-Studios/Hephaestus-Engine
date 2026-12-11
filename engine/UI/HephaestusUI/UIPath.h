#pragma once

#include "UIElement.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace Hephaestus::HephaestusUI {

/**
 * Triangulated outlines ready to draw, built once when a UIPath's points change.
 *
 * Every contour is stored cleaned (no repeated or collinear points) in `points`, starting at
 * contourStarts[i] with contourSizes[i] points. `outward` holds, per point, the outward miter
 * direction (unit edge normals averaged and scaled to reach the offset edges), which the
 * geometry builder uses for the antialiased edge. `indices` are fill triangles into `points`.
 */
struct UIPathGeometry {
    std::vector<UIVec2> points;
    std::vector<UIVec2> outward;
    std::vector<uint32_t> contourStarts;
    std::vector<uint32_t> contourSizes;
    std::vector<uint32_t> indices;
};

/**
 * Ear-clipping triangulation of one simple polygon (concave allowed, no holes, either winding).
 * Repeated points (including a closing copy of the first) and collinear points are dropped into
 * `cleaned`; the returned indices are triangles into `cleaned`. Empty when fewer than three
 * distinct, non-collinear points remain.
 */
std::vector<uint32_t> TriangulatePolygon(const std::vector<UIVec2>& contour, std::vector<UIVec2>& cleaned);

/** Signed shoelace area (positive when the points run clockwise on screen, with y down). */
float PolygonSignedArea(const std::vector<UIVec2>& points);

/** Triangulates every contour and computes the edge directions the renderer needs. */
UIPathGeometry BuildPathGeometry(const std::vector<std::vector<UIVec2>>& contours);

/**
 * Fills one or more closed outlines with a colour. Points are in the element's local layout
 * space (0,0 is its top-left corner); they are not clipped to its size unless clipping is on.
 * Contours are independent filled shapes: overlapping contours do not cut holes.
 */
class UIPath : public UIElement {
public:
    UIPath() = default;

    /** Replaces the outlines and triangulates them now (never per frame). */
    void SetContours(std::vector<std::vector<UIVec2>> contours);
    void SetFillColor(const UIColor& color) { m_FillColor = color; }

    [[nodiscard]] const std::vector<std::vector<UIVec2>>& GetContours() const { return m_Contours; }
    [[nodiscard]] const UIColor& GetFillColor() const { return m_FillColor; }
    [[nodiscard]] const std::shared_ptr<const UIPathGeometry>& GetGeometry() const { return m_Geometry; }

protected:
    void OnEmitDrawCommands(UIRenderer& renderer) const override;

private:
    std::vector<std::vector<UIVec2>> m_Contours;
    std::shared_ptr<const UIPathGeometry> m_Geometry;
    UIColor m_FillColor = UIColor::White();
};

} // namespace Hephaestus::HephaestusUI
