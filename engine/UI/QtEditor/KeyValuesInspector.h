#pragma once

#if HEPHAESTUS_EDITOR_QT_UI

#include "ComponentInspector.h"

class QTableWidget;

namespace Hephaestus {
namespace QtEditor {

// Key Values: the component's key and value strings as an editable two column table, with rows to add and remove.
// Several selected entities show the first one's pairs; an edit writes the whole table to each of them.
class KeyValuesInspector : public ComponentInspector
{
    Q_OBJECT
public:
    explicit KeyValuesInspector(EditorContext* ctx, entt::entity entity, QWidget* parent = nullptr);
    void Refresh() override;

private:
    void buildUI();
    void writeTable(const char* label);
    QTableWidget* m_table = nullptr;
};

} // namespace QtEditor
} // namespace Hephaestus

#endif
