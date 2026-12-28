#pragma once
#include "../Core/Math.h"
#include <entt/entt.hpp>
#include <cmath>
#include <memory>
#include <cstddef>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>
#include <limits>
#include <utility>
#include <unordered_map>
#include <optional>

// Forward include for Lua scripting
#include "../Scripting/LuaScriptComponent.h"
#include "CharacterComponent.h"
#include "CharacterControllerComponent.h"
#include "../Core/PropertyValue.h"
#include "MaterialLayers.h"

// ═══════════════════════════════════════════════════════════════
// CORE COMPONENTS
// ═══════════════════════════════════════════════════════════════

/**
 * Tag component - every entity has a name/tag
 */
struct TagComponent {
    std::string tag;

    TagComponent() = default;
    TagComponent(const TagComponent&) = default;
    TagComponent(const std::string& tag) : tag(tag) {}
};

/**
 * An id that stays with an entity across saves, renames and reparenting, so sequences can bind to it. Added when
 * something binds to the entity; a copy (duplicate, prefab instance) gets a new id.
 */
struct StableIdComponent {
    uint64_t id = 0;
};

/**
 * Transform component - position, rotation, scale in 3D space
 * This is the most fundamental component for spatial entities
 */
struct TransformComponent {
    Vec3 position;
    Vec3 rotation; // Euler angles in radians (X, Y, Z)
    Vec3 scale;

    // Parent-child relationship
    entt::entity parent{ entt::null };
    std::vector<entt::entity> children;

    TransformComponent() 
        : position(0, 0, 0), rotation(0, 0, 0), scale(1, 1, 1) {}

    TransformComponent(const Vec3& pos) 
        : position(pos), rotation(0, 0, 0), scale(1, 1, 1) {}

    // Get local transformation matrix
    Mat4 GetLocalMatrix() const {
        Mat4 t = Mat4::Translation(position);
        Mat4 rx = Mat4::RotationX(rotation.x);
        Mat4 ry = Mat4::RotationY(rotation.y);
        Mat4 rz = Mat4::RotationZ(rotation.z);
        Mat4 s = Mat4::Scale(scale);

        // TRS order: Scale -> Rotate -> Translate
        Mat4 result = Mat4::Multiply(rz, s);
        result = Mat4::Multiply(ry, result);
        result = Mat4::Multiply(rx, result);
        result = Mat4::Multiply(t, result);
        return result;
    }

    // Set transform from matrix (decompose TRS)
    void SetFromMatrix(const Mat4& mat) {
        // Extract translation
        position.x = mat.m[12];
        position.y = mat.m[13];
        position.z = mat.m[14];

        // Extract scale
        float sx = std::sqrt(mat.m[0] * mat.m[0] + mat.m[1] * mat.m[1] + mat.m[2] * mat.m[2]);
        float sy = std::sqrt(mat.m[4] * mat.m[4] + mat.m[5] * mat.m[5] + mat.m[6] * mat.m[6]);
        float sz = std::sqrt(mat.m[8] * mat.m[8] + mat.m[9] * mat.m[9] + mat.m[10] * mat.m[10]);
        scale.x = sx;
        scale.y = sy;
        scale.z = sz;

        // Extract rotation (must match GetLocalMatrix order: R = Rx * Ry * Rz)
        if (sx > 0.0001f && sy > 0.0001f && sz > 0.0001f) {
            // R[0][2] = sin(β) in column-major is m[8]
            float r02 = mat.m[8] / sz;
            r02 = std::max(-1.0f, std::min(1.0f, r02)); // clamp for asin safety

            rotation.y = std::asin(r02);
            if (std::cos(rotation.y) > 0.0001f) {
                // R[1][2] = -sin(α)cos(β) → m[9], R[2][2] = cos(α)cos(β) → m[10]
                rotation.x = std::atan2(-mat.m[9] / sz, mat.m[10] / sz);
                // R[0][1] = -cos(β)sin(γ) → m[4], R[0][0] = cos(β)cos(γ) → m[0]
                rotation.z = std::atan2(-mat.m[4] / sy, mat.m[0] / sx);
            } else {
                // Gimbal lock: β ≈ ±π/2, can only determine α±γ; set γ=0
                rotation.x = std::atan2(mat.m[1] / sx, mat.m[5] / sy);
                rotation.z = 0;
            }
        }
    }

    // Helper: Get rotation as degrees
    Vec3 GetRotationDegrees() const {
        return Vec3(
            rotation.x * 57.2958f,
            rotation.y * 57.2958f,
            rotation.z * 57.2958f
        );
    }

    // Helper: Set rotation from degrees
    void SetRotationDegrees(const Vec3& degrees) {
        rotation.x = degrees.x * 0.0174533f;
        rotation.y = degrees.y * 0.0174533f;
        rotation.z = degrees.z * 0.0174533f;
    }
};

/**
 * Mesh Renderer component - marks entities that should be rendered
 * Contains render-specific data like bounds
 */
struct MeshRendererComponent {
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

    MeshRendererComponent() 
        : localBounds(Vec3(-0.5f, -0.5f, -0.5f), Vec3(0.5f, 0.5f, 0.5f)) {}

    MeshRendererComponent(const AABB& bounds) 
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

    // Get world-space bounding box
    AABB GetWorldBounds(const TransformComponent& transform) const {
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

        Mat4 worldMatrix = transform.GetLocalMatrix();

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

inline bool IsRuntimeGeneratedVisual(const MeshRendererComponent& mesh) {
    return mesh.runtimeGenerated;
}

inline bool IsRuntimeGeneratedVisual(const MeshRendererComponent* mesh) {
    return mesh && mesh->runtimeGenerated;
}

inline std::vector<size_t> RuntimeMeshPartHandles(const MeshRendererComponent& mesh) {
    if (!mesh.meshPartHandles.empty()) {
        return mesh.meshPartHandles;
    }
    if (mesh.HasValidMesh()) {
        return {mesh.meshHandle};
    }
    return {};
}

struct MeshColliderContact {
    entt::entity other{ entt::null };
    Vec3 point{ 0.0f, 0.0f, 0.0f };
    Vec3 normal{ 0.0f, 0.0f, 0.0f };
    float penetration = 0.0f;
    bool trigger = false;
};

struct MeshColliderComponent {
    bool enabled = true;
    bool isStatic = false;
    bool isTrigger = false;
    bool debugDraw = false;
    bool useComplexCollision = false;
    std::vector<MeshColliderContact> contacts;

    void ClearContacts() {
        contacts.clear();
    }
};

// ═══════════════════════════════════════════════════════════════
// PHYSICS COMPONENTS (Jolt Physics)
// ═══════════════════════════════════════════════════════════════

/**
 * Physics shape types supported by Jolt
 */
enum class PhysicsShapeType {
    Box,
    Sphere,
    Capsule,
    Cylinder,
    Mesh,
    ConvexHull
};

struct MeshData;

/**
 * Physics shape component - defines the collision shape for an entity
 */
struct PhysicsShapeComponent {
    PhysicsShapeType type = PhysicsShapeType::Box;
    
    // Box
    Vec3 extents;
    
    // Sphere
    float radius = 0.5f;
    
    // Capsule/Cylinder
    float height = 1.0f;

    // ConvexHull: points relative to the entity, before offset
    std::vector<Vec3> points;

    // Mesh: these triangles instead of the mesh renderer's model (static bodies only, never saved)
    std::shared_ptr<const MeshData> triangles;
    
    // Offset from entity center
    Vec3 offset;
    
    PhysicsShapeComponent()
        : extents(0.5f, 0.5f, 0.5f)
        , offset(0.0f, 0.0f, 0.0f)
    {
    }
    
    static PhysicsShapeComponent CreateBox(const Vec3& extents, const Vec3& offset = Vec3(0, 0, 0)) {
        PhysicsShapeComponent shape;
        shape.type = PhysicsShapeType::Box;
        shape.extents = extents;
        shape.offset = offset;
        return shape;
    }
    
    static PhysicsShapeComponent CreateSphere(float radius, const Vec3& offset = Vec3(0, 0, 0)) {
        PhysicsShapeComponent shape;
        shape.type = PhysicsShapeType::Sphere;
        shape.radius = radius;
        shape.offset = offset;
        return shape;
    }
    
    static PhysicsShapeComponent CreateCapsule(float height, float radius, const Vec3& offset = Vec3(0, 0, 0)) {
        PhysicsShapeComponent shape;
        shape.type = PhysicsShapeType::Capsule;
        shape.height = height;
        shape.radius = radius;
        shape.offset = offset;
        return shape;
    }
};

/**
 * Rigid body component - defines physics properties for dynamic/static bodies
 * Must be paired with a TransformComponent for position/rotation
 */
enum class RigidBodyMotion : std::uint8_t {
    Dynamic,
    Static,
    Kinematic
};

struct RigidBodyComponent {
    // Physics properties
    float mass = 1.0f;                    // Body mass (kg), 0 = static
    bool isStatic = false;                // If true, body is immovable (mass is ignored)
    bool isTrigger = false;               // If true, body acts as sensor (no physics)
    bool useGravity = true;               // Apply gravity to this body
    bool freezeRotation = false;          // Lock rotation
    RigidBodyMotion motion = RigidBodyMotion::Dynamic;
    
    // Linear motion
    Vec3 linearVelocity;
    Vec3 linearAcceleration;
    float linearDamping = 0.05f;          // Linear velocity damping
    
    // Angular motion
    Vec3 angularVelocity;
    Vec3 angularAcceleration;
    float angularDamping = 0.05f;         // Angular velocity damping
    
    // Collision layer. 0 is Default. Ids are stable; names are display-only.
    std::uint16_t layer = 0;

    // Material properties
    float friction = 0.3f;                // Friction coefficient
    float restitution = 0.0f;             // Bounciness/elasticity
    
    // Debugging
    bool debugDraw = false;               // Draw collision shape in debug
    
    // Jolt Physics body ID (internal use)
    static constexpr uint32_t InvalidBody = 0xFFFFFFFF;
    uint32_t joltBodyId = InvalidBody;    // Invalid ID by default
    
    RigidBodyComponent()
        : linearVelocity(0, 0, 0)
        , linearAcceleration(0, 0, 0)
        , angularVelocity(0, 0, 0)
        , angularAcceleration(0, 0, 0)
    {
    }
    
    bool IsDynamic() const { return motion != RigidBodyMotion::Kinematic && !isStatic && !isTrigger && mass > 0.0f; }
    bool IsStatic() const { return isStatic || mass <= 0.0f; }
    bool IsKinematic() const { return motion == RigidBodyMotion::Kinematic && !IsStatic(); }
    bool IsSensor() const { return isTrigger; }
    bool UsesGravity() const { return useGravity && !IsStatic() && !IsKinematic(); }

    // isStatic is a compatibility mirror of motion. After this returns,
    // isStatic == (motion == Static).
    void SyncStaticMirror() {
        isStatic = motion == RigidBodyMotion::Static;
    }

    // Inspector, presets, and factories write motion here so the mirror cannot drift.
    void SetMotion(RigidBodyMotion next) {
        motion = next;
        if (motion == RigidBodyMotion::Kinematic) {
            isStatic = false;
            useGravity = false;
            if (mass <= 0.0f) {
                mass = 1.0f;
            }
            return;
        }
        if (motion == RigidBodyMotion::Static) {
            isStatic = true;
            mass = 0.0f;
            useGravity = false;
            return;
        }
        motion = RigidBodyMotion::Dynamic;
        isStatic = false;
        if (mass <= 0.0f && !isTrigger) {
            mass = 1.0f;
        }
    }

    // JSON may still say isStatic. An explicit motion string wins; otherwise
    // isStatic or a non-positive mass selects static. isStatic is then rewritten
    // so older readers stay consistent with the motion enum.
    void ApplyAuthoredMotion(bool motionExplicit) {
        if (!motionExplicit) {
            motion = (isStatic || mass <= 0.0f) ? RigidBodyMotion::Static : RigidBodyMotion::Dynamic;
        }
        if (motion == RigidBodyMotion::Kinematic) {
            isStatic = false;
            useGravity = false;
            if (mass <= 0.0f) {
                mass = 1.0f;
            }
            return;
        }
        if (motion == RigidBodyMotion::Static || mass <= 0.0f) {
            motion = RigidBodyMotion::Static;
            isStatic = true;
            mass = 0.0f;
            useGravity = false;
            return;
        }
        isStatic = false;
        if (mass <= 0.0f && !isTrigger) {
            mass = 1.0f;
        }
    }
    const char* MotionTypeName() const {
        switch (motion) {
        case RigidBodyMotion::Static: return "static";
        case RigidBodyMotion::Kinematic: return "kinematic";
        default: return "dynamic";
        }
    }

    bool HasValidBody() const { return joltBodyId != InvalidBody; }
    void InvalidateBodyHandle() { joltBodyId = InvalidBody; }

    static RigidBodyComponent CreateDynamic(float mass = 1.0f, float friction = 0.3f) {
        RigidBodyComponent body;
        body.mass = mass > 0.0f ? mass : 1.0f;
        body.friction = friction;
        body.SetMotion(RigidBodyMotion::Dynamic);
        return body;
    }
    
    static RigidBodyComponent CreateStatic() {
        RigidBodyComponent body;
        body.SetMotion(RigidBodyMotion::Static);
        return body;
    }
    
    static RigidBodyComponent CreateKinematic(float mass = 1.0f) {
        RigidBodyComponent body;
        body.mass = mass > 0.0f ? mass : 1.0f;
        body.freezeRotation = true;
        body.SetMotion(RigidBodyMotion::Kinematic);
        return body;
    }
};

/**
 * Selection component - marks entities as selected in the editor
 */
struct SelectionComponent {
    bool selected = false;

    SelectionComponent() = default;
    SelectionComponent(bool sel) : selected(sel) {}
};

/**
 * Folder component - marks an entity as a World Outliner folder
 */
struct FolderComponent {
    bool isFolder = true;

    FolderComponent() = default;
    FolderComponent(bool folder) : isFolder(folder) {}
};

/**
 * Projection type for cameras
 */
enum class CameraProjection {
    Perspective,
    Orthographic
};

/**
 * Camera component - defines a viewpoint in the scene
 * When Play Mode starts, the engine selects an active camera based on:
 *   1) First camera with isActive=true (by scene hierarchy order)
 *   2) If none active, first camera found
 *   3) If no cameras exist, fallback to editor camera behavior
 */
struct CameraComponent {
    float fov = 60.0f;           // Field of view in degrees (perspective only)
    float nearPlane = 0.1f;
    float farPlane = 1000.0f;    // Increased default for larger scenes
    float viewModelFov = 0.0f;   // Field of view for view model meshes; 0 uses fov
    CameraProjection projection = CameraProjection::Perspective;
    bool isActive = false;       // If true, this camera is the active runtime camera
    bool isPrimary = false;      // Legacy/compat: maps to isActive
    bool showEditorMesh = true;  // Show the Camera.glb preview mesh in editor

    // Physical lens: when `physical` is on, the field of view comes from the focal length and sensor height
    // (EffectiveFov). Aperture, focus and shutter feed depth of field and motion blur once those exist.
    bool physical = false;
    float focalLengthMm = 35.0f;
    float sensorWidthMm = 36.0f;   // full frame
    float sensorHeightMm = 24.0f;
    float aperture = 2.8f;         // f-number
    float focusDistance = 10.0f;   // metres
    float shutterAngle = 180.0f;   // degrees
    bool depthOfField = false;     // blur by aperture, focal length and focus distance (Play and games)
    bool motionBlur = false;       // blur by movement during the shutter

    /// Vertical field of view in degrees: `fov`, or the lens's when `physical` is on.
    float EffectiveFov() const {
        if (!physical || focalLengthMm <= 0.0f || sensorHeightMm <= 0.0f) return fov;
        return 2.0f * std::atan(sensorHeightMm / (2.0f * focalLengthMm)) * 57.29577951f;
    }

    CameraComponent() = default;
    CameraComponent(float fovVal, float nearVal, float farVal) 
        : fov(fovVal), nearPlane(nearVal), farPlane(farVal) {}

    // Factory method to create an active camera
    static CameraComponent CreateActive(float fovVal = 60.0f, float nearVal = 0.1f, float farVal = 1000.0f) {
        CameraComponent cam(fovVal, nearVal, farVal);
        cam.isActive = true;
        return cam;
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

/**
 * Particle emitter - spawns camera-facing quads drawn with materialPath (use an alpha-blended or additive
 * material). Particles leave along the entity's local +Y within spreadDegrees and live in world space.
 * Runtime fields are not serialized.
 */
struct ParticleEmitterComponent {
    std::string materialPath;
    bool playOnStart = true;
    bool loop = true;
    bool destroyWhenDone = false; ///< remove the entity once a non-looping emitter has no particles left
    float duration = 1.0f;        ///< seconds of emission per cycle
    float rate = 10.0f;           ///< particles per second while emitting
    int burst = 0;                ///< particles at the start of each cycle
    int maxParticles = 100;
    float lifetimeMin = 1.0f;
    float lifetimeMax = 1.0f;
    float speedMin = 1.0f;        ///< metres per second
    float speedMax = 1.0f;
    float spreadDegrees = 15.0f;  ///< half angle of the cone around local +Y
    float gravity = 0.0f;         ///< multiple of world gravity (9.81 m/s^2 down)
    float drag = 0.0f;            ///< velocity lost per second, as a rate
    float sizeStart = 0.1f;       ///< metres across
    float sizeEnd = 0.1f;
    float sizeJitter = 0.0f;      ///< size varies by up to this fraction per particle
    Vec4 colorStart{1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 colorEnd{1.0f, 1.0f, 1.0f, 0.0f};
    float spinMin = 0.0f;         ///< degrees per second
    float spinMax = 0.0f;
    uint32_t seed = 1;

    // Runtime-only state
    std::vector<Particle> particles;
    float time = 0.0f;
    float emitCarry = 0.0f;
    bool playing = false;
    bool started = false;
    uint32_t rngState = 0;
};

/**
 * Audio source component - declarative scene audio playback.
 * Runtime fields are not serialized and are managed by the audio system.
 */
struct AudioSourceComponent {
    std::string clipPath;       // Relative/absolute path to .wav/.mp3
    bool enabled = true;
    bool playOnStart = true;
    bool loop = false;
    float volume = 1.0f;        // 0..1
    std::string bus = "sfx";    // master, sfx, weapons, music or ui
    bool spatial = false;       // heard from the entity's position by the active camera
    float minDistance = 1.0f;   // metres at full volume
    float maxDistance = 40.0f;  // metres where it fades out

    // Runtime-only state
    uint32_t runtimeHandle = 0;
    bool runtimeStarted = false;
    std::string runtimeLastClip;
};

/**
 * Relationship component - tracks parent-child hierarchy
 * This is automatically managed by the Scene graph
 */
struct RelationshipComponent {
    entt::entity parent{ entt::null };
    entt::entity firstChild{ entt::null };
    entt::entity prevSibling{ entt::null };
    entt::entity nextSibling{ entt::null };

    RelationshipComponent() = default;
};

// ═══════════════════════════════════════════════════════════════
// MATERIAL & LIGHTING COMPONENTS
// ═══════════════════════════════════════════════════════════════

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
struct MaterialComponent {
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
    bool unusedFlags[5] = {};            // up to the paths, so operator== reads no padding

    std::string albedoTexturePath;
    std::string normalTexturePath;
    std::string roughnessTexturePath; // can be packed in G channel or standalone
    std::string metallicTexturePath;  // typically B channel of ORM map or standalone
    std::string aoTexturePath;
    /// Baked lighting sampled at the mesh's second UV set; replaces dynamic lighting when used
    std::string lightmapTexturePath;

    /// Texture layers drawn over each other in order (see MaterialLayers.h); when present they make the whole colour
    std::vector<MaterialLayer> layers;

    /// id Tech 3's deformVertexes wave: vertices pushed along their normals by the wave (metres), its phase offset by
    /// (x + y + z) * deformSpread so the surface ripples. Function None: still.
    MaterialWave deformWave;
    float deformSpread = 0.0f;

    /// Every member: the renderer's change detection (RenderScene) runs this for every object every frame, so the
    /// plain values are compared as one block. A new field must be added here (see the size check below).
    bool operator==(const MaterialComponent& other) const;

    MaterialComponent()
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

    MaterialComponent(const Vec3& color)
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

static_assert(offsetof(MaterialComponent, albedoTexturePath) == 96 &&
                  sizeof(MaterialComponent) == 96 + 6 * sizeof(std::string) + sizeof(std::vector<MaterialLayer>) +
                                                   sizeof(MaterialWave) + sizeof(float),
              "MaterialComponent changed: compare the new field in operator==");

inline bool MaterialComponent::operator==(const MaterialComponent& other) const
{
    auto same = [](const std::string& a, const std::string& b) {
        return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size()) == 0);
    };
    return std::memcmp(static_cast<const void*>(this), static_cast<const void*>(&other),
                       offsetof(MaterialComponent, albedoTexturePath)) == 0 &&
           same(albedoTexturePath, other.albedoTexturePath) && same(normalTexturePath, other.normalTexturePath) &&
           same(roughnessTexturePath, other.roughnessTexturePath) &&
           same(metallicTexturePath, other.metallicTexturePath) && same(aoTexturePath, other.aoTexturePath) &&
           same(lightmapTexturePath, other.lightmapTexturePath) && layers == other.layers &&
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
struct LightComponent {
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

    LightComponent()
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
    static LightComponent CreateDirectional(const Vec3& dir, const Vec3& color = Vec3(1, 1, 1), float intensity = 1.0f, bool castShadows = true) {
        LightComponent light;
        light.type = LightType::Directional;
        light.direction = vnorm(dir);
        light.color = color;
        light.intensity = intensity;
        light.castShadows = castShadows;
        return light;
    }

    static LightComponent CreatePoint(const Vec3& color = Vec3(1, 1, 1), float intensity = 1.0f, float range = 10.0f) {
        LightComponent light;
        light.type = LightType::Point;
        light.color = color;
        light.intensity = intensity;
        light.range = range;
        return light;
    }

    static LightComponent CreateSpot(const Vec3& color = Vec3(1, 1, 1), float intensity = 1.0f, 
                                     float range = 10.0f, float innerAngle = 0.785f, float outerAngle = 0.959f) {
        LightComponent light;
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
struct EnvironmentComponent {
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

    EnvironmentComponent()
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
struct ProbeVolumeComponent {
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

/**
 * A path objects can travel along (a sequence's Motion track): a smooth curve through the entity's children, in
 * hierarchy order, so its points are placed and moved like any object.
 */
struct PathComponent {
    bool closed = false; ///< joins the last point back to the first
};

// ═══════════════════════════════════════════════════════════════
// PREFAB INSTANCING
// ═══════════════════════════════════════════════════════════════

struct PrefabComponentOverride {
    std::unordered_map<std::string, PropertyValue> properties;
};

struct PrefabNodeOverride {
    bool hasTransform = false;
    TransformComponent transform;
    std::unordered_map<std::string, PrefabComponentOverride> componentOverrides;
    std::unordered_map<std::string, PropertyValue> scriptVars;
};

struct PrefabInstanceComponent {
    std::string prefabPath;
    std::string prefabGuid;
    std::string instanceId;
    std::string rootNodeId;
    entt::entity parent = entt::null;
    TransformComponent rootTransform;
    bool hasRootTransform = false;
    bool missingPrefab = false;
    std::string missingReason;
    std::unordered_map<std::string, PrefabNodeOverride> overrides;
};

struct PrefabNodeComponent {
    std::string instanceId;
    std::string nodeId;
    bool isRoot = false;
};

// Legacy aliases for backward compatibility
using BlueprintComponentOverride = PrefabComponentOverride;
using BlueprintNodeOverride = PrefabNodeOverride;
using BlueprintInstanceComponent = PrefabInstanceComponent;
using BlueprintNodeComponent = PrefabNodeComponent;

/**
 * Key values component - free-form string pairs that a game module reads, in order, such as an imported level
 * entity's keys ("classname", "targetname", "spawnflags"). The engine itself gives them no meaning.
 */
struct KeyValuesComponent {
    std::vector<std::pair<std::string, std::string>> values;
};

// Editor-only marker to hide helper entities from hierarchy/selection.
struct EditorOnlyComponent {
    bool hidden = true;
};

