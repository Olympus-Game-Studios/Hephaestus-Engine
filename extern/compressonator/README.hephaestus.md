# CMP_Core in Hephaestus

AMD Compressonator's CMP_Core, the CPU block-compression library, vendored in part.

- **Upstream:** https://github.com/GPUOpen-Tools/compressonator
- **Revision:** commit `095a143ad8cfbf9ed5afa4ea63c735bfd0fd04dd`
- **Licence:** MIT (`LICENSE.txt`). It is also listed in the repository's `THIRD_PARTY_NOTICES.md`, which every
  package carries as `ThirdPartyNotices.txt`.

## What it is used for

- **Encoding.** `engine/Assets/TextureBuild.cpp` (the `HephaestusTextureBuild` library) prepares textures as BC7,
  BC5, BC4 and BC6H. This happens in the editor (in the background, into the project's derived data) and when a game
  is packaged from the editor.
- **Decoding.** `engine/Assets/TextureFormat.cpp` (runtime) decodes a prepared texture back to RGBA8 or RGBA16F, but
  only on a GPU that cannot sample block-compressed formats.

The packaged game links the library for those decoders. It never compresses anything.

## What is kept

Only what CMP_Core needs to build:

- `cmp_core/source`: the API (`cmp_core.h`, `cmp_core.cpp`) and the SSE4, AVX2 and AVX-512 paths, chosen at run time
  from the CPU.
- `cmp_core/shaders`: the BC1 to BC7 kernels and their common headers (compiled as C++).
- `cmp_math`: CPU feature detection and the math helpers the kernels include.
- `LICENSE.txt`

The upstream CMake files, the command-line tools, the GPU compute paths, the framework and the samples are left
out. `CMakeLists.txt` here is our own. It builds `CMP_Core`, plus one static library for each SIMD path compiled with
that path's instruction-set flags.

## Platforms

- **Windows x64 (MSVC):** built and tested (`TextureBuildTests`, editor, packaged game).
- **Linux x86-64 (GCC/Clang):** builds with `_LINUX` and `ASPM_GPU` defined, as upstream's Linux build does. Check this
  on each upgrade.
- **macOS and other non-x86 CPUs:** not verified. CPU detection uses x86 CPUID, and the SIMD paths need x86
  instruction sets, so an ARM build needs those paths left out. Apple GPUs sample BC formats, so their decoders would not
  be needed there.

## Updating

1. Check out the new upstream revision and read its licence and release notes.
2. Copy over the same files listed above from `cmp_core/source`, `cmp_core/shaders` and `cmp_math`. Add a file only
   when the build needs it.
3. Update the revision here and in `THIRD_PARTY_NOTICES.md`.
4. Bump `kBuildVersion` in `engine/Assets/TextureFormat.cpp`, so derived data made by the old encoder is rebuilt.
5. Build on Windows and Linux. Run `TextureBuildTests`, which checks PSNR, normal angles and the HDR fallback per
   format. Then package a project and compare captures against the previous build.
