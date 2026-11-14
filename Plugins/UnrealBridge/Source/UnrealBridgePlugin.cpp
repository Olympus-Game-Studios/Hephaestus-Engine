#include "PluginAPI/PluginAPI.h"

#include <QApplication>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QTcpServer>
#include <QTcpSocket>

#include <memory>

using namespace Hephaestus::Plugins;

namespace {

// Hephaestus Bridge in Unreal (Resources/UnrealEditor/HephaestusBridge) connects here; keep the two in step.
constexpr quint16 kBridgePort = 47830;
constexpr qsizetype kMaxRequestBytes = 64 * 1024;

/// Receives "send to Hephaestus" requests from Unreal Editor: one line of JSON {"exportFolder": "..."}, answered
/// with one line {"ok": bool, "message": "..."} once the export has been imported into the open project.
class BridgeServer final : public QObject {
public:
    explicit BridgeServer(IPluginContext& context) : m_context(context), m_server(new QTcpServer(this)) {
        connect(m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket* socket = m_server->nextPendingConnection()) {
                Accept(socket);
            }
        });
        m_server->listen(QHostAddress::LocalHost, kBridgePort);
    }

    QString Status() const {
        return m_server->isListening()
            ? tr("Listening for Unreal Editor on port %1.").arg(kBridgePort)
            : tr("Could not listen on port %1: %2").arg(kBridgePort).arg(m_server->errorString());
    }

private:
    void Accept(QTcpSocket* socket) {
        socket->setParent(this);
        auto buffer = std::make_shared<QByteArray>();
        connect(socket, &QTcpSocket::readyRead, this, [this, socket, buffer] {
            buffer->append(socket->readAll());
            const qsizetype end = buffer->indexOf('\n');
            if (end < 0) {
                if (buffer->size() > kMaxRequestBytes) {
                    socket->abort();
                }
                return;
            }
            const QJsonObject request = QJsonDocument::fromJson(buffer->left(end)).object();
            buffer->clear();
            QString message;
            const bool ok = Import(request.value("exportFolder").toString(), message);
            socket->write(QJsonDocument(QJsonObject{{"ok", ok}, {"message", message}}).toJson(QJsonDocument::Compact) +
                          '\n');
            socket->disconnectFromHost();
        });
        connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
    }

    bool Import(const QString& folder, QString& message) {
        if (!*m_context.Project().ProjectRoot()) {
            message = tr("Open a project in Hephaestus, then send the assets again.");
            return false;
        }
        if (folder.isEmpty() || !QFileInfo(folder).isDir()) {
            message = tr("The exported files were not found at %1").arg(folder);
            return false;
        }
        const QByteArray source = folder.toUtf8();
        AssetPackImportRequest request;
        request.sourcePath = source.constData();
        request.targetFolder = "assets/Imported/Unreal";
        AssetPackImportResult result;
        QApplication::setOverrideCursor(Qt::WaitCursor);
        const bool ok = m_context.Assets().ImportAssetPack(request, result);
        QApplication::restoreOverrideCursor();
        message = ok ? tr("Imported into %1 (%n material(s)).", nullptr, static_cast<int>(result.materialCount))
                           .arg(QString::fromUtf8(result.folder))
                     : tr("Import failed.");
        if (*result.message) {
            message += "\n" + QString::fromUtf8(result.message);
        }
        return ok;
    }

    IPluginContext& m_context;
    QTcpServer* m_server = nullptr;
};

/// Copies a directory tree, replacing files already there.
bool CopyTree(const QString& from, const QString& to) {
    QDirIterator it(from, QDir::Files, QDirIterator::Subdirectories);
    while (it.hasNext()) {
        const QString file = it.next();
        const QString target = QDir(to).filePath(QDir(from).relativeFilePath(file));
        QDir().mkpath(QFileInfo(target).absolutePath());
        QFile::remove(target);
        if (!QFile::copy(file, target)) {
            return false;
        }
    }
    return true;
}

class UnrealBridgePlugin final : public IHephaestusPlugin {
public:
    bool OnLoad(IPluginContext& context) override {
        m_context = &context;
        m_server = new BridgeServer(context);
        bool ok = context.Commands().Register({"unrealbridge.install", "Install Hephaestus Bridge in an Unreal Project...",
                                               "Add the Send to Hephaestus menu to an Unreal Engine project", "",
                                               &Install, this});
        ok &= context.UI().RegisterMenuAction({"Tools/Unreal Bridge", "unrealbridge.install", "unreal"});
        return ok;
    }
    void OnUnload() override {
        delete m_server;
        m_server = nullptr;
        m_context = nullptr;
    }

private:
    static void Install(void* self) {
        auto* plugin = static_cast<UnrealBridgePlugin*>(self);
        const QString project = QFileDialog::getOpenFileName(nullptr, QObject::tr("Choose an Unreal Engine project"), {},
                                                             QObject::tr("Unreal project (*.uproject)"));
        if (project.isEmpty()) {
            return;
        }
        const QString source = QDir(QString::fromUtf8(plugin->m_context->Project().PluginRoot()))
                                   .filePath("Resources/UnrealEditor/HephaestusBridge");
        const QString target = QDir(QFileInfo(project).absolutePath()).filePath("Plugins/HephaestusBridge");
        if (!CopyTree(source, target)) {
            QMessageBox::warning(nullptr, QObject::tr("Unreal Bridge"),
                                 QObject::tr("Could not copy the plugin into %1").arg(target));
            return;
        }
        QMessageBox::information(
            nullptr, QObject::tr("Unreal Bridge"),
            QObject::tr("Installed into %1.\n\nRestart Unreal Editor, then right-click static meshes, materials or a "
                        "folder in the Content Browser and choose Send to Hephaestus.\n\n%2")
                .arg(target, plugin->m_server->Status()));
    }

    IPluginContext* m_context = nullptr;
    BridgeServer* m_server = nullptr;
};

} // namespace

HP_DECLARE_PLUGIN(UnrealBridgePlugin)
