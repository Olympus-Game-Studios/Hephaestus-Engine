#version 450
#extension GL_GOOGLE_include_directive : require

layout(set = 0, binding = 0) uniform CameraUBO {
    mat4 view;
    mat4 projection;
    vec3 cameraPos;
    float padding;
} camera;

layout(std140, set = 1, binding = 0) uniform BoneUBO {
    mat4 boneMats[128];
} bones;

#include "instance_common.glsl"

layout(location = 0) in vec3 inPosition;
layout(location = 4) in uvec4 inJoints;
layout(location = 5) in vec4 inWeights;

layout(location = 0) flat out uint fragEntityId;

void main() {
    InstanceRow row = instanceRows.rows[currentInstanceRow()];
    mat4 skin = inWeights.x * bones.boneMats[inJoints.x] +
                inWeights.y * bones.boneMats[inJoints.y] +
                inWeights.z * bones.boneMats[inJoints.z] +
                inWeights.w * bones.boneMats[inJoints.w];
    gl_Position = camera.projection * camera.view * row.model * skin * vec4(inPosition, 1.0);
    fragEntityId = row.entityId;
}
