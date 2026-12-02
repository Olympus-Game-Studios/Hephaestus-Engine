#if HEPHAESTUS_EDITOR_QT_UI

#include "EditorPluginHost.h"
#include "EditorDockTitleBar.h"
#include "EditorAssetServices.h"
#include "EditorUndoCommand.h"
#include "../../Animation/AnimatableProperties.h"
#include "../../Analysis/LevelChecks.h"
#include "../../Assets/AssetIntake.h"
#include "../../Assets/AssetPathPolicy.h"
#include "../../Automation/PluginToolBridge.h"
#include "AssetBrowserWidget.h"
#include "../../Core/EditorContext.h"
#include "../../Core/EngineLog.h"
#include "../../Core/ProjectContext.h"
#include "../MaterialEditor/MaterialNodeDefinitions.h"
#include "../../Plugins/PluginSystem.h"
#include "../../Construction/ConstructionSystem.h"
#include "../../Navigation/NavMesh.h"
#include "../../Scene/Components.h"
#include "../../Scene/Entity.h"
#include "../../Scripting/LuaScriptComponent.h"
#include "../../Scene/Scene.h"
#include "../../Scene/SceneAuthoring.h"
#include <QAction>
#include <QDockWidget>
#include <QFileInfo>
#include <QFileDialog>
#include <QMainWindow>
#include <QMenu>
#include <QMenuBar>
#include <QSettings>
#include <QToolBar>
#include <QToolButton>
#include <QImage>
#include <QPainter>
#include <QSvgRenderer>
#include "EditorTheme.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cstring>
#include <fstream>
#include <ranges>
#include <sstream>
#include <locale>

namespace Hephaestus::QtEditor {

struct EditorPluginHost::Command { std::string owner, id, name; QAction* action = nullptr; };
struct EditorPluginHost::AssetType { std::string owner, id, extension, name, icon; Plugins::AssetCreateCallback create=nullptr; Plugins::AssetPathCallback open=nullptr; Plugins::AssetPathCallback dirty=nullptr,save=nullptr,close=nullptr; Plugins::AssetRetargetCallback retarget=nullptr; void* userData=nullptr; };
struct EditorPluginHost::Importer { std::string owner, id, extensions, result; Plugins::ImportCallback callback=nullptr; void* userData=nullptr; };
struct EditorPluginHost::ContextAction { std::string owner, location, command; };
struct EditorPluginHost::Setting { std::string owner,id,name,description,defaultValue; Plugins::SettingScope scope; mutable std::string cache; };
struct EditorPluginHost::HeaderButton { std::string owner, command; QString toolTip; QPointer<QToolButton> button; };

namespace {
/// A plugin logo drawn like the editor's own icons: cropped to its visible shape and filled with the secondary icon
/// colour (logos are expected to be one-colour shapes on transparency).
QPixmap HeaderLogo(const QString& path, int height) {
    QImage image;
    if (path.endsWith(QStringLiteral(".svg"), Qt::CaseInsensitive)) {
        QSvgRenderer svg(path);
        if (!svg.isValid()) {
            return {};
        }
        QSize size = svg.defaultSize();
        size.scale(512, 512, Qt::KeepAspectRatio);
        image = QImage(size, QImage::Format_ARGB32_Premultiplied);
        image.fill(Qt::transparent);
        QPainter painter(&image);
        svg.render(&painter);
    } else {
        image = QImage(path).convertToFormat(QImage::Format_ARGB32_Premultiplied);
    }
    if (image.isNull()) {
        return {};
    }
    QRect shape;
    for (int y = 0; y < image.height(); ++y) {
        const QRgb* line = reinterpret_cast<const QRgb*>(image.constScanLine(y));
        for (int x = 0; x < image.width(); ++x) {
            if (qAlpha(line[x]) > 8) {
                shape |= QRect(x, y, 1, 1);
            }
        }
    }
    if (shape.isEmpty()) {
        return {};
    }
    image = image.copy(shape);
    {
        QPainter painter(&image);
        painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
        painter.fillRect(image.rect(), Theme::Color(Theme::Token::TextSecondary));
    }
    // Wide logos (a word mark) keep their height and get up to twice the width of a square icon.
    const QSize box(height * 2, height);
    return QPixmap::fromImage(image.scaled(box, Qt::KeepAspectRatio, Qt::SmoothTransformation));
}

QString HeaderButtonHiddenKey(const std::string& owner, const std::string& command) {
    return QString("plugins/%1/headerButtonHidden/%2").arg(QString::fromStdString(owner), QString::fromStdString(command));
}
}

class EditorPluginHost::Context final : public Plugins::IPluginContext,
 public Plugins::ICommandService, public Plugins::IUIService, public Plugins::IAssetService,
 public Plugins::ISceneService, public Plugins::IUndoService, public Plugins::IProjectService,
 public Plugins::ISettingsService, public Plugins::IAutomationToolService, public Plugins::IMaterialNodeService,
 public Plugins::ILevelAnalysisService, public Plugins::IAnimatablePropertyService {
public:
 Context(EditorPluginHost& h, Plugins::PluginManifest m):host(h),manifest(std::move(m)){}
 ~Context() override { host.RemoveOwner(manifest.id); }
 const char* PluginId() const override{return manifest.id.c_str();}
 Plugins::ICommandService& Commands()override{return *this;} Plugins::IUIService& UI()override{return *this;}
 Plugins::IAssetService& Assets()override{return *this;} Plugins::ISceneService& Scene()override{return *this;}
 Plugins::IUndoService& Undo()override{return *this;} Plugins::IProjectService& Project()override{return *this;}
 Plugins::ISettingsService& Settings()override{return *this;}
 Plugins::IAutomationToolService* AutomationTools()override{return host.toolBridge_?this:nullptr;}
 Plugins::IMaterialNodeService* MaterialNodes()override{return this;}
 Plugins::ILevelAnalysisService* LevelAnalysis()override{return this;}
 Plugins::IAnimatablePropertyService* AnimatableProperties()override{return this;}
 bool RegisterProperty(const Plugins::AnimatablePropertyDescriptor&d)override{return host.RegisterAnimatableProperty(manifest.id,d);}
 bool RegisterCheck(const Plugins::LevelCheckDescriptor&d)override{return host.RegisterLevelCheck(manifest.id,d);}
 bool RegisterNode(const Plugins::MaterialNodeDescriptor&d)override{return host.RegisterMaterialNode(manifest.id,d);}
 bool RegisterTool(const Plugins::AutomationToolDescriptor&d)override{std::string e;return host.toolBridge_&&host.toolBridge_->Register(manifest.id,d,e);}
 bool CompleteCall(std::uint64_t id,bool ok,const char*json)override{return host.toolBridge_&&host.toolBridge_->Complete(id,ok,json);}
 bool Register(const Plugins::CommandDescriptor&d)override{return host.RegisterCommand(manifest.id,d);}
 bool Execute(const char*id)override{if(auto*a=host.FindCommand(id?id:"")){a->trigger();return true;}return false;}
 bool RegisterPanel(const Plugins::PanelDescriptor&d)override{return host.RegisterPanel(manifest.id,d);}
 bool RegisterMenuAction(const Plugins::MenuActionDescriptor&d)override{return host.RegisterMenu(manifest.id,d);}
 bool RegisterToolbarAction(const Plugins::ToolbarActionDescriptor&d)override{return host.RegisterToolbar(manifest.id,d);}
 bool RegisterContextAction(const Plugins::ContextActionDescriptor&d)override{return host.RegisterContext(manifest.id,d);}
 bool ShowPanel(const char*id)override{return host.ShowPanel(id?id:"");}
 bool RegisterHeaderButton(const Plugins::HeaderButtonDescriptor&d)override{return host.RegisterHeaderButton(manifest,d);}
 bool RegisterToolbarButton(const Plugins::ToolbarButtonDescriptor&d)override{return host.RegisterToolbarButton(manifest,d);}
 bool RegisterAssetType(const Plugins::AssetTypeDescriptor&d)override{return host.RegisterAssetType(manifest.id,d);}
 bool RegisterImporter(const Plugins::ImporterDescriptor&d)override{return host.RegisterImporter(manifest.id,d);}
 bool ImportAssetPack(const Plugins::AssetPackImportRequest&r,Plugins::AssetPackImportResult&out)override{return host.ImportAssetPack(r,out);}
 bool HasScene()const override{auto*c=host.editorContext_();return c&&c->HasActiveScene();}
 std::uint64_t CreatePrimitive(Plugins::PrimitiveKind k,const char*n)override{return host.CreatePrimitive(k,n);}
 std::uint64_t CreatePrimitiveEx(const Plugins::PrimitiveRequest&r)override{return host.CreatePrimitiveEx(r);}
 bool DeleteEntity(std::uint64_t id)override{auto*c=host.editorContext_();if(!c||!c->HasActiveScene()||id==0)return false;auto&e=c->GetActiveScene()->GetRegistry();auto h=static_cast<entt::entity>(id-1);if(!e.valid(h))return false;c->GetActiveScene()->DestroyEntity(Entity(h,c->GetActiveScene()));c->MarkDirty();host.sceneChanged_();return true;}
 bool SelectEntity(std::uint64_t id)override{auto*c=host.editorContext_();if(!c||id==0)return false;c->SelectEntity(static_cast<entt::entity>(id-1));return true;}
 std::uint64_t Begin(const char*l)override{auto*c=host.editorContext_();if(!c||!c->HasActiveScene())return 0;EditorUndoManager::PushSnapshot(c,l?l:"Plugin edit");auto t=host.nextTransaction_++;host.transactions_.push_back({t,c});return t;}
 bool Commit(std::uint64_t t)override{auto i=std::ranges::find_if(host.transactions_,[t](auto&x){return x.first==t;});if(i==host.transactions_.end())return false;i->second->MarkDirty();host.transactions_.erase(i);host.sceneChanged_();return true;}
 bool Rollback(std::uint64_t t)override{auto i=std::ranges::find_if(host.transactions_,[t](auto&x){return x.first==t;});if(i==host.transactions_.end())return false;std::string e;bool ok=EditorUndoManager::RestoreAndDiscardLastSnapshot(i->second,e);host.transactions_.erase(i);host.sceneChanged_();return ok;}
 const char* ProjectRoot()const override{projectCache=host.projectContext_&&host.projectContext_->HasProject()?host.projectContext_->GetProjectRootDir():"";return projectCache.c_str();}
 const char* PluginRoot()const override{pluginCache=manifest.root.string();return pluginCache.c_str();}
 bool ResolveAssetPath(const char*p,char*out,std::size_t size)const override{if(!p||!out||!size)return false;auto r=host.system_->ResolvePluginAsset(p);if(r.empty()&&host.projectContext_&&host.projectContext_->HasProject())r=AssetPathPolicy::ResolvePortableKey(host.projectContext_->GetProjectRootDir(),p);auto v=r.string();if(v.size()+1>size)return false;std::memcpy(out,v.c_str(),v.size()+1);return true;}
 bool Register(const Plugins::SettingDescriptor&d)override{return host.RegisterSetting(manifest.id,d);}
 const char* Get(const char*id)const override{for(auto&s:host.settings_)if(s->id==(id?id:"")){if(s->scope==Plugins::SettingScope::Project&&host.projectContext_&&host.projectContext_->HasProject()){try{std::ifstream in(std::filesystem::path(host.projectContext_->GetProjectRootDir())/".hephaestus"/"plugin-settings.json");if(in){auto j=nlohmann::json::parse(in);s->cache=j.value(s->owner,nlohmann::json::object()).value(s->id,s->defaultValue);return s->cache.c_str();}}catch(...){}s->cache=s->defaultValue;return s->cache.c_str();}QSettings q("Hephaestus","Editor");s->cache=q.value(QString("plugins/%1/%2").arg(QString::fromStdString(s->owner),QString::fromStdString(s->id)),QString::fromStdString(s->defaultValue)).toString().toStdString();return s->cache.c_str();}return "";}
 bool Set(const char*id,const char*v)override{for(auto&s:host.settings_)if(s->id==(id?id:"")){if(s->scope==Plugins::SettingScope::Project){if(!host.projectContext_||!host.projectContext_->HasProject())return false;try{auto dir=std::filesystem::path(host.projectContext_->GetProjectRootDir())/".hephaestus";std::filesystem::create_directories(dir);auto path=dir/"plugin-settings.json";nlohmann::json j=nlohmann::json::object();std::ifstream in(path);if(in)j=nlohmann::json::parse(in,nullptr,true,true);j[s->owner][s->id]=v?v:"";std::ofstream out(path,std::ios::trunc);out<<j.dump(2)<<'\n';return static_cast<bool>(out);}catch(...){return false;}}QSettings q("Hephaestus","Editor");q.setValue(QString("plugins/%1/%2").arg(QString::fromStdString(s->owner),QString::fromStdString(s->id)),QString::fromUtf8(v?v:""));return true;}return false;}
private: EditorPluginHost&host;Plugins::PluginManifest manifest;mutable std::string projectCache,pluginCache;
};

EditorPluginHost::EditorPluginHost(QMainWindow*w,Plugins::PluginSystem*s,std::function<EditorContext*()>e,ProjectContext*p,std::function<void()>c,Automation::ToolRegistry*tools):window_(w),system_(s),editorContext_(std::move(e)),projectContext_(p),sceneChanged_(std::move(c)),toolBridge_(tools?std::make_shared<Automation::PluginToolBridge>(*tools):nullptr){
 auto&docs=EditorAssetServices::Instance().Documents();
 saveListener_=docs.AddSaveListener([this](const OpenDocumentInfo&doc,std::string*){if(doc.kind!=DocumentKind::Plugin)return false;for(auto&a:assetTypes_)if(QString::fromStdString(a->extension).mid(1)==QFileInfo(QString::fromStdString(doc.portablePath)).suffix().toLower()&&a->save){bool ok=a->save(doc.portablePath.c_str(),a->userData);if(ok)EditorAssetServices::Instance().Documents().SetDirty(doc.portablePath,false);return ok;}return false;});
 retargetListener_=docs.AddRetargetListener([this](const OpenDocumentInfo&before,const OpenDocumentInfo&after){if(before.kind!=DocumentKind::Plugin)return;for(auto&a:assetTypes_)if(QString::fromStdString(a->extension).mid(1)==QFileInfo(QString::fromStdString(after.portablePath)).suffix().toLower()&&a->retarget){a->retarget(before.portablePath.c_str(),after.portablePath.c_str(),a->userData);return;}});
}
EditorPluginHost::~EditorPluginHost(){auto&docs=EditorAssetServices::Instance().Documents();docs.RemoveSaveListener(saveListener_);docs.RemoveRetargetListener(retargetListener_);}
std::unique_ptr<Plugins::IPluginContext> EditorPluginHost::CreateContext(const Plugins::PluginManifest&m){return std::make_unique<Context>(*this,m);}
QAction*EditorPluginHost::FindCommand(const std::string&id)const{for(auto&c:commands_)if(c->id==id)return c->action;return nullptr;}
bool EditorPluginHost::RegisterCommand(const std::string&o,const Plugins::CommandDescriptor&d){if(!d.id||!*d.id||!d.displayName||!d.execute||FindCommand(d.id))return false;auto c=std::make_unique<Command>();c->owner=o;c->id=d.id;c->name=d.displayName;c->action=new QAction(QString::fromUtf8(d.displayName),window_);if(d.description)c->action->setToolTip(QString::fromUtf8(d.description));if(d.defaultShortcut&&*d.defaultShortcut)c->action->setShortcut(QKeySequence(QString::fromUtf8(d.defaultShortcut)));QObject::connect(c->action,&QAction::triggered,window_,[cb=d.execute,u=d.userData]{cb(u);});commands_.push_back(std::move(c));return true;}
bool EditorPluginHost::RegisterPanel(const std::string&o,const Plugins::PanelDescriptor&d){if(!d.id||!*d.id||!d.title||!d.factory||window_->findChild<QDockWidget*>(QString("PluginPanel.%1").arg(d.id)))return false;auto*dock=new QDockWidget(QString::fromUtf8(d.title),window_);InstallDockTitleBar(dock);dock->setObjectName(QString("PluginPanel.%1").arg(d.id));dock->setProperty("hpPluginOwner",QString::fromStdString(o));auto*w=d.factory(dock,d.userData);if(!w){delete dock;return false;}dock->setWidget(w);window_->addDockWidget(static_cast<Qt::DockWidgetArea>(d.defaultDockArea),dock);dock->hide();panels_.push_back(dock);return true;}
bool EditorPluginHost::RegisterMenu(const std::string&,const Plugins::MenuActionDescriptor&d){auto*a=FindCommand(d.commandId?d.commandId:"");if(!a||!d.menuPath)return false;auto parts=QString::fromUtf8(d.menuPath).split('/',Qt::SkipEmptyParts);auto*bar=window_->findChild<QMenuBar*>(QStringLiteral("EditorMenuBar"));if(!bar)return false;QMenu*m=nullptr;for(auto part:parts){QString wanted=part;wanted.remove('&');QMenu*f=nullptr;auto actions=m?m->actions():bar->actions();for(auto*x:actions)if(x->menu()){QString t=x->text();t.remove('&');if(t==wanted){f=x->menu();break;}}if(!f)f=m?m->addMenu(part):bar->addMenu(part);m=f;}if(!m)return false;m->addAction(a);return true;}
bool EditorPluginHost::RegisterToolbar(const std::string&,const Plugins::ToolbarActionDescriptor&d){auto*a=FindCommand(d.commandId?d.commandId:"");if(!a)return false;if(auto*row=window_->findChild<QToolBar*>(QStringLiteral("EditorTopToolbar"))){if(auto*slot=row->findChild<QAction*>(QStringLiteral("PluginToolbarSlot"))){row->insertAction(slot,a);return true;}}QString id=QString::fromUtf8(d.toolbarId?d.toolbarId:"Plugins");auto*b=window_->findChild<QToolBar*>(QString("PluginToolbar.%1").arg(id));if(!b){b=window_->addToolBar(id);b->setObjectName(QString("PluginToolbar.%1").arg(id));}b->addAction(a);return true;}
bool EditorPluginHost::RegisterContext(const std::string&o,const Plugins::ContextActionDescriptor&d){if(!d.location||!d.commandId||!FindCommand(d.commandId))return false;auto x=std::make_unique<ContextAction>();x->owner=o;x->location=d.location;x->command=d.commandId;contextActions_.push_back(std::move(x));return true;}
bool EditorPluginHost::ShowPanel(const std::string&id){auto*d=window_->findChild<QDockWidget*>(QString("PluginPanel.%1").arg(QString::fromStdString(id)));if(!d)return false;d->show();d->raise();return true;}
bool EditorPluginHost::RegisterAssetType(const std::string&o,const Plugins::AssetTypeDescriptor&d){if(!d.typeId||!d.extension||!d.displayName)return false;std::string ext=d.extension;if(!ext.starts_with('.'))ext.insert(ext.begin(),'.');std::ranges::transform(ext,ext.begin(),[](unsigned char c){return static_cast<char>(std::tolower(c));});for(auto&a:assetTypes_)if(a->id==d.typeId||a->extension==ext)return false;auto a=std::make_unique<AssetType>();a->owner=o;a->id=d.typeId;a->extension=ext;a->name=d.displayName;a->icon=d.icon?d.icon:"";a->create=d.create;a->open=d.openEditor;a->dirty=d.isDirty;a->save=d.saveEditor;a->close=d.closeEditor;a->retarget=d.retargetEditor;a->userData=d.userData;assetTypes_.push_back(std::move(a));return true;}
bool EditorPluginHost::RegisterImporter(const std::string&o,const Plugins::ImporterDescriptor&d){if(!d.id||!d.sourceExtensions||!d.resultAssetTypeId||!d.import)return false;auto x=std::make_unique<Importer>();x->owner=o;x->id=d.id;x->extensions=d.sourceExtensions;x->result=d.resultAssetTypeId;x->callback=d.import;x->userData=d.userData;importers_.push_back(std::move(x));return true;}
bool EditorPluginHost::RegisterSetting(const std::string&o,const Plugins::SettingDescriptor&d){if(!d.id||!d.displayName)return false;auto s=std::make_unique<Setting>();s->owner=o;s->id=d.id;s->name=d.displayName;s->description=d.description?d.description:"";s->defaultValue=d.defaultValue?d.defaultValue:"";s->scope=d.scope;settings_.push_back(std::move(s));return true;}
bool EditorPluginHost::RegisterHeaderButton(const Plugins::PluginManifest& manifest,
                                            const Plugins::HeaderButtonDescriptor& d) {
    if (d.structSize < sizeof(Plugins::HeaderButtonDescriptor) || !d.commandId || !FindCommand(d.commandId) ||
        !d.iconPath) {
        return false;
    }
    auto* strip = window_->findChild<QWidget*>(QStringLiteral("PluginHeaderButtons"));
    if (!strip || !strip->layout()) {
        return false;
    }
    std::filesystem::path icon = std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(d.iconPath)));
    if (icon.is_relative()) {
        icon = manifest.root / icon;
    }
    auto entry = std::make_unique<HeaderButton>();
    entry->owner = manifest.id;
    entry->command = d.commandId;
    entry->toolTip = QString::fromUtf8(d.toolTip ? d.toolTip : d.commandId);
    auto* button = new QToolButton(strip);
    button->setObjectName(QStringLiteral("PluginHeaderButton"));
    const qreal ratio = button->devicePixelRatioF();
    const int height = button->iconSize().height();
    QPixmap logo = HeaderLogo(QString::fromStdU16String(icon.u16string()), qRound(height * ratio));
    if (logo.isNull()) {
        delete button;
        return false;
    }
    logo.setDevicePixelRatio(ratio);
    button->setIcon(QIcon(logo));
    button->setIconSize(logo.deviceIndependentSize().toSize());
    button->setToolTip(entry->toolTip);
    button->setFocusPolicy(Qt::NoFocus);
    button->setAutoRaise(true);
    button->setContextMenuPolicy(Qt::CustomContextMenu);
    const std::string owner = entry->owner;
    const std::string command = entry->command;
    QObject::connect(button, &QToolButton::clicked, button, [this, command] {
        if (QAction* action = FindCommand(command)) {
            action->trigger();
        }
    });
    QObject::connect(button, &QWidget::customContextMenuRequested, button, [this, button, owner, command] {
        QMenu menu(button);
        menu.addAction(QObject::tr("Hide this icon"), [this, owner, command] { SetHeaderButtonShown(owner, command, false); });
        menu.addSection(QObject::tr("Show it again from Edit > Plugins (right-click the plugin)"));
        menu.exec(QCursor::pos());
    });
    strip->layout()->addWidget(button);
    button->setVisible(IsHeaderButtonShown(owner, command));
    entry->button = button;
    headerButtons_.push_back(std::move(entry));
    return true;
}

std::vector<std::pair<std::string, QString>> EditorPluginHost::HeaderButtons(const std::string& pluginId) const {
    std::vector<std::pair<std::string, QString>> out;
    for (const auto& entry : headerButtons_) {
        if (entry->owner == pluginId) {
            out.emplace_back(entry->command, entry->toolTip);
        }
    }
    return out;
}

bool EditorPluginHost::IsHeaderButtonShown(const std::string& pluginId, const std::string& commandId) const {
    return !QSettings("Hephaestus", "Editor").value(HeaderButtonHiddenKey(pluginId, commandId), false).toBool();
}

void EditorPluginHost::SetHeaderButtonShown(const std::string& pluginId, const std::string& commandId, bool shown) {
    QSettings settings("Hephaestus", "Editor");
    if (shown) {
        settings.remove(HeaderButtonHiddenKey(pluginId, commandId));
    } else {
        settings.setValue(HeaderButtonHiddenKey(pluginId, commandId), true);
    }
    for (const auto& entry : headerButtons_) {
        if (entry->owner == pluginId && entry->command == commandId && entry->button) {
            entry->button->setVisible(shown);
        }
    }
}

bool EditorPluginHost::ImportAssetPack(const Plugins::AssetPackImportRequest& r, Plugins::AssetPackImportResult& out) {
    out = Plugins::AssetPackImportResult{};
    auto text = [](const char* value) { return std::string(value ? value : ""); };
    auto copy = [](char* target, std::size_t size, const std::string& value) {
        const std::size_t length = std::min(value.size(), size - 1);
        std::memcpy(target, value.data(), length);
        target[length] = '\0';
    };
    if (r.structSize < sizeof(Plugins::AssetPackImportRequest) || !r.sourcePath || !r.targetFolder) {
        copy(out.message, sizeof(out.message), "Invalid asset pack import request.");
        return false;
    }
    if (!projectContext_ || !projectContext_->HasProject()) {
        copy(out.message, sizeof(out.message), "Open a project before importing assets.");
        return false;
    }
    AssetIntakeRequest request;
    request.source = std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(r.sourcePath)));
    request.projectRoot = projectContext_->GetProjectRootDir();
    request.targetFolder = r.targetFolder;
    request.credit = {text(r.title), text(r.source), text(r.sourceUrl), text(r.author), text(r.authorUrl),
                      text(r.license), text(r.licenseUrl)};
    AssetIntakeResult result;
    std::string error;
    const bool ok = AssetIntake::Import(request, result, error);
    std::string message = error;
    for (const std::string& warning : result.warnings) {
        message += (message.empty() ? "" : "\n") + warning;
    }
    copy(out.message, sizeof(out.message), message);
    copy(out.folder, sizeof(out.folder), result.folder);
    out.prefabCount = static_cast<std::uint32_t>(result.prefabs.size());
    out.materialCount = static_cast<std::uint32_t>(result.materials.size());
    out.warningCount = static_cast<std::uint32_t>(result.warnings.size());
    if (ok) {
        if (auto* browser = window_->findChild<AssetBrowserWidget*>()) {
            const std::string& shown = !result.prefabs.empty() ? result.prefabs.front() : result.materials.front();
            browser->RevealAsset(QString::fromStdString(shown));
        }
    }
    return ok;
}
void EditorPluginHost::PopulateContextMenu(const char*l,QMenu&m,const QString&){bool sep=false;for(auto&x:contextActions_)if(x->location==(l?l:""))if(auto*a=FindCommand(x->command)){if(!sep){m.addSeparator();sep=true;}m.addAction(a);}}
void EditorPluginHost::PopulateAssetCreationMenu(QMenu&m,const QString&dir){for(auto&a:assetTypes_)if(a->create){auto*x=m.addAction(QString::fromStdString(a->name));QObject::connect(x,&QAction::triggered,&m,[p=a.get(),dir]{p->create(dir.toUtf8().constData(),p->userData);});}}
std::vector<Hephaestus::AssetAutoImport::ExtraImporter> EditorPluginHost::AutoImporters() const
{
    std::vector<Hephaestus::AssetAutoImport::ExtraImporter> out;
    for (const auto& importer : importers_) {
        Hephaestus::AssetAutoImport::ExtraImporter extra;
        extra.id = importer->id;
        for (QString ext : QString::fromStdString(importer->extensions).split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
            ext = ext.trimmed().toLower();
            if (ext.startsWith(QLatin1Char('*'))) ext.remove(0, 1);
            if (!ext.startsWith(QLatin1Char('.'))) ext.prepend(QLatin1Char('.'));
            extra.extensions.insert(ext.toStdString());
        }
        const Importer* raw = importer.get();
        extra.import = [raw](const std::filesystem::path& source, const std::filesystem::path& folder) {
            return raw->callback(QString::fromStdWString(source.wstring()).toUtf8().constData(),
                                 QString::fromStdWString(folder.wstring()).toUtf8().constData(), raw->userData);
        };
        out.push_back(std::move(extra));
    }
    return out;
}

void EditorPluginHost::PopulateImporterMenu(QMenu&m,const QString&dir){for(auto&i:importers_){auto*x=m.addAction(QString::fromStdString(i->id));QObject::connect(x,&QAction::triggered,&m,[p=i.get(),dir]{QString filter=QStringLiteral("Supported files (%1)").arg(QString::fromStdString(p->extensions).replace(';',' '));QString source=QFileDialog::getOpenFileName(nullptr,QObject::tr("Import with %1").arg(QString::fromStdString(p->id)),{},filter);if(!source.isEmpty())p->callback(source.toUtf8().constData(),dir.toUtf8().constData(),p->userData);});}}
QString EditorPluginHost::CustomAssetTypeId(const QString&p)const{auto e=QFileInfo(p).suffix().toLower();for(auto&a:assetTypes_)if(QString::fromStdString(a->extension).mid(1)==e)return QString::fromStdString(a->id);return{};}
QString EditorPluginHost::CustomAssetDisplayName(const QString&p)const{auto id=CustomAssetTypeId(p);for(auto&a:assetTypes_)if(QString::fromStdString(a->id)==id)return QString::fromStdString(a->name);return{};}
QIcon EditorPluginHost::CustomAssetIcon(const QString&p)const{auto id=CustomAssetTypeId(p);for(auto&a:assetTypes_)if(QString::fromStdString(a->id)==id&&!a->icon.empty()){auto*m=system_->FindManifest(a->owner);if(m)return QIcon(QString::fromStdString((m->root/a->icon).string()));}return{};}
bool EditorPluginHost::OpenCustomAsset(const QString&p){auto id=CustomAssetTypeId(p);for(auto&a:assetTypes_)if(QString::fromStdString(a->id)==id&&a->open){bool ok=a->open(p.toUtf8().constData(),a->userData);if(ok)EditorAssetServices::Instance().Documents().Register(DocumentKind::Plugin,p.toStdString(),a->dirty&&a->dirty(p.toUtf8().constData(),a->userData));return ok;}return false;}
std::uint64_t EditorPluginHost::CreatePrimitive(Plugins::PrimitiveKind k,const char*n){auto*c=editorContext_();if(!c||!c->HasActiveScene())return 0;Entity e=c->GetActiveScene()->CreateEntity(n&&*n?n:"Plugin Entity");if(k==Plugins::PrimitiveKind::Cube||k==Plugins::PrimitiveKind::Sphere||k==Plugins::PrimitiveKind::Plane){auto&m=e.AddComponent<MeshRendererComponent>();m.meshAssetPath=k==Plugins::PrimitiveKind::Cube?"builtin://Cube":k==Plugins::PrimitiveKind::Sphere?"builtin://Sphere":"builtin://Plane";}else if(k==Plugins::PrimitiveKind::PointLight)e.AddComponent<LightComponent>();c->SelectEntity(static_cast<entt::entity>(e));c->MarkDirty();sceneChanged_();return static_cast<std::uint64_t>(static_cast<std::uint32_t>(e))+1;}
bool EditorPluginHost::RegisterToolbarButton(const Plugins::PluginManifest& manifest,
                                             const Plugins::ToolbarButtonDescriptor& d)
{
    if (d.structSize < sizeof(Plugins::ToolbarButtonDescriptor) || !d.commandId) {
        return false;
    }
    QAction* action = FindCommand(d.commandId);
    if (!action) {
        return false;
    }
    if (d.iconPath && *d.iconPath) {
        std::filesystem::path icon = std::filesystem::path(std::u8string(reinterpret_cast<const char8_t*>(d.iconPath)));
        if (icon.is_relative()) {
            icon = manifest.root / icon;
        }
        action->setIcon(Theme::IconFromFile(QString::fromStdU16String(icon.u16string())));
    }
    const QString description = QString::fromUtf8(d.toolTip ? d.toolTip : "");
    action->setToolTip(description.isEmpty()
        ? action->text()
        : QStringLiteral("<b>%1</b><br>%2").arg(action->text().toHtmlEscaped(), description.toHtmlEscaped()));
    Plugins::ToolbarActionDescriptor row;
    row.commandId = d.commandId;
    return RegisterToolbar(manifest.id, row);
}

std::uint64_t EditorPluginHost::CreatePrimitiveEx(const Plugins::PrimitiveRequest& r)
{
    using Plugins::PrimitiveKind;
    auto* c = editorContext_();
    if (r.structSize < sizeof(Plugins::PrimitiveRequest) || !c || !c->HasActiveScene()) {
        return 0;
    }
    Scene& scene = *c->GetActiveScene();
    const Vec3 size(std::max(r.size[0], 0.01f), std::max(r.size[1], 0.01f), std::max(r.size[2], 0.01f));

    // On whatever is under the middle of the view, or the ground, or a few metres ahead.
    Vec3 base(0.0f, 0.0f, 0.0f);
    if (r.placeInView) {
        const EditorCamera& cam = c->GetCamera();
        const float yaw = cam.yawDeg * 3.14159265f / 180.0f;
        const float pitch = cam.pitchDeg * 3.14159265f / 180.0f;
        const Vec3 eye(cam.positionX, cam.positionY, cam.positionZ);
        const Vec3 forward = vnorm(Vec3(std::cos(pitch) * std::cos(yaw), std::sin(pitch), std::cos(pitch) * std::sin(yaw)));
        SceneAuthoring::SceneRaycastHit hit;
        if (SceneAuthoring::RaycastBounds(scene, Ray(eye, forward), hit) && hit.distance < 200.0f) {
            base = hit.point;
        } else if (forward.y < -0.01f && -eye.y / forward.y < 200.0f) {
            base = vadd(eye, vscale(forward, -eye.y / forward.y));
        } else {
            base = vadd(eye, vscale(forward, 6.0f));
            base.y = 0.0f;
        }
        const auto& snap = c->GetSnapSettings();
        const float step = snap.enableSnap && snap.translateSnap > 0.0f ? snap.translateSnap : 0.25f;
        base.x = std::round(base.x / step) * step;
        base.z = std::round(base.z / step) * step;
    }

    if (r.kind == PrimitiveKind::PointLight || r.kind == PrimitiveKind::Empty) {
        Entity e = scene.CreateEntity(r.name && *r.name ? r.name : r.kind == PrimitiveKind::PointLight ? "Point Light" : "Entity");
        e.GetComponent<TransformComponent>().position = base;
        if (r.kind == PrimitiveKind::PointLight) {
            e.AddComponent<LightComponent>();
        }
        c->SelectEntity(static_cast<entt::entity>(e));
        c->MarkDirty();
        sceneChanged_();
        return static_cast<std::uint64_t>(static_cast<std::uint32_t>(e)) + 1;
    }

    // Every primitive is a construction shape, so its size, segments, collision and mode live on the entity.
    ConstructionShapeComponent shape;
    shape.recipe = r.kind == PrimitiveKind::Sphere ? Construction::Recipe::Sphere
        : r.kind == PrimitiveKind::Plane ? Construction::Recipe::Plane
        : r.kind == PrimitiveKind::Cylinder ? Construction::Recipe::Cylinder : Construction::Recipe::Box;
    shape.box.width = size.x;
    shape.box.height = size.y;
    shape.box.depth = size.z;
    shape.collision = r.collision ? Construction::CollisionMode::Solid : Construction::CollisionMode::None;
    const bool subtract = shape.recipe == Construction::Recipe::Box && r.operation == Plugins::PrimitiveOperation::Subtract;
    shape.role = subtract ? "cutter" : shape.recipe == Construction::Recipe::Box ? "block" : Construction::RecipeName(shape.recipe);
    if (subtract) {
        // Centred on the surface under the view, so it cuts into what it lands on.
        base.y -= size.y * 0.5f;
    }
    shape.operation = Construction::Operation::Add;
    const std::string fallbackName = subtract ? "Subtract" : Construction::DisplayName(shape);
    Entity e = scene.CreateEntity(r.name && *r.name ? std::string(r.name) : fallbackName);
    e.GetComponent<TransformComponent>().position = base;
    e.AddComponent<ConstructionShapeComponent>(shape);
    Construction::ConstructionSystem::SetOperation(scene, e,
        subtract ? Construction::Operation::Subtract : Construction::Operation::Add);
    c->SelectEntity(static_cast<entt::entity>(e));
    c->MarkDirty();
    sceneChanged_();
    return static_cast<std::uint64_t>(static_cast<std::uint32_t>(e)) + 1;
}

bool EditorPluginHost::RegisterMaterialNode(const std::string& owner, const Plugins::MaterialNodeDescriptor& descriptor) {
    if (descriptor.structSize < sizeof(Plugins::MaterialNodeDescriptor) || !descriptor.typeName ||
        (descriptor.inputCount > 0 && !descriptor.inputs) || (descriptor.outputCount > 0 && !descriptor.outputs)) {
        return false;
    }
    auto text = [](const char* value) { return std::string(value ? value : ""); };
    auto pins = [&](const Plugins::MaterialNodePin* source, std::uint32_t count,
                    std::vector<MaterialEditor::CustomPinDefinition>& out) {
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto type = static_cast<std::uint32_t>(source[i].type);
            if (type < 1 || type > 4) {
                return false;
            }
            out.push_back({text(source[i].name), static_cast<MaterialEditor::ValueType>(type - 1), text(source[i].glsl)});
        }
        return true;
    };
    MaterialEditor::CustomNodeDefinition definition;
    definition.owner = owner;
    definition.typeName = text(descriptor.typeName);
    definition.displayName = text(descriptor.displayName);
    definition.category = text(descriptor.category);
    definition.tooltip = text(descriptor.tooltip);
    definition.functions = text(descriptor.glslFunctions);
    if (!pins(descriptor.inputs, descriptor.inputCount, definition.inputs) ||
        !pins(descriptor.outputs, descriptor.outputCount, definition.outputs)) {
        return false;
    }
    std::string error;
    if (!MaterialEditor::RegisterCustomNode(std::move(definition), error)) {
        EngineLog::Warn("Plugin " + owner + ": " + error);
        return false;
    }
    return true;
}

namespace {
// The engine's view of the level, as a plugin's level check sees it during one run.
class LevelCheckRun final : public Plugins::ILevelCheckRun {
public:
    LevelCheckRun(const Analysis::LevelCheckContext& context, std::vector<Analysis::LevelProblem>& problems)
        : context_(context), problems_(problems)
    {
        const Analysis::TraversalMetrics& m = context.metrics;
        metrics_.height = m.height;
        metrics_.radius = m.radius;
        metrics_.stepHeight = m.stepHeight;
        metrics_.maxSlopeDegrees = m.maxSlopeDegrees;
        metrics_.jumpHeight = m.jumpHeight;
        metrics_.walkSpeed = m.walkSpeed;
        metrics_.fromCharacters = m.fromControllers;
        Scene& scene = context.scene;
        for (auto entity : scene.GetRegistry().view<TagComponent>()) {
            if (scene.GetRegistry().all_of<ConstructionGeneratedComponent>(entity)) continue;
            const Vec3 p = Mat4::TransformPoint(scene.GetWorldTransform(Entity(entity, &scene)), Vec3(0.0f, 0.0f, 0.0f));
            const auto* script = scene.GetRegistry().try_get<LuaScriptComponent>(entity);
            entities_.push_back({static_cast<std::uint64_t>(static_cast<std::uint32_t>(entity)) + 1,
                                 scene.GetRegistry().get<TagComponent>(entity).tag, p,
                                 script ? script->scriptPath : std::string()});
        }
    }
    const Plugins::LevelMetrics& Metrics() const override { return metrics_; }
    bool Raycast(const float from[3], const float to[3], float hit[3]) const override
    {
        Vec3 point;
        if (!from || !to || !hit ||
            !Analysis::RaycastLevel(context_.geometry, Vec3(from[0], from[1], from[2]), Vec3(to[0], to[1], to[2]), point)) {
            return false;
        }
        hit[0] = point.x;
        hit[1] = point.y;
        hit[2] = point.z;
        return true;
    }
    bool WalkDistance(const float from[3], const float to[3], float* metres) const override
    {
        if (!from || !to) return false;
        const Analysis::WalkRoute route = Analysis::MeasureWalk(context_.navMesh, context_.metrics,
                                                                Vec3(from[0], from[1], from[2]), Vec3(to[0], to[1], to[2]));
        if (!route.complete) return false;
        if (metres) *metres = route.length;
        return true;
    }
    std::uint32_t EntityCount() const override { return static_cast<std::uint32_t>(entities_.size()); }
    bool GetEntity(std::uint32_t index, Plugins::LevelEntityInfo& out) const override
    {
        if (index >= entities_.size() || out.structSize < sizeof(Plugins::LevelEntityInfo)) return false;
        const Named& named = entities_[index];
        out.id = named.id;
        out.name = named.name.c_str();
        out.position[0] = named.position.x;
        out.position[1] = named.position.y;
        out.position[2] = named.position.z;
        out.script = named.script.empty() ? nullptr : named.script.c_str();
        return true;
    }
    bool ClosestWalkable(const float point[3], float out[3]) const override
    {
        Vec3 found;
        if (!point || !out || !context_.navMesh.ClosestPoint(Vec3(point[0], point[1], point[2]), found)) return false;
        out[0] = found.x;
        out[1] = found.y;
        out[2] = found.z;
        return true;
    }
    bool GetScriptValue(std::uint64_t entityId, const char* name, char* out, std::size_t outSize) const override
    {
        const auto entity = static_cast<entt::entity>(static_cast<std::uint32_t>(entityId - 1));
        const auto* script = entityId != 0 && name && out && outSize > 0 && context_.scene.GetRegistry().valid(entity)
            ? context_.scene.GetRegistry().try_get<LuaScriptComponent>(entity) : nullptr;
        const auto found = script ? script->variables.find(name) : decltype(script->variables)::const_iterator{};
        if (!script || found == script->variables.end()) return false;
        std::string text;
        if (const std::string* value = found->second.AsString()) {
            text = *value;
        } else if (const bool* flag = std::get_if<bool>(&found->second.value)) {
            text = *flag ? "true" : "false";
        } else if (const double* number = std::get_if<double>(&found->second.value)) {
            std::ostringstream stream;
            stream.imbue(std::locale::classic());
            stream << *number;
            text = stream.str();
        } else {
            return false;
        }
        if (text.size() + 1 > outSize) return false;
        std::memcpy(out, text.c_str(), text.size() + 1);
        return true;
    }
    void Report(const Plugins::LevelProblemDescriptor& problem) override
    {
        if (problem.structSize < sizeof(Plugins::LevelProblemDescriptor) || !problem.message) return;
        Analysis::LevelProblem out;
        out.check = problem.check ? problem.check : "";
        out.severity = problem.severity == Plugins::LevelProblemSeverity::Error ? Analysis::Severity::Error
            : problem.severity == Plugins::LevelProblemSeverity::Info ? Analysis::Severity::Info
                                                                      : Analysis::Severity::Warning;
        out.message = problem.message;
        out.position = Vec3(problem.position[0], problem.position[1], problem.position[2]);
        const auto entity = static_cast<entt::entity>(static_cast<std::uint32_t>(problem.entityId - 1));
        if (problem.entityId != 0 && context_.scene.GetRegistry().valid(entity)) out.entity = entity;
        problems_.push_back(std::move(out));
    }

private:
    struct Named {
        std::uint64_t id;
        std::string name;
        Vec3 position;
        std::string script;
    };
    const Analysis::LevelCheckContext& context_;
    std::vector<Analysis::LevelProblem>& problems_;
    Plugins::LevelMetrics metrics_;
    std::vector<Named> entities_;
};
} // namespace

bool EditorPluginHost::RegisterLevelCheck(const std::string& owner, const Plugins::LevelCheckDescriptor& descriptor) {
    if (descriptor.structSize < sizeof(Plugins::LevelCheckDescriptor) || !descriptor.id || !descriptor.run) {
        return false;
    }
    Analysis::LevelCheck check;
    check.owner = owner;
    check.id = descriptor.id;
    check.name = descriptor.displayName ? descriptor.displayName : descriptor.id;
    check.run = [run = descriptor.run, userData = descriptor.userData](const Analysis::LevelCheckContext& context,
                                                                       std::vector<Analysis::LevelProblem>& problems) {
        LevelCheckRun session(context, problems);
        run(session, userData);
    };
    std::string error;
    if (!Analysis::RegisterLevelCheck(std::move(check), error)) {
        EngineLog::Warn("Plugin " + owner + ": " + error);
        return false;
    }
    return true;
}

bool EditorPluginHost::RegisterAnimatableProperty(const std::string& owner, const Plugins::AnimatablePropertyDescriptor& d)
{
    if (d.structSize < sizeof(Plugins::AnimatablePropertyDescriptor) || !d.component || !*d.component || !d.path || !*d.path || !d.get ||
        !d.set || static_cast<std::uint32_t>(d.kind) > static_cast<std::uint32_t>(Plugins::AnimatableValueKind::Int)) {
        return false;
    }
    auto& registry = AnimatablePropertyRegistry::Instance();
    if (registry.Find(d.component, d.path)) return false; // never replace the engine's or another plugin's
    AnimatableProperty p;
    p.component = d.component;
    p.path = d.path;
    p.displayName = d.displayName ? d.displayName : d.path;
    p.kind = static_cast<AnimValueKind>(d.kind); // the same order as AnimValueKind up to Int
    p.unit = d.unit ? d.unit : "";
    p.hasRange = d.hasRange;
    p.minimum = d.minimum;
    p.maximum = d.maximum;
    const auto get = d.get;
    const auto set = d.set;
    void* user = d.userData;
    // ISceneService ids are the entity handle plus one.
    p.get = [get, user](Entity& e, AnimValue& v) { return get(user, static_cast<std::uint64_t>(static_cast<entt::entity>(e)) + 1, v.data()); };
    p.set = [set, user](Entity& e, const AnimValue& v) { return set(user, static_cast<std::uint64_t>(static_cast<entt::entity>(e)) + 1, v.data()); };
    if (!registry.Register(std::move(p))) return false;
    animatableProperties_.push_back({owner, std::string(d.component), std::string(d.path)});
    return true;
}

void EditorPluginHost::RemoveOwner(const std::string&o){for(auto i=animatableProperties_.begin();i!=animatableProperties_.end();){if(i->owner==o){AnimatablePropertyRegistry::Instance().Unregister(i->component,i->path);i=animatableProperties_.erase(i);}else++i;}MaterialEditor::UnregisterCustomNodes(o);Analysis::UnregisterLevelChecks(o);if(toolBridge_)toolBridge_->RemoveOwner(o);auto&docs=EditorAssetServices::Instance().Documents();for(const auto&doc:docs.ListAll())if(doc.kind==DocumentKind::Plugin)for(auto&a:assetTypes_)if(a->owner==o&&QString::fromStdString(a->extension).mid(1)==QFileInfo(QString::fromStdString(doc.portablePath)).suffix().toLower()){if(a->close)a->close(doc.portablePath.c_str(),a->userData);docs.Unregister(doc.portablePath);break;}for(auto i=headerButtons_.begin();i!=headerButtons_.end();)if((*i)->owner==o){delete (*i)->button.data();i=headerButtons_.erase(i);}else++i;for(auto i=panels_.begin();i!=panels_.end();)if(*i&&(*i)->property("hpPluginOwner").toString()==QString::fromStdString(o)){delete *i;i=panels_.erase(i);}else++i;for(auto i=commands_.begin();i!=commands_.end();)if((*i)->owner==o){delete(*i)->action;i=commands_.erase(i);}else++i;std::erase_if(assetTypes_,[&](auto&x){return x->owner==o;});std::erase_if(importers_,[&](auto&x){return x->owner==o;});std::erase_if(contextActions_,[&](auto&x){return x->owner==o;});std::erase_if(settings_,[&](auto&x){return x->owner==o;});}

} // namespace Hephaestus::QtEditor
#endif
