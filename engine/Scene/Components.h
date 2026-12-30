#pragma once
#include "../Core/Math.h"
#include <entt/entt.hpp>
#include <cmath>
#include <memory>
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
#include "../Gfx/RenderTypes.h"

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
using MeshRendererComponent = RenderMesh;

inline bool IsRuntimeGeneratedVisual(const MeshRendererComponent& mesh) {
    return mesh.runtimeGenerated;
}

inline bool IsRuntimeGeneratedVisual(const MeshRendererComponent* mesh) {
    return mesh && mesh->runtimeGenerated;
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

using MaterialComponent = RenderMaterial;
using LightComponent = RenderLight;
using EnvironmentComponent = RenderEnvironment;
using ProbeVolumeComponent = RenderProbeVolume;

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

