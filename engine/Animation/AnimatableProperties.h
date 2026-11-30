/**
 * @file AnimatableProperties.h
 * @brief The component properties animation can drive, with how to read and write each on an entity. The
 *        animation player, the Inspector's key buttons, automation and plugins all use this one list.
 */

#pragma once

#include <array>
#include <deque>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

class Entity;

namespace Hephaestus {

/// What one animated property holds. Numeric kinds animate with curves (one per channel); Bool, Int and String
/// change only at keys.
enum class AnimValueKind { Float, Vec2, Vec3, Vec4, Colour3, Colour4, Bool, Int, String };

int ChannelCount(AnimValueKind kind);
bool IsCurveKind(AnimValueKind kind);

/// Up to four floats for a numeric property; a Bool or Int is stored in channel 0.
using AnimValue = std::array<float, 4>;

struct AnimatableProperty {
    std::string component;   ///< the component's type name, as in scenes and automation ("Light")
    std::string path;        ///< the field's name in the component's saved data ("intensity")
    std::string displayName; ///< for the Inspector and the Sequencer ("Intensity")
    AnimValueKind kind = AnimValueKind::Float;
    std::string unit;        ///< shown beside values ("deg", "m", "mm"); empty when unitless
    bool hasRange = false;
    float minimum = 0.0f;
    float maximum = 0.0f;
    /// False when the entity lacks the component. Numeric kinds use `get`/`set`; String uses the text pair.
    std::function<bool(Entity&, AnimValue&)> get;
    std::function<bool(Entity&, const AnimValue&)> set;
    std::function<bool(Entity&, std::string&)> getText;
    std::function<bool(Entity&, const std::string&)> setText;
};

class AnimatablePropertyRegistry {
public:
    /// The engine's built-in properties plus any registered since (plugins, scripting languages).
    static AnimatablePropertyRegistry& Instance();

    /// Adds a property, or replaces the one with the same component and path. False when it is malformed.
    /// Properties never move, so pointers to them stay valid while the program runs.
    bool Register(AnimatableProperty property);
    /// Removes a property (a plugin's, when its session ends); Find no longer returns it.
    bool Unregister(std::string_view component, std::string_view path);
    const AnimatableProperty* Find(std::string_view component, std::string_view path) const;
    /// "Light.intensity" form, as tracks store it.
    const AnimatableProperty* Find(std::string_view componentDotPath) const;
    std::vector<const AnimatableProperty*> All() const;
    std::vector<const AnimatableProperty*> ForComponent(std::string_view component) const;

private:
    AnimatablePropertyRegistry();
    std::deque<AnimatableProperty> m_Properties; // a deque, so adding never moves the others
};

} // namespace Hephaestus
