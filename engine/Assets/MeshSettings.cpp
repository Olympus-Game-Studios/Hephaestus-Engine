/**
 * @file MeshSettings.cpp
 * @brief A model's settings file (<model>.hpmesh beside it): the default material of each slot and its Optimise
 *        settings (automatic levels).
 */

#include "MeshSettings.h"
#include "AssetTypes.h"
#include "NativeAssets.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <fstream>

namespace Hephaestus::MeshSettings {

namespace {

nlohmann::json Load(const std::filesystem::path& model) {
    std::ifstream in(SidecarPath(model));
    if (!in) {
        return nlohmann::json::object();
    }
    nlohmann::json root = nlohmann::json::parse(in, nullptr, false);
    return root.is_object() ? root : nlohmann::json::object();
}

// Writes the whole file back, so a change to one part keeps the others.
bool Save(const std::filesystem::path& model, nlohmann::json root, std::string& outError) {
    root["schema"] = "HephaestusMesh";
    std::ofstream out(SidecarPath(model), std::ios::trunc);
    out << root.dump(2) << '\n';
    if (!out) {
        outError = "Could not write " + SidecarPath(model).string();
        return false;
    }
    return true;
}

} // namespace

std::filesystem::path SidecarPath(const std::filesystem::path& model) {
    // A native mesh asset holds its own settings; so does the one imported from a source model, when there is one.
    if (HasNativeExtension(model, NativeAssets::kMeshExtension)) return model;
    if (const std::filesystem::path native = NativeAssets::FindNativeAssetForSource(model); !native.empty()) return native;
    std::filesystem::path sidecar = model;
    sidecar += kExtension;
    return sidecar;
}

std::vector<std::string> LoadDefaultMaterials(const std::filesystem::path& model) {
    std::vector<std::string> materials;
    for (const nlohmann::json& entry : Load(model).value("appliedMaterialPaths", nlohmann::json::array())) {
        materials.push_back(entry.is_string() ? entry.get<std::string>() : std::string());
    }
    return materials;
}

bool SaveDefaultMaterials(const std::filesystem::path& model, const std::vector<std::string>& materials,
                          std::string& outError) {
    // appliedMaterialPaths is the key AssetReferenceIndex rewrites when a material is renamed or moved.
    nlohmann::json root = Load(model);
    root["appliedMaterialPaths"] = materials;
    return Save(model, std::move(root), outError);
}

MeshLodSettings LoadLodSettings(const std::filesystem::path& model) {
    MeshLodSettings settings;
    if (model.empty()) return settings;
    const nlohmann::json optimise = Load(model).value("optimise", nlohmann::json::object());
    if (!optimise.is_object()) return settings;
    settings.enabled = optimise.value("automaticLevels", settings.enabled);
    settings.reduction = std::clamp(optimise.value("reduction", settings.reduction), 0.1f, 0.9f);
    settings.maxLevels = std::clamp<uint32_t>(optimise.value("maxLevels", settings.maxLevels), 1u, 8u);
    settings.maxRelativeError = std::clamp(optimise.value("maxDeviation", settings.maxRelativeError), 0.001f, 0.25f);
    const std::string detail = optimise.value("surfaceDetail", std::string("auto"));
    settings.detail = detail == "on" ? MeshLodSettings::SurfaceDetail::On
                    : detail == "off" ? MeshLodSettings::SurfaceDetail::Off
                                      : MeshLodSettings::SurfaceDetail::Automatic;
    for (const nlohmann::json& slot : optimise.value("protectedMaterialSlots", nlohmann::json::array())) {
        if (slot.is_number_integer()) settings.protectedSlots.push_back(slot.get<int>());
    }
    std::sort(settings.protectedSlots.begin(), settings.protectedSlots.end());
    const uint32_t resolution = optimise.value("detailResolution", 0u);
    settings.detailResolution = resolution == 0 ? 0u : std::clamp<uint32_t>(resolution, 256u, 4096u);
    return settings;
}

bool SaveLodSettings(const std::filesystem::path& model, const MeshLodSettings& settings, std::string& outError) {
    const MeshLodSettings defaults;
    std::error_code ec;
    if (settings == defaults && !std::filesystem::exists(SidecarPath(model), ec)) return true;
    nlohmann::json root = Load(model);
    if (settings == defaults) {
        root.erase("optimise");
    } else {
        const auto tidy = [](float value) { return std::round(value * 1000.0) / 1000.0; }; // 0.35, not 0.3499999940395355
        root["optimise"] = {{"automaticLevels", settings.enabled},
                            {"reduction", tidy(settings.reduction)},
                            {"maxLevels", settings.maxLevels},
                            {"maxDeviation", tidy(settings.maxRelativeError)},
                            {"surfaceDetail", settings.detail == MeshLodSettings::SurfaceDetail::On    ? "on"
                                              : settings.detail == MeshLodSettings::SurfaceDetail::Off ? "off"
                                                                                                         : "auto"},
                            {"detailResolution", settings.detailResolution},
                            {"protectedMaterialSlots", settings.protectedSlots}};
    }
    return Save(model, std::move(root), outError);
}

} // namespace Hephaestus::MeshSettings
