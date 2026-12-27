#include "Build/ProjectValidator.h"

#include <filesystem>
#include <fstream>
#include <iostream>

namespace fs = std::filesystem;
using namespace Hephaestus::Build;

namespace {

void Write(const fs::path& path, const std::string& text) {
    fs::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
}

bool Has(const std::vector<EditorProblem>& problems, const std::string& code,
         ProblemSeverity severity) {
    for (const auto& problem : problems) {
        if (problem.code == code && problem.severity == severity) {
            return true;
        }
    }
    return false;
}

bool Check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "[FAIL] " << message << '\n';
    }
    return condition;
}

} // namespace

int main() {
    const fs::path root = fs::temp_directory_path() / "hephaestus_project_validation_tests";
    fs::remove_all(root);
    Write(root / "project.heproject",
          R"({"name":"Tiny","defaultScene":"assets/scenes/Main.hpscene"})");
    Write(root / ".hephaestus" / "project_settings.json",
          R"({"projectInfo":{"defaultScene":"assets/scenes/Main.hpscene"}})");
    Write(root / "assets" / "scenes" / "Main.hpscene",
          R"({"entities":[{"meshSource":"assets/meshes/missing.glb","scriptPath":"assets/scripts/missing.lua","clipPath":"assets/audio/music.ogg","albedoTexturePath":"C:/outside/missing.png"}]})");
    Write(root / "assets" / "audio" / "music.ogg", "not real audio");
    Write(root / "assets" / "ui" / "Hud.hui",
          R"({"controller":"assets/scripts/missing-controller.lua","imageId":"assets/textures/missing-ui.png"})");
    Write(root / "assets" / "prefabs" / "Broken.hpprefab", "{ malformed");
    Write(root / "assets" / "characters" / "Ghost.hpcharacter",
          R"({"schema":"HephaestusCharacter","assetVersion":1,"skeleton":{"source":"assets/characters/.source/Ghost/mesh.glb"},"controller":{"scriptPath":"assets/characters/.source/Ghost/GhostCharacter.lua"}})");

    ProjectValidator validator;
    auto problems = validator.validate(root);
    bool ok = true;
    ok &= Check(Has(problems, "ASSET_REFERENCE_MISSING", ProblemSeverity::Error),
                "missing referenced file is an error");
    ok &= Check(Has(problems, "AUDIO_OGG_UNSUPPORTED", ProblemSeverity::Error),
                "referenced ogg is an error");
    ok &= Check(Has(problems, "ASSET_JSON_MALFORMED", ProblemSeverity::Error),
                "malformed indexed document is an error");
    ok &= Check(Has(problems, "ASSET_PATH_EXTERNAL", ProblemSeverity::Error),
                "external absolute path is an error");
    ok &= Check(!Has(problems, "STARTUP_SCENE_MISSING", ProblemSeverity::Error),
                "existing startup scene is accepted");
    ok &= Check(!Has(problems, "MATERIAL_UNSUPPORTED", ProblemSeverity::Error),
                "a project without materials has no material problems");

    // Textures named only by a material's lightmap or layers are part of the project too.
    const auto missingTexture = [&](const std::string& name) {
        for (const EditorProblem& problem : problems) {
            if (problem.code == "ASSET_REFERENCE_MISSING" && problem.assetPath.find(name) != std::string::npos) return true;
        }
        return false;
    };
    Write(root / "assets" / "materials" / "Fire.hematerial",
          R"({"name":"Fire","useLightmap":true,"lightmapTexturePath":"assets/textures/GoneLightmap.png",
              "layers":[{"source":"texture","frames":["assets/textures/GoneLayer.png"]}]})");
    problems = validator.validate(root);
    ok &= Check(missingTexture("GoneLightmap.png"), "a missing lightmap is an error");
    ok &= Check(missingTexture("GoneLayer.png"), "a missing layer texture is an error");
    fs::remove(root / "assets" / "materials" / "Fire.hematerial");

    // Material compatibility (A4.6): an unknown required extension blocks packaging; an optional one warns, and
    // blocks only under the project's strict policy.
    Write(root / "assets" / "materials" / "Sparkle.hematerial",
          R"({"name":"Sparkle","extensions":{"vendor.sparkle":{"required":true}}})");
    Write(root / "assets" / "materials" / "Soft.hematerial",
          R"({"name":"Soft","extensions":{"vendor.soft":{}}})");
    problems = validator.validate(root);
    ok &= Check(Has(problems, "MATERIAL_UNSUPPORTED", ProblemSeverity::Error),
                "an unknown required extension is an error");
    ok &= Check(Has(problems, "MATERIAL_FEATURE_DISABLED", ProblemSeverity::Warning),
                "an unknown optional extension is a warning");
    ProjectValidationOptions strict;
    strict.strictMaterialCompatibility = true;
    problems = validator.validate(root, strict);
    ok &= Check(Has(problems, "MATERIAL_FEATURE_DISABLED", ProblemSeverity::Error),
                "a strict policy makes a disabled optional feature an error");
    Write(root / "project.heproject",
          R"({"name":"Tiny","defaultScene":"assets/scenes/Main.hpscene","materialCompatibility":{"strict":true}})");
    problems = validator.validate(root);
    ok &= Check(Has(problems, "MATERIAL_FEATURE_DISABLED", ProblemSeverity::Error),
                "the project's strict policy is read from .heproject");

    ok &= Check(!Has(problems, "GRAPHICS_SETTINGS_INVALID", ProblemSeverity::Error),
                "a project without graphics settings is valid");
    Write(root / ".hephaestus" / "graphics.json", R"({"defaultRenderer":"spectra.reference"})");
    ok &= Check(Has(validator.validate(root), "GRAPHICS_SETTINGS_INVALID", ProblemSeverity::Error),
                "a renderer that is not available is an error");
    Write(root / ".hephaestus" / "graphics.json", R"({"defaultRenderer":"standard.performance"})");
    ok &= Check(!Has(validator.validate(root), "GRAPHICS_SETTINGS_INVALID", ProblemSeverity::Error) &&
                    Has(validator.validate(root), "MATERIAL_UNSUPPORTED", ProblemSeverity::Error),
                "materials are validated against the renderers the project allows");

    Write(root / ".hephaestus" / "project_settings.json",
          R"({"projectInfo":{"defaultScene":"assets/scenes/Absent.hpscene"}})");
    problems = validator.validate(root);
    ok &= Check(Has(problems, "STARTUP_SCENE_MISSING", ProblemSeverity::Error),
                "settings defaultScene overrides project file");

    fs::remove_all(root);
    if (ok) {
        std::cout << "Project validation tests passed.\n";
    }
    return ok ? 0 : 1;
}
