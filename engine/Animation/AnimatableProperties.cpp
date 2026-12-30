#include "AnimatableProperties.h"

#include "../Scene/Components.h"
#include "../Scene/Entity.h"
#include "../Scene/Scene.h" // Entity's template members are defined here; GCC needs them in this file

#include <algorithm>
#include <cmath>
#include <utility>

namespace Hephaestus {

int ChannelCount(AnimValueKind kind)
{
    switch (kind) {
    case AnimValueKind::Vec2: return 2;
    case AnimValueKind::Vec3:
    case AnimValueKind::Colour3: return 3;
    case AnimValueKind::Vec4:
    case AnimValueKind::Colour4: return 4;
    case AnimValueKind::String: return 0;
    default: return 1;
    }
}

bool IsCurveKind(AnimValueKind kind)
{
    return kind != AnimValueKind::Bool && kind != AnimValueKind::Int && kind != AnimValueKind::String;
}

namespace {

constexpr float kDegrees = 57.29577951f;

// A float member of component C, scaled for display (radians shown as degrees).
template <typename C>
AnimatableProperty Float(const char* component, const char* path, const char* name, float C::*field,
                         const char* unit = "", float scale = 1.0f)
{
    AnimatableProperty p;
    p.component = component;
    p.path = path;
    p.displayName = name;
    p.kind = AnimValueKind::Float;
    p.unit = unit;
    p.get = [field, scale](Entity& e, AnimValue& v) {
        if (!e.HasComponent<C>()) return false;
        v[0] = e.GetComponent<C>().*field * scale;
        return true;
    };
    p.set = [field, scale](Entity& e, const AnimValue& v) {
        if (!e.HasComponent<C>()) return false;
        e.GetComponent<C>().*field = v[0] / scale;
        return true;
    };
    return p;
}

AnimatableProperty Range(AnimatableProperty p, float minimum, float maximum)
{
    p.hasRange = true;
    p.minimum = minimum;
    p.maximum = maximum;
    return p;
}

template <typename C>
AnimatableProperty Vector(const char* component, const char* path, const char* name, Vec3 C::*field,
                          AnimValueKind kind = AnimValueKind::Vec3, const char* unit = "", float scale = 1.0f)
{
    AnimatableProperty p;
    p.component = component;
    p.path = path;
    p.displayName = name;
    p.kind = kind;
    p.unit = unit;
    p.get = [field, scale](Entity& e, AnimValue& v) {
        if (!e.HasComponent<C>()) return false;
        const Vec3& value = e.GetComponent<C>().*field;
        v = {value.x * scale, value.y * scale, value.z * scale, 0.0f};
        return true;
    };
    p.set = [field, scale](Entity& e, const AnimValue& v) {
        if (!e.HasComponent<C>()) return false;
        e.GetComponent<C>().*field = Vec3(v[0] / scale, v[1] / scale, v[2] / scale);
        return true;
    };
    return p;
}

template <typename C>
AnimatableProperty Colour4(const char* component, const char* path, const char* name, Vec4 C::*field)
{
    AnimatableProperty p;
    p.component = component;
    p.path = path;
    p.displayName = name;
    p.kind = AnimValueKind::Colour4;
    p.get = [field](Entity& e, AnimValue& v) {
        if (!e.HasComponent<C>()) return false;
        const Vec4& value = e.GetComponent<C>().*field;
        v = {value.x, value.y, value.z, value.w};
        return true;
    };
    p.set = [field](Entity& e, const AnimValue& v) {
        if (!e.HasComponent<C>()) return false;
        e.GetComponent<C>().*field = Vec4(v[0], v[1], v[2], v[3]);
        return true;
    };
    return p;
}

template <typename C>
AnimatableProperty Boolean(const char* component, const char* path, const char* name, bool C::*field)
{
    AnimatableProperty p;
    p.component = component;
    p.path = path;
    p.displayName = name;
    p.kind = AnimValueKind::Bool;
    p.get = [field](Entity& e, AnimValue& v) {
        if (!e.HasComponent<C>()) return false;
        v[0] = e.GetComponent<C>().*field ? 1.0f : 0.0f;
        return true;
    };
    p.set = [field](Entity& e, const AnimValue& v) {
        if (!e.HasComponent<C>()) return false;
        e.GetComponent<C>().*field = v[0] >= 0.5f;
        return true;
    };
    return p;
}

// Environment post-processing lives one struct down.
AnimatableProperty Post(const char* path, const char* name, float EnvironmentComponent::PostProcess::*field)
{
    AnimatableProperty p;
    p.component = "Environment";
    p.path = std::string("postProcess.") + path; // as the scene saves it
    p.displayName = name;
    p.kind = AnimValueKind::Float;
    p.get = [field](Entity& e, AnimValue& v) {
        if (!e.HasComponent<EnvironmentComponent>()) return false;
        v[0] = e.GetComponent<EnvironmentComponent>().post.*field;
        return true;
    };
    p.set = [field](Entity& e, const AnimValue& v) {
        if (!e.HasComponent<EnvironmentComponent>()) return false;
        e.GetComponent<EnvironmentComponent>().post.*field = v[0];
        return true;
    };
    return p;
}

} // namespace

AnimatablePropertyRegistry::AnimatablePropertyRegistry()
{
    using T = TransformComponent;
    // Rotation is stored in radians and animated in degrees, so values read the way the Inspector shows them.
    Register(Vector<T>("Transform", "position", "Position", &T::position, AnimValueKind::Vec3, "m"));
    Register(Vector<T>("Transform", "rotation", "Rotation", &T::rotation, AnimValueKind::Vec3, "deg", kDegrees));
    Register(Vector<T>("Transform", "scale", "Scale", &T::scale));

    using Cam = CameraComponent;
    Register(Range(Float<Cam>("Camera", "fov", "Field of View", &Cam::fov, "deg"), 1.0f, 179.0f));
    Register(Float<Cam>("Camera", "nearPlane", "Near Clip", &Cam::nearPlane, "m"));
    Register(Float<Cam>("Camera", "farPlane", "Far Clip", &Cam::farPlane, "m"));
    Register(Boolean<Cam>("Camera", "physical", "Physical Lens", &Cam::physical));
    Register(Range(Float<Cam>("Camera", "focalLengthMm", "Focal Length", &Cam::focalLengthMm, "mm"), 1.0f, 2000.0f));
    Register(Float<Cam>("Camera", "sensorWidthMm", "Sensor Width", &Cam::sensorWidthMm, "mm"));
    Register(Float<Cam>("Camera", "sensorHeightMm", "Sensor Height", &Cam::sensorHeightMm, "mm"));
    Register(Range(Float<Cam>("Camera", "aperture", "Aperture", &Cam::aperture, "f"), 0.5f, 64.0f));
    Register(Float<Cam>("Camera", "focusDistance", "Focus Distance", &Cam::focusDistance, "m"));
    Register(Range(Float<Cam>("Camera", "shutterAngle", "Shutter Angle", &Cam::shutterAngle, "deg"), 0.0f, 360.0f));
    Register(Boolean<Cam>("Camera", "depthOfField", "Depth of Field", &Cam::depthOfField));
    Register(Boolean<Cam>("Camera", "motionBlur", "Motion Blur", &Cam::motionBlur));

    using L = LightComponent;
    Register(Boolean<L>("Light", "enabled", "Enabled", &L::enabled));
    Register(Vector<L>("Light", "color", "Colour", &L::color, AnimValueKind::Colour3));
    Register(Float<L>("Light", "intensity", "Intensity", &L::intensity));
    Register(Float<L>("Light", "range", "Range", &L::range, "m"));
    Register(Float<L>("Light", "innerConeAngle", "Inner Cone", &L::innerConeAngle, "deg", kDegrees));
    Register(Float<L>("Light", "outerConeAngle", "Outer Cone", &L::outerConeAngle, "deg", kDegrees));
    Register(Vector<L>("Light", "direction", "Direction", &L::direction));
    Register(Range(Float<L>("Light", "shadowStrength", "Shadow Strength", &L::shadowStrength), 0.0f, 1.0f));

    using M = MaterialComponent;
    Register(Vector<M>("Material", "albedo", "Base Colour", &M::albedo, AnimValueKind::Colour3));
    Register(Vector<M>("Material", "emissive", "Emissive Colour", &M::emissive, AnimValueKind::Colour3));
    Register(Float<M>("Material", "emissiveStrength", "Emissive Strength", &M::emissiveStrength));
    Register(Range(Float<M>("Material", "metallic", "Metallic", &M::metallic), 0.0f, 1.0f));
    Register(Range(Float<M>("Material", "roughness", "Roughness", &M::roughness), 0.0f, 1.0f));
    Register(Range(Float<M>("Material", "opacity", "Opacity", &M::opacity), 0.0f, 1.0f));
    Register(Range(Float<M>("Material", "ao", "Ambient Occlusion", &M::ao), 0.0f, 1.0f));
    Register(Float<M>("Material", "specular", "Specular", &M::specular));
    Register(Float<M>("Material", "reflectionStrength", "Reflection Strength", &M::reflectionStrength));
    Register(Float<M>("Material", "emissiveLight", "Lights Surroundings", &M::emissiveLight));

    using P = ParticleEmitterComponent;
    Register(Float<P>("ParticleEmitter", "rate", "Emission Rate", &P::rate, "/s"));
    Register(Float<P>("ParticleEmitter", "sizeStart", "Start Size", &P::sizeStart, "m"));
    Register(Float<P>("ParticleEmitter", "sizeEnd", "End Size", &P::sizeEnd, "m"));
    Register(Float<P>("ParticleEmitter", "speedMin", "Minimum Speed", &P::speedMin, "m/s"));
    Register(Float<P>("ParticleEmitter", "speedMax", "Maximum Speed", &P::speedMax, "m/s"));
    Register(Float<P>("ParticleEmitter", "lifetimeMin", "Minimum Lifetime", &P::lifetimeMin, "s"));
    Register(Float<P>("ParticleEmitter", "lifetimeMax", "Maximum Lifetime", &P::lifetimeMax, "s"));
    Register(Float<P>("ParticleEmitter", "spreadDegrees", "Spread", &P::spreadDegrees, "deg"));
    Register(Float<P>("ParticleEmitter", "gravity", "Gravity", &P::gravity));
    Register(Float<P>("ParticleEmitter", "drag", "Drag", &P::drag));
    Register(Colour4<P>("ParticleEmitter", "colorStart", "Start Colour", &P::colorStart));
    Register(Colour4<P>("ParticleEmitter", "colorEnd", "End Colour", &P::colorEnd));

    using A = AudioSourceComponent;
    Register(Range(Float<A>("AudioSource", "volume", "Volume", &A::volume), 0.0f, 1.0f));

    using E = EnvironmentComponent;
    Register(Vector<E>("Environment", "solidColor", "Background Colour", &E::solidColor, AnimValueKind::Colour3));
    Register(Float<E>("Environment", "hdriIntensity", "Sky Intensity", &E::hdriIntensity));
    Register(Float<E>("Environment", "rotationYaw", "Sky Rotation", &E::rotationYaw, "deg"));
    Register(Float<E>("Environment", "reflectionIntensity", "Reflection Intensity", &E::reflectionIntensity));
    using PP = EnvironmentComponent::PostProcess;
    Register(Post("exposure", "Exposure", &PP::exposure));
    Register(Post("contrast", "Contrast", &PP::contrast));
    Register(Post("saturation", "Saturation", &PP::saturation));
    Register(Post("vignette", "Vignette", &PP::vignette));
    Register(Post("grain", "Grain", &PP::grain));
    Register(Post("bloomIntensity", "Bloom Intensity", &PP::bloomIntensity));
    Register(Post("bloomThreshold", "Bloom Threshold", &PP::bloomThreshold));
    Register(Post("bloomRadius", "Bloom Radius", &PP::bloomRadius));
    {
        AnimatableProperty filter;
        filter.component = "Environment";
        filter.path = "postProcess.colorFilter";
        filter.displayName = "Colour Filter";
        filter.kind = AnimValueKind::Colour3;
        filter.get = [](Entity& e, AnimValue& v) {
            if (!e.HasComponent<E>()) return false;
            const Vec3& c = e.GetComponent<E>().post.colorFilter;
            v = {c.x, c.y, c.z, 0.0f};
            return true;
        };
        filter.set = [](Entity& e, const AnimValue& v) {
            if (!e.HasComponent<E>()) return false;
            e.GetComponent<E>().post.colorFilter = Vec3(v[0], v[1], v[2]);
            return true;
        };
        Register(std::move(filter));
    }
}

AnimatablePropertyRegistry& AnimatablePropertyRegistry::Instance()
{
    static AnimatablePropertyRegistry registry;
    return registry;
}

bool AnimatablePropertyRegistry::Register(AnimatableProperty property)
{
    if (property.component.empty() || property.path.empty()) return false;
    const bool text = property.kind == AnimValueKind::String;
    if (text ? !(property.getText && property.setText) : !(property.get && property.set)) return false;
    for (AnimatableProperty& existing : m_Properties) {
        if (existing.component == property.component && existing.path == property.path) {
            existing = std::move(property);
            return true;
        }
    }
    m_Properties.push_back(std::move(property));
    return true;
}

namespace {
bool Live(const AnimatableProperty& p) { return p.get || p.getText; }
} // namespace

bool AnimatablePropertyRegistry::Unregister(std::string_view component, std::string_view path)
{
    for (AnimatableProperty& p : m_Properties) {
        if (p.component == component && p.path == path && Live(p)) {
            // Kept in place, without accessors, so pointers players hold stay valid; Register revives it.
            p.get = nullptr;
            p.set = nullptr;
            p.getText = nullptr;
            p.setText = nullptr;
            return true;
        }
    }
    return false;
}

const AnimatableProperty* AnimatablePropertyRegistry::Find(std::string_view component, std::string_view path) const
{
    for (const AnimatableProperty& p : m_Properties) {
        if (p.component == component && p.path == path) return Live(p) ? &p : nullptr;
    }
    return nullptr;
}

const AnimatableProperty* AnimatablePropertyRegistry::Find(std::string_view componentDotPath) const
{
    const size_t dot = componentDotPath.find('.');
    if (dot == std::string_view::npos) return nullptr;
    return Find(componentDotPath.substr(0, dot), componentDotPath.substr(dot + 1));
}

std::vector<const AnimatableProperty*> AnimatablePropertyRegistry::ForComponent(std::string_view component) const
{
    std::vector<const AnimatableProperty*> out;
    for (const AnimatableProperty& p : m_Properties) {
        if (p.component == component && Live(p)) out.push_back(&p);
    }
    return out;
}

std::vector<const AnimatableProperty*> AnimatablePropertyRegistry::All() const
{
    std::vector<const AnimatableProperty*> out;
    for (const AnimatableProperty& p : m_Properties) {
        if (Live(p)) out.push_back(&p);
    }
    return out;
}

} // namespace Hephaestus
