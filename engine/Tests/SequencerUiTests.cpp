/**
 * @file SequencerUiTests.cpp
 * @brief Drives the real Sequencer and Inspector widgets with mouse and keyboard events, as an artist would:
 *        keying from Inspector diamonds, scrubbing the ruler, dragging keys, shaping curves, Auto Key, Quick
 *        Animate, undo and redo, shared asset files, broken and renamed bindings, previews that never reach the
 *        saved scene, and responsiveness with a large sequence. Offscreen; no Vulkan.
 */

#include "IsolatedQtTest.h"
#include "Animation/AnimationLibrary.h"
#include "Animation/Timeline.h"
#include "Core/EditorContext.h"
#include "Scene/ActiveCameraSync.h"
#include "Scene/Components.h"
#include "Scene/Scene.h"
#include "Scene/SceneSerializer.h"
#include "UI/QtEditor/AnimatablePropertiesCard.h"
#include "UI/QtEditor/EditorUndoCommand.h"
#include "UI/QtEditor/PropertyEditors.h"
#include "UI/QtEditor/KeyDiamond.h"
#include "UI/QtEditor/LightInspector.h"
#include "UI/QtEditor/MaterialInspector.h"
#include "UI/QtEditor/SequencerPanel.h"
#include "UI/QtEditor/SequencerViews.h"

#include <QtTest/QtTest>
#include <QApplication>
#include <QDataStream>
#include <QElapsedTimer>
#include <QFile>
#include <QMenu>
#include <QStackedWidget>
#include <QTemporaryDir>
#include <QVBoxLayout>

#include <array>
#include <map>

#include <cmath>

using namespace Hephaestus;
using namespace Hephaestus::QtEditor;

namespace {

// The speed limits are the Release build's. Unoptimised code with checked iterators is 7 to 30 times slower than Release,
// so Debug only guards against runaway work.
#ifdef NDEBUG
constexpr double kLimitScale = 1.0;
#else
constexpr double kLimitScale = 2.5;
#endif

Entity Find(EditorContext& ctx, const char* name) { return ctx.GetActiveScene()->FindEntityByName(name); }

KeyDiamond* DiamondFor(QWidget* root, const std::string& property)
{
    for (KeyDiamond* d : root->findChildren<KeyDiamond*>()) {
        if (d->Property() == property) return d;
    }
    return nullptr;
}

const AnimationTrack* TrackOf(const AnimationAsset& asset, const std::string& property)
{
    for (const AnimationTrack& t : asset.tracks) {
        if (t.property == property) return &t;
    }
    return nullptr;
}

} // namespace

class SequencerUiTests : public QObject {
    Q_OBJECT

public:
    static void initMain() { RequireIsolatedUserData(); }
private:
    EditorContext m_ctx;
    SequencerPanel* m_panel = nullptr;
    SequencerDocument* m_doc = nullptr;
    QTemporaryDir m_project;

    SequencerLayout* Layout() { return m_panel->findChild<SequencerLayout*>(); }
    QWidget* CurrentView() { return m_panel->findChild<QStackedWidget*>()->currentWidget(); }
    SequencerRuler* Ruler() { return m_panel->findChild<SequencerRuler*>(); }
    // With SEQUENCER_UI_SHOTS set to a folder, saves pictures of the real widgets for review.
    void Shot(QWidget* widget, const char* name)
    {
        const QByteArray dir = qgetenv("SEQUENCER_UI_SHOTS");
        if (dir.isEmpty()) return;
        QTest::qWait(30);
        widget->grab().save(QString::fromLocal8Bit(dir) + QStringLiteral("/") + QString::fromLatin1(name) + QStringLiteral(".png"));
    }
    // Shortcuts work while the Sequencer has focus, as when an artist has clicked into it.
    void FocusPanel()
    {
        m_panel->activateWindow();
        QTest::qWaitForWindowActive(m_panel);
        m_panel->setFocus();
    }

    // Where a key is drawn in the Dope Sheet: its row (track, or one lane) and time.
    QPoint KeyPoint(const std::string& property, double time, int lane = -1)
    {
        SequencerLayout* layout = Layout();
        const auto& rows = layout->Rows();
        for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
            if (rows[i].kind == SequencerRow::Kind::Binding) continue;
            if (m_doc->Asset().tracks[rows[i].track].property != property) continue;
            if (lane >= 0 && rows[i].lane != lane) continue;
            auto* view = static_cast<SequencerTimeWidget*>(CurrentView());
            return {static_cast<int>(std::lround(view->XAt(time))), i * layout->RowHeight() - layout->ScrollY() + layout->RowHeight() / 2};
        }
        return {-1, -1};
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_project.isValid());
        AnimationLibrary::SetProjectRoot(m_project.path().toStdString());
        m_ctx.NewScene("Sequencer UI");
        Scene* scene = m_ctx.GetActiveScene();
        Entity ship = scene->CreateEntity("Ship");
        (void)ship;
        Entity lamp = scene->CreateEntity("Lamp");
        auto& light = lamp.AddComponent<LightComponent>();
        light.color = Vec3(1, 1, 1);
        light.intensity = 2.0f;
        light.enabled = true;
        Entity panel = scene->CreateEntity("Panel");
        panel.AddComponent<MaterialComponent>().emissive = Vec3(0, 0, 0);

        m_panel = new SequencerPanel([this]() { return &m_ctx; }, []() { return false; });
        m_panel->resize(1400, 420);
        m_panel->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_panel));
        m_doc = m_panel->Document();
    }

    // The editor refreshes the Inspector when the panel says components changed, and that selects the object again.
    void selectingAnObjectWithoutASequenceSettles()
    {
        const entt::entity ship = Find(m_ctx, "Ship");
        int refreshes = 0;
        m_panel->onComponentsChanged = [this, ship, &refreshes]() {
            ++refreshes;
            QMetaObject::invokeMethod(m_panel, [this, ship]() { m_panel->SetSelection(ship); }, Qt::QueuedConnection);
        };
        m_panel->SetSelection(ship);
        QTest::qWait(100);
        m_panel->onComponentsChanged = nullptr;
        QVERIFY2(refreshes <= 1, qPrintable(QStringLiteral("refreshed %1 times").arg(refreshes)));
    }

    // Usability task: key a light's colour and a material's emissive from the Inspector, see both as curves.
    void keyFromInspectorDiamonds()
    {
        Entity lamp = Find(m_ctx, "Lamp");
        Entity panelEntity = Find(m_ctx, "Panel");
        m_ctx.SelectEntity(lamp);
        m_panel->SetSelection(lamp);
        LightInspector lightCard(&m_ctx, lamp);
        lightCard.show();
        KeyDiamond* colour = DiamondFor(&lightCard, "Light.color");
        QVERIFY(colour);
        // No sequence yet: the first key gives the lamp its own Timeline.
        QTest::mouseClick(colour, Qt::LeftButton);
        QVERIFY(m_doc->IsOpen());
        QCOMPARE(m_doc->Owner(), static_cast<entt::entity>(lamp));
        QVERIFY(TrackOf(m_doc->Asset(), "Light.color"));
        QCOMPARE(static_cast<int>(m_doc->StateOf(lamp, "Light.color")), static_cast<int>(SequencerDocument::KeyState::KeyHere));

        // Scrub to 2 s by clicking the ruler, change the colour and key it again.
        m_panel->ShowView(SequencerPanel::View::DopeSheet);
        Layout()->SetView(0.0, 100.0);
        QTest::mouseClick(Ruler(), Qt::LeftButton, {}, QPoint(static_cast<int>(Ruler()->XAt(2.0)), 10));
        QCOMPARE(m_doc->Time(), 2.0);
        lamp.GetComponent<LightComponent>().color = Vec3(1, 0, 0);
        QTRY_COMPARE(static_cast<int>(m_doc->StateOf(lamp, "Light.color")), static_cast<int>(SequencerDocument::KeyState::Changed));
        QTest::mouseClick(colour, Qt::LeftButton);
        QCOMPARE(TrackOf(m_doc->Asset(), "Light.color")->curves[0].keys.size(), size_t(2));

        // The panel's material: a second object in the lamp's sequence, bound by stable id.
        MaterialInspector materialCard(&m_ctx, panelEntity);
        materialCard.show();
        KeyDiamond* emissive = DiamondFor(&materialCard, "Material.emissive");
        QVERIFY(emissive);
        QTest::mouseClick(emissive, Qt::LeftButton);
        QVERIFY(TrackOf(m_doc->Asset(), "Material.emissive"));
        Shot(&lightCard, "inspector-light-diamonds");
        Shot(&materialCard, "inspector-material-diamonds");
        QVERIFY(panelEntity.HasComponent<StableIdComponent>());
        QCOMPARE(m_doc->Asset().bindings.size(), size_t(2));

        // Both are curves in the Curve Editor (3 switches to it).
        FocusPanel();
        QTest::keyClick(m_panel, Qt::Key_3);
        QCOMPARE(CurrentView(), static_cast<QWidget*>(m_panel->findChild<SequencerCurveView*>()));
        m_doc->SetSelectedTracks({});
        m_panel->findChild<SequencerCurveView*>()->FrameCurves();
        Shot(m_panel, "curves-light-colour-and-emissive");
        m_panel->ShowView(SequencerPanel::View::DopeSheet);
    }

    // Scrubbing previews the scene; saving while previewing writes authored values; Stop puts it back.
    void previewNeverReachesTheSavedScene()
    {
        Entity lamp = Find(m_ctx, "Lamp");
        m_doc->SetTime(0.0);
        const Vec3 atZero = lamp.GetComponent<LightComponent>().color;
        m_doc->SetTime(1.0);
        const Vec3 previewed = lamp.GetComponent<LightComponent>().color;
        QVERIFY(std::fabs(previewed.y - atZero.y) > 0.05f); // the green channel animates from 1 to 0
        QVERIFY(m_doc->Previewing());
        const std::string saved = SceneSerializer(*m_ctx.GetActiveScene()).SerializeToString();
        Scene reloaded("Saved");
        QVERIFY(SceneSerializer::DeserializeFromString(reloaded, saved));
        const Vec3 authored = reloaded.FindEntityByName("Lamp").GetComponent<LightComponent>().color;
        QVERIFY(std::fabs(authored.y - previewed.y) > 0.05f);
        QCOMPARE(lamp.GetComponent<LightComponent>().color.y, previewed.y); // still previewing after saving
        const size_t keys = m_doc->Asset().tracks.size();
        FocusPanel();
        QTest::keyClick(m_panel, Qt::Key_Escape);
        QVERIFY(!m_doc->Previewing());
        QCOMPARE(m_doc->Asset().tracks.size(), keys); // scrubbing and stopping made no keys
    }

    // Dragging a key in the Dope Sheet moves it, snapped to frames; undo and redo restore it.
    void dragKeysAndUndo()
    {
        m_panel->ShowView(SequencerPanel::View::DopeSheet);
        Layout()->SetView(0.0, 100.0);
        Layout()->SetExpanded(0, false);
        QWidget* view = CurrentView();
        const QPoint from = KeyPoint("Light.color", 2.0);
        QVERIFY(from.x() >= 0);
        const QPoint to = from + QPoint(50, 0); // half a second later
        QTest::mousePress(view, Qt::LeftButton, {}, from);
        QTest::mouseMove(view, from + QPoint(10, 0));
        QTest::mouseMove(view, to);
        QTest::mouseRelease(view, Qt::LeftButton, {}, to);
        const AnimationTrack* track = TrackOf(m_doc->Asset(), "Light.color");
        QVERIFY(track);
        QCOMPARE(track->curves[0].keys.back().time, 2.5);
        Layout()->SetExpanded(0, true);
        Shot(m_panel, "dope-sheet-after-drag");
        Layout()->SetExpanded(0, false);

        std::string error;
        QVERIFY(EditorUndoManager::Undo(&m_ctx, error));
        m_doc->Sync();
        QCOMPARE(TrackOf(m_doc->Asset(), "Light.color")->curves[0].keys.back().time, 2.0);
        QVERIFY(EditorUndoManager::Redo(&m_ctx, error));
        m_doc->Sync();
        QCOMPARE(TrackOf(m_doc->Asset(), "Light.color")->curves[0].keys.back().time, 2.5);
    }

    // A closed scene takes its undo steps along: kept by address, a later scene at that address could undo into it.
    void undoStepsEndWithTheirScene()
    {
        EditorContext ctx;
        for (int i = 0; i < 50; ++i) {
            ctx.NewScene("Level");
            QVERIFY(!EditorUndoManager::CanUndo(&ctx));
            EditorUndoManager::PushSnapshot(&ctx, "Edit");
            QVERIFY(EditorUndoManager::CanUndo(&ctx));
        }
    }

    // Key edits record only what changed; they undo and redo in order with whole-scene steps around them.
    void granularUndoInterleavesWithSceneSteps()
    {
        Entity lamp = Find(m_ctx, "Lamp");
        const auto keyTimes = [&]() {
            std::vector<double> times;
            for (const CurveKey& k : TrackOf(m_doc->Asset(), "Light.color")->curves[0].keys) times.push_back(k.time);
            return times;
        };
        const auto start = keyTimes();
        uint32_t colour = 0;
        for (uint32_t i = 0; i < m_doc->Asset().tracks.size(); ++i) {
            if (m_doc->Asset().tracks[i].property == "Light.color") colour = i;
        }
        // 1: move a key (granular). 2: rename the lamp (a scene snapshot step). 3: move it again (granular).
        m_doc->Edit(QStringLiteral("Move keys"), [&](AnimationAsset& a) { AnimationEdit::MoveKeys(a, {{colour, 0, 0}}, 0.25, 0.0f); return true; });
        const auto afterFirst = keyTimes();
        EditorUndoManager::PushSnapshot(&m_ctx, "Rename");
        lamp.GetComponent<TagComponent>().tag = "Lamp renamed";
        m_doc->Edit(QStringLiteral("Move keys"), [&](AnimationAsset& a) { AnimationEdit::MoveKeys(a, {{colour, 0, 0}}, 0.25, 0.0f); return true; });
        QCOMPARE(keyTimes().front(), start.front() + 0.5);

        std::string error;
        QVERIFY(EditorUndoManager::Undo(&m_ctx, error)); // the second move
        QCOMPARE(keyTimes(), afterFirst);
        QVERIFY(EditorUndoManager::Undo(&m_ctx, error)); // the rename: the scene reloads from its snapshot
        m_doc->Sync();
        QVERIFY(Find(m_ctx, "Lamp"));
        QCOMPARE(keyTimes(), afterFirst);
        QVERIFY(EditorUndoManager::Undo(&m_ctx, error)); // the first move, found again after the reload by stable id
        QCOMPARE(keyTimes(), start);
        QVERIFY(EditorUndoManager::Redo(&m_ctx, error));
        QVERIFY(EditorUndoManager::Redo(&m_ctx, error));
        m_doc->Sync();
        QVERIFY(Find(m_ctx, "Lamp renamed"));
        QVERIFY(EditorUndoManager::Redo(&m_ctx, error));
        QCOMPARE(keyTimes().front(), start.front() + 0.5);
        // The saved scene agrees with what the Sequencer shows.
        Scene reloaded("Check");
        QVERIFY(SceneSerializer::DeserializeFromString(reloaded, SceneSerializer(*m_ctx.GetActiveScene()).SerializeToString()));
        const auto& saved = reloaded.FindEntityByName("Lamp renamed").GetComponent<TimelineComponent>().sequence;
        QCOMPARE(TrackOf(saved, "Light.color")->curves[0].keys.front().time, start.front() + 0.5);
        // Put things back for the tests that follow.
        QVERIFY(EditorUndoManager::Undo(&m_ctx, error));
        QVERIFY(EditorUndoManager::Undo(&m_ctx, error));
        QVERIFY(EditorUndoManager::Undo(&m_ctx, error));
        m_doc->Sync();
        QCOMPARE(keyTimes(), start);
    }

    // Curves: a dragged handle makes a user tangent that may overshoot; clamped keys never do.
    void shapeCurveHandles()
    {
        m_panel->ShowView(SequencerPanel::View::Curves);
        auto* curves = m_panel->findChild<SequencerCurveView*>();
        const AnimationAsset& asset = m_doc->Asset();
        uint32_t intensityTrack = 0;
        // Key intensity 2 -> 6 -> 6 so the middle key is a plateau.
        Entity lamp = Find(m_ctx, "Lamp");
        for (auto [time, value] : {std::pair{0.0, 2.0f}, std::pair{1.0, 6.0f}, std::pair{2.0, 6.0f}}) {
            m_doc->SetTime(time);
            lamp.GetComponent<LightComponent>().intensity = value;
            m_doc->ToggleKey(lamp, "Light.intensity");
        }
        for (uint32_t t = 0; t < asset.tracks.size(); ++t) {
            if (asset.tracks[t].property == "Light.intensity") intensityTrack = t;
        }
        const AnimationCurve& before = m_doc->Asset().tracks[intensityTrack].curves[0];
        float highest = 0.0f;
        for (int i = 0; i <= 200; ++i) highest = std::max(highest, before.Evaluate(i * 0.01));
        QVERIFY(std::fabs(highest - 6.0f) < 1e-3f);

        m_doc->SetSelectedTracks({intensityTrack});
        m_doc->SetSelectedKeys({{intensityTrack, 0, 1}});
        curves->FrameCurves();
        QTest::qWait(10);
        // Drag the plateau key's out handle upward with the mouse.
        const AnimationCurve& curve = m_doc->Asset().tracks[intensityTrack].curves[0];
        const QPoint handle = curves->HandlePoint(curve, 1, true).toPoint();
        const QPoint up = handle - QPoint(0, 200);
        QTest::mousePress(curves, Qt::LeftButton, {}, handle);
        QTest::mouseMove(curves, handle - QPoint(0, 10));
        QTest::mouseMove(curves, up);
        QTest::mouseRelease(curves, Qt::LeftButton, {}, up);
        const AnimationCurve& after = m_doc->Asset().tracks[intensityTrack].curves[0];
        highest = 0.0f;
        for (int i = 0; i <= 200; ++i) highest = std::max(highest, after.Evaluate(i * 0.01));
        QVERIFY(highest > 6.5f);
        Shot(m_panel, "curve-user-tangent-overshoot");
        QCOMPARE(after.keys[1].tangentMode, TangentMode::User);
        m_panel->ShowView(SequencerPanel::View::DopeSheet);
    }

    // Auto Key: with recording on, moving the object keys it once the change settles.
    void autoKeyRecordsEdits()
    {
        Entity ship = Find(m_ctx, "Ship");
        m_ctx.SelectEntity(ship);
        m_panel->SetSelection(ship);
        m_doc->SetTime(1.0);
        FocusPanel();
        QTest::keyClick(m_panel, Qt::Key_K, Qt::ShiftModifier); // Auto Key on
        QVERIFY(m_doc->AutoKey());
        Shot(m_panel, "auto-key-recording");
        QTest::qWait(250);
        ship.GetComponent<TransformComponent>().position = Vec3(4, 0, 0);
        QTRY_VERIFY_WITH_TIMEOUT(TrackOf(m_doc->Asset(), "Transform.position") != nullptr, 2000);
        const AnimationTrack* position = TrackOf(m_doc->Asset(), "Transform.position");
        QCOMPARE(position->curves[0].keys.size(), size_t(1));
        QCOMPARE(position->curves[0].keys[0].time, 1.0);
        QCOMPARE(position->curves[0].keys[0].value, 4.0f);
        QTest::keyClick(m_panel, Qt::Key_K, Qt::ShiftModifier); // off
        QVERIFY(!m_doc->AutoKey());
        // Undoing the key is not an edit Auto Key records.
        std::string error;
        QVERIFY(EditorUndoManager::Undo(&m_ctx, error));
        m_doc->Sync();
        QVERIFY(!TrackOf(m_doc->Asset(), "Transform.position"));
    }

    // Smooth and Spin on one object, without reading about rotation modes: a 270 key turns the short way by default,
    // and the track menu's Spin makes the typed 720 two turns.
    void smoothAndSpinRotation()
    {
        Entity ship = Find(m_ctx, "Ship");
        m_ctx.SelectEntity(ship);
        m_panel->SetSelection(ship);
        auto& t = ship.GetComponent<TransformComponent>();
        m_doc->SetTime(0.0);
        t.rotation = Vec3(0, 0, 0);
        m_doc->ToggleKey(ship, "Transform.rotation");
        m_doc->SetTime(2.0);
        t.rotation = Vec3(0, 270.0f / 57.2957795f, 0);
        m_doc->ToggleKey(ship, "Transform.rotation");
        const AnimationTrack* rotation = TrackOf(m_doc->Asset(), "Transform.rotation");
        QVERIFY(rotation);
        QCOMPARE(rotation->rotationMode, RotationMode::Smooth);
        QVERIFY(std::fabs(rotation->curves[1].keys[1].value + 90.0f) < 0.01f); // stored as the short way
        uint32_t index = 0;
        for (uint32_t i = 0; i < m_doc->Asset().tracks.size(); ++i) {
            if (m_doc->Asset().tracks[i].property == "Transform.rotation") index = i;
        }
        m_doc->Edit(QStringLiteral("Spin rotation"), [&](AnimationAsset& a) { a.tracks[index].rotationMode = RotationMode::Spin; return true; });
        m_doc->SetTime(2.0);
        t.rotation = Vec3(0, 720.0f / 57.2957795f, 0);
        m_doc->ToggleKey(ship, "Transform.rotation");
        QVERIFY(std::fabs(TrackOf(m_doc->Asset(), "Transform.rotation")->curves[1].keys[1].value - 720.0f) < 0.01f);
    }

    // The whole transform keys as one (◆ Key, the Transform card's diamond), and the length is set, not stretched by keys.
    void keyWholeTransformAndSetLength()
    {
        Entity crate = m_ctx.GetActiveScene()->CreateEntity("Crate");
        m_ctx.SelectEntity(crate);
        m_panel->SetSelection(crate);
        const std::vector<std::string> transform{"Transform.position", "Transform.rotation", "Transform.scale"};
        m_doc->SetTime(1.0);
        m_doc->ToggleKeys(crate, transform);
        for (const std::string& p : transform) QCOMPARE(m_doc->StateOf(crate, p), SequencerDocument::KeyState::KeyHere);
        QCOMPARE(m_doc->StateOf(crate, transform), SequencerDocument::KeyState::KeyHere);
        m_doc->ToggleKeys(crate, transform); // all keyed here: removes them
        QVERIFY(m_doc->StateOf(crate, transform) != SequencerDocument::KeyState::KeyHere);
        m_doc->KeyProperties(crate, {"Transform.scale"});
        QCOMPARE(m_doc->StateOf(crate, "Transform.scale"), SequencerDocument::KeyState::KeyHere);

        m_doc->SetDuration(0.5); // shorter than the keys
        QVERIFY(std::fabs(m_doc->Duration() - 0.5) < 1e-6);
        m_doc->SetDuration(12.0);
        QVERIFY(std::fabs(m_doc->Duration() - 12.0) < 1e-6);
    }

    // Quick Animate from the menu makes ordinary keys that edit like any others.
    void quickAnimateIsEditable()
    {
        Entity lamp = Find(m_ctx, "Lamp");
        QMenu menu;
        m_panel->PopulateQuickAnimateMenu(&menu, lamp);
        QAction* flicker = nullptr;
        for (QAction* a : menu.actions()) {
            if (a->text() == QStringLiteral("Flicker")) flicker = a;
        }
        QVERIFY(flicker && flicker->isEnabled());
        const size_t before = TrackOf(m_doc->Asset(), "Light.intensity")->curves[0].keys.size();
        flicker->trigger();
        m_panel->ShowView(SequencerPanel::View::Sequence);
        Shot(m_panel, "sequence-view-after-quick-animate");
        m_panel->ShowView(SequencerPanel::View::DopeSheet);
        const size_t generated = TrackOf(m_doc->Asset(), "Light.intensity")->curves[0].keys.size();
        QVERIFY(generated > before);
        // Edit one of the generated keys: delete it.
        uint32_t index = 0;
        for (uint32_t i = 0; i < m_doc->Asset().tracks.size(); ++i) {
            if (m_doc->Asset().tracks[i].property == "Light.intensity") index = i;
        }
        m_doc->SetSelectedKeys({{index, 0, 2}});
        FocusPanel();
        QTest::keyClick(m_panel, Qt::Key_Delete);
        QCOMPARE(TrackOf(m_doc->Asset(), "Light.intensity")->curves[0].keys.size(), generated - 1);
    }

    // Markers (M), duplicate (Ctrl+D), and editing an event key's function in the key bar, as the old Timeline did.
    void markersDuplicateAndEventKeys()
    {
        m_doc->SetTime(1.5);
        FocusPanel();
        const size_t markers = m_doc->Asset().markers.size();
        QTest::keyClick(m_panel, Qt::Key_M);
        QCOMPARE(m_doc->Asset().markers.size(), markers + 1);

        uint32_t intensity = 0;
        for (uint32_t i = 0; i < m_doc->Asset().tracks.size(); ++i) {
            if (m_doc->Asset().tracks[i].property == "Light.intensity") intensity = i;
        }
        const size_t before = m_doc->Asset().tracks[intensity].curves[0].keys.size();
        m_doc->SetSelectedKeys({{intensity, 0, 0}});
        QTest::keyClick(m_panel, Qt::Key_D, Qt::ControlModifier);
        QCOMPARE(m_doc->Asset().tracks[intensity].curves[0].keys.size(), before + 1);

        // An event track on the lamp, then rename its function from the key bar.
        Entity lamp = Find(m_ctx, "Lamp");
        m_doc->Edit(QStringLiteral("Add event track"), [&](AnimationAsset& a) {
            AnimationTrack t;
            t.kind = AnimationTrackKind::Event;
            t.slot = 0;
            t.events.push_back({1.0, "OnFlash", false});
            a.tracks.push_back(t);
            return true;
        });
        (void)lamp;
        const uint32_t events = static_cast<uint32_t>(m_doc->Asset().tracks.size() - 1);
        m_doc->SetSelectedKeys({{events, AnimationEdit::kEventLane, 0}});
        QLineEdit* text = nullptr;
        for (QLineEdit* e : m_panel->findChildren<QLineEdit*>()) {
            if (e->isVisible() && e->text() == QStringLiteral("OnFlash")) text = e;
        }
        QVERIFY(text);
        text->selectAll();
        QTest::keyClicks(text, QStringLiteral("OnBigFlash"));
        QTest::keyClick(text, Qt::Key_Return);
        QCOMPARE(QString::fromStdString(m_doc->Asset().tracks[events].events[0].function), QStringLiteral("OnBigFlash"));
    }

    // Clip sections in the Sequence view: make a clip from tracks, then move, trim, retime and split it by hand.
    void clipSectionsInSequenceView()
    {
        Entity ship = Find(m_ctx, "Ship");
        m_ctx.SelectEntity(ship);
        m_panel->SetSelection(ship);
        auto& t = ship.GetComponent<TransformComponent>();
        for (auto [time, x] : {std::pair{1.0, 0.0f}, std::pair{3.0, 4.0f}}) {
            m_doc->SetTime(time);
            t.position = Vec3(x, 0, 0);
            m_doc->ToggleKey(ship, "Transform.position");
        }
        uint32_t position = 0;
        for (uint32_t i = 0; i < m_doc->Asset().tracks.size(); ++i) {
            if (m_doc->Asset().tracks[i].property == "Transform.position" && m_doc->SlotEntity(m_doc->Asset().tracks[i].slot) == ship) position = i;
        }
        m_doc->SetTime(2.0);
        const float midway = t.position.x;
        std::string error;
        QVERIFY(m_doc->Edit(QStringLiteral("Make clip"), [&](AnimationAsset& a) {
            return AnimationEdit::MakeClipFromTracks(a, {position}, "Slide", nullptr, error).has_value();
        }));
        uint32_t clips = 0;
        for (uint32_t i = 0; i < m_doc->Asset().tracks.size(); ++i) {
            if (m_doc->Asset().tracks[i].kind == AnimationTrackKind::Clips) clips = i;
        }
        QCOMPARE(m_doc->Asset().tracks[clips].sections.size(), size_t(1));
        m_doc->SetTime(2.0);
        QCOMPARE(t.position.x, midway); // the clip plays the same motion

        m_panel->ShowView(SequencerPanel::View::Sequence);
        Layout()->SetView(0.0, 100.0);
        QWidget* view = CurrentView();
        auto* keyView = static_cast<SequencerTimeWidget*>(view);
        int rowY = -1;
        for (int i = 0; i < static_cast<int>(Layout()->Rows().size()); ++i) {
            if (Layout()->Rows()[i].kind == SequencerRow::Kind::Track && Layout()->Rows()[i].track == clips) {
                rowY = i * Layout()->RowHeight() - Layout()->ScrollY() + Layout()->RowHeight() * 3 / 4;
            }
        }
        QVERIFY(rowY >= 0);
        auto drag = [&](double fromTime, double toTime, Qt::KeyboardModifiers mods) {
            const QPoint from(static_cast<int>(std::lround(keyView->XAt(fromTime))), rowY);
            const QPoint to(static_cast<int>(std::lround(keyView->XAt(toTime))), rowY);
            QTest::mousePress(view, Qt::LeftButton, mods, from);
            QTest::mouseMove(view, from + QPoint(8, 0));
            QTest::mouseMove(view, to);
            QTest::mouseRelease(view, Qt::LeftButton, mods, to);
        };
        const AnimationSection& section = m_doc->Asset().tracks[clips].sections[0];
        drag(2.0, 2.5, {}); // move the body half a second later
        QCOMPARE(m_doc->Asset().tracks[clips].sections[0].time, 1.5);
        drag(m_doc->Asset().tracks[clips].sections[0].End(), 5.5, {}); // extend the end
        QCOMPARE(m_doc->Asset().tracks[clips].sections[0].length, 4.0);
        drag(1.5, 2.0, {}); // trim the start
        QCOMPARE(m_doc->Asset().tracks[clips].sections[0].clipIn, 0.5);
        drag(5.5, 3.75, Qt::AltModifier); // Alt retimes: the same 3.5 s of clip in 1.75 s
        const AnimationSection& retimed = m_doc->Asset().tracks[clips].sections[0];
        QVERIFY(retimed.speed > 1.9 && retimed.speed < 2.1);
        QVERIFY(std::fabs(retimed.speed * retimed.length - 3.5) < 1e-6); // the same part of the clip, played faster
        (void)section;

        // S splits the clip under the playhead; undo puts it back together.
        m_doc->SetTime(3.0);
        FocusPanel();
        m_doc->SetSelectedTracks({clips});
        QTest::keyClick(m_panel, Qt::Key_S);
        QCOMPARE(m_doc->Asset().tracks[clips].sections.size(), size_t(2));
        std::string undoError;
        QVERIFY(EditorUndoManager::Undo(&m_ctx, undoError));
        QCOMPARE(m_doc->Asset().tracks[clips].sections.size(), size_t(1));
        Shot(m_panel, "sequence-view-clip-sections");
        m_panel->ShowView(SequencerPanel::View::DopeSheet);
    }

    // Sequence view: clicking a key's tick in a track bar picks that key alone, so Delete removes only it; undo
    // brings it back. Dragging the bar still moves the whole track.
    void deleteOneKeyInSequenceView()
    {
        Entity probe = m_ctx.GetActiveScene()->CreateEntity("Probe");
        m_ctx.SelectEntity(probe);
        m_panel->SetSelection(probe);
        auto& t = probe.GetComponent<TransformComponent>();
        for (double time : {1.0, 2.0, 3.0}) {
            m_doc->SetTime(time);
            t.position = Vec3(static_cast<float>(time), 0, 0);
            m_doc->ToggleKey(probe, "Transform.position");
        }
        uint32_t track = 0;
        for (uint32_t i = 0; i < m_doc->Asset().tracks.size(); ++i) {
            if (m_doc->Asset().tracks[i].property == "Transform.position" && m_doc->SlotEntity(m_doc->Asset().tracks[i].slot) == probe) track = i;
        }
        QCOMPARE(m_doc->Asset().tracks[track].curves[0].keys.size(), size_t(3));
        m_panel->ShowView(SequencerPanel::View::Sequence);
        Layout()->SetView(0.0, 100.0);
        QWidget* view = CurrentView();
        auto* keyView = static_cast<SequencerTimeWidget*>(view);
        int rowY = -1;
        for (int i = 0; i < static_cast<int>(Layout()->Rows().size()); ++i) {
            const SequencerRow& row = Layout()->Rows()[i];
            if (row.kind == SequencerRow::Kind::Track && row.track == track) rowY = i * Layout()->RowHeight() - Layout()->ScrollY() + Layout()->RowHeight() / 2;
        }
        QVERIFY(rowY >= 0);
        QTest::mouseClick(view, Qt::LeftButton, {}, QPoint(static_cast<int>(std::lround(keyView->XAt(2.0))), rowY));
        QVERIFY(m_doc->SelectedTracks().empty());
        QVERIFY(!m_doc->SelectedKeys().empty());
        for (const auto& k : m_doc->SelectedKeys()) QCOMPARE(m_doc->Asset().tracks[k.track].curves[k.lane].keys[k.index].time, 2.0);
        FocusPanel();
        QTest::keyClick(m_panel, Qt::Key_Delete);
        QCOMPARE(m_doc->Asset().tracks[track].curves[0].keys.size(), size_t(2));
        std::string error;
        QVERIFY(EditorUndoManager::Undo(&m_ctx, error));
        QCOMPARE(m_doc->Asset().tracks[track].curves[0].keys.size(), size_t(3));
        m_panel->ShowView(SequencerPanel::View::DopeSheet);
    }

    // Cinematic tracks: cuts, a sound and a title are grouped at the top, drag and trim like clips, and the
    // preview shows the cut camera and the titles without touching gameplay cameras.
    void cinematicTracksInSequenceView()
    {
        Scene* scene = m_ctx.GetActiveScene();
        Entity camA = scene->CreateEntity("Cam A");
        camA.AddComponent<CameraComponent>();
        Entity camB = scene->CreateEntity("Cam B");
        camB.AddComponent<CameraComponent>();
        Entity director = scene->CreateEntity("Director");
        QVERIFY(m_doc->CreateTimelineOn(director));
        // A two-second tone as the sound.
        const QString wav = m_project.filePath(QStringLiteral("tone.wav"));
        {
            QFile f(wav);
            QVERIFY(f.open(QIODevice::WriteOnly));
            const quint32 rate = 22050, frames = rate * 2;
            QDataStream out(&f);
            out.setByteOrder(QDataStream::LittleEndian);
            f.write("RIFF", 4);
            out << quint32(36 + frames * 2);
            f.write("WAVEfmt ", 8);
            out << quint32(16) << quint16(1) << quint16(1) << rate << quint32(rate * 2) << quint16(2) << quint16(16);
            f.write("data", 4);
            out << quint32(frames * 2);
            for (quint32 i = 0; i < frames; ++i) out << qint16(12000 * std::sin(2.0 * 3.14159265 * 330.0 * i / rate) * (i > frames / 2 ? 1 : 0));
        }
        QVERIFY(m_doc->Edit(QStringLiteral("Cinematic"), [&](AnimationAsset& a) {
            const uint32_t slotA = AnimationEdit::BindEntity(a, *scene, camA, Entity(m_doc->Owner(), scene));
            const uint32_t slotB = AnimationEdit::BindEntity(a, *scene, camB, Entity(m_doc->Owner(), scene));
            const uint32_t cuts = AnimationEdit::FindOrAddTrack(a, AnimationTrackKind::CameraCut, 0, {}, {});
            a.tracks[cuts].cuts = {{0.0, slotA, 0.0}, {2.0, slotB, 0.5}};
            const uint32_t audio = AnimationEdit::FindOrAddTrack(a, AnimationTrackKind::Audio, 0, {}, {});
            a.tracks[audio].audio.push_back({1.0, 2.0, wav.toStdString()});
            const uint32_t titles = AnimationEdit::FindOrAddTrack(a, AnimationTrackKind::Title, 0, {}, {});
            TitleSection t;
            t.time = 0.5;
            t.length = 2.0;
            t.text = "VOYAGER";
            t.fadeIn = t.fadeOut = 0.0;
            a.tracks[titles].titles.push_back(t);
            a.letterbox = 2.39f;
            return true;
        }));
        m_panel->ShowView(SequencerPanel::View::Sequence);
        Layout()->SetScrollY(0);
        Layout()->SetView(0.0, 100.0);
        const auto& rows = Layout()->Rows();
        QVERIFY(!rows.empty());
        QCOMPARE(rows[0].kind, SequencerRow::Kind::Binding);
        QCOMPARE(rows[0].slot, kDirectorSlot); // the Cinematic group comes first
        uint32_t audioTrack = 0;
        int rowY = -1;
        for (int i = 0; i < static_cast<int>(rows.size()); ++i) {
            if (rows[i].kind == SequencerRow::Kind::Track && m_doc->Asset().tracks[rows[i].track].kind == AnimationTrackKind::Audio) {
                audioTrack = rows[i].track;
                rowY = i * Layout()->RowHeight() - Layout()->ScrollY() + Layout()->RowHeight() * 3 / 4;
            }
        }
        QVERIFY(rowY >= 0);
        QWidget* view = CurrentView();
        auto* keyView = static_cast<SequencerTimeWidget*>(view);
        auto drag = [&](double fromTime, double toTime) {
            const QPoint from(static_cast<int>(std::lround(keyView->XAt(fromTime))), rowY);
            const QPoint to(static_cast<int>(std::lround(keyView->XAt(toTime))), rowY);
            QTest::mousePress(view, Qt::LeftButton, {}, from);
            QTest::mouseMove(view, from + QPoint(8, 0));
            QTest::mouseMove(view, to);
            QTest::mouseRelease(view, Qt::LeftButton, {}, to);
        };
        drag(2.0, 2.5); // move the sound
        QCOMPARE(m_doc->Asset().tracks[audioTrack].audio[0].time, 1.5);
        drag(1.5, 2.0); // trim its start: it now starts half a second into the file
        QCOMPARE(m_doc->Asset().tracks[audioTrack].audio[0].trimIn, 0.5);
        QCOMPARE(m_doc->Asset().tracks[audioTrack].audio[0].time, 2.0);
        // S splits the sound at the playhead; the second half starts further into the file.
        m_doc->SetTime(2.5);
        FocusPanel();
        m_doc->SetSelectedTracks({audioTrack});
        QTest::keyClick(m_panel, Qt::Key_S);
        QCOMPARE(m_doc->Asset().tracks[audioTrack].audio.size(), size_t(2));
        QCOMPARE(m_doc->Asset().tracks[audioTrack].audio[1].trimIn, 1.0);
        std::string undoError;
        QVERIFY(EditorUndoManager::Undo(&m_ctx, undoError));
        QCOMPARE(m_doc->Asset().tracks[audioTrack].audio.size(), size_t(1));

        // Scrubbing previews the cut camera and the titles; gameplay cameras keep their settings.
        m_doc->SetTime(1.0);
        const auto* held = GetCinematicCamera(*scene);
        QVERIFY(held && held->camera == static_cast<entt::entity>(camA));
        const auto* state = GetCinematicState(*scene);
        QVERIFY(state && state->titles.size() == 1 && std::fabs(state->letterbox - 2.39f) < 1e-6f);
        m_doc->SetTime(3.0);
        QVERIFY(GetCinematicCamera(*scene) && GetCinematicCamera(*scene)->camera == static_cast<entt::entity>(camB));
        QVERIFY(!camA.GetComponent<CameraComponent>().isActive && !camB.GetComponent<CameraComponent>().isActive);
        Shot(m_panel, "sequence-view-cinematic-tracks");
        m_doc->EndPreview();
        QVERIFY(!GetCinematicCamera(*scene) && !GetCinematicState(*scene)); // stopping the preview gives everything back
        m_panel->ShowView(SequencerPanel::View::DopeSheet);
    }

    // Recording: the selected object is moved by hand while recording; stopping turns the take into a few keys that
    // follow it, as one undo step. The motion trail then shows its path.
    void recordObjectAndShowTrail()
    {
        Scene* scene = m_ctx.GetActiveScene();
        Entity drone = scene->CreateEntity("Drone");
        Entity director = scene->CreateEntity("Recorder");
        QVERIFY(m_doc->CreateTimelineOn(director));
        m_ctx.SelectEntity(drone);
        m_panel->SetSelection(drone);
        m_doc->SetTime(0.0);
        QVERIFY(m_doc->StartRecording({drone}));
        QVERIFY(m_doc->Recording());
        auto& t = drone.GetComponent<TransformComponent>();
        QElapsedTimer clock;
        clock.start();
        while (clock.elapsed() < 600) {
            t.position = Vec3(static_cast<float>(clock.elapsed()) / 100.0f, 0.0f, 0.0f); // 10 m/s along X
            QTest::qWait(10);
        }
        m_doc->StopRecording();
        QVERIFY(!m_doc->Recording());
        const AnimationTrack* track = TrackOf(m_doc->Asset(), "Transform.position");
        QVERIFY(track);
        QVERIFY(track->curves[0].keys.size() >= 2 && track->curves[0].keys.size() < 20); // reduced, not one key per sample
        QVERIFY(track->curves[0].keys.back().value > 4.0f);
        std::vector<Vec3> trail;
        std::vector<bool> keyed;
        m_doc->MotionTrail(trail, keyed);
        QVERIFY(trail.size() > 10);
        QVERIFY(std::count(keyed.begin(), keyed.end(), true) >= 2);
        // Dragging the last key's dot on the trail moves that key (identity view: screen = world x, y plus one).
        std::string undoError;
        {
            const float lastX = track->curves[0].keys.back().value;
            const size_t keyCount = track->curves[1].keys.size();
            QVERIFY(!m_doc->BeginTrailDrag(Mat4::Identity(), lastX + 1.5f, 1.0f, 2.0f, 2.0f, Vec3(0.0f, 0.0f, 1.0f), 0.1f)); // missed
            QVERIFY(m_doc->BeginTrailDrag(Mat4::Identity(), lastX + 1.0f, 1.0f, 2.0f, 2.0f, Vec3(0.0f, 0.0f, 1.0f), 0.1f));
            m_doc->DragTrailKey(Vec3(lastX, 2.0f, -5.0f), Vec3(0.0f, 0.0f, 1.0f));
            QVERIFY(std::fabs(m_doc->TrailDragPosition().y - 2.0f) < 1e-4f);
            m_doc->EndTrailDrag(true);
            const AnimationTrack* moved = TrackOf(m_doc->Asset(), "Transform.position");
            QVERIFY(moved && moved->curves[1].keys.size() == keyCount);
            QVERIFY(std::fabs(moved->curves[1].keys.back().value - 2.0f) < 1e-4f);
            QVERIFY(std::fabs(moved->curves[0].keys.back().value - lastX) < 1e-4f);
            QVERIFY(EditorUndoManager::Undo(&m_ctx, undoError)); // one step
            m_doc->Sync();
            QVERIFY(std::fabs(TrackOf(m_doc->Asset(), "Transform.position")->curves[1].keys.back().value) < 1e-3f);
            m_doc->MotionTrail(trail, keyed);
        }
        QVERIFY(EditorUndoManager::Undo(&m_ctx, undoError)); // the take is one step
        m_doc->Sync();
        QVERIFY(!TrackOf(m_doc->Asset(), "Transform.position"));
        m_doc->EndPreview();
    }

    // A property registered at runtime (as a plugin or game module does) can be keyed from the Inspector with no
    // Inspector code: a row labelled with it gets a diamond, and the Animatable Properties card lists it.
    void registryDrivenInspectorKeying()
    {
        static std::map<entt::entity, float> power;
        AnimatableProperty glow;
        glow.component = "Glow";
        glow.path = "power";
        glow.displayName = "Glow Power";
        glow.kind = AnimValueKind::Float;
        glow.get = [](Entity& e, AnimValue& v) {
            const auto it = power.find(static_cast<entt::entity>(e));
            if (it == power.end()) return false;
            v[0] = it->second;
            return true;
        };
        glow.set = [](Entity& e, const AnimValue& v) {
            power[static_cast<entt::entity>(e)] = v[0];
            return true;
        };
        QVERIFY(AnimatablePropertyRegistry::Instance().Register(glow));
        Entity lamp = Find(m_ctx, "Lamp");
        power[lamp] = 3.0f;

        // A card row labelled "Glow Power" gets a diamond automatically.
        QWidget card;
        auto* layout = new QVBoxLayout(&card);
        auto* row = new NumericPropertyEditor(QStringLiteral("Glow Power"), &card);
        layout->addWidget(row);
        const auto attached = AttachRegistryDiamonds(&card, "Glow", [lamp]() { return static_cast<entt::entity>(lamp); });
        QVERIFY(attached.count("Glow.power"));
        QVERIFY(row->findChild<KeyDiamond*>());

        // The card lists properties no other card shows, with a diamond that keys them.
        AnimatablePropertiesCard listed(&m_ctx, lamp, {}, nullptr);
        listed.show();
        KeyDiamond* diamond = DiamondFor(&listed, "Glow.power");
        QVERIFY(diamond);
        m_ctx.SelectEntity(lamp);
        m_panel->SetSelection(lamp);
        m_doc->SetTime(0.5);
        QTest::mouseClick(diamond, Qt::LeftButton);
        QVERIFY(TrackOf(m_doc->Asset(), "Glow.power"));
        m_doc->SetTime(1.5);
        power[lamp] = 9.0f; // the artist changes it at the new time, then keys it
        diamond->click();
        m_doc->SetTime(1.0);
        QVERIFY(std::fabs(power[lamp] - 6.0f) < 0.5f); // animated between 3 and 9
        QVERIFY(listed.Count() >= 1);
        m_doc->EndPreview();
        AnimatablePropertyRegistry::Instance().Unregister("Glow", "power");
    }

    // Bindings: a renamed object keeps its animation; a deleted one shows as missing without breaking playback.
    void bindingsSurviveRenameAndMissing()
    {
        Entity panelEntity = Find(m_ctx, "Panel");
        panelEntity.GetComponent<TagComponent>().tag = "Control panel";
        m_doc->Sync();
        Layout()->Rebuild();
        bool missing = false;
        for (const SequencerRow& row : Layout()->Rows()) missing |= row.missing;
        QVERIFY(!missing);
        m_ctx.GetActiveScene()->DestroyEntity(panelEntity);
        Layout()->Rebuild();
        missing = false;
        for (const SequencerRow& row : Layout()->Rows()) missing |= row.missing;
        QVERIFY(missing);
        Shot(m_panel, "missing-binding");
        m_doc->SetTime(0.5);
        m_doc->SetTime(1.5); // previewing with a missing binding is harmless
        QTest::keyClick(m_panel, Qt::Key_Escape);
    }

    // A reusable asset file: saved as an asset, played by two objects, edited once, undone in the file.
    void sharedAssetFile()
    {
        Entity lamp = Find(m_ctx, "Lamp");
        m_ctx.SelectEntity(lamp);
        m_panel->SetSelection(lamp);
        QVERIFY(m_doc->UseFile(QStringLiteral("assets/anim/LampShow.hesequence")));
        const auto path = AnimationLibrary::Resolve("assets/anim/LampShow.hesequence");
        QVERIFY(std::filesystem::exists(path));
        QVERIFY(lamp.GetComponent<TimelineComponent>().sequence.tracks.empty()); // moved into the file
        QCOMPARE(m_doc->GetSource(), SequencerDocument::Source::File);

        // A second lamp plays the same file.
        Entity second = m_ctx.GetActiveScene()->CreateEntity("Lamp 2");
        second.AddComponent<LightComponent>();
        auto& timeline = second.AddComponent<TimelineComponent>();
        timeline.animationPath = "assets/anim/LampShow.hesequence";
        QVERIFY(!AnimationLibrary::Load(timeline.animationPath)->tracks.empty());

        // Edit through the Sequencer: the file changes; undo puts the file back.
        const size_t before = AnimationLibrary::Load(timeline.animationPath)->tracks.size();
        m_doc->SetTime(3.0);
        lamp.GetComponent<LightComponent>().range = 7.0f;
        m_doc->ToggleKey(lamp, "Light.range");
        QCOMPARE(AnimationLibrary::Load(timeline.animationPath)->tracks.size(), before + 1);
        std::string error;
        QVERIFY(EditorUndoManager::Undo(&m_ctx, error));
        QCOMPARE(AnimationLibrary::Load(timeline.animationPath)->tracks.size(), before);
        m_doc->Sync();
        QCOMPARE(m_doc->Asset().tracks.size(), before);
    }

    // A big sequence: 400 tracks of 300 keys each. Painting and editing stay interactive.
    void largeSequenceStaysResponsive()
    {
        const auto measure = [this](int objects) -> std::array<double, 4> {
        Scene* scene = m_ctx.GetActiveScene();
        Entity director = scene->CreateEntity("Big director " + std::to_string(objects));
        auto& timeline = director.AddComponent<TimelineComponent>();
        timeline.duration = 10.0f;
        AnimationAsset& seq = timeline.sequence;
        for (int e = 0; e < objects; ++e) {
            Entity prop = scene->CreateEntity("Prop " + std::to_string(objects) + "." + std::to_string(e));
            prop.AddComponent<LightComponent>();
            const uint32_t slot = AnimationEdit::BindEntity(seq, *scene, prop, director);
            for (const char* property : {"Transform.position", "Transform.rotation", "Transform.scale", "Light.intensity"}) {
                const bool rotation = std::string(property) == "Transform.rotation";
                const uint32_t t = AnimationEdit::FindOrAddTrack(seq, rotation ? AnimationTrackKind::Rotation : AnimationTrackKind::Property,
                                                                 slot, {}, property);
                for (int lane : AnimationEdit::Lanes(seq.tracks[t])) {
                    for (int k = 0; k < 300; ++k) seq.tracks[t].curves[lane].keys.push_back({k / 30.0, static_cast<float>(std::sin(k * 0.1 + e))});
                    seq.tracks[t].curves[lane].Normalize();
                }
            }
        }
        m_ctx.SelectEntity(director);
        m_panel->SetSelection(director);
        if (m_doc->Asset().tracks.size() != size_t(4 * objects)) return {1e9, 1e9, 1e9, 1e9};
        m_panel->ShowView(SequencerPanel::View::DopeSheet);
        Layout()->SetView(0.0, 100.0);
        QElapsedTimer timer;
        timer.start();
        for (int i = 0; i < 10; ++i) CurrentView()->repaint();
        const double paintMs = timer.nsecsElapsed() / 1e6 / 10.0;
        timer.restart();
        for (int i = 0; i < 10; ++i) m_doc->SetTime(i * 0.5); // scrubbing previews all 100 objects
        const double scrubMs = timer.nsecsElapsed() / 1e6 / 10.0;
        m_doc->SetSelectedTracks({0, 1, 2, 3});
        m_panel->ShowView(SequencerPanel::View::Curves);
        timer.restart();
        for (int i = 0; i < 10; ++i) CurrentView()->repaint();
        const double curveMs = timer.nsecsElapsed() / 1e6 / 10.0;
        std::vector<AnimationEdit::KeyRef> keys;
        for (uint32_t t = 0; t < 4u * objects; ++t) keys.push_back({t, 0, 10});
        timer.restart();
        m_doc->Edit(QStringLiteral("Move keys"), [&](AnimationAsset& a) { AnimationEdit::MoveKeys(a, keys, 0.1, 0.0f); return true; });
        const double editMs = timer.nsecsElapsed() / 1e6;
        qInfo("%d tracks x 300 keys: dope sheet paint %.1f ms, curve paint %.1f ms, scrub %.1f ms, edit with undo %.1f ms", 4 * objects,
              paintMs, curveMs, scrubMs, editMs);
        return {paintMs, curveMs, scrubMs, editMs};
        };
        const auto quarter = measure(25);
        const auto [paintMs, curveMs, scrubMs, editMs] = measure(100);
        // The same in every configuration: four times the tracks take about four times as long, not sixteen.
        QVERIFY2(paintMs < quarter[0] * 12.0, qPrintable(QString::number(paintMs / quarter[0])));
        QVERIFY2(scrubMs < quarter[2] * 12.0, qPrintable(QString::number(scrubMs / quarter[2])));
        QVERIFY2(editMs < quarter[3] * 12.0, qPrintable(QString::number(editMs / quarter[3])));
        QVERIFY2(paintMs < 20.0 * kLimitScale, qPrintable(QString::number(paintMs)));
        QVERIFY2(curveMs < 50.0 * kLimitScale, qPrintable(QString::number(curveMs)));
        QVERIFY2(scrubMs < 33.0 * kLimitScale, qPrintable(QString::number(scrubMs)));
        QVERIFY2(editMs < 100.0 * kLimitScale, qPrintable(QString::number(editMs))); // no whole-scene snapshot for key edits
        QTest::keyClick(m_panel, Qt::Key_Escape);
    }

    // Regression: the scene the Sequencer opened is replaced (another scene opened, Play stopped) while it stays open.
    // Selecting, scrubbing and drawing the trail afterwards read only the scene that is active now (they used to
    // read the old one after it was gone, an intermittent crash). Runs last: it replaces the test scene.
    void sceneReplacedUnderTheSequencer()
    {
        for (int round = 0; round < 3; ++round) {
            m_ctx.NewScene("Replaced " + std::to_string(round));
            Scene* scene = m_ctx.GetActiveScene();
            Entity probe = scene->CreateEntity("Probe");
            Entity director = scene->CreateEntity("Director");
            QVERIFY(m_doc->CreateTimelineOn(director));
            m_doc->SetEditorSelection(probe);
            m_doc->SetTime(0.5);
            const entt::entity stale = probe;
            m_ctx.NewScene("Next " + std::to_string(round)); // the document's scene is gone now
            m_doc->SetEditorSelection(stale);
            m_panel->SetSelection(Entity(stale, m_ctx.GetActiveScene()));
            m_doc->SetTime(1.0);
            std::vector<Vec3> trail;
            std::vector<bool> keyed;
            m_doc->MotionTrail(trail, keyed);
            QVERIFY(trail.empty());
            QVERIFY(!m_doc->IsOpen());
            m_doc->EndPreview();
            QApplication::processEvents();
        }
    }

    void cleanupTestCase()
    {
        m_doc->EndPreview();
        delete m_panel;
        AnimationLibrary::SetProjectRoot({});
    }
};

QTEST_MAIN(SequencerUiTests)
#include "SequencerUiTests.moc"
