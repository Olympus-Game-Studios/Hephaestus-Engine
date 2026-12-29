# AMD Compressonator's CMP_Core: CPU block-compression encoders (BC1-BC7, BC6H included), and the CPU-feature
# helpers it needs from cmp_math. Only these files are vendored (see README.hephaestus.md); the upstream build is
# not used. The editor and builds encode with it; games only call its decoders (for a GPU without BC sampling).
add_library(CMP_Core STATIC
    cmp_core/source/cmp_core.cpp
    cmp_core/shaders/bc1_encode_kernel.cpp
    cmp_core/shaders/bc2_encode_kernel.cpp
    cmp_core/shaders/bc3_encode_kernel.cpp
    cmp_core/shaders/bc4_encode_kernel.cpp
    cmp_core/shaders/bc5_encode_kernel.cpp
    cmp_core/shaders/bc6_encode_kernel.cpp
    cmp_core/shaders/bc7_encode_kernel.cpp
    cmp_math/cpu_extensions.cpp
    cmp_math/cmp_math_common.cpp
)
target_include_directories(CMP_Core PUBLIC cmp_core/shaders cmp_core/source cmp_math)
if (UNIX)
    target_compile_definitions(CMP_Core PRIVATE _LINUX ASPM_GPU)
endif()
if (MSVC)
    target_compile_options(CMP_Core PRIVATE /W0)
else()
    target_compile_options(CMP_Core PRIVATE -w)
endif()

# SIMD paths, chosen at run time from the CPU's features (the Deck's CPU has AVX2, not AVX-512).
add_library(CMP_Core_SSE STATIC cmp_core/source/core_simd_sse.cpp)
add_library(CMP_Core_AVX STATIC cmp_core/source/core_simd_avx.cpp)
add_library(CMP_Core_AVX512 STATIC cmp_core/source/core_simd_avx512.cpp)
foreach(simd CMP_Core_SSE CMP_Core_AVX CMP_Core_AVX512)
    target_include_directories(${simd} PRIVATE cmp_core/source cmp_core/shaders cmp_math)
    if (MSVC)
        target_compile_options(${simd} PRIVATE /W0)
    else()
        target_compile_options(${simd} PRIVATE -w)
    endif()
endforeach()
if (MSVC)
    target_compile_options(CMP_Core_AVX PRIVATE /arch:AVX2)
    target_compile_options(CMP_Core_AVX512 PRIVATE /arch:AVX512)
else()
    target_compile_options(CMP_Core_SSE PRIVATE -msse4.2)
    target_compile_options(CMP_Core_AVX PRIVATE -mavx2 -mfma)
    target_compile_options(CMP_Core_AVX512 PRIVATE -mavx512f -mavx512bw -mavx512dq -mavx512vl)
endif()
target_link_libraries(CMP_Core PRIVATE CMP_Core_SSE CMP_Core_AVX CMP_Core_AVX512)
