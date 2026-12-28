#version 450
#extension GL_GOOGLE_include_directive : require
// Motion vectors of a moving mesh. engine/Gfx/MotionVectors.cpp
layout(location = 0) in vec3 inPosition;

#include "motion_vectors_common.glsl"

void main() {
    writeMotion(vec4(inPosition, 1.0), vec4(inPosition, 1.0));
}
