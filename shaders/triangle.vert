#version 450
#extension GL_GOOGLE_include_directive : require
layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec3 inColor;
layout(location = 3) in vec2 inTexCoord;
layout(location = 4) in vec2 inLightmapUV;

layout(std140, set = 0, binding = 0) uniform UBO {
    mat4 view;
    mat4 proj;
    vec3 viewPos;      // Camera position in world space
    float shadingMode;
    float time;        // seconds, as triangle.frag has it
} ubo;

layout(std140, set = 0, binding = 1) uniform MaterialUBO {
    layout(offset = 140) uint deformBase; // 0: still; else two vec4s of materialParameters
} material;
layout(std430, set = 0, binding = 9) readonly buffer MaterialParameters { vec4 materialParameters[]; };

// How far along its normal the material's deform wave pushes a vertex (StandardMaterialCompiler.cpp:PackDeform).
float deformAt(vec3 p) {
    vec4 wave = materialParameters[material.deformBase];             // base, amplitude, phase, frequency
    vec4 params = materialParameters[material.deformBase + 1u];      // x function (MaterialWave), y spread
    uint function = floatBitsToUint(params.x);
    if (function == 9u) return sin(inTexCoord.x * wave.x + ubo.time * wave.w) * wave.y; // RB_CalcBulgeVertexes: a sine along u
    float t = fract(wave.z + (p.x + p.y + p.z) * params.y + wave.w * ubo.time);         // RB_CalcDeformVertexes
    float f = t;
    if (function == 1u) f = sin(t * 6.28318530718);
    else if (function == 2u) f = 1.0 - 4.0 * abs(fract(t + 0.25) - 0.5);
    else if (function == 3u) f = t < 0.5 ? 1.0 : -1.0;
    else if (function == 5u) f = 1.0 - t;
    return wave.x + wave.y * f;
}

// Depth-layer transform applied after the instance's own (view-model rebase in play, otherwise identity).
layout(push_constant) uniform PushConstants {
    mat4 layer;
} pc;

#include "instance_common.glsl"

layout(std140, set = 0, binding = 2) uniform LightingUBO {
    mat4 dirLightViewProj;
    vec4 dirShadowParams;
    vec4 dirLightDirIntensity;      // xyz = direction, w = intensity
    vec4 dirLightColor;             // rgb = color, w = unused
    vec4 ambientColorIntensity;     // rgb = ambient color, w = ambient intensity
    vec4 environmentReflectionParams;
    vec4 pointLightPositions[16];
    vec4 pointLightColors[16];
    vec4 pointLightAttenuation[16];
    vec4 spotLightPositions[16];
    vec4 spotLightDirections[16];
    vec4 spotLightColors[16];
    vec4 spotLightAttenuation[16];
    int pointLightCount;
    int spotLightCount;
    int cascadeCount;
    float csmPadding1;
    mat4 cascadeViewProj[4];
    vec4 cascadeSplits;
} lighting;

layout(location = 0) out vec3 fragWorldPos;
layout(location = 1) out vec3 fragNormal;
layout(location = 2) out vec3 fragColor;
layout(location = 3) out vec2 fragTexCoord;
layout(location = 4) out vec4 fragLightSpacePos;
layout(location = 5) flat out vec3 fragObjectPos;
layout(location = 6) out vec2 fragLightmapUV;
layout(location = 7) flat out mat3 fragNormalMatrix; // surface detail maps hold object-space normals

layout(constant_id = 1) const bool EXTENDED_LIGHTING = false; // as triangle.frag has it

void main() {
    mat4 model = pc.layer * instanceRows.rows[currentInstanceRow()].model;
    vec4 worldPos = model * vec4(inPosition, 1.0);
    // Transform normal to world space
    mat3 normalMatrix = mat3(transpose(inverse(mat3(model))));
    fragNormal = normalize(normalMatrix * inNormal);
    if (material.deformBase != 0u) worldPos.xyz += fragNormal * deformAt(worldPos.xyz);
    gl_Position = ubo.proj * ubo.view * worldPos;
    
    fragWorldPos = worldPos.xyz;
    fragLightSpacePos = lighting.dirLightViewProj * worldPos;
    fragObjectPos = model[3].xyz;
    
    fragColor = inColor;
    fragTexCoord = inTexCoord;
    fragLightmapUV = inLightmapUV;
    if (EXTENDED_LIGHTING) fragNormalMatrix = normalMatrix;
}
