#if HEPHAESTUS_EDITOR_QT_UI

#include "../../Audio/AudioEngine.h"
#include "SequencerDocument.h"

#include "EditorUndoCommand.h"

#include "../../Animation/AnimationEvaluator.h"
#include "../../Animation/AnimationLibrary.h"
#include "../../Animation/LegacyTimeline.h"
#include "../../Animation/Timeline.h"
#include "../../Scene/ActiveCameraSync.h"
#include "../../Core/EditorContext.h"
#include "../../Scene/Components.h"
#include "../../Scene/Entity.h"
#include "../../Scene/Scene.h"

#include <QFileInfo>
#include <QPointer>

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <tuple>
#include <unordered_set>

namespace Hephaestus {
namespace QtEditor {

namespace {

constexpr double kSameTime = 5e-4;

std::string NameOf(Scene& scene, entt::entity entity)
{
    const auto* tag = scene.GetRegistry().try_get<TagComponent>(entity);
    return tag ? tag->tag : std::string("Entity");
}

bool ValuesDiffer(const AnimValue& a, const AnimValue& b, int channels)
{
    for (int c = 0; c < channels; ++c) {
        if (std::fabs(a[c] - b[c]) > 1e-4f * std::max(1.0f, std::fabs(a[c]))) return true;
    }
    return false;
}

SequencerDocument* s_active = nullptr;

// Everything in an asset but its tracks (bindings, layers, markers, lengths): small, so kept whole.
AnimationAsset MetaOf(const AnimationAsset& a)
{
    AnimationAsset m;
    m.kind = a.kind;
    m.name = a.name;
    m.duration = a.duration;
    m.frameRate = a.frameRate;
    m.bindings = a.bindings;
    m.layers = a.layers;
    m.markers = a.markers;
    m.rangeStart = a.rangeStart;
    m.rangeEnd = a.rangeEnd;
    m.letterbox = a.letterbox;
    m.nextScene = a.nextScene;
    m.skipScene = a.skipScene;
    return m;
}

// One side of an animation edit: the asset's small parts, the tracks the edit changed (or every track when it
// added or removed some), and the Timeline's own fields.
struct AnimationSide {
    AnimationAsset meta;
    bool wholeTracks = false;
    std::vector<std::pair<uint32_t, AnimationTrack>> tracks;
    float duration = 0.0f;
    std::string animationPath;
    std::vector<BindingSlot> overrides;
    bool blockInput = false;
    bool skippable = false;
};

void DiffTracks(const AnimationAsset& before, const AnimationAsset& after, AnimationSide& b, AnimationSide& a)
{
    if (before.tracks.size() != after.tracks.size()) {
        b.wholeTracks = a.wholeTracks = true;
        for (uint32_t i = 0; i < before.tracks.size(); ++i) b.tracks.push_back({i, before.tracks[i]});
        for (uint32_t i = 0; i < after.tracks.size(); ++i) a.tracks.push_back({i, after.tracks[i]});
        return;
    }
    for (uint32_t i = 0; i < before.tracks.size(); ++i) {
        if (AnimationEdit::SameTrack(before.tracks[i], after.tracks[i])) continue;
        b.tracks.push_back({i, before.tracks[i]});
        a.tracks.push_back({i, after.tracks[i]});
    }
}

/**
 * Undo for a Sequencer edit without a scene snapshot. It finds the Timeline by its owner's stable id (undo of
 * other steps may have reloaded the scene) and puts back only what the edit changed: the touched tracks, the
 * asset's small parts and the Timeline's length, asset path and bindings. Edits that bind new objects (adding
 * stable ids to the scene) take a scene snapshot instead, so this never has scene components to restore.
 */
class AnimationEditUndo : public EditorUndoAction
{
public:
    AnimationEditUndo(uint64_t ownerId, std::string file, AnimationSide before, AnimationSide after, QPointer<SequencerDocument> doc)
        : m_ownerId(ownerId), m_file(std::move(file)), m_before(std::move(before)), m_after(std::move(after)), m_doc(doc) {}

    bool Undo(EditorContext* ctx, std::string& error) override { return Apply(ctx, m_before, error); }
    bool Redo(EditorContext* ctx, std::string& error) override { return Apply(ctx, m_after, error); }

private:
    bool Apply(EditorContext* ctx, const AnimationSide& side, std::string& error)
    {
        Scene* scene = ctx && ctx->HasActiveScene() ? ctx->GetActiveScene() : nullptr;
        TimelineComponent* timeline = nullptr;
        if (scene) {
            for (auto [entity, id] : scene->GetRegistry().view<StableIdComponent>().each()) {
                if (id.id == m_ownerId) timeline = scene->GetRegistry().try_get<TimelineComponent>(entity);
            }
        }
        if (!timeline) {
            error = "The animated object is no longer in the scene";
            return false;
        }
        AnimationAsset asset;
        if (!m_file.empty()) {
            const auto loaded = AnimationLibrary::Load(m_file, &error);
            if (!loaded) return false;
            asset = *loaded;
        } else {
            asset = std::move(timeline->sequence);
        }
        std::vector<AnimationTrack> tracks = std::move(asset.tracks);
        asset = side.meta;
        if (side.wholeTracks) {
            tracks.clear();
            for (const auto& [index, track] : side.tracks) tracks.push_back(track);
        } else {
            for (const auto& [index, track] : side.tracks) {
                if (index >= tracks.size()) {
                    error = "The animation changed in a way this step cannot undo";
                    return false;
                }
                tracks[index] = track;
            }
        }
        asset.tracks = std::move(tracks);
        if (!m_file.empty()) {
            if (!AnimationLibrary::Save(m_file, asset, error)) return false;
        } else {
            timeline->sequence = std::move(asset);
        }
        timeline->duration = side.duration;
        timeline->animationPath = side.animationPath;
        timeline->bindingOverrides = side.overrides;
        timeline->blockInput = side.blockInput;
        timeline->skippable = side.skippable;
        timeline->compiledValid = false;
        if (m_doc) m_doc->Reload();
        return true;
    }

    uint64_t m_ownerId;
    std::string m_file;
    AnimationSide m_before, m_after;
    QPointer<SequencerDocument> m_doc;
};

} // namespace

SequencerDocument* SequencerDocument::Active()
{
    return s_active;
}

SequencerDocument::SequencerDocument(std::function<EditorContext*()> context, std::function<bool()> isPlaying, QObject* parent)
    : QObject(parent)
    , m_context(std::move(context))
    , m_isPlaying(std::move(isPlaying))
{
    m_playTimer.setInterval(15);
    m_playTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_playTimer, &QTimer::timeout, this, [this]() { Tick(); });
    m_watchTimer.setInterval(100);
    connect(&m_watchTimer, &QTimer::timeout, this, [this]() {
        WatchForChanges();
        emit watched();
    });
    m_watchTimer.start();
    m_recordTimer.setInterval(33);
    m_recordTimer.setTimerType(Qt::PreciseTimer);
    connect(&m_recordTimer, &QTimer::timeout, this, [this]() { RecordSample(); });
    m_trailTimer.setSingleShot(true);
    m_trailTimer.setInterval(120);
    connect(&m_trailTimer, &QTimer::timeout, this, [this]() { emit trailChanged(); });
    connect(this, &SequencerDocument::assetChanged, this, [this]() { ScheduleTrail(); });
    connect(this, &SequencerDocument::opened, this, [this]() { ScheduleTrail(); });
    s_active = this;
}

SequencerDocument::~SequencerDocument()
{
    if (s_active == this) s_active = nullptr;
    EndPreview();
}

EditorContext* SequencerDocument::Context() const
{
    return m_context ? m_context() : nullptr;
}

Scene* SequencerDocument::GetScene() const
{
    EditorContext* ctx = Context();
    return ctx && ctx->HasActiveScene() ? ctx->GetActiveScene() : nullptr;
}

bool SequencerDocument::IsOpen() const
{
    return const_cast<SequencerDocument*>(this)->ResolveOwner();
}

TimelineComponent* SequencerDocument::Timeline() const
{
    if (!IsOpen()) return nullptr;
    return m_scene->GetRegistry().try_get<TimelineComponent>(m_owner);
}

bool SequencerDocument::ResolveOwner()
{
    Scene* scene = GetScene();
    if (!scene || scene != m_scene || m_owner == entt::null && m_ownerId == 0) return false;
    auto& reg = scene->GetRegistry();
    auto matches = [&](entt::entity e) {
        const auto* id = reg.try_get<StableIdComponent>(e);
        return reg.valid(e) && reg.all_of<TimelineComponent>(e) && id && id->id == m_ownerId;
    };
    if (m_owner != entt::null && matches(m_owner)) return true;
    // Undo and reload recreate entities: find the owner again by its stable id.
    for (auto [entity, id] : reg.view<StableIdComponent>().each()) {
        if (id.id == m_ownerId && reg.all_of<TimelineComponent>(entity)) {
            m_owner = entity;
            return true;
        }
    }
    return false;
}

void SequencerDocument::Open(entt::entity owner)
{
    Scene* scene = GetScene();
    if (owner == m_owner && scene == m_scene && ResolveOwner()) {
        Sync();
        return;
    }
    // Closing what is already closed changes nothing. The panel closes on every selection without a timeline, and
    // `opened` makes the Inspector rebuild, which selects again: announcing it here rebuilt the Inspector endlessly.
    if (owner == entt::null && m_owner == entt::null && m_ownerId == 0 && scene == m_scene) return;
    EndPreview();
    m_keys.clear();
    m_tracks.clear();
    m_shotStack.clear();
    m_scene = scene;
    m_owner = entt::null;
    m_ownerId = 0;
    if (scene && owner != entt::null && scene->GetRegistry().valid(owner) && scene->GetRegistry().all_of<TimelineComponent>(owner)) {
        m_owner = owner;
        // A stable id lets the Sequencer find its timeline again after undo; added without an undo step, as
        // selecting does not edit the scene in a way anyone would undo.
        m_ownerId = scene->EnsureStableId(Entity(owner, scene));
        const auto& timeline = scene->GetRegistry().get<TimelineComponent>(owner);
        m_source = timeline.animationPath.empty() ? Source::Embedded : Source::File;
        m_filePath = QString::fromStdString(timeline.animationPath);
        m_time = std::clamp(m_time, 0.0, static_cast<double>(std::max(timeline.duration, 0.0f)));
    }
    Reload();
    emit opened();
}

void SequencerDocument::Close()
{
    Open(entt::null);
}

void SequencerDocument::Sync()
{
    // Undo, redo and reloads replace the scene's contents: read the animation again.
    if (IsOpen() && m_loadedGeneration != m_scene->GetContentGeneration()) Reload();
}

void SequencerDocument::Reload()
{
    if (m_scene) m_loadedGeneration = m_scene->GetContentGeneration();
    m_asset = AnimationAsset{AnimationAssetKind::Sequence};
    if (TimelineComponent* timeline = Timeline()) {
        if (m_source == Source::File && !m_filePath.isEmpty()) {
            std::string error;
            if (const auto loaded = AnimationLibrary::Load(m_filePath.toStdString(), &error)) {
                m_asset = *loaded;
            } else {
                emit message(tr("Could not read %1: %2").arg(m_filePath, QString::fromStdString(error)));
            }
        } else {
            m_asset = timeline->sequence;
            m_asset.kind = AnimationAssetKind::Sequence;
        }
    }
    Refreshed();
}

void SequencerDocument::Compile()
{
    m_compiled = AnimationAsset{AnimationAssetKind::Sequence};
    m_previewAsset = &m_compiled;
    TimelineComponent* timeline = Timeline();
    if (!timeline) return;
    if (InShot()) {
        m_previewAsset = &m_asset; // a shot previews on its own
        return;
    }
    // Most timelines play only what is being edited: preview it directly rather than a copy.
    const bool onlyThis = timeline->tracks.empty() && timeline->bindingOverrides.empty() &&
                          (m_source == Source::Embedded ? timeline->animationPath.empty()
                                                        : timeline->sequence.tracks.empty() && timeline->sequence.layers.empty());
    if (onlyThis) {
        m_previewAsset = &m_asset;
        return;
    }
    // Otherwise what plays: the old tracks and the timeline's own sequence, then the file as edited here.
    TimelineComponent withoutFile = *timeline;
    withoutFile.animationPath.clear();
    if (m_source == Source::File) {
        m_compiled = ConvertLegacyTimeline(withoutFile);
        AnimationLibrary::AppendAsset(m_compiled, m_asset, &timeline->bindingOverrides);
    } else {
        withoutFile.sequence = m_asset;
        m_compiled = ConvertLegacyTimeline(withoutFile);
        if (!timeline->animationPath.empty()) {
            if (const auto file = AnimationLibrary::Load(timeline->animationPath)) {
                AnimationLibrary::AppendAsset(m_compiled, *file, &timeline->bindingOverrides);
            }
        }
    }
}

void SequencerDocument::Refreshed()
{
    Compile();
    // Drop selected keys that no longer exist.
    std::vector<AnimationEdit::KeyRef> kept;
    for (const auto& k : m_keys) {
        if (k.track < m_asset.tracks.size() && k.index < AnimationEdit::LaneTimes(m_asset.tracks[k.track], k.lane).size()) kept.push_back(k);
    }
    m_keys = std::move(kept);
    for (auto it = m_tracks.begin(); it != m_tracks.end();) it = *it >= m_asset.tracks.size() ? m_tracks.erase(it) : std::next(it);
    emit assetChanged();
    ApplyPreview();
}

bool SequencerDocument::EnterShot(uint32_t track, size_t index)
{
    if (track >= m_asset.tracks.size() || index >= m_asset.tracks[track].sections.size()) return false;
    const AnimationSection& shot = m_asset.tracks[track].sections[index];
    if (shot.clipPath.empty()) {
        emit message(tr("This shot is kept inside the sequence; only shots saved as files can be opened."));
        return false;
    }
    EndPreview();
    m_shotStack.push_back({m_source, m_filePath, m_time, QString::fromStdString(shot.name)});
    const double local = std::clamp(m_time - shot.time, 0.0, shot.length) * shot.speed + shot.clipIn;
    m_source = Source::File;
    m_filePath = QString::fromStdString(shot.clipPath);
    m_keys.clear();
    m_tracks.clear();
    m_time = local;
    Reload();
    emit opened();
    emit stateChanged();
    return true;
}

void SequencerDocument::ExitShot()
{
    if (m_shotStack.empty()) return;
    EndPreview();
    const ShotReturn back = m_shotStack.back();
    m_shotStack.pop_back();
    m_source = back.source;
    m_filePath = back.filePath;
    m_time = back.time;
    m_keys.clear();
    m_tracks.clear();
    Reload();
    emit opened();
    emit stateChanged();
}

QString SequencerDocument::Title() const
{
    if (!IsOpen()) return tr("No sequence");
    if (InShot()) return tr("Shot %1  ‹  back to the sequence").arg(QFileInfo(m_filePath).baseName());
    const QString owner = QString::fromStdString(NameOf(*m_scene, m_owner));
    if (m_source == Source::File) return QStringLiteral("%1  •  %2").arg(QFileInfo(m_filePath).fileName(), owner);
    return tr("%1  •  own sequence").arg(owner);
}

bool SequencerDocument::HasLegacyTracks() const
{
    const TimelineComponent* timeline = Timeline();
    return timeline && !timeline->tracks.empty();
}

bool SequencerDocument::ConvertLegacyTracks()
{
    TimelineComponent* timeline = Timeline();
    if (!timeline || timeline->tracks.empty()) return false;
    EditorUndoManager::PushSnapshot(Context(), "Convert Timeline tracks");
    TimelineComponent legacyOnly = *timeline;
    legacyOnly.sequence = AnimationAsset{AnimationAssetKind::Sequence};
    legacyOnly.animationPath.clear();
    AnimationAsset converted = ConvertLegacyTimeline(legacyOnly);
    AnimationLibrary::AppendAsset(converted, timeline->sequence);
    converted.duration = std::max(converted.duration, static_cast<double>(timeline->duration));
    timeline->sequence = std::move(converted);
    timeline->tracks.clear();
    timeline->compiledValid = false;
    Context()->MarkDirty();
    m_source = Source::Embedded;
    Reload();
    emit message(tr("The Timeline's tracks are now Sequencer tracks; they play exactly as before."));
    return true;
}

void SequencerDocument::UseEmbedded()
{
    m_source = Source::Embedded;
    m_keys.clear();
    Reload();
    emit stateChanged();
}

bool SequencerDocument::UseFile(const QString& portablePath, QString* error)
{
    TimelineComponent* timeline = Timeline();
    if (!timeline || portablePath.isEmpty()) return false;
    const std::string path = portablePath.toStdString();
    const std::filesystem::path file = AnimationLibrary::Resolve(path);
    std::error_code ec;
    const bool exists = std::filesystem::exists(file, ec);
    EditorUndoManager::PushSnapshotWithFileBackup(Context(), "Use animation asset", file.string());
    if (!exists) {
        // A new asset starts from the timeline's own sequence, which then moves into it.
        AnimationAsset asset = timeline->sequence;
        asset.kind = file.extension() == ".heanim" ? AnimationAssetKind::Clip : AnimationAssetKind::Sequence;
        asset.name = file.stem().string();
        if (asset.kind == AnimationAssetKind::Clip) {
            asset.bindings.clear();
            for (AnimationTrack& t : asset.tracks) t.slot = 0;
        }
        std::string message;
        if (!AnimationLibrary::Save(path, asset, message)) {
            if (error) *error = QString::fromStdString(message);
            EditorUndoManager::RestoreAndDiscardLastSnapshot(Context(), message);
            return false;
        }
        timeline->sequence = AnimationAsset{AnimationAssetKind::Sequence};
    }
    timeline->animationPath = path;
    timeline->compiledValid = false;
    Context()->MarkDirty();
    m_source = Source::File;
    m_filePath = portablePath;
    m_keys.clear();
    Reload();
    emit stateChanged();
    return true;
}

bool SequencerDocument::CreateTimelineOn(entt::entity entity)
{
    Scene* scene = GetScene();
    if (!scene || !scene->GetRegistry().valid(entity)) return false;
    if (!scene->GetRegistry().all_of<TimelineComponent>(entity)) {
        EditorUndoManager::PushSnapshot(Context(), "Add Timeline");
        auto& timeline = scene->GetRegistry().emplace<TimelineComponent>(entity);
        timeline.duration = 5.0f;
        Context()->MarkDirty();
    }
    m_scene = nullptr; // force a fresh open
    Open(entity);
    return IsOpen();
}

bool SequencerDocument::Edit(const QString& label, const std::function<bool(AnimationAsset&)>& fn)
{
    TimelineComponent* timeline = Timeline();
    EditorContext* ctx = Context();
    if (!timeline || !ctx) return false;
    if (m_isPlaying && m_isPlaying()) {
        emit message(tr("Stop Play to edit animation."));
        return false;
    }
    const std::string path = m_source == Source::File ? m_filePath.toStdString() : std::string();
    const std::filesystem::path file = path.empty() ? std::filesystem::path() : AnimationLibrary::Resolve(path);
    auto& reg = m_scene->GetRegistry();
    // Undo normally records only what the edit changes. Scenes with their own undo (the Prefab Editor) snapshot
    // up front as before.
    bool snapshotFirst = EditorUndoManager::UsesCustomHandler(ctx);
    if (snapshotFirst) {
        if (file.empty()) EditorUndoManager::PushSnapshot(ctx, label.toStdString());
        else EditorUndoManager::PushSnapshotWithFileBackup(ctx, label.toStdString(), file.string());
    }
    std::unordered_set<uint64_t> idsBefore;
    for (auto [entity, id] : reg.view<StableIdComponent>().each()) idsBefore.insert(id.id);
    AnimationSide before;
    before.duration = timeline->duration;
    before.animationPath = timeline->animationPath;
    before.overrides = timeline->bindingOverrides;
    before.blockInput = timeline->blockInput;
    before.skippable = timeline->skippable;

    AnimationAsset edited = m_asset;
    if (!fn(edited)) {
        if (snapshotFirst) EditorUndoManager::DiscardLastSnapshot(ctx);
        return false;
    }
    timeline = Timeline(); // the edit may have added components (stable ids)
    if (!timeline) return false;

    if (!snapshotFirst) {
        std::vector<std::pair<entt::entity, uint64_t>> added;
        for (auto [entity, id] : reg.view<StableIdComponent>().each()) {
            if (!idsBefore.count(id.id)) added.push_back({entity, id.id});
        }
        if (!added.empty()) {
            // The edit bound new objects: snapshot the scene as it was (without their new ids, the Timeline still
            // unchanged), then give the ids back. Undo then restores the scene exactly.
            for (const auto& [entity, id] : added) reg.remove<StableIdComponent>(entity);
            TimelineComponent* t = Timeline();
            const auto saved = std::make_tuple(t->duration, t->animationPath, t->bindingOverrides, t->blockInput, t->skippable);
            t->duration = before.duration;
            t->animationPath = before.animationPath;
            t->blockInput = before.blockInput;
            t->skippable = before.skippable;
            t->bindingOverrides = before.overrides;
            if (file.empty()) EditorUndoManager::PushSnapshot(ctx, label.toStdString());
            else EditorUndoManager::PushSnapshotWithFileBackup(ctx, label.toStdString(), file.string());
            for (const auto& [entity, id] : added) reg.emplace_or_replace<StableIdComponent>(entity).id = id;
            t = Timeline();
            std::tie(t->duration, t->animationPath, t->bindingOverrides, t->blockInput, t->skippable) = saved;
            timeline = t;
            snapshotFirst = true;
        }
    }

    // The timeline plays to its own duration: grow it to reach the last key.
    timeline->duration = std::max(timeline->duration, static_cast<float>(AnimationEdit::LastKeyTime(edited)));
    if (!snapshotFirst) {
        AnimationSide after;
        before.meta = MetaOf(m_asset);
        after.meta = MetaOf(edited);
        DiffTracks(m_asset, edited, before, after);
        after.duration = timeline->duration;
        after.animationPath = timeline->animationPath;
        after.overrides = timeline->bindingOverrides;
        after.blockInput = timeline->blockInput;
        after.skippable = timeline->skippable;
        EditorUndoManager::PushAction(ctx, label.toStdString(),
                                      std::make_shared<AnimationEditUndo>(m_ownerId, path, std::move(before), std::move(after),
                                                                          QPointer<SequencerDocument>(this)));
    }
    if (m_source == Source::File) {
        std::string error;
        if (!AnimationLibrary::Save(path, edited, error)) {
            emit message(tr("Could not save %1: %2").arg(m_filePath, QString::fromStdString(error)));
            return false;
        }
    } else {
        timeline->sequence = edited;
    }
    timeline->compiledValid = false;
    ctx->MarkDirty();
    // Show the result without reading it back from where it was written.
    m_asset = std::move(edited);
    if (m_scene) m_loadedGeneration = m_scene->GetContentGeneration();
    Refreshed();
    return true;
}

// ── Recording, baking and the motion trail ─────────────────────────────────────

bool SequencerDocument::StartRecording(std::vector<entt::entity> entities, entt::entity viewportCameraInto)
{
    Scene* scene = Context() && Context()->HasActiveScene() ? Context()->GetActiveScene() : nullptr;
    if (m_recording || !scene || (!IsOpen() && !(m_isPlaying && m_isPlaying()))) return false;
    if (viewportCameraInto != entt::null && std::find(entities.begin(), entities.end(), viewportCameraInto) == entities.end()) {
        entities.push_back(viewportCameraInto);
    }
    m_take.clear();
    auto& reg = scene->GetRegistry();
    for (entt::entity e : entities) {
        if (!reg.valid(e)) continue;
        Entity entity(e, scene);
        RecordedObject object;
        object.handle = e;
        if (const auto* id = reg.try_get<StableIdComponent>(e)) object.stableId = id->id;
        if (const auto* tag = reg.try_get<TagComponent>(e)) object.name = tag->tag;
        for (const AnimatableProperty* p : AnimatablePropertyRegistry::Instance().All()) {
            AnimValue v{};
            std::string text;
            const bool has = p->kind == AnimValueKind::String ? (p->getText && p->getText(entity, text)) : (p->get && p->get(entity, v));
            if (!has) continue;
            object.properties.push_back(p);
            AnimationEdit::RecordedChannel channel;
            channel.property = p->component + "." + p->path;
            object.channels.push_back(std::move(channel));
        }
        if (!object.properties.empty()) m_take.push_back(std::move(object));
    }
    if (m_take.empty()) return false;
    SetPlaying(false);
    m_recordingInPlay = m_isPlaying && m_isPlaying();
    m_recordCamera = viewportCameraInto;
    m_recordStart = m_recordingInPlay ? m_time : SnapTime(m_time);
    m_recording = true;
    m_recordClock.start();
    RecordSample();
    m_recordTimer.start();
    emit stateChanged();
    emit message(tr("Recording: move the object (or fly the viewport camera); press Record again to stop."));
    return true;
}

void SequencerDocument::RecordSample()
{
    Scene* scene = Context() && Context()->HasActiveScene() ? Context()->GetActiveScene() : nullptr;
    if (!m_recording || !scene) return;
    if (m_recordingInPlay && !(m_isPlaying && m_isPlaying())) {
        // Play stopped: the scene is back as authored; write the take now.
        StopRecording();
        return;
    }
    const double time = m_recordStart + m_recordClock.elapsed() / 1000.0;
    auto& reg = scene->GetRegistry();
    // The viewport camera flies the recorded camera.
    if (m_recordCamera != entt::null && reg.valid(m_recordCamera) && viewportCamera) {
        Vec3 position;
        float yaw = 0.0f, pitch = 0.0f;
        if (viewportCamera(position, yaw, pitch)) {
            Entity camera(m_recordCamera, scene);
            auto& t = camera.GetComponent<TransformComponent>();
            Entity parent = scene->GetParent(camera);
            t.position = parent ? Mat4::TransformPoint(Mat4::Invert(scene->GetWorldTransform(parent)), position) : position;
            constexpr float kDegToRad = 3.14159265358979f / 180.0f;
            t.rotation = Vec3(pitch * kDegToRad, yaw * kDegToRad, 0.0f);
        }
    }
    for (RecordedObject& object : m_take) {
        if (!reg.valid(object.handle)) continue;
        Entity entity(object.handle, scene);
        for (size_t i = 0; i < object.properties.size(); ++i) {
            const AnimatableProperty* p = object.properties[i];
            if (p->kind == AnimValueKind::String) {
                std::string text;
                if (p->getText && p->getText(entity, text)) object.channels[i].text.push_back({time, text});
            } else {
                AnimValue v{};
                if (p->get && p->get(entity, v)) object.channels[i].samples.push_back({time, v});
            }
        }
    }
    if (!m_recordingInPlay) {
        m_time = time;
        emit timeChanged(m_time);
    }
}

void SequencerDocument::StopRecording()
{
    if (!m_recording) return;
    if (!m_recordingInPlay) RecordSample();
    m_recordTimer.stop();
    m_recording = false;
    if (m_recordingInPlay && m_isPlaying && m_isPlaying()) {
        // Stopped during Play: the take is written once Play ends and the scene is back.
        QTimer* wait = new QTimer(this);
        wait->setInterval(100);
        connect(wait, &QTimer::timeout, this, [this, wait]() {
            if (m_isPlaying && m_isPlaying()) return;
            wait->deleteLater();
            QTimer::singleShot(50, this, [this]() { CommitTake(); });
        });
        wait->start();
    } else {
        CommitTake();
    }
    emit stateChanged();
}

void SequencerDocument::CommitTake()
{
    Scene* scene = Context() && Context()->HasActiveScene() ? Context()->GetActiveScene() : nullptr;
    std::vector<RecordedObject> take = std::move(m_take);
    m_take.clear();
    if (!scene || take.empty()) return;
    if (!IsOpen()) {
        emit message(tr("Open a sequence to keep the recording."));
        return;
    }
    // After Play the scene is reloaded: find each object again by its stable id, then by name.
    auto& reg = scene->GetRegistry();
    auto resolve = [&](const RecordedObject& object) -> Entity {
        if (object.stableId != 0) {
            for (auto [entity, id] : reg.view<StableIdComponent>().each()) {
                if (id.id == object.stableId) return {entity, scene};
            }
        }
        if (reg.valid(object.handle) && !m_recordingInPlay) return {object.handle, scene};
        return object.name.empty() ? Entity{} : scene->FindEntityByName(object.name);
    };
    int written = 0;
    std::string error;
    Edit(tr("Record"), [&](AnimationAsset& a) {
        for (const RecordedObject& object : take) {
            Entity entity = resolve(object);
            if (!entity) continue;
            uint32_t slot = 0;
            if (a.kind == AnimationAssetKind::Sequence) {
                slot = AnimationEdit::BindEntity(a, *scene, entity, Entity(m_owner, scene));
            } else if (static_cast<entt::entity>(entity) != m_owner) {
                continue;
            }
            for (const AnimationEdit::RecordedChannel& channel : object.channels) {
                if (AnimationEdit::ApplyRecording(a, slot, channel, recordSmoothing, recordTolerance, error)) ++written;
            }
        }
        return written > 0;
    });
    emit message(written > 0 ? tr("Recorded %n propert(ies) as keys.", nullptr, written)
                             : tr("Nothing changed while recording, so no keys were made."));
}

bool SequencerDocument::BakeTrackModifiers(uint32_t track)
{
    return Edit(tr("Bake modifiers"), [&](AnimationAsset& a) { return AnimationEdit::BakeModifiers(a, track, FrameRate()) > 0; });
}

bool SequencerDocument::BakeMotionTrack(uint32_t track)
{
    if (!IsOpen()) return false;
    std::string error;
    EndPreview(); // baked from the scene as authored
    const bool ok = Edit(tr("Bake motion"), [&](AnimationAsset& a) {
        return AnimationEdit::BakeMotion(a, *m_scene, Entity(m_owner, m_scene), track, FrameRate(), 0.0, Duration(), error);
    });
    if (!ok && !error.empty()) emit message(QString::fromStdString(error));
    return ok;
}

void SequencerDocument::SetShowMotionTrail(bool on)
{
    m_showTrail = on;
    emit trailChanged();
}

void SequencerDocument::ScheduleTrail()
{
    m_trailTimer.start();
}

void SequencerDocument::MotionTrail(std::vector<Vec3>& positions, std::vector<bool>& keyed)
{
    if (m_trailDrag.active) {
        positions = m_trailPositions; // unchanged until the dragged key is written
        keyed = m_trailKeyed;
        return;
    }
    positions.clear();
    keyed.clear();
    m_trailKeys.clear();
    m_trailPositions.clear();
    m_trailKeyed.clear();
    if (!m_showTrail || !IsOpen() || m_recording || (m_isPlaying && m_isPlaying()) || !m_scene->GetRegistry().valid(m_editorSelection)) return;
    const std::optional<uint32_t> slot = SlotOf(m_editorSelection, false);
    if (!slot) return;
    // Only what moves the selection, so drawing the trail costs a fraction of evaluating the whole sequence.
    AnimationAsset only = *m_previewAsset;
    only.tracks.clear();
    only.layers.clear();
    for (const AnimationTrack& t : m_previewAsset->tracks) {
        if (t.slot != *slot || !t.childPath.empty()) continue;
        const bool moves = (t.kind == AnimationTrackKind::Property && t.property.rfind("Transform.", 0) == 0) ||
                           t.kind == AnimationTrackKind::Rotation || t.kind == AnimationTrackKind::Motion || t.kind == AnimationTrackKind::Clips;
        if (moves) only.tracks.push_back(t);
    }
    for (const AnimationLayer& l : m_previewAsset->layers) {
        if (l.slot == *slot) only.layers.push_back(l);
    }
    if (only.tracks.empty() && only.layers.empty()) return;
    ApplyPreview(); // the scene's own values are saved before sampling moves anything
    const double duration = std::max(Duration(), 1e-3);
    const double step = std::max(1.0 / FrameRate(), duration / 600.0);
    std::vector<SequenceRestValue> rest;
    Entity owner(m_owner, m_scene), selection(m_editorSelection, m_scene);
    for (double t = 0.0; t <= duration + 1e-9; t += step) {
        SequencePlayer::Apply(*m_scene, owner, only, t, rest, false);
        const Mat4 world = m_scene->GetWorldTransform(selection);
        positions.push_back(Vec3(world.m[12], world.m[13], world.m[14]));
        keyed.push_back(false);
    }
    // A dot where a key falls: the sample nearest each key time.
    for (const AnimationTrack& track : only.tracks) {
        for (int lane : AnimationEdit::Lanes(track)) {
            for (double k : AnimationEdit::LaneTimes(track, lane)) {
                const long i = std::lround(k / step);
                if (i >= 0 && i < static_cast<long>(keyed.size())) keyed[static_cast<size_t>(i)] = true;
            }
        }
    }
    // Position keys can be dragged on the trail: where the selection is at each one.
    if (const AnimationTrack* track = TrackFor(m_editorSelection, "Transform.position"); track && !track->locked) {
        std::set<double> times;
        for (int lane : AnimationEdit::Lanes(*track)) {
            for (double k : AnimationEdit::LaneTimes(*track, lane)) times.insert(k);
        }
        for (double k : times) {
            SequencePlayer::Apply(*m_scene, owner, only, k, rest, false);
            const Mat4 world = m_scene->GetWorldTransform(selection);
            m_trailKeys.push_back({k, Vec3(world.m[12], world.m[13], world.m[14])});
        }
    }
    m_trailPositions = positions;
    m_trailKeyed = keyed;
    ClearCinematicCamera(*m_scene, m_owner);
    ApplyPreview(); // back to the playhead
}

bool SequencerDocument::BeginTrailDrag(const Mat4& viewProj, float x, float y, float width, float height,
                                       const Vec3& rayDirection, float radius)
{
    if (!m_showTrail || !IsOpen() || m_recording || (m_isPlaying && m_isPlaying())) return false;
    const float* m = viewProj.m;
    float best = radius * radius;
    const TrailKey* picked = nullptr;
    for (const TrailKey& k : m_trailKeys) {
        const Vec3& p = k.world;
        const float w = m[3] * p.x + m[7] * p.y + m[11] * p.z + m[15];
        if (w <= 1e-5f) continue; // behind the camera
        const float sx = ((m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12]) / w + 1.0f) * 0.5f * width;
        const float sy = ((m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13]) / w + 1.0f) * 0.5f * height;
        const float d = (sx - x) * (sx - x) + (sy - y) * (sy - y);
        if (d <= best) {
            best = d;
            picked = &k;
        }
    }
    if (!picked) return false;
    m_trailDrag.active = true;
    m_trailDrag.time = picked->time;
    m_trailDrag.start = m_trailDrag.current = picked->world;
    m_trailDrag.normal = vnorm(rayDirection);
    return true;
}

void SequencerDocument::DragTrailKey(const Vec3& rayOrigin, const Vec3& rayDirection)
{
    if (!m_trailDrag.active) return;
    const float facing = vdot(rayDirection, m_trailDrag.normal);
    if (std::fabs(facing) < 1e-4f) return; // the ray runs along the plane
    const float t = vdot(vsub(m_trailDrag.start, rayOrigin), m_trailDrag.normal) / facing;
    if (t <= 0.0f) return;
    m_trailDrag.current = vadd(rayOrigin, vscale(rayDirection, t));
    emit trailChanged();
}

void SequencerDocument::EndTrailDrag(bool commit)
{
    if (!m_trailDrag.active) return;
    m_trailDrag.active = false;
    Vec3 delta = vsub(m_trailDrag.current, m_trailDrag.start);
    uint32_t index = 0;
    if (!commit || vlen(delta) < 1e-5f || !TrackFor(m_editorSelection, "Transform.position", &index)) {
        emit trailChanged();
        return;
    }
    Entity selection(m_editorSelection, m_scene);
    if (Entity parent = m_scene->GetParent(selection)) {
        // shortcut: the parent's transform now, not at the key's time; only an animated parent would differ.
        const Mat4 toLocal = Mat4::Invert(m_scene->GetWorldTransform(parent));
        delta = vsub(Mat4::TransformPoint(toLocal, delta), Mat4::TransformPoint(toLocal, Vec3(0.0f, 0.0f, 0.0f)));
    }
    const double time = m_trailDrag.time;
    Edit(tr("Move key on trail"), [&](AnimationAsset& asset) {
        AnimationTrack& track = asset.tracks[index];
        const float offset[3] = {delta.x, delta.y, delta.z};
        bool moved = false;
        for (int c = 0; c < 3; ++c) {
            for (const CurveKey& k : track.curves[c].keys) {
                if (std::fabs(k.time - time) > kSameTime) continue;
                track.curves[c].SetKey(k.time, k.value + offset[c], k.interpolation); // keeps the key's interpolation
                moved = true;
                break;
            }
        }
        return moved;
    });
}

// ── Time and playback ───────────────────────────────────────────────────────

double SequencerDocument::Duration() const
{
    // A shot's length is its own; the Timeline's is the whole sequence's. Keys past the end don't stretch it, so a
    // sequence can be made shorter than its keys.
    const TimelineComponent* timeline = m_shotStack.empty() ? Timeline() : nullptr;
    double duration = timeline ? timeline->duration : 0.0;
    duration = std::max(duration, m_asset.duration);
    if (duration <= 0.0) duration = std::max(m_previewAsset->duration, AnimationEdit::LastKeyTime(m_asset));
    return std::max(duration, 1.0 / FrameRate());
}

void SequencerDocument::SetDuration(double seconds)
{
    if (!IsOpen()) return;
    seconds = std::max(seconds, 1.0 / FrameRate());
    if (std::fabs(seconds - Duration()) < 1e-6) return;
    Edit(tr("Sequence length"), [&](AnimationAsset& a) {
        a.duration = seconds;
        return true;
    });
    if (m_shotStack.empty()) {
        if (TimelineComponent* timeline = Timeline()) timeline->duration = static_cast<float>(seconds);
    }
    if (m_time > seconds) SetTime(seconds);
    emit assetChanged();
}

double SequencerDocument::SnapTime(double time) const
{
    if (!m_snap) return std::max(0.0, time);
    return std::max(0.0, std::round(time * FrameRate()) / FrameRate());
}

void SequencerDocument::SetSnapping(bool on)
{
    m_snap = on;
    emit stateChanged();
}

void SequencerDocument::SetShowFrames(bool frames)
{
    m_showFrames = frames;
    emit stateChanged();
}

void SequencerDocument::SetTime(double time)
{
    time = std::max(0.0, time);
    if (std::fabs(time - m_time) < 1e-9 && m_preview.Active()) return;
    const double previous = m_time;
    m_time = time;
    ApplyPreview();
    // Scrubbing: a short snippet of what plays here; previewing: sections starting between frames.
    if (m_playing) {
        PlayAudioAt(m_time, previous, 0.0);
    } else {
        StopPreviewAudio();
        PlayAudioAt(m_time, -1.0, 0.12);
    }
    emit timeChanged(m_time);
}

void SequencerDocument::PlayAudioAt(double time, double previousTime, double snippetSeconds)
{
    AudioEngine* engine = audio ? audio() : nullptr;
    if (!engine || !IsOpen() || (m_isPlaying && m_isPlaying())) return;
    for (const AnimationTrack& track : m_previewAsset->tracks) {
        if (track.kind != AnimationTrackKind::Audio || track.muted) continue;
        for (const AudioSection& section : track.audio) {
            if (section.muted || section.sound.empty()) continue;
            // previousTime < 0: everything under the playhead now; else only sections that began since.
            const bool under = time >= section.time && time < section.End();
            const bool began = previousTime >= 0.0 && previousTime < section.time && time >= section.time;
            if (!(previousTime < 0.0 ? under : began)) continue;
            AudioEngine::PlayParams params;
            params.volume = section.volume;
            params.startOffset = static_cast<float>(section.trimIn + (time - section.time));
            params.bus = section.bus;
            const AudioEngine::SoundHandle voice = engine->Play(section.sound, params);
            if (voice == AudioEngine::InvalidHandle) continue;
            m_audioVoices.push_back(voice);
            if (snippetSeconds > 0.0) {
                QTimer::singleShot(static_cast<int>(snippetSeconds * 1000.0), this, [this, voice]() {
                    if (AudioEngine* e = audio ? audio() : nullptr) e->Stop(voice, 0.03f);
                    m_audioVoices.erase(std::remove(m_audioVoices.begin(), m_audioVoices.end(), voice), m_audioVoices.end());
                });
            }
        }
    }
}

void SequencerDocument::StopPreviewAudio()
{
    AudioEngine* engine = audio ? audio() : nullptr;
    for (uint32_t voice : m_audioVoices) {
        if (engine) engine->Stop(voice, 0.03f);
    }
    m_audioVoices.clear();
}

void SequencerDocument::SetPlaying(bool playing)
{
    if (playing && (!IsOpen() || (m_isPlaying && m_isPlaying()))) playing = false;
    if (playing == m_playing) return;
    m_playing = playing;
    if (playing) {
        const bool ranged = m_asset.rangeEnd > m_asset.rangeStart;
        if (m_time >= (ranged ? m_asset.rangeEnd : Duration()) - 1e-6 || (ranged && m_time < m_asset.rangeStart)) {
            m_time = ranged ? m_asset.rangeStart : 0.0;
        }
        m_clock.restart();
        m_playTimer.start();
        StopPreviewAudio();
        PlayAudioAt(m_time, -1.0, 0.0);
    } else {
        StopPreviewAudio();
        m_playTimer.stop();
    }
    emit stateChanged();
}

void SequencerDocument::SetLooping(bool loop)
{
    m_loop = loop;
    emit stateChanged();
}

void SequencerDocument::Tick()
{
    if (!IsOpen() || (m_isPlaying && m_isPlaying())) {
        SetPlaying(false);
        return;
    }
    const double dt = m_clock.restart() / 1000.0;
    const TimelineComponent* timeline = Timeline();
    double t = m_time + dt * (timeline ? timeline->speed : 1.0);
    // The playback range, when set, is what previews and loops.
    const bool ranged = m_asset.rangeEnd > m_asset.rangeStart;
    const double start = ranged ? m_asset.rangeStart : 0.0;
    const double duration = ranged ? m_asset.rangeEnd : Duration();
    if (t < start) t = start;
    if (t >= duration) {
        if (m_loop) {
            t = start + std::fmod(t - start, std::max(1e-3, duration - start));
        } else {
            t = duration;
            SetPlaying(false);
        }
    }
    SetTime(t);
}

void SequencerDocument::InstallPreviewHook()
{
    if (!m_scene) return;
    m_scene->SetPreviewHook([this](bool suspend) {
        if (m_scene) m_preview.Suspend(*m_scene, suspend);
    });
}

void SequencerDocument::ApplyPreview()
{
    // While recording, the scene is whatever is being performed: the preview stays still.
    if (!IsOpen() || (m_isPlaying && m_isPlaying()) || m_recording) return;
    InstallPreviewHook();
    m_applying = true;
    // Scrubbing never runs gameplay: no events fire (only preview-safe ones would, and edit mode runs no scripts).
    m_preview.Apply(*m_scene, Entity(m_owner, m_scene), *m_previewAsset, m_time);
    m_applying = false;
    // What the selected entity shows now is the baseline Auto Key compares edits against.
    m_seen.clear();
    m_seenGeneration = m_scene->GetContentGeneration();
    if (m_scene->GetRegistry().valid(m_editorSelection)) {
        Entity e(m_editorSelection, m_scene);
        for (const AnimatableProperty* p : AnimatablePropertyRegistry::Instance().All()) {
            AnimValue v{};
            if (p->get && p->get(e, v)) m_seen[{m_editorSelection, p}] = v;
        }
    }
    emit stateChanged();
}

void SequencerDocument::EndPreview()
{
    SetPlaying(false);
    if (m_scene && GetScene() == m_scene) {
        m_preview.Restore(*m_scene);
        m_scene->SetPreviewHook({});
    } else {
        m_preview = AnimationPreview{};
    }
    m_seen.clear();
    emit stateChanged();
}

// ── Selection ───────────────────────────────────────────────────────────────

void SequencerDocument::SetSelectedKeys(std::vector<AnimationEdit::KeyRef> keys)
{
    m_keys = std::move(keys);
    emit selectionChanged();
}

bool SequencerDocument::IsSelected(const AnimationEdit::KeyRef& key) const
{
    return std::find(m_keys.begin(), m_keys.end(), key) != m_keys.end();
}

void SequencerDocument::SetSelectedTracks(std::set<uint32_t> tracks)
{
    m_tracks = std::move(tracks);
    emit selectionChanged();
}

void SequencerDocument::SetEditorSelection(entt::entity entity)
{
    if (m_editorSelection != entity) ScheduleTrail();
    m_editorSelection = entity;
    m_seen.clear();
    m_pendingKeys.clear();
    // The scene the document opened may be gone (another scene opened, or Play ended): only the current one is read.
    const bool current = m_scene && GetScene() == m_scene;
    if (current) m_seenGeneration = m_scene->GetContentGeneration();
    if (current && m_scene->GetRegistry().valid(entity)) {
        Entity e(entity, m_scene);
        for (const AnimatableProperty* p : AnimatablePropertyRegistry::Instance().All()) {
            AnimValue v{};
            if (p->get && p->get(e, v)) m_seen[{entity, p}] = v;
        }
    }
}

entt::entity SequencerDocument::SlotEntity(uint32_t slot) const
{
    if (!IsOpen()) return entt::null;
    Entity e = SequencePlayer::ResolveSlot(*m_scene, Entity(m_owner, m_scene), m_asset, slot);
    return e ? static_cast<entt::entity>(e) : entt::null;
}

// ── Keying ──────────────────────────────────────────────────────────────────

std::optional<uint32_t> SequencerDocument::SlotOf(entt::entity entity, bool bind)
{
    if (!IsOpen()) return std::nullopt;
    if (m_asset.kind == AnimationAssetKind::Clip) return entity == m_owner ? std::optional<uint32_t>(0u) : std::nullopt;
    for (uint32_t s = 0; s < m_asset.bindings.size(); ++s) {
        if (SlotEntity(s) == entity) return s;
    }
    if (!bind) return std::nullopt;
    return AnimationEdit::BindEntity(m_asset, *m_scene, Entity(entity, m_scene), Entity(m_owner, m_scene));
}

const AnimationTrack* SequencerDocument::TrackFor(entt::entity entity, const std::string& property, uint32_t* index) const
{
    if (!IsOpen()) return nullptr;
    for (uint32_t t = 0; t < m_asset.tracks.size(); ++t) {
        const AnimationTrack& track = m_asset.tracks[t];
        if (track.property != property || !track.childPath.empty()) continue;
        if (SlotEntity(track.slot) != entity) continue;
        if (index) *index = t;
        return &track;
    }
    return nullptr;
}

bool SequencerDocument::EvaluatedValue(entt::entity entity, const std::string& property, AnimValue& value) const
{
    const AnimationTrack* track = TrackFor(entity, property);
    const AnimatableProperty* p = AnimatablePropertyRegistry::Instance().Find(property);
    if (!track || !p || !p->get) return false;
    Entity e(entity, m_scene);
    if (!p->get(e, value)) return false;
    if (track->kind == AnimationTrackKind::Rotation) {
        const EulerDegrees r = SampleRotation(*track, m_time);
        value = {r[0], r[1], r[2], value[3]};
    } else if (track->kind == AnimationTrackKind::Property) {
        SampleTrack(*track, m_time, ChannelCount(p->kind), value);
    } else {
        for (const DiscreteKey& k : track->discrete) {
            if (k.time <= m_time + kSameTime) value[0] = k.value;
        }
    }
    return true;
}

SequencerDocument::KeyState SequencerDocument::StateOf(entt::entity entity, const std::string& property) const
{
    const AnimationTrack* track = TrackFor(entity, property);
    if (!track) return KeyState::NotAnimated;
    const AnimatableProperty* p = AnimatablePropertyRegistry::Instance().Find(property);
    AnimValue evaluated{}, current{};
    Entity e(entity, m_scene);
    if (p && p->get && p->get(e, current) &&
        EvaluatedValue(entity, property, evaluated) && ValuesDiffer(current, evaluated, ChannelCount(p->kind))) {
        return KeyState::Changed;
    }
    return AnimationEdit::HasKeyAt(*track, m_time) ? KeyState::KeyHere : KeyState::Animated;
}

void SequencerDocument::ToggleKey(entt::entity entity, const std::string& property)
{
    Scene* scene = GetScene();
    if (!scene) return;
    if (!IsOpen()) {
        // Keying with no sequence open animates the object with its own timeline.
        if (!CreateTimelineOn(entity)) return;
    }
    const AnimatableProperty* p = AnimatablePropertyRegistry::Instance().Find(property);
    if (!p) return;
    uint32_t trackIndex = 0;
    const AnimationTrack* track = TrackFor(entity, property, &trackIndex);
    const double time = SnapTime(m_time);
    const QString name = QString::fromStdString(p->displayName);
    if (track && AnimationEdit::HasKeyAt(*track, time) && StateOf(entity, property) == KeyState::KeyHere) {
        Edit(tr("Remove %1 key").arg(name), [&](AnimationAsset& asset) {
            std::vector<AnimationEdit::KeyRef> keys;
            for (int lane : AnimationEdit::Lanes(asset.tracks[trackIndex])) {
                const auto times = AnimationEdit::LaneTimes(asset.tracks[trackIndex], lane);
                for (size_t i = 0; i < times.size(); ++i) {
                    if (std::fabs(times[i] - time) <= kSameTime) keys.push_back({trackIndex, lane, i});
                }
            }
            AnimationEdit::DeleteKeys(asset, keys);
            return !keys.empty();
        });
        return;
    }
    if (track && track->locked) {
        emit message(tr("The %1 track is locked.").arg(name));
        return;
    }
    Edit(tr("Key %1").arg(name), [&](AnimationAsset& asset) {
        m_asset = asset; // SlotOf binds into the working copy
        const auto slot = SlotOf(entity, true);
        if (!slot) {
            emit message(tr("A clip animates its own object; open a sequence to key other objects."));
            return false;
        }
        asset = m_asset;
        std::string error;
        const bool ok = AnimationEdit::KeyCurrentValue(asset, *slot, {}, Entity(entity, m_scene), *p, time, error).has_value();
        if (!ok) emit message(QString::fromStdString(error));
        return ok;
    });
}

void SequencerDocument::KeySelection()
{
    Scene* scene = GetScene();
    if (!scene || !scene->GetRegistry().valid(m_editorSelection)) return;
    std::vector<std::string> names;
    for (const AnimatableProperty* p : AnimatablePropertyRegistry::Instance().All()) {
        const std::string name = p->component + "." + p->path;
        if (IsOpen() && TrackFor(m_editorSelection, name)) names.push_back(name);
    }
    if (names.empty()) names = {"Transform.position", "Transform.rotation", "Transform.scale"};
    KeyProperties(m_editorSelection, names);
}

SequencerDocument::KeyState SequencerDocument::StateOf(entt::entity entity, const std::vector<std::string>& properties) const
{
    bool any = false, all = !properties.empty();
    for (const std::string& property : properties) {
        const KeyState state = StateOf(entity, property);
        if (state == KeyState::Changed) return KeyState::Changed;
        any |= state != KeyState::NotAnimated;
        all &= state == KeyState::KeyHere;
    }
    return all ? KeyState::KeyHere : any ? KeyState::Animated : KeyState::NotAnimated;
}

void SequencerDocument::ToggleKeys(entt::entity entity, const std::vector<std::string>& properties)
{
    if (IsOpen() && StateOf(entity, properties) == KeyState::KeyHere) {
        for (const std::string& property : properties) ToggleKey(entity, property);
        return;
    }
    KeyProperties(entity, properties);
}

void SequencerDocument::KeyProperties(entt::entity entity, const std::vector<std::string>& names)
{
    Scene* scene = GetScene();
    if (!scene || !scene->GetRegistry().valid(entity)) return;
    if (!IsOpen() && !CreateTimelineOn(entity)) return;
    std::vector<const AnimatableProperty*> properties;
    for (const std::string& name : names) {
        if (const AnimatableProperty* p = AnimatablePropertyRegistry::Instance().Find(name)) properties.push_back(p);
    }
    const double time = SnapTime(m_time);
    Edit(tr("Key %1").arg(QString::fromStdString(NameOf(*scene, entity))), [&](AnimationAsset& asset) {
        m_asset = asset;
        const auto slot = SlotOf(entity, true);
        if (!slot) return false;
        asset = m_asset;
        std::string error;
        for (const AnimatableProperty* p : properties) {
            if (p) AnimationEdit::KeyCurrentValue(asset, *slot, {}, Entity(entity, m_scene), *p, time, error);
        }
        return true;
    });
}

bool SequencerDocument::QuickAnimate(entt::entity entity, AnimationEdit::QuickAnimation kind, QString* error)
{
    Scene* scene = GetScene();
    if (!scene || !scene->GetRegistry().valid(entity)) return false;
    if (!IsOpen() && !CreateTimelineOn(entity)) return false;
    // Quick Animate starts from the object as authored, not as a preview has posed it.
    EndPreview();
    std::string message;
    const bool ok = Edit(tr("Quick Animate %1").arg(QString::fromUtf8(AnimationEdit::QuickAnimationName(kind))), [&](AnimationAsset& asset) {
        m_asset = asset;
        const auto slot = SlotOf(entity, true);
        if (!slot) {
            message = "A clip animates its own object";
            return false;
        }
        asset = m_asset;
        AnimationEdit::QuickAnimateOptions options;
        options.start = SnapTime(m_time);
        return AnimationEdit::QuickAnimate(asset, *slot, Entity(entity, m_scene), kind, options, message);
    });
    if (!ok && error) *error = QString::fromStdString(message);
    if (!ok && !message.empty()) emit this->message(QString::fromStdString(message));
    return ok;
}

void SequencerDocument::SetAutoKey(bool on)
{
    m_autoKey = on;
    SetEditorSelection(m_editorSelection);
    emit stateChanged();
}

void SequencerDocument::WatchForChanges()
{
    Sync();
    if (!m_autoKey || m_playing || m_applying || !IsOpen() || (m_isPlaying && m_isPlaying())) {
        m_pendingKeys.clear();
        return;
    }
    if (!m_scene->GetRegistry().valid(m_editorSelection)) return;
    if (m_seenGeneration != m_scene->GetContentGeneration()) {
        // Undo or a reload changed values; that is not the artist editing, so look again from here.
        m_seenGeneration = m_scene->GetContentGeneration();
        m_pendingKeys.clear();
        SetEditorSelection(m_editorSelection);
        return;
    }
    Entity e(m_editorSelection, m_scene);
    bool changing = false;
    for (const AnimatableProperty* p : AnimatablePropertyRegistry::Instance().All()) {
        AnimValue v{};
        if (!p->get || !p->get(e, v)) continue;
        const auto it = m_seen.find({m_editorSelection, p});
        if (it != m_seen.end() && ValuesDiffer(v, it->second, ChannelCount(p->kind))) {
            m_pendingKeys.insert(p);
            changing = true;
        }
        m_seen[{m_editorSelection, p}] = v;
    }
    // Key once the edit settles (a gizmo drag ends), so a drag is one key and one undo step, not dozens.
    if (changing || m_pendingKeys.empty()) return;
    const std::vector<const AnimatableProperty*> changed(m_pendingKeys.begin(), m_pendingKeys.end());
    m_pendingKeys.clear();
    const double time = SnapTime(m_time);
    const entt::entity entity = m_editorSelection;
    Edit(tr("Auto Key"), [&](AnimationAsset& asset) {
        m_asset = asset;
        const auto slot = SlotOf(entity, true);
        if (!slot) return false;
        asset = m_asset;
        std::string error;
        for (const AnimatableProperty* p : changed) {
            uint32_t index = 0;
            if (const AnimationTrack* t = TrackFor(entity, p->component + "." + p->path, &index); t && t->locked) continue;
            AnimationEdit::KeyCurrentValue(asset, *slot, {}, e, *p, time, error);
        }
        return true;
    });
}

// ── Clipboard ───────────────────────────────────────────────────────────────

void SequencerDocument::CopySelection()
{
    m_clipboard = AnimationEdit::CopyKeys(m_asset, m_keys);
    emit stateChanged();
}

void SequencerDocument::Paste()
{
    if (m_clipboard.Empty()) return;
    std::optional<uint32_t> target;
    if (m_tracks.size() == 1) target = *m_tracks.begin();
    std::vector<AnimationEdit::KeyRef> pasted;
    const double time = SnapTime(m_time);
    Edit(tr("Paste keys"), [&](AnimationAsset& asset) {
        pasted = AnimationEdit::PasteKeys(asset, m_clipboard, time, target);
        return !pasted.empty();
    });
    SetSelectedKeys(pasted);
}

void SequencerDocument::DeleteSelection()
{
    if (!m_keys.empty()) {
        const auto keys = m_keys;
        Edit(tr("Delete keys"), [&](AnimationAsset& asset) {
            std::vector<AnimationEdit::KeyRef> unlocked;
            for (const auto& k : keys) {
                if (k.track < asset.tracks.size() && !asset.tracks[k.track].locked) unlocked.push_back(k);
            }
            AnimationEdit::DeleteKeys(asset, unlocked);
            return !unlocked.empty();
        });
        SetSelectedKeys({});
        return;
    }
    if (!m_tracks.empty()) {
        const std::set<uint32_t> tracks = m_tracks;
        Edit(tr("Delete tracks"), [&](AnimationAsset& asset) {
            for (auto it = tracks.rbegin(); it != tracks.rend(); ++it) AnimationEdit::RemoveTrack(asset, *it);
            return true;
        });
        SetSelectedTracks({});
    }
}

} // namespace QtEditor
} // namespace Hephaestus

#endif
