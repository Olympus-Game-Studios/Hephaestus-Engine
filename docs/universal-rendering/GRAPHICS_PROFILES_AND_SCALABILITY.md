# Profiles, switching and artist workflow

**Status:** this is the original proposal. What exists is described in [MULTI_RENDERER_ARCHITECTURE.md](MULTI_RENDERER_ARCHITECTURE.md): project configuration, quality profiles, startup selection and explicit fallback. Runtime renderer switching, budgets, reconstruction and frame generation below are not implemented.

A profile is project-owned data. Persist stable IDs and schema versions. Ship an allowlist, a default, explicit fallback edges, required features, allowed approximations and independent controls for renderer/mode, quality knobs, display extent, internal scale or dynamic range, AA, reconstruction, frame generation, HDR, latency, CPU/GPU budgets and memory ceiling. Only bind features that have a producer. A temporal upscaler may own AA. Reject accidental double jitter or double tone mapping. Report real and generated frame rates separately.

|Illustrative project choice|Renderer|Lighting policy|Fallback|
|---|---|---|---|
|Battery|Standard Performance|Baked probes and bounded direct|Safe raster|
|Balanced|Standard Fidelity|Maps and probes, optional ray shadows|Battery|
|Showcase|Spectra Real-Time|Traced direct and indirect with reconstruction|Balanced|
|Render shot|Spectra Reference|Progressive frozen shot|Fail explicitly for requested final output|

Safe raster is a validated minimum configuration of Performance where shipped. A Canvas-only title uses its own safe profile. No universal ladder or mandatory raster payload for a deliberately RT-only product.

## Resolver

Merge project defaults, platform constraints, recommendation, saved user choices and temporary command-line overrides in that order. Apply immutable shipping and hardware limits last. Probe adapters, surface support, queue capabilities, feature chains, limits, format support, memory budget when available and CPU worker capacity. Use conservative estimates where budget data is missing. Optional short benchmark should include representative draw, bandwidth and trace work, with consent for startup cost. Cache recommendation by adapter, driver and build. Never silently replace an explicit supported user setting.

Resolve an acyclic ordered chain with visited set. Test installed content, required features, enabled-device compatibility, memory including transition peak and mandatory material coverage. Downgrade permitted options before changing mode. Return requested and effective configurations plus reason codes. Persist a last-known-good choice only after successful presentation. Reset invalid settings after repeated startup failure. A strict command-line or offline job fails rather than changing its promised output.

~~~mermaid
flowchart TD
 A[Resolve requested profile] --> B{Shipped and supported}
 B -->|No| F[Next approved fallback or error]
 B -->|Yes| C{Device features enabled}
 C -->|Yes| D[Prepare compatible plan]
 C -->|No| E[Controlled device restart or defer]
 E --> D
 D --> G{First valid frame}
 G -->|Yes| H[Commit settings and retire old state]
 G -->|No| I[Restore previous plan or recreate safe device]
~~~

- **Startup first.** Resolve before logical device creation. A supported feature that was never enabled needs restart. Keep gameplay independent of renderer identity.
- **Controlled switch.** At a tick boundary freeze submission and input routing, show progress, preserve scene, scripts, animation clocks, physics, asset handles, logical UI tree and settings. Drain frames, uploads and readbacks. Keep compatible device assets only. Rebuild swapchain-dependent targets, descriptors, shader variants, PSOs and AS as needed. Reset exposure history where incompatible, velocity, jitter, reservoirs, denoiser, accumulation and stale picks. Reupload HUI fonts and textures after device replacement. Rebind clients by generation. Never restart Play to change quality. On failure recreate previous configuration from CPU state or offer restart.
- **Optional seamless.** Same enabled device, prewarmed pipelines, compatible surfaces and sufficient double residency only. Publish at a frame boundary. Use hysteresis and cooldown for dynamic scale. Prefer resolution and sample adjustments to frequent renderer changes.

## Artist journey

Project creation selects target hardware and shipping modes. Project Settings owns profile mapping and lighting policy. Editor preferences own viewport defaults. Viewport shows requested/effective mode, warnings, samples, ETA, memory, timing, reset reason and debug channels. A cheap working viewport can request a frozen Reference still without editing shipping settings. Start with sequential matched captures. Compare via wipe, side by side, luminance difference and memory/time reports with locked camera, pose, seed and exposure. Simultaneous instances require isolated history, target leases, cancellation and budget proof.

Material editor shows per-target coverage and substitution previews. Asset thumbnails use a named lighting rig and invalidate on dependency change. Character and animation editors share pose snapshots and scrub resets. Sequencer should evaluate a specific shot time, lock streaming, render samples, then advance. Build Settings lists closure size and errors per target. Runtime settings explain restart, unavailable controls and fallback. Automation reports the same effective configuration and captures as the UI.

## Lighting agreement

Define metres, candela for punctual intensity, lux for directional illuminance and linear radiance for emission/environment. Calibrate existing arbitrary values with versioned import adapters and matched images before changing defaults. Use a documented linear working gamut, texture decoding, exposure in stops, common display transform, SDR transfer and separately calibrated HDR output. Lock auto-exposure in comparisons. Composite UI with explicit display luminance.

Bake static indirect diffuse into lightmaps for UV-qualified meshes and irradiance probes for moving objects. Use reflection probes for offscreen specular. Preserve dynamic key lights and map shadows. Mark baked direct components so live light is counted once. Tag emissive gameplay cues for proxy lighting when unavailable. Validate stale bakes on changed geometry, lights, environment and material emission. Require a fallback bake or authored fill for GI-dependent interiors. Reference may produce these assets offline. A non-RT player consumes ordinary textures and probe coefficients. Use the [visibility gates](RENDERING_VALIDATION_AND_BENCHMARKS.md) instead of promising identical pixels.
