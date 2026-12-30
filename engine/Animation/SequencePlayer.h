/**
 * @file SequencePlayer.h
 * @brief Plays an AnimationAsset on a scene: resolves its binding slots, sets the bound properties at a time,
 *        blends its layers, and fires the event, effect and character-clip keys that playback passes. The editor's
 *        scrub and Play use the same code, so what is previewed is what plays.
 */

#pragma once

#include "AnimatableProperties.h"
#include "AnimationAsset.h"
#include "../Scene/Entity.h"

#include <functional>
#include <string>
#include <vector>

class Scene;

namespace Hephaestus {

/// Calls `function` on `target`'s script; set by the host that runs scripts.
using SequenceEventHandler = std::function<void(Entity target, const std::string& function)>;

/// A property's value before a layer first changed it, so layers on a property no track sets blend from a fixed
/// base instead of compounding frame on frame. Kept per player (runtime only).
struct SequenceRestValue {
    entt::entity target = entt::null;
    const AnimatableProperty* property = nullptr;
    AnimValue value{};
};

/// Which keys FireRange fires: all of them (playback), preview-safe events only (scrubbing), or what a skip needs
/// for the end state to match watching to the end: essential events, and the last effect and character-clip key of
/// each track.
enum class FireFilter { All, PreviewSafe, Essential };

/// A title or subtitle on screen at a time, with its style's defaults filled in.
struct ActiveTitle {
    std::string text;
    std::string speaker;
    TitleStyle style = TitleStyle::Title;
    float x = 0.5f;
    float y = 0.5f;
    float size = 48.0f;
    uint32_t colour = 0xFFFFFFFFu;
    float opacity = 1.0f;
};

namespace SequencePlayer {

/// The entity a slot binds to: the owner for a `self` slot (or slot 0 of a clip), else by stable id, path, name.
Entity ResolveSlot(Scene& scene, Entity owner, const AnimationAsset& asset, uint32_t slot);
/// A descendant of `root` by a path of child names ("Engine/Nacelle_L"); empty is `root` itself.
Entity ResolveChild(Scene& scene, Entity root, const std::string& childPath);

/// Sets every bound property and layer to its value at `time`. With `sampleCharacterClips`, each Character also
/// poses on its latest clip key (the editor's scrub; Play lets the character system run the clip instead). When the
/// asset (or its playing shot) has camera cuts, the view is held on the cut camera (SetCinematicCamera) and released
/// before the first cut.
void Apply(Scene& scene, Entity owner, const AnimationAsset& asset, double time, std::vector<SequenceRestValue>& rest,
           bool sampleCharacterClips);

/// Calls `fn` for every (entity, property) the asset's tracks and layers would set, resolved as Apply does.
void ForEachBoundProperty(Scene& scene, Entity owner, const AnimationAsset& asset,
                          const std::function<void(Entity, const AnimatableProperty&)>& fn);

/// Fires the event, effect and character-clip keys with from < time <= to (so a negative `from` includes keys at
/// 0). `previewOnly` fires only preview-safe events, for scrubbing.
void FireRange(Scene& scene, Entity owner, const AnimationAsset& asset, double from, double to,
               const SequenceEventHandler& onEvent, FireFilter filter = FireFilter::All);

/// The shot a Shots track plays at `time` (the latest one started), its sequence and the time in it; null when none.
const AnimationSection* ActiveShot(const AnimationAsset& asset, double time, const AnimationAsset*& shot, double& local,
                                   std::shared_ptr<const AnimationAsset>& hold);

/// Titles and subtitles (from audio sections that have one) on screen at `time`, the playing shot's included.
void CollectTitles(const AnimationAsset& asset, double time, std::vector<ActiveTitle>& out);
/// Titles that start within `window` seconds after `time`, at opacity 0: drawn invisibly so their fonts are ready
/// before they fade in (a new font size is built when first drawn, a visible stall in a playing cinematic).
void CollectUpcomingTitles(const AnimationAsset& asset, double time, double window, std::vector<ActiveTitle>& out);

/// The style template's defaults: where it sits, how big it is.
ActiveTitle TitleTemplate(TitleStyle style);


} // namespace SequencePlayer

/// Editor preview of an asset: poses the scene at a time like Apply, but first remembers the value of every
/// property it is about to change, so Restore puts the scene back exactly. Nothing is keyed and no gameplay
/// event fires; only preview-safe events run, and only when a handler is given.
class AnimationPreview {
public:
    void Apply(Scene& scene, Entity owner, const AnimationAsset& asset, double time,
               const SequenceEventHandler& previewEvents = {});
    /// Puts back everything previewing changed (on stop, before Play, saving or switching scenes).
    void Restore(Scene& scene);
    /// Treats the property's current value as its own, so Restore keeps an edit made while previewing.
    void Adopt(Entity target, const AnimatableProperty& property);
    /// Puts the authored values back for a moment (saving, undo snapshots) and then the previewed ones again.
    void Suspend(Scene& scene, bool suspend);
    bool Active() const { return !m_Saved.empty(); }
    bool Touches(entt::entity target, const AnimatableProperty* property) const;

private:
    struct Saved {
        entt::entity target = entt::null;
        const AnimatableProperty* property = nullptr;
        AnimValue value{};
        std::string text;
        AnimValue previewValue{};
        std::string previewText;
    };
    std::vector<Saved> m_Saved;
    std::vector<SequenceRestValue> m_Rest;
    Scene* m_Scene = nullptr;
    std::uint64_t m_Generation = 0; ///< the scene's content generation when values were saved
    double m_LastTime = -1.0;
};
} // namespace Hephaestus
