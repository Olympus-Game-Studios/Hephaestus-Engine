# Material Compatibility and Extensions (A4.6)

Recorded 2026-12-23. This document describes how the engine decides whether a renderer can draw a material correctly. When it cannot, the engine names exactly which property, graph node, extension or shader is responsible and what is drawn instead. Measurements and validation are in [A4_6_REPORT.md](A4_6_REPORT.md). It builds on [UNIVERSAL_MATERIALS_A4.md](UNIVERSAL_MATERIALS_A4.md) (`UniversalMaterial`, extensions) and [UNIVERSAL_MATERIAL_GRAPH_ARCHITECTURE.md](UNIVERSAL_MATERIAL_GRAPH_ARCHITECTURE.md) (graph IR and requirements).

~~~
.hematerial ──ReadMaterialAsset──► MaterialAssetDocument
      │ LowerMaterialAsset                        engine/Material (HephaestusMaterialCore: no Qt, no Vulkan)
      ▼
UniversalMaterial (+ requirements, extensions, fallback) ── MaterialGraphIR (graph materials)
      │                                                           │
      └────────────── EvaluateMaterialCompatibility ◄─────────────┘
                         ▲        ▲        ▲          ▲
             RendererProfile  DeviceProfile  mesh attributes  MaterialCompatibilityPolicy (project)
                         │
                         ▼
MaterialCompatibility { level, predicted, portable, drawSurface, drawDiagnostic, issues[] }
      │
      ├─ MaterialAssetLibrary: cached per asset version, logged once ── EngineFrameRenderer draws the result
      ├─ Material Editor: graph validation issues, node highlights, "portable" status
      ├─ ProjectValidator: MATERIAL_* problems (Problems panel, build, packaging)
      └─ MCP material.compatibility
~~~

## 1. Capability contract

`engine/Material/MaterialCompatibility.h`, `kRendererCapabilityContractVersion = 1`. A renderer declares what it implements in a `RendererProfile`:

| Field | Meaning |
|---|---|
| `id`, `name` | Stable id (`"standard"`) and display name |
| `contractVersion` | The contract version the profile was written against. A mismatch is reported as Unverified, never guessed |
| `implemented` | False for planned renderers: their results are always Unverified |
| `capabilities` | `RendererCapability` bits (below) |
| `graphOps` | One bit per `GraphOp` the renderer evaluates |
| `extensions` | `{id, minVersion, maxVersion}` for every material extension it interprets |
| `requiredDevice` | `DeviceCapability` bits it cannot run without |
| `deviceDependent` | Pairs (capabilities, device bits): capabilities it offers only on devices with those bits |
| `maxGraphTextures` | Distinct textures one graph may sample (0: no limit) |
| `compiledGraphPrograms` | Graphs draw through programs compiled when authored (`.hemshader`), so a missing or stale program has a documented substitute |

Renderer capabilities (`RendererCapability`). The list covers what the brief names: PBR, texture sampling, normal maps, emissive, alpha mask, blending, vertex colours, mesh UVs, tangent space, screen-space inputs, scene depth and colour, derivatives, renderer-specific shader extensions, graph operations and custom shader programs.

| Group | Capabilities |
|---|---|
| Surface | `SurfacePbr`, `Emission`, `EnvironmentReflection`, `Refraction` (reserved) |
| Textures | `TextureSampling`, `NormalMapping`, `WorldAlignedUv`, `TextureFootprint` |
| Coverage | `AlphaMask`, `AlphaBlend`, `AdditiveBlend` |
| Mesh inputs | `VertexColor`, `MeshUv0`, `TangentFrame` |
| Shading inputs | `WorldPosition`, `GeometricNormal`, `ViewVector`, `Time`, `ObjectPosition` |
| Raster-only inputs | `Derivatives`, `ScreenSpaceInputs`, `SceneDepthColor` |
| Programs | `MaterialGraph` (evaluates `MaterialGraphIR`, with `graphOps`), `CustomShaderGlsl` (Standard GLSL bodies of plugin nodes: a renderer-specific shader extension and the only custom shader program kind that exists) |

**Four separate sources of limits.** A renderer supporting a feature does not mean the device or project allows it, so each is described on its own and named as the cause:

| Source | Type | Example |
|---|---|---|
| Renderer | `RendererProfile::capabilities` | Standard has no scene depth/colour input |
| Hardware/device | `DeviceProfile{name, DeviceCapability bits}` and `deviceDependent` | Sampler anisotropy, dynamic indexing of sampled image arrays, ray queries |
| Mesh vertex data | `MeshAttribute` bits (normal, UV0, colour, tangent) per request; `MaterialCompatibility::meshAttributes` says what the material reads | A textured material on a mesh without UV0 |
| Project configuration | `MaterialCompatibilityPolicy{strict, disabledCapabilities}`, read from `.heproject` `"materialCompatibility"` | A project that turns blending off, or demands strict compatibility |

**Registered profiles.** `KnownRendererProfiles()` holds Standard, the only implemented profile, plus four planned renderers: Standard Performance (`standard.performance`), Spectra Reference (`spectra.reference`), Spectra Real-Time (`spectra.realtime`) and Canvas (`canvas`). The planned profiles declare no capabilities, so no capability is advertised for a renderer that does not exist, and every evaluation against them is Unverified. A third-party renderer supplies its own `RendererProfile`; the contract has no list of allowed renderers. Tests use synthetic profiles in the same way (`RendererCompatibilityTests`).

## 2. Requirement evaluation

`EvaluateMaterialCompatibility(MaterialCompatibilityRequest)` is pure and deterministic. Its inputs are the `UniversalMaterial` (requirements, surface, extensions, fallback), the graph IR of a graph material, the renderer, and optionally the device and the mesh attributes. It also takes the project policy and, for compiled-program renderers, whether the graph needs a program and whether one exists. Steps:

1. **Contract:** a different `contractVersion` gives Unverified. An unimplemented profile with no capabilities gives one Unverified issue.
2. **Available capabilities:** the renderer's capabilities, minus what the project disables (`byProject`), minus `deviceDependent` capabilities the device lacks (`byDevice`).
3. **Device:** `requiredDevice` missing on the device gives Unsupported, with the subject Device.
4. **Surface:** each required or optional `MaterialFeature` is checked against the capabilities it needs (table below). A missing required feature is Unsupported, unless the author chose a diagnostic fallback. A missing optional one is OptionalDisabled. Vertex colour is optional for flat materials. The mesh attributes the material reads are recorded.
5. **Extensions:** see section 4.
6. **Graph:** see section 3.
7. **Mesh:** a material that reads UV0 on a mesh without UV0 gives Fallback (textures read at (0, 0), which is what Standard does today).
8. Issues are stable-sorted by severity. `predicted` is the worst level found. `level` equals `predicted` for implemented renderers and Unverified otherwise, so the prediction against a planned profile is visible without being claimed.

| Material feature | Capabilities | Property named |
|---|---|---|
| BaseColorTexture | TextureSampling | `albedoTexturePath` |
| NormalMap | TextureSampling, NormalMapping | `normalTexturePath` |
| ScalarMaps | TextureSampling | `metallicTexturePath, roughnessTexturePath, aoTexturePath` |
| WorldAlignedUv | WorldAlignedUv | `useWorldAlignedTexture` |
| Emission | Emission | `emissive` |
| Masked / Blended / Additive | AlphaMask / AlphaBlend / AdditiveBlend | `blendMode` |
| (always) | SurfacePbr | `surface` |

**Result levels** (`CompatibilityLevel`, in severity order):

| Level | Meaning | Blocks packaging |
|---|---|---|
| Compatible | Evaluated as authored | No |
| RendererSpecific | Evaluated as authored through a capability only this renderer has (custom GLSL, a renderer-prefixed required extension) | No |
| OptionalDisabled | Drawn without an optional feature or extension | Strict policy only |
| Fallback | Drawn with a documented substitute: the author's fallback, or kept legacy behaviour | Strict policy only |
| Unsupported | A required feature cannot be evaluated and no fallback applies | Always |
| Invalid | The material is broken (its graph does not lower) | When strict, or when nothing is substituted |
| Unverified | The renderer is not implemented (or its contract version differs) | Never: nothing is known |

Each `CompatibilityIssue` carries:
- the level and the subject (Material, Property, GraphNode, Extension, Shader, Mesh, Device or Project);
- the exact name: a property key, an extension id, a node type or a device feature;
- the graph node id, for GraphNode and Shader issues;
- the message; the fallback (what is drawn instead, empty when nothing is substituted); and an actionable suggestion.

**Portability is separate from availability.** `MaterialCompatibility::portable` is `UniversalMaterial::Portable()`: no renderer-specific capability, no unsupported feature and no required extension. It depends only on the material. A portable material can still be Unverified on Spectra (not implemented), and a non-portable one (custom GLSL) is still fully drawn by Standard (RendererSpecific).

## 3. Graph materials

`LowerMaterialAsset` now also lowers the graph: `LoweredMaterialGraph{shared IR, needsProgram}`. `ApplyMaterialGraphRequirements` derives the material-level requirements from the IR:

| IR content | Requirements |
|---|---|
| Any graph | `MaterialFeature::MaterialGraph` required |
| Custom (plugin) or Unknown node | `rendererSpecific` gets `standard.glsl` |
| A warning (Transform, Triplanar inputs, Refraction, extra outputs) | `unsupported` gets `graph.<node type>` |
| An error not caused by an unknown node | `unsupported` gets `graph.invalid` |

A graph made only of core nodes is therefore **portable**. A4.5 marked every graph `standard.materialGraph` because only Standard drew graphs; the IR now says what a graph needs, so the blanket mark is gone.

Evaluation of the graph part, per node:

| Situation | Level | Drawn on Standard |
|---|---|---|
| Renderer without `MaterialGraph` | Fallback with the author's `surface`/`diagnostic` fallback, else Unsupported | — |
| Unknown node (plugin not loaded) and a compiled program exists | RendererSpecific (Shader, node) | The compiled program |
| Unknown node and no program | Fallback (Shader, node) | Surface values, or the diagnostic material if chosen |
| Graph error (no output, cycle, texture into number, ...) | Invalid, per error, attributed to its node | Surface values (the existing behaviour), or diagnostic |
| `GraphOp` the renderer does not evaluate | Unsupported or the author's fallback, per node | — |
| Node requirement the renderer, device or project lacks | Unsupported or the author's fallback, naming the node and the capability | — |
| Custom node | RendererSpecific (Shader, node) where `CustomShaderGlsl` exists, else Unsupported | The program |
| More textures than `maxGraphTextures` | Unsupported or the author's fallback | — |
| IR warning | Fallback (GraphNode, node), fallback "the existing behaviour, kept for compatibility" | As before |
| Graph needs a program and none exists | Fallback | Surface values, or diagnostic |

**Incomplete operations.** Transform passes its input through (coordinate spaces are not implemented). Triplanar ignores its World Position and Normal inputs, Refraction is ignored, and only the first Material Output is used. Each produces an IR warning with a node id, a message stating exactly what happens, and a suggestion. In compatibility it is a Fallback whose substitute is the legacy behaviour, and the material is not portable (`graph.Transform`). The legacy behaviour is kept bit-for-bit (the A4.5 fingerprints are unchanged), but it is never presented as a correct implementation. The Material Editor's old ad-hoc Transform warning was replaced by this diagnostic, so there is no duplicate.

## 4. Extensions

`MaterialExtension{id, version, required, values}` on `UniversalMaterial` (A4.3). A4.6 adds the descriptor registry:

| Descriptor field | Meaning |
|---|---|
| `id` | Namespaced `"<namespace>.<name>"`, unique; registration refuses others |
| `minVersion`, `maxVersion` | Versions this build understands |
| `requiredRendererCapabilities` | Capabilities a renderer needs to interpret it |
| `requiredMaterialFeatures` | Features without which it has no effect on a material |
| `requiredDevice`, `optionalDevice` | Device bits it needs, or degrades without |
| `fallback` | `Ignore` (draw without it, reporting the loss) or `Reject` (its meaning must not be dropped: unsupported even when marked optional) |
| `description` | For people |

`RegisterMaterialExtension` and `FindMaterialExtension` are thread-safe; the registry is a deque, so found pointers stay valid. Built-in descriptors: `standard.environmentReflection` (Standard interprets v1) and `hephaestus.refraction` (reserved; no renderer has `Refraction`).

Evaluation per extension:

| Case | Optional extension | Required (or `Reject`) |
|---|---|---|
| Unknown to this build | OptionalDisabled | Unsupported, or the author's fallback |
| Version outside the build's range | OptionalDisabled | Unsupported, or the author's fallback |
| Renderer does not interpret it, or lacks its capabilities | OptionalDisabled (subject Project or Device when they withhold it) | Unsupported, or the author's fallback |
| Version outside the renderer's range | OptionalDisabled | Unsupported, or the author's fallback |
| Device lacks `requiredDevice` | OptionalDisabled (Device) | Unsupported, or the author's fallback |
| Device lacks `optionalDevice` | OptionalDisabled (Device): reduced | same |
| Material lacks `requiredMaterialFeatures` | OptionalDisabled: no effect | same |
| Required, and its id starts with the renderer's id | — | RendererSpecific |

**Preservation.** Unknown extensions, unknown versions, malformed entries and unknown top-level keys are kept through load, edit and save by the shared writer and the Material Editor's serializer (tested: `RendererCompatibilityTests` UnknownExtensionPreservation, `UniversalMaterialTests` LoweringExtensions). Nothing is interpreted that the build does not understand, and nothing is dropped.

**Custom GLSL.** Plugin node bodies remain supported by Standard (`CustomShaderGlsl`), are never translated, and make a material RendererSpecific and not portable (`standard.glsl`).

## 5. Fallbacks

Authored per material: `.hematerial` `"compatibility": {"fallback": "none" | "surface" | "diagnostic"}` (`UniversalMaterial::fallback`). A malformed value is preserved with a lowering note.

| Strategy | Where | Reported as |
|---|---|---|
| Disable an optional feature | Optional surface features and optional extensions | OptionalDisabled, naming what is lost |
| Author-defined alternative | `"surface"`: a graph material draws its surface values where its graph cannot be evaluated | Fallback |
| Compatible path | Standard's documented legacy substitutes: surface values for invalid graphs or graphs without a program; legacy pass-through for incomplete nodes | Fallback, with the substitute named |
| Documented diagnostic material | `"diagnostic"`: `DiagnosticMaterial()` (black base, roughness 1, specular 0, magenta emission). Applied at runtime: `EngineFrameRenderer` draws it and does not load the program | Fallback, `drawDiagnostic` |
| Reject compile or package | Unsupported issues always; any non-compatible issue under a strict policy | `Blocking(policy)`: packaging error |

Rules:
- Required features are never removed silently. With no fallback, the material is Unsupported, which blocks packaging.
- Grey is never substituted. The only substitutes are the material's own surface values or the documented diagnostic material, and both are reported.
- Every loss is communicated: once in the runtime log per asset version, in the editor, in project validation and through MCP.
- A strict project (`.heproject` `"materialCompatibility": {"strict": true}`, or the `ProjectValidationOptions::strictMaterialCompatibility` override) turns every OptionalDisabled, Fallback and Invalid issue into a packaging error.
- The renderer is never switched automatically. Evaluation targets the active renderer, and other renderers are only reported (MCP `renderer: "all"`).

## 6. Diagnostics through existing workflows

| Workflow | What appears | Source |
|---|---|---|
| Material Editor (graph validation) | Compatibility issues as graph issues on the responsible nodes: RendererSpecific as info, Unsupported and Invalid as errors, the rest as warnings, each with its suggestion. Invalid graph errors and unknown-node issues are left to graph validation (no duplicates). The status line adds "portable" or "not portable" | `MaterialGraphQtEditorDialog::appendCompatibilityIssues` |
| Inspector / Problems panel, project validation, build and packaging | One problem per material that is not Compatible or RendererSpecific: `MATERIAL_FEATURE_DISABLED`, `MATERIAL_FALLBACK`, `MATERIAL_INVALID`, `MATERIAL_UNSUPPORTED`. An error when `Blocking`, otherwise a warning. The detail lists each issue; the suggestions are actions | `ProjectValidator::ValidateMaterials` |
| Runtime logs | `[MaterialCompatibility] <path>: <level> on <renderer>`, then one line per issue. Only for OptionalDisabled or worse, once per asset version or target change | `MaterialAssetLibrary::evaluate` |
| MCP | `material.compatibility {path?, renderer?: id or "all", strict?}`. Returns, per material, `portable`, `blocking` and the full results (`CompatibilityToJson`) | `MaterialAutomation.cpp` |

Graph validation and project validation share one evaluator and one message per cause, so the same limitation reads the same everywhere.

## 7. Lifecycle and cost

No compatibility work happens per frame. Evaluation runs on these events:

| Event | Work |
|---|---|
| Asset load or reload (new file or program version) | Lower (values, graph IR), evaluate once; cached in `MaterialAssetLibrary::Asset` |
| Renderer, device or project policy change | `SetCompatibilityTarget` re-evaluates every loaded asset (the IR is reused, not rebuilt) |
| Material Editor compile | Lower and evaluate the edited graph against Standard |
| Project validation, packaging, MCP | Read, lower and evaluate each material |
| Unchanged asset, any frame | Nothing |

The renderer reads only the cached `drawDiagnostic` flag when it resolves a material, which happens on the existing material-resolve events (A4.4), not per draw. Costs are in the report: about 0.1 µs to evaluate a flat material, and tens of µs per graph material at load for parsing and lowering.

## 8. IR ownership

The graph model, node definitions, IR, CPU evaluator, `UniversalMaterial`, the `.hematerial` reader, the compiled-program file format and compatibility moved to `engine/Material` in a new static library, `HephaestusMaterialCore`. It depends only on `HephaestusPluginCore` (no Qt, no Vulkan, no glslang):

| Consumer | Links | Uses |
|---|---|---|
| `HephaestusRuntime` (packaged game) | MaterialCore | Lowering, IR for compatibility, diagnostic fallback |
| `HephaestusEditorCore` | Runtime (so MaterialCore) | Material Editor, Standard GLSL generator, glslang compiler, serializer |
| `HephaestusBuildCore` | PluginCore, MaterialCore | Project validation and packaging checks |
| Future cookers and renderers | MaterialCore | Consume `MaterialGraphIR` directly |

The Material Graph Editor remains the authoring tool. `MaterialGraphQtEditorDialog` (Qt), the serializer with node positions, and the Standard GLSL generator and glslang compiler stay in the editor. The `MaterialEditor` namespace is kept so that existing code and plugins compile unchanged. Packaged games gain no editor dependency: MaterialCore has no Qt and no glslang.
