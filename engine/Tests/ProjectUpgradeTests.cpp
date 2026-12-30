// The one-time upgrade to canonical native extensions: renames in place, paths rewritten without touching anything
// else, conflicts leaving the project unmarked, a failure at any step leaving every byte as it was, an interrupted
// upgrade put back, and no second upgrade of an upgraded project.
// `ProjectUpgradeTests <project copy>` upgrades a copy of a real project and reports what it did.
#include "Assets/AssetOperationService.h"
#include "Assets/ModelImporter.h"
#include "Assets/NativeAssets.h"
#include "Assets/ProjectUpgrade.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;
using namespace Hephaestus;

namespace {

bool Check(bool condition, const std::string& message)
{
    std::cout << (condition ? "[PASS] " : "[FAIL] ") << message << '\n';
    return condition;
}

void Write(const fs::path& path, const std::string& text)
{
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << text;
}

std::string Read(const fs::path& path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

// Every file under root (outside .hephaestus/transactions) and its bytes.
std::map<std::string, std::string> Snapshot(const fs::path& root)
{
    std::map<std::string, std::string> files;
    for (const auto& entry : fs::recursive_directory_iterator(root)) {
        const std::string relative = entry.path().lexically_relative(root).generic_string();
        if (entry.is_regular_file() && relative.rfind(".hephaestus/transactions", 0) != 0) files[relative] = Read(entry.path());
    }
    return files;
}

void MakeProject(const fs::path& root)
{
    fs::remove_all(root);
    Write(root / "project.heproject", "{\n    \"defaultScene\": \"assets/scenes/Main.hpscene\",\n    \"name\": \"Old\"\n}\n");
    Write(root / ".hephaestus" / "project.heproject", "{\n    \"defaultScene\": \"assets/scenes/Main.hpscene\",\n    \"name\": \"Old\"\n}\n");
    Write(root / ".hephaestus" / "project_settings.json", R"({"input":{"defaultInputProfile":"assets/input/Default.hpinput"}})");
    // Odd spacing, key order and a Windows path: only the extensions may change.
    Write(root / "assets" / "scenes" / "Main.hpscene",
          "{ \"entities\" : [],\n  \"prefabInstances\":[ {\"prefabPath\" : \"assets/prefabs/Lamp.hpprefab\"},\n"
          "   {\"prefabPath\":\"prefabs\\\\Crate.hpprefab\"} ],\n  \"note\": \"keeps Lamp.hpprefab text\", \"missing\": \"assets/prefabs/Gone.hpprefab\" }\n");
    Write(root / "assets" / "prefabs" / "Lamp.hpprefab", "{\"nodes\":[]}");
    Write(root / "assets" / "prefabs" / "Crate.hpprefab", "{\"nodes\":[]}");
    Write(root / "assets" / "prefabs" / "Spawner.hpprefab", "{\"pool\":\"assets/prefabs/Lamp.hpprefab;assets/prefabs/Gone.hpprefab,prefabs/Crate.hpprefab\"}");
    Write(root / "assets" / "input" / "Default.hpinput", "{\"version\":1}");
    Write(root / "assets" / "characters" / "Hero.hpcharacter", "{\"assetVersion\":1}");
    Write(root / "assets" / "scripts" / "Spawn.lua",
          "-- spawns assets/prefabs/Lamp.hpprefab\nlocal p = 'assets/prefabs/Lamp.hpprefab'\nScene.load(\"assets/scenes/Main.hpscene\")\n");
    Write(root / "Source" / "Module.cpp", "auto prefab = \"assets/prefabs/Crate.hpprefab\";\n");
    Write(root / "assets" / "textures" / "Hull.png", "png bytes .hpscene");
}

} // namespace

int Report(const fs::path& root)
{
    const ProjectUpgradePlan plan = PlanProjectUpgrade(root);
    std::cout << root.string() << ": " << plan.renames.size() << " to rename, " << plan.documentsToRewrite.size()
              << " documents to rewrite, " << plan.conflicts.size() << " conflicts, " << plan.notes.size() << " notes\n";
    const auto start = std::chrono::steady_clock::now();
    const ProjectUpgradeResult result = UpgradeProject(root);
    std::cout << (result.success ? "upgraded" : "failed: " + result.error) << (result.complete ? ", complete" : ", not complete")
              << " in " << std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() << " s, backup "
              << result.opId << '\n';
    for (const auto& c : plan.conflicts) std::cout << "  conflict: " << c << '\n';
    for (const auto& n : plan.notes) std::cout << "  note: " << n.file << ':' << n.line << ": " << n.text << '\n';
    return result.success ? 0 : 1;
}

int main(int argc, char** argv)
{
    if (argc > 1) return Report(argv[1]);
    bool ok = true;
    const fs::path root = fs::temp_directory_path() / "hephaestus_project_upgrade_test";

    MakeProject(root);
    ok &= Check(ProjectNativeFormatVersion(root) == 0, "an older project is not upgraded");
    const ProjectUpgradePlan plan = PlanProjectUpgrade(root);
    ok &= Check(plan.renames.size() == 6 && plan.conflicts.empty(), "six legacy files to rename");
    ok &= Check(plan.documentsToRewrite.size() == 6, "six documents name them (scene, prefab, Lua, both project files, settings): " +
                                                         std::to_string(plan.documentsToRewrite.size()));
    bool notedCode = false, notedMissing = false;
    for (const auto& note : plan.notes) {
        notedCode |= note.file == "Source/Module.cpp" && note.line == 1;
        notedMissing |= note.text.find("Gone.hpprefab") != std::string::npos;
    }
    ok &= Check(notedCode && notedMissing, "code and names of missing files are listed, not changed");

    // A failure at any step leaves every byte as it was.
    const auto before = Snapshot(root);
    for (const std::string step : {"rewrite", "rename assets/prefabs/Lamp", "validate", "mark"}) {
        const ProjectUpgradeResult failed = UpgradeProject(root, [&](const std::string& s) { return s.rfind(step, 0) == 0; });
        ok &= Check(!failed.success && Snapshot(root) == before && ProjectNativeFormatVersion(root) == 0,
                    "a failure at '" + step + "' leaves the project byte for byte as it was");
    }

    const ProjectUpgradeResult upgraded = UpgradeProject(root);
    ok &= Check(upgraded.success && upgraded.complete && ProjectNativeFormatVersion(root) == kNativeFormatVersion,
                "the upgrade completes and marks the project: " + upgraded.error);
    ok &= Check(fs::exists(root / "assets/scenes/Main.hescene") && fs::exists(root / "assets/prefabs/Lamp.heprefab") &&
                    fs::exists(root / "assets/input/Default.heinput") && fs::exists(root / "assets/characters/Hero.hecharacter") &&
                    !fs::exists(root / "assets/scenes/Main.hpscene"),
                "files are renamed in place");
    ok &= Check(Read(root / "assets/scenes/Main.hescene") ==
                    "{ \"entities\" : [],\n  \"prefabInstances\":[ {\"prefabPath\" : \"assets/prefabs/Lamp.heprefab\"},\n"
                    "   {\"prefabPath\":\"prefabs\\\\Crate.heprefab\"} ],\n  \"note\": \"keeps Lamp.hpprefab text\", \"missing\": \"assets/prefabs/Gone.hpprefab\" }\n",
                "only the paths that name renamed files change; spacing, order and other text are kept");
    ok &= Check(Read(root / "assets/scripts/Spawn.lua") ==
                    "-- spawns assets/prefabs/Lamp.hpprefab\nlocal p = 'assets/prefabs/Lamp.heprefab'\nScene.load(\"assets/scenes/Main.hescene\")\n",
                "Lua string literals are updated, comments are not");
    ok &= Check(Read(root / "assets/prefabs/Spawner.heprefab") ==
                    "{\"pool\":\"assets/prefabs/Lamp.heprefab;assets/prefabs/Gone.hpprefab,prefabs/Crate.heprefab\"}",
                "each path in a list is rewritten on its own");
    ok &= Check(Read(root / "Source/Module.cpp") == "auto prefab = \"assets/prefabs/Crate.hpprefab\";\n" &&
                    Read(root / "assets/textures/Hull.png") == "png bytes .hpscene",
                "code and binary files are not touched");
    ok &= Check(Read(root / ".hephaestus/project_settings.json").find("Default.heinput") != std::string::npos &&
                    Read(root / ".hephaestus/project.heproject").find("\"nativeFormatVersion\": " + std::to_string(kNativeFormatVersion)) != std::string::npos &&
                    fs::exists(root / ".hephaestus/upgrade.json"),
                "settings, both project files and the upgrade record");
    ok &= Check(!PlanProjectUpgrade(root).Needed() && UpgradeProject(root).success, "an upgraded project has nothing left to do");

    // A conflict: the canonical name is taken. Everything else is upgraded, the project is not marked.
    MakeProject(root);
    Write(root / "assets" / "prefabs" / "Crate.heprefab", "{\"nodes\":[],\"newer\":true}");
    const ProjectUpgradeResult partial = UpgradeProject(root);
    ok &= Check(partial.success && !partial.complete && ProjectNativeFormatVersion(root) == 0 &&
                    partial.plan.conflicts.size() == 1 && fs::exists(root / "assets/prefabs/Crate.hpprefab") &&
                    Read(root / "assets/prefabs/Crate.heprefab").find("newer") != std::string::npos &&
                    Read(root / "assets/scenes/Main.hescene").find("prefabs\\\\Crate.hpprefab") != std::string::npos,
                "a conflict is left alone and keeps the project unmarked, so the upgrade is offered again");

    // An upgrade interrupted part way (a crash) is put back when the project is next looked at.
    MakeProject(root);
    const auto original = Snapshot(root);
    try {
        UpgradeProject(root, [](const std::string& s) {
            if (s == "validate") throw std::runtime_error("crash");
            return false;
        });
    } catch (const std::exception&) {
    }
    ok &= Check(Snapshot(root) != original, "(the crash left the project half upgraded)");
    std::string error;
    ok &= Check(RecoverInterruptedProjectUpgrade(root, error) && Snapshot(root) == original,
                "the interrupted upgrade is put back byte for byte: " + error);

    // Native assets: model and image sources become .hemesh/.hetexture, asset documents point at them, legacy
    // settings sidecars move into them; scripts keep naming the files they read.
    fs::remove_all(root);
    Write(root / "project.heproject", "{\"name\":\"Native\"}");
    Write(root / "assets/models/Crate.obj", "v 0 0 0\nv 1 0 0\nv 1 1 0\nvt 0 0\nvt 1 0\nvt 1 1\nvn 0 0 1\nf 1/1/1 2/2/1 3/3/1\n");
    Write(root / "assets/models/Crate.obj.hpmesh", R"({"schema":"HephaestusMesh","appliedMaterialPaths":["assets/materials/Hull.hematerial"]})");
    {
        const unsigned char png[] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A, 0, 0, 0, 0x0D, 'I', 'H', 'D', 'R', 0, 0, 0, 1, 0, 0, 0, 1, 8, 6, 0, 0, 0,
                                     0x1F, 0x15, 0xC4, 0x89, 0, 0, 0, 0x0D, 'I', 'D', 'A', 'T', 0x78, 0x9C, 0x63, 0xF8, 0xCF, 0xC0, 0xF0,
                                     0x1F, 0, 0x05, 0x00, 0x01, 0xFF, 0x89, 0x99, 0x3D, 0x1D, 0, 0, 0, 0, 'I', 'E', 'N', 'D', 0xAE, 0x42, 0x60, 0x82};
        fs::create_directories(root / "assets/textures");
        std::ofstream(root / "assets/textures/Hull.png", std::ios::binary).write(reinterpret_cast<const char*>(png), sizeof png);
    }
    Write(root / "assets/materials/Hull.hematerial", "{\"albedoTexturePath\": \"assets/textures/Hull.png\"}");
    Write(root / "assets/scenes/Ship.hpscene", "{\"entities\":[{\"components\":{\"MeshRenderer\":{\"meshAssetPath\":\"assets/models/Crate.obj\"}}}]}");
    Write(root / "assets/scripts/Ui.lua", "local icon = 'assets/textures/Hull.png'\n");
    const auto nativeBefore = Snapshot(root);
    const ProjectUpgradeResult stopped = UpgradeProject(root, [](const std::string& s) { return s.rfind("rewrite", 0) == 0; });
    ok &= Check(!stopped.success && Snapshot(root) == nativeBefore && !fs::exists(root / "assets/models/Crate.hemesh"),
                "a failure after importing removes the new assets and leaves every file as it was");
    const ProjectUpgradeResult native = UpgradeProject(root);
    ok &= Check(native.success && native.complete && native.plan.imports.size() == 2, "both sources imported: " + native.error);
    ok &= Check(Read(root / "assets/scenes/Ship.hescene").find("\"assets/models/Crate.hemesh\"") != std::string::npos &&
                    Read(root / "assets/materials/Hull.hematerial") == "{\"albedoTexturePath\": \"assets/textures/Hull.hetexture\"}",
                "scenes and materials point at the native assets");
    ok &= Check(Read(root / "assets/scripts/Ui.lua") == "local icon = 'assets/textures/Hull.png'\n" && fs::exists(root / "assets/textures/Hull.png") &&
                    fs::exists(root / "assets/models/Crate.obj"),
                "scripts and sources are left as they are");
    ok &= Check(!fs::exists(root / "assets/models/Crate.obj.hpmesh") &&
                    Read(root / "assets/models/Crate.hemesh").find("assets/materials/Hull.hematerial") != std::string::npos &&
                    fs::exists(root / "assets/models/Crate.hemesh.hedata") && fs::exists(root / "assets/textures/Hull.hetexture.hedata"),
                "the mesh asset holds the sidecar's settings, the sidecar is retired, payloads are written");
    ok &= Check(!PlanProjectUpgrade(root).Needed(), "nothing is left to do");

    // Moving, renaming and trashing keep a native asset whole: its payload goes with it, its source stays found.
    {
        AssetOperationService ops;
        ops.SetProjectRoot(root);
        const auto renamed = ops.RenameAsset("assets/models/Crate.hemesh", "assets/models/Box.hemesh");
        MeshData mesh;
        std::string loadError;
        ok &= Check(renamed.success && fs::exists(root / "assets/models/Box.hemesh.hedata") &&
                        !fs::exists(root / "assets/models/Crate.hemesh.hedata") &&
                        NativeAssets::SourceOf(root / "assets/models/Box.hemesh") == fs::absolute(root / "assets/models/Crate.obj").lexically_normal() &&
                        ModelImporter::LoadModel(root / "assets/models/Box.hemesh", mesh, loadError),
                    "renaming an asset moves its payload and keeps its source: " + renamed.error);
        const auto moved = ops.MoveAsset("assets/models/Crate.obj", "assets/sources/Crate.obj");
        ok &= Check(moved.success &&
                        NativeAssets::SourceOf(root / "assets/models/Box.hemesh") == fs::absolute(root / "assets/sources/Crate.obj").lexically_normal(),
                    "moving a source keeps its asset pointing at it: " + moved.error);
        const auto trashed = ops.MoveToTrash("assets/models/Box.hemesh");
        ok &= Check(trashed.success && !fs::exists(root / "assets/models/Box.hemesh.hedata"), "trashing an asset takes its payload");
        const auto restored = ops.RestoreFromTrash(trashed.opId);
        ok &= Check(restored.success && fs::exists(root / "assets/models/Box.hemesh.hedata"), "restoring brings both back");
    }

    fs::remove_all(root);
    return ok ? 0 : 1;
}
