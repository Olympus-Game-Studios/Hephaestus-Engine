#include "Scene/Components.h"
#include "Scene/Entity.h"
#include "Scene/PrefabComponentIO.h"
#include "Scene/Scene.h"
#include "Scene/SceneSerializer.h"

#include <cmath>
#include <iostream>
#include <string>

namespace {

bool Check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "[FAIL] " << message << '\n';
    }
    return condition;
}

bool Near(float a, float b) {
    return std::fabs(a - b) < 1.0e-4f;
}

} // namespace

int main() {
    bool pass = true;

    pass &= Check(Near(LightComponent().sunAngularDiameter, 1.0f), "a new light has a 1 degree sun");
    pass &= Check(!LightComponent().rayTracedShadows, "a new light uses shadow maps");
    pass &= Check(Near(LightComponent().shadowStrength, 1.0f),
                  "a new light's shadows block all of its light; sky light and GI fill them in");

    {
        Scene scene("RoundTrip");
        Entity sun = scene.CreateEntity("Sun");
        auto& light = sun.AddComponent<LightComponent>(LightComponent::CreateDirectional(Vec3(0, -1, 0)));
        light.sunAngularDiameter = 3.5f;
        light.castShadows = false;
        light.rayTracedShadows = true;

        const std::string saved = SceneSerializer(scene).SerializeToString();
        Scene loaded("Loaded");
        pass &= Check(SceneSerializer::DeserializeFromString(loaded, saved), "scene round trip loads");
        int count = 0;
        for (auto handle : loaded.GetRegistry().view<LightComponent>()) {
            const auto& copy = loaded.GetRegistry().get<LightComponent>(handle);
            ++count;
            pass &= Check(Near(copy.sunAngularDiameter, 3.5f) && !copy.castShadows && copy.rayTracedShadows,
                          "scene round trip keeps the sun size, cast shadows and ray-traced flags");
        }
        pass &= Check(count == 1, "one light after the round trip");

        PrefabComponentEntry entry;
        pass &= Check(PrefabComponentIO::CaptureComponent(sun, "Light", entry), "prefab captures the light");
        Entity target = loaded.CreateEntity("Target");
        target.AddComponent<LightComponent>();
        pass &= Check(PrefabComponentIO::ApplyEntry(target, entry) &&
                          Near(target.GetComponent<LightComponent>().sunAngularDiameter, 3.5f) &&
                          target.GetComponent<LightComponent>().rayTracedShadows,
                      "prefab data keeps the sun size and ray-traced flag");
    }

    {
        // Scenes saved before the sun size existed load with the default.
        const std::string legacy = R"({
  "name": "Legacy",
  "entities": [
    { "id": 1, "name": "Sun", "parent": null, "components": {
      "Light": { "type": "Directional", "shadow": { "castShadows": true, "maxDistance": 200 } } } }
  ]
})";
        Scene loaded("Legacy");
        pass &= Check(SceneSerializer::DeserializeFromString(loaded, legacy), "legacy scene loads");
        for (auto handle : loaded.GetRegistry().view<LightComponent>()) {
            const auto& light = loaded.GetRegistry().get<LightComponent>(handle);
            pass &= Check(Near(light.sunAngularDiameter, 1.0f) && Near(light.shadowMaxDistance, 200.0f) &&
                              !light.rayTracedShadows,
                          "a scene without a sun size or ray-traced flag keeps the defaults");
            pass &= Check(Near(light.shadowStrength, 0.7f), "a stored light without a shadow strength keeps the old default");
        }
        PrefabComponentEntry entry;
        entry.type = "Light";
        entry.data.type = JsonValue::Type::Object;
        Entity fromPrefab = loaded.CreateEntity("FromPrefab");
        pass &= Check(PrefabComponentIO::ApplyEntry(fromPrefab, entry) &&
                          Near(fromPrefab.GetComponent<LightComponent>().shadowStrength, 0.7f),
                      "and so does one in a prefab");
        Entity added = loaded.CreateEntity("Added");
        pass &= Check(PrefabComponentIO::ApplyComponentJson(added, "Light", entry.data, true) &&
                          Near(added.GetComponent<LightComponent>().shadowStrength, 1.0f),
                      "a light added now without one is a new light");
    }

    if (pass) {
        std::cout << "LightShadowSettingsTests passed\n";
    }
    return pass ? 0 : 1;
}
