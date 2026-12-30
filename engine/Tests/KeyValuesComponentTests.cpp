#include "Scene/Components.h"
#include "Scene/Entity.h"
#include "Scene/Scene.h"
#include "Scene/SceneSerializer.h"

#include <filesystem>
#include <iostream>
#include <string>

namespace {

bool Check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "[FAIL] " << message << '\n';
    }
    return condition;
}

} // namespace

int main() {
    bool pass = true;
    Scene scene("KeyValues");
    Entity entity = scene.CreateEntity("EF#118 NPC_Foster foster");
    auto& keyValues = entity.AddComponent<KeyValuesComponent>();
    // Order and repeated keys are kept; quotes, backslashes and new lines survive.
    keyValues.values = {{"classname", "NPC_Foster"}, {"spawnscript", "voy4/foster1"}, {"message", "a \"quote\"\\n"},
                        {"target", "one"}, {"target", "two"}, {"empty", ""}};
    scene.CreateEntity("Plain").AddComponent<KeyValuesComponent>();

    const std::string saved = SceneSerializer(scene).SerializeToString();
    Scene loaded("Loaded");
    pass &= Check(SceneSerializer::DeserializeFromString(loaded, saved), "a scene with key values loads");
    std::size_t withValues = 0, empty = 0;
    for (auto handle : loaded.GetRegistry().view<KeyValuesComponent>()) {
        const auto& copy = loaded.GetRegistry().get<KeyValuesComponent>(handle);
        (copy.values.empty() ? empty : withValues) += 1;
        if (!copy.values.empty()) pass &= Check(copy.values == keyValues.values, "the pairs survive in order, as written");
    }
    pass &= Check(withValues == 1 && empty == 1, "an empty Key Values component survives too");

    const std::filesystem::path file = std::filesystem::temp_directory_path() / "hephaestus_keyvalues_test.hescene";
    pass &= Check(SceneSerializer(scene).Serialize(file), "the scene saves to a file");
    Scene fromFile("FromFile");
    pass &= Check(SceneSerializer::Deserialize(fromFile, file), "the saved file loads");
    std::error_code ec;
    std::filesystem::remove(file, ec);
    bool fileMatches = false;
    for (auto handle : fromFile.GetRegistry().view<KeyValuesComponent>()) {
        fileMatches = fileMatches || fromFile.GetRegistry().get<KeyValuesComponent>(handle).values == keyValues.values;
    }
    pass &= Check(fileMatches, "the file writer keeps the pairs as the string writer does");

    Scene bad("Bad");
    pass &= Check(!SceneSerializer::DeserializeFromString(bad, R"({"schema": "HephaestusScene", "version": 1, "name": "Bad",
  "entities": [{"id": 1, "name": "E", "parent": null, "components": {"KeyValues": {"values": [["only key"]]}}}]})"),
                  "a malformed pair is reported");

    if (pass) {
        std::cout << "KeyValuesComponentTests passed\n";
    }
    return pass ? 0 : 1;
}
