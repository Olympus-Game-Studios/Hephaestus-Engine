#version 450
#extension GL_GOOGLE_include_directive : require
layout(location = 0) in vec3 inPosition;

layout(push_constant) uniform ShadowPush {
    mat4 lightViewProj;
} pc;

#include "instance_common.glsl"

void main() {
    gl_Position = pc.lightViewProj * instanceRows.rows[currentInstanceRow()].model * vec4(inPosition, 1.0);
}
