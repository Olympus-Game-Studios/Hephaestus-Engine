#include "ShaderBinaries.h"

#include <fstream>
#include <iostream>

#include "../Core/AppPaths.h"
#include "RenderProfiling.h"

namespace Hephaestus {

std::filesystem::path ShaderDirectory()
{
    static const std::filesystem::path directory = [] {
        const std::filesystem::path root = RuntimeResourceRoot();
        if (root.empty()) {
            std::cerr << "[Shaders] No compiled shaders beside the executable in " << ExecutableDirectory().string()
                      << '\n';
            return std::filesystem::path();
        }
        std::cout << "[Shaders] Loading compiled shaders from " << (root / "shaders").string() << '\n';
        return root / "shaders";
    }();
    return directory;
}

std::vector<char> ReadShaderBinary(const std::string& name)
{
    const std::filesystem::path directory = ShaderDirectory();
    if (directory.empty()) return {};
    const std::filesystem::path path = directory / name;
    std::ifstream file(path, std::ios::ate | std::ios::binary);
    if (!file.is_open()) {
        std::cerr << "[Shaders] Missing " << path.string() << '\n';
        return {};
    }
    std::vector<char> code(static_cast<size_t>(file.tellg()));
    file.seekg(0);
    file.read(code.data(), static_cast<std::streamsize>(code.size()));
    if (!file || code.empty() || code.size() % 4 != 0) {
        std::cerr << "[Shaders] Unreadable SPIR-V " << path.string() << '\n';
        return {};
    }
    return code;
}

VkShaderModule LoadShaderModule(VkDevice device, const std::string& name)
{
    const std::vector<char> code = ReadShaderBinary(name);
    if (code.empty()) return VK_NULL_HANDLE;
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = code.size();
    info.pCode = reinterpret_cast<const uint32_t*>(code.data());
    VkShaderModule module = VK_NULL_HANDLE;
    if (CreateShaderModuleCounted(device, &info, nullptr, &module) != VK_SUCCESS) return VK_NULL_HANDLE;
    return module;
}

} // namespace Hephaestus
