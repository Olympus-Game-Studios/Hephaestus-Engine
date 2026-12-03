#pragma once

#include "../Core/Math.h"

namespace Hephaestus {

Vec3 CameraViewForward(float yawRadians, float pitchRadians);

/// World matrix of the rendered view: columns are forward (+X), up (+Y) and right (+Z) at the view position.
/// Identity for yaw 0 and pitch 0, so camera-relative offsets read as (forward, up, right).
Mat4 MakeCameraViewFrame(const Vec3& position, float yawRadians, float pitchRadians, float rollRadians = 0.0f);

/// World-space transform that makes geometry drawn with a perspective projection at worldFovDegrees appear as
/// if projected at viewModelFovDegrees (both vertical). Identity when viewModelFovDegrees is 0 or equal.
Mat4 MakeViewModelFovAdjust(const Mat4& view, float worldFovDegrees, float viewModelFovDegrees);

} // namespace Hephaestus
