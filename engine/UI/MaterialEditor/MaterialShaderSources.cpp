#include "MaterialShaderCompiler.h"

#include "../../Gfx/ShaderBinaries.h"

namespace MaterialEditor {

// In HephaestusEditorCore, not the compiler library: it finds the sources beside the running editor, while packaging
// passes the sources that ship with the runtime it packages.
std::filesystem::path FindMaterialShaderSourceDirectory() {
    const std::filesystem::path source = Hephaestus::ShaderDirectory() / "source";
    std::error_code ec;
    return std::filesystem::exists(source / "triangle.frag", ec) ? source : std::filesystem::path{};
}

} // namespace MaterialEditor
