# Incremental render-scene synchronization (A5.2)

Status: implemented 2026-12-25, awaiting review. Report: [RENDERING_A5_2_REPORT.md](RENDERING_A5_2_REPORT.md). Builds on the [shared render scene](SHARED_RENDER_SCENE_ARCHITECTURE.md). Rule served ([performance charter](HEPHAESTUS_PERFORMANCE_CHARTER.md)): eliminate unnecessary work automatically, without trading correctness.

## Problem

`RenderScene::Synchronize` runs once per frame and compares every render-relevant entity with its record. At 50,000 objects it took 4–4.6 ms in the microbenchmark and 4.5–6.4 ms in the editor with nothing changing. Ablation of the A5.1 loop at 50,000 objects (one variable at a time, 3 runs each):

| Removed from the no-op sync | Time saved |
|---|---|
| Material value comparison (component vs record copy, ~280 B each) | ~1.3 ms |
| Other content checks (mesh, paths, bounds, flags, name) | ~0.65 ms |
| Memory estimate (walked every slot every sync) | ~0.4 ms |
| Flags (3 sparse lookups) / tag compare | ~0.1 ms each |
| Remainder: traversal, transform compare, record touches, world resolution, removal scan, ordered list | ~1.8 ms |

The cost is reading memory: about 1.3 KB per entity across components, records, heap strings and material copies, which is roughly 65 MB per frame at 50,000 objects. Doing less arithmetic does not help. Removing writes and scans saved almost nothing on its own (4.0–4.4 ms after the first step). Only reading the same bytes on several cores at once moved the number.

## Why the sync still compares everything

Skipping an entity requires knowing that nothing wrote its components. The audit found no writer discipline to rely on:

- **Direct references everywhere.** Non-const access sites in `engine/` and `Plugins/`: TransformComponent 152 in 29 files, MeshRendererComponent 72 in 21, TagComponent 44 in 20, CharacterComponent 47 in 12, LightComponent 16 in 5, MaterialComponent 4 in 5.
- **Write signals are almost unused.** Only 3 uses of `patch`, `replace` or `on_update`. EnTT update signals fire only through those calls, so plain `get<T>().x = …` writes are invisible to them.
- **Scripts and plugins write directly.** Lua writes components through references, for example `MeshRendererComponent::visible` at `LuaScriptEngine.cpp:4787`. C++ scripts and plugins get the whole scene through `ScriptBase::GetScene()` and can write anything.
- **Rejected detectors:**
  - Raw byte snapshots: they miss same-length edits inside heap strings and vectors.
  - Hashes: collisions break exactness.
  - Page protection or OS write-watch: not portable, and component heap data lives outside the pools.

So the sync stays exact by comparing every render-relevant byte, which sees every writer: C++, Lua, plugins, animation, physics, the editor, undo and redo. A5.2 makes that comparison cheap and makes the apply step cost only what changed. Structural removals use counts and are exact.

## Design

`Synchronize` keeps its contract and its call sites. Each of the two entity passes, transforms and mesh instances, now has two phases.

1. **Classify (parallel, read-only).**
   - The view's entities are copied into a scratch array in view order. Chunks of at least 4,096 entities are compared on worker threads.
   - Workers read only: the registry through a `const` reference (const access never creates pools), plus the records and transform nodes.
   - Each worker writes only its own range of a per-entity result array, so the results are deterministic and independent of thread timing.
   - Transforms produce a single bit: the node matches its component (position, rotation, scale, parent) or it does not.
   - Mesh instances get one of four states:
     - `kClean`: everything the full path compares matches, and the world is unchanged (root node not dirty and the same world version).
     - `kCheckWorld`: content matches, but the node has a parent. Its world is resolved in order on the owning thread, then the record becomes `kClean` or `kContentSame`.
     - `kContentSame`: content matches, but the transform changed. Only the transform, model and bounds work runs.
     - `kFullPath`: everything else. That covers a new record, a reused entity index, a record created in the previous sync (its history is validated once), content that differs, runtime-generated character meshes (their draw matrix follows the pose every frame), a mesh-bounds revision change, and full-scan mode. The A5.1 code then runs unchanged: it compares again and applies.
2. **Apply (owning thread, in view order).**
   - `kClean` records only append their slot to the ordered list. Nothing else runs and nothing is written.
   - Everything else runs the existing code. Creation, destruction, slot reuse, material store calls, spatial index updates and stamps keep their order and meaning.

**Content predicate.** `RenderScene::contentMatches` is the single statement of "the record already equals the entity". It covers flags (including Character, CharacterController and dynamic RigidBody), mesh handle, parts, submesh count, authored bounds, mesh asset path, applied material paths, name, the material copy (presence and value), and the pose palette. Records are written only on the full path, which compares again, so a predicate that answers false too often only costs time. One that answers true too often would hide an edit. The randomized tests and verify mode guard against that (below).

**Writes only on change.**
- The per-sync `seenSync` stamps on records and transform nodes are removed.
- `worldVersion` and `historyValid` are stored only when they change.
- Root transform nodes no longer write a per-sync memo; their world depends on their own values only. Parented nodes keep the memo.
- `TransformNode::world` moved to the end of the node, so the compare pass reads the first part only.

**Removal without scans.** Every visit matches exactly one live record or node, so the counts tell whether anything left the view:
- live records ≠ mesh entities visited, or
- live nodes ≠ transforms visited.

Only then does a removal pass run. It checks each record's entity with `registry.valid` plus `all_of<Transform, MeshRenderer>`, and each node with `all_of<Transform>`. `RenderSceneStats::removalScan` reports when it ran.

**Draw matrix.** The model matrix is recomputed only when the world changed, the content changed (which covers the runtime-generated flag and authored bounds), or the mesh is runtime-generated (pose-dependent).

**Memory estimate.** The per-record and interned-path part is recomputed only after a sync that created, destroyed or changed content or poses, or interned a new path. Container capacities are still read every sync.

## Change information for consumers

| API | Meaning |
|---|---|
| `ChangedObjects()` | Ids of the records the last sync created or changed (transform, content, pose or bounds), in view order. A record's fields tell what changed: `historyValid == false` means created, a new `contentSync` means content. |
| `DestroyedObjects()` | Ids the last sync destroyed. They are already stale. |
| `Stats().entitiesVisited`, `recordsUpdated`, `removalScan` | Work done, for profiling and the tests. |
| `RenderObject::contentSync`, `ContentStamp()` (unchanged) | Content changes, including identities created by `RequestMaterialId` between syncs. `RenderPreparationTracker` keeps using the stamp, so it also sees those. |

`ChangedObjects()` is what A5.3's cached shadow caster items and draw items need: rebuild the items of the records in the list and drop those in `DestroyedObjects()`. A full rebuild (`Stats().fullRebuild`) means everything is new. Nothing in the renderer consumes the lists yet. Batching, visibility and the material cache keep their per-slot `changedSync` and `contentSync` checks, which A5.2 does not change.

## Correctness guarantees

- **Nothing is skipped on trust.** Every render-relevant byte is compared every sync. An entity skips the apply step only when the comparison says it matches.
- **Determinism.** The results do not depend on thread count or timing: workers write disjoint ranges, and apply runs in view order on one thread. Records, order, ids, stamps, spatial index calls and material store calls are those of the serial A5.1 path.
- **Threading.** Workers start and finish inside `Synchronize`, on the thread that owns the scene. Nothing else may write the scene during `Synchronize` (the existing contract). Worker code makes no ECS writes, no allocations visible to others and no `intern` calls.
- **Fallback and comparison:**
  - `HEPHAESTUS_RENDER_SCENE_FULL_SCAN=1` runs the removal scans, model recomputation and memory estimate every sync, and sends every record down the full path, as before A5.2. The results are identical.
  - `HEPHAESTUS_RENDER_SCENE_THREADS=N` caps the classify chunks (`1` = single-threaded).
- **Independent verification.** `HEPHAESTUS_RENDER_SCENE_VERIFY=N` compares every Nth sync against a fresh full extraction, which never uses the incremental path's state. The validation runs use it with `N = 1` (every sync).
- **Tests** (`RenderSceneTests`):
  - unchanged scenes write nothing and publish empty lists;
  - in-place writes that bypass every notification: same-length edits of heap strings (tag, mesh path, material path, texture path), material values set and set back, flags, authored bounds, scale, a body added and made static;
  - a bounds-source revision updates every record;
  - 120 steps of random edits of 14 kinds on 9,000 entities (threaded), each compared against a fresh extraction, with every edited record required to be in the change list;
  - the existing hierarchy, Play, scene switch, deletion and reuse, animation and random-edit tests.
  - Two deliberate mutations of the implementation, ignoring material values and treating parented records as clean, each failed 168–170 checks.

## Limits

- The no-op sync is still linear in entities: it compares every byte, now on several cores. Reaching cost proportional only to changes requires write tracking that every writer honours (a `Scene` write API or EnTT `patch` throughout the engine, scripts and plugin API), with polling kept for writers that do not. That is a separate decision, recorded in the report.
- `std::async` per chunk: pooled threads with MSVC, new threads on other standard libraries. Replace it with a shared job system once the engine has one.
- Single-threaded scenes (under 8,192 objects) pay the classify pass on top of the full path when everything moves: +6–12% in the all-moving microbenchmark at 1,000–5,000 objects (+0.01–0.09 ms). Static and partly moving small scenes are 2–14% faster.
- Editor billboard icons, lights, environments, cameras, probe volumes and particles are still rebuilt every sync. The icon pass measured about 0.05–0.15 ms at 50,000 objects.
