#include "SettingsSchema.h"

namespace {

using Hephaestus::Tools::SettingControlType;
using Hephaestus::Tools::SettingDefinition;

SettingDefinition MakeDef(const QString& id,
                          const QString& categoryId,
                          const QString& categoryLabel,
                          const QString& key,
                          const QString& label,
                          SettingControlType type,
                          const QVariant& defaultValue,
                          const QVariant& minValue = {},
                          const QVariant& maxValue = {},
                          const QStringList& enumOptions = {})
{
    SettingDefinition def;
    def.id = id;
    def.categoryId = categoryId;
    def.categoryLabel = categoryLabel;
    def.key = key;
    def.label = label;
    def.controlType = type;
    def.defaultValue = defaultValue;
    def.minValue = minValue;
    def.maxValue = maxValue;
    def.enumOptions = enumOptions;
    return def;
}

} // namespace

namespace Hephaestus::Tools {

SettingsSchemaRegistry& SettingsSchemaRegistry::Instance()
{
    static SettingsSchemaRegistry instance;
    return instance;
}

SettingsSchemaRegistry::SettingsSchemaRegistry()
{
    RegisterBuiltins();
}

const QVector<SettingDefinition>& SettingsSchemaRegistry::EngineSettings() const
{
    return m_engineDefinitions;
}

const QVector<SettingDefinition>& SettingsSchemaRegistry::ProjectSettings() const
{
    return m_projectDefinitions;
}

void SettingsSchemaRegistry::RegisterEngineSetting(const SettingDefinition& definition)
{
    if (definition.id.isEmpty() || ContainsId(m_engineDefinitions, definition.id)) {
        return;
    }
    m_engineDefinitions.push_back(definition);
}

void SettingsSchemaRegistry::RegisterProjectSetting(const SettingDefinition& definition)
{
    if (definition.id.isEmpty() || ContainsId(m_projectDefinitions, definition.id)) {
        return;
    }
    m_projectDefinitions.push_back(definition);
}

bool SettingsSchemaRegistry::ContainsId(const QVector<SettingDefinition>& definitions, const QString& id)
{
    for (const SettingDefinition& definition : definitions) {
        if (definition.id.compare(id, Qt::CaseInsensitive) == 0) {
            return true;
        }
    }
    return false;
}

void SettingsSchemaRegistry::RegisterBuiltins()
{
    m_engineDefinitions = {
        MakeDef("engine.general.autosaveInterval", "general", "General", "autosaveInterval", "Autosave Interval (s)", SettingControlType::Int,
            120, 10, 7200),
        MakeDef("engine.general.defaultProjectLocation", "general", "General", "defaultProjectLocation", "Default Project Location", SettingControlType::Path,
            QString()),

        MakeDef("engine.editor.gizmoSize", "editor", "Editor", "gizmoSize", "Gizmo Size", SettingControlType::Float,
            1.0, 0.1, 5.0),
        MakeDef("engine.editor.gridSnappingDefault", "editor", "Editor", "gridSnappingDefault", "Grid Snapping Default", SettingControlType::Bool,
            true),
        MakeDef("engine.editor.cameraSpeedDefault", "editor", "Editor", "cameraSpeedDefault", "Camera Speed Default", SettingControlType::Float,
            4.0, 0.1, 50.0)
    };

    m_projectDefinitions = {
        MakeDef("project.info.name", "projectInfo", "Project Info", "name", "Project Name", SettingControlType::String,
            QStringLiteral("Untitled Project")),
        MakeDef("project.info.description", "projectInfo", "Project Info", "description", "Description", SettingControlType::String,
            QString()),
        MakeDef("project.info.version", "projectInfo", "Project Info", "version", "Version", SettingControlType::String,
            QStringLiteral("1.0.0")),
        MakeDef("project.info.companyName", "projectInfo", "Project Info", "companyName", "Company Name", SettingControlType::String,
            QString()),
        MakeDef("project.info.defaultScene", "projectInfo", "Project Info", "defaultScene", "Startup Scene", SettingControlType::String,
            QString()),
        MakeDef("project.info.lastScene", "projectInfo", "Project Info", "lastScene", "Last Scene", SettingControlType::String,
            QString()),

        MakeDef("project.rendering.defaultSkybox", "rendering", "Rendering", "defaultSkybox", "Default Skybox", SettingControlType::Path,
            QString()),
        MakeDef("project.rendering.quality", "rendering", "Rendering", "quality", "Default Visual Quality", SettingControlType::Enum,
            QStringLiteral("High"), {}, {}, {QStringLiteral("Low"), QStringLiteral("Medium"), QStringLiteral("High"), QStringLiteral("Ultra")}),
        MakeDef("project.rendering.upscaling", "rendering", "Rendering", "upscaling", "Default Resolution Mode", SettingControlType::Enum,
            QStringLiteral("Native"), {}, {}, {QStringLiteral("Native"), QStringLiteral("NativeAA"), QStringLiteral("Quality"),
                                               QStringLiteral("Balanced"), QStringLiteral("Performance"), QStringLiteral("Dynamic")}),
        MakeDef("project.rendering.upscaler", "rendering", "Rendering", "upscaler", "Default Upscaler", SettingControlType::Enum,
            QStringLiteral("Engine"), {}, {}, {QStringLiteral("Engine"), QStringLiteral("FSR1"), QStringLiteral("FSR3")}),
        MakeDef("project.rendering.targetFps", "rendering", "Rendering", "targetFps", "Dynamic Resolution Target FPS", SettingControlType::Enum,
            QStringLiteral("60"), {}, {}, {QStringLiteral("30"), QStringLiteral("40"), QStringLiteral("60"), QStringLiteral("90"),
                                          QStringLiteral("120"), QStringLiteral("144")}),
        MakeDef("project.rendering.dynamicMin", "rendering", "Rendering", "dynamicMin", "Dynamic Resolution Minimum (%)", SettingControlType::Enum,
            QStringLiteral("50"), {}, {}, {QStringLiteral("33"), QStringLiteral("50"), QStringLiteral("58"), QStringLiteral("67"),
                                          QStringLiteral("75"), QStringLiteral("85")}),
        MakeDef("project.rendering.dynamicMax", "rendering", "Rendering", "dynamicMax", "Dynamic Resolution Maximum (%)", SettingControlType::Enum,
            QStringLiteral("100"), {}, {}, {QStringLiteral("67"), QStringLiteral("75"), QStringLiteral("85"), QStringLiteral("100")}),
        MakeDef("project.rendering.meshDetail", "rendering", "Rendering", "meshDetail", "Mesh Detail", SettingControlType::Enum,
            QStringLiteral("Fine"), {}, {}, {QStringLiteral("Original"), QStringLiteral("Fine"), QStringLiteral("Balanced"),
                                             QStringLiteral("Fast")}),
        MakeDef("project.rendering.physicsEnabled", "rendering", "Rendering", "physicsEnabled", "Physics Enabled", SettingControlType::Bool,
            true),

        MakeDef("project.input.defaultInputProfile", "input", "Input", "defaultInputProfile", "Default Input Profile", SettingControlType::String,
            QStringLiteral("assets/input/Default.heinput")),

        MakeDef("project.build.defaultConfiguration", "build", "Build", "defaultConfiguration", "Default Configuration", SettingControlType::Enum,
            QStringLiteral("Development"), {}, {}, {QStringLiteral("Development"), QStringLiteral("Release")}),
        MakeDef("project.build.windowTitle", "build", "Build", "windowTitle", "Window Title", SettingControlType::String,
            QString()),
        MakeDef("project.build.applicationIcon", "build", "Build", "applicationIcon", "Application Icon", SettingControlType::Path,
            QString()),
        MakeDef("project.build.defaultResolution", "build", "Build", "defaultResolution", "Default Resolution", SettingControlType::Enum,
            QStringLiteral("1920x1080"), {}, {}, {QStringLiteral("1280x720"), QStringLiteral("1600x900"), QStringLiteral("1920x1080"), QStringLiteral("2560x1440")}),
        MakeDef("project.build.fullscreenDefault", "build", "Build", "fullscreenDefault", "Fullscreen Default", SettingControlType::Bool,
            false),
        MakeDef("project.build.vsyncDefault", "build", "Build", "vsyncDefault", "VSync Default", SettingControlType::Bool,
            true),
        MakeDef("project.build.leaveOutImportedSources", "build", "Build", "leaveOutImportedSources",
            "Leave Out Imported Sources", SettingControlType::Bool, false),
        MakeDef("project.build.runtimeFiles", "build", "Build", "runtimeFiles", "Runtime Files", SettingControlType::String,
            QString())
    };
}

} // namespace Hephaestus::Tools
