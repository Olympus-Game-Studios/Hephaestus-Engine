#version 460
#extension GL_GOOGLE_include_directive : require
// Render targets (engine/Gfx/RenderTargets.h): meshes drawn unlit into an off-screen image the UI shows, over a
// transparent background. Material decoding matches triangle.frag (its UBOs, layers and albedo texture).
#define MAX_TEXTURE_SLOTS 512 // engine/Gfx/MaterialTextureSlots.h
layout(location = 0) in vec3 fragColor;
layout(location = 1) in vec2 fragTexCoord;
layout(location = 2) in vec2 fragLightmapUV;

layout(location = 0) out vec4 outColor;

// Layout must match EngineFrameRenderer.cpp:RenderTargetPushConstants. encodeSrgb: the image is UNORM (the UI's
// images are sRGB encoded bytes then), so the colour is encoded here; an sRGB image encodes it itself.
layout(push_constant) uniform RenderTargetPush {
    mat4 modelViewProj;
    uint encodeSrgb;
} pc;

layout(std140, set = 0, binding = 0) uniform UBO {
    mat4 view;
    mat4 proj;
    vec3 viewPos;
    float shadingMode; // 0 = Lit, 1 = Unlit (Wireframe uses polygon mode)
    float time;        // seconds since the renderer started, for material graphs
} ubo;

// Material properties (set via push constants or additional descriptor sets)
layout(std140, set = 0, binding = 1) uniform MaterialUBO {
    vec3 albedo;              // offset 0, size 12 (padded to 16 in std140)
    float albedoPadding;      // offset 12, explicit padding
    float metallic;           // offset 16
    uint emissiveTextureIndex; // offset 20: glow map; 0: none
    float metallicPadding1;   // offset 24
    float metallicPadding2;   // offset 28
    vec3 emissive;            // offset 32, size 12 (padded to 16 in std140)
    float emissivePadding;    // offset 44, explicit padding
    float roughness;          // offset 48
    float ao;                 // offset 52
    float emissiveStrength;   // offset 56
    uint useAlbedoTexture;    // offset 60
    uint albedoTextureIndex;  // offset 64
    uint useNormalTexture;    // offset 68
    uint normalTextureIndex;  // offset 72
    uint useRoughnessTexture; // offset 76
    uint roughnessTextureIndex; // offset 80
    uint useMetallicTexture;  // offset 84
    uint metallicTextureIndex; // offset 88
    uint useAoTexture;        // offset 92
    uint aoTextureIndex;      // offset 96
    uint useWorldAlignedTexture; // offset 100
    float worldTextureScale;  // offset 104
    float reflectionStrength; // offset 108
    float specular;           // offset 112
    float opacity;            // offset 116
    float opacityMask;        // offset 120
    float refraction;         // offset 124 (reserved)
    uint blendMode;           // offset 128: 0 opaque, 1 alpha blend, 2 additive, 3 masked, 4 multiply, 5 multiply 2x
    uint textureChannels;     // offset 132: roughness, metallic, AO map channel, 2 bits each (0 R .. 3 A); 0x100 unlit
    uint graphParameterBase;  // offset 136
    uint deformBase;          // offset 140: the vertex deformation's first vec4 (triangle.vert); 0: none
    uvec4 graphTextureSlots[4]; // offset 144: texture slots a compiled material graph samples
    uint surfaceDetail;       // offset 208: triangle.frag's, unused here
    uint lightmapTextureIndex; // offset 212: baked lighting at the second UV set; 0: none
    uint layerCount;          // offset 216
    uint layerBase;           // offset 220: the layers' first vec4 in materialParameters
} material;

layout(std430, set = 0, binding = 9) readonly buffer MaterialParameters { vec4 materialParameters[]; };

layout(set = 0, binding = 3) uniform sampler2D materialTextures[MAX_TEXTURE_SLOTS];

#define LAYER_MIP_BIAS 0.0 // these images are never upscaled
#include "material_layers.glsl"

void main() {
    vec4 color;
    if (material.layerCount > 0u) {
        color = evaluateLayers();
    } else {
        color = vec4(material.albedo, 1.0);
        if (material.useAlbedoTexture != 0u) {
            color *= texture(materialTextures[material.albedoTextureIndex % MAX_TEXTURE_SLOTS], fragTexCoord);
        }
        color.rgb *= fragColor;
    }
    float alpha = clamp(material.opacity, 0.0, 1.0);
    if (material.blendMode == 3u) {
        if (alpha * color.a < clamp(material.opacityMask, 0.0, 1.0)) discard;
        alpha = 1.0;
    } else if (material.blendMode != 0u) {
        alpha *= clamp(color.a, 0.0, 1.0);
        if (alpha <= 0.002) discard;
    }
    vec3 rgb = clamp(color.rgb, 0.0, 1.0);
    if (pc.encodeSrgb != 0u) {
        rgb = mix(rgb * 12.92, 1.055 * pow(rgb, vec3(1.0 / 2.4)) - 0.055, step(vec3(0.0031308), rgb));
    }
    outColor = vec4(rgb, alpha);
}
