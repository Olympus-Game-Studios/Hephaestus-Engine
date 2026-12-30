#version 450
// Render targets (engine/Gfx/RenderTargets.h): meshes drawn unlit into an off-screen image the UI shows.
layout(location = 0) in vec3 inPosition;
layout(location = 2) in vec3 inColor;
layout(location = 3) in vec2 inTexCoord;
layout(location = 4) in vec2 inLightmapUV;

// Layout must match EngineFrameRenderer.cpp:RenderTargetPushConstants.
layout(push_constant) uniform RenderTargetPush {
    mat4 modelViewProj;
    uint encodeSrgb;
} pc;

layout(location = 0) out vec3 fragColor;
layout(location = 1) out vec2 fragTexCoord;
layout(location = 2) out vec2 fragLightmapUV;

void main() {
    gl_Position = pc.modelViewProj * vec4(inPosition, 1.0);
    fragColor = inColor;
    fragTexCoord = inTexCoord;
    fragLightmapUV = inLightmapUV;
}
