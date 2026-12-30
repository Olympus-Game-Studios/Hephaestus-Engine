// Scene load scaling: deserialize generated scenes of increasing size and check
// that per-entity cost stays roughly flat (no hidden O(N^2) work on load).
#include "Scene/Components.h"
#include "Scene/Json.h"
#include "Scene/Scene.h"
#include "Scene/SceneLifecycleTrace.h"
#include "Scene/SceneSerializer.h"

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

double MsSince(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

// Same entity shape as tools/rendering_baseline.py Bench_Geometry.
std::string MakeScene(int count)
{
    std::ostringstream out;
    out << "{\"scene\":{\"name\":\"Scale\",\"version\":\"1.0\"},\"entities\":[";
    for (int i = 0; i < count; ++i) {
        if (i) out << ',';
        out << "{\"id\":" << i + 1 << ",\"name\":\"Sphere_" << i << "\",\"parent\":" << (i % 10 == 9 ? std::to_string(i) : "null")
            << ",\"components\":{\"Transform\":{\"position\":[" << i % 100 << ",0.5," << i / 100
            << "],\"rotation\":[0,0,0],\"scale\":[0.9,0.9,0.9]},"
               "\"MeshRenderer\":{\"visible\":true,\"meshSource\":\"builtin://sphere\",\"backfaceCulling\":true},"
               "\"Material\":{\"albedo\":[0.7,0.3,0.6],\"metallic\":0.0,\"roughness\":0.5}}}";
    }
    out << "]}";
    return out.str();
}

bool ParsesNumbers()
{
    const std::string text = "{\"a\":-1.5e3,\"b\":[0,2.25 ,7],\"c\":{\"d\":1e-05},\"e\":42}";
    JsonValue value;
    std::string error;
    JsonParser parser(text);
    if (!parser.Parse(value, error)) {
        std::cerr << "[FAIL] number parse: " << error << '\n';
        return false;
    }
    const auto& b = value.Find("b")->AsArray();
    const bool ok = value.Find("a")->AsNumber() == -1500.0 && b.size() == 3 && b[1].AsNumber() == 2.25 &&
                    b[2].AsNumber() == 7.0 && value.Find("c")->Find("d")->AsNumber() == 1e-05 &&
                    value.Find("e")->AsNumber() == 42.0;
    JsonValue bare;
    const std::string bareText = "3.5";
    JsonParser bareParser(bareText);
    const bool bareOk = bareParser.Parse(bare, error) && bare.AsNumber() == 3.5;
    const std::string badText = "[1x]";
    JsonParser badParser(badText);
    const bool badRejected = !badParser.Parse(bare, error);
    if (!ok || !bareOk || !badRejected) std::cerr << "[FAIL] number values\n";
    return ok && bareOk && badRejected;
}

bool Parse(const std::string& text, JsonValue& value)
{
    std::string error;
    JsonParser parser(text);
    return parser.Parse(value, error);
}

// The object storage changed from a hash map to an ordered vector (S1): lookups, duplicate keys, escapes,
// whitespace and malformed input must behave as before.
bool ParsesJsonCompatibly()
{
    bool ok = true;
    const auto check = [&](bool condition, const char* what) {
        if (!condition) std::cerr << "[FAIL] json: " << what << '\n';
        ok &= condition;
    };
    JsonValue value;
    check(Parse("{\"b\":1,\"a\":2,\"b\":3}", value) && value.Find("b")->AsNumber() == 1.0 &&
              value.AsObject().size() == 2,
          "a repeated key keeps its first value, like unordered_map::emplace");
    check(value.AsObject().begin()->first == "b", "members iterate in document order");
    check(Parse("\v{\f\"s\" :\t\"\\u00e9\\n\\\"x\\\"\\/\" \r\n}\n", value) &&
              value.Find("s")->AsString() == "\xc3\xa9\n\"x\"/",
          "escapes, unicode and C-locale whitespace");
    check(Parse("[1e999, -1e999, 1e-999, -0.0, 12345678901234567890]", value) &&
              value.AsArray()[0].AsNumber() > 1e308 && value.AsArray()[1].AsNumber() < -1e308 &&
              value.AsArray()[2].AsNumber() == 0.0 && value.AsArray()[4].AsNumber() == 12345678901234567890.0,
          "out-of-range numbers keep strtod's results");
    check(Parse("{\"deep\":{\"list\":[[],{},[{\"x\":true}],null,false]}}", value) &&
              value.Find("deep")->Find("list")->AsArray()[2].AsArray()[0].Find("x")->AsBool(),
          "nested containers");
    for (const char* bad : {"", "{", "[1,2", "{\"a\":1,}", "{\"a\" 1}", "\"open", "{} x", "[01x]", "{\"a\":tru}",
                            "{\"a\":\"\\q\"}", "{\"a\":\"\\u12\"}", "[-]", "{1:2}"}) {
        if (Parse(bad, value)) {
            std::cerr << "[FAIL] json: accepted malformed input: " << bad << '\n';
            ok = false;
        }
    }
    JsonValue built;
    built.type = JsonValue::Type::Object;
    built.objectValue["k"].numberValue = 1.0;
    built.objectValue["k"].numberValue = 2.0;
    check(built.objectValue.size() == 1 && built.objectValue.at("k").numberValue == 2.0 &&
              built.objectValue.erase("k") == 1 && built.objectValue.empty(),
          "operator[], at and erase keep map semantics");
    return ok;
}

// Malformed and truncated scene files report an error instead of loading a partial scene.
bool RejectsMalformedScenes(const fs::path& scratch)
{
    bool ok = true;
    const std::string valid = MakeScene(3);
    for (const std::string& bad : {valid.substr(0, valid.size() / 2), std::string("[]"), std::string("{\"name\":1}"),
                                   std::string("{\"entities\":[{\"name\":\"no id\"}]}")}) {
        const fs::path file = scratch / "malformed.hpscene";
        std::ofstream(file, std::ios::binary) << bad;
        Scene scene;
        std::string error;
        if (SceneSerializer::Deserialize(scene, file, error) || error.empty()) {
            std::cerr << "[FAIL] malformed scene loaded without an error: " << bad.substr(0, 40) << '\n';
            ok = false;
        }
    }
    Scene missing;
    std::string error;
    ok &= !SceneSerializer::Deserialize(missing, scratch / "does_not_exist.hpscene", error) && !error.empty();
    return ok;
}

struct Sample {
    int count = 0;
    double parseMs = 0.0;
    double loadMs = 0.0;
    double serializeMs = 0.0;   ///< Play start snapshot
    double restoreMs = 0.0;     ///< Play stop: clear and rebuild the same scene from the snapshot
};

} // namespace

int main(int argc, char** argv)
{
    const fs::path root = argc > 1 ? fs::path(argv[1]) : fs::current_path();
    const fs::path scratch = root / "build" / "scene_load_scaling_test_out";
    std::error_code ec;
    fs::create_directories(scratch, ec);

    std::vector<int> counts = {100, 400, 1000, 5000};
    if (const char* extra = std::getenv("HEPHAESTUS_SCENE_SCALING_COUNTS")) {
        counts.clear();
        std::istringstream list(extra);
        for (std::string item; std::getline(list, item, ',');) counts.push_back(std::stoi(item));
    }

    std::vector<Sample> samples;
    bool ok = ParsesNumbers() && ParsesJsonCompatibly() && RejectsMalformedScenes(scratch);
    for (int count : counts) {
        const fs::path file = scratch / ("scale_" + std::to_string(count) + ".hpscene");
        const std::string text = MakeScene(count);
        std::ofstream(file, std::ios::binary) << text;

        Sample sample{count};
        auto start = std::chrono::steady_clock::now();
        JsonValue value;
        std::string error;
        JsonParser parser(text);
        ok &= parser.Parse(value, error);
        sample.parseMs = MsSince(start);

        Scene scene;
        start = std::chrono::steady_clock::now();
        {
            Hephaestus::SceneLifecycleTrace trace("open", file.filename().string());
            if (!SceneSerializer::Deserialize(scene, file, error)) {
                std::cerr << "[FAIL] deserialize " << count << ": " << error << '\n';
                return 1;
            }
        }
        sample.loadMs = MsSince(start);

        start = std::chrono::steady_clock::now();
        const std::string snapshot = SceneSerializer(scene).SerializeToString();
        sample.serializeMs = MsSince(start);
        start = std::chrono::steady_clock::now();
        {
            Hephaestus::SceneLifecycleTrace trace("restore", file.filename().string());
            scene.Clear();
            if (!SceneSerializer::DeserializeFromString(scene, snapshot)) {
                std::cerr << "[FAIL] restore " << count << '\n';
                return 1;
            }
        }
        sample.restoreMs = MsSince(start);
        // Ids are only document keys: every load renumbers them, so compare canonical forms (each text loaded into
        // a fresh scene and written again).
        const auto canonical = [](const std::string& text) {
            Scene fresh;
            return SceneSerializer::DeserializeFromString(fresh, text) ? SceneSerializer(fresh).SerializeToString()
                                                                       : std::string();
        };
        const std::string expected = canonical(snapshot);
        if (expected.empty() || canonical(SceneSerializer(scene).SerializeToString()) != expected) {
            std::cerr << "[FAIL] restoring the snapshot changed the scene at " << count << " entities\n";
            ok = false;
        }
        const auto entities = scene.GetRegistry().view<TagComponent>().size();
        if (entities != static_cast<size_t>(count)) {
            std::cerr << "[FAIL] expected " << count << " entities, got " << entities << '\n';
            ok = false;
        }
        std::cout << count << " entities: parse " << sample.parseMs << " ms, deserialize " << sample.loadMs
                  << " ms (" << sample.loadMs * 1000.0 / count << " us/entity), snapshot " << sample.serializeMs
                  << " ms (" << snapshot.size() / 1024 << " KiB), restore " << sample.restoreMs << " ms\n";
        samples.push_back(sample);
    }

    // shortcut: wall-clock bound, generous to tolerate noisy CI; a quadratic load fails it by ~10x at 5000.
    const Sample& small = samples[1];
    const Sample& large = samples.back();
    const auto checkGrowth = [&](const char* what, double Sample::*field) {
        const double growth = ((large.*field) / large.count) / ((small.*field) / small.count);
        if (growth > 4.0) {
            std::cerr << "[FAIL] per-entity " << what << " cost grew " << growth << "x from " << small.count
                      << " to " << large.count << " entities\n";
            ok = false;
        }
    };
    checkGrowth("load", &Sample::loadMs);
    checkGrowth("snapshot", &Sample::serializeMs);
    checkGrowth("restore", &Sample::restoreMs);
    if (ok) std::cout << "SceneLoadScalingTests passed.\n";
    return ok ? 0 : 1;
}
