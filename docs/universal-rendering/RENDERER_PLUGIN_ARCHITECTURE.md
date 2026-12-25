# Renderer registration and lifetime

Use statically selectable official modules behind an internal registry. Keep the current renderer as the default factory. Compile out optional modules in minimal player variants. Dynamic third-party support follows a second working implementation and a demonstrated extension use case. A settings preset, cartoon BRDF or post filter usually needs only a material or feature extension. A voxel scene renderer may justify its own pipeline. VR changes view and presentation contracts. A software renderer needs a CPU output bridge. Do not advertise these last two until tested.

**A5.3:** the internal registry exists: `RegisteredRenderers()` and `CreateRenderer(id)` in `engine/Render/Renderer.h`, with Standard Fidelity as the default and only entry ([design](RENDERER_INTERFACE_ARCHITECTURE.md)). It is a static list compiled into the engine. There is no plugin-loaded renderer and no descriptor beyond the A4.6 `RendererProfile`.

**Multi-Renderer 1.0:** the list has two entries, `standard.fidelity` (default) and `standard.performance`, chosen at startup ([architecture](MULTI_RENDERER_ARCHITECTURE.md)). It is still internal, with no public ABI.

## Integrating Plugin System 1.0

Reuse plugin IDs, manifests, enablement, content mounts, settings, importer, validation, automation and material-node registrations from PluginAPI/PluginAPI.h and existing host services. Reuse Build/PackageStager.cpp runtime entries and content staging. The script-language packaging hook is a precedent for specialized tooling. It cannot initialize a graphics device. Keep HP_GetPluginExports and API 1 compatible. Do not make the game instantiate EditorPluginHost or load Qt.

~~~mermaid
stateDiagram-v2
 [*] --> Discovered
 Discovered --> Eligible: manifest and ABI validated
 Eligible --> Enabled: device plan accepted
 Enabled --> Ready: device resources created
 Ready --> Active: view targets bound
 Active --> Ready: retire view on resize
 Ready --> Enabled: drain and release
 Enabled --> Discovered: release device
 Discovered --> [*]: unload
~~~

## Proposed boundary

1. Read a declarative descriptor before device selection. Include stable ID, schema and ABI ranges, host and platform, required and preferred feature bundles, queue/format requirements, outputs, settings schema, dependency IDs, shader and cook contributions. Validate duplicate IDs, cycles, unsupported versions and missing runtime binaries before device creation. Never enable arbitrary extension strings without engine validation.
2. Resolve the chosen profile and permitted same-device switches. Union only required capabilities for this set. Select adapter and create device in the host. Validate actual enabled capabilities again. A module may decline with a structured reason. No implicit device recreation in a callback.
3. Register factories and scoped asset providers. Create device resources, then view resources. A view borrows a snapshot, bounded upload and descriptor services, target descriptions, command recording context and completion token. Plugins declare graph reads/writes, queue and final states. No private submit, present, destructive ownership of host handles or untracked background work.
4. Submit and retire centrally. On resize detach affected targets after completion. On unload stop jobs, cancel captures, unregister callbacks, drain GPU and worker references, release views, device children and provider objects, then unload. Roll back partial initialization in reverse order. After device loss abandon unusable work and reconstruct from CPU versions. Ordinary fallback cannot guarantee recovery from a native crash.
5. If externalized, negotiate a separate versioned C function table with size fields, opaque handles, explicit allocation/free pairing, thread rules, borrowed-pointer lifetime and error records. Do not expose STL, exceptions or EnTT across DLL boundaries. Trusted native code is not sandboxed. Development reload initially requires restart. Provide a sample unlit renderer, ABI mismatch fixture, disabled-plugin package and unload stress test before promising stability.

Editor descriptors populate settings, compatibility and debug views. Tooling registers deterministic cook inputs and outputs without needing live Qt. Runtime accepts only staged modules matching the build manifest. Missing optional feature disables its pass with diagnostics. Missing required renderer follows the validated fallback chain or stops before scene load.
