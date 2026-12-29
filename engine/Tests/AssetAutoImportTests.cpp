// Automatic import: files placed under assets/ become native assets once they settle, changed sources reimport into
// the same asset, failures are not retried until the file changes, generated files are never sources, and a plugin's
// importer takes part.
#include "Assets/AssetAutoImport.h"
#include "Assets/MeshSettings.h"
#include "Assets/NativeAssets.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

namespace fs = std::filesystem;
using namespace Hephaestus;

namespace {

bool Check(bool condition, const std::string& message)
{
    std::cout << (condition ? "[PASS] " : "[FAIL] ") << message << '\n';
    return condition;
}

// Polls until the importer is idle and returns everything it reported.
std::vector<AutoImportEvent> Settle(AssetAutoImport& importer)
{
    std::vector<AutoImportEvent> events;
    for (int i = 0; i < 200; ++i) {
        for (auto& e : importer.Poll()) events.push_back(e);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        if (i > 6 && !importer.Busy()) {
            for (auto& e : importer.Poll()) events.push_back(e);
            break;
        }
    }
    return events;
}

const char* kObj = "v 0 0 0\nv 1 0 0\nv 1 1 0\nvt 0 0\nvt 1 0\nvt 1 1\nvn 0 0 1\nf 1/1/1 2/2/1 3/3/1\n";

} // namespace

int main()
{
    bool ok = true;
    const fs::path root = fs::temp_directory_path() / "hephaestus_auto_import_test";
    fs::remove_all(root);
    fs::create_directories(root / "assets/props");
    fs::create_directories(root / "assets/characters/.source/Hero");

    int pluginCalls = 0;
    AssetAutoImport importer(root);
    importer.SetStabilityWait(std::chrono::milliseconds(60));
    importer.SetExtraImporters({{"Test", {".xyz"}, [&](const fs::path& source, const fs::path& folder) {
                                     ++pluginCalls;
                                     std::ofstream(folder / (source.stem().string() + ".hematerial")) << "{}";
                                     return true;
                                 }}});

    // A file still being written is left alone until it settles.
    std::ofstream(root / "assets/props/Crate.obj") << "v 0 0 0\n";
    importer.Poll();
    std::ofstream(root / "assets/props/Crate.obj") << kObj;
    std::ofstream(root / "assets/characters/.source/Hero/mesh.obj") << kObj; // a character's own source: never imported
    std::ofstream(root / "assets/props/notes.txt") << "not an asset";
    std::ofstream(root / "assets/props/Thing.xyz") << "plugin format";
    auto events = Settle(importer);
    const fs::path crate = root / "assets/props/Crate.hemesh";
    ok &= Check(fs::exists(crate) && fs::exists(NativeAssets::PayloadPath(crate)), "a dropped model becomes a native asset");
    ok &= Check(!fs::exists(root / "assets/characters/.source/Hero/mesh.hemesh") && !fs::exists(root / "assets/props/notes.hemesh"),
                "characters' sources and unsupported files are not imported");
    ok &= Check(pluginCalls == 1 && fs::exists(root / "assets/props/Thing.hematerial"), "a plugin importer takes its format");
    bool reported = false;
    for (const auto& e : events) reported |= e.success && e.asset == crate && !e.reimport;
    ok &= Check(reported, "the import is reported");

    // Nothing more to do: no repeats, generated files are not sources.
    events = Settle(importer);
    ok &= Check(events.empty() && pluginCalls == 1, "settled files are not imported again");

    // A changed source reimports into the same asset; settings survive.
    const std::string id = NativeAssets::AssetIdOf(crate);
    MeshLodSettings lod;
    lod.maxLevels = 3;
    std::string error;
    MeshSettings::SaveLodSettings(crate, lod, error);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    std::ofstream(root / "assets/props/Crate.obj", std::ios::app) << "v 2 2 0\nf 2/2/1 4/3/1 3/3/1\n";
    events = Settle(importer);
    bool reimported = false;
    for (const auto& e : events) reimported |= e.success && e.reimport;
    ok &= Check(reimported && NativeAssets::AssetIdOf(crate) == id && MeshSettings::LoadLodSettings(crate).maxLevels == 3,
                "a changed source reimports into the same asset, keeping its ID and settings");

    // A broken file fails once and is not retried until it changes.
    std::ofstream(root / "assets/props/Broken.obj") << "this is not a model\n";
    events = Settle(importer);
    bool failed = false;
    for (const auto& e : events) failed |= !e.success && e.source.filename() == "Broken.obj";
    ok &= Check(failed && fs::exists(AssetAutoImport::FailuresPath(root)), "a failure is reported and recorded");
    events = Settle(importer);
    ok &= Check(events.empty(), "and not retried while the file is unchanged");
    {
        AssetAutoImport reopened(root);
        reopened.SetStabilityWait(std::chrono::milliseconds(60));
        ok &= Check(Settle(reopened).empty(), "not even after the project is opened again");
    }

    // A legacy sidecar written beside an imported source (a game module's) is folded into the asset.
    std::ofstream(root / "assets/props/Crate.obj.hpmesh") << R"({"schema":"HephaestusMesh","appliedMaterialPaths":["assets/m/New.hematerial"]})";
    Settle(importer);
    ok &= Check(!fs::exists(root / "assets/props/Crate.obj.hpmesh") &&
                    MeshSettings::LoadDefaultMaterials(crate) == std::vector<std::string>{"assets/m/New.hematerial"},
                "a sidecar written again by a tool updates the asset's settings");

    fs::remove_all(root);
    return ok ? 0 : 1;
}
