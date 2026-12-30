#if HEPHAESTUS_EDITOR_QT_UI

#include "KeyValuesInspector.h"

#include "../../Scene/Components.h"

#include <QHBoxLayout>
#include <QHeaderView>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include <algorithm>

namespace Hephaestus {
namespace QtEditor {

KeyValuesInspector::KeyValuesInspector(EditorContext* ctx, entt::entity entity, QWidget* parent)
    : ComponentInspector(tr("Key Values"), ctx, entity, parent)
{
    SetTypeName("KeyValues");
    buildUI();
    Refresh();
}

void KeyValuesInspector::buildUI()
{
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(6, 10, 6, 6);
    m_table = new QTableWidget(0, 2, this);
    m_table->setHorizontalHeaderLabels({ tr("Key"), tr("Value") });
    m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_table->horizontalHeader()->setStretchLastSection(true);
    m_table->verticalHeader()->setVisible(false);
    m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
    m_table->setAccessibleName(tr("Key values"));
    layout->addWidget(m_table);

    auto* buttons = new QHBoxLayout();
    auto* add = new QPushButton(tr("Add"), this);
    auto* remove = new QPushButton(tr("Remove"), this);
    add->setToolTip(tr("Add a key"));
    remove->setToolTip(tr("Remove the selected keys"));
    buttons->addWidget(add);
    buttons->addWidget(remove);
    buttons->addStretch();
    layout->addLayout(buttons);

    connect(m_table, &QTableWidget::itemChanged, this, [this](QTableWidgetItem*) {
        if (!m_updating) writeTable("Edit key value");
    });
    connect(add, &QPushButton::clicked, this, [this]() {
        m_updating = true;
        const int row = m_table->rowCount();
        m_table->insertRow(row);
        m_table->setItem(row, 0, new QTableWidgetItem(QStringLiteral("key")));
        m_table->setItem(row, 1, new QTableWidgetItem());
        m_updating = false;
        writeTable("Add key value");
        m_table->editItem(m_table->item(row, 0));
    });
    connect(remove, &QPushButton::clicked, this, [this]() {
        std::vector<int> rows;
        for (const QModelIndex& index : m_table->selectionModel()->selectedRows()) rows.push_back(index.row());
        if (rows.empty()) return;
        std::sort(rows.rbegin(), rows.rend());
        m_updating = true;
        for (int row : rows) m_table->removeRow(row);
        m_updating = false;
        writeTable("Remove key value");
    });
}

void KeyValuesInspector::writeTable(const char* label)
{
    std::vector<std::pair<std::string, std::string>> values;
    for (int row = 0; row < m_table->rowCount(); ++row) {
        const QTableWidgetItem* key = m_table->item(row, 0);
        const QTableWidgetItem* value = m_table->item(row, 1);
        values.emplace_back(key ? key->text().toStdString() : std::string(),
                            value ? value->text().toStdString() : std::string());
    }
    BeginEdit(label);
    ForEachTarget<KeyValuesComponent>([&](KeyValuesComponent& keyValues, entt::entity) {
        keyValues.values = values;
    });
    EndEdit();
}

void KeyValuesInspector::Refresh()
{
    EndEdit();
    if (!m_ctx || !m_ctx->HasActiveScene()) return;
    const KeyValuesComponent* shown = nullptr;
    VisitTargets<KeyValuesComponent>([&](KeyValuesComponent& keyValues, entt::entity) {
        if (!shown) shown = &keyValues;
    });
    m_updating = true;
    m_table->setRowCount(shown ? static_cast<int>(shown->values.size()) : 0);
    for (int row = 0; shown && row < static_cast<int>(shown->values.size()); ++row) {
        const auto& [key, value] = shown->values[static_cast<size_t>(row)];
        m_table->setItem(row, 0, new QTableWidgetItem(QString::fromStdString(key)));
        m_table->setItem(row, 1, new QTableWidgetItem(QString::fromStdString(value)));
    }
    m_updating = false;
}

} // namespace QtEditor
} // namespace Hephaestus

#endif
