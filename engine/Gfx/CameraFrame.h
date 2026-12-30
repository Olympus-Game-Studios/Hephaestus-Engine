#pragma once

#include "../Core/Math.h"

namespace Hephaestus {

Vec3 CameraViewForward(float yawRadians, float pitchRadians);

/// World matrix of the rendered view: columns are forward (+X), up (+Y) and right (+Z) at the view position.
/// Identity for yaw 0 and pitch 0, so camera-relative offsets read as (forward, up, right).
Mat4 MakeCameraViewFrame(const Vec3& position, float yawRadians, float pitchRadians, float rollRadians = 0.0f);

/// The view and projection matrices a frame is drawn with (EngineFrameRenderer's camera): a perspective view of
/// fovDegrees (vertical), or an orthographic one orthoHalfExtent high either side of centre, at aspect = width / height.
void MakeCameraViewProjection(const Vec3& position, float yawRadians, float pitchRadians, float rollRadians,
                              bool orthographic, float fovDegrees, float orthoHalfExtent, float aspect, float nearPlane,
                              float farPlane, Mat4& view, Mat4& projection);

/// The world ray through the point (u, v) of a view drawn with these matrices, u and v from 0 at its top-left corner to
/// 1 at its bottom-right; it starts on the near plane and its direction has unit length.
Ray CameraViewRay(const Mat4& view, const Mat4& projection, float u, float v);

/// World-space transform that makes geometry drawn with a perspective projection at worldFovDegrees appear as
/// if projected at viewModelFovDegrees (both vertical). Identity when viewModelFovDegrees is 0 or equal.
Mat4 MakeViewModelFovAdjust(const Mat4& view, float worldFovDegrees, float viewModelFovDegrees);

} // namespace Hephaestus
