#if HEPHAESTUS_EDITOR_QT_UI

#include "AssetPickerDialog.h"

#include "../../Assets/AssetManager.h"
#include "../../Assets/AssetPathPolicy.h"

#include <QCheckBox>
#include <QDialogButtonBox>
#include <QSettings>
#include <set>
#include <QListWidgetItem>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <algorithm>
#include <filesystem>

namespace Hephaestus {
namespace QtEditor {

namespace {

QString LowerExtension(const std::string& path) {
    return QString::fromStdString(std::filesystem::path(path).extension().string()).toLower();
}

} // namespace

AssetPickerDialog::AssetPickerDialog(AssetType type, QWidget* parent, const QStringList& defaultFormats,
                                     const QString& formatsKey)
    : QDialog(parent)
    , m_type(type)
    , m_formatsKey(formatsKey)
{
    setWindowTitle(tr("Select %1").arg(QString::fromUtf8(ToString(type))));
    resize(420, 480);
    auto* layout = new QVBoxLayout(this);
    m_search = new QLineEdit(this);
    m_search->setPlaceholderText(tr("Search…"));
    m_search->setClearButtonEnabled(true);
    layout->addWidget(m_search);
    if (!formatsKey.isEmpty()) {
        // The formats there are, each a toggle; the ones last left on (else the defaults) start on.
        std::set<QString> formats;
        for (const auto& asset : AssetManager::GetInstance().GetAssetsByType(type)) {
            const QString extension = LowerExtension(asset.absolutePath);
            if (!extension.isEmpty()) formats.insert(extension);
        }
        for (const QString& format : defaultFormats) formats.insert(format.toLower());
        const QStringList shown =
            QSettings().value(QStringLiteral("AssetPicker/") + formatsKey, defaultFormats).toStringList();
        auto* row = new QHBoxLayout();
        row->addWidget(new QLabel(tr("Formats:"), this));
        for (const QString& format : formats) {
            auto* toggle = new QCheckBox(format, this);
            toggle->setChecked(shown.contains(format, Qt::CaseInsensitive));
            connect(toggle, &QCheckBox::toggled, this, [this]() {
                QStringList on;
                for (const QCheckBox* box : m_formatToggles) {
                    if (box->isChecked()) on << box->text();
                }
                QSettings().setValue(QStringLiteral("AssetPicker/") + m_formatsKey, on);
                rebuildList();
            });
            m_formatToggles.push_back(toggle);
            row->addWidget(toggle);
        }
        row->addStretch(1);
        layout->addLayout(row);
    }
    m_list = new QListWidget(this);
    layout->addWidget(m_list, 1);
    m_preview = new QLabel(this);
    m_preview->setWordWrap(true);
    m_preview->setStyleSheet("color: #9DA3AE;");
    layout->addWidget(m_preview);
    auto* buttons = new QDialogButtonBox(
        QDialogButtonBox::Ok | QDialogButtonBox::Cancel | QDialogButtonBox::Reset, this);
    buttons->button(QDialogButtonBox::Reset)->setText(tr("Clear"));
    layout->addWidget(buttons);

    connect(m_search, &QLineEdit::textChanged, this, [this]() { rebuildList(); });
    connect(m_list, &QListWidget::itemSelectionChanged, this, [this]() {
        auto* item = m_list->currentItem();
        m_preview->setText(item ? item->data(Qt::UserRole).toString() : QString());
    });
    connect(m_list, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem* item) {
        if (!item) return;
        m_selected = item->data(Qt::UserRole).toString();
        accept();
    });
    connect(buttons, &QDialogButtonBox::accepted, this, [this]() {
        auto* item = m_list->currentItem();
        if (item) {
            m_selected = item->data(Qt::UserRole).toString();
        }
        accept();
    });
    connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    connect(buttons->button(QDialogButtonBox::Reset), &QPushButton::clicked, this, [this]() {
        m_selected = QString();
        accept();
    });
    rebuildList();
}

void AssetPickerDialog::rebuildList()
{
    m_list->clear();
    const QString query = m_search->text().trimmed().toLower();
    auto assets = AssetManager::GetInstance().GetAssetsByType(m_type);
    std::sort(assets.begin(), assets.end(), [](const AssetInfo& a, const AssetInfo& b) {
        return a.name < b.name;
    });
    QStringList formats; // empty: every format
    for (const QCheckBox* box : m_formatToggles) {
        if (box->isChecked()) formats << box->text();
    }
    for (const auto& asset : assets) {
        if (!m_formatToggles.empty() && !formats.contains(LowerExtension(asset.absolutePath))) {
            continue;
        }
        const QString name = QString::fromStdString(asset.name);
        std::string portable = Hephaestus::AssetPathPolicy::ToPortableKey(
            std::filesystem::path(AssetManager::GetInstance().GetProjectRoot()),
            asset.absolutePath);
        if (portable.empty()) {
            portable = asset.relativePath;
            if (portable.rfind("assets/", 0) != 0 && portable.rfind(".engine/", 0) != 0) {
                portable = "assets/" + portable;
            }
        }
        const QString path = QString::fromStdString(portable);
        if (!query.isEmpty() &&
            !name.toLower().contains(query) &&
            !path.toLower().contains(query)) {
            continue;
        }
        auto* item = new QListWidgetItem(name, m_list);
        item->setData(Qt::UserRole, path);
        item->setToolTip(path);
    }
}

std::optional<QString> AssetPickerDialog::Choose(AssetType type, QWidget* parent,
                                                 const QString& currentPath, const QStringList& defaultFormats,
                                                 const QString& formatsKey)
{
    AssetPickerDialog dialog(type, parent, defaultFormats, formatsKey);
    if (!currentPath.isEmpty()) {
        for (int i = 0; i < dialog.m_list->count(); ++i) {
            if (dialog.m_list->item(i)->data(Qt::UserRole).toString().compare(
                    currentPath, Qt::CaseInsensitive) == 0) {
                dialog.m_list->setCurrentRow(i);
                break;
            }
        }
    }
    if (dialog.exec() != QDialog::Accepted) {
        return std::nullopt;
    }
    return dialog.m_selected;
}

} // namespace QtEditor
} // namespace Hephaestus

#endif
