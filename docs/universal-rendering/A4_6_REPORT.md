# A4.6 report: Material Compatibility and Extensions

Recorded 2026-12-23 on top of `e4edeb4` (A4.5, approved). Design: [MATERIAL_COMPATIBILITY_ARCHITECTURE.md](MATERIAL_COMPATIBILITY_ARCHITECTURE.md). Earlier reports: [A4_4_REPORT.md](A4_4_REPORT.md), [A4_5_REPORT.md](A4_5_REPORT.md).

Hardware: RTX 4090, i9-13900KF, Windows 11. Driver and clock settings were not changed. No AMD or Intel GPU was available, so the cross-vendor release gate is still open.

| Label | What it is |
|---|---|
| a45 | A4.5 as approved (`build/rendering-baseline/a45-editor`, the `e4edeb4` Release build) |
| a46 | This change (`build/windows-release/Release`) |

Data: `build/rendering-baseline/a46/`. Graph validation project: `build/rendering-baseline/a45val` (editor) and `pkgproj-a45` (packages).

**What changed.**
- **New library:** `HephaestusMaterialCore` (`engine/Material`). It now holds the `.hematerial` reader, `UniversalMaterial`, the graph model, node definitions, IR and CPU evaluator, the `.hemshader` format and compatibility. It has no Qt, no Vulkan and no glslang. The runtime, the editor and `HephaestusBuildCore` link it. The graph files moved from `engine/UI/MaterialEditor` with `git mv`, and the `MaterialEditor` namespace is unchanged.
- **New:** `engine/Material/MaterialCompatibility.{h,cpp}`:
  - the capability contract, extension registry and evaluator;
  - `DiagnosticMaterial()`, `ApplyMaterialGraphRequirements` and `LoweredMaterialGraph`;
  - `MaterialRequirements::unsupported` and `UniversalMaterial::fallback`.
- **IR:** errors and warnings are `GraphDiagnostic{node, message, suggestion}`, `nodes` lists the nodes reached, and requirements are attributed per node.
- **Consumers:**
  - `MaterialAssetLibrary` (cached results, log);
  - `EngineFrameRenderer` (device profile, diagnostic fallback);
  - the Material Editor (validation and portability status);
  - `ProjectValidator` (`MATERIAL_*` problems, strict policy);
  - the MCP tool `material.compatibility`.
- **Tests:** `RendererCompatibilityTests` is new. `ProjectValidationTests` and `AutomationMaterialTests` gained material cases. `MaterialGraphIRTests` uses the recorded fixtures. **Removed:** `engine/Tests/MaterialShaderGeneratorLegacy.cpp`.

## 1. Capability contract

`kRendererCapabilityContractVersion = 1`. A `RendererProfile` declares:
- its id and name, contract version and an implemented flag;
- 24 `RendererCapability` bits;
- `graphOps` (one bit per `GraphOp`) and the extensions it interprets with version ranges;
- required and device-dependent `DeviceCapability` bits;
- the graph texture limit, and whether graphs draw through compiled programs.

The capability list covers everything the brief names: PBR, texture sampling, normal maps, emissive, alpha mask, blending (alpha and additive), vertex colours, mesh UVs, tangent frame, screen-space inputs, scene depth/colour, derivatives, renderer-specific shader extensions (custom GLSL), graph operations and custom shader programs. Further bits cover world-aligned UVs, texture footprint, world position, geometric normal, view vector, time, object position, environment reflection and the reserved refraction.

**Four sources of limits, each named as the cause:**
- the renderer (profile);
- hardware (`DeviceProfile`, `deviceDependent`);
- mesh vertex data (`MeshAttribute` per request, plus what the material reads);
- project configuration (`MaterialCompatibilityPolicy{strict, disabledCapabilities}` from `.heproject`).

**Profiles.** Standard is the only implemented profile. Standard Performance, Spectra Reference, Spectra Real-Time and Canvas are listed with no capabilities and are always Unverified. Third-party renderers supply their own profile. Tests use synthetic profiles: Standard minus capabilities, device-bound capabilities, unimplemented profiles with capabilities, and a future contract version.

## 2. Compatibility architecture

`EvaluateMaterialCompatibility` is pure and deterministic. It takes:
- the `UniversalMaterial` and the graph IR;
- the renderer, and optionally the device and the mesh attributes;
- the project policy, and whether a program is needed and available.

It checks the contract, then computes the available capabilities (renderer minus project minus device). It then evaluates, in order: device requirements, surface features (required or optional), extensions, the graph (per node) and the mesh.

Result levels: Compatible, RendererSpecific, OptionalDisabled, Fallback, Unsupported, Invalid, Unverified. Each issue names:
- its subject: Material, Property, GraphNode, Extension, Shader, Mesh, Device or Project;
- the exact property key, node type with node id, extension id or device feature;
- what is drawn instead, and a suggestion.

`portable` (the material alone) is reported separately from `level` (this renderer). `predicted` keeps the finding against an unimplemented profile without claiming it. Graph materials are now classified from the IR:
- a graph of core nodes is portable;
- custom or unknown nodes make it renderer-specific (`standard.glsl`);
- IR warnings or errors make it unsupported as authored (`graph.<node>`, `graph.invalid`).

This replaces the blanket `standard.materialGraph` mark. The full rule tables are in the design document, sections 2–3.

## 3. Extension architecture

`MaterialExtensionDescriptor` holds:
- a namespaced unique id and a supported version range;
- required renderer capabilities and material features;
- required and optional device features;
- a fallback policy (`Ignore` or `Reject`) and a description.

`RegisterMaterialExtension` and `FindMaterialExtension` are thread-safe, with stable pointers. Built-in descriptors: `standard.environmentReflection` v1 and `hephaestus.refraction` (reserved).

How extensions are classified:
- Unknown, version-mismatched or uninterpretable optional extensions are OptionalDisabled.
- Required ones (or `Reject`) are Unsupported, unless the author's fallback applies.
- A required extension in the renderer's own namespace is RendererSpecific.

Unknown extension data, unknown versions, malformed entries and unknown keys survive load, edit and save. This is tested through the Material Editor's serializer and through the shared writer. Custom GLSL stays supported by Standard, is never translated, and is never portable.

## 4. Standard capability matrix

| Capability | Standard | Notes |
|---|---|---|
| Physically based surface, texture sampling, normal mapping, emission | Yes | Normal mapping uses a derivative tangent frame |
| Alpha mask, alpha blend, additive | Yes | |
| Vertex colour, mesh UV0, world-aligned UV, tangent frame | Yes | Meshes carry no tangents; the frame comes from derivatives |
| Texture footprint, derivatives, screen-space position | Yes | Raster |
| World position, geometric normal, view vector, time, object position | Yes | |
| Material graphs | Yes | All 38 `GraphOp`s including Extension; at most 16 textures per graph; compiled programs (`.hemshader`) |
| Custom GLSL (plugin nodes) | Yes | Renderer-specific |
| Environment reflection (`standard.environmentReflection` v1) | Yes | |
| Scene depth/colour | **No** | No node reads it today |
| Refraction (`hephaestus.refraction`, Refraction output) | **No** | Reported, never silently dropped |
| Device requirements | Sampler anisotropy, dynamic indexing of sampled image arrays | `VulkanDevice` refuses devices without them |
| Device-dependent material capabilities | None | Ray queries are recorded in the device profile; Standard's RT features fall back inside the renderer and change no material meaning |

Standard's own results on real content:
- **The 54 graph validation materials plus the project's flat materials (MCP, editor):** 59 compatible, 1 optional feature disabled (a test material with an optional unknown extension) and 3 fallbacks:
  - `Node_Transform`: Transform passes its input through;
  - `Node_TriplanarTexture`: its World Position and Normal inputs are ignored;
  - `S1Preview`: no compiled program. This is a pre-existing state, until now drawn with surface values silently.
- **No project material is Unsupported or Invalid.**

## 5. Diagnostics and fallback behaviour

| Workflow | Result in validation |
|---|---|
| Material Editor | `Node_Transform` (opened through the UI) shows "Transform is not implemented: its input passes through unchanged ..." with its suggestion, and the status reads "Compiled to its own shader · not portable". The old ad-hoc Transform warning is gone, so there is no duplicate |
| Project validation, build, packaging | One `MATERIAL_*` problem per affected material: an error when blocking, a warning otherwise. Strict policy from `.heproject` or the option override. Both packaging projects package with exit 0 (no material blocks without strict) |
| Runtime logs | Editor and packaged game: `[MaterialCompatibility] <path>: <level> on Standard` plus issue lines, once per asset version. The packaged graph project logs 2 (Transform, Triplanar) |
| MCP | `material.compatibility`: per material, results for Standard or `all` renderers (planned renderers Unverified), and `strict` |

Fallbacks:
- **Author `"compatibility": {"fallback": "surface" | "diagnostic"}`.** In the editor, a material with a required unknown extension and the diagnostic fallback drew magenta (`a46/texswap/fallback-diagnostic.png`). After the file was edited to make the extension optional, it hot-reloaded to its authored green and was reported as OptionalDisabled.
- **Standard's legacy substitutes are now reported Fallbacks with the substitute named:** surface values for invalid graphs or graphs without a program, and legacy pass-through for incomplete nodes.
- **Unsupported without a fallback blocks packaging.** Grey is never substituted, and the renderer is never switched.

## 6. IR ownership decisions

- **Moved to `HephaestusMaterialCore`:** the graph model, node definitions, IR, CPU evaluator, `UniversalMaterial`, the `.hematerial` reader and the `.hemshader` format. The first runtime consumer of the IR is compatibility. Packaging validation (BuildCore) needed the reader and the program path too, which is why `CompiledMaterialShader.cpp` moved with them.
- **Kept in the editor:** the Qt Material Editor, the serializer (node positions, editor state), the Standard GLSL generator and the glslang compiler. Packaged players gain no Qt or glslang dependency. Both package runs confirm that the players are byte-identical to the Debug and Release builds of `HephaestusGame.exe`.
- **Kept:** the `MaterialEditor` namespace, so existing code and plugins compile unchanged. Only include paths changed.
- **`ParseMaterialGraph`** was extracted from the editor serializer into `MaterialGraph.cpp`, so the runtime reads graphs with the same parser.
- **Legacy generator removed.** Its output was recorded first, as fingerprints of 5,170 graphs: per node, 5,000 random graphs from a portable SplitMix64 generator, tiled, layered and the 54 validation materials. Every fingerprint was checked equal to the IR compiler's output before deletion. `MaterialGraphIRTests` regenerates and compares all of them (4,538 compile, 0 mismatches). The semantic tests are unchanged.

## 7. Performance

Evaluation never runs per frame. It runs on asset load or reload, on target change (`SetCompatibilityTarget`), on editor compile, and in validation, packaging and MCP.

| Measurement | Result |
|---|---|
| Evaluation, flat material (20,000 runs) | 0.09–0.13 µs |
| Load overhead, 54 graph materials (`a45val`) | +37–42 µs per graph material (graph parse + IR + evaluation), 2.3 ms for the project, once per file version |
| Load overhead, flat materials | ~0 (no graph); the 3,000-file load in `UniversalMaterialTests` is unchanged in shape |
| Cache memory | ~146 KiB for 54 graph materials (IR plus results); a few hundred bytes for a flat material |
| Editor compile overhead | Lower + evaluate one graph: tens of µs, against 11–13 ms of glslang |
| CPU frame, prep, sync, uploads (65 views, 2 interleaved rounds each) | Sum of view medians a45 → a46: CPU 71.01 → 71.56 ms (+0.8%), GPU 52.53 → 52.27, prep 54.33 → 54.57, sync 81.68 → 80.96, resolve 0.19 → 0.20. Uploads 0 and record misses 0 in every steady view for both. Scene open sum 3,894 → 3,903 ms. Per-view differences go both ways and are within the run-to-run spread (largest: Outdoor_50000[edge] CPU 5.97 → 6.48, Vis_50000[half] 3.42 → 3.21) |
| Material registry bytes | Identical in every view |
| Peak VMA | Identical except the 25k Vis scenes, where the session-wide high-water mark of one 7–14 MB block appears in a different scene in each build. A4.6 makes no GPU allocations |
| Graph validation scene (54 graph programs) | CPU median 16.11 → 16.24 ms (vsync-bound editor), GPU 1.96 → 2.03 ms. Pixel-identical to a45 (max difference 0) |

The A4.4/A4.5 steady state is preserved: no uploads, no misses, unchanged registry.

## 8. Automated and runtime validation

**Automated.**

| Check | Result |
|---|---|
| Release build, all targets | Pass |
| Debug build, all targets | Pass |
| ctest Release | 90/90 |
| ctest Debug | 90/90 |
| `RendererCompatibilityTests` (new) | Pass. Covers: capability declarations, synthetic and planned profiles, contract version, requirement evaluation (required, optional, diagnostic fallback, project-disabled), hardware (required device, device-dependent), mesh inputs, extension versions/registration/Reject/devices, unknown extension preservation through the editor serializer, graph compatibility (ops, requirements per node, Transform, Refraction, invalid, missing program, no-graph renderer), custom GLSL (and the unknown plugin node), cache invalidation (reload, target change with a temporary profile), JSON and determinism |
| `ProjectValidationTests` | Pass. Unknown required extension → error; optional → warning; strict from option and from `.heproject` → error |
| `AutomationMaterialTests` | Pass. `material.compatibility` for one material, `all` renderers (Standard compatible, 4 unverified), the whole project, bad renderer id |
| `MaterialGraphIRTests` | Pass. 5,170 fixtures, 0 mismatches; diagnostics carry node ids |
| `UniversalMaterialTests`, `StandardMaterialCompilerTests` | Pass, with the new graph portability semantics |

**Runtime** (editor and packages under the Khronos validation layer unless noted; `HEPHAESTUS_RENDER_SCENE_VERIFY=1` in editor runs):

| Run | Result |
|---|---|
| Release editor parity: 21 scenes, cache off/on, sweep, Play (3 scenes) | All captures identical off/on; exit 0; VVL 0; verify 0 |
| Cross-check a45 → a46 (101 captures) | 92 identical. The 9 Play captures differ, matching the a44 → a45 comparison (Play captures vary between sessions; same scenes, similar magnitudes) |
| Release edits (material and shader overrides, instancing changes) | Identical off/on; identical to a45 (3/3); exit 0; VVL 0 |
| Release lifecycle (scene switching, repeated Play) | Exit 0; verify 0 |
| Debug editor: 5 scenes, Play, edits | Scenes, Play and edits completed; VVL 0; verify 0. The edit sequence then hit the known Debug `asset.trash` automation timeout and the editor was killed (pre-existing, also in A4.4/A4.5) |
| Undo (Release) | The known pre-existing failure only: undo after duplicate leaves the copy. VVL 0 |
| Graph validation scene, a45 editor vs a46 editor (VVL) | Pixel-identical; exit 0; VVL 0 |
| Material Editor, through the UI (VVL) | Texture replacement: selected the Texture Sample node of `A46TexSwap` and typed a new path into Texture Path. The preview changed from checker to noise without reopening (`a46/texswap/before.png`, `after.png`); Save wrote the new path. `Node_Transform`'s diagnostic and portability status shown. Diagnostic fallback drawn and hot reload back. Clean exit 0 after answering the unsaved-scene prompt; VVL 0 |
| Packages, pkgproj-s4, Development and Release (11 scenes × cache off/on) | Both package (exit 0); players match the builds; 44/44 runs exit 0, VVL 0, verify 0, fatal 0 |
| Packages, pkgproj-a45 (54 graph programs) | Both package; 4/4 runs clean; 2 compatibility reports (Transform, Triplanar) per run |

Shadows, GI and RT are covered by the parity scenes (shadow, RT and GI scenes identical cache off/on and to a45). Particle and GI captures were not rerun separately.

## 9. Remaining limitations

- **Cross-vendor:** NVIDIA only. AMD and Intel remain an A4 release gate.
- **One real renderer:** only Standard is implemented. The contract has not been exercised by a second real renderer, only by synthetic profiles.
- **Diagnostic coverage:** the diagnostic material ignores the material's coverage (a masked material draws opaque magenta).
- **Mesh compatibility is not evaluated per draw:** the library evaluates without mesh attributes (any mesh). The UV0 check runs only when a request supplies them, and no renderer path does yet.
- **Device-dependent material capabilities:** Standard declares none, so `deviceDependent` is exercised only by synthetic tests.
- **Fixture scope:** graph assets found in local projects are no longer compared, because they are not reproducible fixtures. The fingerprints pin generated GLSL meaning, not pixels; pixel identity was checked once in A4.5.
- **Inspector:** problems appear in the Problems panel and the Material Editor. The entity Inspector shows no per-material badge.
- **Pre-existing issues unchanged:** undo after duplicate, the Debug `asset.trash` timeout, and variable Play captures.

## 10. Proposed A4.7: parameter blocks and selective invalidation (not implemented)

1. **Per-material parameter blocks.** Graph parameters (scalar, colour, vector, bool, texture) are read from a per-material block instead of baked literals.
   - The IR already has stable parameter references (`GraphParameter`, by node id). The Standard compiler emits block reads; `MaterialUBO` or a second buffer holds the values. This requires a `kMaterialShaderInterfaceVersion` bump.
   - Value changes, including texture parameters through the existing texture slots, update only the material's registry entry: no recompile, no pipeline change.
   - Static switches stay compile-time.
2. **Selective program invalidation.** Replace the global epoch invalidation on asset reload with per-material dependency tracking in `RenderMaterialCache`: which records reference which registry entries and programs. A reload or program change invalidates only dependent records. The material record misses after one asset reload should equal the number of objects using it, not every record.
3. **Selective cache rebuild.** A parameter change rebuilds only that entry's GPU data, reusing the A4.4 upload path, which already uploads only changed entries.
4. **Deferred pipeline destruction.** Retire replaced programs and pipelines after the frames in flight, instead of calling `vkDeviceWaitIdle` in `loadMaterialShaderProgram`. This removes the 95–160 ms reload stall measured in A4.5.
5. **Program and pipeline reuse.** Key programs by source hash, so identical programs share one SPIR-V and one pipeline set. Optionally prewarm pipelines asynchronously after load.
6. **Compatibility.** Re-evaluate on parameter-only changes only when a texture parameter's colour space or presence changes requirements. Results stay cached per asset revision.

Gates: steady state unchanged (0 uploads, 0 misses); a single-material reload rebuilds only its dependents; parameter edits in the Material Editor and through `material.set` cause no glslang compile; pixel identity before and after the change.
