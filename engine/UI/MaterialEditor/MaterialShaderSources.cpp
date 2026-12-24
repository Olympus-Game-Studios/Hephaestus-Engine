#include "MaterialShaderCompiler.h"

#include "../../Core/AppPaths.h"

#include <vector>

namespace MaterialEditor {

// In HephaestusEditorCore, not the compiler library: it finds the sources beside the running editor, while packaging
// passes the sources that ship with the runtime it packages.
std::filesystem::path FindMaterialShaderSourceDirectory() {
    const std::filesystem::path executable = Hephaestus::ExecutableDirectory();
    std::vector<std::filesystem::path> candidates;
    if (!executable.empty()) {
        candidates.push_back(executable / "shaders/source");
        candidates.push_back(executable.parent_path() / "shaders/source");
    }
    for (const char* relative : {"shaders/source", "build/Release/shaders/source"}) {
        candidates.emplace_back(relative);
    }
    for (const std::filesystem::path& candidate : candidates) {
        std::error_code ec;
        if (std::filesystem::exists(candidate / "triangle.frag", ec)) {
            return std::filesystem::absolute(candidate, ec);
        }
    }
    return {};
}

} // namespace MaterialEditor
