#version 450
#extension GL_GOOGLE_include_directive : require

// Entity ID picking vertex shader: the instance row supplies the transform and the ID.

layout(set = 0, binding = 0) uniform CameraUBO {
    mat4 view;
    mat4 projection;
    vec3 cameraPos;
    float padding;
} camera;

#include "instance_common.glsl"

layout(location = 0) in vec3 inPosition;

layout(location = 0) flat out uint fragEntityId;

void main() {
    InstanceRow row = instanceRows.rows[currentInstanceRow()];
    gl_Position = camera.projection * camera.view * row.model * vec4(inPosition, 1.0);
    fragEntityId = row.entityId;
}
