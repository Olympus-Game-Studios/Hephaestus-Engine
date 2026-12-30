#pragma once

#include "SettingsSchema.h"

#include <QHash>
#include <QJsonObject>
#include <QString>

namespace Hephaestus::Tools {

class ProjectSettingsManager {
public:
    static constexpr int kSettingsVersion = 1;

    explicit ProjectSettingsManager(const QString& projectRoot = QString());

    void SetProjectRoot(const QString& projectRoot);
    bool IsAvailable() const;

    bool Load();
    bool Save() const;

    QString SettingsFilePath() const;

    const QVector<SettingDefinition>& Definitions() const;
    QStringList CategoryIds() const;
    QString CategoryLabel(const QString& categoryId) const;

    QVariant Value(const QString& id) const;
    QHash<QString, QVariant> Values() const;

    void SetValue(const QString& id, const QVariant& value);
    void SetValues(const QHash<QString, QVariant>& values);
    void ResetCategoryToDefaults(const QString& categoryId);

    /** Workspace mode the editor opens this project in ("default", "artist", "programmer" or "animation"); empty when unset. */
    QString EditorMode() const;
    bool SetEditorMode(const QString& mode) const;

    /** Records engineVersion as the project's "engineVersion" (the newest engine that has opened it)
        unless the project already records a newer one, which it then returns; otherwise returns empty. */
    QString RecordEngineVersion(const QString& engineVersion) const;

private:
    static QVariant Validate(const SettingDefinition& definition, const QVariant& value);
    bool SetProjectMetadata(const QString& key, const QJsonValue& value) const;

    QString m_projectRoot;
    QHash<QString, QVariant> m_values;
    QJsonObject m_loadedRoot;
};

} // namespace Hephaestus::Tools
