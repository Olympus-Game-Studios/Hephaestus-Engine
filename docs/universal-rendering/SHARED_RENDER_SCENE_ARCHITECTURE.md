# Shared Render Scene (milestone A3 / roadmap R2)

Implemented 2026-12-19 on the working tree based on `ea15a53` (uncommitted, on top of A1 and A2). Code: `engine/Render/RenderScene.h/.cpp`. Tests: `engine/Tests/RenderSceneTests.cpp` (`ctest -R RenderScene`). Measurements and validation: [the A3 report](RENDERING_A3_REPORT.md).

The render scene is a renderer-independent copy of the render-relevant state of one `Scene`. The ECS stays authoritative. Every rendering consumer reads the render scene, and none of them walks the registry. This replaces the per-pass registry walks that [RENDERER_OWNERSHIP_A2.md](RENDERER_OWNERSHIP_A2.md#ownership-map) listed under *Render scene data*.

## Ownership

| Thing | Owner | Notes |
|---|---|---|
| Authoritative entity data (transforms, components, hierarchy) | ECS (`Scene`) | Unchanged. Gameplay, editor tools, undo/redo, serialization and Play snapshots keep writing the registry only. |
| `RenderScene` instance | The host that renders the scene: `QtEditorEngine::m_renderScene` (editor and Play-in-editor), `renderScene` in `GameMain` (packaged runtime), a local instance in `CollectProbeBakeGeometry` (probe bake) | One render scene per rendered scene and host. The Material Graph preview owns its own `QtEditorEngine`, so it gets its own render scene. |
| Render records (objects, lights, environments, cameras, probes, particles, editor icons) | `RenderScene` | Plain CPU data. No GPU handles, no pointers into the registry. |
| GPU resources derived from records (bone palettes, material UBO slots, pipelines, textures, TLAS instances) | The renderer (`EngineFrameRenderer`, `ProbeGI`, `ProbeRayTracer`) | Keyed by `RenderObjectId` or by entity id, never by component address. |
| Mesh GPU data | Renderer mesh library | Records carry the mesh-library handles the ECS already stores (`meshHandle`, `meshPartHandles`). Mesh registration stays where it was (see *Remaining ECS dependencies*). |

## Records

| Record | Source | Contents |
|---|---|---|
| `RenderObject` | `Transform` + `MeshRenderer` (plus `Material`, `Character`, `CharacterController`, `RigidBody` when present) | `id`, `entity`, `entityId`, `name`, `flags`, `world`, `previousWorld`, `model` (character foot lift applied), `historyValid`, `localBounds` (authored; change detection only), `worldBounds` (S2: conservative bounds of the drawn geometry from the renderer's `RenderMeshBoundsSource`; skinned: per-bone bounds under bind, upload and current poses), `boundsUnknown` (always visible), `meshHandle`, `meshParts`, `submeshCount`, interned `meshAsset` and `materialPaths`, owned copy of the entity `MaterialComponent` with its `materialId` (A4.2: an `ObjectOverride` identity in the store named by `RenderSceneSyncOptions::materials`, created lazily by `RenderScene::RequestMaterialId`; none until requested or without a store), owned `RenderPose` (bone palette + version), `changedSync`, `worldVersion` |
| `RenderLight` | `LightComponent` (+ transform) | light copy, local position/direction (current lighting semantics), world matrix (gizmos) |
| `RenderEnvironment` | `EnvironmentComponent` | copy, `namedEnvironment` (tag "Environment") |
| `RenderCameraEntity` | `Transform` + `Camera` | view (`TryMakeCameraView`), whether it has its own editor mesh |
| `RenderActiveCamera` | active `CameraComponent` | view and world matrix (view models in Play) |
| `RenderProbeVolume` | `ProbeVolumeComponent` | copy and world matrix |
| `RenderParticleEmitter` | `ParticleEmitterComponent` with live particles and a material | interned material path, colours, sizes, particle copy |
| `RenderEditorIcon` | entities `EditorIconFor` gives an icon (lights, cameras without their own mesh, particles, audio, environment, probe volumes, trigger volumes; editor sync only) | entity id, icon kind, world position, light colour |

Flags (`RenderObjectFlags`) cover visibility, hide-in-game, view model, draw-over-world, cast shadows, hidden-outline, backface culling, preview ghost, runtime generated, character, character controller, dynamic body and has-mesh. Eligibility is derived once: `ShadowEligible()`, `RayTraceEligible()`, `ProbeStatic()`. View-dependent filters (editor hidden/isolated lists, play-mode `hideInGame`, selection) stay with the consumer because they differ per view.

## Identity

`RenderObjectId{index, generation}`. `index` is a slot in the render scene; `generation` comes from a counter that only increases, including across `Reset()`. Consequences:

- An id stays valid while its entity keeps a `Transform` and `MeshRenderer`.
- Destroying the entity, removing either component, or EnTT reusing the entity index with a new version destroys the record. The old id never becomes valid again; `Find(oldId)` and `IsValid(oldId)` return null/false.
- Scene switch, reload from source, and host `Reset()` destroy every record. Ids from the old scene stay invalid.
- `FindByEntity(entity)` compares the full `entt::entity` (index and version), so a stale entity handle finds nothing.

Renderer-side caches use these keys: bone palettes by `RenderObjectId::Key()`, texture warm-up by slot generation, material shader overrides by entity id, re-resolved each frame to the record's `materialId`, which the renderer requests (created on first request, A4.2 closeout, [UNIVERSAL_MATERIALS_A4.md](UNIVERSAL_MATERIALS_A4.md)). `contentSync` is a per-scene content stamp (compared for equality only), advanced by synchronization and by identity creation.

## Synchronization point and ordering

```
host frame:
  input → gameplay/Lua/C++ scripts → physics → animation/characters → late update
  → physics render interpolation (runtime) → active-camera follow → HUI build
  → RenderScene::Synchronize(scene)          ← the only sync point
  → EngineFrameRenderer::RenderFrame(&renderScene, ...)   (every pass reads the same records)
  → physics restores simulation poses (runtime)
```

- `Synchronize` runs on the thread that owns the `Scene`, after everything that writes render-relevant state for the frame and before any consumer runs. Records are not modified between one `Synchronize` and the next, so no consumer can see a partially updated scene. ECS writes after the sync point (for example the runtime's `RestoreSimulationPoses`) are picked up by the next sync.
- One sync per rendered frame. Probe baking builds its own render scene once per bake.
- Threading: single-threaded by contract. The design permits handing a finished render scene to a worker later (records are self-contained) but A3 does not do it.

## Extraction and change detection

`Synchronize` has three stages:

1. **Transforms.** One pass over `view<TransformComponent>`. Each node caches local position, rotation, scale and parent and is compared bitwise; a difference marks the node dirty. Nodes for entities no longer present are swept. World matrices are resolved on demand, memoized per sync, using a world version per node: a node recomputes only when it is dirty or its parent's world version moved since it last resolved. The math is the same call order as `Scene::GetWorldTransform` (including `Multiply(Identity, local)` for a parent handle without a transform), so world matrices match bit for bit.
2. **Objects.** One pass over `view<TransformComponent, MeshRendererComponent>` (this is also the record order, so draw order is unchanged). New entities get a slot; a changed entity version destroys and recreates the slot. Content (flags, mesh parts, bounds, material paths, entity material, name) is compared against the record; a changed pose is detected by comparing the bone palette and bumps `RenderPose::version`. `previousWorld` is the world from the previous sync. Objects whose entity was not visited are destroyed.
3. **Everything else.** Lights, environments, cameras, the active camera, probe volumes and particle emitters are small sets and are rebuilt every sync.

Initial extraction is the same code with empty caches: linear in entity count. Steady state still visits every transform and object to compare (polling, not journaling), but evaluates no world matrices and writes no records when nothing changed. The decision to poll is deliberate: components are mutated through references from Lua, C++ plugins, physics, animation, the editor and undo, so EnTT `on_update` signals would miss writes, and threading change notifications through every writer would touch far more code. The A3 report gives the measured cost of the polling pass.

**A5.2.** Both passes still compare everything, but in two phases: a read-only comparison on worker threads, then an in-order apply on the owning thread that touches only new, changed or parented records. Unchanged records and nodes are never written, and removal sweeps run only when an entity left a view. The last sync's created or changed and destroyed ids are published (`ChangedObjects`, `DestroyedObjects`). See [INCREMENTAL_RENDER_SCENE_ARCHITECTURE.md](INCREMENTAL_RENDER_SCENE_ARCHITECTURE.md).

`HEPHAESTUS_RENDER_SCENE_VERIFY=N` compares the incremental state with a fresh extraction every N syncs and logs any difference to stderr. `CompareWithFreshExtraction` is also used by the unit tests after every kind of edit.

## Lifecycle

| Event | What happens |
|---|---|
| Scene activation (editor open, runtime load) | First sync is a full extraction (`Stats().fullRebuild`). |
| Entity create/destroy | Next sync creates/destroys the record; destroyed ids stay invalid. |
| Component add/remove | Adding `MeshRenderer` creates a record; removing it destroys the record. Adding/removing `Material`, `Character`, `CharacterController`, `RigidBody` updates the existing record in place (same id). Lights, cameras, environments, probes, particles: rebuilt every sync. |
| Transform edit, gizmo drag, script/physics motion | Dirty node; that node and its descendants re-resolve; `previousWorld` keeps the old matrix for one sync. |
| Hierarchy change (`SetParent`, `RemoveParent`, parent destroyed) | Parent change is part of the node diff; descendants follow through world versions. |
| Material override / material file assignment | Entity material copy or interned slot paths change in place. Material file contents are still loaded by the renderer's material cache (path-keyed, unchanged). |
| Mesh replacement, re-import, asset reload | New `meshHandle`/parts/bounds change the record in place. A reload that keeps the handle changes nothing in the render scene; the renderer swaps GPU data behind the handle (unchanged mechanism). |
| Animation / skinning | Pose copy only when the palette changed; the renderer uploads a bone set only when `RenderPose::version` moved. |
| Undo/redo | Writes the registry like any edit; the next sync diffs it. No undo-specific path. |
| Enter Play (editor) | Play mutates the same `Scene`; the next syncs diff the changes. |
| Stop Play (editor) | `PlayModeManager` restores the snapshot into the same `Scene` (which marks it reconstructed), and the host calls `Reset()`. The next sync is a full extraction, so no record or motion history survives from Play. |
| Scene switch | A different `Scene` pointer, identity or runtime generation triggers `Reset()` inside `Synchronize`. |
| Runtime scene reload (`reloadSceneAtSafePoint`) | Host calls `Reset()` before deserializing. |
| Unload / `Scene::Clear()` / no active scene | Records are swept on the next sync; with no scene the editor host calls `Reset()`. |
| Host shutdown | The render scene is a plain member; it owns no GPU resources. |

## Resource references and lifetime

- Mesh parts are mesh-library handles. The record never owns mesh GPU memory. A mesh retired by the renderer (`m_retiredMeshes`) is still retired by frame slot as before; the record just stores the handle the ECS stores.
- Material paths are interned per render scene (`Path(id)`); identical paths share an id, which is the grouping key S2 needs. The intern table is cleared on `Reset()`.
- The entity material copy is owned by the record through `unique_ptr`, so its address is stable for the record's lifetime and is updated in place.
- Bone palettes are owned copies (`RenderPose`); the renderer keeps its GPU bone sets keyed by object id and re-uploads only on a version change.
- The renderer no longer stores state in ECS components: `MeshRendererComponent::texturesWarmed` was removed and replaced by a renderer-side table keyed by slot generation.

## Consumers migrated

Every registry walk in `engine/Gfx` and `engine/Render` consumers now reads the render scene: main pass, ID/picking pass and ID billboards, directional shadow and local shadow casters (`drawShadowCasters`), shadow-casting sun selection, outlines and hidden-object outlines, probe GI volume preparation (`ProbeGI::Prepare`), probe sun pass, probe bake geometry, environment/skybox/bloom/tone map, lighting UBO, RT instance collection (TLAS), skinned bone sets, particles, view-model active camera, editor billboards, light gizmos and camera meshes. `EngineFrameRenderer` no longer includes `Scene.h`.

## Remaining ECS dependencies

| Code | What it reads/writes | Why it stays | Milestone |
|---|---|---|---|
| `RenderScene::Synchronize` | the registry (transforms, render components, camera helpers) | it is the extraction | — |
| `QtEditorEngine::renderFrame` gizmo | `GetWorldTransform` of the selected entity | editor host input, one entity per frame | R5 host composition |
| Mesh registration (`RebuildSceneMeshes`, runtime `loadSceneMeshes`, `ReloadMeshFiles`) | writes `meshHandle`/`meshPartHandles` into the ECS | asset service, scene-lifetime | S1-B (linear activation with records built in the same pass) |
| `CharacterRuntime` | writes bone palettes and world poses into `CharacterComponent` | animation owner; the render scene copies changed palettes | S3 (GPU-resident skinning data) |
| `PlayModeManager`, `SceneSerializer`, undo | rebuild/modify the registry | authoritative data | — (covered by reset/diff) |
| Editor tools (outliner, inspector, picking result handling) | registry | editor UI, not rendering | — |

## Foundations for S1–S4 (not implemented)

- **S1 (linear loading and activation):** extraction is one linear pass and `Stats().lastFullRebuildMs` measures it. Activation can build records in the same pass as mesh registration later.
- **S2 (per-view CPU culling):** `worldBounds` per record (posed for characters), the eligibility helpers (`ShadowEligible`, `RayTraceEligible`, `ProbeStatic`) and the list of objects that moved this sync (for spatial-structure refit) are maintained. No spatial structure and no visible lists yet. **Landed in S2:** `RenderScene` owns a `RenderSpatialIndex` updated in `Synchronize`, and views query it with `QueryVisibility` into a per-view `RenderVisibilitySet` ([RENDER_VISIBILITY_ARCHITECTURE.md](RENDER_VISIBILITY_ARCHITECTURE.md)).
- **S3 (sorting, instancing, indirect):** interned `meshAsset` and `materialPaths` ids and a per-record flags word give sort keys without string compares; stable ids, a free list and per-record `changedSync`/`worldVersion` give the dense index and dirty ranges a per-frame instance buffer needs. Pose versions already gate bone uploads. **Landed in S3:** each record owns the instance row at its slot (`RenderObjectId.index`); rows are rewritten only when the record's generation or `changedSync` differs from what that buffer copy last wrote ([RENDER_INSTANCING_ARCHITECTURE.md](RENDER_INSTANCING_ARCHITECTURE.md)).
- **S4 (shadow caster culling):** shadow eligibility and world bounds per record are the inputs; local lights are records with positions and ranges. **Landed in S4:** every cascade, spot light and point face queries the spatial index with its own volume ([SHADOW_VISIBILITY_ARCHITECTURE.md](SHADOW_VISIBILITY_ARCHITECTURE.md)).

## Limitations

- Steady-state sync is O(entities) because it polls. It is cheap relative to the frame (see the report), but it is not O(changes).
- Lights, environments, cameras, probes and particles are rebuilt each sync (small sets).
- Lights still use local position/rotation (no parent), the lighting UBO still uses the first environment while skybox/post prefer the "Environment" tag, the UBO takes the last directional light and the shadow pass the first shadow-casting one. These are pre-existing behaviours, preserved exactly for pixel parity.
- Single-threaded; records are read-only between syncs but are not published as an immutable snapshot to workers yet (decision 02's "immutable snapshot" is satisfied for the frame, not across threads).
- Capacity is retained across `Reset()` (vectors are cleared, not shrunk).
- The roadmap asked to keep the old registry readers selectable. They were removed instead; parity is guarded by `CompareWithFreshExtraction`, the verify mode and pixel captures.
