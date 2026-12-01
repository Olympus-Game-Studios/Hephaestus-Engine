# AMD FidelityFX (FSR 1 and FSR 3.1)

## Where it comes from

- `extern/FidelityFX-SDK` is a git submodule pinned at AMD's tag `v1.1.4`. Nothing inside it is modified; `git -C extern/FidelityFX-SDK status` is clean. Anyone who clones with `--recursive` (or runs `git submodule update --init`) gets the same files.
- FSR 1 is compiled into the engine from the SDK's header-only shader code (`sdk/include/FidelityFX/gpu/fsr1/ffx_fsr1.h`, included through `GLSLC_EXTRA_FLAGS` in `CMakeLists.txt`). It runs on every GPU.
- FSR 3.1 runs through AMD's signed runtime `extern/FidelityFX-SDK/PrebuiltSignedDLL/amd_fidelityfx_vk.dll`, used exactly as AMD ships it. The build copies it beside the editor and the game, and the package stager copies it into Windows packages. `engine/Gfx/FsrUpscaler.cpp` loads it with `LoadLibrary` and talks to it only through the public `ffx-api` headers.

## The crash when FSR 3.1 started

**Symptom.** Choosing FSR 3.1 crashed the game while the upscaling context was being created, before the first upscaled frame: an access violation with exception address `0x0`, that is, a call through a null function pointer. Found on the development machine's RTX 5090.

**Root cause.** AMD's Vulkan backend (built into the DLL; source in the SDK's Vulkan backend) takes the application's `vkDeviceProcAddr` and looks up every Vulkan function it needs through it. One of them is requested by its extension name, `vkGetBufferMemoryRequirements2KHR`. The engine creates a Vulkan 1.1+ device, where that function is core (`vkGetBufferMemoryRequirements2`) and `VK_KHR_get_memory_requirements2` is not enabled. The Vulkan loader then returns null for the KHR name, as the specification allows, and AMD's runtime calls the null pointer without checking it.

**Fix.** `FsrUpscaler.cpp` hands AMD's runtime its own `DeviceProcAddr` instead of the plain `vkGetDeviceProcAddr`. It asks for the requested name first, and if that is null and the name ends in `KHR`, it asks again for the core name without the suffix. On a 1.1+ device the core and KHR functions have the same signature and behaviour, so this is always safe. Nothing else changes, and no SDK or DLL file is patched.

**Related fixes found while bringing it up.**

- AMD's FSR 3.1 shaders use 16-bit floats and integers. `engine/Gfx/VulkanDevice.cpp` now enables `shaderFloat16` and `shaderInt16` when the GPU supports them; before that the validation layer reported every FSR 3.1 dispatch.
- The FSR 3.1 context is created the first time FSR 3.1 is used, not at start-up. If the DLL is missing or AMD's runtime fails to create it, FSR 3.1 is marked unavailable for the rest of the run, the engine's own upscaler is used instead and the log says why. Menus only offer upscalers that are available.

## How it was checked

- NVIDIA RTX 5090 and the AMD Radeon integrated GPU (picked with `HEPHAESTUS_GPU=1`): FSR 1 and FSR 3.1 both run in packaged games with `VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation`. On AMD the only messages left are format warnings from inside AMD's runtime.
- With `amd_fidelityfx_vk.dll` removed and ray tracing turned off (`HEPHAESTUS_DISABLE_RAY_TRACING=1`) on the AMD GPU, the game starts, logs `Engine (FSR 3.1 unavailable)`, draws with the engine's upscaler and has no validation errors; the graphics screen does not offer FSR 3.1.
- Not checked: Linux (the SDK's prebuilt runtime is Windows-only, so FSR 3.1 is unavailable there and the engine's upscaler is used), Steam Deck, Intel GPUs.

## Updating the SDK

Move the submodule to a new AMD tag, rebuild, and run a packaged game with FSR 3.1 under the validation layer. If a later runtime stops asking for KHR names the shim does nothing, so it can stay.
