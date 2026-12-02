// Canonical native extensions and their legacy aliases: one type per kind, canonical names written, legacy files still
// read and indexed, and a path named by either spelling finding the file that exists.
#include "Assets/AssetReferenceIndex.h"
#include "Assets/AssetTypes.h"
#include "Input/InputMap.h"
#include "Scene/PrefabSerializer.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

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

} // namespace

int main()
{
    bool ok = true;
    ok &= Check(CanonicalNativeExtension(".hpscene") == ".hescene" && CanonicalNativeExtension("a/B.HPPREFAB") == ".heprefab" &&
                    CanonicalNativeExtension(".hpblueprint") == ".heprefab" && CanonicalNativeExtension(".png") == ".png",
                "legacy extensions map to their canonical ones, others are unchanged");
    ok &= Check(AssetTypeFromExtension(".hpscene") == AssetType::Scene && AssetTypeFromExtension(".hescene") == AssetType::Scene &&
                    AssetTypeFromExtension(".hpcharacter") == AssetType::Character &&
                    AssetTypeFromExtension(".hecharacter") == AssetType::Character &&
                    AssetTypeFromExtension(".heinput") == AssetType::InputMap && AssetTypeFromExtension(".hekit") == AssetType::Kit,
                "both spellings are the same asset type");
    ok &= Check(HasNativeExtension("x/Level.hpscene", ".hescene") && !HasNativeExtension("x/Level.hpprefab", ".hescene") &&
                    CanonicalNativePath("x/Lamp.hpprefab") == fs::path("x/Lamp.heprefab"),
                "kind checks and canonical paths");
    ok &= Check(NativeFilePatterns(".heprefab") == "*.heprefab *.hpprefab *.hpblueprint", "dialog patterns, canonical first");

    const fs::path dir = fs::temp_directory_path() / "hephaestus_native_extension_test";
    fs::remove_all(dir);
    // A project not yet upgraded: legacy files, and code that already names the canonical ones.
    std::string error;
    {
        fs::create_directories(dir / "assets" / "prefabs");
        PrefabAsset lamp;
        lamp.guid = "lamp";
        lamp.name = "Lamp";
        lamp.rootNodeId = "root";
        PrefabNode root;
        root.id = "root";
        root.name = "Lamp";
        lamp.nodes.push_back(root);
        Check(PrefabSerializer::Serialize(lamp, dir / "assets" / "prefabs" / "Lamp.hpprefab", error), "a legacy prefab is written");
    }
    ok &= Check(ResolveNativeAssetPath(dir / "assets" / "prefabs" / "Lamp.heprefab") == dir / "assets" / "prefabs" / "Lamp.hpprefab",
                "a canonical name finds the legacy file");
    PrefabAsset prefab;
    ok &= Check(PrefabSerializer::Deserialize(prefab, dir / "assets" / "prefabs" / "Lamp.heprefab", error),
                "a prefab loads by the other spelling: " + error);
    // An upgraded project, and a script still naming the old file.
    fs::rename(dir / "assets" / "prefabs" / "Lamp.hpprefab", dir / "assets" / "prefabs" / "Lamp.heprefab");
    ok &= Check(ResolveNativeAssetPath(dir / "assets" / "prefabs" / "Lamp.hpprefab") == dir / "assets" / "prefabs" / "Lamp.heprefab",
                "a legacy name finds the renamed file");
    ok &= Check(ResolveNativeAssetPath(dir / "assets" / "missing.hpprefab") == dir / "assets" / "missing.hpprefab" &&
                    ResolveNativeAssetPath(dir / "assets" / "prefabs" / "Lamp.heprefab") == dir / "assets" / "prefabs" / "Lamp.heprefab",
                "existing and missing files are returned as named");
    {
        Hephaestus::InputMap saved = Hephaestus::InputMap::CreateDefault();
        ok &= Check(saved.Save(dir / "assets" / "input" / "Default.hpinput", error), "a legacy input profile is written");
        Hephaestus::InputMap loaded;
        ok &= Check(Hephaestus::InputMap::Load(dir / "assets" / "input" / "Default.heinput", loaded, error),
                    "the default canonical input profile finds a legacy one: " + error);
    }

    // The reference index reads legacy documents as their kind.
    Write(dir / "assets" / "scenes" / "Old.hpscene",
          R"({"entities":[],"prefabInstances":[{"prefabPath":"assets/prefabs/Lamp.heprefab"}]})");
    Hephaestus::AssetReferenceIndex index;
    index.ScanProject(dir);
    const auto referrers = index.GetReferrers("assets/prefabs/Lamp.heprefab");
    ok &= Check(!referrers.empty() && referrers.front().documentPath == "assets/scenes/Old.hpscene",
                "a legacy scene is indexed as a scene");

    fs::remove_all(dir);
    return ok ? 0 : 1;
}
