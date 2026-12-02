#include "NativeAssetInspector.h"

#include "../../Assets/AssetTypes.h"
#include "../../Assets/DerivedDataCache.h"
#include "../../Assets/MeshSettings.h"
#include "../../Assets/NativeAssets.h"
#include "../../Assets/TextureFormat.h"
#include "../../Gfx/HdrImage.h"

#include "stb_image.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QLabel>
#include <QPushButton>
#include <QSpinBox>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <fstream>
#include <iterator>

namespace Hephaestus::QtEditor {
namespace {

namespace fs = std::filesystem;

QString Megabytes(double bytes)
{
    return bytes >= 1024.0 * 1024.0 ? QObject::tr("%1 MB").arg(bytes / (1024.0 * 1024.0), 0, 'f', 1)
                                     : QObject::tr("%1 KB").arg(bytes / 1024.0, 0, 'f', 0);
}

// What the texture becomes for the GPU, in words; Advanced names the format itself.
QString FormatWords(TextureFormat format)
{
    switch (format) {
    case TextureFormat::Bc7Srgb: return QObject::tr("compressed colour");
    case TextureFormat::Bc7Unorm: return QObject::tr("compressed data");
    case TextureFormat::Bc5Unorm: return QObject::tr("compressed normal map");
    case TextureFormat::Bc4Unorm: return QObject::tr("compressed single channel");
    case TextureFormat::Bc6hUfloat: return QObject::tr("compressed HDR");
    case TextureFormat::Rgba16Float: return QObject::tr("uncompressed HDR");
    default: return QObject::tr("uncompressed");
    }
}

} // namespace

bool NativeAssetInspector::IsNativeAsset(const fs::path& path)
{
    return HasNativeExtension(path, NativeAssets::kMeshExtension) || HasNativeExtension(path, NativeAssets::kTextureExtension);
}

NativeAssetInspector::NativeAssetInspector(const fs::path& projectRoot, const fs::path& asset, QWidget* parent)
    : QGroupBox(parent), m_root(projectRoot), m_asset(asset)
{
    const bool mesh = HasNativeExtension(asset, NativeAssets::kMeshExtension);
    setTitle(mesh ? tr("Mesh Asset") : tr("Texture Asset"));
    auto* layout = new QVBoxLayout(this);
    auto* form = new QFormLayout();
    layout->addLayout(form);

    // Where it came from.
    const fs::path source = NativeAssets::SourceOf(asset);
    std::error_code ec;
    const bool sourceExists = !source.empty() && fs::exists(source, ec);
    auto* sourceRow = new QHBoxLayout();
    auto* sourceLabel = new QLabel(source.empty() ? tr("(none)") : QString::fromStdWString(source.filename().wstring()), this);
    sourceLabel->setToolTip(QString::fromStdWString(source.wstring()));
    sourceRow->addWidget(sourceLabel, 1);
    auto* reimport = new QPushButton(tr("Reimport"), this);
    reimport->setEnabled(sourceExists);
    reimport->setToolTip(sourceExists ? tr("Import the source again; settings and materials are kept")
                                      : tr("The source file is missing. The asset keeps working; you only need the source to reimport."));
    connect(reimport, &QPushButton::clicked, this, [this, source]() { emit reimportRequested(QString::fromStdWString(source.wstring())); });
    sourceRow->addWidget(reimport);
    form->addRow(tr("Source"), sourceRow);
    if (!sourceExists && !source.empty()) {
        auto* missing = new QLabel(tr("Source missing. The asset still works."), this);
        missing->setStyleSheet(QStringLiteral("color: palette(mid);"));
        form->addRow(QString(), missing);
    }

    // Advanced settings, folded away.
    auto* advancedToggle = new QToolButton(this);
    advancedToggle->setText(tr("Advanced"));
    advancedToggle->setCheckable(true);
    advancedToggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    advancedToggle->setArrowType(Qt::RightArrow);
    auto* advancedBox = new QWidget(this);
    auto* advanced = new QFormLayout(advancedBox);
    advanced->setContentsMargins(0, 0, 0, 0);
    advancedBox->setVisible(false);
    connect(advancedToggle, &QToolButton::toggled, this, [advancedToggle, advancedBox](bool open) {
        advancedToggle->setArrowType(open ? Qt::DownArrow : Qt::RightArrow);
        advancedBox->setVisible(open);
    });

    if (mesh) {
        buildMesh(form, advanced);
    } else {
        buildTexture(form, advanced);
    }
    layout->addWidget(advancedToggle);
    layout->addWidget(advancedBox);
}

void NativeAssetInspector::buildMesh(QFormLayout* form, QFormLayout* advanced)
{
    MeshData data;
    std::string error;
    std::error_code ec;
    if (NativeAssets::LoadMesh(m_asset, data, error)) {
        form->addRow(tr("Geometry"), new QLabel(tr("%1 triangles, %2 vertices, %3 material slots")
                                                    .arg(data.indices.size() / 3)
                                                    .arg(data.vertices.size())
                                                    .arg(std::max<size_t>(1, data.submeshes.size())),
                                                this));
        form->addRow(tr("Imported data"), new QLabel(Megabytes(static_cast<double>(fs::file_size(NativeAssets::PayloadPath(m_asset), ec))), this));
    } else {
        form->addRow(tr("Geometry"), new QLabel(QString::fromStdString(error), this));
    }
    const std::vector<std::string> materials = MeshSettings::LoadDefaultMaterials(m_asset);
    for (size_t i = 0; i < materials.size(); ++i) {
        form->addRow(i == 0 ? tr("Materials") : QString(),
                     new QLabel(materials[i].empty() ? tr("(none)") : QString::fromStdString(fs::path(materials[i]).filename().string()), this));
    }

    const MeshLodSettings lod = MeshSettings::LoadLodSettings(m_asset);
    auto save = [this](const std::function<void(MeshLodSettings&)>& change) {
        MeshLodSettings settings = MeshSettings::LoadLodSettings(m_asset);
        change(settings);
        std::string saveError;
        if (MeshSettings::SaveLodSettings(m_asset, settings, saveError)) emit settingsChanged(QString::fromStdWString(m_asset.wstring()));
    };
    auto* simpler = new QCheckBox(tr("Make simpler versions for distance"), this);
    simpler->setChecked(lod.enabled);
    connect(simpler, &QCheckBox::toggled, this, [save](bool on) { save([on](MeshLodSettings& s) { s.enabled = on; }); });
    form->addRow(tr("Optimise"), simpler);
    auto* detail = new QComboBox(this);
    detail->addItems({tr("Automatic"), tr("Always"), tr("Never")});
    detail->setCurrentIndex(lod.detail == MeshLodSettings::SurfaceDetail::On ? 1 : lod.detail == MeshLodSettings::SurfaceDetail::Off ? 2 : 0);
    connect(detail, &QComboBox::currentIndexChanged, this, [save](int index) {
        save([index](MeshLodSettings& s) {
            s.detail = index == 1 ? MeshLodSettings::SurfaceDetail::On : index == 2 ? MeshLodSettings::SurfaceDetail::Off
                                                                                       : MeshLodSettings::SurfaceDetail::Automatic;
        });
    });
    form->addRow(tr("Surface detail"), detail);
    auto* levels = new QSpinBox(this);
    levels->setRange(1, 8);
    levels->setValue(static_cast<int>(lod.maxLevels));
    connect(levels, &QSpinBox::valueChanged, this, [save](int v) { save([v](MeshLodSettings& s) { s.maxLevels = static_cast<uint32_t>(v); }); });
    advanced->addRow(tr("Simpler versions"), levels);
    auto* keep = new QSpinBox(this);
    keep->setRange(10, 90);
    keep->setSuffix(tr("% of the previous"));
    keep->setValue(static_cast<int>(std::lround(lod.reduction * 100.0f)));
    connect(keep, &QSpinBox::valueChanged, this, [save](int v) { save([v](MeshLodSettings& s) { s.reduction = static_cast<float>(v) / 100.0f; }); });
    advanced->addRow(tr("Each keeps"), keep);
}

void NativeAssetInspector::buildTexture(QFormLayout* form, QFormLayout* advanced)
{
    const TextureSettings settings = LoadTextureSettings(m_asset);
    const bool hdr = NativeAssets::TextureIsHdr(m_asset);
    auto save = [this](const std::function<void(TextureSettings&)>& change) {
        TextureSettings s = LoadTextureSettings(m_asset);
        change(s);
        if (SaveTextureSettings(m_asset, s)) {
            refreshTextureStats();
            emit settingsChanged(QString::fromStdWString(m_asset.wstring()));
        }
    };
    auto* usage = new QComboBox(this);
    const std::vector<std::pair<QString, TextureUsage>> usages = {
        {tr("Automatic"), TextureUsage::Automatic}, {tr("Colour"), TextureUsage::Colour},
        {tr("Normal map"), TextureUsage::TangentNormal}, {tr("Mask or data"), TextureUsage::Mask}};
    for (const auto& [label, value] : usages) usage->addItem(label, static_cast<int>(value));
    usage->setCurrentIndex(std::max(0, usage->findData(static_cast<int>(settings.usage))));
    usage->setEnabled(!hdr);
    usage->setToolTip(hdr ? tr("HDR images are always kept as HDR") : tr("Automatic uses what the materials using it need"));
    connect(usage, &QComboBox::currentIndexChanged, this, [save, usage](int) {
        const auto value = static_cast<TextureUsage>(usage->currentData().toInt());
        save([value](TextureSettings& s) { s.usage = value; });
    });
    form->addRow(tr("Use"), usage);
    auto* size = new QComboBox(this);
    for (const uint32_t v : {0u, 8192u, 4096u, 2048u, 1024u, 512u, 256u}) size->addItem(v == 0 ? tr("Full size") : QString::number(v), v);
    size->setCurrentIndex(std::max(0, size->findData(settings.maxSize)));
    connect(size, &QComboBox::currentIndexChanged, this, [save, size](int) {
        const uint32_t value = size->currentData().toUInt();
        save([value](TextureSettings& s) { s.maxSize = value; });
    });
    form->addRow(tr("Largest size"), size);
    m_textureStats = new QLabel(this);
    m_textureStats->setWordWrap(true);
    form->addRow(tr("In the game"), m_textureStats);

    auto* quality = new QComboBox(this);
    quality->addItems({tr("Automatic"), tr("Fast"), tr("High"), tr("Uncompressed")});
    quality->setCurrentIndex(static_cast<int>(settings.quality));
    connect(quality, &QComboBox::currentIndexChanged, this,
            [save](int index) { save([index](TextureSettings& s) { s.quality = static_cast<TextureQuality>(index); }); });
    advanced->addRow(tr("Compression"), quality);
    m_textureFormat = new QLabel(this);
    advanced->addRow(tr("Format"), m_textureFormat);
    refreshTextureStats();
}

void NativeAssetInspector::refreshTextureStats()
{
    const TextureSettings settings = LoadTextureSettings(m_asset);
    int width = 0, height = 0, channels = 0;
    const bool hdr = NativeAssets::TextureIsHdr(m_asset);
    if (hdr) {
        std::vector<float> pixels;
        LoadHdrImageRgba(m_asset.string(), pixels, width, height);
    } else {
        stbi_info(NativeAssets::TextureImagePath(m_asset).string().c_str(), &width, &height, &channels);
    }
    if (width <= 0 || height <= 0) {
        m_textureStats->setText(tr("The imported image could not be read"));
        return;
    }
    uint32_t w = static_cast<uint32_t>(width), h = static_cast<uint32_t>(height);
    while (settings.maxSize > 0 && std::max(w, h) > settings.maxSize && w > 1 && h > 1) w /= 2, h /= 2;
    const uint32_t levels = static_cast<uint32_t>(std::floor(std::log2(std::max(w, h)))) + 1;
    // The format follows the settings (and, for grey masks, the pixels): what preparation will choose.
    const TextureUsage use = ResolveTextureUsage(m_asset, settings.usage, settings);
    TextureFormat format = use == TextureUsage::Hdr ? TextureFormat::Bc6hUfloat
                         : use == TextureUsage::TangentNormal ? TextureFormat::Bc5Unorm
                         : use == TextureUsage::Mask ? TextureFormat::Bc7Unorm
                         : use == TextureUsage::ObjectNormal ? TextureFormat::Bc7Unorm : TextureFormat::Bc7Srgb;
    if (settings.quality == TextureQuality::Uncompressed) {
        format = use == TextureUsage::Hdr ? TextureFormat::Rgba16Float : use == TextureUsage::Colour ? TextureFormat::Rgba8Srgb : TextureFormat::Rgba8Unorm;
    }
    DerivedDataCache cache;
    cache.SetRoot(m_root);
    const bool ready = cache.Has(PreparedTextureCacheKey(m_asset, use, settings));
    m_textureStats->setText(tr("%1 x %2 (imported at %3 x %4), %5 mip levels, about %6 of graphics memory, %7. %8")
                                .arg(w).arg(h).arg(width).arg(height).arg(levels)
                                .arg(Megabytes(static_cast<double>(TextureBytes(format, w, h, levels))))
                                .arg(FormatWords(format))
                                .arg(ready ? tr("Prepared.") : tr("Prepared the first time it is used.")));
    if (m_textureFormat) {
        m_textureFormat->setText(use == TextureUsage::Mask && format == TextureFormat::Bc7Unorm ? tr("BC4 when single-channel, else BC7")
                                                                                              : QString::fromLatin1(TextureFormatName(format)));
    }
}

} // namespace Hephaestus::QtEditor
