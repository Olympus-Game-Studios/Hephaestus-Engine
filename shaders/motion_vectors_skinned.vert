#version 450
#extension GL_GOOGLE_include_directive : require
// Motion vectors of a skinned mesh: skinned by this frame's bones and by last frame's. engine/Gfx/MotionVectors.cpp
layout(location = 0) in vec3 inPosition;
layout(location = 4) in uvec4 inJoints;
layout(location = 5) in vec4 inWeights;

#include "motion_vectors_common.glsl"

layout(std140, set = 1, binding = 0) uniform CurrentBones {
    mat4 boneMats[128];
} bones;

layout(std140, set = 2, binding = 0) uniform PreviousBones {
    mat4 boneMats[128];
} previousBones;

void main() {
    mat4 skin = inWeights.x * bones.boneMats[inJoints.x] + inWeights.y * bones.boneMats[inJoints.y] +
                inWeights.z * bones.boneMats[inJoints.z] + inWeights.w * bones.boneMats[inJoints.w];
    mat4 lastSkin = inWeights.x * previousBones.boneMats[inJoints.x] + inWeights.y * previousBones.boneMats[inJoints.y] +
                    inWeights.z * previousBones.boneMats[inJoints.z] + inWeights.w * previousBones.boneMats[inJoints.w];
    writeMotion(skin * vec4(inPosition, 1.0), lastSkin * vec4(inPosition, 1.0));
}
