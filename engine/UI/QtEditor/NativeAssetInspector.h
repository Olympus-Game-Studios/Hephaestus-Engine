#pragma once

/**
 * @file NativeAssetInspector.h
 * @brief The Inspector card for a selected native mesh or texture asset (.hemesh, .hetexture): where it was imported
 *        from (with Reimport), its settings shared by every use (Optimise and surface detail for meshes; use, largest
 *        size and quality for textures, the format kept under Advanced), and what it costs (triangles and imported
 *        data; sizes, mip levels and GPU memory). Settings are saved into the asset as they change.
 */

#include <QGroupBox>

#include <filesystem>

class QFormLayout;
class QLabel;

namespace Hephaestus::QtEditor {

class NativeAssetInspector : public QGroupBox {
    Q_OBJECT
public:
    /// `asset` absolute; `projectRoot` for its derived data.
    NativeAssetInspector(const std::filesystem::path& projectRoot, const std::filesystem::path& asset, QWidget* parent = nullptr);

    static bool IsNativeAsset(const std::filesystem::path& path);

signals:
    /// Import the asset's source again (the editor queues it with automatic import).
    void reimportRequested(const QString& source);
    void settingsChanged(const QString& asset);

private:
    void buildMesh(QFormLayout* form, QFormLayout* advanced);
    void buildTexture(QFormLayout* form, QFormLayout* advanced);
    void refreshTextureStats();

    std::filesystem::path m_root;
    std::filesystem::path m_asset;
    QLabel* m_textureStats = nullptr;
    QLabel* m_textureFormat = nullptr;
};

} // namespace Hephaestus::QtEditor
