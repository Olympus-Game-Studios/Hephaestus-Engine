#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include <vulkan/vulkan.h>

namespace Hephaestus {

std::filesystem::path ShaderDirectory();

std::vector<char> ReadShaderBinary(const std::string& name);

VkShaderModule LoadShaderModule(VkDevice device, const std::string& name);

} // namespace Hephaestus
