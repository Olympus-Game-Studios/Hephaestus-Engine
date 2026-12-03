/**
 * @file MotionPaths.h
 * @brief Paths objects travel along, and the motion a Motion track gives an object: following a path (constant
 *        speed, facing along it, banking into turns, looking ahead, offset, looping, in world or local space),
 *        looking at another object, or orbiting one. A path is an object with a Path component whose children, in
 *        order, are its points, so points are placed and moved with the ordinary gizmo.
 */

#pragma once

#include "AnimationAsset.h"
#include "AnimationEvaluator.h"
#include "../Core/Math.h"
#include "../Scene/Entity.h"

#include <vector>

class Scene;

namespace Hephaestus {

/// A smooth curve through points (centripetal Catmull-Rom), measured along its length so equal steps of progress
/// are equal distances.
class SplinePath {
public:
    void Build(std::vector<Vec3> points, bool closed);
    bool Valid() const { return m_points.size() >= 2; }
    float Length() const { return m_length; }
    /// Position at `progress` (0 at the first point, 1 at the last, or back at the first when closed).
    Vec3 PositionAt(float progress) const;
    /// Unit direction of travel at `progress`.
    Vec3 TangentAt(float progress) const;
    const std::vector<Vec3>& Points() const { return m_points; }
    bool Closed() const { return m_closed; }

private:
    Vec3 SegmentPoint(size_t segment, float t) const;
    size_t SegmentCount() const;
    std::vector<Vec3> m_points;
    bool m_closed = false;
    std::vector<float> m_arc;   ///< cumulative length at each sample
    std::vector<float> m_param; ///< segment + t at each sample
    float m_length = 0.0f;
};

/// The world-space path of an entity with a Path component (its children's world positions); false when it has
/// fewer than two points.
bool BuildPathFromEntity(Scene& scene, Entity pathEntity, SplinePath& out, bool local = false);

/// Where a Motion track puts its object at `time`: a position and rotation in the object's own parent space (the
/// Transform's), as Transform.position and Transform.rotation (degrees) values. False when the track's target
/// cannot be resolved.
struct MotionResult {
    bool setsPosition = false;
    bool setsRotation = false;
    Vec3 position;
    EulerDegrees rotation{0.0f, 0.0f, 0.0f};
};
bool EvaluateMotion(Scene& scene, Entity object, Entity target, const AnimationTrack& track, double time,
                    const EulerDegrees& currentRotation, MotionResult& out);

/// The way a Transform.position track's keyed path goes at `time`, a unit direction in the object's parent space.
/// Where the path slows to a stop (an eased key) it looks further either side; before the first key and after the
/// last it keeps the direction it had there. False when the keys never move.
bool TravelDirection(const AnimationTrack& track, double time, Vec3& out);
/// Transform.rotation (degrees) facing `parentForward`, a direction in the object's parent space, upright: an
/// object's +X along it, or a camera looking along it. Unwound towards `current` so going round does not flip.
EulerDegrees FacingAlong(Scene& scene, Entity object, const Vec3& parentForward, const EulerDegrees& current);

} // namespace Hephaestus
