/**
 * @file MeshRendererInspector.cpp
 * @brief Implementation of the MeshRendererComponent + material-slots inspector.
 *
 * Material slot migration rule:
 *   If MeshRendererComponent::submeshCount > appliedMaterialPaths.size(),
 *   we pad the vector with empty strings at display time.  Slot 0 may
 *   already contain the legacy single-material path from older scenes.
 *   When saving, the full appliedMaterialPaths array is written, so the
 *   migration is transparent and backwards-compatible.
 */

#if HEPHAESTUS_EDITOR_QT_UI

#include "MeshRendererInspector.h"
#include "EditorUndoCommand.h"
#include "MaterialGraphQtEditorDialog.h"
#include "AssetPickerDialog.h"
#include "InspectorMime.h"
#include "PropertyEditors.h"

#include "../../Assets/AssetManager.h"
#include "../../Assets/AssetPathPolicy.h"
#include "../../Assets/AssetTypes.h"
#include "../../Assets/MeshSettings.h"
#include "../../Assets/ModelImporter.h"
#include "../../Gfx/GpuMeshLibrary.h"
#include "../../Core/EditorContext.h"
#include "../../Scene/Scene.h"
#include "../../Scene/Components.h"

#include <QComboBox>
#include <QSignalBlocker>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QHeaderView>
#include <QLocale>
#include <QMessageBox>
#include <QMimeData>
#include <QStyle>
#include <QWidget>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <unordered_set>

namespace Hephaestus {
namespace QtEditor {

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

/**
 * Ensure the appliedMaterialPaths vector has at least `count` entries.
 * Newly-added entries are empty strings ("No Material").
 */
static bool PathMissing(const std::string& portable)
{
    if (portable.empty()) return false;
    if (portable.rfind("builtin://", 0) == 0) return false;

    auto& assets = AssetManager::GetInstance();
    if (assets.GetAssetInfo(portable)) return false;
    if (portable.rfind("assets/", 0) == 0 && assets.GetAssetInfo(portable.substr(7))) {
        return false;
    }

    // Portable keys such as ".engine/meshes/Camera.glb" are project-relative.
    // AssetManager::ToAbsolutePath() joins against the assets/ root, which
    // produces a false missing warning for engine meshes that do load.
    const std::filesystem::path projectRoot(assets.GetProjectRoot());
    if (!projectRoot.empty()) {
        const auto resolved = AssetPathPolicy::ResolvePortableKey(projectRoot, portable);
        if (!resolved.empty() && std::filesystem::exists(resolved)) {
            return false;
        }
    }

    const auto assetResolved = std::filesystem::path(assets.ToAbsolutePath(
        portable.rfind("assets/", 0) == 0 ? portable.substr(7) : portable));
    return assetResolved.empty() || !std::filesystem::exists(assetResolved);
}

static QString ToPortableAsset(const QString& raw)
{
    auto& assets = AssetManager::GetInstance();
    std::string portable = AssetPathPolicy::ToPortableKey(assets.GetProjectRoot(), raw.toStdString());
    if (portable.empty()) portable = raw.toStdString();
    return QString::fromStdString(portable);
}

static void EnsureMaterialSlots(MeshRendererComponent& mr)
{
    int need = std::max(mr.submeshCount, 1);
    while (static_cast<int>(mr.appliedMaterialPaths.size()) < need) {
        mr.appliedMaterialPaths.push_back("");
    }
    while (static_cast<int>(mr.materialIndices.size()) < need) {
        mr.materialIndices.push_back(-1);
    }
}

// ---------------------------------------------------------------------------
// Construction
// ---------------------------------------------------------------------------

MeshRendererInspector::MeshRendererInspector(EditorContext* ctx,
                                             entt::entity entity,
                                             QWidget* parent)
    : ComponentInspector(tr("Mesh Renderer"), ctx, entity, parent)
{
    buildUI();
    connectSignals();
    Refresh();
}

// ---------------------------------------------------------------------------
// Build UI
// ---------------------------------------------------------------------------

void MeshRendererInspector::buildUI()
{
    auto* mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(6, 10, 6, 6);
    mainLayout->setSpacing(4);

    auto* form = new QFormLayout();
    form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);

    // Visible + optional hidden-outline pick
    auto* visCol = new QWidget();
    auto* visLayout = new QVBoxLayout(visCol);
    visLayout->setContentsMargins(0, 0, 0, 0);
    visLayout->setSpacing(4);

    m_visibleCheck = new QCheckBox(tr("Visible"));
    visLayout->addWidget(m_visibleCheck);

    m_showHiddenOutlineCheck = new QCheckBox(tr("Show Hidden Outline"));
    m_showHiddenOutlineCheck->setToolTip(tr(
        "When Visible is off, draw this object's outline in the editor viewport and allow clicking it. "
        "If unchecked, the object stays fully hidden and cannot be picked."));
    m_showHiddenOutlineCheck->setVisible(false);
    visLayout->addWidget(m_showHiddenOutlineCheck);
    form->addRow(QString(), visCol);

    // Hide In Game
    m_hideInGameCheck = new QCheckBox(tr("Hide In Game"));
    form->addRow(QString(), m_hideInGameCheck);

    m_viewModelCheck = new QCheckBox(tr("First-Person View Model"));
    m_viewModelCheck->setToolTip(tr(
        "In play, draws this mesh attached to the active camera (X forward, Y up, Z right) "
        "so it never clips into walls. It casts no shadows."));
    form->addRow(QString(), m_viewModelCheck);

    m_drawOverWorldCheck = new QCheckBox(tr("Draw Over World"));
    m_drawOverWorldCheck->setToolTip(tr(
        "In play, draws this mesh in front of walls and floors like a view model, but where it is in the world "
        "and at the camera's field of view, such as the player's own legs."));
    form->addRow(QString(), m_drawOverWorldCheck);

    m_castShadowsCheck = new QCheckBox(tr("Cast Shadows"));
    m_castShadowsCheck->setToolTip(tr("Off keeps this mesh out of shadow maps, such as a first-person body."));
    form->addRow(QString(), m_castShadowsCheck);

    // Backface Culling
    m_backfaceCullCheck = new QCheckBox(tr("Backface Culling"));
    form->addRow(QString(), m_backfaceCullCheck);

    // Mesh asset path (read-only)
    m_meshPathEdit = new AssetReferenceEditor(QString(), AssetType::StaticMesh);
    m_meshPathEdit->setAllowEmpty(true);
    form->addRow(tr("Mesh:"), m_meshPathEdit);

    mainLayout->addLayout(form);

    // ── Material Slots Table ────────────────────────────────────────────
    auto* matLabel = new QLabel(tr("Materials"));
    matLabel->setStyleSheet("font-weight: bold; margin-top: 6px;");
    mainLayout->addWidget(matLabel);

    m_materialTable = new QTableWidget(0, 3); // columns: Slot, Material, Actions
    m_materialTable->setHorizontalHeaderLabels({ tr("Slot"), tr("Material"), tr("") });
    m_materialTable->horizontalHeader()->setStretchLastSection(false);
    m_materialTable->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
    m_materialTable->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
    m_materialTable->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    m_materialTable->verticalHeader()->setVisible(false);
    m_materialTable->setSelectionMode(QAbstractItemView::NoSelection);
    m_materialTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_materialTable->setMaximumHeight(180);
    m_materialTable->setAcceptDrops(true);
    m_materialTable->viewport()->setAcceptDrops(true);
    m_materialTable->setMouseTracking(true);
    m_materialTable->viewport()->installEventFilter(this);
    m_materialTable->setStyleSheet("QTableWidget::item:hover { background: rgba(120, 170, 255, 45); }");
    mainLayout->addWidget(m_materialTable);

    // ── Optimise: the model's automatic levels ─────────────────────────
    m_optimiseBox = new QWidget();
    auto* optimiseLayout = new QVBoxLayout(m_optimiseBox);
    optimiseLayout->setContentsMargins(0, 0, 0, 0);
    auto* optimiseLabel = new QLabel(tr("Optimise"));
    optimiseLabel->setStyleSheet("font-weight: bold; margin-top: 6px;");
    optimiseLabel->setToolTip(tr("Settings of the model file, so they apply wherever it is used. Saved beside it (.hpmesh)."));
    optimiseLayout->addWidget(optimiseLabel);
    auto* optimiseForm = new QFormLayout();
    optimiseForm->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);
    m_lodEnabled = new QCheckBox(tr("Simpler versions far away"));
    m_lodEnabled->setToolTip(tr("Draws versions with fewer triangles where the difference is too small to see. "
                                "They are made once and kept; builds include them, so players never wait for them."));
    optimiseForm->addRow(QString(), m_lodEnabled);
    m_lodReduction = new QComboBox();
    m_lodReduction->addItem(tr("70% of the triangles"), 0.7);
    m_lodReduction->addItem(tr("50% of the triangles"), 0.5);
    m_lodReduction->addItem(tr("35% of the triangles"), 0.35);
    m_lodReduction->addItem(tr("25% of the triangles"), 0.25);
    m_lodReduction->setToolTip(tr("What each simpler version keeps of the one before it."));
    optimiseForm->addRow(tr("Each version keeps:"), m_lodReduction);
    m_lodLevels = new QSpinBox();
    m_lodLevels->setRange(1, 8);
    m_lodLevels->setToolTip(tr("At most this many simpler versions."));
    optimiseForm->addRow(tr("Versions:"), m_lodLevels);
    m_lodTolerance = new QComboBox();
    m_lodTolerance->addItem(tr("Strict (keeps the silhouette)"), 0.01);
    m_lodTolerance->addItem(tr("Normal"), 0.05);
    m_lodTolerance->addItem(tr("Loose (fewest triangles)"), 0.1);
    m_lodTolerance->setToolTip(tr("How far a simpler version may move from the original surface, as a share of the "
                                  "model's size. Versions stop where they would move further."));
    optimiseForm->addRow(tr("Shape:"), m_lodTolerance);
    m_lodDetail = new QComboBox();
    m_lodDetail->addItem(tr("Automatic"), static_cast<int>(MeshLodSettings::SurfaceDetail::Automatic));
    m_lodDetail->addItem(tr("Always"), static_cast<int>(MeshLodSettings::SurfaceDetail::On));
    m_lodDetail->addItem(tr("Never"), static_cast<int>(MeshLodSettings::SurfaceDetail::Off));
    m_lodDetail->setToolTip(tr("Bakes the original's shading (normals and ambient occlusion) into maps the simpler "
                               "versions draw with, so they can drop more triangles and still look like the original. "
                               "Automatic measures the model and bakes only where it pays off. Made once and kept; "
                               "builds include them. Your materials are not changed."));
    optimiseForm->addRow(tr("Surface detail:"), m_lodDetail);
    m_lodDetailSize = new QComboBox();
    m_lodDetailSize->addItem(tr("Automatic"), 0);
    m_lodDetailSize->addItem(tr("512 x 512"), 512);
    m_lodDetailSize->addItem(tr("1024 x 1024"), 1024);
    m_lodDetailSize->addItem(tr("2048 x 2048"), 2048);
    m_lodDetailSize->setToolTip(tr("Size of the detail maps: larger keeps finer detail and uses more memory."));
    optimiseForm->addRow(tr("Detail maps:"), m_lodDetailSize);
    m_lodProtectBox = new QWidget();
    auto* protectLayout = new QVBoxLayout(m_lodProtectBox);
    protectLayout->setContentsMargins(0, 0, 0, 0);
    protectLayout->setSpacing(2);
    m_lodProtectBox->setToolTip(tr("Parts with these materials keep every triangle in every simpler version, such as a "
                                   "face, a logo or a cockpit; the rest simplifies around them."));
    optimiseForm->addRow(tr("Keep full detail:"), m_lodProtectBox);
    m_lodPreview = new QComboBox();
    m_lodPreview->setToolTip(tr("Show one version everywhere in the viewport to compare it with the original "
                                "(not saved). Wireframe shading shows the triangles."));
    optimiseForm->addRow(tr("Show:"), m_lodPreview);
    optimiseLayout->addLayout(optimiseForm);
    m_lodSummary = new QLabel();
    m_lodSummary->setWordWrap(true);
    optimiseLayout->addWidget(m_lodSummary);
    mainLayout->addWidget(m_optimiseBox);

    // ── Buttons ─────────────────────────────────────────────────────────
    auto* btnRow = new QHBoxLayout();
    m_addColliderBtn = new QPushButton(tr("Add Mesh Collider"));
    m_removeBtn = new QPushButton(tr("Remove Mesh Component"));
    m_removeBtn->setStyleSheet("color: #cc3333;");
    btnRow->addWidget(m_addColliderBtn);
    btnRow->addStretch();
    btnRow->addWidget(m_removeBtn);
    mainLayout->addLayout(btnRow);
}

// ---------------------------------------------------------------------------
// Connect signals
// ---------------------------------------------------------------------------

void MeshRendererInspector::connectSignals()
{
    connect(m_visibleCheck, &QCheckBox::toggled, this, [this](bool checked) {
        if (m_showHiddenOutlineCheck) {
            m_showHiddenOutlineCheck->setVisible(!checked);
        }
        applyToComponent();
        EndEdit();
    });
    connect(m_showHiddenOutlineCheck, &QCheckBox::toggled, this, [this](bool) {
        applyToComponent();
        EndEdit();
    });
    connect(m_hideInGameCheck, &QCheckBox::toggled, this, [this](bool) {
        applyToComponent();
        EndEdit();
    });
    connect(m_viewModelCheck, &QCheckBox::toggled, this, [this](bool) {
        applyToComponent();
        EndEdit();
    });
    connect(m_drawOverWorldCheck, &QCheckBox::toggled, this, [this](bool) {
        applyToComponent();
        EndEdit();
    });
    connect(m_castShadowsCheck, &QCheckBox::toggled, this, [this](bool) {
        applyToComponent();
        EndEdit();
    });
    connect(m_backfaceCullCheck, &QCheckBox::toggled, this, [this](bool) {
        applyToComponent();
        EndEdit();
    });
    connect(m_meshPathEdit, &AssetReferenceEditor::pathEdited, this, [this](const QString& path) {
        if (m_updating) return;
        BeginEdit("Assign mesh");
        ForEachTarget<MeshRendererComponent>([&](MeshRendererComponent& mr, entt::entity) {
            mr.meshAssetPath = path.toStdString();
        });
        EndEdit();
    });

    connect(m_lodEnabled, &QCheckBox::toggled, this, [this](bool) { applyOptimise(); });
    connect(m_lodReduction, &QComboBox::currentIndexChanged, this, [this](int) { applyOptimise(); });
    connect(m_lodLevels, &QSpinBox::editingFinished, this, [this]() { applyOptimise(); });
    connect(m_lodTolerance, &QComboBox::currentIndexChanged, this, [this](int) { applyOptimise(); });
    connect(m_lodDetail, &QComboBox::currentIndexChanged, this, [this](int) { applyOptimise(); });
    connect(m_lodDetailSize, &QComboBox::currentIndexChanged, this, [this](int) { applyOptimise(); });
    connect(m_lodPreview, &QComboBox::currentIndexChanged, this, [this](int index) {
        if (m_updating || !m_meshes) return;
        VisitTargets<MeshRendererComponent>([&](const MeshRendererComponent& mr, entt::entity) {
            if (MeshGPU* mesh = m_meshes->GetMesh(mr.meshHandle)) mesh->previewLod = index - 1; // 0 = Automatic
        });
        refreshOptimise();
    });

    // Add Mesh Collider
    connect(m_addColliderBtn, &QPushButton::clicked, this, [this]() {
        if (!m_ctx || !m_ctx->HasActiveScene()) return;
        auto& reg = m_ctx->GetActiveScene()->GetRegistry();
        if (!reg.valid(m_entity)) return;

        EditorUndoManager::PushSnapshot(m_ctx, "Add Mesh Collider");
        for (entt::entity entity : m_targets) {
            if (reg.valid(entity) && !reg.all_of<MeshColliderComponent>(entity)) {
                reg.emplace<MeshColliderComponent>(entity);
            }
        }
        m_ctx->MarkDirty();
        // The parent Details panel will re-create inspectors on next refresh
        emit componentRemoved(m_entity, "MeshColliderAdded"); // signal to rebuild
    });

    // Remove Mesh Component
    connect(m_removeBtn, &QPushButton::clicked, this, [this]() {
        if (!m_ctx || !m_ctx->HasActiveScene()) return;
        auto& reg = m_ctx->GetActiveScene()->GetRegistry();
        if (!reg.valid(m_entity)) return;

        EditorUndoManager::PushSnapshot(m_ctx, "Remove MeshRenderer");
        ForEachTarget<MeshRendererComponent>([&](MeshRendererComponent&, entt::entity entity) {
            if (reg.all_of<MeshRendererComponent>(entity)) {
                reg.remove<MeshRendererComponent>(entity);
            }
            if (reg.all_of<MaterialComponent>(entity)) {
                reg.remove<MaterialComponent>(entity);
            }
        });
        emit componentRemoved(m_entity, "MeshRenderer");
    });
}

bool MeshRendererInspector::eventFilter(QObject* watched, QEvent* event)
{
    if (watched != m_materialTable->viewport()) {
        return ComponentInspector::eventFilter(watched, event);
    }

    auto extractDrop = [](const QMimeData* mime, InspectorAssetDrop& out) {
        return ExtractInspectorAssetDrop(mime, out);
    };

    if (event->type() == QEvent::DragEnter || event->type() == QEvent::DragMove) {
        auto* dragEvent = static_cast<QDragMoveEvent*>(event);
        InspectorAssetDrop drop;
        if (extractDrop(dragEvent->mimeData(), drop) &&
            AssetTypeCompatible(AssetType::Material, drop.type)) {
            dragEvent->acceptProposedAction();
            return true;
        }
    }

    if (event->type() == QEvent::Drop) {
        auto* dropEvent = static_cast<QDropEvent*>(event);
        InspectorAssetDrop drop;
        if (!extractDrop(dropEvent->mimeData(), drop) ||
            !AssetTypeCompatible(AssetType::Material, drop.type)) {
            return false;
        }

        const int row = m_materialTable->rowAt(dropEvent->position().toPoint().y());
        if (row < 0) {
            return false;
        }

        setMaterialForSlot(row, drop.portablePath);
        rebuildMaterialSlots();
        dropEvent->acceptProposedAction();
        return true;
    }

    return ComponentInspector::eventFilter(watched, event);
}

// ---------------------------------------------------------------------------
// Refresh (component → UI)
// ---------------------------------------------------------------------------

void MeshRendererInspector::Refresh()
{
    EndEdit();
    MixedBool visible, outline, hideInGame, viewModel, drawOverWorld, castShadows, cull;
    MixedString meshPath;
    VisitTargets<MeshRendererComponent>([&](const MeshRendererComponent& mr, entt::entity) {
        AccumulateBool(visible, mr.visible);
        AccumulateBool(outline, mr.showHiddenOutline);
        AccumulateBool(hideInGame, mr.hideInGame);
        AccumulateBool(viewModel, mr.viewModel);
        AccumulateBool(drawOverWorld, mr.drawOverWorld);
        AccumulateBool(castShadows, mr.castShadows);
        AccumulateBool(cull, mr.backfaceCulling);
        AccumulateString(meshPath, mr.meshAssetPath);
    });
    if (!visible.present) return;

    m_updating = true;
    blockAllSignals(true);
    SetCheckFromMixed(m_visibleCheck, visible);
    SetCheckFromMixed(m_showHiddenOutlineCheck, outline);
    m_showHiddenOutlineCheck->setVisible(!visible.mixed && !visible.value);
    SetCheckFromMixed(m_hideInGameCheck, hideInGame);
    SetCheckFromMixed(m_viewModelCheck, viewModel);
    SetCheckFromMixed(m_drawOverWorldCheck, drawOverWorld);
    SetCheckFromMixed(m_castShadowsCheck, castShadows);
    SetCheckFromMixed(m_backfaceCullCheck, cull);
    if (meshPath.mixed) {
        m_meshPathEdit->setPath(QString(), true, false);
    } else {
        m_meshPathEdit->setPath(QString::fromStdString(meshPath.value), false,
                                PathMissing(meshPath.value));
    }
    bool allHaveCollider = true;
    VisitTargets<MeshRendererComponent>([&](const MeshRendererComponent&, entt::entity entity) {
        if (!m_ctx->GetActiveScene()->GetRegistry().all_of<MeshColliderComponent>(entity)) {
            allHaveCollider = false;
        }
    });
    m_addColliderBtn->setVisible(!allHaveCollider);
    blockAllSignals(false);
    m_updating = false;
    rebuildMaterialSlots();
    refreshOptimise();
}

void MeshRendererInspector::SetMeshLibrary(GpuMeshLibrary* meshes)
{
    m_meshes = meshes;
    refreshOptimise();
}

std::filesystem::path MeshRendererInspector::optimiseModel()
{
    std::string portable;
    VisitTargets<MeshRendererComponent>(
        [&](const MeshRendererComponent& mr, entt::entity) {
            if (portable.empty()) portable = mr.meshAssetPath;
        });
    if (portable.empty() || portable.rfind("builtin://", 0) == 0) return {};
    const std::filesystem::path projectRoot(AssetManager::GetInstance().GetProjectRoot());
    std::filesystem::path model = projectRoot.empty() ? std::filesystem::path(portable)
                                                       : AssetPathPolicy::ResolvePortableKey(projectRoot, portable);
    std::error_code ec;
    return !model.empty() && std::filesystem::is_regular_file(model, ec) ? model : std::filesystem::path();
}

void MeshRendererInspector::refreshOptimise()
{
    if (!m_optimiseBox) return;
    const MeshGPU* mesh = nullptr;
    if (m_meshes) {
        VisitTargets<MeshRendererComponent>([&](const MeshRendererComponent& mr, entt::entity) {
            if (!mesh) mesh = m_meshes->GetMesh(mr.meshHandle);
        });
    }
    const std::filesystem::path model = optimiseModel();
    // Characters' levels have no settings of their own; builtins have no file to keep settings in.
    const bool shown = mesh && !mesh->skinned && !model.empty();
    m_optimiseBox->setVisible(shown);
    if (!shown) return;

    const bool wasUpdating = m_updating;
    m_updating = true;
    for (QWidget* w : std::initializer_list<QWidget*>{m_lodEnabled, m_lodReduction, m_lodLevels, m_lodTolerance, m_lodPreview,
                                                      m_lodDetail, m_lodDetailSize}) {
        w->blockSignals(true);
    }
    if (m_optimiseLoaded != model) {
        m_optimiseLoaded = model;
        const MeshLodSettings settings = MeshSettings::LoadLodSettings(model);
        m_lodEnabled->setChecked(settings.enabled);
        const auto nearest = [](QComboBox* box, float value) {
            int best = 0;
            for (int i = 1; i < box->count(); ++i) {
                if (std::fabs(box->itemData(i).toFloat() - value) < std::fabs(box->itemData(best).toFloat() - value)) best = i;
            }
            box->setCurrentIndex(best);
        };
        nearest(m_lodReduction, settings.reduction);
        nearest(m_lodTolerance, settings.maxRelativeError);
        m_lodLevels->setValue(static_cast<int>(settings.maxLevels));
        m_lodDetail->setCurrentIndex(m_lodDetail->findData(static_cast<int>(settings.detail)));
        nearest(m_lodDetailSize, static_cast<float>(settings.detailResolution));
    }
    const bool on = m_lodEnabled->isChecked();
    m_lodReduction->setEnabled(on);
    m_lodLevels->setEnabled(on);
    m_lodTolerance->setEnabled(on);
    m_lodDetail->setEnabled(on);
    m_lodDetailSize->setEnabled(on && m_lodDetail->currentIndex() != 2);

    // One box per material slot, named after its material where the slot has one.
    const size_t slotCount = std::max<size_t>(1, mesh->submeshes.size()); // not 'slots': a Qt keyword
    if (m_lodProtect.size() != slotCount) {
        for (QCheckBox* box : m_lodProtect) delete box;
        m_lodProtect.clear();
        for (size_t i = 0; i < slotCount; ++i) {
            const int slot = mesh->submeshes.empty() ? 0 : mesh->submeshes[i].materialSlot;
            auto* box = new QCheckBox(tr("Slot %1").arg(slot), m_lodProtectBox);
            box->setProperty("slot", slot);
            m_lodProtectBox->layout()->addWidget(box);
            connect(box, &QCheckBox::toggled, this, [this](bool) { applyOptimise(); });
            m_lodProtect.push_back(box);
        }
    }
    {
        const MeshLodSettings saved = MeshSettings::LoadLodSettings(model);
        for (QCheckBox* box : m_lodProtect) {
            QSignalBlocker block(box);
            const int slot = box->property("slot").toInt();
            box->setChecked(std::find(saved.protectedSlots.begin(), saved.protectedSlots.end(), slot) != saved.protectedSlots.end());
            box->setEnabled(on);
        }
    }
    m_lodPreview->clear();
    m_lodPreview->addItem(tr("By distance (as in the game)"));
    m_lodPreview->addItem(tr("Original"));
    for (size_t i = 0; i < mesh->lods.size(); ++i) m_lodPreview->addItem(tr("Simpler version %1").arg(i + 1));
    m_lodPreview->setCurrentIndex(std::clamp(mesh->previewLod + 1, 0, m_lodPreview->count() - 1));
    m_lodPreview->setEnabled(!mesh->lods.empty());

    const auto count = [](uint32_t indices) { return QLocale().toString(indices / 3); };
    const float size = std::max({mesh->bounds.max.x - mesh->bounds.min.x, mesh->bounds.max.y - mesh->bounds.min.y,
                                 mesh->bounds.max.z - mesh->bounds.min.z, 1e-6f});
    // Memory: what the original's geometry, the extra indices of its versions and its maps take on the GPU.
    const qint64 geometryBytes = static_cast<qint64>(mesh->vertexCount) * sizeof(Vertex) + static_cast<qint64>(mesh->indexCount) * 4;
    qint64 levelBytes = 0;
    for (const MeshLodLevel& lod : mesh->lods) levelBytes += static_cast<qint64>(lod.indexCount) * 4;
    QString summary = tr("Original: %1 triangles, %2 (versions add %3)")
                          .arg(count(mesh->indexCount))
                          .arg(QLocale().formattedDataSize(geometryBytes))
                          .arg(QLocale().formattedDataSize(levelBytes));
    if (!on) {
        summary += tr(". Simpler versions are off.");
    } else if (!m_meshes->MakesLevels()) {
        summary += tr(". The project draws every model in full: Mesh Detail Error is 0 in Project Settings > Graphics. "
                      "Raise it and restart the editor to draw simpler versions.");
    } else if (mesh->indexCount / 3 < MeshLodSettings{}.minTriangles) {
        summary += tr(". Under %1 triangles, so it needs no simpler versions.").arg(MeshLodSettings{}.minTriangles);
    } else if (mesh->lods.empty()) {
        summary += tr(". No simpler version stays within the shape limit; try a looser one.");
    } else {
        for (size_t i = 0; i < mesh->lods.size(); ++i) {
            const MeshLodLevel& lod = mesh->lods[i];
            summary += tr("\nVersion %1: %2 triangles (%3%), moves up to %4% of its size")
                           .arg(i + 1)
                           .arg(count(lod.indexCount))
                           .arg(100.0 * lod.indexCount / std::max(1u, mesh->indexCount), 0, 'f', 0)
                           .arg(100.0 * lod.error / size, 0, 'f', 2);
        }
        if (!mesh->detailNormals.empty()) {
            summary += tr("\nSurface detail: %1 x %1 maps (%2), as %3.")
                           .arg(mesh->detailResolution)
                           .arg(QLocale().formattedDataSize(static_cast<qint64>(mesh->detailMapBytes)))
                           .arg(QString::fromStdString(mesh->detailReason));
        } else if (!mesh->detailReason.empty()) {
            summary += tr("\nNo surface detail: %1.").arg(QString::fromStdString(mesh->detailReason));
        }
        if (mesh->detailShadingShare > 0.0f) {
            summary += tr(" Shading error is %1x the shape error.").arg(mesh->detailShadingShare, 0, 'f', 1);
        }
        summary += mesh->lodsFromCache ? tr("\nKept from the project's cache.") : tr("\nMade now and kept in the project's cache.");
    }
    if (m_meshes) {
        bool preparing = false;
        VisitTargets<MeshRendererComponent>([&](const MeshRendererComponent& mr, entt::entity) {
            preparing = preparing || m_meshes->IsPreparing(mr.meshHandle);
        });
        if (preparing) summary += tr("\nPreparing in the background; the viewport shows the original until it is ready.");
    }
    m_lodSummary->setText(summary);
    for (QWidget* w : std::initializer_list<QWidget*>{m_lodEnabled, m_lodReduction, m_lodLevels, m_lodTolerance, m_lodPreview,
                                                      m_lodDetail, m_lodDetailSize}) {
        w->blockSignals(false);
    }
    m_updating = wasUpdating;
}

void MeshRendererInspector::applyOptimise()
{
    if (m_updating || !m_meshes) return;
    const std::filesystem::path model = optimiseModel();
    if (model.empty()) return;
    MeshLodSettings settings = MeshSettings::LoadLodSettings(model);
    settings.enabled = m_lodEnabled->isChecked();
    settings.reduction = m_lodReduction->currentData().toFloat();
    settings.maxLevels = static_cast<uint32_t>(m_lodLevels->value());
    settings.maxRelativeError = m_lodTolerance->currentData().toFloat();
    settings.detail = static_cast<MeshLodSettings::SurfaceDetail>(m_lodDetail->currentData().toInt());
    settings.protectedSlots.clear();
    for (QCheckBox* box : m_lodProtect) {
        if (box->isChecked()) settings.protectedSlots.push_back(box->property("slot").toInt());
    }
    std::sort(settings.protectedSlots.begin(), settings.protectedSlots.end());
    settings.detailResolution = m_lodDetailSize->currentData().toUInt();
    if (settings == MeshSettings::LoadLodSettings(model)) return;
    std::string error;
    if (!MeshSettings::SaveLodSettings(model, settings, error)) {
        QMessageBox::warning(this, tr("Optimise"), QString::fromStdString(error));
        return;
    }
    // Every mesh slot made from this model gets its levels again (from the cache when these settings were used before).
    MeshData data;
    if (!ModelImporter::LoadModel(model, data, error)) {
        QMessageBox::warning(this, tr("Optimise"), QString::fromStdString(error));
        return;
    }
    std::vector<size_t> handles;
    VisitTargets<MeshRendererComponent>([&](const MeshRendererComponent& mr, entt::entity) {
        if (std::find(handles.begin(), handles.end(), mr.meshHandle) == handles.end()) handles.push_back(mr.meshHandle);
    });
    for (size_t handle : handles) m_meshes->ReplaceStaticMesh(handle, data);
    refreshOptimise();
}

// ---------------------------------------------------------------------------
// Material slots table
// ---------------------------------------------------------------------------

void MeshRendererInspector::rebuildMaterialSlots()
{
    if (!m_ctx || !m_ctx->HasActiveScene()) return;

    auto& reg = m_ctx->GetActiveScene()->GetRegistry();
    if (!reg.valid(m_entity) || !reg.all_of<MeshRendererComponent>(m_entity)) return;

    const auto& mr = reg.get<MeshRendererComponent>(m_entity);
    std::vector<QString> materialOptions = collectProjectMaterialPaths();

    int slotCount = std::max(mr.submeshCount, 1);
    m_materialTable->setRowCount(slotCount);

    for (int i = 0; i < slotCount; ++i) {
        QString selectedPath;
        if (i < static_cast<int>(mr.appliedMaterialPaths.size()) &&
            !mr.appliedMaterialPaths[i].empty()) {
            selectedPath = normalizeMaterialPathForSelection(mr.appliedMaterialPaths[i]);
        }

        // Column 0 — Slot index/name
        auto* slotItem = new QTableWidgetItem(selectedPath.isEmpty()
            ? QString("Slot %1\n%2").arg(i).arg(tr("Fallback material"))
            : QString("Slot %1").arg(i));
        slotItem->setFlags(Qt::ItemIsEnabled);
        slotItem->setToolTip(tr("Material slot %1. Drop a material asset here to assign it.").arg(i));
        m_materialTable->setItem(i, 0, slotItem);

        // Column 1 — Project material dropdown
        auto* materialCombo = new QComboBox();
        materialCombo->addItem(tr("(No Material)"), QString());
        for (const auto& materialPath : materialOptions) {
            materialCombo->addItem(materialPath, materialPath);
        }

        int selectedIndex = materialCombo->findData(selectedPath);
        materialCombo->setCurrentIndex(selectedIndex >= 0 ? selectedIndex : 0);
        materialCombo->setToolTip(selectedPath.isEmpty() ? tr("Using renderer fallback material.") : selectedPath);
        connect(materialCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this, i, materialCombo](int) {
                    setMaterialForSlot(i, materialCombo->currentData().toString());
                });
        m_materialTable->setCellWidget(i, 1, materialCombo);

        // Column 2 — Clear button
        auto* btnWidget = new QWidget();
        auto* btnLayout = new QHBoxLayout(btnWidget);
        btnLayout->setContentsMargins(2, 0, 2, 0);
        btnLayout->setSpacing(2);

        auto* openBtn = new QPushButton(tr("Open"));
        openBtn->setFixedHeight(22);
        openBtn->setEnabled(!selectedPath.isEmpty());
        openBtn->setToolTip(tr("Open the assigned material in the material editor."));
        connect(openBtn, &QPushButton::clicked, this, [this, selectedPath]() {
            if (selectedPath.isEmpty()) return;
            const std::string absolute = AssetManager::GetInstance().ToAbsolutePath(selectedPath.toStdString());
            OpenMaterialGraphEditorDialog(window(), QString::fromStdString(absolute));
        });

        auto* assignBtn = new QPushButton(tr("Assign"));
        assignBtn->setFixedHeight(22);
        assignBtn->setToolTip(tr("Choose a material file for this slot."));
        connect(assignBtn, &QPushButton::clicked, this, [this, i]() {
            auto chosen = AssetPickerDialog::Choose(AssetType::Material, this, QString());
            if (!chosen.has_value()) return;
            setMaterialForSlot(i, chosen.value());
            rebuildMaterialSlots();
        });

        auto* clearBtn = new QPushButton(tr("Clear"));
        clearBtn->setFixedHeight(22);
        clearBtn->setToolTip(tr("Clear this material slot and use the fallback material."));
        connect(clearBtn, &QPushButton::clicked, this, [this, i]() { clearMaterial(i); });

        btnLayout->addWidget(openBtn);
        btnLayout->addWidget(assignBtn);
        btnLayout->addWidget(clearBtn);
        m_materialTable->setCellWidget(i, 2, btnWidget);
    }
}

std::vector<QString> MeshRendererInspector::collectProjectMaterialPaths() const
{
    auto& assetManager = AssetManager::GetInstance();
    if (assetManager.HasValidAssetRoot()) {
        assetManager.Refresh();
    }

    auto materials = assetManager.GetAssetsByType(AssetType::Material);

    std::vector<QString> paths;
    std::unordered_set<std::string> dedupe;

    auto addUniquePath = [&paths, &dedupe](const QString& rawPath) {
        if (rawPath.isEmpty()) return;

        QString normalized = rawPath;
        normalized.replace('\\', '/');

        const std::string key = normalized.toLower().toStdString();
        if (dedupe.insert(key).second) {
            paths.push_back(normalized);
        }
    };

    for (const auto& material : materials) {
        if (!material.relativePath.empty()) {
            addUniquePath(QString::fromStdString(material.relativePath));
        }
    }

    namespace fs = std::filesystem;
    const fs::path projectRoot = fs::path(assetManager.GetProjectRoot());
    const fs::path assetRoot = fs::path(assetManager.GetAssetRoot());

    if (!projectRoot.empty() && fs::exists(projectRoot)) {
        std::error_code ec;
        fs::recursive_directory_iterator it(projectRoot, fs::directory_options::skip_permission_denied, ec);
        fs::recursive_directory_iterator end;

        for (; it != end; it.increment(ec)) {
            if (ec) {
                ec.clear();
                continue;
            }

            if (!it->is_regular_file(ec)) {
                ec.clear();
                continue;
            }

            std::string ext = it->path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(),
                           [](unsigned char c) { return static_cast<char>(std::tolower(c)); });

            const bool isMaterialFile =
                ext == ".hematerial" ||
                ext == ".hpmat" ||
                ext == ".material" ||
                ext == ".mat";

            if (!isMaterialFile) {
                continue;
            }

            const fs::path filePath = it->path().lexically_normal();
            const QString filePathString = QString::fromStdString(filePath.generic_string());

            if (!assetRoot.empty()) {
                const QString assetRootString =
                    QString::fromStdString(assetRoot.lexically_normal().generic_string());

                if (filePathString.compare(assetRootString, Qt::CaseInsensitive) == 0) {
                    continue;
                }

                if (filePathString.startsWith(assetRootString + "/", Qt::CaseInsensitive)) {
                    addUniquePath(filePathString.mid(assetRootString.size() + 1));
                    continue;
                }
            }

            addUniquePath(filePathString);
        }
    }

    std::sort(paths.begin(), paths.end(),
              [](const QString& a, const QString& b) {
                  return a.compare(b, Qt::CaseInsensitive) < 0;
              });

    paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
    return paths;
}

QString MeshRendererInspector::normalizeMaterialPathForSelection(const std::string& path) const
{
    QString normalized = QString::fromStdString(path);
    normalized.replace('\\', '/');

    const QString assetRoot = QString::fromStdString(AssetManager::GetInstance().GetAssetRoot()).replace('\\', '/');
    if (!assetRoot.isEmpty() && normalized.startsWith(assetRoot + '/')) {
        normalized = normalized.mid(assetRoot.size() + 1);
    }

    if (normalized.startsWith("assets/", Qt::CaseInsensitive)) {
        normalized = normalized.mid(7);
    }

    return normalized;
}

void MeshRendererInspector::setMaterialForSlot(int slot, const QString& materialPath)
{
    if (!m_ctx || !m_ctx->HasActiveScene()) return;
    const QString portable = ToPortableAsset(materialPath);
    const std::string newPath = portable.toStdString();
    BeginEdit("Assign material slot");
    ForEachTarget<MeshRendererComponent>([&](MeshRendererComponent& mr, entt::entity) {
        EnsureMaterialSlots(mr);
        if (slot >= static_cast<int>(mr.appliedMaterialPaths.size())) return;
        mr.appliedMaterialPaths[slot] = newPath;
        if (newPath.empty() && slot < static_cast<int>(mr.materialIndices.size())) {
            mr.materialIndices[slot] = -1;
        }
    });
    EndEdit();
}

void MeshRendererInspector::clearMaterial(int slot)
{
    if (!m_ctx || !m_ctx->HasActiveScene()) return;
    BeginEdit("Clear material slot");
    ForEachTarget<MeshRendererComponent>([&](MeshRendererComponent& mr, entt::entity) {
        EnsureMaterialSlots(mr);
        if (slot < static_cast<int>(mr.appliedMaterialPaths.size())) {
            mr.appliedMaterialPaths[slot].clear();
        }
        if (slot < static_cast<int>(mr.materialIndices.size())) {
            mr.materialIndices[slot] = -1;
        }
    });
    EndEdit();
    rebuildMaterialSlots();
}

void MeshRendererInspector::applyToComponent()
{
    if (m_updating || !m_ctx || !m_ctx->HasActiveScene()) return;
    BeginEdit("Edit MeshRenderer");
    bool value = false;
    if (TryReadCheck(m_visibleCheck, value)) {
        ForEachTarget<MeshRendererComponent>([&](MeshRendererComponent& mr, entt::entity) { mr.visible = value; });
    }
    if (TryReadCheck(m_showHiddenOutlineCheck, value)) {
        ForEachTarget<MeshRendererComponent>([&](MeshRendererComponent& mr, entt::entity) { mr.showHiddenOutline = value; });
    }
    if (TryReadCheck(m_hideInGameCheck, value)) {
        ForEachTarget<MeshRendererComponent>([&](MeshRendererComponent& mr, entt::entity) { mr.hideInGame = value; });
    }
    if (TryReadCheck(m_viewModelCheck, value)) {
        ForEachTarget<MeshRendererComponent>([&](MeshRendererComponent& mr, entt::entity) { mr.viewModel = value; });
    }
    if (TryReadCheck(m_drawOverWorldCheck, value)) {
        ForEachTarget<MeshRendererComponent>([&](MeshRendererComponent& mr, entt::entity) { mr.drawOverWorld = value; });
    }
    if (TryReadCheck(m_castShadowsCheck, value)) {
        ForEachTarget<MeshRendererComponent>([&](MeshRendererComponent& mr, entt::entity) { mr.castShadows = value; });
    }
    if (TryReadCheck(m_backfaceCullCheck, value)) {
        ForEachTarget<MeshRendererComponent>([&](MeshRendererComponent& mr, entt::entity) { mr.backfaceCulling = value; });
    }
}

// ---------------------------------------------------------------------------
// Signal blocking
// ---------------------------------------------------------------------------

void MeshRendererInspector::blockAllSignals(bool block)
{
    m_visibleCheck->blockSignals(block);
    m_showHiddenOutlineCheck->blockSignals(block);
    m_hideInGameCheck->blockSignals(block);
    m_viewModelCheck->blockSignals(block);
    m_drawOverWorldCheck->blockSignals(block);
    m_castShadowsCheck->blockSignals(block);
    m_backfaceCullCheck->blockSignals(block);
}

} // namespace QtEditor
} // namespace Hephaestus

#endif // HEPHAESTUS_EDITOR_QT_UI
