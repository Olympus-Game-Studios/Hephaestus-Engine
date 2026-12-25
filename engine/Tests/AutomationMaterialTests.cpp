// Automation material-tool tests: create/get/set/assign through the real
// MaterialAssetSerializer and scene component paths, including undo/dirty hooks.

#include "Automation/AutomationService.h"
#include "Automation/MaterialAutomation.h"
#include "Automation/SceneAutomation.h"
#include "Assets/AssetManager.h"
#include "Scene/Scene.h"

#include <nlohmann/json.hpp>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

namespace {

bool Check(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "[FAIL] " << message << "\n";
        return false;
    }
    return true;
}

class MaterialBackend final : public Hephaestus::Automation::AutomationBackend {
public:
    Scene scene{"Material Automation Scene"};
    int prepared = 0;
    int completed = 0;
    int structural = 0;
    int aborted = 0;

    Hephaestus::Automation::HostMask Host() const noexcept override
    {
        return Hephaestus::Automation::HostMask::Editor;
    }
    Hephaestus::Automation::SceneAccess ActiveScene() noexcept override { return {&scene}; }
    Hephaestus::PlayState GetPlayState() const noexcept override
    {
        return Hephaestus::PlayState::Editor;
    }
    Hephaestus::AssetManager* Assets() noexcept override
    {
        return &Hephaestus::AssetManager::GetInstance();
    }
    bool PrepareEditorMutation(std::string_view, std::string&) override
    {
        ++prepared;
        return true;
    }
    void CompleteEditorMutation(bool isStructural) override
    {
        ++completed;
        if (isStructural) ++structural;
    }
    void AbortEditorMutation() override { ++aborted; }
};

Hephaestus::Automation::ToolResult Call(Hephaestus::Automation::AutomationService& service,
                                        const std::string& name,
                                        Hephaestus::Automation::Json arguments)
{
    auto posted = service.Post({name, std::move(arguments)});
    service.Tick();
    return posted.result.get();
}

} // namespace

int main()
{
    bool ok = true;
    const fs::path project = fs::temp_directory_path() / "heph_automation_material_test";
    std::error_code ec;
    fs::remove_all(project, ec);
    fs::create_directories(project / "assets" / "materials");

    auto& assetManager = Hephaestus::AssetManager::GetInstance();
    assetManager.Clear();
    assetManager.SetProjectRoot(project.string());
    assetManager.SetAssetRoot((project / "assets").string());
    assetManager.Refresh();

    MaterialBackend backend;
    Hephaestus::Automation::AutomationService service(backend);
    Hephaestus::Automation::RegisterMaterialAutomation(service);
    Hephaestus::Automation::RegisterSceneAutomation(service);

    // ── create ─────────────────────────────────────────────────────────────
    auto created = Call(service, "material.create", {{"name", "AutomationMat"}});
    ok &= Check(created.Ok() &&
                    created.value["material"]["path"] == "assets/materials/AutomationMat.hematerial" &&
                    fs::exists(project / "assets" / "materials" / "AutomationMat.hematerial"),
                "material.create writes a valid material asset");
    ok &= Check(created.Ok() && created.value["properties"]["metallic"] == 0.0,
                "material.create returns default PBR properties");

    auto textured = Call(service, "material.create",
                         {{"folder", "materials/nested"},
                          {"name", "TexturedMat"},
                          {"properties", {{"albedo", {1.0, 1.0, 1.0}},
                                          {"useAlbedoTexture", true},
                                          {"albedoTexturePath", "assets/textures/missing.png"}}}});
    ok &= Check(textured.Ok() &&
                    fs::exists(project / "assets" / "materials" / "nested" / "TexturedMat.hematerial"),
                "material.create writes a textured material into a new folder");

    auto duplicate = Call(service, "material.create", {{"name", "AutomationMat"}});
    ok &= Check(!duplicate.Ok() &&
                    duplicate.error->code == Hephaestus::Automation::ErrorCode::InvalidArguments,
                "material.create rejects duplicate names");

    // ── get ────────────────────────────────────────────────────────────────
    auto fetched = Call(service, "material.get", {{"path", "assets/materials/AutomationMat.hematerial"}});
    ok &= Check(fetched.Ok() &&
                    fetched.value["material"]["displayName"] == "AutomationMat" &&
                    fetched.value["properties"]["roughness"] == 0.5,
                "material.get reads stored PBR properties");

    auto missing = Call(service, "material.get", {{"path", "assets/materials/Missing.hematerial"}});
    ok &= Check(!missing.Ok() &&
                    missing.error->code == Hephaestus::Automation::ErrorCode::InvalidArguments,
                "material.get rejects unknown assets");

    // ── set ────────────────────────────────────────────────────────────────
    auto set = Call(service, "material.set",
                    {{"path", "assets/materials/AutomationMat.hematerial"},
                     {"properties", {{"metallic", 0.9},
                                     {"roughness", 0.1},
                                     {"albedo", {0.2, 0.4, 0.6}},
                                     {"emissiveStrength", 2.0},
                                     {"useWorldAlignedTexture", true}}}});
    ok &= Check(set.Ok() && set.value["saved"] == true &&
                    std::abs(set.value["properties"]["metallic"].get<double>() - 0.9) < 1e-5 &&
                    std::abs(set.value["properties"]["albedo"][1].get<double>() - 0.4) < 1e-5,
                "material.set applies supported properties");

    auto reread = Call(service, "material.get", {{"path", "assets/materials/AutomationMat.hematerial"}});
    ok &= Check(reread.Ok() &&
                    std::abs(reread.value["properties"]["roughness"].get<double>() - 0.1) < 1e-5,
                "material.set persists through the serializer");

    {
        fs::create_directories(project / "assets" / "materials" / "legacy");
        std::ofstream legacy(project / "assets" / "materials" / "legacy" / "Old.hematerial");
        legacy << R"({"name":"Old","albedo":[0.5,0.25,1.0],"roughness":0.3,"opacity":0.4,"blendMode":"alphaBlend",)"
               << R"("useAlbedoTexture":true,"albedoTexturePath":"assets/textures/smoke.png"})";
    }
    auto convertedFolder = Call(service, "material.convert_to_graph", {{"path", "materials/legacy"}});
    ok &= Check(convertedFolder.Ok() && convertedFolder.value["converted"].size() == 1 &&
                    convertedFolder.value["converted"][0] == "assets/materials/legacy/Old.hematerial",
                "material.convert_to_graph converts a material without a graph");
    const nlohmann::json convertedJson = nlohmann::json::parse(std::ifstream(project / "assets" / "materials" / "legacy" / "Old.hematerial"));
    ok &= Check(convertedJson.contains("graph") && convertedJson.value("blendMode", "") == "alphaBlend" &&
                    std::abs(convertedJson.value("opacity", 0.0) - 0.4) < 1e-5,
                "the converted material keeps its values and gains a graph");
    auto again = Call(service, "material.convert_to_graph", {{"path", "assets/materials/legacy/Old.hematerial"}});
    ok &= Check(again.Ok() && again.value["converted"].empty() && again.value["skipped"].size() == 1,
                "a material that already has a graph is left alone");

    // ── compatibility (A4.6) ───────────────────────────────────────────────
    {
        std::ofstream vendor(project / "assets" / "materials" / "Vendor.hematerial");
        vendor << R"({"name":"Vendor","extensions":{"vendor.sparkle":{"version":2,"required":true,"values":{"x":1}}}})";
    }
    auto compatibility = Call(service, "material.compatibility", {{"path", "assets/materials/Vendor.hematerial"}});
    ok &= Check(compatibility.Ok() && compatibility.value["count"] == 1 && compatibility.value["blocking"] == 1 &&
                    compatibility.value["materials"][0]["results"][0]["level"] == "unsupported" &&
                    compatibility.value["materials"][0]["results"][0]["issues"][0]["name"] == "vendor.sparkle",
                "material.compatibility names the unknown required extension that makes a material unsupported");
    auto everyRenderer = Call(service, "material.compatibility",
                              {{"path", "assets/materials/AutomationMat.hematerial"}, {"renderer", "all"}});
    bool plannedUnverified = everyRenderer.Ok() && everyRenderer.value["materials"][0]["results"].size() == 5 &&
                             everyRenderer.value["materials"][0]["results"][0]["level"] == "compatible" &&
                             everyRenderer.value["materials"][0]["results"][1]["level"] == "compatible";
    for (size_t i = 2; plannedUnverified && i < 5; ++i) {
        plannedUnverified = everyRenderer.value["materials"][0]["results"][i]["level"] == "unverified";
    }
    ok &= Check(plannedUnverified, "renderers that are not implemented report unverified, never compatible");
    auto everyMaterial = Call(service, "material.compatibility", Hephaestus::Automation::Json::object());
    ok &= Check(everyMaterial.Ok() && everyMaterial.value["count"].get<size_t>() >= 3,
                "material.compatibility without a path reports every project material");
    auto badRenderer = Call(service, "material.compatibility", {{"renderer", "nonsense"}});
    ok &= Check(!badRenderer.Ok(), "material.compatibility rejects an unknown renderer");

    auto unknown = Call(service, "material.set",
                        {{"path", "assets/materials/AutomationMat.hematerial"},
                         {"properties", {{"nonsense", 1.0}}}});
    ok &= Check(!unknown.Ok() &&
                    unknown.error->code == Hephaestus::Automation::ErrorCode::UnknownProperty,
                "material.set rejects unknown properties");

    auto outOfRange = Call(service, "material.set",
                           {{"path", "assets/materials/AutomationMat.hematerial"},
                            {"properties", {{"metallic", 5.0}}}});
    ok &= Check(!outOfRange.Ok() &&
                    outOfRange.error->code == Hephaestus::Automation::ErrorCode::InvalidArguments,
                "material.set rejects out-of-range values");

    auto badType = Call(service, "material.set",
                        {{"path", "assets/materials/AutomationMat.hematerial"},
                         {"properties", {{"roughness", "smooth"}}}});
    ok &= Check(!badType.Ok() &&
                    badType.error->code == Hephaestus::Automation::ErrorCode::InvalidArguments,
                "material.set rejects wrong value types");

    // ── assign ─────────────────────────────────────────────────────────────
    auto entity = Call(service, "entity.create", {{"name", "MaterialTarget"}});
    const std::string entityRef = entity.Ok() ? entity.value["entity"].get<std::string>() : "";
    ok &= Check(entity.Ok(), "entity.create provides an entity reference");

    auto added = Call(service,
                      "component.add",
                      {{"entity", entityRef}, {"type", "MeshRenderer"}});
    ok &= Check(added.Ok(), "component.add adds a MeshRenderer");

    const int preparedBeforeAssign = backend.prepared;
    const int completedBeforeAssign = backend.completed;
    auto assigned = Call(service, "material.assign",
                         {{"entity", entityRef}, {"path", "assets/materials/AutomationMat.hematerial"}});
    ok &= Check(assigned.Ok() && assigned.value["slot"] == 0 &&
                    assigned.value["material"]["path"] == "assets/materials/AutomationMat.hematerial",
                "material.assign reports the assigned slot");
    ok &= Check(backend.prepared == preparedBeforeAssign + 1 &&
                    backend.completed == completedBeforeAssign + 1,
                "material.assign participates in undo/dirty hooks");

    const auto& registry = backend.scene.GetRegistry();
    auto view = registry.view<MeshRendererComponent>();
    bool slotAssigned = false;
    for (entt::entity target : view) {
        const auto& renderer = view.get<MeshRendererComponent>(target);
        if (!renderer.appliedMaterialPaths.empty() &&
            renderer.appliedMaterialPaths[0] == "assets/materials/AutomationMat.hematerial") {
            slotAssigned = true;
        }
    }
    ok &= Check(slotAssigned, "material.assign writes the MeshRenderer material slot");

    auto badSlot = Call(service, "material.assign",
                        {{"entity", entityRef},
                         {"path", "assets/materials/AutomationMat.hematerial"},
                         {"slot", 9}});
    ok &= Check(!badSlot.Ok() &&
                    badSlot.error->code == Hephaestus::Automation::ErrorCode::PropertyOutOfRange,
                "material.assign rejects out-of-range slots");

    auto missingMaterial = Call(service, "material.assign",
                                {{"entity", entityRef},
                                 {"path", "assets/materials/Nope.hematerial"}});
    ok &= Check(!missingMaterial.Ok() &&
                    missingMaterial.error->code == Hephaestus::Automation::ErrorCode::InvalidArguments,
                "material.assign rejects unknown material assets");

    service.Shutdown();
    assetManager.Clear();
    fs::remove_all(project, ec);

    if (ok) std::cout << "[PASS] AutomationMaterialTests\n";
    return ok ? 0 : 1;
}
