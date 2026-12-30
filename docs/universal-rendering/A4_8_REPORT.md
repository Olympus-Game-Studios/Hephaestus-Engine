# A4.8 report: material cooking and final validation

Recorded 2026-12-24 on `feature/universal-rendering` (A4.7 committed as `6450396`), RTX 4090, driver 621.47, Vulkan SDK 1.4.363.0 (glslang 16.6.0), Windows 11. Design: [MATERIAL_COOKING_ARCHITECTURE.md](MATERIAL_COOKING_ARCHITECTURE.md). A4 closeout: [UNIVERSAL_MATERIAL_SYSTEM_FINAL_REVIEW.md](UNIVERSAL_MATERIAL_SYSTEM_FINAL_REVIEW.md). Raw data: `build/rendering-baseline/a48/` (local, not committed).

A4.7 baselines were re-measured, not copied: the A4.7 editor, game and packager were rebuilt from `6450396` in a separate worktree and run interleaved with A4.8.

## 1. Cooking architecture

Packaging now cooks materials for Standard instead of copying the editor's files.

| Before (A4.7 package) | After (A4.8 package) |
|---|---|
| Every `.hemshader` copied as the editor left it, stale or not, each with its own SPIR-V | Each program once (`shaders/materials/<source>-<surface>.hemprogram`); every material keeps a bindings-only `.hemshader` (textures, parameter values, hashes) |
| A material with no editor-compiled program ships without one and draws with the standard surface | The cook compiles it (Release fails if it cannot) |
| `shaders/source` (engine GLSL, compiler input) shipped | Not shipped |
| `.hemshader` files of deleted or no-longer-graph materials shipped (and drawn) | Removed |

- **Where it runs.** `CookMaterials` (`engine/Build/MaterialCooker.cpp`, in BuildCore) runs inside `PackageStager::stage` over the staged copy, for the editor's Build menu and `HephaestusBuild.exe` alike. It never writes into the project or plugins.
- **What the game links.** The generator and glslang moved into a `HephaestusStandardMaterialCompiler` library, linked by EditorCore and BuildCore. `HephaestusGame.exe` links no glslang (checked: no glslang strings in the binary), so a package cannot compile a shader in any configuration.
- **What it reports.** Every case it cannot settle is a problem naming the material, the requirement, what was shipped instead and the action. Release turns an unverifiable or failed program into an error (architecture §4).

**Packaged runtime behaviour** (architecture §6):
- **Missing, malformed or mismatched program:** a logged error ("repackage the game"), then the standard surface draws the material.
- **Runtime-generated graph:** a compatibility `Fallback` report, then the standard surface.
- **Unknown extensions:** untouched, because packaging never rewrites `.hematerial` files.
- **No silent compile:** none of these paths compiles anything.

## 2. Permutation strategy

Standard has two modules per graph program, raster and ray-traced. Both are always cooked, because ray-tracing support is a device fact found at runtime. Render states (opaque, two-sided, alpha blend, additive) are pipelines over the same modules, not shader permutations. Static switches give distinct `sourceHash` values and are cooked only for combinations a material actually uses. Nothing is pre-generated combinatorially.

Deduplication is by key. The cook summary is the inventory ("N programs").

| Project | Graph materials | Programs packaged | Reused (dedup) |
|---|---|---|---|
| `pkgproj-a47` (A4.5 node set) | 51 | 45 | 6 |
| Library (below) | 3,051 | 1,045 | 2,006 |
| Shared-graph test (`MaterialCookTests`) | 3 | 2 | 1 |

**Missing or unsupported programs:** `MATERIAL_COOK_FAILED`, `_STALE_PROGRAM` and `_UNVERIFIED`, plus the runtime compatibility report.

**Skinned meshes:** a skinned mesh with a graph material is drawn with the standard surface, since no skinned graph permutation exists. That is now logged once per material instead of happening silently.

## 3. Incremental cooking and invalidation

**Key** = `sourceHash` (graph IR, constants and static switches through the generated GLSL) + `surfaceHash` (`triangle.frag` and its includes, plus `StandardMaterialCompilerIdentity()`: compiler version 1 and the glslang version) + interface version + program file version + target. Runtime values and textures are bindings and never enter the key. Project configuration and device capabilities do not change Standard's program, so they are not in the key. Compatibility still evaluates them at runtime.

**Reuse order:**
1. A program this cook already wrote.
2. The editor's file, if all its hashes match.
3. The previous package's program of the same name, on incremental builds.
4. Otherwise compile.

`MaterialCookTests` covers this, with each scenario packaged twice or edited:

| Scenario | Result |
|---|---|
| Full cook from editor files | 0 compiled, 3 reused, 2 programs; orphan `.hemshader` removed; bindings ≪ program; ray-traced module present |
| Same inputs again | Byte-identical output |
| Incremental, editor files deleted | 0 compiled, 2 reused from the previous package |
| Parameter value edit | 0 compiled; new value in the bindings |
| Constant edit in one material | Only that program compiles; the other two materials are byte-identical |
| Shader include changed | Both programs compile; older cooked data ignored |
| Corrupt, missing, mismatched or outdated program/bindings | Each rejected with its message |
| No shader sources (tool can't verify) | Development: warning, ships; Release: fails for missing or stale programs |
| Graph with an unloaded plugin node | Ships the editor's program, marked `MATERIAL_COOK_UNVERIFIED` |

**Compiler version change.** Bumping the version, or a new glslang, changes `surfaceHash`. Every program recompiles once, and existing editor files are reported as stale once (20 listed, then one summary line). The test fixtures cover this through the shader-include scenario. In real projects every A4.7-compiled file showed up as stale in its first A4.8 package ("51 editor programs out of date").

## 4. Package size and build time

**Package size** (bytes; the projects as used in A4.7 validation):

| Package | A4.7 | A4.8 | Change |
|---|---|---|---|
| Graph project, Release | 17,084,070 | 16,265,707 | −4.8% |
| Graph project, Development | 33,927,852 | 33,100,785 | −2.4% |
| `pkgproj-s4` (no graph materials), Release | 68,141,355 | 68,109,487 | −32 KB (`shaders/source`) |
| Library project, Release | 308,675,387 | 174,458,700 | −43% |

The library project is `pkgproj-a47` plus three groups of materials:
- 2,000 materials sharing one graph with distinct parameter values (each with an A4.7 editor `.hemshader` of 133,744 B);
- 2,000 flat materials;
- 1,000 materials with distinct graph code and no editor program.

A4.7 shipped the 2,000 shared copies (267 MB). It shipped nothing for the 1,000 distinct graphs, which would have drawn with the standard surface. A4.8 ships 1,045 programs (139.3 MB, about 133 KB each) and 3,051 bindings files (475 KB in total, about 156 B each). For the 2,000 shared-graph materials alone that is 267.5 MB down to about 0.45 MB.

**Packaging time** (wall clock, `HephaestusBuild.exe`, interleaved, Release):

| Project, mode | A4.7 | A4.8 | Of which cook (A4.8) |
|---|---|---|---|
| Graph project, clean | not measured | ≈1.1 s | 0.68–0.97 s, 45 compiles |
| Graph project, incremental, no change | — | — | 0.30 s, 0 compiles |
| Library, clean | 3.0–3.6 s | 17.2–17.9 s | 14.6 s, 1,045 compiles |
| Library, incremental, no change | 18.1–18.3 s | 15.8–16.2 s | 3.5 s, 0 compiles |

- **Clean build cost.** The extra clean-build time is the 1,045 compiles (about 11 ms each). One thousand of them are graphs A4.7 never compiled for the package at all.
- **First version of the cook.** It read the staged copies and took 19.2 s for a no-compile cook of 5,054 materials. Profiling showed reads of just-copied files costing about 1.7 ms each: on-access antivirus scans a new file the first time it is opened. The test: 7,105 files read in 12.3 s from a fresh copy, against 0.2–0.3 s from already-scanned ones. The cook now reads each input from the folder it was copied from (same bytes), which brought that cook down to 3.5 s. `ReadCompiledMaterialShader`/`ReadBytes` also replaced a character iterator with one sized read (1.4 s → 0.36 s for the reuse lookups). The game uses the same reader.
- **Slow incremental packaging, not caused by A4.8.** Incremental packaging is slower than clean in both versions. `CopyOne` compares every file byte for byte with the previous package (`SameFile`), which costs more than copying. Recorded for a packaging milestone; not changed here.

## 5. Runtime compile and pipeline measurements

| Measurement | Result |
|---|---|
| Shader compiles in packaged games | 0 in every run (no compiler linked) |
| Shader compiles per runtime parameter edit (editor, 20 edits × 2 sessions) | 0 (21 reuses each session) |
| Static-switch edits (compile-time by design) | 1 compile per new combination (5 for 4 edits; ~118 ms total) |
| First edit of an A4.7-compiled material in the A4.8 editor | 1 compile (compiler identity changed; once per program) |
| Shared graph, 2,000 materials recompiled by the editor | 1 compile, 1,999 reuses |
| Graph-project package: pipeline sets built | 30 programs, all on frame 1 (first visibility) |
| Pipeline creation, packaged, no validation layers | 23.0 ms (warm `VkPipelineCache`) and 24.0 ms (cache disabled) total; max 1.6 ms per program; 3 runs each |
| Same with validation layers | 49.5 ms total |
| Packaged startup to Ready | A4.7 432–434 ms (one outlier at 679), A4.8 425–435 ms |
| Unexpected pipeline creation during gameplay | none: every build was on frame 1; each one is now logged with its frame number (`Built material pipelines for program … (frame N)`) |

**Pipeline cache audit.**
- The persistent cache is keyed by vendor and device, validated against `pipelineCacheUUID`, and stored in user data, never in packages, because device caches don't port across GPUs or drivers.
- Turning it off barely changes the cost here (24.0 vs 23.0 ms), because the NVIDIA driver also keeps its own disk cache. Driver settings were not changed, so a truly cold driver was not measured in A4.8. A4.7 measured 465–483 ms per new program in the editor with a cold driver.
- Warm-up at material bind was rejected. Binding happens at first visibility too, so it would move no work.
- Preparing pipelines at scene load needs an inventory of (program, render state) per scene and belongs to a separate milestone (§10).

## 6. Frame-time consistency

**Outdoor_50000 edge view (investigation requested in §10).**
- A4.7 had reported this view about 0.4 ms slower than A4.6. That was two rounds, with A4.7 always running second.
- Re-measured: A4.6 snapshot, A4.7 (worktree at `6450396`) and A4.8, four rounds with the order rotated.

| View | A4.6 | A4.7 | A4.8 | (median CPU frame ms; range over 4 runs) |
|---|---|---|---|---|
| Outdoor_50000 edge | 6.19 (5.91–7.02) | 5.99 (5.81–7.16) | 5.93 (5.84–6.59) | |
| Outdoor_50000 eye | 3.70 | 3.70 | 3.81 | |
| Outdoor_50000 overview | 4.47 | 4.44 | 4.48 | |
| Vis_50000 all / half / tenth / none | 4.25 / 3.37 / 2.92 / 1.86 | 4.51 / 3.40 / 2.83 / 1.77 | 4.27 / 3.28 / 2.88 / 1.79 | |

- **Edge view.** No regression: A4.7 and A4.8 are, if anything, faster than A4.6. In the A4.7 data the difference was spread evenly across every phase (batch build, shadow collect, record), and material resolve was 0 ms in both builds. That points to run order, not code.
- **Cache size.** The "+32 B cache" is exact and fixed. `RenderMaterialCache::SharedEntry` grew from 40 to 72 B (`stale`, `dependents`, `compacted`), and the benchmark scenes hold one shared entry. So `cacheBytes` is +32 B in every scene, whether the registry holds 102 entries or 18,679. `dependents` and `m_visited` capacity are 0 in steady state.

**Steady state.** Interleaved A4.7 vs A4.8 runs over the skinned, transparent, material-heavy and shared-material scenes: see §6.1. A4.8 adds no per-frame material work. Its runtime changes are the program folder passed at load, the pipeline-creation log line, and a once-per-material check on skinned draws that have a graph program.

### 6.1 Steady-state comparison

Interleaved A4.7 (worktree `6450396`) / A4.8 / A4.8 / A4.7, one editor session each; means of the two runs' medians and p95 (ms).

| Scene / view | CPU median A4.7 | CPU median A4.8 | CPU p95 A4.7 | CPU p95 A4.8 | GPU median A4.7 | GPU median A4.8 |
|---|---|---|---|---|---|---|
| Bench_Animated 0 | 0.76 | 0.76 | 1.00 | 1.01 | 0.55 | 0.55 |
| Bench_MaterialAssets_5000 all | 0.67 | 0.70 | 1.61 | 1.62 | 0.57 | 0.53 |
| Bench_MaterialAssets_5000 half | 0.60 | 0.62 | 1.58 | 1.60 | 0.43 | 0.40 |
| Bench_MaterialAssets_5000 none | 0.23 | 0.22 | 0.56 | 0.49 | 0.06 | 0.06 |
| Bench_MaterialAssets_5000 tenth | 0.55 | 0.56 | 1.57 | 1.54 | 0.48 | 0.44 |
| Bench_Materials_5000 0 | 0.59 | 0.61 | 0.71 | 0.71 | 0.27 | 0.27 |
| Bench_ShadowLights_10000 overview | 1.68 | 1.74 | 4.22 | 4.94 | 0.87 | 0.83 |
| Bench_ShadowLights_10000 street | 1.64 | 1.70 | 3.72 | 4.59 | 0.71 | 0.71 |
| Bench_SharedMaterials_25000 all | 2.08 | 2.10 | 2.50 | 2.44 | 1.74 | 1.58 |
| Bench_SharedMaterials_25000 half | 1.63 | 1.66 | 1.96 | 1.94 | 1.19 | 1.08 |
| Bench_SharedMaterials_25000 none | 0.88 | 0.81 | 1.10 | 1.06 | 0.27 | 0.25 |
| Bench_SharedMaterials_25000 tenth | 1.39 | 1.38 | 1.75 | 1.66 | 1.32 | 1.22 |
| Bench_Static 0 | 0.41 | 0.40 | 0.69 | 0.48 | 0.20 | 0.19 |
| Bench_Static 1 | 0.40 | 0.40 | 0.59 | 0.59 | 0.19 | 0.19 |
| Bench_Transparent edge | 0.37 | 0.37 | 0.46 | 0.49 | 0.16 | 0.16 |
| Bench_Transparent inside | 0.42 | 0.42 | 0.60 | 0.69 | 0.21 | 0.21 |

CPU median total over 16 views: A4.7 14.30 ms, A4.8 14.44 ms (+1.0%). Play (Bench_Animated) CPU 0.22–0.25 ms in both. The largest difference is Bench_ShadowLights_10000 (+3% median, p95 4.2 → 4.9 ms overview) from two rounds only. It has no graph materials or skinned meshes, so no A4.8 code runs in its frames; treat it as noise to confirm in the next baseline run, not as a measured regression.

## 7. Visual and runtime validation

All runs are on the A4.8 build. VVL means Khronos validation layers at error and warning level. Verify is `HEPHAESTUS_RENDER_SCENE_VERIFY`. Exit codes are real process exit codes.

| Check | Result |
|---|---|
| Release editor graph validation (45 programs; 4,064 compatibility evaluations: 4,060 compatible, 1 optional disabled, 3 fallback), VVL | Pixel-identical to A4.7 (max 0); exit 0; VVL 0; verify 0 |
| Debug editor graph validation, VVL | Pixel-identical to A4.7; exit 0; VVL 0; verify 0 |
| Runtime parameter edits: 6 (VVL), 20 × 2 sessions, 4 (Debug, VVL) | 0 compiles after the one-time stale recompile; change-frame CPU max median 20.2–20.5 ms; exit 0; VVL 0 |
| Static switch edits, 4 (VVL) | Compile once per new combination; exit 0; VVL 0 |
| Shared graph, 2,000 materials, VVL | Pixel-identical to A4.7; 1 compile; exit 0; VVL 0 |
| Release parity: 21 scenes, cache off/on, 24-step camera sweep, Play (3 scenes) | All off/on captures identical; exit 0; VVL 0; verify 0 |
| Cross-check A4.7 → A4.8 (101 captures) | 92 identical; the 9 Play captures differ, as A4.6 → A4.7 did (Play captures vary per session) |
| Editor edits (asset reload, masked cutoff, create/assign, trash, entity material), Release | Identical off/on; 3/3 identical to A4.7 |
| Lifecycle (scene switching, repeated Play), 2 sessions | exit 0 both; verify 0 |
| Debug editor: 5 scenes, Play, edits, VVL | All captures identical off/on through `edit-create-assign`; then the known Debug `asset.trash` automation timeout (also in A4.6/A4.7), editor killed by the script (exit −1) |
| Undo (Release) | The known failure only: undo after duplicate leaves the copy (A4.5, A4.6, A4.7 alike); the script then crashed on its own empty list and killed the editor |
| Particles, Probe GI, ray tracing vs A4.7 (VVL) | RT 6/6 identical; GI within 1 level; particles differ by 0.004–0.007% of pixels (simulation timing); exit 0; VVL 0; verify 0 |
| Development and Release packages, `pkgproj-s4`, 11 scenes × cache off/on, VVL, verify | 44/44 runs exit 0; VVL 0; verify 0; players byte-identical to the fresh Debug/Release builds |
| Development and Release packages, graph project (A45GraphOps), VVL, verify | 4/4 exit 0; VVL 0; verify 0; 0 standard-surface fallbacks; 0 cooked-data errors; the 2 known compatibility fallbacks (Transform, Triplanar); 30 pipeline sets on frame 1 |

**Covered:** legacy materials and graphs, parameters, sharing, invalidation, cooking, previews (graph validation renders through the Material Editor path), hot reload, overrides, instancing, transparency and alpha test, animated characters, shadows, particles, Probe GI, ray tracing, scene switching, repeated Play, clean shutdown.

**Shutdown.**
- Every editor session closed normally exited 0: 13 of 13 in the validation batteries, plus every benchmark session.
- The only non-zero exits were the two sessions the scripts killed after the known automation failures above.
- The intermittent hang A4.7 saw (one parity session not exiting within 60 s) did not recur in A4.8's parity, Debug or lifecycle sessions.
- It is not explained. It stays open as an intermittent issue without a reproduction.

## 8. Test results

| Build | Result |
|---|---|
| Release build | exit 0, no warnings in changed code |
| Release `ctest` | 91/91 passed (adds `MaterialCook`) |
| Debug build | exit 0 |
| Debug `ctest` | 91/91 passed |
| `MaterialCookTests` | 9 scenarios (section 3) |
| `PackageLayoutTests` | Extended: `shaders/source` not packaged; unused `.hemshader` not packaged; "Cooking materials" stage runs; cook counts |

**Coverage against the brief's §11 list:**
- **Covered in `MaterialCookTests`:** determinism, incremental, dedup, permutation selection (raster plus ray-traced, static vs runtime), invalidation, compiler/format version (include change, version check), dependency changes, dynamic parameters, missing data, unsupported requirements (unregenerable graph), and corrupt, outdated and incomplete data.
- **Covered in `PackageLayoutTests`:** package selection.
- **Covered by the existing `CompiledMaterialShader` and compatibility tests plus the packaged runs:** runtime loading.
- **Not covered by an automated test:** custom shader overrides. They are editor-only and never packaged.

## 9. Cross-vendor and production gates

| Gate | State |
|---|---|
| NVIDIA RTX 4090 | Passed (this report) |
| AMD | **Not run.** Outstanding A4 release gate |
| Intel | **Not run.** Outstanding A4 release gate |
| Cold driver shader cache | Not measured in A4.8 (driver settings left unchanged); A4.7's editor figure stands |
| Release packages contain no compiler | Verified |
| Device pipeline caches not packaged | Verified (user data only) |

## 10. Recommendations for A5

1. **Pipeline preparation at load (separate milestone).** At package time, record each scene's (program, render state) set. At scene load, create those pipelines before the first frame, on a worker with the pipeline cache. The measured cost here is small with a warm driver (24 ms for 30 programs) but was 465 ms per program cold in A4.7.
2. **Cross-vendor run.** Run the A4.8 battery (scripts in the A4.x reports) on AMD and Intel before A4 is called released.
3. **Incremental packaging.** Replace the byte comparison in `CopyOne` with size plus timestamp, or a hash cache. Incremental packaging is currently slower than clean for large projects.
4. **Skinned graph programs.** If characters need graph looks, add a skinned permutation (the vertex stage differs and the fragment graph is shared). Until then the logged fallback stays.
5. **Mesh attributes.** Record attribute presence when cooking meshes, so mesh compatibility becomes verified.
6. **A5 inherits:**
   - the cook target enum and key structure: a new renderer adds a target, a compiler and a program folder;
   - compatibility profiles: a new renderer starts Unverified;
   - authored `.hematerial` graphs, which stay in every package.

**Out of scope, not started:** A5, Standard Performance, Spectra, Canvas, runtime renderer switching, shader language migration, a pipeline cache rewrite.
