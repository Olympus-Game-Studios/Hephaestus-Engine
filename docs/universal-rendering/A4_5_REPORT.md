# A4.5 report: Universal Material Graphs

Recorded 2026-12-22 on the working tree: uncommitted, on top of `f3c659b` (A4.4, approved). Design: [UNIVERSAL_MATERIAL_GRAPH_ARCHITECTURE.md](UNIVERSAL_MATERIAL_GRAPH_ARCHITECTURE.md). Earlier reports: [A4_1_2_REPORT.md](A4_1_2_REPORT.md), [A4_3_REPORT.md](A4_3_REPORT.md), [A4_4_REPORT.md](A4_4_REPORT.md).

Hardware: RTX 4090 (driver 621.47), i9-13900KF, Windows 11. Driver and clock settings were not changed. No AMD or Intel GPU was available, so the cross-vendor release gate is still open.

| Label | What it is |
|---|---|
| a44 | A4.4 as approved (`build/rendering-baseline/a44-editor`, the `f3c659b` Release build) |
| a45 | This working tree (`build/windows-release/Release`) |

Data: `build/rendering-baseline/a45/`. Graph validation project: `build/rendering-baseline/a45val` (editor) and `pkgproj-a45` (packages).

**What changed.**
- **New:** `engine/UI/MaterialEditor/MaterialGraphIR.{h,cpp}` (`LowerMaterialGraph`, `NodePortability`, `DescribeMaterialGraphIR`).
- **Rewritten:** `MaterialShaderGenerator.cpp`, now the Standard graph compiler over the IR. Its API is kept and `GenerateMaterialShader(const MaterialGraphIR&)` was added.
- **`MaterialShaderCompiler`:** gained `CompileMaterialShader(generated, dir)`.
- **Material Editor preview:** keeps its program and rebinds textures on texture-only changes.
- **`EngineFrameRenderer::SetMaterialShaderOverride`:** the same program with other textures keeps its pipelines.
- **Tests:** `MaterialGraphIRTests` and `MaterialShaderGeneratorLegacy.cpp` (test-only) are new.
- **Comments:** one in `UniversalMaterial.cpp`.

No runtime code path used by packaged games changed. The game loads `.hemshader` files exactly as before.

## 1. Compatibility matrix

Full table and rules: architecture document, section 2. Summary of the 49 core node types, 11 outputs and plugin nodes:

| Class | Nodes and outputs |
|---|---|
| Portable (33 node types, 8 outputs) | Constants; Float, Color, Vector2, Bool, Texture and Static Switch parameters; Texture Object; Add, Subtract, Multiply, Divide, Clamp, Saturate, Power, Abs, Min, Max, One Minus, Dot, Cross, Normalize, Length, Lerp, Component Mask, Append, Break, If, Step, Smooth Step, Compare, Overlay, Screen, Height Blend, Normal Unpack, Tiling Offset; outputs Metallic, Roughness, Roughness Map, Emissive, AO Map, Specular, Opacity, Opacity Mask Clip |
| Portable with requirements (10 node types, 2 outputs) | Every texture sample (texture footprint, mesh UV0 unless a UV is connected), World Aligned and Triplanar (world position, geometric normal), TexCoord (mesh UV0); outputs Base Color (vertex colour) and Normal Map (tangent frame: Standard derives it from screen derivatives) |
| Renderer-specific | Plugin nodes (Standard GLSL), with requirements from the builtins they use (`{screenPos}` raster only) |
| Unsupported | Transform (passes its input through), Refraction output (not emitted), Unknown (plugin not loaded). They warn or fail; they are no longer ignored silently |

Not portable despite producing valid GLSL:
- **Normal Map:** `dFdx`/`dFdy` tangent frame.
- **Every texture sample:** implicit derivative LOD.
- **`{screenPos}`:** `gl_FragCoord`.
- **Triplanar:** it is one planar projection, and its position and normal inputs are ignored.

## 2. Universal graph architecture

Material Graph (authored, unchanged format) → `LowerMaterialGraph` → `MaterialGraphIR` (validated) → Standard graph compiler → GLSL → glslang → `CompiledMaterialShader` (unchanged format) → GPU.
- The authored graph is the universal representation, with a written semantic contract (architecture section 3).
- Authored, validated, compiled and GPU data have separate owners (section 4).
- The IR holds no Vulkan handle, pipeline, descriptor, GPU layout or program id.
- The IR lives in `HephaestusEditorCore` beside the graph, because graphs compile in the editor. It has no Qt or renderer dependency.

## 3. IR design

One typed value per operation, in dependency order, plus tables (architecture section 5):
- 38 operations, with explicit `Convert` values.
- Parameters keyed by node id.
- Texture references with colour space.
- Plugin extensions with their full definition.
- `GraphRequirement` bits and a portability class.
- Errors (cannot compile) and warnings (authored data no compiler honours).

Lowering follows the output pins in pin order and operands in declared order. The IR is a function of topology and values only: the determinism test builds the same graph with reversed creation order (different ids) and gets byte-identical IR and GLSL.

Optimizations:

| Pass | Decision | Evidence |
|---|---|---|
| Dead-node elimination | Inherent | Unconnected nodes are never lowered (test: an unconnected Abs is absent; editing it does not change the program) |
| Unused-output elimination | Inherent | Unconnected outputs emit nothing |
| Constant folding | Not implemented | glslang folds literal expressions (`0.5 * 2.0` → `OpConstant 1`). Through temporaries the unoptimized SPIR-V keeps a few operations: 60 against 51 instruction lines in the experiment (`scratchpad/a45/fold_{a,b}.dis`), which the driver's compiler removes. No measurable GPU benefit; it would tie programs more tightly to parameter values |
| CSE | Not implemented | Lowering already shares a node's value between its uses. Identical subgraphs from different nodes did not occur in the 24 project graphs; drivers merge identical fetches |

## 4. Standard compiler integration

`GenerateMaterialShader(ir)` emits the same constructs as before:
- `surface.*` assignments in Standard's order;
- coverage from the Base Color texture alpha;
- `graphTextureSlots` indexing;
- `perturbNormal`, `getWorldAlignedUV`;
- plugin GLSL expansion;
- parameters baked as literals.

`GenerateMaterialShader(graph)`, `CompileMaterialGraph`, `BuildMaterialGraphSource` and every caller are unchanged: serializer save, editor compile and preview, automation, tests. `CompileStandardMaterial`, the registry and the program input seam are unchanged.

**Old against new before removal.** The pre-A4.5 generator is kept only in the test target. `MaterialGraphIRTests` compares its output with the IR compiler's after substituting temporaries and resolving texture slots, so emission order does not matter:

| Corpus | Graphs | Compiled by both | Rejected by both | Differences |
|---|---|---|---|---|
| Every node type and output pin, unfed and fed by textures | 114 | | | |
| Random graphs (1–12 nodes, every node type, a plugin node, back links) | 5,000 | | | |
| Graph assets in the repository and benchmark projects | 24 | | | |
| Tiled and 16-texture layered graphs | 2 | | | |
| **Total** | **5,140** | **4,453** | **687** | **0** |

Visually, the 51 compiled graph validation materials render pixel-identical with legacy and IR programs (section 9).

## 5. Custom shader and extension handling

| Kind | Handling |
|---|---|
| Portable operations | IR ops |
| Renderer-specific operations | None in the core set; would be IR ops classified renderer-specific |
| Renderer-specific shader extensions (plugin nodes) | `GraphExtension` keeps the plugin owner, type, functions and every GLSL template; requirements come from the builtins used (test: `{time}` and `{screenPos}` become Time and ScreenPosition; owner and functions survive) |
| Arbitrary custom GLSL | Never translated; kept verbatim in the extension and in the document |

- A missing plugin is an error, and the save keeps the last program (unchanged).
- Ignored inputs warn: Transform, Refraction, and Triplanar's position and normal inputs.
- The extension point for future compilers is a function from `MaterialGraphIR` to their program.
- Diagnostics UI and fallback are A4.6.

## 6. Compilation and invalidation lifecycle

| Edit | Before A4.5 | A4.5 |
|---|---|---|
| Unchanged graph | No work | No work (no per-frame graph code exists) |
| Node moved or unconnected node edited | Preview: generate + hash, no compile | Same (lower + GLSL + hash) |
| Texture changed | Preview: generate + hash, **kept the old texture** (source hash unchanged) | Preview: no compile, same pipelines, texture slots rebuilt |
| Parameter changed | Recompile | Recompile: Standard bakes parameters, and a parameter block is out of scope |
| Topology changed | Recompile | Recompile |
| Save | Compile both variants | Same |
| Asset program reload | Epoch invalidation with the asset's `Reloaded` | Same; per-material invalidation needs A4.7 dependency tracking |

**MaterialId, revisions, `UniversalMaterial`, registry.**
- Programs stay keyed by `MaterialId`. A program changes only with its asset file version, which bumps the asset's revision and invalidates the cache.
- `UniversalMaterial` keeps `MaterialGraph` and `standard.materialGraph`.
- Registry bytes are identical to A4.4 on every benchmark view (section 7).

## 7. Performance benchmarks

**Graph compilation (Release, `MaterialGraphIRTests`, per call).**

| Graph | Nodes | IR values | Lower | Standard GLSL | Legacy generator | Lower + GLSL + hash | glslang (raster + RT) | SPIR-V |
|---|---|---|---|---|---|---|---|---|
| Simple (tiled texture, parameter) | 7 | 9 | 1.04 µs | 1.26 µs | 1.75 µs | 3.2 µs | 10.6 ms | 63 + 68 KB |
| Random (largest compiling of 400) | 8 | 37 | 3.13 µs | 4.53 µs | 4.85 µs | 9.5 µs | 11.5 ms | 69 + 74 KB |
| Layered (14 tiled layers, normal, metal) | 85 | 201 | 33.8 µs | 27.6 µs | 46.9 µs | 66.4 µs | 13.1 ms | 76 + 82 KB |

- Lowering plus GLSL costs 1.3–1.6× the old generator (2.3 against 1.75 µs, 7.7 against 4.9 µs, 61 against 47 µs), which adds validation and classification.
- Both are at least 150× cheaper than glslang, which dominates every compile.
- Validation is part of lowering.
- Shader compile time and SPIR-V size are unchanged in kind: the same GLSL constructs.

**Permutations.** Two SPIR-V variants per graph (raster, ray-traced shadows), and one pipeline set per program, created on first draw (unchanged). The validation scene has 51 programs and so 51 pipeline sets. Identical graphs in different materials do not share pipelines (A4.7 recommendation).

**Reload and rebuild frames (frame-accurate).** `renderer.profile` windows of 240 frames recorded while the 51 programs of the graph validation scene were replaced (`a45_graphval.py`). Worst frame of each window:

| Event | a44 CPU frame / material resolve | a45 CPU frame / material resolve | Record misses |
|---|---|---|---|
| Programs rewritten with identical content | 190 / 160 ms | 134 / 100 ms | 54 |
| IR programs → legacy programs | 122 / 91 ms | 4,180 ms / 95 ms | 54 |
| Legacy → IR programs | 149 / 114 ms | 207 / 160 ms | 54 |

- The resolve cost is `loadMaterialShaderProgram`: a file read plus one `vkDeviceWaitIdle` and pipeline destruction per reloaded program, inside the asset reload. The 54-record rebuild itself is microseconds.
- The 4.2 s frame is the driver compiling 51 never-seen SPIR-V modules at first draw. In the a44 session the same modules were already in the driver cache from the a45 session, so its frame was short.
- Both costs are pre-existing and the same in both builds: A4.7 (deferred destruction, asynchronous or prewarmed pipelines).
- Medians are unaffected: material resolve 0.004 ms, 0 misses on unchanged frames in both builds.

**Benchmark scenes (interleaved, 2 rounds per build, 23 scenes, 65 views including Play).** Sums of per-view medians:

| Metric | a44 | a45 |
|---|---|---|
| CPU frame | 71.18 ms | 71.47 ms |
| CPU prepare | 54.66 ms | 55.02 ms |
| Render scene sync | 82.14 ms | 82.04 ms |
| Material resolve | 0.18 ms | 0.19 ms |
| Max registry uploads / record misses on any view | 0 / 0 | 0 / 0 |

- The differences are session noise: within ±0.5% overall, mixed in sign per view. A4.5 changed no runtime code on these paths.
- GPU sums (54.1 vs 51.7 ms) are not compared: GPU clocks follow frame rate (A4.4 report).
- Registry bytes are identical on every view.
- Peak VMA is identical except a ±7 MB (one block) swap between rounds on two 25,000-object scenes, which round 2 reproduces exactly.

**Memory.**
- The IR is transient during a compile (about 30 KB for the 201-value layered graph).
- The preview keeps one copy of its program (about 130–160 KB of SPIR-V).
- No runtime CPU or GPU memory changed.

## 8. Automated test results

| Check | Release | Debug |
|---|---|---|
| Full build | exit 0, no warnings in changed files | exit 0 |
| ctest | 89/89 (88 + `MaterialGraphIR`) | 89/89 |
| `MaterialGraphIRTests` | passed: validation (missing output, cycle, texture→number, sampler needs object, unknown node named, 16-texture limit only in Standard), determinism and identity, dead nodes, parameters (stable node id, name, kind, value; static switch recorded and resolved), classification of every node type, requirements, warnings, plugin extension preservation, invalidation (move: same program; texture: same program, new texture list; parameter and topology: new program), legacy comparison 5,140 graphs / 0 differences | passed (in ctest) |

Existing material tests pass unchanged: `MaterialCompatibilityRoundtrip`, which compiles a graph and writes a `.hemshader`; `MaterialNodeSupport`; `AssetIntake`; `StandardMaterialCompiler`; `UniversalMaterial`; and `RenderMaterialRegistry`.

## 9. Visual and runtime validation

**Graph validation scene** (`a45val/assets/scenes/A45GraphOps.hpscene`):
- 54 spheres, one per validation material written by `MaterialGraphIRTests --write-validation`.
- One material per core node type, its inputs fed by textures, constants and parameters, and its output wired to the surface.
- Composite cases: 16-texture layered, Masked, Opaque with clip, Blended, Additive, Emissive.
- 51 materials compile to their own program; the 3 constant-only graphs draw with the standard shader, as before.

| Comparison | Result |
|---|---|
| a45 editor, IR programs vs legacy programs (hot-swapped) | identical (max 0) |
| a45 editor, IR programs before vs after a round trip through legacy | identical |
| a44 editor, IR programs vs legacy programs | identical |
| a44 editor vs a45 editor, IR programs | identical |
| Editor exit codes (a45, a44) | 0, 0 |

**Packages.**

| Package | Runs | Result |
|---|---|---|
| Graph validation (`pkgproj-a45`, 51 `.hemshader` shipped), Development and Release, cache off and on, VVL + render scene verify | 4 | all exit 0, 0 VVL lines, 0 verify mismatches, 0 graph fallbacks |
| Benchmark project (`pkgproj-s4`, 11 scenes), Development and Release, cache off and on, VVL + verify | 44 | all exit 0, 0 VVL lines, 0 verify mismatches, 0 fatal |

Both packaged players are byte-identical to the built `HephaestusGame.exe` (Debug and Release).

**Material Editor preview** (`S1Preview`, a TexCoord graph compiled through the new path, VVL): opens and renders, editor exit 0, 0 VVL lines.

**Regression suite (the A4.4 suite, run on the A4.5 build):**

| Check | Result |
|---|---|
| **Release, cache off vs on.** 21 scenes, every waypoint plus orthographic, 24-step sweep, stepped Play of Animated, Mixed_5000, Mixed_25000 | All identical; 0 validation messages, 0 verify mismatches, 0 fatal; editor exit 0 |
| Release edit sequence (shared asset edit, hot reload, masked cutoff, create and assign, trash, entity material edits) | All identical off and on; every edit changed the image; editor exit 0 |
| **A4.4 vs A4.5** | **92/92 editor views and sweep steps, and 3/3 edit captures, pixel-identical** |
| Stepped Play captures vs A4.4 | The 9 captures differ by the amounts two sessions of one build differ (Animated 13–18% of pixels, Mixed 1.2–2.4%), as in every earlier report: Play advances in real time before stepping |
| **Lifecycle, Release and Debug** (5 scene cycles, 10 Play cycles) | Identical to A4.4: 9 identities after the first load, 11 in Play; 0 misses and 0 uploads in steady state; registry ids stop at 5,010; Vis_5000 entries 102 → 110 (the bounded retention documented in I1) |
| **Debug editor** (Static, ShadowTowers, Transparent, MultiMaterialRuntimeTest, Lighting, stepped Play of Animated, edits) | 21/21 captures identical off and on, 0 validation messages, 0 verify mismatches. As in I1, A4.3 and A4.4, `asset.trash` exceeded the automation timeout in Debug and ended the edit sequence |
| **Undo and redo** (real shortcuts), Materials_2000 and SharedMaterials_25000, Release and Debug | Material edits, assignment and deletion undo and redo correctly; identities return to the scene's. Undo after Ctrl+D leaves the copy (the existing editor issue seen in I1–A4.4). The Debug run timed out reopening the 25,000-entity scene, as before |
| **Picking and outlines** (Static, Materials_2000, SharedMaterials_25000) | 12/12 outline captures identical off and on; mouse picks select the same objects off and on; editor exit 0 |
| **Particles** (alpha-blended, masked and additive emitters, stepped Play) | Differ from A4.4 by 0.04–0.09% of pixels, the same as two A4.4 sessions differ from each other (emission starts in real time) |
| **Probe GI settling** (Static_GI, Lighting_GI at 2, 4 and 8 s) | Within 2 of 255 of A4.4 (session noise; mean under 0.03) |
| **Ray tracing** (Static_RT, Lighting_RT at 2, 4 and 8 s) | **Identical** to A4.4 |
| Editor exits | Every Release editor exited on its own with code 0. Two Debug editors were stopped by the script: the first after the known `asset.trash` timeout, the second because the crash-recovery dialog left by the first blocked closing (the harness issue documented in A4.3). A Debug editor launched and closed directly exited in 1 s with code 0 |

## 10. Remaining limitations

- **Parameters are baked.** Changing a graph parameter recompiles (~11–13 ms). Runtime and instance overrides need a per-material parameter block (layout and interface version change).
- **Per-material invalidation.** An asset program reload still rebuilds every cache (epoch): A4.7.
- **Reload stalls.** A program reload stalls 90–160 ms (per-program `vkDeviceWaitIdle`). A cold pipeline compile stalls the first draw (4.2 s for 51 new programs). Both pre-existing: A4.7.
- **No pipeline sharing.** Identical programs in different materials do not share pipelines.
- **Evaluator divergences** (documented, unchanged): the CPU evaluator, which draws graphs without a program, differs from the contract for division by zero, a Clamp max connected to exactly 0, and a Power exponent connected to exactly 0.
- **Incomplete nodes.** Transform and Refraction are unimplemented, and Triplanar is a single projection. They now warn in the IR, but the editor does not show warnings yet (A4.6).
- **Raster-only dependencies.** Normal maps and texture LOD depend on screen derivatives. A path tracer needs tangents or ray differentials (requirements recorded).
- **Preview texture rebind not UI-tested.** The rebind path was checked by unit tests (same program, new texture list) and code review only. Driving a texture change in the Material Editor through UI automation was not done.
- **Legacy oracle still present.** The legacy generator copy remains in the test target; delete it after review.
- **No cross-vendor run.** AMD and Intel validation is still a release gate.

## 11. Recommendations for A4.6

1. **Read `MaterialGraphIR`:** portability, requirements and extensions, compared with each renderer's capability set. Surface `ir.warnings` and capability gaps in the Material Editor's validation panel (they are collected today but not shown).
2. **Define fallbacks per requirement:**
   - tangent frame: mesh tangents, or the flat normal;
   - texture footprint: explicit LOD or ray cones;
   - screen position: unavailable outside raster, so the extension needs a portable branch or the material falls back to its flat values.
3. **Reconcile the evaluator with the contract** for the three divergent operations, deciding which side changes and how existing assets migrate.
4. **Keep the IR as the only input of new graph compilers.** A Spectra compiler should consume the same values and refuse or fall back on renderer-specific extensions, never parse GLSL.
5. **Then, in A4.7:** per-material reload invalidation, deferred pipeline destruction instead of `vkDeviceWaitIdle` per program, asynchronous or prewarmed pipelines, and pipeline sharing by program content. Before instances: a parameter block so parameter edits stop recompiling.
