#pragma once

#include "../../Assets/CompiledMaterialShader.h"
#include "../../Material/MaterialGraphIR.h"

#include <string>
#include <vector>

namespace MaterialEditor {

/// Textures a graph samples, read through MaterialUBO::graphTextureSlots (shaders/triangle.frag).
inline constexpr size_t kMaxGraphTextures = 16;

struct GeneratedSamplerBinding {
    std::string name;
    std::string resourcePath;
    bool linear = false; ///< sampled without sRGB decoding: typed data samples, or a texture node marked Linear
};

struct MaterialShaderGenerationResult {
    bool ok = true;
    std::string declarations;
    std::string body;
    std::vector<GeneratedSamplerBinding> samplers;
    /// Runtime parameters in block order: read from the material's parameter block (materialParameters), so their
    /// values are not part of the generated code. Static Switch parameters choose code and are not here.
    std::vector<Hephaestus::CompiledMaterialShader::Parameter> parameters;
    std::vector<std::string> diagnostics;
};

/// The Standard renderer's graph compiler: statements filling `surface` from the IR, run inside
/// evaluateSurfaceCoverage (shaders/material_surface.glsl). Fails when the IR does or it uses more than
/// kMaxGraphTextures textures. The code depends on the graph's structure, constants, static switches and parameter
/// layout, never on runtime parameter values or texture paths: materials differing only there share one program.
MaterialShaderGenerationResult GenerateMaterialShader(const MaterialGraphIR& ir);
/// LowerMaterialGraph, then the above.
MaterialShaderGenerationResult GenerateMaterialShader(const Graph& graph);

/// material_graph.glsl for a compiled material: the generated body wrapped in the surface functions.
std::string BuildMaterialGraphSource(const MaterialShaderGenerationResult& generated);

} // namespace MaterialEditor
