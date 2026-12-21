# Hephaestus rendering strategy

**Review proposal · 18 December 2026 · source baseline ea15a535da09dc57a0965d0d2e74e939a9df6058**

Approve a measurement and compatibility phase first. A shared authoring experience is feasible for defined surface operations and declared effect capabilities. Arbitrary shader code, identical lighting and seamless switching across incompatible devices cannot be guaranteed. The complete ambition spans engine, graphics, tools, content and QA work over multiple years. Reference rendering and a lighter raster path can each deliver value even if real-time path tracing never meets the target.

## What changes the decision

The editor and game already share a forward Vulkan frame renderer. It supports skinned geometry, probes, optional inline ray shadows, material graph compilation, post-processing and HUI. Preserve the device and swapchain lifecycle, asset identity, scene and animation systems, shader tools, plugin discovery and packaging services. The expensive changes are separating registry traversal from drawing, moving capabilities before device selection, expressing materials independently of a fragment entry point, and proving that unused resources disappear from both memory and packages.

|User-facing option|Engineering boundary|Proof required|
|---|---|---|
|Standard Fidelity|Migrate current raster path behind a stable façade|Matched host captures and frame times|
|Standard Performance|Different allocation and pass plan inside Standard|Measured savings and readable fallback lighting|
|Spectra Reference|Native progressive estimator on optional shared RT services|Convergence, analytic checks and reproducible raw output|
|Spectra Real-Time|Separate sampling, history and reconstruction strategy|Equal-time quality, motion stability and vendor budgets|
|Canvas|Optional standalone 2D module using shared output and uploads|No 3D dependency at startup or in minimal package|

Keep scene extraction, material semantics, Vulkan scheduling, AS policy, path estimation, profile resolution and cooking under engine ownership. Learn from RayEngine's capture workflow and GPU scene separation, PBRT's transport math, Blender's render jobs and published reservoir research. RayEngine's built-in neural denoising and supplied reconstruction adapters do not establish Vulkan parity. Consider OIDN offline first. Compare NRD and Slang in isolated trials only after their inputs and evaluation criteria exist. No SDK adoption is presumed.

## Review decisions

1. Approve the proposed family split and whether a near-term 2D title should advance Canvas.
2. Choose minimum supported hardware, representative project revisions and candidate release gates. Confirm whether projects may intentionally ship without a raster fallback.
3. Approve the portable shader guarantee and who may accept per-profile substitutions. Decide whether a restricted text frontend is needed before the graph migration is proven.
4. Approve startup selection first and controlled reinitialization later. Defer public renderer ABI commitments, seamless transitions and extra backends.
5. Authorize only R0 baseline collection and, separately, R1 telemetry if desired. Reserve SDK licensing, Reference investment, bake production and Real-Time funding for later evidence.

The smallest code change after baseline approval is a read-only device and per-frame report through existing statistics and capture paths. Record supported versus enabled features, selected shader path, CPU waits and nonblocking pass times in Qt and GLFW. Preserve image output and ordering. Use it to select the first extraction or resource-saving change.

## Reading order

- [Source audit](CURRENT_RENDERING_AUDIT.md), [external evidence](EXTERNAL_RENDERING_RESEARCH.md) and [RayEngine review](RAYENGINE_TECHNICAL_REVIEW.md)
- [Architecture](UNIVERSAL_RENDERING_ARCHITECTURE.md), [materials and shaders](UNIVERSAL_MATERIAL_AND_SHADER_SYSTEM.md) and [renderer extensions](RENDERER_PLUGIN_ARCHITECTURE.md)
- [Profiles and artist workflow](GRAPHICS_PROFILES_AND_SCALABILITY.md), [Spectra](SPECTRA_PATH_TRACING_ARCHITECTURE.md) and [asset distribution](RENDERING_ASSET_PIPELINE.md)
- [Validation](RENDERING_VALIDATION_AND_BENCHMARKS.md), [18 decisions](RENDERING_ARCHITECTURE_DECISIONS.md) and [R0–R14 roadmap](RENDERING_IMPLEMENTATION_ROADMAP.md)

Evidence is static source and documentation review. No engine changes, builds, runtime tests or performance measurements form part of this proposal.
