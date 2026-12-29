#pragma once

#include "UIElement.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace Hephaestus::HephaestusUI {

/**
 * How a path's contours fill. Union: every contour is a filled shape of its own and overlaps never cut holes (the
 * default). NonZero and EvenOdd: as SVG's fill-rule, so a contour inside another can cut a hole (a ring, a dial) and a
 * contour inside that hole fills again. With those two, contours may nest but must not cross one another.
 */
enum class UIFillRule { Union, NonZero, EvenOdd };

/**
 * Triangulated outlines ready to draw, built once when a UIPath's points change.
 *
 * Every contour is stored cleaned (no repeated or collinear points) in `points`, starting at
 * contourStarts[i] with contourSizes[i] points. `outward` holds, per point, the outward miter
 * direction (unit edge normals averaged and scaled to reach the offset edges), which the
 * geometry builder uses for the antialiased edge. `indices` are fill triangles into `points`.
 * With NonZero or EvenOdd, the contours kept are the edges of the fill (holes included, pointing outward away from the
 * fill, so into a hole), and filling them even-odd gives the same area.
 */
struct UIPathGeometry {
    std::vector<UIVec2> points;
    std::vector<UIVec2> outward;
    std::vector<uint32_t> contourStarts;
    std::vector<uint32_t> contourSizes;
    std::vector<uint32_t> indices;
    UIFillRule fillRule = UIFillRule::Union;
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

/**
 * Triangulates the contours under `rule` and computes the edge directions the renderer needs. With NonZero or EvenOdd,
 * each hole is joined to the contour around it by a bridge before ear clipping; a contour whose two sides fill the
 * same (one inside another of the same winding, under NonZero) is not an edge and is dropped.
 */
UIPathGeometry BuildPathGeometry(const std::vector<std::vector<UIVec2>>& contours, UIFillRule rule = UIFillRule::Union);

/**
 * Fills one or more closed outlines with a colour. Points are in the element's local layout
 * space (0,0 is its top-left corner); they are not clipped to its size unless clipping is on.
 * By default contours are independent filled shapes and overlapping contours do not cut holes; SetFillRule(NonZero or
 * EvenOdd) fills them as SVG does, with holes.
 */
class UIPath : public UIElement {
public:
    UIPath() = default;

    /** Replaces the outlines and triangulates them now (never per frame). */
    void SetContours(std::vector<std::vector<UIVec2>> contours);
    /** Re-triangulates the current contours under `rule`. */
    void SetFillRule(UIFillRule rule);
    void SetFillColor(const UIColor& color) { m_FillColor = color; }

    [[nodiscard]] const std::vector<std::vector<UIVec2>>& GetContours() const { return m_Contours; }
    [[nodiscard]] const UIColor& GetFillColor() const { return m_FillColor; }
    [[nodiscard]] UIFillRule GetFillRule() const { return m_FillRule; }
    [[nodiscard]] const std::shared_ptr<const UIPathGeometry>& GetGeometry() const { return m_Geometry; }

protected:
    void OnEmitDrawCommands(UIRenderer& renderer) const override;

private:
    std::vector<std::vector<UIVec2>> m_Contours;
    std::shared_ptr<const UIPathGeometry> m_Geometry;
    UIColor m_FillColor = UIColor::White();
    UIFillRule m_FillRule = UIFillRule::Union;
};

} // namespace Hephaestus::HephaestusUI
