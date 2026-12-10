#version 460
#extension GL_GOOGLE_include_directive : require
#ifdef RAY_TRACED_SHADOWS
#extension GL_EXT_ray_query : require
#extension GL_EXT_buffer_reference : require
#extension GL_EXT_buffer_reference_uvec2 : require
#endif

#define MAX_TEXTURE_SLOTS 512 // engine/Gfx/MaterialTextureSlots.h
layout(location = 0) in vec3 fragWorldPos;
layout(location = 1) in vec3 fragNormal;
layout(location = 2) in vec3 fragColor;
layout(location = 3) in vec2 fragTexCoord;
layout(location = 4) in vec4 fragLightSpacePos;
layout(location = 5) flat in vec3 fragObjectPos;
layout(location = 6) in vec2 fragLightmapUV;
layout(location = 7) flat in mat3 fragNormalMatrix;

layout(location = 0) out vec4 outColor;

layout(std140, set = 0, binding = 0) uniform UBO {
    mat4 view;
    mat4 proj;
    vec3 viewPos;
    float shadingMode; // 0 = Lit, 1 = Unlit, 2 = Levels view, 3 = Light cost view (Wireframe uses polygon mode)
    float time;        // seconds since the renderer started, for material graphs
    float mipBias;     // material textures: log2(drawn / output size) while upscaling, so they keep output-size detail
} ubo;

// One texture layer of a layered material (engine/Scene/MaterialLayers.h, EngineFrameRenderer.cpp MaterialUBO::Layer).
struct MaterialLayerData {
    uvec4 config;    // x source (0 texture, 1 lightmap, 2 white) | 0x100 clamp | 0x200 environment UVs; y src | dst << 8 | alpha test << 16 | colour << 24;
                     // z frame count; w colour wave | alpha wave << 8
    uvec4 frames[2]; // texture slots of up to 8 frames
    vec4 colorWave;  // base, amplitude, phase, frequency
    vec4 alphaWave;
    vec4 constant;   // rgb constant colour, w frames a second
    vec4 uv0;        // scale xy, scroll xy (per second)
    vec4 uv1;        // rotation (degrees a second), turbulence amplitude, frequency, phase
    vec4 stretchWave; // tcMod stretch: base, amplitude, phase, frequency (function: config.w >> 16)
    vec4 specularOrigin; // alphaGen lightingSpecular's light (xyz, world space)
};

// Material properties (set via push constants or additional descriptor sets)
layout(std140, set = 0, binding = 1) uniform MaterialUBO {
    vec3 albedo;              // offset 0, size 12 (padded to 16 in std140)
    float albedoPadding;      // offset 12, explicit padding
    float metallic;           // offset 16
    float metallicPadding0;   // offset 20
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
    uint textureChannels;     // offset 132: roughness, metallic, AO map channel, 2 bits each (0 R .. 3 A)
    uint useLightmap;         // offset 136: baked lighting from lightmapTextureIndex at the second UV set
    uint lightmapTextureIndex; // offset 140
    uvec4 graphTextureSlots[4]; // offset 144: texture slots a compiled material graph samples
    uvec4 layerInfo;            // offset 208: x layer count, y use the emissive texture, z its slot
    MaterialLayerData layers[4]; // offset 224
    layout(offset = 896) uvec4 detailInfo; // surface detail (EngineFrameRenderer MaterialUBO::detail): x normals slot
                                           // (0 = none), z draw with the map's normals, w the Levels view's
                                           // version (low byte) and surface detail (0x100)
} material;

layout(set = 0, binding = 3) uniform sampler2D materialTextures[MAX_TEXTURE_SLOTS];
layout(set = 0, binding = 5) uniform sampler2D environmentMap;

// Lighting data
#define LIGHTING_SET 0
#define LIGHTING_BINDING 2
#include "lighting_common.glsl"

// Adaptive Lighting: every point and spot light of the frame (EngineFrameRenderer::LightGridLight), and a world-space
// grid whose cells list the lights reaching them, so a pixel only visits the lights that can light it.
struct GridLight {
    vec4 positionRange;   // xyz, range
    vec4 colorIntensity;  // rgb, intensity
    vec4 directionInner;  // spot: xyz direction, w inner cone (full aperture)
    vec4 attenuation;     // xyz constant/linear/quadratic, w outer cone (spot)
    vec4 shadow;          // as pointShadowParams / spotShadowParams
    vec4 kind;            // x = 0 point, 1 spot, 2 area; y = 1 when it adds onto baked light; z = 1 smooth falloff
                          // to its range (a glowing material's light)
                          // area: directionInner = facing (xyz) + half height, attenuation = right axis + half width
};
layout(std430, set = 0, binding = 9) readonly buffer GridLights {
    GridLight gridLights[];
};
layout(std430, set = 0, binding = 10) readonly buffer GridCells {
    uint gridCells[];  // per cell: first index, count; then the light indices
};
#define GI_SET 2
#include "probe_common.glsl"
#include "material_common.glsl"

float layerWave(uint function, vec4 wave) {
    if (function == 0u) {
        return 1.0;
    }
    if (function >= 7u) { // 7 noise: smooth, 8 random: a new value each period; both -1..1 (GF_NOISE, EF's random)
        float x = wave.z + wave.w * ubo.time;
        float i = floor(x);
        float a = fract(sin(i * 12.9898 + 78.233) * 43758.5453) * 2.0 - 1.0;
        if (function == 8u) return wave.x + wave.y * (a * 0.5 + 0.5);
        float b = fract(sin((i + 1.0) * 12.9898 + 78.233) * 43758.5453) * 2.0 - 1.0;
        float u = fract(x);
        return wave.x + wave.y * mix(a, b, u * u * (3.0 - 2.0 * u));
    }
    float t = fract(wave.z + wave.w * ubo.time);
    float f = t;                                          // 4 sawtooth
    if (function == 1u) f = sin(t * 6.28318530718);       // sin
    else if (function == 2u) f = 1.0 - 4.0 * abs(fract(t + 0.25) - 0.5); // triangle: 0, 1, 0, -1
    else if (function == 3u) f = t < 0.5 ? 1.0 : -1.0;    // square
    else if (function == 5u) f = 1.0 - t;                 // inverse sawtooth
    return wave.x + wave.y * f;
}

vec4 layerBlendFactor(uint factor, vec4 src, vec4 dst) {
    if (factor == 0u) return vec4(0.0);
    if (factor == 1u) return vec4(1.0);
    if (factor == 2u) return src;
    if (factor == 3u) return 1.0 - src;
    if (factor == 4u) return vec4(src.a);
    if (factor == 5u) return vec4(1.0 - src.a);
    if (factor == 6u) return dst;
    if (factor == 7u) return 1.0 - dst;
    if (factor == 8u) return vec4(dst.a);
    return vec4(1.0 - dst.a);
}

vec4 sampleLayer(MaterialLayerData layer) {
    uint source = layer.config.x & 0xFFu;
    if (source == 2u) {
        return vec4(1.0);
    }
    if (source == 1u) {
        return texture(materialTextures[material.lightmapTextureIndex % MAX_TEXTURE_SLOTS], fragLightmapUV);
    }
    vec2 uv = fragTexCoord;
    if ((layer.config.x & 0x200u) != 0u) { // environment: RB_CalcEnvironmentTexCoords, +Y up and id's left along -Z
        vec3 viewer = normalize(ubo.viewPos - fragWorldPos);
        vec3 n = normalize(fragNormal);
        vec3 r = n * 2.0 * dot(n, viewer) - viewer;
        uv = vec2(0.5 - r.z * 0.5, 0.5 - r.y * 0.5);
    }
    if (layer.uv1.y != 0.0) {
        float phase = layer.uv1.w + layer.uv1.z * ubo.time;
        uv += layer.uv1.y * sin(6.28318530718 * (phase + vec2(uv.y, uv.x) * 0.125));
    }
    uv *= layer.uv0.xy;
    if (layer.uv1.x != 0.0) {
        float angle = radians(-layer.uv1.x * ubo.time);
        vec2 centred = uv - 0.5;
        uv = vec2(cos(angle) * centred.x - sin(angle) * centred.y, sin(angle) * centred.x + cos(angle) * centred.y) + 0.5;
    }
    uint stretchFunction = (layer.config.w >> 16) & 0xFFu;
    if (stretchFunction != 0u) { // RB_CalcStretchTexCoords
        float p = 1.0 / max(abs(layerWave(stretchFunction, layer.stretchWave)), 0.001);
        uv = (uv - 0.5) * p + 0.5;
    }
    uv += fract(layer.uv0.zw * ubo.time);
    if ((layer.config.x & 0x100u) != 0u) {
        uv = clamp(uv, 0.0, 1.0);
    }
    uint frameCount = max(layer.config.z, 1u);
    uint frame = layer.constant.w > 0.0 ? uint(floor(ubo.time * layer.constant.w)) % frameCount : 0u;
    uint slot = frame < 4u ? layer.frames[0][frame] : layer.frames[1][frame - 4u];
    return texture(materialTextures[slot % MAX_TEXTURE_SLOTS], uv, ubo.mipBias);
}

// The layers drawn over each other in order, as multipass blending would leave them. A layer whose alpha test
// fails is skipped; on the first layer it discards the fragment.
vec4 evaluateLayers() {
    vec4 result = vec4(0.0);
    uint count = min(material.layerInfo.x, 4u);
    for (uint i = 0u; i < count; ++i) {
        MaterialLayerData layer = material.layers[i];
        vec4 src = sampleLayer(layer);
        uint colorMode = (layer.config.y >> 24) & 0xFFu;
        if (colorMode == 1u) src.rgb *= fragColor;
        else if (colorMode == 2u) src.rgb *= clamp(layerWave(layer.config.w & 0xFFu, layer.colorWave), 0.0, 1.0);
        else if (colorMode == 3u) src.rgb *= layer.constant.rgb;
        uint alphaFunction = (layer.config.w >> 8) & 0xFFu;
        if (alphaFunction == 10u) { // RB_CalcPortalAlpha: see-through near, solid from `base` metres away
            src.a = clamp(length(ubo.viewPos - fragWorldPos) / max(layer.alphaWave.x, 0.01), 0.0, 1.0);
        } else if (alphaFunction == 6u) { // RB_CalcSpecularAlpha: the light off the surface toward the eye, to the 4th power
            vec3 n = normalize(fragNormal);
            vec3 l = normalize(layer.specularOrigin.xyz - fragWorldPos);
            vec3 r = n * 2.0 * dot(n, l) - l;
            float s = max(dot(r, normalize(ubo.viewPos - fragWorldPos)), 0.0);
            src.a = s * s * s * s;
        } else if (alphaFunction != 0u) {
            src.a = clamp(layerWave(alphaFunction, layer.alphaWave), 0.0, 1.0);
        }
        uint alphaTest = (layer.config.y >> 16) & 0xFFu;
        bool fails = (alphaTest == 1u && src.a <= 0.0) || (alphaTest == 2u && src.a >= 0.5) ||
                     (alphaTest == 3u && src.a < 0.5);
        if (fails) {
            if (i == 0u) discard;
            continue;
        }
        if (i == 0u) {
            result = src;
        } else {
            result = src * layerBlendFactor(layer.config.y & 0xFFu, src, result) +
                     result * layerBlendFactor((layer.config.y >> 8) & 0xFFu, src, result);
        }
    }
    return result;
}
#define CASCADE_SET 2
#define CASCADE_SAMPLING
#include "cascade_common.glsl"
#include "probe_shading.glsl"

layout(set = 0, binding = 4) uniform sampler2D shadowMap;
layout(set = 0, binding = 6) uniform sampler2D localShadowAtlas;  // 8 x 4 tiles of 512 (EngineFrameRenderer::kLocalShadowTile)
layout(set = 0, binding = 7) uniform sampler2D previousFrame;  // rgb = last frame's HDR result, a = its depth
#ifdef RAY_TRACED_SHADOWS
layout(set = GI_SET, binding = 11) uniform accelerationStructureEXT sceneStructure;  // engine/Gfx/ProbeGI.cpp kScene
struct TraceInstance {
    vec4 albedo;
    vec4 emissive;
    uvec2 vertices;  // address of Vertex[] (engine/Gfx/Vertex.h, 13 floats each)
    uvec2 indices;   // address of uint[]
};
layout(std430, set = GI_SET, binding = 20) readonly buffer SceneInstances { TraceInstance sceneInstances[]; };
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer VertexFloats { float v[]; };
layout(buffer_reference, std430, buffer_reference_align = 4) readonly buffer IndexWords { uint i[]; };
#endif

// ═══════════════════════════════════════════════════════════════
// PBR FUNCTIONS
// ═══════════════════════════════════════════════════════════════

// Normal Distribution Function (GGX/Trowbridge-Reitz)
float DistributionGGX(vec3 N, vec3 H, float roughness) {
    float a = roughness * roughness;
    float a2 = a * a;
    float NdotH = max(dot(N, H), 0.0);
    float NdotH2 = NdotH * NdotH;
    
    float nom = a2;
    float denom = (NdotH2 * (a2 - 1.0) + 1.0);
    denom = PI * denom * denom;
    
    return nom / denom;
}

// Geometry Function (Schlick-GGX)
float GeometrySchlickGGX(float NdotV, float roughness) {
    float r = (roughness + 1.0);
    float k = (r * r) / 8.0;
    
    float nom = NdotV;
    float denom = NdotV * (1.0 - k) + k;
    
    return nom / denom;
}

// Smith's method for geometry obstruction
float GeometrySmith(vec3 N, vec3 V, vec3 L, float roughness) {
    float NdotV = max(dot(N, V), 0.0);
    float NdotL = max(dot(N, L), 0.0);
    float ggx2 = GeometrySchlickGGX(NdotV, roughness);
    float ggx1 = GeometrySchlickGGX(NdotL, roughness);
    
    return ggx1 * ggx2;
}

// Fresnel-Schlick approximation
vec3 fresnelSchlick(float cosTheta, vec3 F0) {
    return F0 + (1.0 - F0) * pow(clamp(1.0 - cosTheta, 0.0, 1.0), 5.0);
}

// Rougher surfaces read a blurrier (smaller) mip of the environment.
vec3 sampleEnvironmentReflection(vec3 direction, float roughness) {
    vec3 dir = normalize(direction);
    vec2 uv;
    uv.x = atan(dir.z, dir.x) / (2.0 * PI) + 0.5;
    uv.y = asin(clamp(dir.y, -1.0, 1.0)) / PI + 0.5;
    float lod = clamp(roughness, 0.0, 1.0) * float(textureQueryLevels(environmentMap) - 1);
    return textureLod(environmentMap, uv, lod).rgb;
}

// Screen-space reflection for GPUs without ray tracing: march along dir through last frame's depth (projected
// with last frame's camera) and return its colour where the ray passes just behind a surface. a = confidence,
// fading towards the screen edges and the end of the march; 0 where nothing on screen was hit.
vec4 screenSpaceReflection(vec3 origin, vec3 dir) {
    const int STEPS = 48;
    float nearPlane = lighting.ssrParams.y;
    // A per-pixel start offset that changes every frame turns step banding into noise the temporal pass removes.
    float jitter = fract(sin(dot(gl_FragCoord.xy, vec2(12.9898, 78.233))) * 43758.5453 +
                         lighting.rayReflectionParams.w * 0.6180339887);
    float stepLength = 0.08;
    vec3 p = origin + dir * stepLength * jitter;
    for (int i = 0; i < STEPS; ++i) {
        vec3 previous = p;
        p += dir * stepLength;
        stepLength *= 1.08;
        vec4 clip = lighting.previousViewProj * vec4(p, 1.0);
        if (clip.w <= nearPlane) return vec4(0.0);
        vec2 uv = clip.xy / clip.w * 0.5 + 0.5;
        if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return vec4(0.0);
        float sceneDepth = textureLod(previousFrame, uv, 0.0).a;  // linear depth (shaders/temporal_resolve.comp)
        float behind = clip.w - sceneDepth;
        if (behind > 0.0 && behind < max(0.25, stepLength * 2.0)) {
            // Bisect between the last point in front and this one for a sharper contact.
            for (int r = 0; r < 4; ++r) {
                vec3 mid = 0.5 * (previous + p);
                vec4 midClip = lighting.previousViewProj * vec4(mid, 1.0);
                vec2 midUV = midClip.xy / midClip.w * 0.5 + 0.5;
                float midScene = textureLod(previousFrame, midUV, 0.0).a;
                if (midClip.w > midScene) { p = mid; uv = midUV; } else { previous = mid; }
            }
            vec2 edge = smoothstep(vec2(0.0), vec2(0.1), uv) * smoothstep(vec2(0.0), vec2(0.1), 1.0 - uv);
            return vec4(textureLod(previousFrame, uv, 0.0).rgb, edge.x * edge.y * (1.0 - float(i) / float(STEPS)));
        }
    }
    return vec4(0.0);
}

// Point/spot shadow from one perspective tile, compared in linear depth so the bias is in metres.
float localShadow(int tile, vec3 lightPos, vec4 params) {
    const float TILE = 512.0;
    const float nearPlane = 0.05;  // kLocalShadowNear in engine/Gfx/EngineFrameRenderer.cpp
    float farPlane = params.z;
    vec3 geometricNormal = normalize(fragNormal);
    vec3 toLight = lightPos - fragWorldPos;
    float dist = length(toLight);
    float NdotL = clamp(dot(geometricNormal, toLight / max(dist, 1e-4)), 0.0, 1.0);
    float texelWorld = 2.0 * dist * params.w / TILE;
    vec3 shadowPos = fragWorldPos + geometricNormal * texelWorld * (0.5 + 1.5 * (1.0 - NdotL));
    vec4 clip = lighting.localShadowViewProj[tile] * vec4(shadowPos, 1.0);
    if (clip.w <= nearPlane) {
        return 1.0;
    }
    vec2 uv = clip.xy / clip.w * 0.5 + 0.5;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) {
        return 1.0;
    }
    vec2 tileOrigin = vec2(float(tile % 8), float(tile / 8));
    float receiver = clip.w - texelWorld * 1.5;
    float lit = 0.0;
    for (int y = -1; y <= 1; ++y) {
        for (int x = -1; x <= 1; ++x) {
            vec2 local = clamp(uv + vec2(x, y) / TILE, vec2(0.5 / TILE), vec2(1.0 - 0.5 / TILE));
            float depth = texture(localShadowAtlas, (tileOrigin + local) / vec2(8.0, 4.0)).r;
            float blocker = nearPlane * farPlane / (farPlane - depth * (farPlane - nearPlane));
            lit += receiver > blocker ? 0.0 : 1.0;
        }
    }
    return mix(1.0, lit / 9.0, params.y);
}

#ifdef RAY_TRACED_SHADOWS
bool rayOccluded(vec3 origin, vec3 dir, float maxDistance) {
    rayQueryEXT query;
    rayQueryInitializeEXT(query, sceneStructure, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, 0xFF,
                          origin, 0.0, dir, maxDistance);
    while (rayQueryProceedEXT(query)) {}
    return rayQueryGetIntersectionTypeEXT(query, true) != gl_RayQueryCommittedIntersectionNoneEXT;
}

vec3 rayOrigin() {
    return fragWorldPos + normalize(fragNormal) * 0.01;
}

vec3 hitVertex(VertexFloats vertices, uint index) {
    uint base = index * 13u;
    return vec3(vertices.v[base], vertices.v[base + 1u], vertices.v[base + 2u]);
}

// Radiance arriving along dir: what the ray hits, lit by the sun (traced shadow), point and spot lights
// (unshadowed) and the probe grids' indirect light, or the sky when it hits nothing. Textures at the hit are not
// sampled; each instance carries its first material's colour.
vec3 tracedReflection(vec3 origin, vec3 dir) {
    rayQueryEXT query;
    rayQueryInitializeEXT(query, sceneStructure, gl_RayFlagsOpaqueEXT, 0xFF, origin, 0.0, dir, 10000.0);
    while (rayQueryProceedEXT(query)) {}
    if (rayQueryGetIntersectionTypeEXT(query, true) != gl_RayQueryCommittedIntersectionTriangleEXT) {
        return lighting.environmentReflectionParams.y > 0.5
            ? sampleEnvironmentReflection(dir, 0.0) * lighting.environmentReflectionParams.x
            : skyRadiance(dir);
    }
    TraceInstance inst = sceneInstances[rayQueryGetIntersectionInstanceCustomIndexEXT(query, true)];
    uint primitive = uint(rayQueryGetIntersectionPrimitiveIndexEXT(query, true));
    IndexWords indices = IndexWords(inst.indices);
    VertexFloats vertices = VertexFloats(inst.vertices);
    vec3 a = hitVertex(vertices, indices.i[primitive * 3u]);
    vec3 b = hitVertex(vertices, indices.i[primitive * 3u + 1u]);
    vec3 c = hitVertex(vertices, indices.i[primitive * 3u + 2u]);
    mat3 objectToWorld = mat3(rayQueryGetIntersectionObjectToWorldEXT(query, true));
    vec3 n = normalize(transpose(inverse(objectToWorld)) * cross(b - a, c - a));
    if (dot(n, dir) > 0.0) n = -n;
    vec3 hitPos = origin + dir * rayQueryGetIntersectionTEXT(query, true);

    float sun = 1.0;
    if (lighting.dirLightDirIntensity.w > 0.0) {
        vec3 toSun = normalize(-lighting.dirLightDirIntensity.xyz);
        bool shadowed = lighting.dirShadowParams.w > 0.5 && rayOccluded(hitPos + n * 0.01, toSun, 10000.0);
        sun = dot(n, toSun) > 0.0 && !shadowed ? 1.0 : 0.0;
    }
    vec3 indirect = skyIrradiance(n);
    if (cascades.counts.w > 0) {
        vec4 probes = sampleCascades(hitPos, n, -dir);
        indirect = mix(indirect, probes.rgb * PI, probes.w);
    }
    return inst.albedo.rgb / PI * (directIrradiance(hitPos, n, sun) + indirect) + inst.emissive.rgb;
}

// A GGX half vector around N for a rough reflection; xi in [0,1)^2 (Walter et al. 2007).
vec3 sampleGGX(vec3 N, float roughness, vec2 xi) {
    float alpha = roughness * roughness;
    float phi = 2.0 * PI * xi.x;
    float cosTheta = sqrt((1.0 - xi.y) / (1.0 + (alpha * alpha - 1.0) * xi.y));
    float sinTheta = sqrt(1.0 - cosTheta * cosTheta);
    vec3 tangent = normalize(cross(abs(N.y) < 0.99 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0), N));
    vec3 bitangent = cross(N, tangent);
    return normalize(tangent * (sinTheta * cos(phi)) + bitangent * (sinTheta * sin(phi)) + N * cosTheta);
}

// Fraction of the sun's disc hidden from this fragment, from 8 rays spread over its angular size.
float tracedSunOcclusion(vec3 toSun) {
    float tanHalfSun = lighting.shadowBiasWorld.z;
    vec3 origin = rayOrigin();
    if (tanHalfSun <= 0.0) {
        return rayOccluded(origin, toSun, 10000.0) ? 1.0 : 0.0;
    }
    const int RAYS = 8;
    vec3 tangent = normalize(cross(abs(toSun.y) < 0.99 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0), toSun));
    vec3 bitangent = cross(toSun, tangent);
    float rotation = fract(sin(dot(fragWorldPos.xz, vec2(12.9898, 78.233))) * 43758.5453) * 6.2831853 +
                     lighting.rayReflectionParams.w * 2.39996323;
    float hidden = 0.0;
    for (int i = 0; i < RAYS; ++i) {
        float radius = sqrt((float(i) + 0.5) / float(RAYS)) * tanHalfSun;
        float angle = rotation + float(i) * 2.39996323;  // golden angle spiral over the disc
        vec3 dir = normalize(toSun + (tangent * cos(angle) + bitangent * sin(angle)) * radius);
        hidden += rayOccluded(origin, dir, 10000.0) ? 1.0 : 0.0;
    }
    return hidden / float(RAYS);
}

float tracedLocalShadow(vec3 lightPos, float strength) {
    vec3 origin = rayOrigin();
    vec3 toLight = lightPos - origin;
    float dist = length(toLight);
    bool hidden = dist > 0.02 && rayOccluded(origin, toLight / dist, dist - 0.01);
    return hidden ? 1.0 - strength : 1.0;
}
#endif

float pointShadowWith(vec4 params, vec3 lightPos) {
#ifdef RAY_TRACED_SHADOWS
    if (params.x < -1.5) {
        return tracedLocalShadow(lightPos, params.y);
    }
#endif
    if (params.x < 0.0) {
        return 1.0;
    }
    vec3 d = fragWorldPos - lightPos;
    vec3 a = abs(d);
    int face = a.x >= a.y && a.x >= a.z ? (d.x >= 0.0 ? 0 : 1)
             : a.y >= a.z ? (d.y >= 0.0 ? 2 : 3)
             : (d.z >= 0.0 ? 4 : 5);
    return localShadow(int(params.x) + face, lightPos, params);
}

float pointShadow(int light, vec3 lightPos) {
    return pointShadowWith(lighting.pointShadowParams[light], lightPos);
}

float spotShadowWith(vec4 params, vec3 lightPos) {
#ifdef RAY_TRACED_SHADOWS
    if (params.x < -1.5) {
        return tracedLocalShadow(lightPos, params.y);
    }
#endif
    return params.x < 0.0 ? 1.0 : localShadow(int(params.x), lightPos, params);
}

float spotShadow(int light, vec3 lightPos) {
    return spotShadowWith(lighting.spotShadowParams[light], lightPos);
}

// The light grid cell this fragment is in: x = first index into gridCells, y = count (0 outside the grid).
uvec2 lightGridCell() {
    if (lighting.lightGridMin.w < 0.5) return uvec2(0u);
    vec3 cell = floor((fragWorldPos - lighting.lightGridMin.xyz) / lighting.lightGridCells.w);
    if (any(lessThan(cell, vec3(0.0))) || any(greaterThanEqual(cell, lighting.lightGridCells.xyz))) return uvec2(0u);
    uvec3 c = uvec3(cell);
    uvec3 dims = uvec3(lighting.lightGridCells.xyz);
    uint index = (c.z * dims.y + c.y) * dims.x + c.x;
    return uvec2(gridCells[index * 2u], gridCells[index * 2u + 1u]);
}

// Fraction of the 16 Poisson taps in shadow for one cascade.
float cascadeOcclusion(int cascade, vec3 lightDir) {
    // Biases are sized from this cascade's texel footprint, so they stay a few centimetres near the camera
    // instead of a fixed fraction of the cascade's whole depth range (which leaked light at contact points).
    vec3 geometricNormal = normalize(fragNormal);
    float NdotL = clamp(dot(geometricNormal, lightDir), 0.0, 1.0);
    float texelWorld = lighting.cascadeTexelWorld[cascade];
    float normalOffset = texelWorld * (0.5 + 1.5 * (1.0 - NdotL)) + lighting.shadowBiasWorld.y;
    vec3 shadowPos = fragWorldPos + geometricNormal * normalOffset;
    float bias = (texelWorld + lighting.shadowBiasWorld.x) / lighting.cascadeDepthRange[cascade];

    vec4 cascadeLightSpace = lighting.cascadeViewProj[cascade] * vec4(shadowPos, 1.0);
    vec3 projCoords = cascadeLightSpace.xyz / cascadeLightSpace.w;
    projCoords.xy = projCoords.xy * 0.5 + 0.5;
    if (projCoords.z > 1.0 || projCoords.z < 0.0 ||
        any(lessThan(projCoords.xy, vec2(0.0))) || any(greaterThan(projCoords.xy, vec2(1.0)))) {
        return 0.0;
    }

    // Cascade 0: top-left, 1: top-right, 2: bottom-left, 3: bottom-right of the 2x2 atlas
    vec2 atlasOffset = vec2(float(cascade % 2), float(cascade / 2)) * 0.5;
    vec2 atlasUV = projCoords.xy * 0.5 + atlasOffset;
    float texelSize = lighting.dirShadowParams.z;
    // Keep filter taps inside this cascade's quadrant so they never read a neighbouring cascade.
    vec2 quadrantMin = atlasOffset + vec2(0.5 * texelSize);
    vec2 quadrantMax = atlasOffset + vec2(0.5 - 0.5 * texelSize);

    const vec2 poissonDisk[16] = vec2[](
        vec2(-0.9420, -0.3990), vec2( 0.9456, -0.7689),
        vec2(-0.0942, -0.9293), vec2( 0.3448,  0.2930),
        vec2(-0.9159,  0.4572), vec2(-0.8154, -0.8790),
        vec2(-0.3826,  0.2762), vec2( 0.9744,  0.7564),
        vec2( 0.4430, -0.1675), vec2( 0.1600,  0.8520),
        vec2(-0.5268, -0.6275), vec2( 0.7936,  0.1592),
        vec2(-0.2415,  0.9525), vec2( 0.5375, -0.8607),
        vec2(-0.6168,  0.7338), vec2( 0.1120, -0.3690)
    );

    // Per-fragment rotation from world position, turned further each frame so the temporal pass averages it
    float rotAngle = fract(sin(dot(fragWorldPos.xz, vec2(12.9898, 78.233))) * 43758.5453) * 6.2831853 +
                     lighting.rayReflectionParams.w * 2.39996323;
    mat2 rotation = mat2(cos(rotAngle), sin(rotAngle), -sin(rotAngle), cos(rotAngle));

    // Soft shadows (PCSS): the penumbra grows with the distance from the blocker to the receiver
    // times the sun's angular size, so contact shadows stay sharp and long shadows soften.
    const float MAX_TEXELS = 24.0;
    const float BLOCKER_SEARCH_METRES = 4.0;  // occluders further than this from the receiver soften no more
    float depthRange = lighting.cascadeDepthRange[cascade];
    float tanHalfSun = lighting.shadowBiasWorld.z;
    float receiver = projCoords.z - bias;
    // A zero sun size (or the Low tier) skips the blocker search and keeps a fixed narrow filter.
    float filterTexels = 1.5;
    if (tanHalfSun > 0.0) {
        float searchTexels = clamp(tanHalfSun * BLOCKER_SEARCH_METRES / texelWorld, 1.5, MAX_TEXELS);
        float blockerSum = 0.0;
        float blockers = 0.0;
        for (int i = 0; i < 16; i++) {
            vec2 sampleCoord = clamp(atlasUV + rotation * poissonDisk[i] * searchTexels * texelSize, quadrantMin, quadrantMax);
            float depth = texture(shadowMap, sampleCoord).r;
            if (depth < receiver) {
                blockerSum += depth;
                blockers += 1.0;
            }
        }
        if (blockers == 0.0) {
            return 0.0;
        }
        float blockerDistance = (receiver - blockerSum / blockers) * depthRange;
        filterTexels = clamp(blockerDistance * tanHalfSun / texelWorld, 1.5, MAX_TEXELS);
    }

    float shadow = 0.0;
    for (int i = 0; i < 16; i++) {
        vec2 sampleCoord = clamp(atlasUV + rotation * poissonDisk[i] * filterTexels * texelSize, quadrantMin, quadrantMax);
        float closestDepth = texture(shadowMap, sampleCoord).r;
        shadow += receiver > closestDepth ? 1.0 : 0.0;
    }
    return shadow / 16.0;
}

float sampleDirectionalShadow(vec4 lightSpacePos, vec3 normal, vec3 lightDir) {
    if (lighting.dirShadowParams.w < 0.5) {
        return 1.0;
    }
#ifdef RAY_TRACED_SHADOWS
    if (lighting.shadowBiasWorld.w > 0.5) {
        return 1.0 - tracedSunOcclusion(lightDir) * lighting.dirShadowParams.y;
    }
#endif

    // Engine LookAt maps forward to +Z, so view-space Z is positive for objects in front
    float viewDepth = (ubo.view * vec4(fragWorldPos, 1.0)).z;
    vec4 splits = lighting.cascadeSplits;
    if (viewDepth >= splits.w) {
        return 1.0;
    }
    int cascade = viewDepth < splits.x ? 0 : viewDepth < splits.y ? 1 : viewDepth < splits.z ? 2 : 3;

    // The last 10% of each cascade cross-fades into the next one, and the last 10% of the final
    // cascade fades the shadow out, so neither the cascade seams nor the shadow distance show as a line.
    float cascadeStart = cascade == 0 ? 0.0 : splits[cascade - 1];
    float band = 0.1 * (splits[cascade] - cascadeStart);
    float t = clamp((viewDepth - (splits[cascade] - band)) / max(band, 1e-4), 0.0, 1.0);
    float occlusion = cascadeOcclusion(cascade, lightDir);
    if (t > 0.0) {
        occlusion = cascade < 3 ? mix(occlusion, cascadeOcclusion(cascade + 1, lightDir), t)
                                : occlusion * (1.0 - t);
    }

    return 1.0 - occlusion * lighting.dirShadowParams.y;
}

// ═══════════════════════════════════════════════════════════════
// MAIN LIGHTING CALCULATION
// ═══════════════════════════════════════════════════════════════

// Applies a tangent-space normal map. Meshes carry no tangents, so the frame comes from screen-space derivatives.
vec3 perturbNormal(vec3 n, vec3 worldPos, vec2 uv, vec3 tangentNormal) {
    vec3 dp1 = dFdx(worldPos);
    vec3 dp2 = dFdy(worldPos);
    vec2 duv1 = dFdx(uv);
    vec2 duv2 = dFdy(uv);
    vec3 dp2perp = cross(dp2, n);
    vec3 dp1perp = cross(n, dp1);
    vec3 t = dp2perp * duv1.x + dp1perp * duv2.x;
    vec3 b = dp2perp * duv1.y + dp1perp * duv2.y;
    float scale = max(dot(t, t), dot(b, b));
    if (scale < 1e-20) {
        return n;
    }
    mat3 tbn = mat3(t * inversesqrt(scale), b * inversesqrt(scale), n);
    return normalize(tbn * tangentNormal);
}

#ifdef MATERIAL_GRAPH
#include "material_graph.glsl"
#else
#include "material_surface.glsl"
#endif

// A runtime light's smooth falloff to nothing at its range (LightComponent::addsToBakedLight).
float dynamicFalloff(float distance, float range) {
    float x = clamp(distance / range, 0.0, 1.0);
    float f = 1.0 - x * x; // broad like id Tech 3's dlight image, still nothing at the range
    return f * f;
}

// The dynamic lights (blasts, muzzle flashes) that add onto baked light, as id Tech 3's dlights do: a soft wrap
// round the surface so a blast against a wall lights it, and nothing behind it.
vec3 bakedDynamicLight(vec3 N) {
    vec3 sum = vec3(0.0);
    uvec2 cell = lightGridCell();
    for (uint k = 0u; k < cell.y; ++k) {
        GridLight light = gridLights[gridCells[cell.x + k]];
        if (light.kind.x > 0.5 || light.kind.y < 0.5) continue;
        vec3 L = light.positionRange.xyz - fragWorldPos;
        float range = light.positionRange.w;
        float distance = length(L);
        if (distance >= range) continue;
        float facing = clamp((dot(N, L / max(distance, 1e-4)) + 0.25) / 1.25, 0.0, 1.0);
        sum += light.colorIntensity.rgb * light.colorIntensity.w * dynamicFalloff(distance, range) * facing;
    }
    return sum;
}

// What a multiply blend multiplies the image behind by: the colour, faded by opacity toward the mode's neutral
// (white for multiply; mid grey for multiply 2x, whose blend doubles it).
vec3 multiplyColor(vec3 color, float opacity) {
    vec3 neutral = vec3(material.blendMode == 5u ? 0.5 : 1.0);
    return mix(neutral, color, opacity);
}

void main() {
    vec3 N = normalize(fragNormal);
    // Surface detail: a simpler version draws with the original's normals, baked over the second UV set.
    if (material.detailInfo.x != 0u && material.detailInfo.z != 0u) {
        vec4 detail = texture(materialTextures[material.detailInfo.x % MAX_TEXTURE_SLOTS], fragLightmapUV);
        if (detail.a > 0.5) N = normalize(fragNormalMatrix * (detail.xyz * 2.0 - 1.0));
    }
    vec3 V = normalize(ubo.viewPos - fragWorldPos);

    // Light cost view: how many point and spot lights each pixel evaluates (0 dark blue, 4 green, 8 yellow, 16+ red).
    if (ubo.shadingMode > 2.5) {
        const float count = float(lightGridCell().y);
        const float t = clamp(count / 16.0, 0.0, 1.0);
        vec3 heat = t < 0.25 ? mix(vec3(0.05, 0.05, 0.3), vec3(0.1, 0.4, 1.0), t / 0.25)
                  : t < 0.5  ? mix(vec3(0.1, 0.4, 1.0), vec3(0.2, 0.85, 0.3), (t - 0.25) / 0.25)
                  : t < 0.75 ? mix(vec3(0.2, 0.85, 0.3), vec3(1.0, 0.9, 0.2), (t - 0.5) / 0.25)
                             : mix(vec3(1.0, 0.9, 0.2), vec3(1.0, 0.15, 0.1), (t - 0.75) / 0.25);
        outColor = vec4(heat * (0.5 + 0.5 * abs(dot(N, V))), 1.0);
        return;
    }
    // Levels view: which version each mesh draws, so an artist sees where the simpler ones take over.
    if (ubo.shadingMode > 1.5) {
        const vec3 palette[5] = vec3[5](vec3(0.55), vec3(0.25, 0.75, 0.3), vec3(0.85, 0.8, 0.2), vec3(0.95, 0.5, 0.15),
                                        vec3(0.9, 0.2, 0.2));
        vec3 tint = palette[min(material.detailInfo.w & 0xFFu, 4u)];
        if ((material.detailInfo.w & 0x100u) != 0u) tint = mix(tint, vec3(0.3, 0.5, 1.0), 0.35);
        outColor = vec4(tint * (0.35 + 0.65 * abs(dot(N, V))), 1.0);
        return;
    }
    Surface surface = evaluateSurfaceCoverage(N);
    vec3 albedo = surface.albedo;
    float opacity = clamp(surface.opacity, 0.0, 1.0);
    if (material.blendMode == 3u) {
        if (opacity * surface.textureAlpha < clamp(surface.clipThreshold, 0.0, 1.0)) {
            discard;
        }
        opacity = 1.0;
    } else if (material.blendMode != 0u) {
        opacity *= surface.textureAlpha;
        if (opacity <= 0.002) {
            discard;
        }
    } else if (opacity < clamp(surface.clipThreshold, 0.0, 1.0)) {
        discard;
    }
    // Layers make the whole colour, lighting included (a lightmap is one of the layers).
    if (material.layerInfo.x > 0u) {
        vec4 layered = evaluateLayers();
        if (material.blendMode >= 4u) {
            outColor = vec4(multiplyColor(layered.rgb, clamp(layered.a, 0.0, 1.0) * opacity), 1.0);
            return;
        }
        if (material.blendMode == 2u) {
            outColor = vec4(layered.rgb * opacity, opacity);
        } else if (material.blendMode == 1u) {
            outColor = vec4(layered.rgb, clamp(layered.a, 0.0, 1.0) * opacity);
        } else {
            // id Tech 3 draws dlights over opaque surfaces as the image behind plus the image times the light.
            outColor = vec4(layered.rgb * (vec3(1.0) + bakedDynamicLight(N)), opacity);
        }
        return;
    }
    if (material.blendMode == 2u) {
        outColor = vec4((albedo + surface.emissive) * opacity, opacity);
        return;
    }
    if (material.blendMode >= 4u) {
        outColor = vec4(multiplyColor(albedo, opacity), 1.0);
        return;
    }

    // Unlit viewport mode: albedo (+ emissive), skip lighting
    if (ubo.shadingMode > 0.5) {
        outColor = vec4(albedo + surface.emissive, opacity);
        return;
    }

    // Baked lighting replaces every light, ambient and probe term.
    if (material.useLightmap != 0u) {
        vec3 baked = texture(materialTextures[material.lightmapTextureIndex % MAX_TEXTURE_SLOTS], fragLightmapUV).rgb;
        outColor = vec4(albedo * (baked + bakedDynamicLight(N)) + surface.emissive, opacity);
        return;
    }

    evaluateSurfaceShading(surface);
    N = surface.normal;
    float roughness = clamp(surface.roughness, 0.04, 1.0); // a multiplier above 1 can roughen a map; 0.04 avoids division by zero
    float ao = surface.ao;
    float metallic = clamp(surface.metallic, 0.0, 1.0);

    // Calculate F0 (base reflectivity)
    // Dielectrics have F0 around 0.04, metals use albedo as F0
    vec3 F0 = vec3(0.08 * clamp(surface.specular, 0.0, 1.0));
    F0 = mix(F0, albedo, metallic);
    
    // Reflectance equation
    vec3 Lo = vec3(0.0);
    
    // ── Directional Light ────────────────────────────────────
    if (lighting.dirLightDirIntensity.w > 0.0) {
        vec3 L = normalize(-lighting.dirLightDirIntensity.xyz);
        vec3 H = normalize(V + L);
        vec3 radiance = lighting.dirLightColor.rgb * lighting.dirLightDirIntensity.w;
        float shadowFactor = sampleDirectionalShadow(fragLightSpacePos, N, L);

        // Cook-Torrance BRDF
        float NDF = DistributionGGX(N, H, roughness);
        float G = GeometrySmith(N, V, L, roughness);
        vec3 F = fresnelSchlick(max(dot(H, V), 0.0), F0);
        
        vec3 numerator = NDF * G * F;
        float denominator = 4.0 * max(dot(N, V), 0.0) * max(dot(N, L), 0.0) + 0.0001;
        vec3 specular = numerator / denominator;
        
        // Energy conservation
        vec3 kS = F;
        vec3 kD = vec3(1.0) - kS;
        kD *= 1.0 - metallic;
        
        float NdotL = max(dot(N, L), 0.0);
        Lo += (kD * albedo / PI + specular) * radiance * NdotL * shadowFactor;
    }
    
    // ── Point and spot lights, from the light grid ───────────
    uvec2 gridCell = lightGridCell();
    for (uint k = 0u; k < gridCell.y; ++k) {
        GridLight gridLight = gridLights[gridCells[gridCell.x + k]];
        if (gridLight.kind.x > 0.5) continue;  // spots below
        vec3 lightPos = gridLight.positionRange.xyz;
        float range = gridLight.positionRange.w;
        vec3 lightColor = gridLight.colorIntensity.rgb;
        float intensity = gridLight.colorIntensity.w;
        vec3 attenuation = gridLight.attenuation.xyz;
        
        vec3 L = lightPos - fragWorldPos;
        float distance = length(L);
        
        // Skip if out of range
        if (distance > range) continue;
        
        L = L / distance; // Normalize
        vec3 H = normalize(V + L);
        
        float atten = gridLight.kind.y > 0.5 || gridLight.kind.z > 0.5 ? dynamicFalloff(distance, range)
                                                                         : calculateAttenuation(distance, attenuation);
        vec3 radiance = lightColor * intensity * atten * pointShadowWith(gridLight.shadow, lightPos);
        
        // Cook-Torrance BRDF
        float NDF = DistributionGGX(N, H, roughness);
        float G = GeometrySmith(N, V, L, roughness);
        vec3 F = fresnelSchlick(max(dot(H, V), 0.0), F0);
        
        vec3 numerator = NDF * G * F;
        float denominator = 4.0 * max(dot(N, V), 0.0) * max(dot(N, L), 0.0) + 0.0001;
        vec3 specular = numerator / denominator;
        
        vec3 kS = F;
        vec3 kD = vec3(1.0) - kS;
        kD *= 1.0 - metallic;
        
        float NdotL = max(dot(N, L), 0.0);
        Lo += (kD * albedo / PI + specular) * radiance * NdotL;
    }
    
    // ── Area lights: a glowing rectangle ─────────────────────
    // Representative points: diffuse from the panel's point nearest the surface, specular from the point nearest the
    // reflected view ray, so a panel lights softly and shows as a shape in glossy surfaces.
    for (uint k = 0u; k < gridCell.y; ++k) {
        GridLight gridLight = gridLights[gridCells[gridCell.x + k]];
        if (gridLight.kind.x < 1.5) continue;
        vec3 center = gridLight.positionRange.xyz;
        vec3 facing = gridLight.directionInner.xyz;
        vec3 right = gridLight.attenuation.xyz;
        vec3 up = cross(facing, right);
        float halfW = gridLight.attenuation.w;
        float halfH = gridLight.directionInner.w;
        float range = gridLight.positionRange.w - sqrt(halfW * halfW + halfH * halfH);
        vec3 offset = fragWorldPos - center;
        if (dot(offset, facing) <= 0.0) continue;  // behind the panel
        vec3 nearest = center + right * clamp(dot(offset, right), -halfW, halfW) + up * clamp(dot(offset, up), -halfH, halfH);
        vec3 toNearest = nearest - fragWorldPos;
        float distance = length(toNearest);
        if (distance > range) continue;
        vec3 Ld = toNearest / max(distance, 1e-4);
        vec3 R = reflect(-V, N);
        vec3 glint = nearest;
        float along = dot(R, facing);
        if (along < -1e-4) {
            vec3 hit = fragWorldPos + R * (dot(center - fragWorldPos, facing) / along) - center;
            glint = center + right * clamp(dot(hit, right), -halfW, halfW) + up * clamp(dot(hit, up), -halfH, halfH);
        }
        vec3 Ls = normalize(glint - fragWorldPos);
        float emission = max(dot(facing, -Ld), 0.0);  // a panel is brightest straight on
        vec3 radiance = gridLight.colorIntensity.rgb * gridLight.colorIntensity.w * dynamicFalloff(distance, range) *
                        emission * spotShadowWith(gridLight.shadow, center);
        vec3 H = normalize(V + Ls);
        float NdotLs = max(dot(N, Ls), 0.0);
        vec3 F = fresnelSchlick(max(dot(H, V), 0.0), F0);
        vec3 specular = DistributionGGX(N, H, roughness) * GeometrySmith(N, V, Ls, roughness) * F /
                        (4.0 * max(dot(N, V), 0.0) * NdotLs + 0.0001);
        vec3 kD = (vec3(1.0) - F) * (1.0 - metallic);
        Lo += (kD * albedo / PI * max(dot(N, Ld), 0.0) + specular * NdotLs) * radiance;
    }

    // ── Spot Lights ──────────────────────────────────────────
    for (uint k = 0u; k < gridCell.y; ++k) {
        GridLight gridLight = gridLights[gridCells[gridCell.x + k]];
        if (gridLight.kind.x < 0.5 || gridLight.kind.x > 1.5) continue;
        vec3 lightPos = gridLight.positionRange.xyz;
        float range = gridLight.positionRange.w;
        vec3 lightDir = gridLight.directionInner.xyz;
        float innerAngle = gridLight.directionInner.w;
        vec3 lightColor = gridLight.colorIntensity.rgb;
        float intensity = gridLight.colorIntensity.w;
        vec3 attenuation = gridLight.attenuation.xyz;
        float outerAngle = gridLight.attenuation.w;
        
        vec3 L = lightPos - fragWorldPos;
        float distance = length(L);
        
        // Skip if out of range
        if (distance > range) continue;
        
        L = L / distance; // Normalize (points from fragment to light)
        
        // Calculate spotlight cone falloff (need direction from light to fragment)
        vec3 lightToFrag = -L; // Invert to get direction from light to fragment
        float spotFalloff = calculateSpotlightFalloff(lightDir, lightToFrag, innerAngle, outerAngle);
        if (spotFalloff <= 0.0) continue;
        
        vec3 H = normalize(V + L);
        
        float atten = calculateAttenuation(distance, attenuation);
        vec3 radiance = lightColor * intensity * atten * spotFalloff * spotShadowWith(gridLight.shadow, lightPos);
        
        // Cook-Torrance BRDF
        float NDF = DistributionGGX(N, H, roughness);
        float G = GeometrySmith(N, V, L, roughness);
        vec3 F = fresnelSchlick(max(dot(H, V), 0.0), F0);
        
        vec3 numerator = NDF * G * F;
        float denominator = 4.0 * max(dot(N, V), 0.0) * max(dot(N, L), 0.0) + 0.0001;
        vec3 specular = numerator / denominator;
        
        vec3 kS = F;
        vec3 kD = vec3(1.0) - kS;
        kD *= 1.0 - metallic;
        
        float NdotL = max(dot(N, L), 0.0);
        Lo += (kD * albedo / PI + specular) * radiance * NdotL;
    }
    
    // ── Ambient Lighting ─────────────────────────────────────
    vec3 ambient = lighting.ambientColorIntensity.rgb * lighting.ambientColorIntensity.w * albedo * ao;
    if (lighting.environmentReflectionParams.z > 0.5) {
        vec3 irradiance = evaluateSkyIrradiance(N) * lighting.environmentReflectionParams.w;
        ambient = irradiance / PI * albedo * (1.0 - metallic) * ao;
    }
    if (cascades.counts.w > 0) {
        // Camera-following probe grids replace the sky light wherever they cover the surface.
        vec4 cascadeLight = sampleCascades(fragWorldPos, N, V);
        ambient = mix(ambient, cascadeLight.rgb * albedo * (1.0 - metallic) * ao, cascadeLight.w);
    }
    if (gi.probeCounts.w == 1) {
        // A placed volume overrides the grids inside it, fading out over one probe spacing outside it.
        vec3 halfExtent = 0.5 * gi.probeSpacing.xyz * vec3(gi.probeCounts.xyz - 1);
        vec3 center = gi.firstProbe.xyz + halfExtent;
        float spacing = max(max(gi.probeSpacing.x, gi.probeSpacing.y), max(gi.probeSpacing.z, 0.5));
        vec3 outside = max(abs(fragWorldPos - center) - halfExtent, vec3(0.0));
        float weight = clamp(1.0 - length(outside) / spacing, 0.0, 1.0);
        if (weight > 0.0) {
            vec3 probeLight = sampleProbeIrradiance(fragWorldPos, N, V) * gi.firstProbe.w;
            ambient = mix(ambient, probeLight * albedo * (1.0 - metallic) * ao, weight);
        }
    }
    vec3 color = ambient + Lo;

    // ── Reflections ──────────────────────────────────────────
    // High and Ultra trace a reflection ray on smooth enough surfaces (mirror on High, glossy too on Ultra);
    // anything rougher, and every surface below High, reflects the HDRI as before.
    bool traced = false;
#ifdef RAY_TRACED_SHADOWS
    float rayMode = lighting.rayReflectionParams.x;
    float cutoff = rayMode > 1.5 ? lighting.rayReflectionParams.z : lighting.rayReflectionParams.y;
    if (rayMode > 0.5 && material.reflectionStrength > 0.0 && roughness < cutoff) {
        vec3 R = reflect(-V, N);
        if (rayMode > 1.5 && roughness > 0.05) {
            // One GGX sample per pixel, a new one each frame (R2 sequence); the temporal pass averages them.
            vec2 xi = fract(sin(vec2(dot(fragWorldPos, vec3(12.9898, 78.233, 37.719)),
                                     dot(fragWorldPos, vec3(39.346, 11.135, 83.155)))) * 43758.5453 +
                            lighting.rayReflectionParams.w * vec2(0.7548776662, 0.5698402910));
            R = reflect(-V, sampleGGX(N, roughness, xi));
            if (dot(R, N) <= 0.0) R = reflect(-V, N);
        }
        vec3 reflected = tracedReflection(rayOrigin(), R);
        float roughnessFactor = 1.0 - clamp(roughness, 0.0, 1.0);
        roughnessFactor *= roughnessFactor;
        vec3 reflectionFresnel = fresnelSchlick(max(dot(N, V), 0.0), F0);
        color += reflected * reflectionFresnel * roughnessFactor * material.reflectionStrength * ao;
        traced = true;
    }
#endif
    if (!traced && cascades.counts.w > 0 && lighting.environmentReflectionParams.y < 0.5 &&
        material.reflectionStrength > 0.0) {
        // Too rough to trace and no HDRI: the probes' light from the reflection direction stands in for a
        // blurred reflection, so rough metals are not black.
        vec3 R = reflect(-V, N);
        vec4 probes = sampleCascades(fragWorldPos, R, V);
        vec3 reflected = mix(skyRadiance(R), probes.rgb, probes.w);
        float roughnessFactor = 1.0 - clamp(roughness, 0.0, 1.0);
        roughnessFactor *= roughnessFactor;
        color += reflected * fresnelSchlick(max(dot(N, V), 0.0), F0) * roughnessFactor * material.reflectionStrength * ao;
        traced = true;
    }
    if (!traced && lighting.ssrParams.x > 0.5 && material.reflectionStrength > 0.0 && roughness < 0.3) {
        // No ray tracing: what is on screen, with the HDRI (when there is one) where the march finds nothing.
        vec3 R = reflect(-V, N);
        vec4 ssr = screenSpaceReflection(fragWorldPos + normalize(fragNormal) * 0.02, R);
        vec3 fallback = lighting.environmentReflectionParams.y > 0.5
            ? sampleEnvironmentReflection(R, roughness) * lighting.environmentReflectionParams.x
            : vec3(0.0);
        float roughnessFactor = 1.0 - clamp(roughness, 0.0, 1.0);
        roughnessFactor *= roughnessFactor;
        color += mix(fallback, ssr.rgb, ssr.a) * fresnelSchlick(max(dot(N, V), 0.0), F0) * roughnessFactor *
                 material.reflectionStrength * ao;
        traced = true;
    }
    if (!traced && lighting.environmentReflectionParams.y > 0.5 && material.reflectionStrength > 0.0) {
        vec3 R = reflect(-V, N);
        vec3 envReflection = sampleEnvironmentReflection(R, roughness);
        float roughnessFactor = 1.0 - clamp(roughness, 0.0, 1.0);
        roughnessFactor *= roughnessFactor;
        vec3 reflectionFresnel = fresnelSchlick(max(dot(N, V), 0.0), F0);
        vec3 environmentSpecular = envReflection * reflectionFresnel * roughnessFactor *
                                   lighting.environmentReflectionParams.x *
                                   material.reflectionStrength * ao;
        color += environmentSpecular;
    }
    
    // Add emissive
    color += surface.emissive;

    outColor = vec4(color, opacity);
}
