#pragma once

#include "MaterialGraph.h"
#include "../Gfx/RenderTypes.h"

#include <string>

namespace MaterialEditor {

bool EvaluateGraph(const Graph& graph, RenderMaterial& outMaterial, std::string& outErrorMessage);

/// True when evaluating the graph into the fixed material fields would change how it looks, so it must be drawn
/// with its own compiled shader (MaterialShaderCompiler.h).
bool GraphNeedsCompiledShader(const Graph& graph);

/// Names of the rendered fields that differ between two materials, space separated; empty when they render the same.
std::string DescribeRenderedDifferences(const RenderMaterial& expected, const RenderMaterial& actual);

} // namespace MaterialEditor
