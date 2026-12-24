# Universal Material Graphs (A4.5)

Recorded 2026-12-22; updated 2026-12-23 for A4.6 (the IR moved to `engine/Material`, the legacy generator was replaced by recorded fingerprints, and warnings now feed [material compatibility](MATERIAL_COMPATIBILITY_ARCHITECTURE.md)). This document describes how material graphs gain a renderer-independent meaning. It covers the audit of the existing graph system (done before choosing the representation), the compatibility matrix, the semantic contract, the intermediate representation (IR), the Standard graph compiler, extensions and custom code, and the compilation and invalidation lifecycle. Measurements and validation are in [A4_5_REPORT.md](A4_5_REPORT.md). The material-level work this builds on is in [UNIVERSAL_MATERIALS_A4.md](UNIVERSAL_MATERIALS_A4.md).

~~~
Material Graph (editor, .hematerial "graph")      authored, lossless: the universal graph representation
      │  LowerMaterialGraph                       engine/Material/MaterialGraphIR (HephaestusMaterialCore)
      ▼
MaterialGraphIR                                   validated, typed, dependency-ordered, renderer-independent
      │  GenerateMaterialShader(ir)               engine/UI/MaterialEditor/MaterialShaderGenerator (Standard)
      ▼
Standard GLSL → glslang → .hemshader              CompiledMaterialShader (unchanged format)
      │  RenderMaterialRegistry / StandardMaterialCompiler / SurfacePipelines
      ▼
GPU
~~~

## 1. Audit of the existing graph system

Read before any change: `MaterialGraph`, `MaterialNodeDefinitions`, `MaterialGraphEvaluator`, `MaterialShaderGenerator`, `MaterialShaderCompiler`, `CompiledMaterialShader`, `MaterialAssetSerializer`, the Material Editor dialog (`MaterialGraphQtEditorDialog`), `EngineFrameRenderer`'s graph programs, `shaders/triangle.frag`, `material_surface.glsl` and `material_common.glsl`.

| Area | What exists | Finding |
|---|---|---|
| Serialization | `.hematerial` `"graph": {nodes, links}`; nodes carry id, type, values, pin ids and position; unknown keys and unknown node types are kept (`unknownFields`, `NodeType::Unknown` + `serializedType`); reversed links are repaired and incompatible ones kept as orphans | Lossless and stable. No graph version field: the node set is the version. Kept unchanged |
| Node definitions | 49 core types plus plugin nodes (`RegisterCustomNode`); typed pins (`Float1..4`, `Sampler2D`) | Types are per pin and fixed by the definition |
| Types and connections | `ArePinTypesCompatible`: equal, scalar→vector broadcast, wider→narrower truncation | Narrower→wider vectors are refused in the editor but padded by the generator (orphan links from old files) |
| Validation | Link-time type check; cycle detection only while generating; missing output and unknown nodes reported while generating | A texture linked into a number (orphan link) produced invalid GLSL instead of a diagnostic |
| Parameters | Float, Color, Vector2, Bool, Texture, StaticSwitch nodes with a `parameterName` | Before A4.7 values were baked into the shader as literals. Since A4.7 Float, Color, Vector2 and Bool are read from the material's parameter block, and Texture is a binding. StaticSwitch is chosen when generating |
| Textures and samplers | Up to 16 distinct (path, linear) per graph, bound through `MaterialUBO::graphTextureSlots`; paths are not in the shader source | A texture change keeps the shader source, but the Material Editor preview cached by source hash alone, so it kept the old texture (fixed, section 6) |
| Shader generation | Recursive string generation with a per-pin cache; temporaries numbered in generation order | Operand order inside an expression came from C++ argument evaluation order, which the language leaves unspecified: the source text (and its hash) depended on the compiler |
| Output node | 11 pins; Refraction is not emitted | Refraction was dropped silently |
| Compilation and caching | glslang, raster and ray-traced-shadow variants, written to `.hemshader` on save; the preview compiles on change, keyed by source hash | Every save compiles both variants (~11–13 ms) even for position-only edits; pipelines are created per program on first draw (one per material, no sharing of identical programs) |
| Preview overrides | `EngineFrameRenderer::SetMaterialShaderOverride(entity, program)` in the preview renderer | Destroys and recreates pipelines (with `vkDeviceWaitIdle`) on every change, also when only textures changed (fixed, section 6) |
| Runtime parameter updates | `material.set`/property edits change the flat `MaterialComponent`; the graph reads `material.*` for unconnected outputs and `emissiveStrength` | Graph parameters cannot change at runtime without a new program |
| Custom shaders | Plugin nodes: GLSL templates with `{0}..{9}` and builtins (`{uv}`, `{worldPos}`, `{normal}`, `{viewDir}`, `{cameraPos}`, `{time}`, `{objectPos}`, `{screenPos}`), plus shared functions | Arbitrary GLSL: Standard-only by nature. If the plugin is missing, the save keeps the last compiled program |
| Errors | Generator diagnostics shown as Shader errors in the dialog | No warnings for authored data that is ignored |
| CPU evaluation | `EvaluateGraph` flattens a graph into `MaterialComponent` (the fallback every other path draws); `GraphNeedsCompiledShader` decides when a program is needed | Three operations differ from the compiled path (section 3, "Known divergences") |

### Dependencies that matter beyond raster

- **Normal Map output:** `perturbNormal` builds the tangent frame from `dFdx`/`dFdy` of world position and UV0. Meshes carry no tangents.
- **Every texture sample:** `texture()` takes its mip level from screen-space derivatives.
- **World Aligned and Triplanar:** need the world position and the interpolated normal. Triplanar is a single planar world-aligned projection, not a three-axis blend, and ignores its World Position and World Normal inputs.
- **Plugin builtins:** `{screenPos}` is `gl_FragCoord` (raster only). `{time}` and `{viewDir}`/`{cameraPos}` read the camera UBO.
- **Standard internals in the surface contract:** Base Color is multiplied by the vertex colour; Emissive is multiplied by the material's `emissiveStrength`; unconnected outputs read the flat material values; the Base Color texture's alpha is the coverage that masking and blending use.

## 2. Compatibility matrix

Classification (`NodePortability`, tested in `MaterialGraphIRTests`):
- **Portable:** defined by the contract alone.
- **Portable with requirements:** portable to any renderer that provides the listed inputs.
- **Renderer-specific:** meaningful to one renderer only.
- **Unsupported:** incomplete; no compiler honours it as authored.

| Node or output | Class | Requirements, notes |
|---|---|---|
| ConstantFloat, ConstantVec3 | Portable | |
| FloatParameter, ColorParameter, Vector2Parameter, BoolParameter | Portable | Named, referenced by node id. Standard reads the value from the material's parameter block (A4.7) |
| StaticSwitchParameter | Portable | Compile-time choice of subgraph; recorded as a parameter |
| TextureParameter, TextureObject | Portable | Texture reference with colour space |
| Add, Subtract, Multiply, Divide | Portable | Component-wise on the wider operand type. Division by zero is undefined (section 3) |
| Clamp, Saturate, Power, Abs, Min, Max, OneMinus | Portable | Scalar. Power clamps its base at 0 |
| DotProduct, CrossProduct, Normalize, Length | Portable | Vec3 |
| Lerp, Overlay, Screen, HeightBlend | Portable | |
| ComponentMask, AppendVector, BreakVector | Portable | |
| If, Step, SmoothStep, Compare (`>`, `<`, `==` within 0.0001) | Portable | |
| NormalUnpack | Portable | |
| TextureTilingOffset | Portable | Needs mesh UV0 only when its UV input is unconnected |
| TexCoord | Portable with requirements | Mesh UV0 |
| TextureSample, TextureSampleFromObject, Albedo/Normal/Roughness/Metallic/AO TextureSample | Portable with requirements | Texture footprint (filtered sampling; Standard: screen derivatives), mesh UV0 unless a UV is connected |
| WorldAlignedTexture, TriplanarTexture | Portable with requirements | World position, geometric normal, texture footprint. Triplanar = one world-aligned projection; connected World Position/Normal inputs warn |
| Custom (plugin) | Renderer-specific | Standard GLSL. Requirements from the builtins it uses (`{screenPos}`: screen position, `{time}`: time, ...) |
| Transform | Unsupported | Passes its input through; coordinate spaces are not implemented. Warns on the node; compatibility reports it as a Fallback to the kept legacy behaviour (A4.6) |
| Unknown (plugin not loaded) | Unsupported | Error; the save keeps the last compiled program |
| Output: Base Color | Portable with requirements | Vertex colour (multiplied in); its texture's alpha is coverage |
| Output: Normal Map | Portable with requirements | Tangent frame (Standard: screen derivatives), mesh UV0, geometric normal |
| Output: Metallic, Roughness, Roughness Map, Emissive, AO Map, Specular, Opacity, Opacity Mask Clip | Portable | |
| Output: Refraction | Unsupported | Not emitted by any compiler. Warns instead of dropping silently |

A graph's class is the least portable node or output it reaches; any requirement makes it at least "portable with requirements". Of the 54 graph validation materials (one per node type plus composites), 53 are portable with requirements and one (Transform) is unsupported as authored; with the test plugin node a graph is renderer-specific.

## 3. Semantic contract (version 1)

The contract is what a graph means independent of any renderer. Standard's behaviour defines it: every rule below is what the existing generator did, now written down.

| Topic | Rule |
|---|---|
| Types | `float`, `vec2`, `vec3`, `vec4`, `texture2D`. A texture is a reference and is never a number |
| Conversions | Explicit `Convert` operations: a scalar broadcasts; a wider vector drops trailing components; a narrower vector pads with 0 and `w` with 1. Texture↔number is an error |
| Operand types | Add, Subtract, Multiply, Divide and Lerp work on the wider of their two operands. Scalar operations convert inputs to `float` |
| Unconnected inputs | Zero of the input's type, except: Power exponent 1, SmoothStep max 1, HeightBlend contrast 1, Clamp max = the node's value, Tiling 1, texture UVs = the material UV, Tiling UV = mesh UV0, plugin inputs = the plugin's default |
| Coordinate spaces | World space for positions and normals. Normal Map output is tangent space, +Y along increasing V, packed in [0, 1] (`* 2 - 1` on output). The tangent frame follows UV0 |
| Colour spaces | Each texture reference is colour (sRGB-decoded) or linear (data). Typed normal, roughness, metallic and AO samples are linear; other texture nodes use their Linear flag. Constants and parameters are linear |
| Texture sampling | Filtered, repeating, mip-mapped. The footprint is the renderer's (raster: screen derivatives; a path tracer: ray cones or explicit level) |
| Parameters | Identified by their node id; name, kind and default value are authored. A parameter's value is its default unless something overrides it (no override exists yet) |
| Surface outputs | Base Color × vertex colour; Metallic, Roughness (× Roughness Map), AO, Specular, Opacity, Opacity Mask Clip assign; Emissive × the material's emissive strength. Unconnected outputs keep the material's flat values (`MaterialComponent` evaluated from the graph) |
| Coverage | The alpha of the texture sample that Base Color comes from (through Add, Subtract, Multiply, Divide, Lerp, Static Switch and Transform) is the surface's coverage. Masked: cut where opacity × coverage < clip. Blended/additive: opacity × coverage |
| Undefined | Division by zero, `pow` of 0 with a negative exponent, `normalize`/`length`-based operations on a zero vector. Compilers may produce any finite or non-finite value; authors must not rely on it |

**Known divergences (pre-existing, documented, not changed).** `EvaluateGraph`, which draws graphs that need no program, returns 0 for division by zero, uses the node's value for a Clamp max connected to exactly 0, and uses exponent 1 for a Power exponent connected to exactly 0. The compiled path follows the contract. The divergence only shows for graphs drawn without a program whose inputs hit those values. Changing either side would change existing images, so it is left for A4.6 to reconcile with fallback rules.

## 4. Universal graph representation

The authored graph **is** the universal representation. It already has stable node and pin ids, typed pins from versioned node definitions, lossless unknown-data preservation and a serialized form every tool reads. A second graph format would have duplicated it, and the brief asks not to replace the editor or the format needlessly. A4.5 adds what it lacked: the semantic contract above, and a precise separation of concerns.

| Kind | Where | Owner |
|---|---|---|
| Authored | `.hematerial` `"graph"`, `MaterialEditor::Graph` in memory | Editor, serializer |
| Validated | `MaterialGraphIR` (transient, rebuilt from the authored graph) | `LowerMaterialGraph` |
| Compiled (Standard) | Standard GLSL, then `CompiledMaterialShader` (`.hemshader`) | Standard graph compiler, glslang |
| GPU resources | `SurfacePipelines`, texture slots, registry entries | `EngineFrameRenderer` |

Editor-only state (positions, display names, link repair flags) never reaches the IR. The IR holds no Vulkan handles, pipeline ids, descriptor layouts, GPU layouts or Standard program ids.

**Where it lives.** Since A4.6, the graph model, node definitions, `MaterialGraphIR` and the CPU evaluator are in `engine/Material`, in the `HephaestusMaterialCore` library (no Qt, no Vulkan, no glslang). The runtime, the editor and packaging validation all link it. The first runtime consumer is material compatibility: `LowerMaterialAsset` lowers a graph material's IR, derives its requirements from the IR (`ApplyMaterialGraphRequirements`) and keeps the IR with the asset. A graph of core nodes is portable. A custom node makes it renderer-specific (`standard.glsl`), and an IR warning or error makes it unsupported as authored (`graph.<node type>`, `graph.invalid`). The blanket `standard.materialGraph` mark of A4.5 is gone. The Standard GLSL generator and the glslang compiler stay in the editor ([MATERIAL_COMPATIBILITY_ARCHITECTURE.md](MATERIAL_COMPATIBILITY_ARCHITECTURE.md) section 8).

## 5. Intermediate representation

`engine/Material/MaterialGraphIR.h`. The simplest form that meets the requirements: a list of typed values in dependency order (static single assignment), plus tables.

| Requirement | How |
|---|---|
| Validated connections | Lowering follows links from the first Material Output; checks texture/number mismatches, links from non-output pins, cycles, missing output, unknown nodes, texture objects. Errors and warnings are `GraphDiagnostic{node, message, suggestion}`; `nodes` lists every node reached with its type, portability and requirements (A4.6) |
| Typed operations | Every `GraphValue` has an op (`GraphOp`: 38 operations) and a result type; conversions are explicit `Convert` values |
| Explicit dependencies | `args` index earlier values; the list is topologically ordered |
| Stable parameter references | `GraphParameter{node id, name, kind, value, texture}`; `Parameter` values index the table |
| Feature requirements | `GraphRequirement` bits (mesh UV0, vertex colour, world position, geometric normal, texture footprint, tangent frame, view vector, time, object position, screen position) and `GraphPortability` |
| Deterministic compilation | Values come from the output's pins in pin order, operands in declared order, so the IR depends only on topology and values: not on node ids, creation order or the C++ compiler. `DescribeMaterialGraphIR` prints it |
| Renderer extension boundary | `GraphExtension` carries a plugin node's full definition (owner, type, functions, GLSL); `Extension` values reference it |

**Optimizations evaluated.**
- **Dead-node elimination:** inherent. Only what a connected output reaches is lowered. Unconnected nodes and outputs cost nothing and do not change the program.
- **Unused-output elimination:** inherent. Unconnected outputs emit no code; they keep the flat material value.
- **Constant folding:** not implemented. glslang folds constant expressions (`0.5 * 2.0` becomes `1.0`), and the driver's compiler propagates constants through temporaries; the measured effect of folding at the IR level is a few SPIR-V instructions before the driver (9 of 60 in the experiment in the report). It would also make the program depend on parameter values more than it does today.
- **Common-subexpression elimination:** not implemented. Lowering already shares a node's value between all its uses; identical subgraphs built from different nodes are rare in authored graphs, and drivers remove repeated identical texture fetches.

## 6. Standard graph compiler

`GenerateMaterialShader(const MaterialGraphIR&)` in `MaterialShaderGenerator.cpp` turns IR values into GLSL statements inside `evaluateSurfaceCoverage`. `GenerateMaterialShader(const Graph&)` (lower, then compile) keeps every existing caller unchanged. The Standard-specific parts stay in this compiler: `MaterialUBO::graphTextureSlots`, `surface.*`, `fragColor`, `perturbNormal`, `getWorldAlignedUV`, `ubo.*`, the 16-texture limit, and baking parameters as literals.

**Comparison with the generator it replaced.** In A4.5 the pre-A4.5 generator was kept, renamed, in the test target, and `MaterialGraphIRTests` compared both on 5,140 graphs with 0 differences. The rendered validation scene was pixel-identical with both compilers' programs. A4.6 removed that copy, after recording what it generated: `engine/Tests/Fixtures/material_graph_standard_glsl.txt` holds a fingerprint of the canonical Standard GLSL for 5,170 graphs. Each fingerprint was checked equal to the legacy generator's output before the legacy generator was deleted. The graphs are:
- one per node type and output pin, fed and unfed;
- 5,000 random graphs over every node type and a plugin node, including cycles; they come from a portable SplitMix64 generator, so the same graphs are built on every compiler;
- the tiled and the 16-texture layered graph;
- the 54 graph validation materials.

The canonical form substitutes temporaries into the surface statements and replaces texture slots by their textures, so emission order and numbering do not matter. 4,538 of the graphs compile, and the rest are recorded as rejected. `MaterialGraphIRTests` regenerates every fingerprint and compares. `--write-fixtures <repo>` re-records them, which is only for a reviewed, intended change of generated GLSL. The semantic tests (validation, determinism, classification, requirements) are unchanged. Graph assets found in local projects are no longer compared, because they are not reproducible fixtures.

**Behaviour changes.**
- The GLSL text of a graph differs from before in statement order and temporary numbering, so `sourceHash` differs. Nothing compares a stored hash with a regenerated one: existing `.hemshader` files keep loading, and the next save rewrites them.
- Graphs with a texture linked into a number (old orphan links) are now rejected with a message instead of failing in glslang.

## 7. Custom shaders and extensions

| Kind | Example | Handling |
|---|---|---|
| Portable operation | Multiply, Lerp | IR op; every compiler implements it |
| Renderer-specific operation | none in the core set today | Would be an IR op that only some compilers implement, classified renderer-specific |
| Renderer-specific shader extension | Plugin node (`RegisterCustomNode`) | `GraphExtension` keeps the plugin's owner, type, functions and every GLSL template; `Extension` values keep their operands; requirements come from the builtins used. Standard expands the GLSL; another compiler must provide its own implementation or report it (A4.6) |
| Arbitrary custom GLSL | Plugin node bodies | Never translated. Kept verbatim in the extension and in the authored graph |

Nothing is discarded: ignored inputs (Transform, Triplanar's World Position/Normal, Refraction, extra Material Outputs) produce warnings in `MaterialGraphIR::warnings`, each attributed to its node with a suggestion. A missing plugin is an error, and the save keeps the last compiled program (unchanged). Since A4.6 these warnings appear in the Material Editor, project validation, runtime logs and MCP through [material compatibility](MATERIAL_COMPATIBILITY_ARCHITECTURE.md), which also decides fallbacks when a renderer lacks a capability.

**Extension point for future compilers.** A Spectra or Canvas graph compiler is a function from `MaterialGraphIR` to its own program, like `GenerateMaterialShader`. It reads the same values, parameters, textures, requirements and extensions, and compares the requirements with what it provides.

## 8. Compilation and invalidation lifecycle

| Event | Graph work | Program | Renderer |
|---|---|---|---|
| Unchanged graph, any frame | None | None | None (no per-frame graph work exists) |
| Node moved, unconnected node edited | Preview: lower + GLSL + hash (~3–66 µs) | Same source hash: no compile | Nothing |
| Texture changed (same structure) | Preview: lower + GLSL + hash | Same source hash: **no compile** (new in A4.5; before, the preview kept the stale texture) | Preview: same program kept, pipelines kept, material texture slots rebuilt (`SetMaterialShaderOverride` same-program path) |
| Parameter value changed (Float, Bool, Color, Vector2) | Lower + GLSL + hash | Same source hash: **no compile** (A4.7: values are bindings read from a parameter block) | Preview: same program, new block. Asset: `.hemshader` bindings rewritten on save; the reload keeps program and pipelines, and only that material's records rebuild |
| Static Switch changed | Lower + GLSL + hash | Recompiled: it selects part of the graph | A new (or shared) program; its pipelines are created at first draw |
| Topology changed | Lower + GLSL + hash | Recompiled | As above |
| Save | Lower + GLSL + hash; glslang only for a program not already known (A4.7) | `.hemshader` written | The library sees the new file version (asset `Reloaded`): only the records using the material rebuild (A4.7) |
| Runtime flat-value change (`material.set`) | None | None | That record's slots rebuild (A4.4) |

**Why parameters still recompile.** Standard has no storage for graph parameters: `MaterialUBO` holds the flat material values, and the graph's 16 texture slots are its only per-material graph data. Binding parameters without recompiling needs a per-material parameter block: a layout change, a `kMaterialShaderInterfaceVersion` bump and an instance model, which the brief keeps out of A4.5. The IR already carries stable parameter references, so that change touches only the Standard compiler and the registry entry.

**The global rebuild after graph-program changes.**
- An asset program changes only together with its asset file version. The asset's `Reloaded` result already invalidates every cache (epoch, I1 and A4.4), so the program reload adds no rebuild of its own.
- The preview override invalidates only the preview renderer's caches, and that renderer draws one object. Its double `Invalidate` on replacement is harmless.
- Restricting the rebuild to dependent materials needs per-material dependency tracking in `RenderMaterialCache`: records hold registry entries of shared materials, so a rebuilt shared entry must reach the records that reference it. That is A4.7's per-material reload invalidation. No contained fix exists without it.

Measured reload cost (report section 7): 95–160 ms of material resolve for 54 graph materials reloading at once. The resolve cost is dominated by one `vkDeviceWaitIdle` and one file read per program in `loadMaterialShaderProgram`, not by the cache rebuild (54 record misses). A cold driver compile of new SPIR-V then stalls the first draw: 4.2 s for 51 new programs. Both are pre-existing and belong to A4.7: deferred pipeline destruction, and asynchronous or prewarmed pipeline creation.

**A4.7 update.** Parameter values no longer recompile: they are a per-material block of vec4s at set 0 binding 9, read through `MaterialUBO::graphParameterBase` (interface version 2). Reloads invalidate only dependent records (`RenderMaterialCache::InvalidateMaterial`), identical programs share pipelines, and the `vkDeviceWaitIdle` on reload is replaced by frame-delayed pipeline destruction. A new program still compiles its pipelines on the driver at first draw (asynchronous or prewarmed creation is not done). See [MATERIAL_PARAMETER_ARCHITECTURE.md](MATERIAL_PARAMETER_ARCHITECTURE.md).

## 9. Out of A4.5

Capability negotiation, diagnostics and fallbacks were done in A4.6 ([MATERIAL_COMPATIBILITY_ARCHITECTURE.md](MATERIAL_COMPATIBILITY_ARCHITECTURE.md)). Still outside A4.5: per-material invalidation and pipeline sharing between identical programs (A4.7); cooking (A4.8, [MATERIAL_COOKING_ARCHITECTURE.md](MATERIAL_COOKING_ARCHITECTURE.md): the IR is regenerated and compiled at packaging, each program packaged once); Spectra and Canvas compilers; parameter blocks and material instances; editor changes beyond the preview fix; shader language changes.
