#pragma once

#include <cstddef>

namespace Hephaestus {

// Viewport icons the editor draws for entities that have nothing else to see or click.
enum class EditorIcon : std::size_t {
    PointLight,
    SpotLight,
    DirectionalLight,
    AudioSource,
    ParticleEmitter,
    Environment,
    ProbeVolume,
    Script,
    Trigger,
    Count
};

// Image file name in editor/assets/billboards.
inline const char* EditorIconFileName(EditorIcon icon)
{
    switch (icon) {
        case EditorIcon::PointLight: return "PointLight.png";
        case EditorIcon::SpotLight: return "SpotLight.png";
        case EditorIcon::DirectionalLight: return "DirectionalLight.png";
        case EditorIcon::AudioSource: return "AudioSource.png";
        case EditorIcon::ParticleEmitter: return "ParticleEmitter.png";
        case EditorIcon::Environment: return "Environment.png";
        case EditorIcon::ProbeVolume: return "ProbeVolume.png";
        case EditorIcon::Script: return "Script.png";
        case EditorIcon::Trigger: return "Trigger.png";
        case EditorIcon::Count: break;
    }
    return "";
}

} // namespace Hephaestus
