# Material parameter architecture (A4.7)

How a material's parameter values reach the GPU without compiling or building pipelines, and how a change rebuilds only what depends on it. Report and measurements: [A4_7_REPORT.md](A4_7_REPORT.md). Related: [UNIVERSAL_MATERIAL_GRAPH_ARCHITECTURE.md](UNIVERSAL_MATERIAL_GRAPH_ARCHITECTURE.md), [PERSISTENT_MATERIAL_REGISTRY_ARCHITECTURE.md](PERSISTENT_MATERIAL_REGISTRY_ARCHITECTURE.md), [MATERIAL_COMPATIBILITY_ARCHITECTURE.md](MATERIAL_COMPATIBILITY_ARCHITECTURE.md).

## 1. Program and bindings

Before A4.7 a graph's parameter values were literals in its generated GLSL. Changing one changed the source hash, so the editor compiled again (glslang, 0.4–5 ms per graph) and the renderer built new pipelines for the material.

A compiled graph is now two parts:

| Part | Contents | Identity |
|---|---|---|
| **Program** | raster and ray-traced SPIR-V | `sourceHash` (generated graph code, which has no runtime values) + `surfaceHash` (`triangle.frag` and its includes) + `interfaceVersion` |
| **Bindings** | texture paths and runtime parameter values | none: they never change the program |

The `.hemshader` file is interface version 5 (the version 2 layout; version 3 adds lightmaps, layers, multiply blending and 512 texture slots to what programs read, version 4 longer layers, version 5 probe grids and traced and screen-space reflections): the version 1 fields, then `surfaceHash`, then the parameters (node id, component count, four floats each). Version 1 and 2 files still load for materials that use none of the version 3 features. In version 1 files the values are baked into the program and they have no parameters.

## 2. Universal declarations

`UniversalMaterial::parameters` holds one `MaterialParameter` per graph parameter node. `GraphMaterialParameters(ir)` fills it when the material is lowered.

| Field | Meaning |
|---|---|
| `name` | the author's parameter name |
| `type` | Float, Float2, MaterialRgb, Bool or Texture |
| `value` | JSON: a number, an array, 0/1, or a portable texture key |
| `node` | the declaring node's stable id: the parameter's identity in its material |
| `compileTime` | true for a Static Switch |

The universal form has no offsets, bindings or Vulkan handles. A renderer derives its own layout from the declarations: Standard uses the order in the compiled program's bindings.

**Classification.**

| Parameter | Kind | Changing it |
|---|---|---|
| Float, Bool, Color, Vector2 Parameter | runtime | new block values; no compile, no pipeline |
| Texture Parameter | binding | a different texture slot; no compile, no pipeline |
| Static Switch Parameter | compile-time | selects part of the graph: a new program |
| Constant nodes, graph structure | compile-time | a new program |

## 3. Standard's parameter blocks

**Shader side.** The generator reads each runtime parameter as `materialParameters[material.graphParameterBase + N]` (`.x`, `.xy` or `.xyz`). `materialParameters` is a std430 `vec4[]` storage buffer at set 0, binding 9, declared under `MATERIAL_GRAPH` in `triangle.frag`. `MaterialUBO` keeps its size: one padding word became `graphParameterBase`.

**CPU side.** `RenderParameterBlocks` (in `engine/Render`, no GPU types) packs blocks of vec4s into one array.
- Vec4 0 is the zero block; base 0 means "no block".
- Blocks with equal values are shared and reference-counted, so 1,000 instances of one material hold one block.
- A freed block's space is reused by the next block of the same size. Capacity grows only when no freed block fits.
- A change log lists the bases given values. Each in-flight frame's buffer copies only those blocks, or the whole array when its cursor is older than the log.

**Values.** `StandardGraphParameterValues` takes each value from the universal material by node id. If the material has no value for that node, it uses the value compiled into the bindings. Editor shader overrides pass no universal material and use the compiled values.

**Memory.** 16 bytes per distinct runtime parameter value, plus the zero block. Each in-flight frame has its own copy, starting at 256 vec4s and growing by doubling. A material without runtime parameters takes none, and its draw path does not change.

## 4. Program sharing in the renderer

`EngineFrameRenderer` keeps `GraphProgram`s in `m_graphPrograms`, keyed by a hash of `(sourceHash, surfaceHash, interfaceVersion)` and confirmed by SPIR-V equality. Each `GraphProgram` owns its SPIR-V, its surface pipelines and a user count.

A material's `MaterialShaderProgram` binding holds:
- the program pointer;
- its compiled bindings (textures and parameters);
- the universal material;
- its parameter base;
- a version number.

`bindMaterialProgram` takes the new program and block before it releases the old ones. So a reload that keeps its program never retires and rebuilds its pipelines. A program's pipelines are created on first draw. When its last user goes, the pipelines go to `m_retiredPipelines` and are destroyed once `MAX_FRAMES_IN_FLIGHT` frames have passed (`RetireIdleEntries`, the same rule as I1's material entries). There is no device wait.

## 5. Selective invalidation

`RenderMaterialCache` records which cache records use each shared material entry (dependent lists). Each list is compacted when it grows past twice its last compacted size plus 64. A visit stamp removes duplicates.

| Event | Invalidation |
|---|---|
| A material asset reloads (values, graph, program, compatibility) | `InvalidateMaterial(id)`: that material's shared entries are marked stale; only records using them rebuild |
| An editor shader override is set, rebound or removed | `InvalidateRecord(index)` for that entity's record, detected by binding version |
| An entity's material assignment or render scene record changes | the record's own slot change (I1) |
| Project root change, a material path resolving to another asset, model default changes, material cache switched off | global `Invalidate()`: genuinely global |

Every other frame re-uploads nothing: the I1 record hits and the parameter change log stay empty.

## 6. Editor compilation

`CompileMaterialShader` compiles only when no known program has the same `(sourceHash, surfaceHash)`.
- **Reusable program.** The serializer passes the `.hemshader` being replaced as the reusable program.
- **Process cache.** The editor keeps the last 32 compiled programs (`shortcut:` noted in code), so undo and redo find theirs.

A parameter value or texture edit therefore saves without glslang. `GetMaterialShaderCompileStats()` and the MCP tool `material.compile_stats` report the compiled and reused counts and the compile time. `material.set` takes `parameters` by name and reports `shaderPrograms {compiled, reused}`. The Material Editor preview rebinds parameters and textures without compiling when the source hash is unchanged.

## 7. Compatibility re-evaluation

`CompatibilityInputKey(request)` hashes only what evaluation reads:
- requirements and fallback;
- which texture slots are used, the UV source, and whether a program is needed and available;
- extensions;
- graph structure (IR ops, types, nodes, arguments);
- the mesh attributes when given.

It hashes no values. When an asset reloads with an unchanged key, `MaterialAssetLibrary` keeps the previous result (`EvaluationStats::kept`). A renderer, device or policy change re-evaluates every loaded asset.

## 8. Mesh inputs (deferred)

Standard's `Vertex` has a fixed layout: position, normal, colour and UV, with no tangents. Mesh sources do not record which attributes were authored and which were defaulted at import. A material's mesh requirements can therefore not be checked against real data. Mesh compatibility stays Unverified unless a caller provides `meshAttributes`, and nothing reports it as verified. Recording attribute presence at import is future work. It belongs with mesh cooking, not with parameters.

## 9. Limits

- At most 4,096 parameters per program (reader cap). A material's runtime parameters are one contiguous block.
- The parameter buffer is fragment-stage only. Vertex-stage graph parameters would need the binding in the vertex stage too.
- Version 1 `.hemshader` files keep their baked values in the editor until the material is saved again. Packaging recompiles them (A4.8): a package never ships a version 1 program.

**A4.8.** Packages store the program once per identity and each material's bindings separately; see [MATERIAL_COOKING_ARCHITECTURE.md](MATERIAL_COOKING_ARCHITECTURE.md). The compiler identity (`StandardMaterialCompilerIdentity()`) is now part of `surfaceHash`.
