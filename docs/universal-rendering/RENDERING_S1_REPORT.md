# Rendering S1 report: scene loading and activation

Measured 2026-12-20 on the working tree based on `ea15a53` (A1 + A2 + A3 + S1, uncommitted). Same machine as [R0](RENDERING_BASELINE_R0.md), [A2](RENDERING_A2_REPORT.md) and [A3](RENDERING_A3_REPORT.md): RTX 4090, driver 621.47, i9-13900KF, Windows 11. Design: [SCENE_LIFECYCLE_ARCHITECTURE.md](SCENE_LIFECYCLE_ARCHITECTURE.md).

The A3 baseline is a copy of the tree with the A3 JSON parser and serializer restored and the S1 lifecycle traces kept, so both builds report the same stages.

## Summary

At 25,000 entities in the editor, scene open went from 1,190 to 242 ms (−80%), Play stop from 2,321 to 388 ms (−83%) and Play start from 525 to 190 ms (−64%). Cost per entity is flat from 1k to 50k. On the mixed workload (physics, Lua, lights, hierarchies, characters), Play start and stop at 25k went from 53 s and 55 s to 0.7 s and 0.8 s; that cost was the editor console, not the scene. The packaged runtime deserializes a 25k scene in 153 ms instead of 1,116 ms. Rendering is pixel-identical to A3 in all seven compared scenes, before and after Play.

## What changed

| Change | Where |
|---|---|
| JSON objects are an insertion-ordered vector (`JsonObject`) instead of an `std::unordered_map` per value; members and array elements parse in place; strings append unescaped runs; numbers use `std::from_chars` | `engine/Scene/Json.h/.cpp` |
| One scene writer: `SerializeToString` (the old string writer dropped C++ `ScriptComponent`s); floats via `std::to_chars`; one reused block stream | `engine/Scene/SceneSerializer.cpp` |
| Read and parse split; snapshots restore from memory (no temp file); per-light log line removed | `SceneSerializer.cpp` |
| Lifecycle traces for open, mesh registration, Play start/stop and runtime reload, with per-stage times | `engine/Scene/SceneLifecycleTrace.h/.cpp` (new), `EditorContext.cpp`, `PlayModeManager.cpp`, `QtEditorEngine.cpp`, `EditorMainWindow.cpp`, `GameMain.cpp` |
| Outliner rebuilt once per open instead of twice; per-mesh "Mesh Library Contents" log dump removed | `EditorMainWindow.cpp`, `QtEditorEngine.cpp` |
| Editor console inserts a burst of log lines in one batch (insert, trim, filter, scroll once per poll) | `EditorConsolePanel.cpp/.h` |
| Shutdown: Qt libraries a plugin brings in are pinned so `~QApplication` cannot call into an unloaded `Qt6Network` | `engine/Plugins/PluginSystem.cpp` |
| Swapchain recreation is skipped while a surface reports no extent (a dialog viewport while the editor closes) | `VulkanSwapchain.cpp/.h`, `QtEditorEngine.cpp` |
| `Qt::UniqueConnection` removed from three lambda connections (ignored by release Qt, an assert in debug Qt that stopped the Debug editor from starting) | `EditorMainWindow.cpp` |
| Crash handler logs `module+offset` and the faulting thread's stack | `engine/Core/EngineLog.cpp` |
| Benchmarks: load ladder to 50k; `Bench_Mixed_<N>` (static meshes with materials, dynamic bodies, Lua, point lights, parent chains up to 20 deep, animated characters) and `Bench_Unique_<N>` (one OBJ per entity) | `tools/rendering_baseline.py` |
| Tests (below) | `SceneLoadScalingTests.cpp`, `RuntimeSceneLifecycleTests.cpp` |

## Root causes

| Symptom (A3) | Cause | Fix |
|---|---|---|
| 1.0 s parse at 25k | Every `JsonValue` held an MSVC `unordered_map`: it allocates even when empty and its move is not `noexcept`, so each vector growth deep-copied the subtrees already parsed | Flat ordered vector for objects; parse into the final slot |
| 2.3 s Play stop at 25k | Restore = the same parse plus a temp file round trip; snapshot writer used `ostringstream` float formatting and a fresh stream per component | Same parser fix; restore from memory; `to_chars`; reused stream |
| 53–55 s Play start/stop on mixed scenes at 25k (grew superlinearly: 0.6 s at 1k, 4 s at 5k) | Lua `onAwake`/`onEnable`/`onDisable`/`onDestroy` log one line per script. The console added each line to a `QTreeWidget` with per-row filter, trim, scrollbar and scroll-to-bottom work, each costing O(rows): 500 lines took 4.0 s | Batch insertion per poll; `setHidden` only when the state changes |
| 430 ms warm reopen of a 1,000-asset scene, 406 ms unload | One flushed log line per mesh in the library on every mesh rebuild | Removed |
| ~85 ms of a 25k open spent in the outliner | Rebuilt twice per open | Once |
| Editor shutdown access violation (every exit since before A1) | Fab and Sketchfab are the only modules that load `Qt6Network`. Unloading them unloaded it, and `~QApplication` later called into it (stack: `RunQtEditor` → `~QApplication` → `Qt6Core` → unloaded address inside `Qt6Network`, found by matching the fault address against the module list taken before shutdown) | Pin `Qt6*` modules when a plugin loads; Qt itself never unloads its libraries while the application lives |

Unique-asset loads are import-bound: 1,000 small OBJ files take 1.16 s in registration, of which 0.53 s is GPU upload (a command buffer and `vkQueueWaitIdle` per mesh) and the rest is file import. Not changed in S1 (see limitations).

## Benchmarks

### Editor lifecycle (A3 baseline vs S1, median ms)

A3: 2 complete runs (a third failed to connect at startup; an earlier partial run agrees). S1: 3 runs. Driver: `lifecycle_bench.py` over MCP; times are round trips including the frames until the editor answers. Cold = open from `Bench_Empty`; warm = reopen; unload = open `Bench_Empty`. Peak = private bytes sampled every 5 ms during Play stop.

| Scene | Cold open | Warm open | Play start | Play stop | Unload | Peak private MiB |
|---|---|---|---|---|---|---|
| Load_100 | 35 → 26 | 35 → 23 | 184 → 191 | 58 → 70 | 24 → 23 | 732 → 733 |
| Load_400 | 33 → 24 | 28 → 25 | 55 → 72 | 91 → 30 | 26 → 22 | 745 → 735 |
| Load_1000 | 56 → 33 | 53 → 28 | 82 → 56 | 103 → 35 | 18 → 30 | 780 → 741 |
| Load_5000 | 237 → 62 | 237 → 56 | 112 → 72 | 454 → 90 | 12 → 29 | 1040 → 798 |
| Load_10000 | 501 → 103 | 488 → 90 | 239 → 89 | 983 → 173 | 24 → 14 | 1431 → 876 |
| **Load_25000** | **1190 → 242** | **1170 → 217** | **525 → 190** | **2321 → 388** | 30 → 34 | **2337 → 1110** |
| Load_50000 | 2570 → 450 | 2474 → 429 | 1027 → 330 | 5135 → 762 | 47 → 47 | 4320 → 1508 |
| Mixed_100 | 143 → 50 | 25 → 15 | 50 → 52 | 61 → 58 | 18 → 23 | 875 → 857 |
| Mixed_400 | 38 → 30 | 57 → 23 | 46 → 52 | 246 → 58 | 16 → 41 | 884 → 863 |
| Mixed_1000 | 170 → 101 | 81 → 32 | 632 → 40 | 533 → 90 | 23 → 26 | 969 → 917 |
| Mixed_5000 | 264 → 77 | 241 → 75 | 4203 → 188 | 13165 → 193 | 24 → 29 | 1237 → 950 |
| Mixed_10000 | 513 → 139 | 506 → 144 | 26053 → 329 | 26887 → 357 | 40 → 44 | 1639 → 1013 |
| **Mixed_25000** | **1226 → 312** | **1212 → 312** | **53483 → 693** | **55385 → 795** | 23 → 45 | **2571 → 1230** |
| Mixed_50000 | 2867 → 602 | 2893 → 609 | 54466 → 1377 | 58585 → 1542 | 48 → 60 | 4598 → 1632 |
| Unique_10 | 69 → 77 | 22 → 13 | 29 → 49 | 71 → 56 | 36 → 25 | 2034 → 974 |
| Unique_100 | 222 → 206 | 60 → 28 | 32 → 45 | 94 → 49 | 58 → 24 | 2029 → 976 |
| Unique_1000 | 1456 → 1321 | 430 → 28 | 36 → 42 | 520 → 85 | 406 → 10 | 2015 → 981 |

Sub-100 ms differences on small scenes are within run-to-run noise (single samples of 20–70 ms vary by ±20 ms). Load_100 Play start (~190 ms in both) is the first Play of the session (Lua engine start-up). Unique peaks are high in A3 because the 50k scenes before them left 2 GB committed; see memory.

**Where the time goes now (S1, Load_25000).** Open 203 ms in the trace: read 14, parse 90, components 26, release document 25, outliner 40, ECS create 4, other 4; mesh registration 7 ms; first-frame full render-scene extraction 14 ms. Play start: snapshot 141 ms. Play stop 337 ms: parse 191, components 38, release 43, editor notify 48. Mixed_25000 Play stop adds Lua `onDisable`/`onDestroy` (323 ms for 1,250 scripts) and character rebinding (76 ms); Play start's wall time (693 ms vs 148 ms in the trace) includes the first Play frame, which creates 2,500 physics bodies and runs every script's first update.

**Targets at 25k:** construction −50% (got −80% cold open, −84% deserialize in the unit harness); Play restore −50% (−83%); linear scaling (per-entity open 9.7 µs at 25k and 9.0 µs at 50k; unit harness deserialize 4.5 µs per entity from 5k to 50k); no memory increase (peak halved, see memory); rendering unchanged (pixel-identical).

### Unit harness (`SceneLoadScalingTests`, Release, 3 runs, ms)

| Size | Deserialize | Snapshot (serialize) | Restore (in place) | Parse only |
|---|---|---|---|---|
| 5k | 129 → 21 | 104 → 34 | 367 → 52 | |
| 25k | 704 → 113 | 516 → 166 | 1958 → 277 | 627 → 60 |
| 50k | 1548 → 226 | 1026 → 333 | 4543 → 560 | 1319 → 122 |

### Packaged Release runtime (`HephaestusBuild --config Release`, 3 runs, median ms)

| Scene | Deserialize A3 → S1 | S1 `open` trace (read, parse, construction, physics, scripts, mesh registration) |
|---|---|---|
| Load_1000 | 35 → 6 | 40 |
| Load_5000 | 211 → 29 | 66 |
| Load_10000 | 471 → 59 | 95 |
| Load_25000 | 1120 → 153 | 190 |

The runtime `open` has a constant ~33 ms outside the named stages at every size (host work between the scene read and `Ready`); not investigated.

## Tests

| Check | Result |
|---|---|
| Release build | succeeds, no warnings in changed code |
| Debug build | succeeds, no warnings in changed code |
| `ctest -C Release` | **83/83 passed** (after the last code change) |
| `ctest -C Debug` | **83/83 passed** |
| `SceneLoadScalingTests` (new cases) | load, snapshot and restore per size with growth bounds (< 4× per-entity growth); canonical round trip (load the text into a fresh scene, serialize again; ids are live handles and are renumbered, so raw text cannot be compared); JSON compatibility: duplicate keys keep the first, document order, escapes, `\u` and surrogate pairs, every JSON whitespace, out-of-range numbers, deep nesting, 13 malformed documents rejected, `operator[]`/`at`/`erase`; malformed scenes: truncated, wrong root type, missing `entities`, entity without id, missing file |
| `RuntimeSceneLifecycleTests` (`PlaySnapshotRestoresAuthoredScene`) | a scene with a 3-level hierarchy, mesh and material asset references, a material override, C++ and Lua scripts, a dynamic rigid body, a light, a prefab instance (missing-prefab stub) and a selection survives 20 Play cycles with gameplay edits (entities created, destroyed, reparented, moved, components changed): canonically identical text, constant entity count, constant entity storage after the first cycle, old handles invalid, selection, asset references (no mesh handle authority), script names, hierarchy and prefab link restored; a truncated snapshot is rejected and leaves the scene untouched |
| Existing `RenderScene`, `RenderProfiling` and the other 79 suites | pass unchanged |

## Editor and package validation

Validation runs use `VK_LAYER_KHRONOS_validation` (SDK 1.4.363.0, errors and warnings to file) and `HEPHAESTUS_RENDER_SCENE_VERIFY=1` (fresh extraction compared on every sync).

| Check | Result |
|---|---|
| Editor (Release): Static, Lighting, Animated, Mixed_1000, EnvironmentReflectionTest, MultiMaterialRuntimeTest and the Hephaestus FPS plugin's `FPSVerification` map (40 entities with Lua gameplay scripts, physics, a character controller and plugin-mounted assets), 5 Play cycles each, under validation and verify | capture after the cycles matches the capture before them within 1 LSB (max channel difference 0–1, 0% of pixels over 2); no mesh re-uploads; **0 validation messages, 0 verify differences** |
| Scene switching and repeated Play | 8 switch cycles Load_25000 ↔ Empty and 8 Play cycles on Mixed_5000: private bytes level off (749 → 765 MiB, flat for the last four cycles; 846–863 MiB); render-scene records created minus destroyed equals live records; `objects` is 0 after every unload; VMA unchanged |
| Hot reload (A3 closeout), real editor: MCP `asset.import_pack` of a folder pack, an entity showing its model, then `asset.reimport_pack` from a different source, under validation | the cube becomes the new shape in place (captures in `build/rendering-baseline/s1/val`); one mesh upload (6 → 7); **0 validation messages**. MCP `asset.reimport_pack` runs the same `applyReimportedPack` → `ReloadMeshFiles` + `RebuildSceneMeshes` path as the Content Browser's **Reimport Pack**; the A3 report's "UI-only" note was wrong and is corrected |
| Material Graph preview (A3 closeout), real editor: a graph material (TexCoord → Base Color) opened by double-clicking it in the Content Browser (Windows UI Automation), under validation | the Material Editor opens with the graph, compiles it (Ready) and the preview sphere shows the UV gradient, so the compiled shader reaches the preview entity through the entity-keyed `SetMaterialShaderOverride`; **0 validation messages**. Closing the editor with the dialog open first exposed the swapchain bug fixed above (33 validation errors and an exception out of a Qt event handler); after the fix the same sequence exits with code 0 and no messages |
| Editor shutdown (A3 closeout) | access violation reproduced in Release and Debug (stack above); after the fix the Release editor exits with code 0 after open, Play and switch (2/2 runs), the Debug editor exits with code 0 |
| Debug editor | runs after the `UniqueConnection` fix; requires Qt's debug DLLs, which the build does not deploy into `Debug/` (deployed here with `windeployqt --debug`) |
| Packaged Release runtime under validation and verify: Static, Animated, Lighting, Load_25000 | **exit code 0 on window close, 0 validation messages, 0 verify differences, no fatal log lines** |
| Development package | built, but `HephaestusBuild` reported `BUILD_RUNTIME_RELEASE_FALLBACK` (no Development player available) and packaged the Release player; so the Debug runtime was not exercised in a package this time |

## Visual regression

Same scenes, same cameras (benchmark camera file, or a fixed camera for scenes without one), same window size, A3 editor vs S1 editor:

| Scene | Before Play: A3 vs S1 | After Play cycles: A3 vs S1 |
|---|---|---|
| Bench_Static, Bench_Lighting, Bench_Animated, Bench_Mixed_1000, EnvironmentReflectionTest, MultiMaterialRuntimeTest, FPSVerification | **max channel difference 0** (pixel-identical) | **0** |

## Memory

- **Peak during Play stop** halved at large sizes (Load_25000 2,337 → 1,110 MiB; Mixed_50000 4,598 → 1,632 MiB): the DOM no longer holds a hash map per value, and it is released before activation.
- **Retained after large scenes:** A3 kept about 2.0 GB committed after the 50k scenes (the last unload left 1,995 MiB); S1 keeps 956 MiB, against 700 MiB at session start. The remainder is allocator retention, not growth: repeated switching levels off (above).
- **GPU:** VMA stays at 257.5 MiB (Load) and 284.3 MiB (Mixed, with characters) across every open, Play and unload in both builds. Render-scene memory is released on unload (`Reset` frees capacity).
- **Asset reloads:** reopening a scene, Play stop and switching between scenes that share assets upload no meshes and load no textures (`meshUploads` 5 or 7, `textureLoads` 9 throughout). Unique assets stay resident: after Unique_1000, `meshUploads` is 1,007 and stays there after unload (append-only mesh library, see limitations).

## Ownership

See the [ownership table](SCENE_LIFECYCLE_ARCHITECTURE.md#resource-ownership). Unchanged in S1 except that the parse document is now explicitly released before activation, Play snapshots are restored from memory, and the console owns batches of log rows rather than single rows. Mesh handles stay in `MeshRendererComponent` as runtime-only values; moving them out is not yet a safe migration (no generations, no asset key for dynamic and character meshes, about 80 use sites in both hosts). The reasons are listed in the architecture document.

## Plugin API

`PluginAPI.h` is unchanged. The A3 renderer signature changes (`RenderFrame(const RenderScene*)`, entity-keyed `SetMaterialShaderOverride`, removal of `MeshRendererComponent::texturesWarmed`) affect only code that includes engine headers directly. The migration is documented in [plugin-api.md](../plugins/plugin-api.md#rendering-changes-for-code-that-includes-engine-headers-2026-12). Plugins now keep any Qt library they load mapped until the editor exits.

## Limitations

- **Append-only mesh library.** Static meshes are never released before renderer shutdown; a session that visits many scenes with different assets keeps them all (1,007 meshes after Unique_1000). Needs generational mesh handles and per-scene reference counts.
- **Serial unique-asset import and upload** (1.16 s for 1,000 small OBJ files; 0.5 ms per mesh is the per-mesh `vkQueueWaitIdle`).
- **Text snapshots** scale with the scene (snapshot 141 ms, restore 337 ms at 25k). Fine at these sizes; an incremental or ECS-level snapshot would need a second definition of authored state.
- **Undo** snapshots the whole scene per edit.
- **Runtime reload** parses the file twice (staged validation, then the real load).
- **First Play frame** creates every physics body and runs every script's first update in one frame (about 0.5 s on Mixed_25000).
- **Lua lifecycle logging** in user scripts (one `engine_log` per callback) still costs about 0.25 ms per line in the log file at Play stop (323 ms for 1,250 scripts); the console no longer amplifies it.
- **Runtime `open`** has a constant ~33 ms outside the named stages.
- The Debug build does not deploy Qt's debug DLLs, and `HephaestusBuild --config Development` fell back to the Release player on this machine.
- "Material UBO capacity exceeded (1024)" still appears in large scenes (pre-existing, renderer).

## S2 recommendations

1. Build per-view culling on `RenderScene` records as planned; extraction after load is already cheap (14 ms full rebuild at 25k, 0.4 ms incremental sync at 5k mixed), so culling needs no change to the lifecycle.
2. Introduce generational mesh handles and reference-counted mesh residency before any streaming work; that also lets mesh handles leave the ECS.
3. Batch static mesh uploads (one submit per registration pass) and import unique assets in parallel, if real projects show unique-asset loads.
4. Spread first-Play body creation across frames or build bodies during Play start with the broadphase optimized once.
5. Keep the lifecycle traces and the `Bench_Mixed` ladder as the regression gate for S2–S4.
