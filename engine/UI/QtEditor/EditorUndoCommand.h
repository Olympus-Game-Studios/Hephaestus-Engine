#pragma once

/**
 * @file EditorUndoCommand.h
 * @brief Lightweight undo/redo system for the Qt editor.
 *
 * Snapshot-based undo/redo serialises the whole scene before each action.
 * Redo is cleared whenever a new snapshot is pushed after undoing.
 */

#if HEPHAESTUS_EDITOR_QT_UI

#include <QString>
#include <functional>
#include <memory>
#include <string>
#include <vector>

class Scene;

namespace Hephaestus {

class EditorContext;

namespace QtEditor {

/**
 * A change that undoes and redoes itself without a scene snapshot: for edits too frequent or too large to
 * snapshot the whole scene for (animation keys in a big sequence). It sits on the same undo and redo stacks as
 * scene snapshots, in order, so the two kinds undo correctly around each other.
 */
class EditorUndoAction
{
public:
    virtual ~EditorUndoAction() = default;
    virtual bool Undo(EditorContext* ctx, std::string& outError) = 0;
    virtual bool Redo(EditorContext* ctx, std::string& outError) = 0;
};

class EditorUndoManager
{
public:
    /**
     * Records a change already made, as an action that knows how to reverse and repeat itself.
     * Clears the redo stack. Scenes with a custom push handler (the Prefab Editor) do not take actions:
     * check UsesCustomHandler first and snapshot instead.
     */
    static void PushAction(EditorContext* ctx, const std::string& label, std::shared_ptr<EditorUndoAction> action);
    static bool UsesCustomHandler(EditorContext* ctx);

    /**
     * Push a full-scene undo snapshot before an edit.
     * Clears the redo stack for the active scene.
     */
    static void PushSnapshot(EditorContext* ctx, const std::string& label = "");

    /**
     * Push a scene snapshot and keep a backup of a prefab file so Apply-to-Prefab
     * can restore both the scene and the source asset on undo.
     */
    static void PushSnapshotWithPrefabBackup(EditorContext* ctx, const std::string& label,
                                             const std::string& prefabPath,
                                             const std::string& prefabBackup);

    /** Push a scene snapshot that also backs up a file the edit changes (an animation asset), restored by undo and redo. */
    static void PushSnapshotWithFileBackup(EditorContext* ctx, const std::string& label, const std::string& filePath);

    /**
     * Undo — restores the last snapshot and pushes the current state onto redo.
     */
    static bool Undo(EditorContext* ctx, std::string& outError);

    /**
     * Redo — restores the last redo snapshot and pushes the current state onto undo.
     */
    static bool Redo(EditorContext* ctx, std::string& outError);

    static bool CanUndo(EditorContext* ctx);
    static bool CanRedo(EditorContext* ctx);
    static void DiscardLastSnapshot(EditorContext* ctx);
    static bool RestoreAndDiscardLastSnapshot(EditorContext* ctx, std::string& outError);

    using CustomPushHandler = std::function<void(const std::string& label)>;
    static void SetCustomPushHandler(Scene* scene, CustomPushHandler handler);
    static void ClearCustomPushHandler(Scene* scene);
};

} // namespace QtEditor
} // namespace Hephaestus

#endif // HEPHAESTUS_EDITOR_QT_UI
