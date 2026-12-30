# Where compiled shaders come from

Every engine program loads its SPIR-V from one folder, found from the location of the running executable and never
from the working directory. That covers the editor, the game, the launcher, the tests and applications that link
`HephaestusFoundation`, such as the Modeler.

## The problem this replaced (found 2026-12-03)

- **Stale binaries were tracked.** The repository root held 32 tracked `shaders/*.spv` files from 2026-11-30, older
  than the shaders the build compiles.
- **The working directory decided which shaders loaded.** Each loader tried paths relative to it: `LoadSpvModule`
  tried `shaders/` before `../shaders/`, and the gizmo, HUI, probe, post and pipeline loaders had their own
  variations. Any program started from the repository root therefore drew with the stale files. Billboard icons
  were found the same way.
- **The effect was large.** Run from the root, 9 of 12 rendering regression cases differed by 13–25 dB.

## How shaders are found now

- **Build:**
  - The `Shaders` target compiles `shaders/*.vert|frag|comp` (and the `-DRAY_TRACED_SHADOWS` variant
    `triangle_rt.frag`) into `build/<config>/shaders`.
  - Each output depends on its source and the shared includes.
  - `HephaestusFoundation` depends on `Shaders`, so anything that links the renderer gets its shaders built
    first. The per-executable dependencies this replaced are gone.
- **Lookup:**
  - `RuntimeResourceRootFor(exeDir)` (`engine/Core/AppPaths.h`) returns the first of two folders whose `shaders/`
    holds at least one `.spv`:
    1. the executable's resource root (its own folder; `Contents/Resources` in a macOS bundle);
    2. the folder above it, which is where `build/<config>/tests/*.exe` finds `build/<config>/shaders`.
  - `RuntimeResourceRoot()` caches that answer for the running executable.
- **Loading:**
  - `ShaderDirectory()`, `ReadShaderBinary(name)` and `LoadShaderModule(device, name)`
    (`engine/Gfx/ShaderBinaries.h`, Foundation) are the only shader loaders.
  - They log the folder once.
  - A missing file, or one whose size is not a multiple of 4, returns nothing and is logged. Loaders that cannot
    work without their shader (gizmos, the main pipeline) throw.
- **Other paths:** billboard icons and material shader sources (`shaders/source`) resolve against the same root.

## Repository and packaging

- **Repository:** the 32 tracked `.spv` files are deleted, and `/shaders/*.spv` is ignored.
- **Packaging:** `PackageStager`, `RuntimeLocator`, `tools/create_release_package.ps1` and CI already copied shaders
  from the build output, never from the source tree. The `install()` rule that copied source-tree `.spv` files is
  removed.

## Checked

`ShaderResolutionTests` (ctest `ShaderResolution`) checks three things:
- **Layouts:** an executable's own `shaders/` is preferred, one folder below the runtime root resolves to it, and a
  folder with GLSL only, or no folder, resolves to nothing.
- **Working directory:** the test moves into a decoy folder filled with stale `.spv` files at `shaders/` and
  `build/<config>/shaders`. It then checks that `ShaderDirectory()` still points beside the executable, that the
  bytes loaded are the build's `shadowmap.vert.spv`, and that they start with the SPIR-V magic number.
- **Source scan:** no `.cpp` or `.h` under `engine`, `Plugins` or `editor` (tests excepted) names a `shaders/` or
  `editor/` path built from a relative string.

Verified by hand:
- `RenderRegressionTests` passes 16 of 16 bit-identically when started from the repository root, from `C:\`, from
  the decoy folder and from `build/Release` through ctest.
- The Modeler, which builds the engine as a subproject, gets `shaders/` beside `HephaestusModeler.exe`.
