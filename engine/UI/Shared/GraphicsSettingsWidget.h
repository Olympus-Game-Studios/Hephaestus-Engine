#pragma once

#include "../../Render/GraphicsSettings.h"

#include <QWidget>

#include <functional>
#include <string>

class QCheckBox;
class QComboBox;
class QLabel;
class QTableWidget;

namespace Hephaestus::UI {

/// Project Settings > Graphics: which renderers a project uses and what its quality profiles mean
/// (.hephaestus/graphics.json).
class GraphicsSettingsWidget : public QWidget {
public:
    explicit GraphicsSettingsWidget(QWidget* parent = nullptr);

    /// `runningRenderer` and `device` describe the editor's own renderer; empty before the viewport exists.
    bool Load(const QString& projectRoot, const std::string& runningRenderer, const DeviceProfile& device, QString* error);
    bool Save(QString* error);
    bool IsDirty() const { return m_dirty; }
    void SetChangedCallback(std::function<void()> callback) { m_changed = std::move(callback); }

private:
    void Rebuild();         ///< every control from m_config
    void RebuildSettings(); ///< the table for the selected scope
    void UpdateStatus();
    void Changed();
    /// The override object the table edits: a quality profile's, or a renderer's for every profile.
    nlohmann::json& ScopeSettings();
    void AddRendererItems(QComboBox* combo, const QString& none, const std::string& selected);

    GraphicsConfig m_config;
    std::string m_projectRoot;
    std::string m_runningRenderer;
    DeviceProfile m_device;
    bool m_dirty = false;
    bool m_rebuilding = false;
    std::function<void()> m_changed;

    QLabel* m_running = nullptr;
    QComboBox* m_default = nullptr;
    QComboBox* m_fallback = nullptr;
    QComboBox* m_profile = nullptr;
    QCheckBox* m_requireRayTracing = nullptr;
    std::vector<QCheckBox*> m_allowed; ///< one per implemented renderer, in KnownRendererProfiles order
    QComboBox* m_scope = nullptr;
    QLabel* m_scopeRendererLabel = nullptr;
    QComboBox* m_scopeRenderer = nullptr;
    QTableWidget* m_settings = nullptr;
    QLabel* m_status = nullptr;
};

} // namespace Hephaestus::UI
