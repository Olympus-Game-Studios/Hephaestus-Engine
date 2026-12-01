#include "Gfx/RenderQuality.h"

#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>

using namespace Hephaestus;

namespace {

bool Check(bool condition, const char* message) {
    if (!condition) {
        std::cerr << "[FAIL] " << message << '\n';
    }
    return condition;
}

} // namespace

static bool ShadowBudgets() {
    bool pass = true;
    pass &= Check(ResolveRenderQuality(RenderQuality::Low, true).shadowedPointLights == 0, "Low has no local shadow maps");
    pass &= Check(ResolveRenderQuality(RenderQuality::Medium, false).shadowedSpotLights == 4, "Medium halves the shadow budget");
    pass &= Check(ResolveRenderQuality(RenderQuality::Ultra, true).shadowedPointLights == 4, "High and Ultra keep the full budget");
    return pass;
}

int main() {
    bool pass = true;

    for (RenderQuality q : {RenderQuality::Low, RenderQuality::Medium, RenderQuality::High, RenderQuality::Ultra}) {
        pass &= Check(ParseRenderQuality(RenderQualityName(q)) == q, "every tier name parses back to its tier");
    }
    pass &= Check(ParseRenderQuality(" ultra ") == RenderQuality::Ultra && ParseRenderQuality("MEDIUM") == RenderQuality::Medium,
                  "parsing ignores case and spaces");
    pass &= Check(!ParseRenderQuality("Epic") && !ParseRenderQuality(""), "unknown names are rejected");

    pass &= Check(DefaultRenderQuality(true) == RenderQuality::High && DefaultRenderQuality(false) == RenderQuality::Medium,
                  "ray-tracing GPUs default to High, others to Medium");

    const RenderQualityProfile high = ResolveRenderQuality(RenderQuality::High, true);
    pass &= Check(high.rayTracing && high.lighting == RenderQuality::High && high.softSunShadows && high.localShadows,
                  "High on a ray-tracing GPU traces");
    const RenderQualityProfile ultraNoRt = ResolveRenderQuality(RenderQuality::Ultra, false);
    pass &= Check(!ultraNoRt.rayTracing && ultraNoRt.lighting == RenderQuality::Medium &&
                      ultraNoRt.requested == RenderQuality::Ultra,
                  "Ultra without ray tracing lights as Medium and remembers what was asked for");
    const RenderQualityProfile medium = ResolveRenderQuality(RenderQuality::Medium, true);
    pass &= Check(!medium.rayTracing && medium.softSunShadows && medium.localShadows,
                  "Medium uses baked GI and shadow maps even on a ray-tracing GPU");
    const RenderQualityProfile low = ResolveRenderQuality(RenderQuality::Low, true);
    pass &= ShadowBudgets();
    pass &= Check(!low.rayTracing && !low.softSunShadows && !low.localShadows,
                  "Low drops soft sun shadows and point and spot shadows");

    {
        const auto file = std::filesystem::temp_directory_path() / "hephaestus_quality_test" / "graphics.ini";
        std::filesystem::remove_all(file.parent_path());
        pass &= Check(!ReadRenderQualityFile(file), "a missing settings file gives no saved tier");
        pass &= Check(WriteRenderQualityFile(file, RenderQuality::Ultra) &&
                          ReadRenderQualityFile(file) == RenderQuality::Ultra,
                      "a saved tier reads back, creating its folder");
        {
            std::ofstream edited(file, std::ios::trunc);
            edited << "[Graphics]\nqualityHint = Ultra\n quality=low \r\n";
        }
        pass &= Check(ReadRenderQualityFile(file) == RenderQuality::Low,
                      "only the quality key counts, whatever the spacing and case");
        // Upscaling settings sit in the same file; saving the tier keeps them, and they keep the tier.
        pass &= Check(ReadUpscaleSettings(file).mode == UpscaleMode::Native, "no upscaling saved reads as Native");
        UpscaleSettings project;
        project.mode = UpscaleMode::Quality;
        project.upscaler = Upscaler::Fsr3;
        pass &= Check(ReadUpscaleSettings(file, project).mode == UpscaleMode::Quality &&
                          ReadUpscaleSettings(file, project).upscaler == Upscaler::Fsr3,
                      "keys a player has not saved keep the project's defaults");
        UpscaleSettings upscale;
        upscale.mode = UpscaleMode::Balanced;
        upscale.targetFps = 90.0f;
        upscale.upscaler = Upscaler::Fsr1;
        upscale.dynamicMin = 0.67f;
        upscale.dynamicMax = 0.9f;
        pass &= Check(WriteGraphicsSettings(file, RenderQuality::High, upscale), "graphics settings save");
        pass &= Check(WriteRenderQualityFile(file, RenderQuality::Medium), "the tier saves on its own");
        const UpscaleSettings read = ReadUpscaleSettings(file);
        pass &= Check(std::fabs(read.dynamicMin - 0.67f) < 0.006f && std::fabs(read.dynamicMax - 0.9f) < 0.006f,
                      "dynamic resolution limits save as percentages");
        pass &= Check(read.mode == UpscaleMode::Balanced && read.targetFps == 90.0f && read.upscaler == Upscaler::Fsr1 &&
                          ReadRenderQualityFile(file) == RenderQuality::Medium,
                      "changing the tier keeps the upscaling settings");
        std::filesystem::remove_all(file.parent_path());
    }
    for (UpscaleMode m : {UpscaleMode::Native, UpscaleMode::NativeAA, UpscaleMode::Quality, UpscaleMode::Balanced,
                          UpscaleMode::Performance, UpscaleMode::Dynamic}) {
        pass &= Check(ParseUpscaleMode(UpscaleModeName(m)) == m, "every upscaling mode name parses back");
    }
    pass &= Check(ParseUpscaleMode("native aa") == UpscaleMode::NativeAA && !ParseUpscaleMode("FSR"), "mode names are forgiving but checked");
    for (Upscaler u : {Upscaler::Engine, Upscaler::Fsr1, Upscaler::Fsr3}) {
        pass &= Check(ParseUpscaler(UpscalerName(u)) == u, "every upscaler name parses back");
    }
    pass &= Check(ParseUpscaler("FSR 3.1") == Upscaler::Fsr3 && ParseUpscaler("fsr 1") == Upscaler::Fsr1 && !ParseUpscaler("DLSS"),
                  "upscaler names are forgiving but checked");
    pass &= Check(UpscaleRenderScale(UpscaleMode::Native) == 1.0f && UpscaleRenderScale(UpscaleMode::Performance) == 0.5f &&
                      UpscaleRenderScale(UpscaleMode::Quality) > UpscaleRenderScale(UpscaleMode::Balanced),
                  "each mode draws a smaller share than the one before");

    if (pass) {
        std::cout << "RenderQualityTests passed\n";
    }
    return pass ? 0 : 1;
}
