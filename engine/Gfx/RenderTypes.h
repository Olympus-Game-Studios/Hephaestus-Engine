#pragma once

#include "../Core/Math.h"
#include "../Scene/MaterialLayers.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <vector>

/**
 * @file RenderTypes.h
 * @brief What meshes, materials, lights and environments look like to rendering, without the ECS. The Scene's rendering
 * components (Scene/Components.h) are these types under other names; standalone hosts fill them directly.
 */

struct RenderMesh {
    AABB localBounds; // Bounding box in local space
    bool visible = true;
    bool hideInGame = false;
    /// In play, drawn in the active camera's view frame (+X forward, +Y up, +Z right relative to the camera
    /// entity), in its own depth range so it never clips into the world, and casts no shadows.
    bool viewModel = false;
    /// In play, drawn in the view model depth range so world geometry never covers it, but at its own world
    /// transform and the camera's field of view, such as the player's own first-person body.
    bool drawOverWorld = false;
    /// False keeps the mesh out of shadow maps, such as the player's own first-person body.
    bool castShadows = true;
    // Editor-only: when not visible, still draw a selection-style outline and allow viewport picking.
    bool showHiddenOutline = false;
    bool backfaceCulling = false;
    bool previewGhost = false;  // drawn as a plain see-through tint, for editor previews (never saved)
    bool meshImported = false;
    /// Stamped only by CharacterRuntime bind. Never authored or serialized.
    bool runtimeGenerated = false;
    int submeshCount = 0; // Number of submeshes (material slots) in the imported mesh
    static constexpr size_t InvalidMesh = std::numeric_limits<size_t>::max();
    size_t meshHandle = InvalidMesh;
    std::string meshAssetPath;
    std::vector<int> materialIndices;
    std::vector<std::string> appliedMaterialPaths; // Tracks which material file is applied to each slot
    /// Runtime-only GPU handles for extra skinned mesh parts (part 0 is meshHandle).
    /// Never authored or serialized.
    std::vector<size_t> meshPartHandles;
    /// A render target's UI image id (engine/Gfx/RenderTargets.h): the mesh is drawn only into that off-screen image,
    /// unlit, and not in the view, its shadows or editor picking. Empty: drawn as usual.
    std::string renderTarget;

    RenderMesh() 
        : localBounds(Vec3(-0.5f, -0.5f, -0.5f), Vec3(0.5f, 0.5f, 0.5f)) {}

    RenderMesh(const AABB& bounds) 
        : localBounds(bounds) {}

    void SetMesh(size_t handle, const AABB& bounds, std::string assetPath = {}, bool imported = false, int submeshes = 0) {
        meshHandle = handle;
        localBounds = bounds;
        meshAssetPath = std::move(assetPath);
        meshImported = imported;
        submeshCount = submeshes;
    }

    bool HasValidMesh() const {
        return meshHandle != InvalidMesh;
    }

    AABB GetWorldBounds(const Mat4& worldMatrix) const {
        // Transform the 8 corners of the local bounding box
        Vec3 corners[8] = {
            Vec3(localBounds.min.x, localBounds.min.y, localBounds.min.z),
            Vec3(localBounds.max.x, localBounds.min.y, localBounds.min.z),
            Vec3(localBounds.min.x, localBounds.max.y, localBounds.min.z),
            Vec3(localBounds.max.x, localBounds.max.y, localBounds.min.z),
            Vec3(localBounds.min.x, localBounds.min.y, localBounds.max.z),
            Vec3(localBounds.max.x, localBounds.min.y, localBounds.max.z),
            Vec3(localBounds.min.x, localBounds.max.y, localBounds.max.z),
            Vec3(localBounds.max.x, localBounds.max.y, localBounds.max.z),
        };


        // Transform first corner to initialize bounds
        Vec3 transformed = Mat4::TransformPoint(worldMatrix, corners[0]);
        AABB worldBounds(transformed, transformed);

        // Expand bounds to include all corners
        for (int i = 1; i < 8; ++i) {
            transformed = Mat4::TransformPoint(worldMatrix, corners[i]);

            if (transformed.x < worldBounds.min.x) worldBounds.min.x = transformed.x;
            if (transformed.y < worldBounds.min.y) worldBounds.min.y = transformed.y;
            if (transformed.z < worldBounds.min.z) worldBounds.min.z = transformed.z;

            if (transformed.x > worldBounds.max.x) worldBounds.max.x = transformed.x;
            if (transformed.y > worldBounds.max.y) worldBounds.max.y = transformed.y;
            if (transformed.z > worldBounds.max.z) worldBounds.max.z = transformed.z;
        }

        return worldBounds;
    }
};

inline std::vector<size_t> RuntimeMeshPartHandles(const RenderMesh& mesh) {
    if (!mesh.meshPartHandles.empty()) {
        return mesh.meshPartHandles;
    }
    if (mesh.HasValidMesh()) {
        return {mesh.meshHandle};
    }
    return {};
}

/// How a material's surface combines with what is behind it.
enum class MaterialBlendMode : uint32_t {
    Opaque = 0,     ///< writes depth; opacity below opacityMask is cut out
    AlphaBlend = 1, ///< lit, blended by opacity times the albedo texture's alpha, drawn after opaque surfaces
    Additive = 2,   ///< unlit, (albedo + emissive) times opacity added to the image; for flashes and glows
    Masked = 3,     ///< opaque pass and shadows; opacity times the albedo texture's alpha below opacityMask is cut out
    Multiply = 4,   ///< unlit, the image behind times the colour (white leaves it); opacity fades toward white. Stains, shadows
    Multiply2x = 5, ///< unlit, the image behind times twice the colour (mid grey leaves it), so it can lighten and darken. Decals
};

/// File-format name of a blend mode, as written to "blendMode" in .hematerial files.
inline const char* MaterialBlendModeName(MaterialBlendMode mode) {
    switch (mode) {
    case MaterialBlendMode::AlphaBlend: return "alphaBlend";
    case MaterialBlendMode::Additive: return "additive";
    case MaterialBlendMode::Masked: return "masked";
    case MaterialBlendMode::Multiply: return "multiply";
    case MaterialBlendMode::Multiply2x: return "multiply2x";
    default: return "opaque";
    }
}

/// Unknown names read as Opaque, matching files written before a mode existed.
inline MaterialBlendMode MaterialBlendModeFromName(std::string_view name) {
    if (name == "alphaBlend") return MaterialBlendMode::AlphaBlend;
    if (name == "additive") return MaterialBlendMode::Additive;
    if (name == "masked") return MaterialBlendMode::Masked;
    if (name == "multiply") return MaterialBlendMode::Multiply;
    if (name == "multiply2x") return MaterialBlendMode::Multiply2x;
    return MaterialBlendMode::Opaque;
}

/// AlphaBlend, Additive and the multiply modes are sorted and drawn after opaque surfaces and cast no shadows.
inline bool IsTranslucentBlendMode(MaterialBlendMode mode) {
    return mode == MaterialBlendMode::AlphaBlend || mode == MaterialBlendMode::Additive ||
           mode == MaterialBlendMode::Multiply || mode == MaterialBlendMode::Multiply2x;
}

/**
 * Material component - defines surface properties for rendering
 * Uses PBR (Physically Based Rendering) workflow with full texture support
 */
struct RenderMaterial {
    // Base material properties
    Vec3 albedo;        // Base color (diffuse color)
    float metallic;     // 0 = dielectric, 1 = metal
    float roughness;    // 0 = smooth/glossy, 1 = rough/matte
    float ao;           // Ambient occlusion (0-1)
    Vec3 emissive;      // Self-illumination color
    float emissiveStrength; // Multiplier for emissive
    // How much the glow lights its surroundings (0 = it only glows). The renderer places a soft light at each mesh
    // using the material, sized from the mesh, so glowing panels and screens light the room in every quality tier.
    float emissiveLight = 0.0f;
    float reflectionStrength; // Per-material environment reflection multiplier
    float specular;     // Dielectric specular reflectance scale
    float opacity;      // Surface opacity (1 = opaque)
    float opacityMask;  // Mask threshold/input for cutout workflows
    float refraction;   // Reserved for future translucent/refraction shaders
    MaterialBlendMode blendMode = MaterialBlendMode::Opaque;
    
    // Channel (0 R, 1 G, 2 B, 3 A) each scalar map is read from, so one packed ORM-style texture can feed all three
    uint32_t roughnessChannel = 0;
    uint32_t metallicChannel = 0;
    uint32_t aoChannel = 0;

    float worldTextureScale = 1.0f;  // Scale factor for world-space UV (1.0 = 1 meter per texture repeat)

    // The flags sit together: scenes hold two of these per object and compare them every frame, so padding costs time.
    bool useAlbedoTexture = false;
    bool useNormalTexture = false;
    bool useRoughnessTexture = false;
    bool useMetallicTexture = false;
    bool useAoTexture = false;
    bool useLightmap = false;
    bool useWorldAlignedTexture = false; // Textures use world position instead of UV coordinates
    bool useEmissiveTexture = false;
    bool unusedFlags[4] = {};            // up to the paths, so operator== reads no padding

    std::string albedoTexturePath;
    std::string normalTexturePath;
    std::string roughnessTexturePath; // can be packed in G channel or standalone
    std::string metallicTexturePath;  // typically B channel of ORM map or standalone
    std::string aoTexturePath;
    /// Baked lighting sampled at the mesh's second UV set; replaces dynamic lighting when used
    std::string lightmapTexturePath;
    /// Glow colour: multiplies emissive * emissiveStrength, so set emissive (white for the map as it is) to see it
    std::string emissiveTexturePath;

    /// Texture layers drawn over each other in order (see MaterialLayers.h); when present they make the whole colour
    std::vector<MaterialLayer> layers;

    /// id Tech 3's deformVertexes wave: vertices pushed along their normals by the wave (metres), its phase offset by
    /// (x + y + z) * deformSpread so the surface ripples. Function None: still.
    MaterialWave deformWave;
    float deformSpread = 0.0f;

    /// Every member: the renderer's change detection (RenderScene) runs this for every object every frame, so the
    /// plain values are compared as one block. A new field must be added here (see the size check below).
    bool operator==(const RenderMaterial& other) const;

    RenderMaterial()
        : albedo(1.0f, 1.0f, 1.0f)
        , metallic(0.0f)
        , roughness(0.5f)
        , ao(1.0f)
        , emissive(0.0f, 0.0f, 0.0f)
        , emissiveStrength(0.0f)
        , reflectionStrength(1.0f)
        , specular(0.5f)
        , opacity(1.0f)
        , opacityMask(1.0f)
        , refraction(0.0f)
    {}

    RenderMaterial(const Vec3& color)
        : albedo(color)
        , metallic(0.0f)
        , roughness(0.5f)
        , ao(1.0f)
        , emissive(0.0f, 0.0f, 0.0f)
        , emissiveStrength(0.0f)
        , reflectionStrength(1.0f)
        , specular(0.5f)
        , opacity(1.0f)
        , opacityMask(1.0f)
        , refraction(0.0f)
    {}
};

static_assert(offsetof(RenderMaterial, albedoTexturePath) == 96 &&
                  sizeof(RenderMaterial) == 96 + 7 * sizeof(std::string) + sizeof(std::vector<MaterialLayer>) +
                                                   sizeof(MaterialWave) + sizeof(float),
              "RenderMaterial changed: compare the new field in operator==");

inline bool RenderMaterial::operator==(const RenderMaterial& other) const
{
    auto same = [](const std::string& a, const std::string& b) {
        return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size()) == 0);
    };
    return std::memcmp(static_cast<const void*>(this), static_cast<const void*>(&other),
                       offsetof(RenderMaterial, albedoTexturePath)) == 0 &&
           same(albedoTexturePath, other.albedoTexturePath) && same(normalTexturePath, other.normalTexturePath) &&
           same(roughnessTexturePath, other.roughnessTexturePath) &&
           same(metallicTexturePath, other.metallicTexturePath) && same(aoTexturePath, other.aoTexturePath) &&
           same(lightmapTexturePath, other.lightmapTexturePath) &&
           same(emissiveTexturePath, other.emissiveTexturePath) && layers == other.layers &&
           deformWave == other.deformWave && deformSpread == other.deformSpread;
}

/**
 * Light types supported by the engine
 */
enum class LightType {
    Directional,  // Sunlight, infinite distance
    Point,        // Omni-directional point source
    Spot,         // Cone-shaped light
    Area          // A glowing rectangle (a light panel, a window): soft light from its whole face, along its -Z
};

/**
 * Light component - adds illumination to the scene
 */
struct RenderLight {
    LightType type;
    bool enabled;          // Whether the light is active
    Vec3 color;
    float intensity;
    
    // Point & Spot light attenuation
    float range;           // Maximum distance
    float constant;        // Constant attenuation factor
    float linear;          // Linear attenuation factor
    float quadratic;       // Quadratic attenuation factor
    
    // Spot light specific
    float innerConeAngle;  // Inner cone in radians
    float outerConeAngle;  // Outer cone in radians
    
    // Directional light specific
    Vec3 direction;        // For directional lights (world space)
    
    // Shadow settings (primarily for directional lights)
    bool castShadows;      // Whether this light casts shadows
    bool shadowAutoFit;    // Automatically fit shadow frustum to camera view distance
    float shadowBias;      // Bias to prevent shadow acne (0.0001 - 0.01)
    float shadowNormalBias; // Normal bias to reduce peter-panning
    float shadowStrength;  // How dark shadows are (0.0 = no shadow, 1.0 = full black)
    float shadowDistance;  // How far shadows extend from camera (used when shadowAutoFit=false)
    float shadowExtent;    // Size of orthographic shadow frustum (used when shadowAutoFit=false)
    float shadowMaxDistance; // Max shadow range when auto-fit is on (caps camera farPlane)
    float sunAngularDiameter; // Directional only: apparent sun size in degrees; sets how fast shadows soften with distance
    bool rayTracedShadows;   // Trace this light's shadow with ray queries on GPUs that support them
    bool addsToBakedLight = false; // Point only, runtime only: also brightens lightmapped and layered surfaces (id Tech 3 dynamic lights)
    // Which lights get the limited shadow slots: Automatic ranks by how much the light adds to the view; High and Low
    // weight that, Always keeps a shadow whenever it reaches the view.
    enum class ShadowPriority : int { Low = -1, Automatic = 0, High = 1, Always = 2 };
    ShadowPriority shadowPriority = ShadowPriority::Automatic;
    // Area lights: the rectangle's size in metres (along the light's X and Y).
    float areaWidth = 1.0f;
    float areaHeight = 1.0f;

    /// shadowStrength of a stored light that does not say: the default before it became 1.
    static constexpr float kUnstoredShadowStrength = 0.7f;

    RenderLight()
        : type(LightType::Point)
        , enabled(true)
        , color(1.0f, 1.0f, 1.0f)
        , intensity(1.0f)
        , range(10.0f)
        , constant(1.0f)
        , linear(0.09f)
        , quadratic(0.032f)
        , innerConeAngle(0.785f)  // 45 degrees
        , outerConeAngle(0.959f)  // 55 degrees
        , direction(0.0f, -1.0f, 0.0f)
        , castShadows(true)
        , shadowAutoFit(true)
        , shadowBias(0.002f)
        , shadowNormalBias(0.01f)
        , shadowStrength(1.0f)
        , shadowDistance(500.0f)
        , shadowExtent(500.0f)
        , shadowMaxDistance(500.0f)
        , sunAngularDiameter(1.0f)
        , rayTracedShadows(false)
    {}

    // Factory methods for common light types
    static RenderLight CreateDirectional(const Vec3& dir, const Vec3& color = Vec3(1, 1, 1), float intensity = 1.0f, bool castShadows = true) {
        RenderLight light;
        light.type = LightType::Directional;
        light.direction = vnorm(dir);
        light.color = color;
        light.intensity = intensity;
        light.castShadows = castShadows;
        return light;
    }

    static RenderLight CreatePoint(const Vec3& color = Vec3(1, 1, 1), float intensity = 1.0f, float range = 10.0f) {
        RenderLight light;
        light.type = LightType::Point;
        light.color = color;
        light.intensity = intensity;
        light.range = range;
        return light;
    }

    static RenderLight CreateSpot(const Vec3& color = Vec3(1, 1, 1), float intensity = 1.0f, 
                                     float range = 10.0f, float innerAngle = 0.785f, float outerAngle = 0.959f) {
        RenderLight light;
        light.type = LightType::Spot;
        light.color = color;
        light.intensity = intensity;
        light.range = range;
        light.innerConeAngle = innerAngle;
        light.outerConeAngle = outerAngle;
        return light;
    }
};

/**
 * Environment component - controls scene background and environment
 */
struct RenderEnvironment {
    enum class BackgroundType {
        SolidColor,
        HDRI
    };

    BackgroundType type;
    Vec3 solidColor;           // Used when type == SolidColor
    std::string hdriPath;      // Path to HDRI/EXR file when type == HDRI
    float hdriIntensity;       // Brightness multiplier for HDRI
    float rotationYaw;         // Rotate sky around Y axis in degrees (0..360)
    bool useAsIBL;             // Use HDRI for image-based lighting / reflections
    float reflectionIntensity; // Global environment reflection intensity
    
    // Render distance settings
    bool enableRenderDistance = false;   // Whether to cull objects beyond render distance
    float renderDistance = 500.0f;       // Distance in world units; objects beyond this are not rendered
    bool infiniteRenderDistance = false; // If true, ignores renderDistance and renders all objects

    // Applied to the whole frame when it is tone mapped. The defaults change nothing.
    struct PostProcess {
        float exposure = 0.0f;   // stops
        float contrast = 1.0f;
        float saturation = 1.0f;
        Vec3 colorFilter{1.0f, 1.0f, 1.0f};
        float vignette = 0.0f;   // 0..1
        float grain = 0.0f;      // 0..1
        float scanlines = 0.0f;  // 0..1
        float bloomIntensity = 0.0f;
        float bloomThreshold = 1.0f;  // scene brightness where glow starts
        float bloomRadius = 0.65f;    // 0..1, how far the glow spreads
    } post;

    RenderEnvironment()
        : type(BackgroundType::SolidColor)
        , solidColor(0.1f, 0.2f, 0.3f)
        , hdriPath("")
        , hdriIntensity(1.0f)
        , rotationYaw(0.0f)
        , useAsIBL(true)
        , reflectionIntensity(1.0f)
        , enableRenderDistance(false)
        , renderDistance(500.0f)
        , infiniteRenderDistance(false)
    {}
};

/**
 * Probe volume - an axis-aligned grid of global illumination probes centred on
 * the entity's world position. Rotation and scale of the entity are ignored.
 */
struct RenderProbeVolume {
    bool enabled = true;
    Vec3 size{10.0f, 5.0f, 10.0f};
    int probeCountX = 8;
    int probeCountY = 4;
    int probeCountZ = 8;
    float intensity = 1.0f;
    std::string bakePath;  // project-relative .hpprobes written by "Bake Probes"
    bool hardwareRayTracing = false;  // trace probe rays every frame when the GPU supports it, else use the bake

    // Offset of probe (ix, iy, iz) from the volume centre; a single probe on an axis sits at the centre.
    Vec3 ProbeOffset(int ix, int iy, int iz) const {
        auto axis = [](int i, int count, float extent) {
            return count > 1 ? extent * (static_cast<float>(i) / static_cast<float>(count - 1) - 0.5f) : 0.0f;
        };
        return Vec3(axis(ix, probeCountX, size.x), axis(iy, probeCountY, size.y), axis(iz, probeCountZ, size.z));
    }
};

/// One live particle, simulated in world space.
struct Particle {
    Vec3 position{0.0f, 0.0f, 0.0f};
    Vec3 velocity{0.0f, 0.0f, 0.0f};
    float age = 0.0f;
    float lifetime = 1.0f;
    float rotation = 0.0f; ///< radians, about the view direction
    float spin = 0.0f;     ///< radians per second
    float sizeScale = 1.0f;
};
