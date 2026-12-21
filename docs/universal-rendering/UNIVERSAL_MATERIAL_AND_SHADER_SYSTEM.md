# Authoring contract and shader migration

The guarantee applies to a declared set of operations, material domains and shipping profiles. The build must produce a valid implementation or an explicitly accepted substitute for every reachable combination. Unsupported native behavior must never silently change gameplay visibility.

~~~mermaid
flowchart LR
 G[Graph] --> I[Typed surface expressions]
 H[Restricted text functions] --> I
 A[Imported material] --> I
 P[Instance and runtime values] --> B[Parameter block]
 I --> V[Validate domains, purity and capabilities]
 V --> S[Surface and closure description]
 S --> R[Forward or G-buffer wrappers]
 S --> D[Coverage, ID, shadow and motion]
 S --> T[Hit evaluation, sampling and PDF]
 B --> R & D & T
 R & D & T --> C[SPIR-V, reflected layout and compatibility report]
~~~

## One semantic representation

Keep the editable graph and authored values authoritative. Lower graph nodes, imported defaults and a restricted text library to a versioned typed directed acyclic expression graph. Store source locations, units, color space, coordinate frame, precision, uniform/varying frequency, required attributes, texture semantics and operation capabilities. Evaluate constants and uniform work once per change. Reject cycles, recursion, unbounded loops, undeclared resources and side effects. Share common expressions and remove dead outputs per pass. Never attempt to recover portable intent from SPIR-V.

|Semantic group|Contract|Adaptation|
|---|---|---|
|Base reflectance, metal fraction, perceptual roughness, shading normal, AO|Linear reflectance, clamped ranges, named tangent basis and handedness. Define microfacet alpha once, preserve geometric normal separately.|AO applies to approximated indirect light only. Avoid multiplying traced visibility twice. Validate normal-map orientation.|
|Coverage, opacity, sidedness, emission|Separate binary cutoff, blended coverage and physical transmission. Emission is linear radiance with an explicit scale.|Extract a minimal coverage function. Preserve silhouettes in ID and shadow. Raster emission may need baked contribution or proxy lights.|
|Transmission, IOR, thickness, absorption|Thin sheet versus closed volume, relative boundary indices, metres and inverse metres. Reject negative extinction.|Use the same inputs for approximate tint and traced attenuation. Require a declared policy for open meshes.|
|Clear coat, anisotropy, subsurface|Layer weight and roughness, tangent direction, scattering color and scale. Model ID specifies allowed combinations.|Validate energy layering. Optional profiles may collapse lobes to fitted roughness or diffuse only with a visible warning.|
|Displacement and extension fields|Bounded object-space deformation with bounds, previous-time evaluation and geometry revision. Typed namespaced properties carry version and defaults.|Bake or evaluate before raster and AS builds. Parallax-only substitution changes silhouettes and needs approval.|

Use properties for authoring and a small, versioned closure set for evaluation. Begin with diffuse, GGX reflection, emission and coverage. Add dielectric transmission next. Each new lobe specifies evaluation, sampling, PDF in an agreed measure, delta flags, energy tests and approximations. Raster evaluates selected lights, tracing samples a mixture and evaluates the full mixture density. Avoid both a rigid endless parameter struct and an unrestricted runtime closure interpreter. Large graphs can use specialized raster functions and a bounded hit evaluator or material bins. Benchmark divergence, code size and texture indexing before choosing hit dispatch.

## Shader tiers

|Tier|Allowed operations|Failure policy|
|---|---|---|
|Universal surface|Pure math, interpolated attributes, transforms, declared textures, explicit LOD and engine sampling helper. Portable time must have previous-time semantics.|Compile every selected applicable path. Missing UVs or tangents require generated data or a reported fallback. A 3D volume is outside the sprite domain.|
|Universal effect|Named scene color, linear depth, motion, exposure and optional normals at a defined injection point. Fullscreen or bounded compute with declared resources and workgroup limits.|Require producer, resolution, format and access contract. Supply an alternative or omit only if marked optional. Copy or ping-pong scene color to avoid feedback.|
|Native renderer|Direct G-buffer access, arbitrary derivatives, custom lighting outside registered closures, inline ray queries, private buffers and custom passes.|Pin renderer/API/capability versions and require a portable substitute for other selected modes or reject the build.|

A generic texture helper uses raster gradients where available and explicit footprint from ray cones or differentials elsewhere. Expose explicit level for deterministic lookups. Raw dFdx/dFdy, screen neighbors and scene depth are undefined at arbitrary secondary hits. A specialized derivative alternative must provide a portable branch. Displacement needs actual geometry agreement, including motion, shadow and acceleration structures. A compute kernel can be portable as an effect only within a declared resource contract.

## Entry points and toolchain

- Forward consumes the full surface. Deferred encodes only representable lobes and routes exceptions through forward. Depth, masked shadow and entity ID compile the same coverage dependency slice. Velocity uses matching deformation and previous pose. Ray candidates test coverage before accepting a hit. Closest-hit or inline evaluation reconstructs barycentrics, UV, tangent and face orientation. Both Spectra modes use the same closure definitions. Previews compile the selected target with a fixed lighting rig.
- Retain GLSL, glslc and optional glslang initially. Extract generation from triangle.frag into reusable functions while retaining old wrappers. HLSL/DXC offers another SPIR-V frontend but adds binding and layout rules. Slang merits a controlled trial for capability checking and reflection. SPIR-V is a distribution target. Choose a new frontend only after comparing diagnostics, cross-platform install, compilation time, output parity and maintainability.
- Reflect descriptor sets, bindings, array bounds, block offsets, push constants, stage interfaces and vertex layouts from compiled artifacts. Compare against a versioned host manifest and device limits at cook time. Reject layout drift. Keep small static switches for topology, coverage and feature requirements. Parameter values, light counts and tint stay data. Track unique variants and bytes by target. Deduplicate identical outputs. Prewarm reachable pipelines.
- Preserve .hematerial, existing slot precedence and v1 .hemshader loading. Add optional versioned derived records with source, include and compiler hashes. No destructive resave. First compare legacy and new opaque outputs, then masked and skinned fixtures. A material instance references a parent plus typed overrides. Runtime creation selects cooked templates and binds values. New arbitrary code requires a development compiler and explicit recook for shipping. Swap successful reloads at a frame boundary and retire old pipelines on completion. Keep last-good preview on failure with a visible stale badge.

## Worked example

A window asset specifies closed glass, IOR 1.5, absorption per metre, thickness and roughness. Performance maps thickness to approximate transmitted tint, sorted blending and probe reflection. Fidelity samples resolved scene color with depth rejection and probe fallback, optionally replacing reflection with a ray. Spectra samples Fresnel reflection or refraction, handles total internal reflection and attenuates by actual path length. An artist can override tint or force a cheap thin sheet for one profile without forking the graph. A visibility-critical pane can forbid opaque substitutes.

Example diagnostic — Window / node 17 / scene-color lookup / Spectra secondary hit / no screen projection. Offer the physical transmission branch, show both previews and record approval by asset revision and profile. Missing required fallback is a cook error. A stale approval after graph edits returns to review.
