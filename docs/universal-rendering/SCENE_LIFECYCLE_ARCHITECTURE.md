# Scene lifecycle architecture (S1)

How a scene is loaded, activated, snapshotted for Play, restored and destroyed, who owns what at each step, and where the time goes. Measurements and the before/after comparison are in [RENDERING_S1_REPORT.md](RENDERING_S1_REPORT.md). The render-side records built from the activated scene are described in [SHARED_RENDER_SCENE_ARCHITECTURE.md](SHARED_RENDER_SCENE_ARCHITECTURE.md).

## Stages

Every lifecycle operation runs inside a `SceneLifecycleTrace` (`engine/Scene/SceneLifecycleTrace.h`) and logs one line when it ends:

```
[SceneLifecycle] open 'Bench_Load_25000.hpscene' 250.1 ms: read=10.9 parse=60.2 ... outliner=41.0 other=3.1 entities#25003
```

A stage is a `SceneLifecycleStage` scope (or `SceneLifecycleTrace::AddStage` for time measured elsewhere). Stages are flat: a trace opened while another is active folds its stages into the outer one, so a Play stop that reloads the snapshot reports parse and component times inside `playStop`. `other` is the time no stage claimed. `SceneLifecycleTrace::Last()` returns the last report for tests.

| Operation | Host entry | Stages, in order |
|---|---|---|
| `open` | `EditorContext::LoadScene`, `GameMain` scene load | `read`, `parse`, `clear`, `ecsCreate`, `components`, `prefabs`, `hierarchy`, `releaseDocument`, `destroyPrevious`, `outliner` (editor); `construction`, `physics`, `scriptsStart`, `characterBind`, `meshRegister` (runtime) |
| `registerMeshes` | `QtEditorEngine::RebuildSceneMeshes` | `characterBind`, `meshRegister` |
| `playStart` | `QtEditorEngine::StartPlayMode` | `physics`, `scriptSetup`, `serialize` (the snapshot), `scriptsStart` |
| `playStop` | `QtEditorEngine::StopPlayMode` | `physics`, `scriptsStop`, `clear`, the `open` parse stages (restore), `characterBind`, `meshRegister`, `editorNotify` |
| `reload` | `GameMain` runtime scene reload | as `open` |

The first frame after an operation synchronizes the `RenderScene` with a full extraction (all records created); its time is `fullExtractionMs` in `renderer.get_stats`, not part of the trace.

## Loading

```
file ──ReadSceneFile──▶ std::string ──JsonParser──▶ JsonValue DOM ──DeserializeSceneText──▶ ECS ──▶ release DOM
                                                                                              │
              host: characterBind, meshRegister (asset resolution), outliner ◀────────────────┘
              next frame: RenderScene full extraction
```

- **Read.** `ReadSceneFile` sizes the string from the file and reads it in one call.
- **Parse.** `JsonParser` builds a DOM from a `std::string_view`. Objects are `JsonObject`: an insertion-ordered vector of key/value pairs with a map-like API (`find`, `contains`, `operator[]`, `at`, `emplace`, `erase`). Before S1 each `JsonValue` embedded an `std::unordered_map`, which on MSVC allocates even when empty and has a throwing move, so every vector growth deep-copied whole subtrees; that was about 90% of deserialization time. Members are parsed directly into their final slot, strings are appended in unescaped runs, numbers use `std::from_chars`. Behaviour kept: duplicate keys keep the first value, document order is preserved, the same malformed inputs are rejected with the same messages. One tightening: hexadecimal numbers (`0x10`), which JSON never allowed and the old `strtod` path accepted, are now rejected.
  - shortcut: object lookups scan linearly, which is right for component objects with tens of keys; add an index if a format ever needs objects with thousands of keys.
- **Construct.** `DeserializeSceneText` clears the scene, creates every entity, deserializes components, resolves prefab instances, then links the hierarchy by the file's ids. The DOM is released before the host continues.
- **Activate (host).** The editor binds characters and registers meshes (`RebuildSceneMeshes`), then rebuilds the outliner once. Before S1 the outliner was rebuilt twice per open and the mesh library dumped one flushed log line per library mesh.

Scenes stay JSON. Nothing measured justified a binary format: parse is now 60 ms of a 250 ms open at 25k entities.

## Play snapshot and restore

Play start serializes the authored scene to text with `SceneSerializer::SerializeToString`; Play stop clears the scene and restores it in place with `DeserializeFromString`. Undo, crash recovery and documents use the same pair.

- **One writer.** `SerializeToString` is the only serializer; `Serialize(file)` writes its result. Before S1 the file and string writers were separate copies, and the string writer omitted the `Scripts` block, so Play stop, undo and recovery silently dropped C++ `ScriptComponent`s.
- **Why text.** The serializer is the single definition of authored state (identity, hierarchy, transforms, materials and overrides, script names and Lua variables, physics configuration, prefab links and overrides, selection). A binary or ECS-copy snapshot would need a second definition kept in step with it. With the parser and writer fixed, text costs 166 ms to snapshot and 277 ms to restore at 25k entities in the unit harness.
- **No in-memory temp file.** Restore parses from memory; the scene keeps its source path.
- **Identity.** Entity ids in scene text are the live EnTT handles at serialization time. A load creates new entities and remaps the references the format stores as ids (parent links, prefab instance roots) through the file's ids, so handles held across Play stop are invalid afterwards. Hosts and tools must hold names, asset paths or re-query after a restore. Selection survives because it is serialized as the `Selection` component.
- **No leakage.** Runtime-only state is not serialized: renderer mesh handles, `runtimeGenerated` character meshes, physics body ids, Lua instance state. `RuntimeSceneLifecycleTests` checks that 20 Play cycles with gameplay edits restore a canonically identical scene with stable entity storage.

## Resource ownership

| Resource | Owner | Lifetime | Release |
|---|---|---|---|
| Scene text and DOM | `DeserializeSceneText` | one load | released before activation |
| Entities and components | `Scene` (EnTT registry) | until the next load or Play stop | `Scene::Clear` |
| Play snapshot | `PlayModeManager` | one Play session | after restore |
| Physics bodies | `JoltPhysicsSystem` | Play session; created lazily on the first Play frame | Play stop |
| Lua instances | `LuaScriptEngine` | Play session | Play stop (`onDisable`, `onDestroy`) |
| Render records | `RenderScene` (per host) | synchronized each frame | `Reset` on scene change, Play stop and reload (capacity released) |
| Mesh GPU buffers | `EngineFrameRenderer` mesh library, keyed by asset path | renderer lifetime | renderer shutdown; dynamic meshes by `ReleaseDynamicMesh`; replaced on hot reload (`InvalidateMesh` + re-register under the same handle) |
| Material textures | `EngineFrameRenderer` texture slots, keyed by path | renderer lifetime | bounded to 128 slots |
| Material assets | `EngineFrameRenderer` material cache, keyed by path | renderer lifetime | reloaded when the file changes |

Shared assets are loaded once: reopening a scene, Play stop and switching between scenes that share meshes register no new meshes (`meshUploads` stays flat in the benchmarks).

**Mesh handles in the ECS stay in S1.** `MeshRendererComponent::meshHandle`/`meshPartHandles` are runtime-only (never serialized as authority: the loader ignores the written `"mesh"` field and resolves `meshAssetPath`). Moving them out of the ECS is not a safe migration yet:

- about 80 use sites in 14 files read them, across both hosts, physics mesh colliders, picking and tools;
- dynamic construction meshes and runtime character meshes have no asset key to look up;
- handles are plain indices without generations, so an external table would have no way to detect a stale entry;
- the resolvers are host-specific (editor and runtime load meshes differently);
- registration itself costs 3.5 ms at 25k entities, so there is no performance reason.

The prerequisite is generational mesh handles with reference-counted residency (see limitations).

## Editor work around transitions

- **Console.** Play start and stop run every Lua `onAwake`/`onEnable` or `onDisable`/`onDestroy`, and scripts commonly log there. `EditorConsolePanel::poll` inserts all new log rows in one batch, trims to 5,000 rows, filters and scrolls once per poll. Before S1 it did that work per line at O(rows) each, which made Play start and stop take 53–55 s on a 25k mixed scene (500 lines took 4 s); now they take 0.7–0.8 s.
- **Outliner.** Rebuilt once per open (40 ms at 25k).
- **Shutdown.** `PluginSystem` pins any `Qt6*` library a plugin loads (`GET_MODULE_HANDLE_EX_FLAG_PIN`), because `~QApplication` calls cleanup hooks those libraries registered. Fab and Sketchfab bring in `Qt6Network`; unloading it with them caused the access violation at every editor exit.
- **Dialog viewports.** Swapchain recreation is skipped while a surface reports no extent (a Material Editor preview while the main window closes); the old swapchain is kept until the surface has a size.

## Known limits

- **Mesh library is append-only.** Static meshes stay resident until renderer shutdown, so a session that opens many scenes with different assets keeps every mesh it ever loaded. Slots are reused only for dynamic meshes. Fixing this needs generational handles and per-scene reference counts so a scene switch can release unreferenced meshes safely while frames are in flight.
- **Unique-asset loads are serial.** Each new mesh is imported (about 1.2 ms per small OBJ) and uploaded with its own command buffer and `vkQueueWaitIdle` (about 0.5 ms). 1,000 unique meshes take 1.7 s. Batched uploads and parallel import are the next step if real projects hit this.
- **Undo snapshots the whole scene** per edit. It benefits from the faster writer but still scales with scene size.
- **Runtime reload parses the file twice** (staged validation, then the real load).
- **The first Play frame does the deferred work**: it creates every physics body and runs every script's first update (about 0.5 s on a 25k mixed scene, outside the Play start trace).
- **Lua lifecycle logging** in user scripts still costs about 0.25 ms per line written to the log at Play stop (323 ms for 1,250 scripts).
- **The runtime `open` trace** has a constant ~33 ms outside the named stages at every scene size; not investigated.
