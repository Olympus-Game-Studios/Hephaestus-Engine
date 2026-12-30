#pragma once

#if HEPHAESTUS_EDITOR_QT_UI

#include "../../Assets/AssetTypes.h"

#include <QDialog>
#include <QLineEdit>
#include <QListWidget>
#include <QLabel>
#include <QPushButton>
#include <QString>
#include <QStringList>
#include <optional>
#include <vector>

class QCheckBox;

namespace Hephaestus {
namespace QtEditor {

class AssetPickerDialog : public QDialog
{
    Q_OBJECT
public:
    /// With a non-empty `formatsKey`, a row of toggles, one per file extension the assets of `type` have, hides and
    /// shows each format; `defaultFormats` (".hdr", ".exr") start on, and the choice is remembered under the key.
    explicit AssetPickerDialog(AssetType type, QWidget* parent = nullptr, const QStringList& defaultFormats = {},
                               const QString& formatsKey = {});

    std::optional<QString> selectedPortablePath() const { return m_selected; }

    static std::optional<QString> Choose(AssetType type, QWidget* parent,
                                         const QString& currentPath = {}, const QStringList& defaultFormats = {},
                                         const QString& formatsKey = {});

private:
    void rebuildList();
    AssetType m_type = AssetType::Unknown;
    QLineEdit* m_search = nullptr;
    QListWidget* m_list = nullptr;
    QLabel* m_preview = nullptr;
    std::optional<QString> m_selected;
    QString m_formatsKey;
    std::vector<QCheckBox*> m_formatToggles; ///< each one's text is its extension, ".exr"
};

} // namespace QtEditor
} // namespace Hephaestus

#endif
