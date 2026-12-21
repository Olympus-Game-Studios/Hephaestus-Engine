# Spectra feasibility and experiments

Build a native Vulkan integrator over shared geometry and surface semantics. Reference is the measurement instrument. Real-Time is a separate performance program and may remain experimental even after Reference ships. See [research](EXTERNAL_RENDERING_RESEARCH.md) for algorithms and [RayEngine](RAYENGINE_TECHNICAL_REVIEW.md) for portability traps.

## Ray service

Extend the existing ProbeRayTracer path behind a service only after matching current probe and shadow results. Negotiate bufferDeviceAddress, accelerationStructure, rayQuery and extension dependencies as VulkanDevice already begins to do. Check AS limits, scratch alignment, format and queue support. Request rayTracingPipeline and its dependencies separately only for an experiment. Inline compute queries avoid shader binding table setup. Compare divergence, register pressure, occupancy and stack limits against trace pipelines before adopting either broadly.

- Key static BLAS by mesh generation, LOD, geometry ranges, opacity flags and build policy. Batch builds, compact stable geometry only if savings repay copy and peak residency. Retain source and old addresses until consumers finish. Pin per-frame TLAS instance remaps. Distinguish rigid transform updates from topology changes.
- For skinned geometry, compute current and previous positions once per pose where profitable. Use build-input-capable buffers. Permit updates only with original update flags and valid unchanged structural constraints. Rebuild on topology changes or measured traversal deterioration. Bounds, mirrored transforms, camera-relative coordinates and alpha-tested candidates need explicit tests.
- Synchronize transfer/deformation writes to build reads, BLAS writes to TLAS reads, TLAS writes to shader AS reads, and shader writes to reconstruction. Serialize scratch reuse or allocate disjoint aligned ranges. On eviction remove instances before retiring geometry. Preserve offscreen emitters and reflectors. Report incomplete scenes during streaming. Never accumulate missing geometry into a final shot.
- Hybrid Fidelity first compares one ray-shadow or reflection substitution against map/probe output. Use distance, roughness and resolution budgets. Check offscreen misses and fall back without double contribution. Share AS only for matching masks and geometry. Keep the no-RT path compilable.

## Reference estimator

1. Freeze snapshot, camera, shutter sample, materials, light distribution and integrator revision. Seed independent pixel/sample dimensions. Generate primary rays with explicit lens and shutter settings. Intersect, evaluate coverage, orient geometric and shading normals, then evaluate emission or environment on escape.
2. Draw a light and point with a known selection probability. Include triangle area, transformed area, environment solid angle and the area-to-direction Jacobian. For a non-delta connection evaluate visibility, BSDF, cosine and emitted radiance divided by the full directional density. Combine with BSDF-sampled emitter hits using the power heuristic, with weights p²/(p²+q²) for equal counts. Handle delta lights and specular chains separately.
3. Continue with throughput multiplied by BSDF times absolute cosine over sampling PDF. Apply compensated Russian roulette after initial bounces. Track relative IOR and medium transitions. Offset rays robustly. Diagnose nonfinite values, severe shading-normal errors and missing PDFs. Label depth caps and firefly clamps as bias. Disable denoising and clamping for the reference comparison.
4. Accumulate linear radiance and variance with stable running statistics. Invalidate on transport, view, extent, pose or residency changes. Display-only exposure changes can reuse linear sums. Use fixed sample counts for comparisons. Adaptive stopping needs minimum samples, independent error checks and rare-event tests.
5. Output raw HDR, sample count, variance, albedo, normals, depth and IDs with seed and settings metadata. Tile with filter overlap. Checkpoint resumable batches by scene hash. Test diffuse boxes, furnace, inverse-square falloff, mirror, cutout, small emitter, dielectric slab and absorbing medium before more complex shots.

## Real-Time ladder

|Experiment|Additional state and expected value|Stop condition|
|---|---|---|
|Fresh low-sample paths|Bound bounces, measure rays and variance. Compare coherent megakernel to queued wavefront only if divergence dominates.|Cannot meet time even at minimum acceptable resolution and scene complexity. Keep hybrid.|
|Direct RIS then ReSTIR DI|For proposal q and scalar target t use t/q candidate weights, select proportional to weight and normalize by summed weights divided by candidate count and selected target. Store light ID, sample coordinates, weight, count and age. Reevaluate at receiver, validate visibility and remap moving lights.|Compare against fresh MIS. Reject persistent energy drift, disappearing lights or worse equal-time error. Simple independent normalization does not automatically apply to correlated reuse.|
|Temporal and spatial reuse|Reject out-of-bounds, disoccluded, incompatible depth, normal, roughness, material and pose. Cap stale influence, test thin surfaces and cuts. Track bias introduced by clipping and visibility shortcuts.|Reject trails, spatial leaks and scene-change lag. Keep a fresh-sample bypass.|
|Denoise and reconstruct|Split diffuse/specular radiance, hit distance, unjittered motion and confidence. Reproject moments, filter by variance and edges, then reconstruct once. Test reflection motion, transparent reactive masks and history reset on scale changes. Compare optional NRD adapter.|No gain over simpler filter after memory, dispatch and latency costs. Keep raw debug views.|
|GI or PT reuse|Prototype reconnectable indirect vertices before whole paths. Account for Jacobian, multiple proposals, correlations, visibility and non-reconnectable delta events.|Defer unless measured benefit exceeds added bandwidth and bias. Neural training and vendor-specific optimizations are independent decisions.|

Reserve frame budget for simulation, UI and present. Adjust sample rate, internal extent and optional bounces gradually. Memory scales with pixels times bytes per history times buffered copies, plus scene, AS and scratch. Never assume tensor operations, SER, micromaps, subgroup width or vendor extensions. Establish AMD, Intel and NVIDIA evidence separately.

## Offline progression

Start with stills and material previews. Follow with deterministic shot jobs, cancellation and frame resume. Bake cosine-weighted irradiance with chart padding and seam validation, directional probe coefficients, roughness-filtered cubemaps and optional AO with explicit distance. Separate static direct and indirect channels. Validate moving objects across probe cells. Later test homogeneous media against exponential attenuation, then heterogeneous tracking, volumetric shadows, atmosphere and moving water. Water requires consistent surface intersection, refraction, absorption and velocities. Difficult caustics may need other estimators. None is a prerequisite for a useful Reference milestone.
