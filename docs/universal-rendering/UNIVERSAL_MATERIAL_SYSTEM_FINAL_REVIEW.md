# Universal Material System: final review (A4 closeout)

Recorded 2026-12-24 at the end of A4.8, against `feature/universal-rendering`. It reviews A4.1–A4.8 as one system and states what is settled, what is not, and what A5 inherits. Milestone reports: [A4.1/A4.2](A4_1_2_REPORT.md), [A4.3](A4_3_REPORT.md), [A4.4](A4_4_REPORT.md), [A4.5](A4_5_REPORT.md), [A4.6](A4_6_REPORT.md), [A4.7](A4_7_REPORT.md), [A4.8](A4_8_REPORT.md). Starting point: [UNIVERSAL_MATERIAL_READINESS_REVIEW.md](UNIVERSAL_MATERIAL_READINESS_REVIEW.md).

## 1. Verdict

The material system is renderer-independent in what it stores and renderer-specific only in what it derives. Standard is the one implemented target and draws every baseline scene pixel-identically to A4.7 (and, through the chain of milestone cross-checks, to I1 for non-Play captures). A Release package contains no shader compiler and cannot compile at runtime. The remaining open items are hardware coverage (AMD, Intel), pipeline preparation before first draw, and mesh attribute verification; none of them requires changing the authored format or the universal model.

**Recommendation: A4 is complete for Standard on NVIDIA. A5 may start once AMD and Intel validation is scheduled; it is a release gate, not a design gate.**

## 2. The system as built

| Layer | Owner | Renderer-neutral? | Milestone |
|---|---|---|---|
| Authored asset (`.hematerial`: properties, graph, extensions, compatibility) | `engine/Material/MaterialAsset` (one reader) | yes | A4.1, A4.6 |
| Identity (`MaterialId{index, generation}` + revision, `MaterialStore`) | `engine/Material` | yes | A4.2 |
| Semantics (`UniversalMaterial`: units, colour spaces, coverage, sampling, parameters) | `LowerMaterialAsset` / `LowerMaterial` | yes | A4.3, A4.7 |
| Graph IR (`LowerMaterialGraph`: typed, ordered, validated) | `HephaestusMaterialCore` | yes | A4.5, A4.6 |
| Compatibility (`RendererProfile` contract v1, `EvaluateMaterialCompatibility`) | `engine/Material` | contract yes; profiles per renderer | A4.6 |
| Standard material data (`CompileStandardMaterial` → `MaterialUBO`) | `engine/Gfx` | Standard-only | A4.4 |
| Standard graph program (GLSL → SPIR-V) and bindings (`.hemshader` v2, parameter blocks) | `HephaestusStandardMaterialCompiler`, `engine/Assets` | Standard-only | A4.5, A4.7 |
| Cooked package (`.hemprogram` once per program, bindings-only `.hemshader`) | `engine/Build/MaterialCooker` | Standard-only, target-keyed | A4.8 |
| Persistent GPU storage (registry, record cache, parameter blocks, program/pipeline sharing) | `engine/Render`, `EngineFrameRenderer` | storage yes; contents Standard | I1, A4.7 |

The rule that held throughout: anything a future renderer needs is in the top four rows and is shipped in packages as authored; everything below is a cache that can be rebuilt from them.

## 3. Readiness questions, answered

| Question (readiness review) | Answer at A4 close |
|---|---|
| One material reader? | Yes: editor, renderer, packaging and tests use `ReadMaterialAsset`. |
| Identity independent of ECS addresses? | Yes: `MaterialId` with revisions; caches key on it. |
| Renderer-independent semantics? | Yes: `UniversalMaterial`, versioned, with explicit units and colour spaces. |
| Graph meaning outside the GLSL generator? | Yes: the IR and its written semantic contract; Standard is one consumer. |
| Can a renderer say it cannot draw a material? | Yes: compatibility levels with exact attribution, explicit fallbacks, no silent downgrade. Future renderers report Unverified. |
| Can values change without recompiling? | Yes: parameter blocks; 0 compiles and 0 pipelines per runtime edit. |
| Does a package ship only what the game needs? | Yes for materials: programs once, bindings per material, no compiler sources, unused programs dropped. Assets are still included by folder, not by reachability (deliberately: dynamically referenced assets must not be stripped). |
| Can a packaged game compile shaders? | No. The game links no glslang; missing or stale data is a logged error and a visible fallback. |

## 4. What stayed out, deliberately

- **Spectra and Canvas compilers.** Only compatibility profiles are prepared. Standard Performance needed no compiler of its own: since Multi-Renderer 1.0 it draws the same cooked programs as Standard Fidelity.
- **Pipeline preparation before first draw.** Measured in A4.8 (packaged: 30 program pipeline sets in 23–24 ms on frame 1 with a warm driver cache; editor cold driver compile 465 ms per new program in A4.7). Needs a scene-level inventory of (program, render state); separate milestone.
- **Mesh attribute verification.** Mesh compatibility stays Unverified until mesh cooking records attribute presence.
- **Reachability-based asset packaging.** Rejected for A4: dynamic references (scripts, plugins) make startup-scene reachability unsafe.
- **Shader language migration.** Out of scope; GLSL + glslang stays.

## 5. Risks carried forward

| Risk | Impact | Mitigation in place | Next step |
|---|---|---|---|
| AMD/Intel untested | Driver differences in SPIR-V, pipeline cache, descriptor limits | Contract v1 is capability-driven; device pipeline cache keyed by vendor/device/UUID | Release gate: run the A4.8 battery on both |
| First-draw pipeline creation | Hitch on first sight of a new program, worst with a cold driver cache | Persistent pipeline cache; creation logged with frame number | Load-time preparation milestone |
| Compiler identity bump makes all editor programs stale once | One recompile per program on next save or package | Cook reports it once (20 listed + summary) and compiles once per program | none; intended |
| Skinned meshes ignore graph programs | Graph look missing on characters | Logged once per material | Skinned graph permutation when needed |
| Incremental packaging is slower than clean for large projects | Packaging time | Pre-existing (`SameFile` byte comparison); cook itself is incremental | Compare by size/time stamp or hash cache |

## 6. Baseline

A4.8 is the new performance and visual baseline: [A4_8_REPORT.md](A4_8_REPORT.md) section 6 (frame times), section 7 (captures), and `build/rendering-baseline/a48/` locally.
