#version 450
#extension GL_GOOGLE_include_directive : require
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 3) in vec2 inTexCoord;

// Layout must match EngineFrameRenderer.cpp:MaskedShadowPushConstants.
layout(push_constant) uniform MaskedShadowPush {
    mat4 lightViewProj;
    vec4 reserved[3];
    uint albedoTextureIndex;
    float opacity;
    float clipThreshold;
    float worldTextureScale;
} pc;

#include "instance_common.glsl"

layout(location = 0) out vec2 fragTexCoord;
layout(location = 1) out vec3 fragWorldPos;
layout(location = 2) out vec3 fragNormal;

void main() {
    mat4 model = instanceRows.rows[currentInstanceRow()].model;
    vec4 worldPos = model * vec4(inPosition, 1.0);
    fragWorldPos = worldPos.xyz;
    fragNormal = normalize(transpose(inverse(mat3(model))) * inNormal);
    fragTexCoord = inTexCoord;
    gl_Position = pc.lightViewProj * worldPos;
}
