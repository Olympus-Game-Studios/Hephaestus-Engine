#include "PrefabComponentIO.h"

#include "MaterialLayersJson.h"
#include "Scene.h"
#include "../Assets/AssetPathPolicy.h"
#include "../Animation/Timeline.h"
#include "../Construction/ConstructionShape.h"
#include "../Scripting/LuaScriptComponent.h"
#include "../Scripting/ScriptComponent.h"

#include <algorithm>
#include <cstdio>
#include <iostream>
#include <cmath>
#include <iostream>
#include <sstream>
#include <unordered_set>

namespace PrefabComponentIO {
namespace {

bool ParseVec3(const JsonValue& value, Vec3& out) {
    if (!value.IsArray()) {
        return false;
    }
    const auto& arr = value.AsArray();
    if (arr.size() < 3) {
        return false;
    }
    if (!arr[0].IsNumber() || !arr[1].IsNumber() || !arr[2].IsNumber()) {
        return false;
    }
    out.x = static_cast<float>(arr[0].AsNumber());
    out.y = static_cast<float>(arr[1].AsNumber());
    out.z = static_cast<float>(arr[2].AsNumber());
    return true;
}

bool ParseBoolLike(const JsonValue& value, bool fallback) {
    if (value.IsBool()) {
        return value.AsBool();
    }
    if (value.IsNumber()) {
        return value.AsNumber() != 0.0;
    }
    return fallback;
}

std::vector<std::string> SplitPath(const std::string& path) {
    std::vector<std::string> parts;
    std::string current;
    current.reserve(path.size());
    for (char ch : path) {
        if (ch == '.') {
            if (!current.empty()) {
                parts.push_back(current);
                current.clear();
            }
        } else {
            current.push_back(ch);
        }
    }
    if (!current.empty()) {
        parts.push_back(current);
    }
    return parts;
}

void CaptureMeshRenderer(const MeshRendererComponent& mesh, JsonValue& data) {
    data = MakeObject();
    data.objectValue["visible"] = MakeBool(mesh.visible);
    data.objectValue["hideInGame"] = MakeBool(mesh.hideInGame);
    if (mesh.viewModel) {
        data.objectValue["viewModel"] = MakeBool(true);
    }
    if (mesh.drawOverWorld) {
        data.objectValue["drawOverWorld"] = MakeBool(true);
    }
    if (!mesh.castShadows) {
        data.objectValue["castShadows"] = MakeBool(false);
    }
    data.objectValue["showHiddenOutline"] = MakeBool(mesh.showHiddenOutline);
    if (!mesh.meshAssetPath.empty()) {
        data.objectValue["meshSource"] =
            MakeString(Hephaestus::AssetPathPolicy::ToPortableKey(std::filesystem::path{}, mesh.meshAssetPath));
    }
    data.objectValue["meshImported"] = MakeBool(mesh.meshImported);
    data.objectValue["backfaceCulling"] = MakeBool(mesh.backfaceCulling);
    data.objectValue["submeshCount"] = MakeNumber(mesh.submeshCount);
    JsonValue materials = MakeArray();
    for (const auto& path : mesh.appliedMaterialPaths) {
        materials.arrayValue.push_back(MakeString(path));
    }
    data.objectValue["appliedMaterialPaths"] = std::move(materials);
    JsonValue boundsObj = MakeObject();
    boundsObj.objectValue["min"] = MakeVec3(mesh.localBounds.min);
    boundsObj.objectValue["max"] = MakeVec3(mesh.localBounds.max);
    data.objectValue["localBounds"] = std::move(boundsObj);
}

void ApplyMeshRenderer(MeshRendererComponent& mesh, const JsonValue& data) {
    if (!data.IsObject()) {
        return;
    }
    if (const JsonValue* visibleValue = data.Find("visible")) {
        mesh.visible = ParseBoolLike(*visibleValue, mesh.visible);
    }
    if (const JsonValue* hideInGameValue = data.Find("hideInGame")) {
        mesh.hideInGame = ParseBoolLike(*hideInGameValue, mesh.hideInGame);
    }
    if (const JsonValue* viewModelValue = data.Find("viewModel")) {
        mesh.viewModel = ParseBoolLike(*viewModelValue, mesh.viewModel);
    }
    if (const JsonValue* drawOverWorldValue = data.Find("drawOverWorld")) {
        mesh.drawOverWorld = ParseBoolLike(*drawOverWorldValue, mesh.drawOverWorld);
    }
    if (const JsonValue* castShadowsValue = data.Find("castShadows")) {
        mesh.castShadows = ParseBoolLike(*castShadowsValue, mesh.castShadows);
    }
    if (const JsonValue* showHiddenOutlineValue = data.Find("showHiddenOutline")) {
        mesh.showHiddenOutline = ParseBoolLike(*showHiddenOutlineValue, mesh.showHiddenOutline);
    }
    if (const JsonValue* meshSourceValue = data.Find("meshSource")) {
        if (meshSourceValue->IsString()) {
            mesh.meshAssetPath = meshSourceValue->AsString();
        }
    }
    if (const JsonValue* meshImportedValue = data.Find("meshImported")) {
        mesh.meshImported = ParseBoolLike(*meshImportedValue, mesh.meshImported);
    }
    if (const JsonValue* backfaceValue = data.Find("backfaceCulling")) {
        mesh.backfaceCulling = ParseBoolLike(*backfaceValue, mesh.backfaceCulling);
    }
    if (const JsonValue* submeshValue = data.Find("submeshCount")) {
        if (submeshValue->IsNumber()) {
            mesh.submeshCount = static_cast<int>(submeshValue->AsNumber());
        }
    }
    if (const JsonValue* materialsValue = data.Find("appliedMaterialPaths")) {
        if (materialsValue->IsArray()) {
            mesh.appliedMaterialPaths.clear();
            for (const auto& entry : materialsValue->AsArray()) {
                if (entry.IsString()) {
                    mesh.appliedMaterialPaths.push_back(entry.AsString());
                }
            }
        }
    }
    if (const JsonValue* boundsObj = data.Find("localBounds")) {
        if (boundsObj->IsObject()) {
            if (const JsonValue* minValue = boundsObj->Find("min")) {
                ParseVec3(*minValue, mesh.localBounds.min);
            }
            if (const JsonValue* maxValue = boundsObj->Find("max")) {
                ParseVec3(*maxValue, mesh.localBounds.max);
            }
        }
    }
}

void CaptureMeshCollider(const MeshColliderComponent& collider, JsonValue& data) {
    data = MakeObject();
    data.objectValue["enabled"] = MakeBool(collider.enabled);
    data.objectValue["isStatic"] = MakeBool(collider.isStatic);
    data.objectValue["isTrigger"] = MakeBool(collider.isTrigger);
    data.objectValue["debugDraw"] = MakeBool(collider.debugDraw);
    data.objectValue["useComplexCollision"] = MakeBool(collider.useComplexCollision);
}

void ApplyMeshCollider(MeshColliderComponent& collider, const JsonValue& data) {
    if (!data.IsObject()) {
        return;
    }
    if (const JsonValue* enabledField = data.Find("enabled")) {
        collider.enabled = ParseBoolLike(*enabledField, collider.enabled);
    }
    if (const JsonValue* staticValue = data.Find("isStatic")) {
        collider.isStatic = ParseBoolLike(*staticValue, collider.isStatic);
    }
    if (const JsonValue* triggerValue = data.Find("isTrigger")) {
        collider.isTrigger = ParseBoolLike(*triggerValue, collider.isTrigger);
    }
    if (const JsonValue* debugValue = data.Find("debugDraw")) {
        collider.debugDraw = ParseBoolLike(*debugValue, collider.debugDraw);
    }
    if (const JsonValue* complexValue = data.Find("useComplexCollision")) {
        collider.useComplexCollision = ParseBoolLike(*complexValue, collider.useComplexCollision);
    }
}

void CapturePhysicsShape(const PhysicsShapeComponent& shape, JsonValue& data) {
    data = MakeObject();
    data.objectValue["type"] = MakeString(PhysicsShapeTypeToString(shape.type));
    data.objectValue["extents"] = MakeVec3(shape.extents);
    data.objectValue["radius"] = MakeNumber(shape.radius);
    data.objectValue["height"] = MakeNumber(shape.height);
    data.objectValue["offset"] = MakeVec3(shape.offset);
    if (!shape.points.empty()) {
        JsonValue points;
        points.type = JsonValue::Type::Array;
        for (const Vec3& point : shape.points) {
            points.arrayValue.push_back(MakeVec3(point));
        }
        data.objectValue["points"] = std::move(points);
    }
}

void ApplyPhysicsShape(PhysicsShapeComponent& shape, const JsonValue& data) {
    if (!data.IsObject()) {
        return;
    }
    if (const JsonValue* typeValue = data.Find("type")) {
        if (typeValue->IsString()) {
            shape.type = ParsePhysicsShapeType(typeValue->AsString());
        }
    }
    if (const JsonValue* extentsValue = data.Find("extents")) {
        ParseVec3(*extentsValue, shape.extents);
    }
    if (const JsonValue* radiusValue = data.Find("radius")) {
        if (radiusValue->IsNumber()) {
            shape.radius = static_cast<float>(radiusValue->AsNumber());
        }
    }
    if (const JsonValue* pointsValue = data.Find("points"); pointsValue && pointsValue->IsArray()) {
        shape.points.clear();
        for (const JsonValue& pointValue : pointsValue->AsArray()) {
            Vec3 point(0.0f, 0.0f, 0.0f);
            ParseVec3(pointValue, point);
            shape.points.push_back(point);
        }
    }
    if (const JsonValue* heightValue = data.Find("height")) {
        if (heightValue->IsNumber()) {
            shape.height = static_cast<float>(heightValue->AsNumber());
        }
    }
    if (const JsonValue* offsetValue = data.Find("offset")) {
        ParseVec3(*offsetValue, shape.offset);
    }
}

void CaptureRigidBody(const RigidBodyComponent& body, JsonValue& data) {
    data = MakeObject();
    data.objectValue["mass"] = MakeNumber(body.mass);
    data.objectValue["motion"] = MakeString(body.MotionTypeName());
    data.objectValue["layer"] = MakeNumber(body.layer);
    data.objectValue["isStatic"] = MakeBool(body.motion == RigidBodyMotion::Static);
    data.objectValue["isTrigger"] = MakeBool(body.isTrigger);
    data.objectValue["useGravity"] = MakeBool(body.useGravity);
    data.objectValue["freezeRotation"] = MakeBool(body.freezeRotation);
    data.objectValue["linearDamping"] = MakeNumber(body.linearDamping);
    data.objectValue["angularDamping"] = MakeNumber(body.angularDamping);
    data.objectValue["friction"] = MakeNumber(body.friction);
    data.objectValue["restitution"] = MakeNumber(body.restitution);
    data.objectValue["linearVelocity"] = MakeVec3(body.linearVelocity);
    data.objectValue["angularVelocity"] = MakeVec3(body.angularVelocity);
    data.objectValue["debugDraw"] = MakeBool(body.debugDraw);
}

void ApplyRigidBody(RigidBodyComponent& body, const JsonValue& data) {
    if (!data.IsObject()) {
        return;
    }
    if (const JsonValue* massValue = data.Find("mass")) {
        if (massValue->IsNumber()) {
            body.mass = static_cast<float>(massValue->AsNumber());
        }
    }
    if (const JsonValue* staticValue = data.Find("isStatic")) {
        body.isStatic = ParseBoolLike(*staticValue, body.isStatic);
    }
    bool motionExplicit = false;
    if (const JsonValue* motionValue = data.Find("motion")) {
        if (motionValue->IsString()) {
            const std::string& motionName = motionValue->AsString();
            if (motionName == "static") {
                body.motion = RigidBodyMotion::Static;
                motionExplicit = true;
            } else if (motionName == "kinematic") {
                body.motion = RigidBodyMotion::Kinematic;
                motionExplicit = true;
            } else if (motionName == "dynamic") {
                body.motion = RigidBodyMotion::Dynamic;
                motionExplicit = true;
            }
        }
    }
    if (const JsonValue* layerValue = data.Find("layer")) {
        if (layerValue->IsNumber()) {
            body.layer = static_cast<std::uint16_t>(std::max(0.0, layerValue->AsNumber()));
        }
    }
    if (const JsonValue* triggerValue = data.Find("isTrigger")) {
        body.isTrigger = ParseBoolLike(*triggerValue, body.isTrigger);
    }
    if (const JsonValue* gravityValue = data.Find("useGravity")) {
        body.useGravity = ParseBoolLike(*gravityValue, body.useGravity);
    }
    if (const JsonValue* freezeValue = data.Find("freezeRotation")) {
        body.freezeRotation = ParseBoolLike(*freezeValue, body.freezeRotation);
    }
    if (const JsonValue* linearDampingValue = data.Find("linearDamping")) {
        if (linearDampingValue->IsNumber()) {
            body.linearDamping = static_cast<float>(linearDampingValue->AsNumber());
        }
    }
    if (const JsonValue* angularDampingValue = data.Find("angularDamping")) {
        if (angularDampingValue->IsNumber()) {
            body.angularDamping = static_cast<float>(angularDampingValue->AsNumber());
        }
    }
    if (const JsonValue* frictionValue = data.Find("friction")) {
        if (frictionValue->IsNumber()) {
            body.friction = static_cast<float>(frictionValue->AsNumber());
        }
    }
    if (const JsonValue* restitutionValue = data.Find("restitution")) {
        if (restitutionValue->IsNumber()) {
            body.restitution = static_cast<float>(restitutionValue->AsNumber());
        }
    }
    if (const JsonValue* linearVelocityValue = data.Find("linearVelocity")) {
        ParseVec3(*linearVelocityValue, body.linearVelocity);
    }
    if (const JsonValue* angularVelocityValue = data.Find("angularVelocity")) {
        ParseVec3(*angularVelocityValue, body.angularVelocity);
    }
    if (const JsonValue* debugValue = data.Find("debugDraw")) {
        body.debugDraw = ParseBoolLike(*debugValue, body.debugDraw);
    }
    body.ApplyAuthoredMotion(motionExplicit);
}

void CaptureMaterial(const MaterialComponent& material, JsonValue& data) {
    data = MakeObject();
    data.objectValue["albedo"] = MakeVec3(material.albedo);
    data.objectValue["metallic"] = MakeNumber(material.metallic);
    data.objectValue["roughness"] = MakeNumber(material.roughness);
    data.objectValue["ao"] = MakeNumber(material.ao);
    data.objectValue["emissive"] = MakeVec3(material.emissive);
    data.objectValue["emissiveStrength"] = MakeNumber(material.emissiveStrength);
    data.objectValue["emissiveLight"] = MakeNumber(material.emissiveLight);
    data.objectValue["reflectionStrength"] = MakeNumber(material.reflectionStrength);
    data.objectValue["specular"] = MakeNumber(material.specular);
    data.objectValue["opacity"] = MakeNumber(material.opacity);
    data.objectValue["opacityMask"] = MakeNumber(material.opacityMask);
    data.objectValue["blendMode"] = MakeString(MaterialBlendModeName(material.blendMode));
    data.objectValue["albedoTexturePath"] = MakeString(material.albedoTexturePath);
    data.objectValue["useAlbedoTexture"] = MakeBool(material.useAlbedoTexture);
    data.objectValue["normalTexturePath"] = MakeString(material.normalTexturePath);
    data.objectValue["useNormalTexture"] = MakeBool(material.useNormalTexture);
    data.objectValue["roughnessTexturePath"] = MakeString(material.roughnessTexturePath);
    data.objectValue["useRoughnessTexture"] = MakeBool(material.useRoughnessTexture);
    data.objectValue["metallicTexturePath"] = MakeString(material.metallicTexturePath);
    data.objectValue["useMetallicTexture"] = MakeBool(material.useMetallicTexture);
    data.objectValue["aoTexturePath"] = MakeString(material.aoTexturePath);
    data.objectValue["useAoTexture"] = MakeBool(material.useAoTexture);
    if (material.roughnessChannel != 0) data.objectValue["roughnessChannel"] = MakeNumber(material.roughnessChannel);
    if (material.metallicChannel != 0) data.objectValue["metallicChannel"] = MakeNumber(material.metallicChannel);
    if (material.aoChannel != 0) data.objectValue["aoChannel"] = MakeNumber(material.aoChannel);
    if (material.refraction != 0.0f) data.objectValue["refraction"] = MakeNumber(material.refraction);
    if (material.useLightmap || !material.lightmapTexturePath.empty()) {
        data.objectValue["useLightmap"] = MakeBool(material.useLightmap);
        data.objectValue["lightmapTexturePath"] = MakeString(material.lightmapTexturePath);
    }
    if (!material.layers.empty()) data.objectValue["layers"] = MaterialLayersToJsonValue(material.layers);
    if (material.deformWave.function != MaterialWave::Function::None) {
        data.objectValue["deform"] = MaterialDeformToJsonValue(material.deformWave, material.deformSpread);
    }
    data.objectValue["useWorldAlignedTexture"] = MakeBool(material.useWorldAlignedTexture);
    data.objectValue["worldTextureScale"] = MakeNumber(material.worldTextureScale);
}

void ApplyMaterial(MaterialComponent& material, const JsonValue& data) {
    if (!data.IsObject()) {
        return;
    }
    if (const JsonValue* albedoValue = data.Find("albedo")) {
        ParseVec3(*albedoValue, material.albedo);
    }
    if (const JsonValue* metallicValue = data.Find("metallic")) {
        if (metallicValue->IsNumber()) {
            material.metallic = static_cast<float>(metallicValue->AsNumber());
        }
    }
    if (const JsonValue* roughnessValue = data.Find("roughness")) {
        if (roughnessValue->IsNumber()) {
            material.roughness = static_cast<float>(roughnessValue->AsNumber());
        }
    }
    if (const JsonValue* aoValue = data.Find("ao")) {
        if (aoValue->IsNumber()) {
            material.ao = static_cast<float>(aoValue->AsNumber());
        }
    }
    if (const JsonValue* emissiveValue = data.Find("emissive")) {
        ParseVec3(*emissiveValue, material.emissive);
    }
    if (const JsonValue* lightValue = data.Find("emissiveLight"); lightValue && lightValue->IsNumber()) {
        material.emissiveLight = static_cast<float>(lightValue->AsNumber());
    }
    if (const JsonValue* emissiveStrengthValue = data.Find("emissiveStrength")) {
        if (emissiveStrengthValue->IsNumber()) {
            material.emissiveStrength = static_cast<float>(emissiveStrengthValue->AsNumber());
        }
    }
    if (const JsonValue* reflectionValue = data.Find("reflectionStrength")) {
        if (reflectionValue->IsNumber()) {
            material.reflectionStrength = static_cast<float>(reflectionValue->AsNumber());
        }
    }
    if (const JsonValue* specularValue = data.Find("specular")) {
        if (specularValue->IsNumber()) {
            material.specular = static_cast<float>(specularValue->AsNumber());
        }
    }
    if (const JsonValue* maskValue = data.Find("opacityMask"); maskValue && maskValue->IsNumber()) {
        material.opacityMask = static_cast<float>(maskValue->AsNumber());
    }
    if (const JsonValue* blendValue = data.Find("blendMode"); blendValue && blendValue->IsString()) {
        material.blendMode = MaterialBlendModeFromName(blendValue->AsString());
    }
    if (const JsonValue* opacityValue = data.Find("opacity")) {
        if (opacityValue->IsNumber()) {
            material.opacity = static_cast<float>(opacityValue->AsNumber());
        }
    }
    if (const JsonValue* albedoTextureValue = data.Find("albedoTexturePath")) {
        if (albedoTextureValue->IsString()) {
            material.albedoTexturePath = albedoTextureValue->AsString();
        }
    }
    if (const JsonValue* useAlbedoValue = data.Find("useAlbedoTexture")) {
        material.useAlbedoTexture = ParseBoolLike(*useAlbedoValue, material.useAlbedoTexture);
    }
    if (const JsonValue* normalTextureValue = data.Find("normalTexturePath")) {
        if (normalTextureValue->IsString()) {
            material.normalTexturePath = normalTextureValue->AsString();
        }
    }
    if (const JsonValue* useNormalValue = data.Find("useNormalTexture")) {
        material.useNormalTexture = ParseBoolLike(*useNormalValue, material.useNormalTexture);
    }
    if (const JsonValue* roughnessTextureValue = data.Find("roughnessTexturePath")) {
        if (roughnessTextureValue->IsString()) {
            material.roughnessTexturePath = roughnessTextureValue->AsString();
        }
    }
    if (const JsonValue* useRoughnessValue = data.Find("useRoughnessTexture")) {
        material.useRoughnessTexture = ParseBoolLike(*useRoughnessValue, material.useRoughnessTexture);
    }
    if (const JsonValue* metallicTextureValue = data.Find("metallicTexturePath")) {
        if (metallicTextureValue->IsString()) {
            material.metallicTexturePath = metallicTextureValue->AsString();
        }
    }
    if (const JsonValue* useMetallicValue = data.Find("useMetallicTexture")) {
        material.useMetallicTexture = ParseBoolLike(*useMetallicValue, material.useMetallicTexture);
    }
    if (const JsonValue* aoTextureValue = data.Find("aoTexturePath")) {
        if (aoTextureValue->IsString()) {
            material.aoTexturePath = aoTextureValue->AsString();
        }
    }
    if (const JsonValue* useAoValue = data.Find("useAoTexture")) {
        material.useAoTexture = ParseBoolLike(*useAoValue, material.useAoTexture);
    }
    for (auto [key, channel] : {std::pair{"roughnessChannel", &material.roughnessChannel},
                                std::pair{"metallicChannel", &material.metallicChannel},
                                std::pair{"aoChannel", &material.aoChannel}}) {
        if (const JsonValue* value = data.Find(key); value && value->IsNumber()) {
            *channel = static_cast<uint32_t>(value->AsNumber()) & 3u;
        }
    }
    if (const JsonValue* value = data.Find("refraction"); value && value->IsNumber()) {
        material.refraction = static_cast<float>(value->AsNumber());
    }
    if (const JsonValue* value = data.Find("useLightmap")) {
        material.useLightmap = ParseBoolLike(*value, material.useLightmap);
    }
    if (const JsonValue* value = data.Find("lightmapTexturePath"); value && value->IsString()) {
        material.lightmapTexturePath = value->AsString();
    }
    if (const JsonValue* value = data.Find("layers")) {
        std::string layerError;
        if (!ParseMaterialLayers(*value, material.layers, layerError)) {
            material.layers.clear();
            std::cerr << "[PrefabComponentIO] Ignored a material's \"layers\": " << layerError << std::endl;
        }
    }
    if (const JsonValue* value = data.Find("deform")) {
        if (!ParseMaterialDeform(*value, material.deformWave, material.deformSpread)) {
            std::cerr << "[PrefabComponentIO] Ignored a material's \"deform\"" << std::endl;
        }
    }
    if (const JsonValue* worldAlignedValue = data.Find("useWorldAlignedTexture")) {
        material.useWorldAlignedTexture = ParseBoolLike(*worldAlignedValue, material.useWorldAlignedTexture);
    }
    if (const JsonValue* worldScaleValue = data.Find("worldTextureScale")) {
        if (worldScaleValue->IsNumber()) {
            material.worldTextureScale = static_cast<float>(worldScaleValue->AsNumber());
        }
    }
}

void CaptureLight(const LightComponent& light, JsonValue& data) {
    data = MakeObject();
    data.objectValue["type"] = MakeString(LightTypeToString(light.type));
    data.objectValue["enabled"] = MakeBool(light.enabled);
    data.objectValue["color"] = MakeVec3(light.color);
    data.objectValue["intensity"] = MakeNumber(light.intensity);
    data.objectValue["range"] = MakeNumber(light.range);
    data.objectValue["areaWidth"] = MakeNumber(light.areaWidth);
    data.objectValue["areaHeight"] = MakeNumber(light.areaHeight);
    data.objectValue["innerConeAngle"] = MakeNumber(light.innerConeAngle);
    data.objectValue["outerConeAngle"] = MakeNumber(light.outerConeAngle);
    data.objectValue["direction"] = MakeVec3(light.direction);
    data.objectValue["castShadows"] = MakeBool(light.castShadows);
    data.objectValue["shadowAutoFit"] = MakeBool(light.shadowAutoFit);
    data.objectValue["shadowBias"] = MakeNumber(light.shadowBias);
    data.objectValue["shadowNormalBias"] = MakeNumber(light.shadowNormalBias);
    data.objectValue["shadowStrength"] = MakeNumber(light.shadowStrength);
    data.objectValue["shadowDistance"] = MakeNumber(light.shadowDistance);
    data.objectValue["shadowExtent"] = MakeNumber(light.shadowExtent);
    data.objectValue["shadowMaxDistance"] = MakeNumber(light.shadowMaxDistance);
    data.objectValue["sunAngularDiameter"] = MakeNumber(light.sunAngularDiameter);
    data.objectValue["rayTracedShadows"] = MakeBool(light.rayTracedShadows);
    data.objectValue["shadowPriority"] = MakeNumber(static_cast<int>(light.shadowPriority));
}

void ApplyLight(LightComponent& light, const JsonValue& data) {
    if (!data.IsObject()) {
        return;
    }
    if (const JsonValue* typeValue = data.Find("type")) {
        if (typeValue->IsString()) {
            light.type = ParseLightType(typeValue->AsString());
        }
    }
    if (const JsonValue* enabledValue = data.Find("enabled")) {
        light.enabled = ParseBoolLike(*enabledValue, light.enabled);
    }
    if (const JsonValue* colorValue = data.Find("color")) {
        ParseVec3(*colorValue, light.color);
    }
    if (const JsonValue* intensityValue = data.Find("intensity")) {
        if (intensityValue->IsNumber()) {
            light.intensity = static_cast<float>(intensityValue->AsNumber());
        }
    }
    if (const JsonValue* rangeValue = data.Find("range")) {
        if (rangeValue->IsNumber()) {
            light.range = static_cast<float>(rangeValue->AsNumber());
        }
    }
    if (const JsonValue* w = data.Find("areaWidth"); w && w->IsNumber()) light.areaWidth = std::max(0.01f, static_cast<float>(w->AsNumber()));
    if (const JsonValue* h = data.Find("areaHeight"); h && h->IsNumber()) light.areaHeight = std::max(0.01f, static_cast<float>(h->AsNumber()));
    if (const JsonValue* innerValue = data.Find("innerConeAngle")) {
        if (innerValue->IsNumber()) {
            light.innerConeAngle = static_cast<float>(innerValue->AsNumber());
        }
    }
    if (const JsonValue* outerValue = data.Find("outerConeAngle")) {
        if (outerValue->IsNumber()) {
            light.outerConeAngle = static_cast<float>(outerValue->AsNumber());
        }
    }
    if (const JsonValue* directionValue = data.Find("direction")) {
        ParseVec3(*directionValue, light.direction);
    }
    if (const JsonValue* shadowsValue = data.Find("castShadows")) {
        light.castShadows = ParseBoolLike(*shadowsValue, light.castShadows);
    }
    if (const JsonValue* autoFitValue = data.Find("shadowAutoFit")) {
        light.shadowAutoFit = ParseBoolLike(*autoFitValue, light.shadowAutoFit);
    }
    if (const JsonValue* biasValue = data.Find("shadowBias")) {
        if (biasValue->IsNumber()) {
            light.shadowBias = static_cast<float>(biasValue->AsNumber());
        }
    }
    if (const JsonValue* normalBiasValue = data.Find("shadowNormalBias")) {
        if (normalBiasValue->IsNumber()) {
            light.shadowNormalBias = static_cast<float>(normalBiasValue->AsNumber());
        }
    }
    if (const JsonValue* strengthValue = data.Find("shadowStrength")) {
        if (strengthValue->IsNumber()) {
            light.shadowStrength = static_cast<float>(strengthValue->AsNumber());
        }
    }
    if (const JsonValue* distanceValue = data.Find("shadowDistance")) {
        if (distanceValue->IsNumber()) {
            light.shadowDistance = static_cast<float>(distanceValue->AsNumber());
        }
    }
    if (const JsonValue* extentValue = data.Find("shadowExtent")) {
        if (extentValue->IsNumber()) {
            light.shadowExtent = static_cast<float>(extentValue->AsNumber());
        }
    }
    if (const JsonValue* maxDistValue = data.Find("shadowMaxDistance")) {
        if (maxDistValue->IsNumber()) {
            light.shadowMaxDistance = static_cast<float>(maxDistValue->AsNumber());
        }
    }
    if (const JsonValue* sunSizeValue = data.Find("sunAngularDiameter")) {
        if (sunSizeValue->IsNumber()) {
            light.sunAngularDiameter = static_cast<float>(sunSizeValue->AsNumber());
        }
    }
    if (const JsonValue* rayTracedValue = data.Find("rayTracedShadows")) {
        light.rayTracedShadows = ParseBoolLike(*rayTracedValue, light.rayTracedShadows);
    }
    if (const JsonValue* priorityValue = data.Find("shadowPriority"); priorityValue && priorityValue->IsNumber()) {
        light.shadowPriority = static_cast<LightComponent::ShadowPriority>(
            std::clamp(static_cast<int>(priorityValue->AsNumber()), -1, 2));
    }
}

void CaptureCamera(const CameraComponent& camera, JsonValue& data) {
    data = MakeObject();
    data.objectValue["fov"] = MakeNumber(camera.fov);
    data.objectValue["nearPlane"] = MakeNumber(camera.nearPlane);
    data.objectValue["farPlane"] = MakeNumber(camera.farPlane);
    if (camera.viewModelFov > 0.0f) {
        data.objectValue["viewModelFov"] = MakeNumber(camera.viewModelFov);
    }
    data.objectValue["projection"] = MakeString(CameraProjectionToString(camera.projection));
    data.objectValue["isActive"] = MakeBool(camera.isActive);
    data.objectValue["isPrimary"] = MakeBool(camera.isPrimary || camera.isActive);
    data.objectValue["showEditorMesh"] = MakeBool(camera.showEditorMesh);
    if (camera.physical) {
        data.objectValue["physical"] = MakeBool(true);
        data.objectValue["focalLengthMm"] = MakeNumber(camera.focalLengthMm);
        data.objectValue["sensorWidthMm"] = MakeNumber(camera.sensorWidthMm);
        data.objectValue["sensorHeightMm"] = MakeNumber(camera.sensorHeightMm);
        data.objectValue["aperture"] = MakeNumber(camera.aperture);
        data.objectValue["focusDistance"] = MakeNumber(camera.focusDistance);
        data.objectValue["shutterAngle"] = MakeNumber(camera.shutterAngle);
        data.objectValue["depthOfField"] = MakeBool(camera.depthOfField);
        data.objectValue["motionBlur"] = MakeBool(camera.motionBlur);
    }
}

void ApplyCamera(CameraComponent& camera, const JsonValue& data) {
    if (!data.IsObject()) {
        return;
    }
    if (const JsonValue* fovValue = data.Find("fov")) {
        if (fovValue->IsNumber()) {
            camera.fov = static_cast<float>(fovValue->AsNumber());
        }
    }
    if (const JsonValue* nearValue = data.Find("nearPlane")) {
        if (nearValue->IsNumber()) {
            camera.nearPlane = static_cast<float>(nearValue->AsNumber());
        }
    }
    if (const JsonValue* farValue = data.Find("farPlane")) {
        if (farValue->IsNumber()) {
            camera.farPlane = static_cast<float>(farValue->AsNumber());
        }
    }
    if (const JsonValue* viewModelFovValue = data.Find("viewModelFov")) {
        if (viewModelFovValue->IsNumber()) {
            camera.viewModelFov = static_cast<float>(viewModelFovValue->AsNumber());
        }
    }
    if (const JsonValue* projectionValue = data.Find("projection")) {
        if (projectionValue->IsString()) {
            camera.projection = ParseCameraProjection(projectionValue->AsString());
        }
    }
    if (const JsonValue* activeValue = data.Find("isActive")) {
        camera.isActive = ParseBoolLike(*activeValue, camera.isActive);
    }
    if (const JsonValue* primaryValue = data.Find("isPrimary")) {
        camera.isPrimary = ParseBoolLike(*primaryValue, camera.isPrimary);
        if (!data.Find("isActive") && camera.isPrimary) {
            camera.isActive = true;
        }
    }
    if (const JsonValue* showMeshValue = data.Find("showEditorMesh")) {
        camera.showEditorMesh = ParseBoolLike(*showMeshValue, camera.showEditorMesh);
    }
    if (const JsonValue* v = data.Find("physical")) camera.physical = ParseBoolLike(*v, camera.physical);
    if (const JsonValue* v = data.Find("depthOfField")) camera.depthOfField = ParseBoolLike(*v, camera.depthOfField);
    if (const JsonValue* v = data.Find("motionBlur")) camera.motionBlur = ParseBoolLike(*v, camera.motionBlur);
    for (auto [key, field] : {std::pair{"focalLengthMm", &CameraComponent::focalLengthMm}, std::pair{"sensorWidthMm", &CameraComponent::sensorWidthMm},
                              std::pair{"sensorHeightMm", &CameraComponent::sensorHeightMm}, std::pair{"aperture", &CameraComponent::aperture},
                              std::pair{"focusDistance", &CameraComponent::focusDistance}, std::pair{"shutterAngle", &CameraComponent::shutterAngle}}) {
        if (const JsonValue* v = data.Find(key); v && v->IsNumber()) camera.*field = static_cast<float>(v->AsNumber());
    }
}

void CaptureLuaScript(const LuaScriptComponent& lua, JsonValue& data) {
    data = MakeObject();
    if (!lua.scriptPath.empty()) {
        data.objectValue["path"] = MakeString(lua.scriptPath);
    }
    if (!lua.scriptSource.empty()) {
        data.objectValue["source"] = MakeString(lua.scriptSource);
    }
    data.objectValue["enabled"] = MakeBool(lua.enabled);
    JsonValue vars = MakeObject();
    for (const auto& [key, value] : lua.variables) {
        vars.objectValue.emplace(key, PropertyToJson(value));
    }
    data.objectValue["variables"] = std::move(vars);
    JsonValue authored = MakeArray();
    std::vector<std::string> authoredNames(
        lua.authoredVariables.begin(), lua.authoredVariables.end());
    std::sort(authoredNames.begin(), authoredNames.end());
    for (const std::string& name : authoredNames) {
        authored.arrayValue.push_back(MakeString(name));
    }
    data.objectValue["authoredVariables"] = std::move(authored);
}

void ApplyLuaScript(LuaScriptComponent& lua, const JsonValue& data, bool enabled) {
    lua.enabled = enabled;
    if (!data.IsObject()) {
        return;
    }
    if (const JsonValue* pathValue = data.Find("path")) {
        if (pathValue->IsString()) {
            lua.scriptPath = pathValue->AsString();
        }
    }
    if (const JsonValue* sourceValue = data.Find("source")) {
        if (sourceValue->IsString()) {
            lua.scriptSource = sourceValue->AsString();
        }
    }
    if (const JsonValue* enabledValue = data.Find("enabled")) {
        lua.enabled = ParseBoolLike(*enabledValue, lua.enabled);
    }
    if (const JsonValue* varsValue = data.Find("variables")) {
        if (varsValue->IsObject()) {
            lua.variables.clear();
            for (const auto& [key, entry] : varsValue->AsObject()) {
                lua.variables.emplace(key, JsonToProperty(entry));
            }
        }
    }
    lua.authoredVariables.clear();
    lua.authoredVariablesInitialized = false;
    if (const JsonValue* authoredValue = data.Find("authoredVariables")) {
        lua.authoredVariablesInitialized = true;
        if (authoredValue->IsArray()) {
            for (const JsonValue& entry : authoredValue->AsArray()) {
                if (entry.IsString()) {
                    lua.authoredVariables.insert(entry.AsString());
                }
            }
        }
    }
}

void CaptureAudioSource(const AudioSourceComponent& audio, JsonValue& data) {
    data = MakeObject();
    data.objectValue["clipPath"] = MakeString(audio.clipPath);
    data.objectValue["enabled"] = MakeBool(audio.enabled);
    data.objectValue["playOnStart"] = MakeBool(audio.playOnStart);
    data.objectValue["loop"] = MakeBool(audio.loop);
    data.objectValue["volume"] = MakeNumber(audio.volume);
    data.objectValue["bus"] = MakeString(audio.bus);
    data.objectValue["spatial"] = MakeBool(audio.spatial);
    data.objectValue["minDistance"] = MakeNumber(audio.minDistance);
    data.objectValue["maxDistance"] = MakeNumber(audio.maxDistance);
}

void ApplyAudioSource(AudioSourceComponent& audio, const JsonValue& data, bool enabled) {
    audio.enabled = enabled;
    if (!data.IsObject()) {
        return;
    }
    if (const JsonValue* clipValue = data.Find("clipPath")) {
        if (clipValue->IsString()) {
            audio.clipPath = clipValue->AsString();
        }
    }
    if (const JsonValue* enabledValue = data.Find("enabled")) {
        audio.enabled = ParseBoolLike(*enabledValue, audio.enabled);
    }
    if (const JsonValue* playValue = data.Find("playOnStart")) {
        audio.playOnStart = ParseBoolLike(*playValue, audio.playOnStart);
    }
    if (const JsonValue* loopValue = data.Find("loop")) {
        audio.loop = ParseBoolLike(*loopValue, audio.loop);
    }
    if (const JsonValue* volumeValue = data.Find("volume")) {
        if (volumeValue->IsNumber()) {
            audio.volume = static_cast<float>(volumeValue->AsNumber());
        }
    }
    if (const JsonValue* busValue = data.Find("bus")) {
        if (busValue->IsString()) {
            audio.bus = busValue->AsString();
        }
    }
    if (const JsonValue* spatialValue = data.Find("spatial")) {
        audio.spatial = ParseBoolLike(*spatialValue, audio.spatial);
    }
    if (const JsonValue* minValue = data.Find("minDistance")) {
        if (minValue->IsNumber()) {
            audio.minDistance = static_cast<float>(minValue->AsNumber());
        }
    }
    if (const JsonValue* maxValue = data.Find("maxDistance")) {
        if (maxValue->IsNumber()) {
            audio.maxDistance = static_cast<float>(maxValue->AsNumber());
        }
    }
}

void CaptureParticleEmitter(const ParticleEmitterComponent& emitter, JsonValue& data) {
    data = MakeObject();
    data.objectValue["materialPath"] = MakeString(emitter.materialPath);
    data.objectValue["playOnStart"] = MakeBool(emitter.playOnStart);
    data.objectValue["loop"] = MakeBool(emitter.loop);
    data.objectValue["destroyWhenDone"] = MakeBool(emitter.destroyWhenDone);
    data.objectValue["duration"] = MakeNumber(emitter.duration);
    data.objectValue["rate"] = MakeNumber(emitter.rate);
    data.objectValue["lifetimeMin"] = MakeNumber(emitter.lifetimeMin);
    data.objectValue["lifetimeMax"] = MakeNumber(emitter.lifetimeMax);
    data.objectValue["speedMin"] = MakeNumber(emitter.speedMin);
    data.objectValue["speedMax"] = MakeNumber(emitter.speedMax);
    data.objectValue["spreadDegrees"] = MakeNumber(emitter.spreadDegrees);
    data.objectValue["gravity"] = MakeNumber(emitter.gravity);
    data.objectValue["drag"] = MakeNumber(emitter.drag);
    data.objectValue["sizeStart"] = MakeNumber(emitter.sizeStart);
    data.objectValue["sizeEnd"] = MakeNumber(emitter.sizeEnd);
    data.objectValue["sizeJitter"] = MakeNumber(emitter.sizeJitter);
    data.objectValue["spinMin"] = MakeNumber(emitter.spinMin);
    data.objectValue["spinMax"] = MakeNumber(emitter.spinMax);
    data.objectValue["burst"] = MakeNumber(emitter.burst);
    data.objectValue["maxParticles"] = MakeNumber(emitter.maxParticles);
    data.objectValue["seed"] = MakeNumber(emitter.seed);
    {
        JsonValue color = MakeArray();
        for (float c : {emitter.colorStart.x, emitter.colorStart.y, emitter.colorStart.z, emitter.colorStart.w}) color.arrayValue.push_back(MakeNumber(c));
        data.objectValue["colorStart"] = std::move(color);
    }
    {
        JsonValue color = MakeArray();
        for (float c : {emitter.colorEnd.x, emitter.colorEnd.y, emitter.colorEnd.z, emitter.colorEnd.w}) color.arrayValue.push_back(MakeNumber(c));
        data.objectValue["colorEnd"] = std::move(color);
    }
}

void ApplyParticleEmitter(ParticleEmitterComponent& emitter, const JsonValue& data) {
    if (!data.IsObject()) {
        return;
    }
    if (const JsonValue* value = data.Find("materialPath"); value && value->IsString()) emitter.materialPath = value->AsString();
    if (const JsonValue* value = data.Find("playOnStart")) emitter.playOnStart = ParseBoolLike(*value, emitter.playOnStart);
    if (const JsonValue* value = data.Find("loop")) emitter.loop = ParseBoolLike(*value, emitter.loop);
    if (const JsonValue* value = data.Find("destroyWhenDone")) emitter.destroyWhenDone = ParseBoolLike(*value, emitter.destroyWhenDone);
    if (const JsonValue* value = data.Find("duration"); value && value->IsNumber()) emitter.duration = static_cast<float>(value->AsNumber());
    if (const JsonValue* value = data.Find("rate"); value && value->IsNumber()) emitter.rate = static_cast<float>(value->AsNumber());
    if (const JsonValue* value = data.Find("lifetimeMin"); value && value->IsNumber()) emitter.lifetimeMin = static_cast<float>(value->AsNumber());
    if (const JsonValue* value = data.Find("lifetimeMax"); value && value->IsNumber()) emitter.lifetimeMax = static_cast<float>(value->AsNumber());
    if (const JsonValue* value = data.Find("speedMin"); value && value->IsNumber()) emitter.speedMin = static_cast<float>(value->AsNumber());
    if (const JsonValue* value = data.Find("speedMax"); value && value->IsNumber()) emitter.speedMax = static_cast<float>(value->AsNumber());
    if (const JsonValue* value = data.Find("spreadDegrees"); value && value->IsNumber()) emitter.spreadDegrees = static_cast<float>(value->AsNumber());
    if (const JsonValue* value = data.Find("gravity"); value && value->IsNumber()) emitter.gravity = static_cast<float>(value->AsNumber());
    if (const JsonValue* value = data.Find("drag"); value && value->IsNumber()) emitter.drag = static_cast<float>(value->AsNumber());
    if (const JsonValue* value = data.Find("sizeStart"); value && value->IsNumber()) emitter.sizeStart = static_cast<float>(value->AsNumber());
    if (const JsonValue* value = data.Find("sizeEnd"); value && value->IsNumber()) emitter.sizeEnd = static_cast<float>(value->AsNumber());
    if (const JsonValue* value = data.Find("sizeJitter"); value && value->IsNumber()) emitter.sizeJitter = static_cast<float>(value->AsNumber());
    if (const JsonValue* value = data.Find("spinMin"); value && value->IsNumber()) emitter.spinMin = static_cast<float>(value->AsNumber());
    if (const JsonValue* value = data.Find("spinMax"); value && value->IsNumber()) emitter.spinMax = static_cast<float>(value->AsNumber());
    if (const JsonValue* value = data.Find("burst"); value && value->IsNumber()) emitter.burst = static_cast<int>(value->AsNumber());
    if (const JsonValue* value = data.Find("maxParticles"); value && value->IsNumber()) emitter.maxParticles = static_cast<int>(value->AsNumber());
    if (const JsonValue* value = data.Find("seed"); value && value->IsNumber()) emitter.seed = static_cast<uint32_t>(value->AsNumber());
    if (const JsonValue* value = data.Find("colorStart"); value && value->IsArray() && value->AsArray().size() >= 4) {
        const auto& c = value->AsArray();
        emitter.colorStart = Vec4(static_cast<float>(c[0].AsNumber()), static_cast<float>(c[1].AsNumber()),
                          static_cast<float>(c[2].AsNumber()), static_cast<float>(c[3].AsNumber()));
    }
    if (const JsonValue* value = data.Find("colorEnd"); value && value->IsArray() && value->AsArray().size() >= 4) {
        const auto& c = value->AsArray();
        emitter.colorEnd = Vec4(static_cast<float>(c[0].AsNumber()), static_cast<float>(c[1].AsNumber()),
                          static_cast<float>(c[2].AsNumber()), static_cast<float>(c[3].AsNumber()));
    }
}

void CaptureTimeline(const Hephaestus::TimelineComponent& timeline, JsonValue& data) {
    using namespace Hephaestus;
    data = MakeObject();
    data.objectValue["duration"] = MakeNumber(timeline.duration);
    data.objectValue["speed"] = MakeNumber(timeline.speed);
    data.objectValue["playOnStart"] = MakeBool(timeline.playOnStart);
    data.objectValue["loop"] = MakeBool(timeline.loop);
    if (timeline.blockInput) data.objectValue["blockInput"] = MakeBool(true);
    if (timeline.skippable) data.objectValue["skippable"] = MakeBool(true);
    if (!timeline.startTrigger.empty()) data.objectValue["startTrigger"] = MakeString(timeline.startTrigger);
    JsonValue tracks = MakeArray();
    for (const TimelineTrack& track : timeline.tracks) {
        JsonValue trackJson = MakeObject();
        trackJson.objectValue["type"] = MakeString(TimelineTrackTypeName(track.type));
        trackJson.objectValue["target"] = MakeString(track.target);
        trackJson.objectValue["muted"] = MakeBool(track.muted);
        if (track.type == TimelineTrackType::Transform) trackJson.objectValue["smoothing"] = MakeNumber(track.smoothing);
        JsonValue keys = MakeArray();
        for (const TimelineKey& key : track.keys) {
            JsonValue keyJson = MakeObject();
            keyJson.objectValue["time"] = MakeNumber(key.time);
            if (track.type == TimelineTrackType::Transform) {
                keyJson.objectValue["position"] = MakeVec3(key.position);
                keyJson.objectValue["rotation"] = MakeVec3(key.rotation);
                keyJson.objectValue["scale"] = MakeVec3(key.scale);
                keyJson.objectValue["ease"] = MakeString(TimelineEaseName(key.ease));
            } else if (track.type == TimelineTrackType::Effect) {
                keyJson.objectValue["action"] = MakeString(TimelineEffectActionName(key.action));
                keyJson.objectValue["value"] = MakeNumber(key.value);
            } else {
                keyJson.objectValue["text"] = MakeString(key.text);
                if (track.type == TimelineTrackType::Animation) keyJson.objectValue["value"] = MakeNumber(key.value);
            }
            keys.arrayValue.push_back(std::move(keyJson));
        }
        trackJson.objectValue["keys"] = std::move(keys);
        tracks.arrayValue.push_back(std::move(trackJson));
    }
    data.objectValue["tracks"] = std::move(tracks);
    if (!timeline.sequence.tracks.empty() || !timeline.sequence.layers.empty() || !timeline.sequence.bindings.empty() ||
        timeline.sequence.letterbox > 0.0f || !timeline.sequence.nextScene.empty() || !timeline.sequence.skipScene.empty()) {
        JsonValue sequence;
        std::string error;
        if (JsonParser(WriteAnimationAsset(timeline.sequence)).Parse(sequence, error)) {
            data.objectValue["sequence"] = std::move(sequence);
        }
    }
    if (!timeline.animationPath.empty()) data.objectValue["animationPath"] = MakeString(timeline.animationPath);
    if (!timeline.bindingOverrides.empty()) {
        JsonValue overrides = MakeArray();
        for (const BindingSlot& b : timeline.bindingOverrides) {
            JsonValue o = MakeObject();
            o.objectValue["name"] = MakeString(b.name);
            o.objectValue["stableId"] = MakeString(std::to_string(b.stableId));
            o.objectValue["path"] = MakeString(b.path);
            o.objectValue["self"] = MakeBool(b.self);
            overrides.arrayValue.push_back(std::move(o));
        }
        data.objectValue["bindingOverrides"] = std::move(overrides);
    }
}

// JSON text of a parsed value, for handing a nested document to its own reader.
void AppendJsonText(const JsonValue& value, std::string& out) {
    switch (value.type) {
    case JsonValue::Type::Null: out += "null"; return;
    case JsonValue::Type::Bool: out += value.boolValue ? "true" : "false"; return;
    case JsonValue::Type::Number: {
        char buffer[32];
        std::snprintf(buffer, sizeof buffer, "%.17g", value.numberValue);
        out += buffer;
        return;
    }
    case JsonValue::Type::String:
        out += '"';
        for (const char c : value.stringValue) {
            if (c == '"' || c == '\\') {
                out += '\\';
                out += c;
            } else if (static_cast<unsigned char>(c) < 0x20) {
                char buffer[8];
                std::snprintf(buffer, sizeof buffer, "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
                out += buffer;
            } else {
                out += c;
            }
        }
        out += '"';
        return;
    case JsonValue::Type::Array:
        out += '[';
        for (size_t i = 0; i < value.arrayValue.size(); ++i) {
            if (i) out += ',';
            AppendJsonText(value.arrayValue[i], out);
        }
        out += ']';
        return;
    case JsonValue::Type::Object: {
        out += '{';
        bool first = true;
        for (const auto& [key, element] : value.objectValue) {
            if (!first) out += ',';
            first = false;
            JsonValue name;
            name.type = JsonValue::Type::String;
            name.stringValue = key;
            AppendJsonText(name, out);
            out += ':';
            AppendJsonText(element, out);
        }
        out += '}';
        return;
    }
    }
}

void ApplyTimeline(Hephaestus::TimelineComponent& timeline, const JsonValue& data) {
    using namespace Hephaestus;
    if (!data.IsObject()) {
        return;
    }
    auto readFloat = [](const JsonValue& obj, const char* name, float& out) {
        if (const JsonValue* value = obj.Find(name); value && value->IsNumber()) out = static_cast<float>(value->AsNumber());
    };
    readFloat(data, "duration", timeline.duration);
    readFloat(data, "speed", timeline.speed);
    if (const JsonValue* sequence = data.Find("sequence"); sequence && sequence->IsObject()) {
        std::string text, error;
        AppendJsonText(*sequence, text);
        AnimationAsset asset;
        if (ReadAnimationAsset(text, asset, error)) {
            asset.kind = AnimationAssetKind::Sequence;
            timeline.sequence = std::move(asset);
        } else {
            std::cerr << "[Timeline] Ignoring the timeline's sequence: " << error << '\n';
        }
    }
    if (const JsonValue* path = data.Find("animationPath"); path && path->IsString()) timeline.animationPath = path->AsString();
    if (const JsonValue* overrides = data.Find("bindingOverrides"); overrides && overrides->IsArray()) {
        timeline.bindingOverrides.clear();
        for (const JsonValue& o : overrides->AsArray()) {
            if (!o.IsObject()) continue;
            BindingSlot b;
            if (const JsonValue* v = o.Find("name"); v && v->IsString()) b.name = v->AsString();
            if (const JsonValue* v = o.Find("path"); v && v->IsString()) b.path = v->AsString();
            if (const JsonValue* v = o.Find("stableId"); v && v->IsString()) b.stableId = std::strtoull(v->AsString().c_str(), nullptr, 10);
            if (const JsonValue* v = o.Find("self")) b.self = ParseBoolLike(*v, false);
            timeline.bindingOverrides.push_back(std::move(b));
        }
    }
    if (const JsonValue* value = data.Find("playOnStart")) timeline.playOnStart = ParseBoolLike(*value, timeline.playOnStart);
    if (const JsonValue* value = data.Find("loop")) timeline.loop = ParseBoolLike(*value, timeline.loop);
    if (const JsonValue* value = data.Find("blockInput")) timeline.blockInput = ParseBoolLike(*value, timeline.blockInput);
    if (const JsonValue* value = data.Find("skippable")) timeline.skippable = ParseBoolLike(*value, timeline.skippable);
    if (const JsonValue* value = data.Find("startTrigger"); value && value->IsString()) timeline.startTrigger = value->AsString();
    const JsonValue* tracks = data.Find("tracks");
    if (!tracks || !tracks->IsArray()) {
        return;
    }
    timeline.tracks.clear();
    for (const JsonValue& trackJson : tracks->AsArray()) {
        if (!trackJson.IsObject()) continue;
        TimelineTrack track;
        const JsonValue* type = trackJson.Find("type");
        if (!type || !type->IsString() || !ParseTimelineTrackType(type->AsString(), track.type)) continue;
        if (const JsonValue* value = trackJson.Find("target"); value && value->IsString()) track.target = value->AsString();
        if (const JsonValue* value = trackJson.Find("muted")) track.muted = ParseBoolLike(*value, false);
        readFloat(trackJson, "smoothing", track.smoothing);
        track.smoothing = std::clamp(track.smoothing, 0.0f, 100.0f);
        if (const JsonValue* keys = trackJson.Find("keys"); keys && keys->IsArray()) {
            for (const JsonValue& keyJson : keys->AsArray()) {
                if (!keyJson.IsObject()) continue;
                TimelineKey key;
                readFloat(keyJson, "time", key.time);
                readFloat(keyJson, "value", key.value);
                if (const JsonValue* value = keyJson.Find("position")) ParseVec3(*value, key.position);
                if (const JsonValue* value = keyJson.Find("rotation")) ParseVec3(*value, key.rotation);
                if (const JsonValue* value = keyJson.Find("scale")) ParseVec3(*value, key.scale);
                if (const JsonValue* value = keyJson.Find("ease"); value && value->IsString()) ParseTimelineEase(value->AsString(), key.ease);
                if (const JsonValue* value = keyJson.Find("action"); value && value->IsString()) ParseTimelineEffectAction(value->AsString(), key.action);
                if (const JsonValue* value = keyJson.Find("text"); value && value->IsString()) key.text = value->AsString();
                track.keys.push_back(std::move(key));
            }
        }
        Timeline::SortKeys(track);
        timeline.tracks.push_back(std::move(track));
    }
}

void CaptureScriptComponent(const ScriptComponent& script, JsonValue& data) {
    data = MakeObject();
    JsonValue names = MakeArray();
    for (const auto& name : script.scriptNames) {
        names.arrayValue.push_back(MakeString(name));
    }
    data.objectValue["scriptNames"] = std::move(names);
}

void ApplyScriptComponent(ScriptComponent& script, const JsonValue& data) {
    if (!data.IsObject()) {
        return;
    }
    if (const JsonValue* namesValue = data.Find("scriptNames")) {
        if (namesValue->IsArray()) {
            script.scriptNames.clear();
            for (const auto& entry : namesValue->AsArray()) {
                if (entry.IsString()) {
                    script.scriptNames.push_back(entry.AsString());
                }
            }
        }
    }
}

void CaptureCharacterController(const CharacterControllerComponent& component, JsonValue& data) {
    data = MakeObject();
    data.objectValue["enabled"] = MakeBool(component.enabled);
    data.objectValue["height"] = MakeNumber(component.height);
    data.objectValue["radius"] = MakeNumber(component.radius);
    data.objectValue["crouchedHeight"] = MakeNumber(component.crouchedHeight);
    data.objectValue["proneHeight"] = MakeNumber(component.proneHeight);
    data.objectValue["maxSlopeAngleDegrees"] = MakeNumber(component.maxSlopeAngleDegrees);
    data.objectValue["stepHeight"] = MakeNumber(component.stepHeight);
    data.objectValue["groundSnapDistance"] = MakeNumber(component.groundSnapDistance);
    data.objectValue["walkSpeed"] = MakeNumber(component.walkSpeed);
    data.objectValue["acceleration"] = MakeNumber(component.acceleration);
    data.objectValue["deceleration"] = MakeNumber(component.deceleration);
    data.objectValue["airAcceleration"] = MakeNumber(component.airAcceleration);
    data.objectValue["airControl"] = MakeNumber(component.airControl);
    data.objectValue["jumpSpeed"] = MakeNumber(component.jumpSpeed);
    data.objectValue["coyoteTime"] = MakeNumber(component.coyoteTime);
    data.objectValue["jumpBufferTime"] = MakeNumber(component.jumpBufferTime);
    data.objectValue["gravityScale"] = MakeNumber(component.gravityScale);
    data.objectValue["maxFallSpeed"] = MakeNumber(component.maxFallSpeed);
    data.objectValue["collisionLayer"] = MakeNumber(component.collisionLayer);
    data.objectValue["mass"] = MakeNumber(component.mass);
    data.objectValue["pushStrength"] = MakeNumber(component.pushStrength);
}

void ApplyCharacterController(CharacterControllerComponent& component, const JsonValue& data) {
    if (!data.IsObject()) {
        return;
    }
    auto readFloat = [&](const char* key, float& out) {
        if (const JsonValue* value = data.Find(key)) {
            if (value->IsNumber()) {
                out = static_cast<float>(value->AsNumber());
            }
        }
    };
    if (const JsonValue* enabled = data.Find("enabled")) {
        component.enabled = ParseBoolLike(*enabled, component.enabled);
    }
    readFloat("height", component.height);
    readFloat("radius", component.radius);
    readFloat("crouchedHeight", component.crouchedHeight);
    readFloat("proneHeight", component.proneHeight);
    readFloat("maxSlopeAngleDegrees", component.maxSlopeAngleDegrees);
    readFloat("stepHeight", component.stepHeight);
    readFloat("groundSnapDistance", component.groundSnapDistance);
    readFloat("walkSpeed", component.walkSpeed);
    readFloat("acceleration", component.acceleration);
    readFloat("deceleration", component.deceleration);
    readFloat("airAcceleration", component.airAcceleration);
    readFloat("airControl", component.airControl);
    readFloat("jumpSpeed", component.jumpSpeed);
    readFloat("coyoteTime", component.coyoteTime);
    readFloat("jumpBufferTime", component.jumpBufferTime);
    readFloat("gravityScale", component.gravityScale);
    readFloat("maxFallSpeed", component.maxFallSpeed);
    readFloat("mass", component.mass);
    readFloat("pushStrength", component.pushStrength);
    if (const JsonValue* layer = data.Find("collisionLayer")) {
        if (layer->IsNumber()) {
            component.collisionLayer = static_cast<std::uint16_t>(std::max(0.0, layer->AsNumber()));
        }
    }
}

void CaptureCharacter(const CharacterComponent& character, JsonValue& data) {
    data = MakeObject();
    if (!character.characterPath.empty()) {
        data.objectValue["characterPath"] = MakeString(character.characterPath);
    }
    if (!character.defaultAnimation.empty()) {
        data.objectValue["defaultAnimation"] = MakeString(character.defaultAnimation);
    }
    data.objectValue["playbackSpeed"] = MakeNumber(character.playbackSpeed);
    data.objectValue["runController"] = MakeBool(character.runController);
    if (!character.controllerScriptPath.empty()) {
        data.objectValue["controllerScriptPath"] = MakeString(character.controllerScriptPath);
    }
    JsonValue vars = MakeObject();
    for (const auto& [key, value] : character.controllerVariables) {
        vars.objectValue.emplace(key, PropertyToJson(value));
    }
    data.objectValue["controllerVariables"] = std::move(vars);
    JsonValue authored = MakeArray();
    std::vector<std::string> authoredNames(
        character.authoredControllerVariables.begin(),
        character.authoredControllerVariables.end());
    std::sort(authoredNames.begin(), authoredNames.end());
    for (const std::string& name : authoredNames) {
        authored.arrayValue.push_back(MakeString(name));
    }
    data.objectValue["authoredControllerVariables"] = std::move(authored);
    JsonValue materials = MakeArray();
    for (const std::string& path : character.materialOverrides) {
        materials.arrayValue.push_back(MakeString(path));
    }
    data.objectValue["materialOverrides"] = std::move(materials);
}

void ApplyCharacter(CharacterComponent& character, const JsonValue& data) {
    if (!data.IsObject()) {
        return;
    }
    if (const JsonValue* pathValue = data.Find("characterPath")) {
        if (pathValue->IsString()) {
            character.characterPath = pathValue->AsString();
        }
    }
    if (const JsonValue* animValue = data.Find("defaultAnimation")) {
        if (animValue->IsString()) {
            character.defaultAnimation = animValue->AsString();
        }
    }
    if (const JsonValue* speedValue = data.Find("playbackSpeed")) {
        if (speedValue->IsNumber()) {
            character.playbackSpeed = static_cast<float>(speedValue->AsNumber());
        }
    }
    if (const JsonValue* runValue = data.Find("runController")) {
        character.runController = ParseBoolLike(*runValue, character.runController);
    }
    if (const JsonValue* scriptValue = data.Find("controllerScriptPath")) {
        if (scriptValue->IsString()) {
            character.controllerScriptPath = scriptValue->AsString();
        }
    }
    if (const JsonValue* varsValue = data.Find("controllerVariables")) {
        if (varsValue->IsObject()) {
            character.controllerVariables.clear();
            for (const auto& [key, entry] : varsValue->AsObject()) {
                character.controllerVariables.emplace(key, JsonToProperty(entry));
            }
        }
    }
    character.authoredControllerVariables.clear();
    character.authoredControllerVariablesInitialized = false;
    if (const JsonValue* authoredValue = data.Find("authoredControllerVariables")) {
        character.authoredControllerVariablesInitialized = true;
        if (authoredValue->IsArray()) {
            for (const JsonValue& entry : authoredValue->AsArray()) {
                if (entry.IsString()) {
                    character.authoredControllerVariables.insert(entry.AsString());
                }
            }
        }
    }
    if (const JsonValue* materialsValue = data.Find("materialOverrides")) {
        if (materialsValue->IsArray()) {
            character.materialOverrides.clear();
            for (const JsonValue& entry : materialsValue->AsArray()) {
                if (entry.IsString()) {
                    character.materialOverrides.push_back(entry.AsString());
                }
            }
        }
    }
}

} // namespace

JsonValue MakeNull() {
    JsonValue v;
    v.type = JsonValue::Type::Null;
    return v;
}

JsonValue MakeBool(bool value) {
    JsonValue v;
    v.type = JsonValue::Type::Bool;
    v.boolValue = value;
    return v;
}

JsonValue MakeNumber(double value) {
    JsonValue v;
    v.type = JsonValue::Type::Number;
    v.numberValue = value;
    return v;
}

JsonValue MakeString(const std::string& value) {
    JsonValue v;
    v.type = JsonValue::Type::String;
    v.stringValue = value;
    return v;
}

JsonValue MakeObject() {
    JsonValue v;
    v.type = JsonValue::Type::Object;
    return v;
}

JsonValue MakeArray() {
    JsonValue v;
    v.type = JsonValue::Type::Array;
    return v;
}

JsonValue MakeVec3(const Vec3& value) {
    JsonValue arr = MakeArray();
    arr.arrayValue.push_back(MakeNumber(value.x));
    arr.arrayValue.push_back(MakeNumber(value.y));
    arr.arrayValue.push_back(MakeNumber(value.z));
    return arr;
}

PropertyValue JsonToProperty(const JsonValue& value) {
    if (value.IsBool()) {
        return PropertyValue(value.AsBool());
    }
    if (value.IsNumber()) {
        return PropertyValue(value.AsNumber());
    }
    if (value.IsString()) {
        return PropertyValue(value.AsString());
    }
    if (value.IsArray()) {
        const auto& arr = value.AsArray();
        if (arr.size() == 2 && arr[0].IsNumber() && arr[1].IsNumber()) {
            return PropertyValue(Vec2(static_cast<float>(arr[0].AsNumber()), static_cast<float>(arr[1].AsNumber())));
        }
        if (arr.size() == 3 && arr[0].IsNumber() && arr[1].IsNumber() && arr[2].IsNumber()) {
            return PropertyValue(Vec3(static_cast<float>(arr[0].AsNumber()),
                                      static_cast<float>(arr[1].AsNumber()),
                                      static_cast<float>(arr[2].AsNumber())));
        }
        if (arr.size() == 4 && arr[0].IsNumber() && arr[1].IsNumber() && arr[2].IsNumber() && arr[3].IsNumber()) {
            return PropertyValue(Vec4(static_cast<float>(arr[0].AsNumber()),
                                      static_cast<float>(arr[1].AsNumber()),
                                      static_cast<float>(arr[2].AsNumber()),
                                      static_cast<float>(arr[3].AsNumber())));
        }
        PropertyValue::Array arrayOut;
        arrayOut.reserve(arr.size());
        for (const auto& entry : arr) {
            arrayOut.push_back(JsonToProperty(entry));
        }
        return PropertyValue(std::move(arrayOut));
    }
    if (value.IsObject()) {
        PropertyValue::Object obj;
        for (const auto& [key, entry] : value.AsObject()) {
            obj.emplace(key, JsonToProperty(entry));
        }
        return PropertyValue(std::move(obj));
    }
    return PropertyValue();
}

JsonValue PropertyToJson(const PropertyValue& value) {
    if (value.IsNull()) {
        return MakeNull();
    }
    if (value.IsBool()) {
        return MakeBool(*value.AsBool());
    }
    if (value.IsNumber()) {
        return MakeNumber(*value.AsNumber());
    }
    if (value.IsString()) {
        return MakeString(*value.AsString());
    }
    if (value.IsVec2()) {
        const Vec2& v = *value.AsVec2();
        JsonValue arr = MakeArray();
        arr.arrayValue.push_back(MakeNumber(v.x));
        arr.arrayValue.push_back(MakeNumber(v.y));
        return arr;
    }
    if (value.IsVec3()) {
        return MakeVec3(*value.AsVec3());
    }
    if (value.IsVec4()) {
        const Vec4& v = *value.AsVec4();
        JsonValue arr = MakeArray();
        arr.arrayValue.push_back(MakeNumber(v.x));
        arr.arrayValue.push_back(MakeNumber(v.y));
        arr.arrayValue.push_back(MakeNumber(v.z));
        arr.arrayValue.push_back(MakeNumber(v.w));
        return arr;
    }
    if (value.IsArray()) {
        JsonValue arr = MakeArray();
        for (const auto& entry : *value.AsArray()) {
            arr.arrayValue.push_back(PropertyToJson(entry));
        }
        return arr;
    }
    if (value.IsObject()) {
        JsonValue obj = MakeObject();
        for (const auto& [key, entry] : *value.AsObject()) {
            obj.objectValue.emplace(key, PropertyToJson(entry));
        }
        return obj;
    }
    return MakeNull();
}

bool JsonEquals(const JsonValue& a, const JsonValue& b, float epsilon) {
    if (a.type != b.type) {
        if (a.IsNumber() && b.IsNumber()) {
            return std::abs(a.AsNumber() - b.AsNumber()) <= static_cast<double>(epsilon);
        }
        return false;
    }
    switch (a.type) {
        case JsonValue::Type::Null:
            return true;
        case JsonValue::Type::Bool:
            return a.boolValue == b.boolValue;
        case JsonValue::Type::Number:
            return std::abs(a.numberValue - b.numberValue) <= static_cast<double>(epsilon);
        case JsonValue::Type::String:
            return a.stringValue == b.stringValue;
        case JsonValue::Type::Array: {
            if (a.arrayValue.size() != b.arrayValue.size()) {
                return false;
            }
            for (size_t i = 0; i < a.arrayValue.size(); ++i) {
                if (!JsonEquals(a.arrayValue[i], b.arrayValue[i], epsilon)) {
                    return false;
                }
            }
            return true;
        }
        case JsonValue::Type::Object: {
            if (a.objectValue.size() != b.objectValue.size()) {
                return false;
            }
            for (const auto& [key, entry] : a.objectValue) {
                auto it = b.objectValue.find(key);
                if (it == b.objectValue.end() || !JsonEquals(entry, it->second, epsilon)) {
                    return false;
                }
            }
            return true;
        }
    }
    return false;
}

const JsonValue* GetPath(const JsonValue& root, const std::string& path) {
    if (path.empty()) {
        return &root;
    }
    const JsonValue* current = &root;
    for (const auto& part : SplitPath(path)) {
        if (!current || !current->IsObject()) {
            return nullptr;
        }
        current = current->Find(part);
    }
    return current;
}

bool SetPath(JsonValue& root, const std::string& path, const JsonValue& value) {
    if (path.empty()) {
        root = value;
        return true;
    }
    const auto parts = SplitPath(path);
    if (parts.empty()) {
        root = value;
        return true;
    }
    if (!root.IsObject()) {
        root = MakeObject();
    }
    JsonValue* current = &root;
    for (size_t i = 0; i + 1 < parts.size(); ++i) {
        if (!current->IsObject()) {
            *current = MakeObject();
        }
        auto it = current->objectValue.find(parts[i]);
        if (it == current->objectValue.end() || !it->second.IsObject()) {
            current->objectValue[parts[i]] = MakeObject();
        }
        current = &current->objectValue[parts[i]];
    }
    if (!current->IsObject()) {
        *current = MakeObject();
    }
    current->objectValue[parts.back()] = value;
    return true;
}

void DiffJson(const JsonValue& current, const JsonValue& baseline,
              std::unordered_map<std::string, PropertyValue>& outDiff,
              const std::string& prefix) {
    if (current.IsObject() && baseline.IsObject()) {
        std::unordered_set<std::string> keys;
        for (const auto& [key, _] : current.objectValue) {
            keys.insert(key);
        }
        for (const auto& [key, _] : baseline.objectValue) {
            keys.insert(key);
        }
        for (const auto& key : keys) {
            const JsonValue* live = current.Find(key);
            const JsonValue* base = baseline.Find(key);
            std::string childPath = prefix.empty() ? key : (prefix + "." + key);
            if (live && base) {
                DiffJson(*live, *base, outDiff, childPath);
            } else if (live && !base) {
                outDiff[childPath] = JsonToProperty(*live);
            }
        }
        return;
    }
    if (!JsonEquals(current, baseline)) {
        std::string key = prefix.empty() ? std::string("value") : prefix;
        outDiff[key] = JsonToProperty(current);
    }
}

void AddOmittedKeys(const std::string& type, JsonValue& data) {
    if (type == "Light" && data.IsObject()) {
        data.objectValue.emplace("shadowStrength", MakeNumber(LightComponent::kUnstoredShadowStrength));
        return;
    }
    if (type != "Material" || !data.IsObject()) {
        return;
    }
    for (const char* key : {"roughnessChannel", "metallicChannel", "aoChannel", "refraction"}) {
        data.objectValue.emplace(key, MakeNumber(0.0));
    }
    data.objectValue.emplace("useLightmap", MakeBool(false));
    data.objectValue.emplace("lightmapTexturePath", MakeString(""));
    data.objectValue.emplace("layers", MakeArray());
    data.objectValue.emplace("deform", MaterialDeformToJsonValue({}, 0.0f));
}

void MergeOverrides(JsonValue& data, const std::unordered_map<std::string, PropertyValue>& properties) {
    if (!data.IsObject()) {
        data = MakeObject();
    }
    for (const auto& [path, value] : properties) {
        SetPath(data, path, PropertyToJson(value));
    }
}

bool CaptureComponent(Entity entity, const std::string& type, PrefabComponentEntry& out) {
    if (!entity) {
        return false;
    }
    out.type = type;
    out.enabled = true;
    if (type == "MeshRenderer" && entity.HasComponent<MeshRendererComponent>()) {
        const auto& mesh = entity.GetComponent<MeshRendererComponent>();
        if (IsRuntimeGeneratedVisual(mesh)) {
            return false;
        }
        CaptureMeshRenderer(mesh, out.data);
        return true;
    }
    if (type == "MeshCollider" && entity.HasComponent<MeshColliderComponent>()) {
        const auto& collider = entity.GetComponent<MeshColliderComponent>();
        out.enabled = collider.enabled;
        CaptureMeshCollider(collider, out.data);
        return true;
    }
    if (type == "PhysicsShape" && entity.HasComponent<PhysicsShapeComponent>()) {
        CapturePhysicsShape(entity.GetComponent<PhysicsShapeComponent>(), out.data);
        return true;
    }
    if (type == "RigidBody" && entity.HasComponent<RigidBodyComponent>()) {
        CaptureRigidBody(entity.GetComponent<RigidBodyComponent>(), out.data);
        return true;
    }
    if (type == "Material" && entity.HasComponent<MaterialComponent>()) {
        CaptureMaterial(entity.GetComponent<MaterialComponent>(), out.data);
        return true;
    }
    if (type == "Light" && entity.HasComponent<LightComponent>()) {
        const auto& light = entity.GetComponent<LightComponent>();
        out.enabled = light.enabled;
        CaptureLight(light, out.data);
        return true;
    }
    if (type == "Camera" && entity.HasComponent<CameraComponent>()) {
        CaptureCamera(entity.GetComponent<CameraComponent>(), out.data);
        return true;
    }
    if (type == "LuaScript" && entity.HasComponent<LuaScriptComponent>()) {
        const auto& lua = entity.GetComponent<LuaScriptComponent>();
        out.enabled = lua.enabled;
        CaptureLuaScript(lua, out.data);
        return true;
    }
    if (type == "ScriptComponent" && entity.HasComponent<ScriptComponent>()) {
        CaptureScriptComponent(entity.GetComponent<ScriptComponent>(), out.data);
        return true;
    }
    if (type == "ParticleEmitter" && entity.HasComponent<ParticleEmitterComponent>()) {
        CaptureParticleEmitter(entity.GetComponent<ParticleEmitterComponent>(), out.data);
        return true;
    }
    if (type == "Timeline" && entity.HasComponent<Hephaestus::TimelineComponent>()) {
        CaptureTimeline(entity.GetComponent<Hephaestus::TimelineComponent>(), out.data);
        return true;
    }
    if (type == "Path" && entity.HasComponent<PathComponent>()) {
        out.data = MakeObject();
        out.data.objectValue["closed"] = MakeBool(entity.GetComponent<PathComponent>().closed);
        return true;
    }
    if (type == "ConstructionShape" && entity.HasComponent<ConstructionShapeComponent>()) {
        out.data = Hephaestus::Construction::ShapeToJson(entity.GetComponent<ConstructionShapeComponent>());
        return true;
    }
    if (type == "AudioSource" && entity.HasComponent<AudioSourceComponent>()) {
        const auto& audio = entity.GetComponent<AudioSourceComponent>();
        out.enabled = audio.enabled;
        CaptureAudioSource(audio, out.data);
        return true;
    }
    if (type == "Character" && entity.HasComponent<CharacterComponent>()) {
        CaptureCharacter(entity.GetComponent<CharacterComponent>(), out.data);
        return true;
    }
    if (type == "CharacterController" && entity.HasComponent<CharacterControllerComponent>()) {
        const auto& controller = entity.GetComponent<CharacterControllerComponent>();
        out.enabled = controller.enabled;
        CaptureCharacterController(controller, out.data);
        return true;
    }
    return false;
}

JsonValue MeshRendererToJson(const MeshRendererComponent& mesh) {
    JsonValue data;
    CaptureMeshRenderer(mesh, data);
    return data;
}

JsonValue MeshColliderToJson(const MeshColliderComponent& collider) {
    JsonValue data;
    CaptureMeshCollider(collider, data);
    return data;
}

bool CaptureFromEntity(Entity entity, std::vector<PrefabComponentEntry>& out) {
    out.clear();
    if (!entity) {
        return false;
    }
    for (const auto& type : SupportedTypes()) {
        PrefabComponentEntry entry;
        if (CaptureComponent(entity, type, entry)) {
            out.push_back(std::move(entry));
        }
    }
    return true;
}

bool ApplyComponentJson(Entity entity, const std::string& type, const JsonValue& data, bool enabled) {
    if (!entity) {
        return false;
    }
    if (type == "MeshRenderer") {
        if (!enabled) {
            if (entity.HasComponent<MeshRendererComponent>()) {
                entity.RemoveComponent<MeshRendererComponent>();
            }
            return true;
        }
        auto& mesh = entity.HasComponent<MeshRendererComponent>()
            ? entity.GetComponent<MeshRendererComponent>()
            : entity.AddComponent<MeshRendererComponent>();
        ApplyMeshRenderer(mesh, data);
        return true;
    }
    if (type == "MeshCollider") {
        auto& collider = entity.HasComponent<MeshColliderComponent>()
            ? entity.GetComponent<MeshColliderComponent>()
            : entity.AddComponent<MeshColliderComponent>();
        ApplyMeshCollider(collider, data);
        collider.enabled = enabled;
        if (data.IsObject()) {
            if (const JsonValue* enabledField = data.Find("enabled")) {
                collider.enabled = ParseBoolLike(*enabledField, enabled);
            }
        }
        return true;
    }
    if (type == "PhysicsShape") {
        if (!enabled) {
            return true;
        }
        auto& shape = entity.HasComponent<PhysicsShapeComponent>()
            ? entity.GetComponent<PhysicsShapeComponent>()
            : entity.AddComponent<PhysicsShapeComponent>();
        ApplyPhysicsShape(shape, data);
        return true;
    }
    if (type == "RigidBody") {
        if (!enabled) {
            return true;
        }
        auto& body = entity.HasComponent<RigidBodyComponent>()
            ? entity.GetComponent<RigidBodyComponent>()
            : entity.AddComponent<RigidBodyComponent>();
        ApplyRigidBody(body, data);
        return true;
    }
    if (type == "Material") {
        if (!enabled) {
            return true;
        }
        auto& material = entity.HasComponent<MaterialComponent>()
            ? entity.GetComponent<MaterialComponent>()
            : entity.AddComponent<MaterialComponent>();
        ApplyMaterial(material, data);
        return true;
    }
    if (type == "Light") {
        if (!enabled) {
            return true;
        }
        auto& light = entity.HasComponent<LightComponent>()
            ? entity.GetComponent<LightComponent>()
            : entity.AddComponent<LightComponent>();
        ApplyLight(light, data);
        return true;
    }
    if (type == "Camera") {
        if (!enabled) {
            return true;
        }
        auto& camera = entity.HasComponent<CameraComponent>()
            ? entity.GetComponent<CameraComponent>()
            : entity.AddComponent<CameraComponent>();
        ApplyCamera(camera, data);
        return true;
    }
    if (type == "LuaScript") {
        auto& lua = entity.HasComponent<LuaScriptComponent>()
            ? entity.GetComponent<LuaScriptComponent>()
            : entity.AddComponent<LuaScriptComponent>();
        ApplyLuaScript(lua, data, enabled);
        return true;
    }
    if (type == "ScriptComponent") {
        auto& script = entity.HasComponent<ScriptComponent>()
            ? entity.GetComponent<ScriptComponent>()
            : entity.AddComponent<ScriptComponent>();
        ApplyScriptComponent(script, data);
        return true;
    }
    if (type == "ParticleEmitter") {
        auto& emitter = entity.HasComponent<ParticleEmitterComponent>()
            ? entity.GetComponent<ParticleEmitterComponent>()
            : entity.AddComponent<ParticleEmitterComponent>();
        ApplyParticleEmitter(emitter, data);
        return true;
    }
    if (type == "Timeline") {
        auto& timeline = entity.HasComponent<Hephaestus::TimelineComponent>()
            ? entity.GetComponent<Hephaestus::TimelineComponent>()
            : entity.AddComponent<Hephaestus::TimelineComponent>();
        ApplyTimeline(timeline, data);
        return true;
    }
    if (type == "Path") {
        auto& path = entity.HasComponent<PathComponent>() ? entity.GetComponent<PathComponent>() : entity.AddComponent<PathComponent>();
        if (data.IsObject()) {
            if (const JsonValue* closed = data.Find("closed")) path.closed = ParseBoolLike(*closed, path.closed);
        }
        return true;
    }
    if (type == "ConstructionShape") {
        auto& shape = entity.HasComponent<ConstructionShapeComponent>()
            ? entity.GetComponent<ConstructionShapeComponent>()
            : entity.AddComponent<ConstructionShapeComponent>();
        std::string error;
        return Hephaestus::Construction::ApplyShapeJson(shape, data, error);
    }
    if (type == "AudioSource") {
        auto& audio = entity.HasComponent<AudioSourceComponent>()
            ? entity.GetComponent<AudioSourceComponent>()
            : entity.AddComponent<AudioSourceComponent>();
        ApplyAudioSource(audio, data, enabled);
        return true;
    }
    if (type == "Character") {
        auto& character = entity.HasComponent<CharacterComponent>()
            ? entity.GetComponent<CharacterComponent>()
            : entity.AddComponent<CharacterComponent>();
        ApplyCharacter(character, data);
        return true;
    }
    if (type == "CharacterController") {
        auto& controller = entity.HasComponent<CharacterControllerComponent>()
            ? entity.GetComponent<CharacterControllerComponent>()
            : entity.AddComponent<CharacterControllerComponent>();
        ApplyCharacterController(controller, data);
        if (data.IsObject()) {
            if (const JsonValue* enabledField = data.Find("enabled")) {
                controller.enabled = ParseBoolLike(*enabledField, enabled);
            }
        } else {
            controller.enabled = enabled;
        }
        return true;
    }
    return false;
}

bool ApplyEntry(Entity entity, const PrefabComponentEntry& entry) {
    JsonValue data = entry.data;
    AddOmittedKeys(entry.type, data);
    return ApplyComponentJson(entity, entry.type, data, entry.enabled);
}

bool HasComponent(Entity entity, const std::string& type) {
    if (!entity) {
        return false;
    }
    if (type == "MeshRenderer") return entity.HasComponent<MeshRendererComponent>();
    if (type == "MeshCollider") return entity.HasComponent<MeshColliderComponent>();
    if (type == "PhysicsShape") return entity.HasComponent<PhysicsShapeComponent>();
    if (type == "RigidBody") return entity.HasComponent<RigidBodyComponent>();
    if (type == "Material") return entity.HasComponent<MaterialComponent>();
    if (type == "Light") return entity.HasComponent<LightComponent>();
    if (type == "Camera") return entity.HasComponent<CameraComponent>();
    if (type == "LuaScript") return entity.HasComponent<LuaScriptComponent>();
    if (type == "ScriptComponent") return entity.HasComponent<ScriptComponent>();
    if (type == "AudioSource") return entity.HasComponent<AudioSourceComponent>();
    if (type == "ParticleEmitter") return entity.HasComponent<ParticleEmitterComponent>();
    if (type == "ConstructionShape") return entity.HasComponent<ConstructionShapeComponent>();
    if (type == "Timeline") return entity.HasComponent<Hephaestus::TimelineComponent>();
    if (type == "Path") return entity.HasComponent<PathComponent>();
    if (type == "Character") return entity.HasComponent<CharacterComponent>();
    if (type == "CharacterController") return entity.HasComponent<CharacterControllerComponent>();
    return false;
}

bool AddComponent(Entity entity, const std::string& type) {
    if (!entity || HasComponent(entity, type)) {
        return false;
    }
    PrefabComponentEntry entry;
    entry.type = type;
    entry.enabled = true;
    entry.data = MakeObject();
    return ApplyEntry(entity, entry);
}

bool RemoveComponent(Entity entity, const std::string& type) {
    if (!entity || !HasComponent(entity, type)) {
        return false;
    }
    if (type == "MeshRenderer") entity.RemoveComponent<MeshRendererComponent>();
    else if (type == "MeshCollider") entity.RemoveComponent<MeshColliderComponent>();
    else if (type == "PhysicsShape") entity.RemoveComponent<PhysicsShapeComponent>();
    else if (type == "RigidBody") entity.RemoveComponent<RigidBodyComponent>();
    else if (type == "Material") entity.RemoveComponent<MaterialComponent>();
    else if (type == "Light") entity.RemoveComponent<LightComponent>();
    else if (type == "Camera") entity.RemoveComponent<CameraComponent>();
    else if (type == "LuaScript") entity.RemoveComponent<LuaScriptComponent>();
    else if (type == "ScriptComponent") entity.RemoveComponent<ScriptComponent>();
    else if (type == "AudioSource") entity.RemoveComponent<AudioSourceComponent>();
    else if (type == "ParticleEmitter") entity.RemoveComponent<ParticleEmitterComponent>();
    else if (type == "ConstructionShape") entity.RemoveComponent<ConstructionShapeComponent>();
    else if (type == "Timeline") entity.RemoveComponent<Hephaestus::TimelineComponent>();
    else if (type == "Path") entity.RemoveComponent<PathComponent>();
    else if (type == "Character") entity.RemoveComponent<CharacterComponent>();
    else if (type == "CharacterController") entity.RemoveComponent<CharacterControllerComponent>();
    else return false;
    return true;
}

const std::vector<std::string>& SupportedTypes() {
    static const std::vector<std::string> kTypes = {
        "MeshRenderer", "MeshCollider", "PhysicsShape", "RigidBody",
        "Material", "Light", "Camera", "LuaScript", "ScriptComponent", "AudioSource", "Character",
        "CharacterController", "ParticleEmitter", "ConstructionShape", "Timeline", "Path"
    };
    return kTypes;
}

bool IsHierarchySceneComponent(const std::string& type) {
    return type == "MeshRenderer" || type == "Light" || type == "Camera" || type == "AudioSource";
}

bool TransformsEqual(const TransformComponent& a, const TransformComponent& b, float epsilon) {
    auto veq = [epsilon](const Vec3& lhs, const Vec3& rhs) {
        return std::abs(lhs.x - rhs.x) <= epsilon &&
               std::abs(lhs.y - rhs.y) <= epsilon &&
               std::abs(lhs.z - rhs.z) <= epsilon;
    };
    return veq(a.position, b.position) && veq(a.rotation, b.rotation) && veq(a.scale, b.scale);
}

void CopyLocalTransform(TransformComponent& dst, const TransformComponent& src) {
    dst.position = src.position;
    dst.rotation = src.rotation;
    dst.scale = src.scale;
}

std::string LightTypeToString(LightType type) {
    switch (type) {
        case LightType::Directional: return "Directional";
        case LightType::Spot: return "Spot";
        case LightType::Area: return "Area";
        default: return "Point";
    }
}

LightType ParseLightType(const std::string& str) {
    if (str == "Directional") return LightType::Directional;
    if (str == "Spot") return LightType::Spot;
    if (str == "Area") return LightType::Area;
    return LightType::Point;
}

std::string PhysicsShapeTypeToString(PhysicsShapeType type) {
    switch (type) {
        case PhysicsShapeType::Sphere: return "Sphere";
        case PhysicsShapeType::Capsule: return "Capsule";
        case PhysicsShapeType::Cylinder: return "Cylinder";
        case PhysicsShapeType::Mesh: return "Mesh";
        case PhysicsShapeType::ConvexHull: return "ConvexHull";
        default: return "Box";
    }
}

PhysicsShapeType ParsePhysicsShapeType(const std::string& str) {
    if (str == "Sphere") return PhysicsShapeType::Sphere;
    if (str == "Capsule") return PhysicsShapeType::Capsule;
    if (str == "Cylinder") return PhysicsShapeType::Cylinder;
    if (str == "Mesh") return PhysicsShapeType::Mesh;
    if (str == "ConvexHull") return PhysicsShapeType::ConvexHull;
    return PhysicsShapeType::Box;
}

std::string CameraProjectionToString(CameraProjection projection) {
    return projection == CameraProjection::Orthographic ? "Orthographic" : "Perspective";
}

CameraProjection ParseCameraProjection(const std::string& str) {
    return str == "Orthographic" ? CameraProjection::Orthographic : CameraProjection::Perspective;
}

JsonValue NodeOverridesToJson(const std::unordered_map<std::string, PrefabNodeOverride>& overrides) {
    JsonValue out = MakeObject();
    for (const auto& [nodeId, nodeOverride] : overrides) {
        JsonValue node = MakeObject();
        if (nodeOverride.hasTransform) {
            JsonValue transform = MakeObject();
            transform.objectValue["position"] = MakeVec3(nodeOverride.transform.position);
            transform.objectValue["rotation"] = MakeVec3(nodeOverride.transform.rotation);
            transform.objectValue["scale"] = MakeVec3(nodeOverride.transform.scale);
            node.objectValue["transform"] = std::move(transform);
        }
        if (!nodeOverride.componentOverrides.empty()) {
            JsonValue components = MakeObject();
            for (const auto& [type, componentOverride] : nodeOverride.componentOverrides) {
                JsonValue properties = MakeObject();
                for (const auto& [path, value] : componentOverride.properties) {
                    properties.objectValue[path] = PropertyToJson(value);
                }
                components.objectValue[type] = std::move(properties);
            }
            node.objectValue["components"] = std::move(components);
        }
        if (!nodeOverride.scriptVars.empty()) {
            JsonValue vars = MakeObject();
            for (const auto& [key, value] : nodeOverride.scriptVars) {
                vars.objectValue[key] = PropertyToJson(value);
            }
            node.objectValue["scriptVars"] = std::move(vars);
        }
        out.objectValue[nodeId] = std::move(node);
    }
    return out;
}

void NodeOverridesFromJson(const JsonValue& value, std::unordered_map<std::string, PrefabNodeOverride>& out) {
    out.clear();
    if (!value.IsObject()) {
        return;
    }
    auto readVec3 = [](const JsonValue* v, Vec3& target) {
        if (v && v->IsArray() && v->AsArray().size() == 3) {
            const auto& a = v->AsArray();
            target = Vec3(static_cast<float>(a[0].AsNumber()), static_cast<float>(a[1].AsNumber()),
                          static_cast<float>(a[2].AsNumber()));
        }
    };
    for (const auto& [nodeId, nodeValue] : value.AsObject()) {
        if (!nodeValue.IsObject()) {
            continue;
        }
        PrefabNodeOverride nodeOverride;
        if (const JsonValue* transform = nodeValue.Find("transform"); transform && transform->IsObject()) {
            readVec3(transform->Find("position"), nodeOverride.transform.position);
            readVec3(transform->Find("rotation"), nodeOverride.transform.rotation);
            readVec3(transform->Find("scale"), nodeOverride.transform.scale);
            nodeOverride.hasTransform = true;
        }
        if (const JsonValue* components = nodeValue.Find("components"); components && components->IsObject()) {
            for (const auto& [type, properties] : components->AsObject()) {
                if (!properties.IsObject()) continue;
                PrefabComponentOverride componentOverride;
                for (const auto& [path, propertyValue] : properties.AsObject()) {
                    componentOverride.properties.emplace(path, JsonToProperty(propertyValue));
                }
                nodeOverride.componentOverrides.emplace(type, std::move(componentOverride));
            }
        }
        if (const JsonValue* vars = nodeValue.Find("scriptVars"); vars && vars->IsObject()) {
            for (const auto& [key, varValue] : vars->AsObject()) {
                nodeOverride.scriptVars.emplace(key, JsonToProperty(varValue));
            }
        }
        out.emplace(nodeId, std::move(nodeOverride));
    }
}

bool IsNodeOverrideEmpty(const PrefabNodeOverride& nodeOverride) {
    if (nodeOverride.hasTransform) {
        return false;
    }
    if (!nodeOverride.scriptVars.empty()) {
        return false;
    }
    for (const auto& [_, componentOverride] : nodeOverride.componentOverrides) {
        if (!componentOverride.properties.empty()) {
            return false;
        }
    }
    return true;
}

void PruneEmptyOverrides(PrefabInstanceComponent& instance) {
    for (auto nodeIt = instance.overrides.begin(); nodeIt != instance.overrides.end();) {
        auto& nodeOverride = nodeIt->second;
        for (auto compIt = nodeOverride.componentOverrides.begin();
             compIt != nodeOverride.componentOverrides.end();) {
            if (compIt->second.properties.empty()) {
                compIt = nodeOverride.componentOverrides.erase(compIt);
            } else {
                ++compIt;
            }
        }
        if (IsNodeOverrideEmpty(nodeOverride)) {
            nodeIt = instance.overrides.erase(nodeIt);
        } else {
            ++nodeIt;
        }
    }
}

} // namespace PrefabComponentIO
