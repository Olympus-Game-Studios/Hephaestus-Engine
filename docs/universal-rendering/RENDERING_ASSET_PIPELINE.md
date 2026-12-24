# Cook and distribution plan

[Current staging evidence](CURRENT_RENDERING_AUDIT.md). Preserve source assets and editor workflows. Derive target artifacts without requiring renderer suffixes in scene references.

~~~mermaid
flowchart LR
 A[Project scenes and explicit dynamic roots] --> I[AssetReferenceIndex and mounts]
 P[Profiles and fallback closure] --> R[Target requirements]
 I --> R
 R --> D[DerivedDataCache keys]
 D --> C[Shared products]
 D --> V[Selected shader and renderer products]
 C & V --> M[Sorted manifest with hashes]
 M --> S[PackageStager temporary output]
 S --> T[Verify dependencies and launch relocated player]
~~~

## Build closure

1. Resolve platform, configuration, allowed modes and fallback edges. Include engine defaults, plugin mounts, startup and streamed scenes, prefabs, slot defaults, scripts, UI, fonts, environments and bakes. Require declared roots or conservative directory inclusion for computed paths, DLC and mods. Do not strip an asset solely because no static reference was found. Record each inclusion reason.
2. Existing .heproject, .hpscene, .hpprefab, .hpcharacter, .hematerial and model-side .hpmesh settings remain authoritative. Index shared inputs once. Derive vertex streams, indices, bounds, LOD, skin/morph inputs and optional trace metadata. Preserve collision and navigation geometry consumers. Retain source model loading until replacements are proven. Never distribute raw device addresses as portable geometry.
3. Cook texture color space, swizzle, compression by supported formats, mip chains with alpha coverage, normal renormalization and residency metadata. Prepare linear HDR environments, diffuse irradiance, filtered specular levels and optional importance tables. Validate against current decode and SkyIrradiance with seam and rotated-environment fixtures. Distinguish generated products from source HDRIs.
4. Compile reachable material domains, passes, layout and capability families. Version a target index for per-variant blobs. Legacy .hemshader embeds both regular and ray-shadow SPIR-V. Execute a reader migration before stripping the second blob. Avoid copying unrestricted sidecars through the assets tree. Keep editor sources for regeneration outside Release. Fail on stale required output or missing approved fallback.
5. Extend DerivedDataCache with keys over canonical dependency content, settings, compiler and include hashes, target features, schema, plugin versions and toolchain. Sort outputs, normalize paths, isolate timestamps and sign only after reproducibility comparisons. A changed shared include invalidates dependents. A tint override should leave binaries unchanged. Compare clean and incremental manifests after deletion, rename and profile removal. Never publish partial results.
6. Produce portable PSO recipes from reachable layouts, render formats and state. Warm them asynchronously where supported. Local Vulkan pipeline cache data is disposable and matched to device, driver policy and pipelineCacheUUID. Reject incompatible blobs. Do not ship a single development-machine cache as universal acceleration.

## Distribution proof

|Build|Must include|Must exclude or justify|
|---|---|---|
|Canvas only|Sprite and tile shaders, required textures, output and UI|Mesh/probe/AS initialization, unused 3D binaries, RT libraries|
|Performance only|Forward variants, selected shadows, bakes, HUI and required content|Ray-query SPIR-V including sidecars, AS module, Spectra, unselected reconstructors and their weights|
|Fidelity with optional tracing|Regular fallback plus selected ray variants, compatible geometry and profile metadata|Unused reference integrator or offline tools|
|Multi-mode|Union of reachable variants, one copy per shared hash and optional runtime entries|Unselected SDK binaries, duplicate assets, editor-only modules|

Use CMake-selected player variants or separately staged optional runtime modules to remove linked implementation. File filtering alone cannot remove ProbeRayTracer from a common binary. Inspect linker maps, imports, runtime allocation logs and shader capabilities, including embedded artifacts. Match player variant to manifest at startup. A missing required fallback is a build error.

Development may include diagnostics, debug names and explicitly enabled automation. Release must work without SDK, compiler, source checkout or editor caches. Materials are cooked for Standard since A4.8 (each program once, per-material bindings, no compiler sources; [MATERIAL_COOKING_ARCHITECTURE.md](MATERIAL_COOKING_ARCHITECTURE.md)). Preserve existing authoring exclusions. Expanding them requires evidence from every runtime reader. Verify relocated Windows packages with tools/test_package_portability.ps1 after its prerequisites and test other platforms separately, including macOS bundle resources and signing. Keep legacy copying available until the generated manifest proves parity.
