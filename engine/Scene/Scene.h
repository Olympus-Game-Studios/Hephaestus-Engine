#pragma once
#include <entt/entt.hpp>
#include <string>
#include <vector>
#include <optional>
#include <cstdint>
#include <functional>
#include <memory>
#include "Entity.h"
#include "Components.h"

/**
 * Scene class - manages a collection of entities and their components
 * Provides scene graph functionality with parent-child relationships
 */
class Scene {
public:
    Scene(const std::string& name = "Untitled Scene");
    ~Scene();

    // Entity creation and destruction
    Entity CreateEntity(const std::string& name = "Entity");
    Entity CreateEntityWithID(entt::entity id, const std::string& name = "Entity");
    void DestroyEntity(Entity entity);

    // Entity hierarchy management
    void SetParent(Entity child, Entity parent, bool preserveWorldTransform = false);
    void RemoveParent(Entity child, bool preserveWorldTransform = false);
    Entity GetParent(Entity entity);
    std::vector<Entity> GetChildren(Entity entity);

    // Get world transform (including parent transforms)
    Mat4 GetWorldTransform(Entity entity);

    // Scene queries
    Entity FindEntityByName(const std::string& name);
    /** The entity's StableIdComponent id, adding one with a new random id when it has none. */
    std::uint64_t EnsureStableId(Entity entity);
    static std::uint64_t NewStableId();
    std::vector<Entity> FindEntitiesWithNamePrefix(const std::string& prefix);
    template<typename... Components>
    auto GetEntitiesWith() {
        return m_Registry.view<Components...>();
    }

    // Scene management
    void Clear();
    /// Becomes what source holds (its entities, name and source file), keeping this scene's identity so everything
    /// holding this scene stays valid; source is left empty. A scene read ahead (ScenePreparation) is activated so
    /// without reading it again.
    void TakeContents(Scene& source);
    const std::string& GetName() const { return m_Name; }
    void SetName(const std::string& name) { m_Name = name; }

    // Authored source identity is retained independently of the display name.
    // Virtual URIs (for example plugin://) are kept verbatim; filesystem paths
    // are stored as normalized absolute paths.
    void SetSourceAssetPath(const std::string& path);
    const std::string& GetSourceAssetPath() const { return m_SourceAssetPath; }
    bool IsReloadable() const { return !m_SourceAssetPath.empty(); }
    std::uint64_t GetIdentity() const { return m_SceneIdentity; }
    /// Expires when this scene is destroyed, for data kept by scene address: the next scene can get the same address.
    std::weak_ptr<const void> Lifetime() const { return m_Lifetime; }
    std::uint64_t GetRuntimeGeneration() const { return m_RuntimeGeneration; }
    void MarkReconstructedFromSource() { ++m_RuntimeGeneration; }
    /// Changes whenever the scene is cleared (reloaded, undone): entity handles from before may name other entities.
    std::uint64_t GetContentGeneration() const { return m_ContentGeneration; }

    // Selection management
    Entity GetSelectedEntity();
    std::vector<Entity> GetSelectedEntities();
    void SetSelectedEntity(Entity entity);
    /** Replace selection with the given entities; primary is the focused entity for gizmo/inspector. */
    void SetSelectedEntities(const std::vector<entt::entity>& entities, entt::entity primary);
    void AddSelectedEntity(Entity entity);
    void ToggleSelectedEntity(Entity entity);
    void ClearSelection();

    // In-memory clipboard for editor copy/paste: the entity and its children with every saved component, as Duplicate.
    void CopyEntityToClipboard(Entity entity);
    bool HasClipboardEntity() const;
    Entity PasteClipboard();

    /**
     * Duplicate selected roots with their hierarchy. Prefab instance roots are
     * re-instantiated so the copies remain linked instances.
     */
    std::vector<Entity> DuplicateEntities(const std::vector<entt::entity>& entities,
                                          bool preserveParent = true);

    // Registry access (for advanced usage)
    entt::registry& GetRegistry() { return m_Registry; }
    const entt::registry& GetRegistry() const { return m_Registry; }

    /**
     * An editor preview that changes values for a moment (animation scrubbing) puts the authored values back while
     * the scene is saved, snapshotted for undo or copied: the hook is called with true before and false after.
     */
    void SetPreviewHook(std::function<void(bool suspend)> hook) { m_PreviewHook = std::move(hook); }
    class PreviewSuspension {
    public:
        explicit PreviewSuspension(const Scene& scene) : m_Scene(scene)
        {
            if (m_Scene.m_PreviewHook && m_Scene.m_PreviewDepth++ == 0) m_Scene.m_PreviewHook(true);
        }
        ~PreviewSuspension()
        {
            if (m_Scene.m_PreviewHook && --m_Scene.m_PreviewDepth == 0) m_Scene.m_PreviewHook(false);
        }
        PreviewSuspension(const PreviewSuspension&) = delete;
        PreviewSuspension& operator=(const PreviewSuspension&) = delete;

    private:
        const Scene& m_Scene;
    };

private:
    std::function<void(bool)> m_PreviewHook;
    std::uint64_t m_ContentGeneration = 0;
    mutable int m_PreviewDepth = 0;
    std::string m_Name;
    std::string m_SourceAssetPath;
    std::uint64_t m_SceneIdentity = 0;
    std::shared_ptr<const void> m_Lifetime = std::make_shared<char>();
    std::uint64_t m_RuntimeGeneration = 1;
    entt::registry m_Registry;
    entt::entity m_PrimarySelected{ entt::null };

    friend class Entity;
};

// ═══════════════════════════════════════════════════════════════
// Entity template implementation (after Scene is defined)
// ═══════════════════════════════════════════════════════════════

template<typename T, typename... Args>
T& Entity::AddComponent(Args&&... args) {
    if (HasComponent<T>()) {
        return GetComponent<T>();
    }
    return m_Scene->m_Registry.emplace<T>(m_EntityHandle, std::forward<Args>(args)...);
}

template<typename T>
T& Entity::GetComponent() {
    return m_Scene->m_Registry.get<T>(m_EntityHandle);
}

template<typename T>
bool Entity::HasComponent() {
    return m_Scene->m_Registry.all_of<T>(m_EntityHandle);
}

template<typename T>
void Entity::RemoveComponent() {
    m_Scene->m_Registry.remove<T>(m_EntityHandle);
}
