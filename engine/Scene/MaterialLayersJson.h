#pragma once

#include "MaterialLayers.h"

#include <nlohmann/json.hpp>

/// Reads a material's "layers" array. Returns false with a message for a
/// malformed entry; `layers` then holds the layers read before it.
bool ParseMaterialLayers(const nlohmann::json& layersJson, std::vector<MaterialLayer>& layers, std::string& error);
/// A wave object ({"function", "base", "amplitude", "phase", "frequency"}) as layers write them.
bool ParseMaterialWave(const nlohmann::json& json, MaterialWave& wave);
nlohmann::json MaterialLayersToJson(const std::vector<MaterialLayer>& layers);
