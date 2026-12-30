# Material cooking architecture (A4.8)

How packaging turns a project's materials into what the packaged game draws: each compiled program once, every material as small bindings, nothing the game would have to compile. Report and measurements: [A4_8_REPORT.md](A4_8_REPORT.md). Related: [MATERIAL_PARAMETER_ARCHITECTURE.md](MATERIAL_PARAMETER_ARCHITECTURE.md), [UNIVERSAL_MATERIAL_GRAPH_ARCHITECTURE.md](UNIVERSAL_MATERIAL_GRAPH_ARCHITECTURE.md), [MATERIAL_COMPATIBILITY_ARCHITECTURE.md](MATERIAL_COMPATIBILITY_ARCHITECTURE.md), [RENDERING_ASSET_PIPELINE.md](RENDERING_ASSET_PIPELINE.md).

## 1. Where work happens

| Stage | Who | Work |
|---|---|---|
| Authoring | Editor (Material Editor save) | Generate the graph's GLSL, compile it with glslang, write `<material>.hemshader` beside the `.hematerial` (program and bindings in one file) |
| Packaging | `PackageStager::stage` → `CookMaterials` (BuildCore, also used by `HephaestusBuild.exe`) | Check every material's program against the current graph and engine shaders, compile what is missing or stale, write each program once, rewrite each `.hemshader` as bindings only |
| Packaged game | `EngineFrameRenderer::loadMaterialShaderProgram` | Read bindings and the program they name; build Vulkan pipelines on first draw (persistent pipeline cache) |

The game links no shader compiler: glslang, the GLSL generator and the engine's surface shader sources are packaging tools. `HephaestusStandardMaterialCompiler` (the generator plus glslang) is linked by EditorCore and BuildCore only; `HephaestusGame.exe` contains no glslang code. A Release package therefore can never compile a shader at runtime, silently or otherwise.

## 2. Cooked layout

```
<content>/
  assets/materials/Rock.hematerial        authored, unchanged (portable)
  assets/materials/Rock.hemshader         bindings: interface v2 header, texture paths, parameter values, hashes; no SPIR-V
  shaders/materials/<source16>-<surface16>.hemprogram   one per distinct program: raster + ray-traced SPIR-V
```

- A `.hemprogram` (magic `HEMP`, version 1) holds `sourceHash`, `surfaceHash`, `interfaceVersion` and both SPIR-V modules. Its name is its identity.
- A bindings-only `.hemshader` has empty SPIR-V; it is only valid at interface version ≥ 2 and only when the reader is given a program directory. An editor project never has one.
- Materials that share graph code share one program file however many parameter values they use (A4.7 split program from bindings; A4.8 makes the package use it).
- The `.hematerial` keeps its graph: it is the authored, renderer-neutral source and future renderers cook from it. The Standard program is a derived, Standard-only representation.

## 3. Cache key

A program is reused only when all of these match; each is folded into the two hashes in its name, or checked beside them.

| Input | Where it lives |
|---|---|
| Graph IR, static switches, constants, node set | the generated GLSL → `sourceHash` (runtime parameter values are not in it) |
| Shader source dependencies (`triangle.frag` and every include) | `surfaceHash` |
| Compiler version (`kStandardMaterialCompilerVersion`) and glslang version | prefixed into `surfaceHash` (`StandardMaterialCompilerIdentity()`) |
| Binding format | `interfaceVersion` (header) and program file version |
| Renderer target | `MaterialProgramsFor(renderers)` turns the package's renderers into the program kinds to cook. Both Standard renderers share one key space and one file per program; a renderer with other programs would need its own |
| Project configuration and capabilities | none affect Standard's program today; the material's compatibility evaluation (capabilities, policy) still runs in the game and reports |

Runtime parameter values, texture choices and render state are bindings and never enter the key, so editing them never compiles (test: parameter edit).

## 4. The cook

`CookMaterials(request)` runs inside staging over the staged copy of the content, so it never writes into project or plugin sources. It reads each material and editor program from the folder it was copied from (`MaterialCookRequest::sources`: project `assets` and plugin content), when that file has the staged copy's size: the bytes are the same, and on-access antivirus scans a just-copied file on its first open (measured ~1.7 ms a file; 19.2 s → 3.5 s for a no-compile cook of 5,054 materials).

For each `.hematerial` (sorted, so output is deterministic):

1. Lower it. Skip it if it has no graph or its graph needs no program (Standard's built-in surface draws it).
2. Regenerate the GLSL and hash it.
3. Find a program, first match wins:
   1. one this cook already wrote (dedup across materials);
   2. the editor's `.hemshader`, if its interface version, `sourceHash` and `surfaceHash` all match;
   3. the previous package's `.hemprogram` of the same name (incremental packaging, not with `--clean`);
   4. otherwise compile it.
4. Write the program once into `shaders/materials/`, then rewrite the material's `.hemshader` as bindings only.

Afterwards, every `.hemshader` no material needed (graph no longer needs one, material deleted) is removed from the package: the game would otherwise draw with it.

`shaders/source` (the engine's GLSL) is no longer copied into packages.

### Cases the cook cannot settle

| Situation | Development | Release |
|---|---|---|
| Graph cannot be regenerated (e.g. a plugin node this tool has not loaded) and the editor compiled a program | `MATERIAL_COOK_UNVERIFIED` warning; ships the editor's program | same |
| No compiler or no engine shader sources, editor program matches the graph | `MATERIAL_COOK_UNVERIFIED` warning; ships it | same |
| No compiler, editor program is stale | `MATERIAL_COOK_STALE_PROGRAM` warning; ships the stale one | error; material not cooked |
| No compiler, no editor program | `MATERIAL_COOK_FAILED` warning | error |
| Compile error | `MATERIAL_COOK_FAILED` warning | error |
| Two different programs with equal hashes | `MATERIAL_PROGRAM_HASH_COLLISION` warning; this one keeps its SPIR-V in its own `.hemshader` | same |
| Editor program out of date (cook compiled a fresh one) | `MATERIAL_SHADER_STALE` info, listed for 20 materials then one summary line | same |
| Write or traversal failure | error; staging fails | error |

Every problem names the material, the requirement, what was done instead and the corrective action. Release fails the build rather than shipping a material that would draw differently from the editor.

## 5. Permutations

Standard has, per graph program, exactly two compiled modules: raster (`triangle.frag` with the graph) and ray-traced (the same graph code for the RT hit path). Both are always cooked: RT availability is a device fact discovered at runtime, and the RT module is about the size of the raster one.

Render-state variants (opaque, two-sided, alpha blend, additive, alpha test) are **pipelines**, not shader permutations: they reuse the same modules and are built on first use per program. Skinned and wireframe draws, and shadow passes, use the standard surface and standard shadow shaders: there are no graph permutations for them, and a skinned mesh with a graph material logs once that it is drawn with the standard surface.

Permutations are therefore inventoried as: distinct programs = distinct (`sourceHash`, `surfaceHash`), reported in the cook summary as `N programs`. Duplicates (materials sharing graph code) cost one file.

Static switches are compile-time: each combination a material uses is a different `sourceHash`, cooked only if a material uses it. There is no combinatorial pre-generation.

## 6. Packaged runtime behaviour

| Case | Behaviour |
|---|---|
| Cooked program present | loaded once per program, shared by every binding (`GraphProgram` dedup by key and SPIR-V) |
| Program file missing | error log naming the material and file, "repackage the game"; drawn with the material's fallback: the diagnostic material when the author chose `diagnostic`, otherwise the standard surface (A5.1; before, always the standard surface) |
| Program from another engine version or malformed | error log "malformed or from another engine version"; the material's fallback, as above |
| Program does not match the material's hashes | error log "stale cooked data"; the material's fallback, as above |
| Bindings without a program directory | error; standard surface |
| Runtime-created material (code, no graph) | Standard surface parameters; nothing to cook |
| Runtime-generated graph that needs a program | no compiler in the game: compatibility evaluation reports `Fallback` with the graph-program requirement; standard surface |
| Custom shader (Material Editor override) | editor preview only; not packaged |
| Unsupported requirement | compatibility report (material, requirement, fallback, action); never a silent downgrade |
| Unknown extensions in a `.hematerial` | preserved as authored; packaging does not rewrite `.hematerial` files |

## 7. Pipelines

Graph pipelines (opaque, opaque two-sided, alpha blend, additive) are prepared before the frame that first draws them (A5.1, [pipeline preparation](PIPELINE_PREPARATION_ARCHITECTURE.md)): the packaged game builds every set its scene needs while loading the scene, in parallel, and logs

```
[EngineFrameRenderer] Prepared N material pipeline sets (scene load) in X ms on T threads (...)
```

A set still built at draw time is logged as unexpected (`Built material pipelines at draw time for <material> ...`) and counted in `pipelinesDrawTimeTotal`.

The persistent `VkPipelineCache` lives in user data, one per GPU and executable, and is validated by `pipelineCacheUUID`; it is a device cache and is never packaged (it is not portable across GPUs or drivers). `HEPHAESTUS_PIPELINE_CACHE=0` disables it for cold measurements.

Build time and runtime differ in what they can know: packaging knows every material a project ships, so it cooks programs (shader source to SPIR-V) for all of them; only the running game knows the GPU, driver and render passes, so driver pipelines are created at runtime, at scene load, from the cooked programs. A program missing or outdated at runtime is never compiled there (the game has no compiler); it takes the material's fallback above.

## 8. Incremental packaging and determinism

- The same inputs produce byte-identical programs and bindings (test: deterministic).
- An incremental package reuses the previous package's programs by name even when the editor files are missing (test: incremental).
- A parameter edit rewrites one material's bindings and compiles nothing; a constant edit compiles only the programs whose graph code changed; a changed shader include changes `surfaceHash` and recompiles every program, ignoring older cooked data (tests in `MaterialCookTests`).
- A compiler or format version change changes `surfaceHash` or the file version: everything recompiles once.

## 9. Future renderers

Since Multi-Renderer 1.0 the targets are the renderers the project allows ([cooking and packages](MULTI_RENDERER_ARCHITECTURE.md#cooking-and-packages)). Standard Fidelity and Standard Performance read the same `.hemprogram` files; a package for Performance alone leaves out the ray traced programs. Spectra and Canvas get their own key space and program directory when they exist; nothing is generated for them now. A material whose graph a future renderer cannot draw stays `Unverified` for it in compatibility, and its authored graph is still packaged, so a later cook can target it without re-authoring.
