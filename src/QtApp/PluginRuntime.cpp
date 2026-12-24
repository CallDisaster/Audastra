#include "PluginRuntime.h"
#include "PluginUndoMark.h"

#include "EditorPlugins.h"
#include "EditorProject.h"
#include "LiveEditorTools.h"
#include "PluginPanelView.h"
#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Plugins/CoreSlots.h"
#include "War3MapCore/Plugins/EventBus.h"
#include "War3MapCore/Plugins/HookChain.h"
#include "War3MapCore/Plugins/PluginApi.generated.h"
#include "War3MapCore/Plugins/PluginConsent.h"
#include "War3MapCore/Plugins/PluginDescription.h"
#include "War3MapCore/Plugins/PluginLoad.h"
#include "War3MapCore/Plugins/PluginLuaHost.h"
#include "War3MapCore/Plugins/PluginToolPaths.h"
#include "War3MapCore/Plugins/OwnedMembers.h"
#include "War3MapCore/Plugins/SelectionBroadcast.h"
#include "War3MapCore/Services/CommandRegistry.h"
#include "McpServer.h"
#include "SlotMenus.h"
#include "WorldPickBroker.h"

#include <optional>
#include <string_view>

#include <QAction>
#include <QDateTime>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMainWindow>
#include <QMenu>
#include <QSettings>
#include <QStringList>
#include <QTimer>
#include <QUndoCommand>
#include <QUndoStack>

#include <algorithm>

namespace War3Map::QtApp {
namespace {

// 交给插件的工具结果里，已知会带本机路径的字段（PluginToolPaths.h）里的绝对路径只留文件名：插件可能把结果写进地图
// （字符串、触发器），地图公开后会带出作者的用户名和目录。别的字段原样给，地图里本来以“C:\”开头的文字不会被改。
QJsonValue StripPathAt(const QJsonValue& value, QStringView field) {
    const auto dot = field.indexOf(u'.');
    const auto head = dot < 0 ? field : field.left(dot);
    const auto rest = dot < 0 ? QStringView{} : field.mid(dot + 1);
    const bool each = head.endsWith(u"[]");
    const auto key = (each ? head.chopped(2) : head).toString();
    if (!value.isObject() || !value.toObject().contains(key)) return value;
    auto object = value.toObject();
    const auto strip = [&](const QJsonValue& item) -> QJsonValue {
        if (!rest.isEmpty()) return StripPathAt(item, rest);
        if (!item.isString()) return item;
        static const QRegularExpression absolute(QStringLiteral(R"(^(?:[A-Za-z]:[\\/]|[\\/]{2}))"));
        const auto text = item.toString();
        return absolute.match(text).hasMatch() ? QJsonValue(QFileInfo(text).fileName()) : item;
    };
    if (each) {
        if (!object.value(key).isArray()) return value;
        QJsonArray items;
        for (const auto& item : object.value(key).toArray()) items.append(strip(item));
        object.insert(key, items);
    } else {
        object.insert(key, strip(object.value(key)));
    }
    return object;
}

QJsonObject StripLocalPaths(std::string_view tool, QJsonObject result) {
    for (const auto& field : Plugins::PluginToolPathFields())
        if (field.tool == tool)
            result = StripPathAt(result, QString::fromUtf8(field.field.data(), static_cast<qsizetype>(field.field.size()))).toObject();
    return result;
}

using Plugins::PluginLogLevel;

QString Text(std::string_view value) { return QString::fromUtf8(value.data(), static_cast<qsizetype>(value.size())); }

std::string Compact(const QJsonValue& value) {
    if (value.isObject()) return QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact).toStdString();
    if (value.isArray()) return QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact).toStdString();
    // 标量：包一层再剥掉，得到 JSON 文本。
    const auto wrapped = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return wrapped.mid(1, wrapped.size() - 2).toStdString();
}

QJsonObject EventPayload(const Plugins::Event& event) {
    QJsonObject payload{{"event", Text(event.id)}, {"sequence", static_cast<qint64>(event.sequence)}};
    for (const auto& field : event.fields) {
        const auto name = Text(field.name);
        std::visit([&](const auto& value) {
            using Value = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<Value, std::string>) payload.insert(name, Text(value));
            else if constexpr (std::is_same_v<Value, std::int64_t>) payload.insert(name, static_cast<qint64>(value));
            else if constexpr (std::is_same_v<Value, bool>) payload.insert(name, value);
            else {
                QJsonArray list;
                for (const auto& item : value) list.append(Text(item));
                payload.insert(name, list);
            }
        }, field.value);
    }
    return payload;
}

bool Has(const std::vector<Plugins::PluginPermission>& permissions, Plugins::PluginPermission permission) {
    return std::find(permissions.begin(), permissions.end(), permission) != permissions.end();
}

// 插件名单（tools.json）里这个工具的档位；不在名单里为空。
std::optional<std::string_view> PluginToolTier(std::string_view name) {
    for (const auto& tool : Plugins::Api::kPluginTools)
        if (tool.name == name) return tool.tier;
    return std::nullopt;
}

// 插件管理类工具（列插件、删插件数据、改授权）不对插件开放：名单里也不能出现。
bool ManagementTool(const QString& name) {
    return name.startsWith(QLatin1String("plugin")) || name.startsWith(QLatin1String("editor_plugin"));
}

Plugins::NotificationLevel NotificationLevelOf(PluginLogLevel level) {
    switch (level) {
    case PluginLogLevel::Warning: return Plugins::NotificationLevel::Warning;
    case PluginLogLevel::Error: return Plugins::NotificationLevel::Error;
    case PluginLogLevel::Info: return Plugins::NotificationLevel::Info;
    }
    return Plugins::NotificationLevel::Info;
}

} // namespace

struct PluginRuntime::Plugin {
    QString id, name;
    Plugins::PluginRecord record;
    std::unique_ptr<Plugins::PluginLuaHost> host;
    std::vector<Plugins::PluginPermission> permissions;
    QHash<QString, QPointer<QDockWidget>> docks;
    QHash<QString, QPointer<PluginPanelView>> views;
    std::vector<Plugins::EventBus::Subscription> subscriptions;
    std::vector<std::string> commands;
    std::optional<Plugins::PluginMapSettingsEntry> mapSettings;  // 清单声明了 mapSettings 时，加载前校验过的描述
    std::shared_ptr<const Plugins::PluginSavePackage> savePackage;  // 保存时要跑的检查和脚本段；没有时为空
    bool installed = false;  // 官方插件包（R5）：地图设置、资源检查、在场与否由启动登记的插件包管，不算第三方插件
    bool dataOnly = false;   // 入口没开：只跑数据通路，不登记操作、面板、菜单、Agent 工具和 hook
};

PluginRuntime::PluginRuntime(Context context, QObject* parent) : QObject(parent), context_(std::move(context)) {
    // 插件页改了插件设置：重画这个插件的面板。
    SetPluginSettingChangedHandler([this](const QString& pluginId) {
        for (auto& plugin : plugins_)
            if (plugin->id == pluginId) RedrawPanels(*plugin);
    });
}

PluginRuntime::~PluginRuntime() {
    SetPluginSettingChangedHandler({});
    for (auto& plugin : plugins_) {
        if (context_.events) context_.events->RemovePlugin(plugin->id.toStdString());
        if (context_.menus) context_.menus->RemovePlugin(plugin->id.toStdString());
        if (context_.commands)
            for (const auto& command : plugin->commands) (void)context_.commands->Remove(command);
    }
}

QList<PluginRuntime::PluginStatus> PluginRuntime::Statuses() const {
    QList<PluginStatus> statuses;
    for (const auto& plugin : plugins_) {
        bool loaded = false;
        const auto text = PluginLoadStatus(plugin->id, &loaded);
        statuses.push_back({plugin->id, loaded, text});
    }
    return statuses;
}

void PluginRuntime::Log(const QString& pluginId, const QString& level, const QString& text) {
    const auto path = PluginLogPath(pluginId);
    if (path.isEmpty()) return;
    // 与插件页“查看日志”同一个文件、同一个写法（Core 的 AppendPluginLog 管上限和换份）。
    (void)Plugins::AppendPluginLog(std::filesystem::path(path.toStdWString()), (level + QLatin1Char(' ') + text).toStdString());
}

LiveEditorTools& PluginRuntime::Tools() {
    if (!tools_) {
        tools_ = std::make_unique<LiveEditorTools>(*context_.project);
        if (context_.beforeWrite) tools_->SetBeforeWrite(context_.beforeWrite);
        // 工具改了文档（不一定经撤销栈），执行完让界面刷新。
        connect(tools_.get(), &LiveEditorTools::Changed, this, [this]() { toolsChanged_ = true; });
    }
    return *tools_;
}

void PluginRuntime::Load(const std::vector<Plugins::PluginRecord>& records) {
    QSettings settings;
    for (const auto& record : records) {
        if (!Plugins::IsLoadableLuaPlugin(record)) continue;
        const auto id = Text(record.id);
        // 官方插件包不经确认（安装清单核对过），没有授权记录；第三方插件按用户确认时的授权。
        const bool installed = record.location == Plugins::PluginLocation::Installed;
        const auto grant = installed ? std::optional<Plugins::PluginGrant>{}
            : Plugins::DecodePluginGrant(settings.value(Text(Plugins::PluginGrantSettingsKey(record.id))).toString().toStdString());
        auto prepared = Plugins::PreparePluginLoad(record, grant ? &*grant : nullptr);
        const auto fail = [&](const std::vector<Diagnostic>& diagnostics) {
            const auto message = diagnostics.empty() ? tr("插件没有加载。") : Text(diagnostics.front().message);
            SetPluginLoadStatus(id, false, message);
            Log(id, QStringLiteral("error"), tr("加载失败：") + message);
            War3Map::RunLog::Warning("插件", record.id + " 没有加载：" + message.toStdString());
            if (context_.notify) {
                Plugins::NotificationPost post;
                post.source = "plugin:" + record.id;
                post.key = "plugin.load";
                post.level = Plugins::NotificationLevel::Warning;
                post.title = tr("插件“%1”没有加载").arg(Text(record.name)).toStdString();
                post.text = message.toStdString();
                post.actions = {{"settings.application", tr("打开插件页").toStdString()}};
                context_.notify(post);
            }
        };
        if (!prepared.Succeeded() || !prepared.value) { fail(prepared.diagnostics); continue; }

        auto plugin = std::make_unique<Plugin>();
        plugin->id = id;
        plugin->name = Text(record.name);
        plugin->record = record;
        plugin->permissions = prepared.value->manifest.permissions;
        plugin->installed = installed;
        plugin->dataOnly = Plugins::PluginLuaDataOnly(record);
        Plugin* raw = plugin.get();

        // 地图设置描述从核对过的快照里取（不再读磁盘）；不合法时不加载这个插件，不用半份描述。
        // 官方插件包的地图设置由启动登记的插件包管（快照里只有 Lua 文件），这里不看。
        if (const auto& declared = prepared.value->manifest.contributes.mapSettings; !installed && !declared.empty()) {
            const auto found = prepared.value->files.find(declared.front().schema);
            if (found == prepared.value->files.end()) {
                fail({Diagnostic{DiagnosticSeverity::Error, "Plugins", "PLUGIN_PACKAGE_FILE_MISSING",
                    "清单声明的地图设置描述 " + declared.front().schema + " 不在插件目录里。", std::nullopt}});
                continue;
            }
            auto schema = Plugins::ParsePluginMapSettingsSchema(record.id, found->second, false);
            if (!schema.Succeeded() || !schema.value) { fail(schema.diagnostics); continue; }
            plugin->mapSettings = Plugins::PluginMapSettingsEntry{record.id, declared.front().title,
                Plugins::MapSettingsMemberPath(record.id, declared.front()), std::move(*schema.value)};
        }

        if (const auto& contributes = prepared.value->manifest.contributes;
            !installed && Has(plugin->permissions, Plugins::PluginPermission::MapSave)
            && (!contributes.saveValidators.empty() || !contributes.scriptSections.empty()))
            plugin->savePackage = std::make_shared<const Plugins::PluginSavePackage>(
                Plugins::PluginSavePackage{prepared.value->manifest, prepared.value->files});

        Plugins::PluginLuaLoad load;
        load.manifest = std::move(prepared.value->manifest);
        load.files = std::move(prepared.value->files);
        load.services.log = [this, id](PluginLogLevel level, std::string_view text) {
            Log(id, Text(Plugins::PluginLogLevelName(level)), Text(text));
        };
        load.services.notify = [this, raw](PluginLogLevel level, std::string_view title, std::string_view text) {
            if (!context_.notify) return;
            Plugins::NotificationPost post;
            post.source = "plugin:" + raw->id.toStdString();
            post.key = "plugin.notify." + std::string(title);
            post.level = NotificationLevelOf(level);
            post.title = (raw->name + QStringLiteral("：") + Text(title)).toStdString();
            post.text = std::string(text);
            context_.notify(post);
        };
        load.services.worldMarkersSet = [this, raw](std::string_view json) -> Status {
            if (!context_.worldMarkers) return Status::Failure("Plugins", "PLUGIN_WORLD_MARKERS_UNAVAILABLE", "没有世界页，不能画标记。");
            auto markers = Plugins::ParseWorldMarkers(json);
            if (!markers.Succeeded() || !markers.value) return {std::move(markers.diagnostics)};
            context_.worldMarkers(raw->id, std::move(*markers.value));
            return Status::Ok();
        };
        load.services.settingGet = [](std::string_view key) -> std::optional<std::string> {
            const auto value = QSettings().value(Text(key));
            if (!value.isValid()) return std::nullopt;
            return value.toString().toStdString();
        };
        load.services.settingSet = [](std::string_view key, std::string_view value) {
            if (Plugins::IsProtectedPluginSettingsKey(key))
                return Status::Failure("Plugins", "PLUGIN_SETTINGS_KEY_PROTECTED", "插件不能写这个设置。");
            QSettings settings;
            if (value == "null") settings.remove(Text(key));
            else settings.setValue(Text(key), Text(value));
            return Status::Ok();
        };
        load.services.selection = [this]() {
            QJsonObject selection;
            if (context_.selection)
                for (const auto& record : context_.selection->All()) {
                    QJsonArray ids;
                    for (const auto& item : record.ids) ids.append(Text(item));
                    selection.insert(Text(record.module), QJsonObject{{"kind", Text(record.kind)}, {"container", Text(record.container)},
                        {"ids", ids}, {"count", static_cast<qint64>(record.count ? record.count : record.ids.size())}});
                }
            return QJsonDocument(selection).toJson(QJsonDocument::Compact).toStdString();
        };
        if (raw->mapSettings) {
            // 插件自己的地图设置：直接走工程的通用读写（与地图设置页、map_plugin_settings_* 同一条路），只认这个插件的 id。
            load.services.mapSettingsGet = [this, raw]() -> Result<std::string> {
                if (!Has(raw->permissions, Plugins::PluginPermission::MapRead) && !Has(raw->permissions, Plugins::PluginPermission::MapEdit))
                    return Result<std::string>::Failure("Plugins", "PLUGIN_MAP_SETTINGS_DENIED", "插件清单没有申请 map.read 权限。");
                if (!context_.project) return Result<std::string>::Failure("Plugins", "PLUGIN_MAP_SETTINGS_DENIED", "没有打开的地图。");
                auto view = context_.project->QueryPluginMapSettings(raw->id.toStdString());
                if (!view.Succeeded() || !view.value) return {std::nullopt, view.diagnostics};
                return Result<std::string>::Success(std::move(view.value->value));
            };
            load.services.mapSettingsSet = [this, raw](std::string_view value) -> Status {
                const auto denied = [](const std::string& why) {
                    return Status::Failure("Plugins", "PLUGIN_MAP_SETTINGS_DENIED", "插件不能改地图设置：" + why);
                };
                if (!Has(raw->permissions, Plugins::PluginPermission::MapEdit)) return denied("插件清单没有申请 map.edit 权限。");
                if (writeDepth_ == 0) return denied("只有操作和插件提供的 Agent 工具里能改地图，事件处理、面板绘制和 poll 里只能读。");
                if (caller_ && (caller_->readOnly || !caller_->policy.allowEdit))
                    return denied(caller_->readOnly ? "这个 Agent 工具声明为只读（query）。" : "调用方（助手或外部 MCP）现在不允许改地图。");
                if (!context_.project) return denied("没有打开的地图。");
                if (context_.beforeWrite && !context_.beforeWrite()) return denied("编辑器正在提交别的修改。");
                return context_.project->EditPluginMapSettings(raw->id.toStdString(), value);
            };
        }
        load.services.callTool = [this, raw](std::string_view toolName, std::string_view arguments) -> Result<std::string> {
            const auto name = Text(toolName);
            const bool read = Has(raw->permissions, Plugins::PluginPermission::MapRead);
            const bool edit = Has(raw->permissions, Plugins::PluginPermission::MapEdit);
            const auto denied = [&](const std::string& why) {
                return Result<std::string>::Failure("Plugins", "PLUGIN_TOOL_DENIED", "插件不能调用工具 " + name.toStdString() + "：" + why);
            };
            // 只有 sdk/plugins/api/tools.json 里登记的工具对插件开放（读地图、改地图两档）。
            const auto tier = PluginToolTier(toolName);
            if (!tier || ManagementTool(name)) return denied("本版不对插件开放。");
            const bool needsEdit = *tier == "map.edit";
            if (needsEdit ? !edit : !(read || edit))
                return denied(needsEdit ? "插件清单没有申请 map.edit 权限。" : "插件清单没有申请 map.read 权限。");
            // 改地图只在操作和插件 Agent 工具里：那里有撤销标注、失败撤回和界面刷新。事件、面板 draw、poll 里只能读。
            if (needsEdit && writeDepth_ == 0) return denied("只有操作和插件提供的 Agent 工具里能改地图，事件处理、面板绘制和 poll 里只能读。");
            // 经助手或外部 MCP 调到插件的 Agent 工具时，插件再调的工具受调用方当时的权限约束：
            // 只读的插件工具里不能改地图，助手关掉的编辑档和单个工具在这里同样关着。
            if (caller_) {
                if (needsEdit && (caller_->readOnly || !caller_->policy.allowEdit))
                    return denied(caller_->readOnly ? "这个 Agent 工具声明为只读（query）。" : "调用方（助手或外部 MCP）现在不允许改地图。");
                if (caller_->policy.disabledTools.contains(name)) return denied("调用方（助手或外部 MCP）关掉了这个工具。");
            }
            // 名单和编辑器实际登记的档位对不上时拒绝，不按名单放宽。
            const auto registered = Tools().Server().ToolPermissionOf(name);
            if (!registered || *registered != (needsEdit ? Mcp::ToolPermission::Edit : Mcp::ToolPermission::Query))
                return denied("工具的档位和插件名单不一致。");
            Mcp::ToolPolicy policy;
            policy.allowQuery = read || edit;
            policy.allowEdit = edit;
            policy.allowSave = false;
            policy.allowExternal = false;
            auto& tools = Tools();
            tools.SetPolicy(policy);
            const auto document = QJsonDocument::fromJson(QByteArray(arguments.data(), static_cast<qsizetype>(arguments.size())));
            const auto result = tools.Invoke(name, document.isObject() ? document.object() : QJsonObject{});
            if (result.value(QLatin1String("ok")) == QJsonValue(false)) {
                const auto first = result.value(QLatin1String("diagnostics")).toArray().first().toObject();
                return Result<std::string>::Failure("Plugins", first.value(QLatin1String("code")).toString(QStringLiteral("PLUGIN_TOOL_FAILED")).toStdString(),
                    first.value(QLatin1String("message")).toString(tr("工具执行失败。")).toStdString());
            }
            return Result<std::string>::Success(QJsonDocument(StripLocalPaths(toolName, result)).toJson(QJsonDocument::Compact).toStdString());
        };
        auto loaded = Plugins::PluginLuaHost::Load(std::move(load));
        if (!loaded.Succeeded() || !loaded.value) { fail(loaded.diagnostics); continue; }
        plugin->host = std::move(*loaded.value);
        plugins_.push_back(std::move(plugin));
        if (raw->dataOnly) {
            // 入口没开（作者关了、安全模式、崩溃后挂起）：Lua 照常跑数据通路，界面入口和 hook 一个都不登记。
            SetPluginLoadStatus(id, true, tr("只跑数据通路（入口没开）"));
            War3Map::RunLog::Info("插件", record.id + " 只跑数据通路");
            continue;
        }
        Activate(*raw);
        const int hooks = RegisterHooks(*raw);
        auto status = tr("已加载：%1 个操作、%2 个面板").arg(raw->host->Operators().size()).arg(raw->host->Panels().size());
        if (hooks > 0) status += tr("、%1 处 hook").arg(hooks);
        // 保存检查和脚本段要 map.save：没申请时不运行，写进说明，免得作者以为它们生效了。
        const auto& contributes = raw->host->Manifest().contributes;
        if (raw->savePackage) {
            if (const auto count = contributes.saveValidators.size()) status += tr("、%1 个保存检查").arg(count);
            if (const auto count = contributes.scriptSections.size()) status += tr("、%1 个脚本段").arg(count);
        } else if (!installed && (!contributes.saveValidators.empty() || !contributes.scriptSections.empty())) {
            status += tr("；清单没有申请 map.save，保存检查和脚本段不运行");
            Log(id, QStringLiteral("warning"), tr("清单没有申请 map.save 权限，保存检查和脚本段不运行。"));
        }
        SetPluginLoadStatus(id, true, status);
        SetPluginSettingsLayout(id, Text(raw->host->SettingsLayout()));
        War3Map::RunLog::Info("插件", record.id + " 已加载");
    }
}

int PluginRuntime::RegisterHooks(Plugin& plugin) {
    const auto& manifest = plugin.host->Manifest();
    // 官方插件包的 hook 由编辑器按包的清单登记原生实现（MainWindow::RegisterFirstPartyMapTestHooks），这里不重复挂。
    if (!manifest.unsafe || plugin.installed) return 0;
    const auto pluginId = plugin.id.toStdString();
    int registered = 0;
    for (const auto& hook : manifest.unsafe->hooks) {
        const auto refuse = [&](const QString& why) {
            Log(plugin.id, QStringLiteral("warning"), tr("hook %1 没有挂上：%2").arg(Text(hook.target), why));
        };
        if (const auto open = Plugins::CheckHookDeclaration(hook, pluginId); !open.Succeeded()) {
            refuse(Text(open.diagnostics.front().message));
            continue;
        }
        if (hook.handler.empty() || !plugin.host->HasHandler(hook.handler)) {
            refuse(tr("main.lua 的返回表里没有处理函数“%1”。").arg(Text(hook.handler)));
            continue;
        }
        if (hook.target != "mapTest.prepare" || !context_.mapTestPrepare) {
            refuse(tr("这一版编辑器还没有接上这个挂点。"));
            continue;
        }
        // 调用前的 hook：拿到 {interactive, prepare_only, lua_map, match}，返回 {environment: {键: 值}, note: 文字}（都可省）。
        // 环境变量由宿主按前缀和 game.env 权限核对（GuardMapTestPrepareStep）。
        Plugin* raw = &plugin;
        const auto handler = hook.handler;
        auto step = [this, raw, handler, pluginId](MapTestPrepareContext& context) -> Status {
            const auto failed = [&](const std::string& why) {
                Log(raw->id, QStringLiteral("error"), tr("测试准备的 hook 出错：") + Text(why));
                return Status::Failure("plugin:" + pluginId, "PLUGIN_HOOK_FAILED", "插件“" + raw->name.toStdString() + "”在测试准备时出错：" + why);
            };
            if (raw->host->Busy()) return failed("插件正在执行别的调用。");
            const QJsonObject request{{"interactive", context.interactive}, {"prepare_only", context.prepareOnly}, {"lua_map", context.luaMap}, {"match", context.match}};
            auto called = raw->host->CallHandler(handler, Compact(request));
            if (!called.Succeeded() || !called.value)
                return failed(called.diagnostics.empty() ? std::string("没有返回结果。") : called.diagnostics.front().message);
            if (*called.value == "null") return Status::Ok();
            const auto document = QJsonDocument::fromJson(QByteArray::fromStdString(*called.value));
            if (!document.isObject()) return failed("返回值要是表（environment、note），或者不返回。");
            const auto result = document.object();
            const auto environment = result.value(QStringLiteral("environment"));
            if (!environment.isUndefined() && !environment.isObject()) return failed("environment 要是“键 = 值”的表。");
            const auto variables = environment.toObject();
            if (variables.size() > 32) return failed("environment 最多 32 项。");
            for (auto item = variables.begin(); item != variables.end(); ++item) {
                if (!item.value().isString() || item.key().size() > 128 || item.value().toString().size() > 4096)
                    return failed("environment 的键最长 128 个字符，值要是字符串、最长 4096 个字符。");
                context.environment.emplace_back(item.key().toStdWString(), item.value().toString().toStdWString());
            }
            const auto note = result.value(QStringLiteral("note"));
            if (!note.isUndefined() && (!note.isString() || note.toString().size() > 200)) return failed("note 要是不超过 200 个字符的文字。");
            if (note.isString() && !note.toString().isEmpty())
                context.statusNotes.push_back((raw->name + QStringLiteral("：") + note.toString()).toStdString());
            return Status::Ok();
        };
        const auto problem = [this, raw](std::string code, std::string message) {
            Log(raw->id, QStringLiteral("warning"), Text(message));
            if (context_.problem) context_.problem(Text(code), Text(message));
        };
        const bool gameEnv = Has(plugin.permissions, Plugins::PluginPermission::GameEnv);
        const auto added = context_.mapTestPrepare->AddStep({pluginId, hook.target, hook.reason, hook.mode, hook.priority},
            GuardMapTestPrepareStep(pluginId, gameEnv, std::move(step), problem));
        if (!added.Succeeded()) {
            refuse(Text(added.diagnostics.front().message));
            continue;
        }
        Log(plugin.id, QStringLiteral("info"), tr("挂上 hook：%1（%2）").arg(Text(hook.target), Text(Plugins::PluginHookModeName(hook.mode))));
        ++registered;
    }
    return registered;
}

std::vector<std::string> PluginRuntime::LoadedPluginIds() const {
    std::vector<std::string> ids;
    for (const auto& plugin : plugins_) if (!plugin->installed) ids.push_back(plugin->id.toStdString());
    return ids;
}

std::vector<std::string> PluginRuntime::LoadedOfficialLuaIds() const {
    std::vector<std::string> ids;
    for (const auto& plugin : plugins_) if (plugin->installed) ids.push_back(plugin->id.toStdString());
    return ids;
}

Plugins::PluginMapSettingsEntries PluginRuntime::LoadedMapSettings() const {
    Plugins::PluginMapSettingsEntries entries;
    for (const auto& plugin : plugins_) if (plugin->mapSettings && !plugin->installed) entries.push_back(*plugin->mapSettings);
    return entries;
}

Plugins::PluginSavePackages PluginRuntime::LoadedSavePackages() const {
    Plugins::PluginSavePackages packages;
    for (const auto& plugin : plugins_)
        if (plugin->savePackage) packages.push_back(plugin->savePackage);
    return packages;
}

std::vector<Plugins::PluginAssetCheck> PluginRuntime::LoadedAssetChecks() const {
    std::vector<Plugins::PluginAssetCheck> checks;
    for (const auto& plugin : plugins_)
        if (plugin->host && !plugin->installed)
            for (const auto& check : plugin->host->Manifest().contributes.assetChecks) checks.push_back({plugin->id.toStdString(), check});
    return checks;
}

void PluginRuntime::Activate(Plugin& plugin) {
    auto& host = *plugin.host;
    const auto pluginId = plugin.id.toStdString();
    // 操作：命令面板（命令 id 为 <插件 id>.<操作 id>），以及它登记的菜单位置。
    for (const auto& op : host.Operators()) {
        const auto opId = Text(op.id);
        const auto commandId = pluginId + "." + op.id;
        if (context_.commands) {
            Services::CommandDefinition command;
            command.id = commandId;
            command.title = op.title;
            command.group = plugin.name.toStdString();
            command.shortcut = op.shortcut;
            command.keywords = op.description;
            command.source = pluginId;
            Plugin* raw = &plugin;
            const bool hasPoll = op.hasPoll;
            command.availability = [raw, opId, hasPoll]() -> Services::CommandAvailability {
                if (!hasPoll) return {};
                if (raw->host->Busy()) return {false, "插件正在执行"};
                const auto polled = raw->host->PollOperator(opId.toStdString(), R"({"source":"commands"})");
                if (polled.value && *polled.value) return {};
                return {false, polled.diagnostics.empty() ? std::string("现在不能用") : polled.diagnostics.front().message};
            };
            command.execute = [this, raw, opId]() -> Services::CommandExecution {
                ExecuteOperator(*raw, opId, QJsonObject{{"source", "commands"}});
                return {};
            };
            std::string error;
            if (context_.commands->Register(std::move(command), &error)) plugin.commands.push_back(commandId);
            else Log(plugin.id, QStringLiteral("warning"), tr("命令 %1 没有登记：%2").arg(Text(commandId), Text(error)));
        }
        if (!context_.menus) continue;
        for (const auto& placement : op.placements) {
            const auto* slot = context_.menus->Registry().Find(placement.slot);
            const bool toolbar = slot && slot->record.kind == Plugins::SlotKind::Toolbar;
            if (!slot || !slot->record.open || (!toolbar && slot->record.kind != Plugins::SlotKind::Menu
                    && slot->record.kind != Plugins::SlotKind::ContextMenu)) {
                Log(plugin.id, QStringLiteral("warning"), tr("操作 %1 放不进 %2：这个位置不存在或不对插件开放。").arg(opId, Text(placement.slot)));
                continue;
            }
            auto group = placement.group;
            if (toolbar) {
                // 按钮条上插件只有自己的一组，不插到内置按钮中间。
                const std::string own(placement.slot == Plugins::UiSlotName(Plugins::UiSlot::WorldToolbar)
                    ? Plugins::SlotGroup::kBarWorldExtensions : Plugins::SlotGroup::kBarPlugins);
                if (!group.empty() && group != own) {
                    Log(plugin.id, QStringLiteral("warning"), tr("操作 %1 放不进 %2：按钮条上的分组只能写 %3 或不写。")
                        .arg(opId, Text(placement.slot), Text(own)));
                    continue;
                }
                group = own;
            }
            if (group.empty() && !slot->record.groups.empty()) group = slot->record.groups.back();
            Plugins::SlotItem describe;
            describe.title = op.title;
            describe.command = commandId;
            describe.objectName = "plugin_" + pluginId + "_" + op.id;
            Plugin* raw = &plugin;
            const auto slotId = Text(placement.slot);
            const bool hasPoll = op.hasPoll;
            const auto title = Text(op.title);
            const auto objectName = Text(describe.objectName);
            const auto from = [slotId](const QtPlugins::SlotContext& slotContext, const QString& source) {
                auto context = QJsonObject::fromVariantMap(slotContext);
                context.insert(QStringLiteral("source"), source);
                context.insert(QStringLiteral("slot"), slotId);
                return context;
            };
            const auto status = toolbar ? context_.menus->AddButton(placement.slot, group, placement.order, op.id,
                {title, op.description.empty() ? tr("%1（插件 %2）").arg(title, plugin.name) : Text(op.description), objectName,
                    [this, raw, opId, hasPoll, title, from](const QtPlugins::SlotContext& slotContext) {
                        const auto context = from(slotContext, QStringLiteral("toolbar"));
                        if (raw->host->Busy()) return;
                        // 按钮一直在条上，点了才问能不能用。
                        if (!OperatorAvailable(*raw, opId, hasPoll, context)) {
                            NotifyOperator(*raw, opId, Plugins::NotificationLevel::Info, title, tr("现在不能用。"));
                            return;
                        }
                        QTimer::singleShot(0, this, [this, raw, opId, context]() { ExecuteOperator(*raw, opId, context); });
                    }}, describe, pluginId)
                : context_.menus->AddBuilder(placement.slot, group, placement.order, op.id,
                [this, raw, opId, hasPoll, title, objectName, from](QMenu& menu, const QtPlugins::SlotContext& slotContext) {
                    const auto context = from(slotContext, QStringLiteral("menu"));
                    if (!OperatorAvailable(*raw, opId, hasPoll, context)) return;
                    auto* action = menu.addAction(title);
                    action->setObjectName(objectName);
                    QObject::connect(action, &QAction::triggered, this, [this, raw, opId, context]() {
                        // 等菜单关掉、弹出它的模块回到常态再执行。
                        QTimer::singleShot(0, this, [this, raw, opId, context]() { ExecuteOperator(*raw, opId, context); });
                    });
                },
                describe, pluginId);
            if (!status.Succeeded())
                Log(plugin.id, QStringLiteral("warning"), tr("操作 %1 放不进 %2：%3").arg(opId, slotId,
                    status.diagnostics.empty() ? QString() : Text(status.diagnostics.front().message)));
        }
    }
    // 面板：外壳的停靠窗。
    for (const auto& panel : host.Panels()) {
        const auto panelId = Text(panel.id);
        // 开放外壳（panels.shell）和世界页（world.dock，只有左右两侧）的停靠区；声明放在触发器、物体页的面板放在外壳，日志里写明。
        const bool world = panel.host == "world" && static_cast<bool>(context_.worldDock);
        if (panel.host != "shell" && !world)
            Log(plugin.id, QStringLiteral("warning"), tr("面板 %1 声明放在 %2，本版这类插件面板放在编辑器右侧或底部的停靠区。")
                .arg(panelId, Text(panel.host)));
        if (world && panel.side == "bottom")
            Log(plugin.id, QStringLiteral("warning"), tr("世界页的面板只能停在左右两侧，面板 %1 放在右侧。").arg(panelId));
        auto* dock = new QDockWidget(Text(panel.title), context_.window);
        dock->setObjectName(QStringLiteral("pluginPanel_%1_%2").arg(plugin.id, panelId));
        Plugin* raw = &plugin;
        const auto pluginKey = pluginId;
        // 面板上的 prop 与设置页同一份值：没设过时先用设置描述里的默认值，再用 prop 自己写的 default。
        auto* view = new PluginPanelView([pluginKey, raw](const QString& key) {
            auto value = PluginPanelView::ReadPluginSetting(pluginKey, key);
            if (!value.isUndefined() && !value.isNull()) return value;
            if (const auto* fallback = raw->host ? raw->host->SettingDefault(key.toStdString()) : nullptr) {
                const auto wrapped = QJsonDocument::fromJson("[" + QByteArray::fromStdString(*fallback) + "]");
                if (wrapped.isArray() && wrapped.array().size() == 1) return wrapped.array().at(0);
            }
            return value;
        }, dock);
        view->setObjectName(QStringLiteral("pluginPanelView_%1_%2").arg(plugin.id, panelId));
        dock->setWidget(view);
        // 面板控件的信号里不当场执行、不当场重画：等信号返回、事件循环再转一圈。
        connect(view, &PluginPanelView::OperatorRequested, this, [this, raw](const QString& op, const QJsonValue& args) {
            QJsonObject context{{"source", "panel"}};
            if (!args.isUndefined() && !args.isNull()) context.insert(QStringLiteral("args"), args);
            QTimer::singleShot(0, this, [this, raw, op, context]() { ExecuteOperator(*raw, op, context); });
        });
        connect(view, &PluginPanelView::SettingChanged, this, [this, raw, pluginKey](const QString& key, const QJsonValue& value) {
            if (PluginPanelView::WritePluginSetting(pluginKey, key, value))
                QTimer::singleShot(0, this, [this, raw]() { RedrawPanels(*raw); });
        });
        if (world) {
            const auto area = panel.side == "left" ? Qt::LeftDockWidgetArea : Qt::RightDockWidgetArea;
            dock->hide();  // 世界页还没建时先不显示，建好后由世界页加入
            context_.worldDock(dock, area);
        } else {
            const auto area = panel.side == "bottom" ? Qt::BottomDockWidgetArea
                : panel.side == "left" ? Qt::LeftDockWidgetArea : Qt::RightDockWidgetArea;
            if (context_.window) context_.window->addDockWidget(area, dock);
        }
        if (context_.menus) {
            Plugins::SlotItem item;
            item.group = std::string(world ? (panel.side == "left" ? Plugins::SlotGroup::kPanelLeft : Plugins::SlotGroup::kPanelRight)
                : panel.side == "bottom" ? Plugins::SlotGroup::kPanelBottom : Plugins::SlotGroup::kPanelRight);
            item.title = panel.title;
            item.objectName = dock->objectName().toStdString();
            (void)context_.menus->Slots().Contribute(world ? Plugins::UiSlotName(Plugins::UiSlot::WorldDock) : Plugins::SlotId::kPanelsShell,
                pluginId, panel.id, std::move(item));
        }
        plugin.docks.insert(panelId, dock);
        plugin.views.insert(panelId, view);
        // 命令面板里可以重新打开关掉的面板。
        if (context_.commands) {
            Services::CommandDefinition command;
            command.id = pluginId + ".panel." + panel.id;
            command.title = tr("显示面板：%1").arg(Text(panel.title)).toStdString();
            command.group = plugin.name.toStdString();
            command.source = pluginId;
            QPointer<QDockWidget> guarded(dock);
            command.execute = [guarded]() -> Services::CommandExecution {
                if (guarded) { guarded->show(); guarded->raise(); }
                return {};
            };
            const auto commandId = command.id;
            if (context_.commands->Register(std::move(command))) plugin.commands.push_back(commandId);
        }
        RedrawPanel(plugin, panelId);
    }
    // 事件：编辑器发出事件以后排队送给插件，不在发出方的调用里执行插件代码。
    if (context_.events) {
        for (const auto& event : host.Events()) {
            Plugin* raw = &plugin;
            const auto status = context_.events->Subscribe(event, pluginId, [this, raw](const Plugins::Event& published) {
                const auto payload = Compact(EventPayload(published));
                const auto eventId = published.id;
                QTimer::singleShot(0, this, [this, raw, eventId, payload]() {
                    (void)raw->host->DispatchEvent(eventId, payload);
                    for (const auto& panel : raw->host->Panels())
                        if (std::find(panel.redrawOn.begin(), panel.redrawOn.end(), eventId) != panel.redrawOn.end())
                            RedrawPanel(*raw, Text(panel.id));
                });
            });
            if (!status.Succeeded())
                Log(plugin.id, QStringLiteral("warning"), tr("订阅不了事件 %1：%2").arg(Text(event),
                    status.diagnostics.empty() ? QString() : Text(status.diagnostics.front().message)));
        }
    }
}

void PluginRuntime::RedrawPanel(Plugin& plugin, const QString& panelId) {
    const auto view = plugin.views.value(panelId);
    if (!view || plugin.host->Busy()) return;
    const auto drawn = plugin.host->DrawPanel(panelId.toStdString(), "{}");
    if (!drawn.Succeeded() || !drawn.value) {
        view->ShowError(drawn.diagnostics.empty() ? tr("面板画不出来。") : Text(drawn.diagnostics.front().message));
        return;
    }
    const auto document = QJsonDocument::fromJson(QByteArray::fromStdString(*drawn.value));
    if (!document.isObject()) { view->ShowError(tr("面板布局无效。")); return; }
    view->SetLayout(document.object());
}

void PluginRuntime::RedrawPanels(Plugin& plugin) {
    for (auto it = plugin.views.constBegin(); it != plugin.views.constEnd(); ++it) RedrawPanel(plugin, it.key());
}

PluginUndoMark PluginRuntime::MarkUndo() const {
    // 用户还没提交的编辑（触发器参数草稿等）先提交成自己的撤销项，不算进插件这次的修改。
    if (context_.beforeWrite) (void)context_.beforeWrite();
    return PluginUndoMark(context_.undoStacks ? context_.undoStacks() : QList<QUndoStack*>{});
}

QString PluginRuntime::RolledBackNote(bool lost, bool changed) const {
    if (lost) return tr("（这次的修改有一部分撤不回：步数超过撤销上限，或合并进了之前的修改）");
    return changed ? tr("（这次的修改已撤回）") : QString();
}

void PluginRuntime::ExecuteOperator(Plugin& plugin, const QString& operatorId, QJsonObject context) {
    if (plugin.host->Busy()) return;
    const auto& operators = plugin.host->Operators();
    const auto declared = std::find_if(operators.begin(), operators.end(), [&](const auto& op) { return Text(op.id) == operatorId; });
    if (declared != operators.end() && declared->pick && !context.contains(QStringLiteral("pick"))) {
        StartPick(plugin, operatorId, *declared->pick, std::move(context));
        return;
    }
    toolsChanged_ = false;
    const auto mark = MarkUndo();
    ++writeDepth_;
    const auto executed = plugin.host->ExecuteOperator(operatorId.toStdString(), Compact(context));
    --writeDepth_;
    bool changed = false;
    if (!executed.Succeeded()) {
        const bool lost = mark.Unrecoverable();
        changed = mark.Rollback();
        const auto message = executed.diagnostics.empty() ? tr("插件操作失败。") : Text(executed.diagnostics.front().message);
        NotifyOperator(plugin, operatorId, Plugins::NotificationLevel::Error, tr("操作失败"), message + RolledBackNote(lost, changed));
    } else {
        // 撤销历史里写成“插件名·操作名：…”，分得清是哪次操作。
        QString title = operatorId;
        for (const auto& op : plugin.host->Operators())
            if (Text(op.id) == operatorId) title = Text(op.title);
        changed = mark.Label(plugin.name + QStringLiteral("·") + title);
    }
    if ((changed || toolsChanged_) && context_.afterEdit) context_.afterEdit();
    toolsChanged_ = false;
    RedrawPanels(plugin);
    // 连续点选：成功以后接着等下一个，直到作者按 Esc 或换工具；这中间别处已经开始了点选就让给它。
    if (executed.Succeeded() && declared != operators.end() && declared->pick && declared->pick->keep
        && context_.worldPick && !context_.worldPick->Active()) {
        context.remove(QStringLiteral("pick"));
        StartPick(plugin, operatorId, *declared->pick, std::move(context));
    }
}

void PluginRuntime::NotifyOperator(const Plugin& plugin, const QString& operatorId, Plugins::NotificationLevel level,
    const QString& title, const QString& text) {
    if (!context_.notify) return;
    Plugins::NotificationPost post;
    post.source = "plugin:" + plugin.id.toStdString();
    post.key = "plugin.operator." + operatorId.toStdString();
    post.level = level;
    post.title = (plugin.name + QStringLiteral("：") + title).toStdString();
    post.text = text.toStdString();
    context_.notify(post);
}

bool PluginRuntime::OperatorAvailable(Plugin& plugin, const QString& operatorId, bool hasPoll, const QJsonObject& context) {
    if (!hasPoll) return true;
    if (plugin.host->Busy()) return false;
    const auto polled = plugin.host->PollOperator(operatorId.toStdString(), Compact(context));
    return polled.value && *polled.value;
}

void PluginRuntime::StartPick(Plugin& plugin, const QString& operatorId, const Plugins::PluginPick& pick, QJsonObject context) {
    using Broker = QtProject::WorldPickBroker;
    if (!context_.worldPick || !context_.worldPick->HasServer()) {
        NotifyOperator(plugin, operatorId, Plugins::NotificationLevel::Warning, tr("不能点选"), tr("世界页还没有准备好。"));
        return;
    }
    const auto picked = std::make_shared<QJsonObject>();
    Broker::Request request;
    QStringList names;
    const auto wants = [&](std::string_view kind) { return std::find(pick.kinds.begin(), pick.kinds.end(), kind) != pick.kinds.end(); };
    using Services::WorldCategory;
    if (wants("units")) { names << tr("单位或物品"); request.categories.insert(request.categories.end(), {WorldCategory::Unit, WorldCategory::Item}); }
    if (wants("doodads")) {
        names << tr("装饰物或可破坏物");
        request.categories.insert(request.categories.end(), {WorldCategory::Doodad, WorldCategory::Destructable});
    }
    if (wants("regions")) { names << tr("区域"); request.categories.push_back(WorldCategory::Region); }
    if (wants("cameras")) { names << tr("镜头"); request.categories.push_back(WorldCategory::Camera); }
    if (wants("point")) {
        names << tr("地面位置");
        request.offerPoint = [picked](double x, double y, std::optional<double> z) -> Broker::OfferResult {
            *picked = {{QStringLiteral("kind"), QStringLiteral("point")}, {QStringLiteral("x"), x}, {QStringLiteral("y"), y}};
            if (z) picked->insert(QStringLiteral("z"), *z);
            return {Broker::Verdict::Accept, {}};
        };
    }
    request.subject = pick.hint.empty() ? names.join(QStringLiteral("、")) : Text(pick.hint);
    request.offer = [picked](const Services::WorldObjectId& id) -> Broker::OfferResult {
        // 字段和 entities_query 的行对得上：kind 是它的查询种类，source_index 是它在文件里的序号。
        std::visit([&](const auto& value) {
            using Value = std::decay_t<decltype(value)>;
            picked->insert(QStringLiteral("source_index"), static_cast<qint64>(value.index));
            if constexpr (std::is_same_v<Value, MapData::PlacementId>) {
                picked->insert(QStringLiteral("kind"), value.file == MapData::PlacementFile::Units ? QStringLiteral("units") : QStringLiteral("doodads"));
                picked->insert(QStringLiteral("rawcode"), Text(value.rawcode));
                picked->insert(QStringLiteral("creation_number"), value.creationId);
            } else if constexpr (std::is_same_v<Value, MapData::RegionId> || std::is_same_v<Value, MapData::CameraId>) {
                picked->insert(QStringLiteral("kind"), std::is_same_v<Value, MapData::RegionId> ? QStringLiteral("regions") : QStringLiteral("cameras"));
                picked->insert(QStringLiteral("name"), Text(value.name));
            }
        }, id);
        return {Broker::Verdict::Accept, {}};
    };
    const QPointer<PluginRuntime> self(this);
    Plugin* raw = &plugin;
    request.finished = [self, raw, operatorId, context = std::move(context), picked](Broker::End end, const QString&) mutable {
        if (!self || end != Broker::End::Picked) return;
        context.insert(QStringLiteral("pick"), *picked);
        // 等世界页退出点选模式再执行。
        QTimer::singleShot(0, self.data(), [self, raw, operatorId, context] { if (self) self->ExecuteOperator(*raw, operatorId, context); });
    };
    if (context_.showWorld) context_.showWorld();
    (void)context_.worldPick->Begin(std::move(request));
}

void PluginRuntime::RegisterAgentTools(LiveEditorTools& tools) {
    const QPointer<PluginRuntime> self(this);
    const QPointer<LiveEditorTools> caller(&tools);
    for (auto& plugin : plugins_) {
        Plugin* raw = plugin.get();
        for (const auto& declared : raw->host->AgentTools()) {
            const auto name = Text(declared.name);
            // 宿主加载时已核对 schema 是对象。
            const auto schema = QJsonDocument::fromJson(QByteArray::fromStdString(declared.inputSchema));
            const auto handler = declared.handler;
            const bool edit = declared.edit;
            const bool registered = tools.RegisterPluginTool(raw->id, name, Text(declared.description),
                edit ? Mcp::ToolPermission::Edit : Mcp::ToolPermission::Query, schema.object(),
                [self, raw, handler, name, caller, edit](const QJsonObject& arguments) -> QJsonObject {
                    if (!self || !caller) return {{"ok", false}, {"diagnostics", QJsonArray{QJsonObject{{"severity", "error"},
                        {"code", "PLUGIN_RUNTIME_CLOSED"}, {"message", QStringLiteral("插件运行时已关闭。")}}}}};
                    return self->CallPluginTool(*raw, handler, name, arguments, Caller{caller->Server().Policy(), !edit});
                });
            if (!registered) Log(raw->id, QStringLiteral("warning"), tr("Agent 工具 %1 没有登记：名字已被占用。").arg(name));
        }
    }
}

QJsonObject PluginRuntime::CallPluginTool(Plugin& plugin, const std::string& handler, const QString& toolName,
    const QJsonObject& arguments, Caller caller) {
    const auto failure = [](const QString& code, const QString& message) {
        return QJsonObject{{"ok", false}, {"diagnostics", QJsonArray{QJsonObject{{"severity", "error"}, {"code", code}, {"message", message}}}}};
    };
    if (plugin.host->Busy()) return failure(QStringLiteral("PLUGIN_LUA_BUSY"), tr("插件正在执行别的调用，稍后再试。"));
    toolsChanged_ = false;
    const auto mark = MarkUndo();
    ++writeDepth_;
    caller_ = std::move(caller);
    const auto called = plugin.host->CallHandler(handler, Compact(arguments));
    caller_.reset();
    --writeDepth_;
    QJsonObject result;
    bool changed = false;
    if (!called.Succeeded() || !called.value) {
        const bool lost = mark.Unrecoverable();
        changed = mark.Rollback();
        const auto* first = called.diagnostics.empty() ? nullptr : &called.diagnostics.front();
        result = failure(first ? Text(first->code) : QStringLiteral("PLUGIN_LUA_ERROR"),
            (first ? Text(first->message) : tr("插件工具执行失败。")) + RolledBackNote(lost, changed));
    } else {
        changed = mark.Label(plugin.name + QStringLiteral("·") + toolName);
        // 处理函数返回表时并进结果；返回别的值放在 result 里。ok 一律由这里给。
        const auto wrapped = QJsonDocument::fromJson("[" + QByteArray::fromStdString(*called.value) + "]");
        const auto value = wrapped.isArray() && wrapped.array().size() == 1 ? wrapped.array().at(0) : QJsonValue();
        if (value.isObject()) result = value.toObject();
        else if (!value.isNull() && !value.isUndefined()) result.insert(QStringLiteral("result"), value);
        result.insert(QStringLiteral("ok"), true);
    }
    if ((changed || toolsChanged_) && context_.afterEdit) context_.afterEdit();
    toolsChanged_ = false;
    RedrawPanels(plugin);
    return result;
}

void PluginRuntime::AttachPluginsMenu(QMenu* menu) {
    pluginsMenu_ = menu;
    if (!menu) return;
    connect(menu, &QMenu::aboutToShow, this, [this, menu]() {
        menu->clear();
        if (context_.menus) (void)context_.menus->Populate(*menu, Plugins::SlotId::kMenuPlugins);
        if (menu->isEmpty()) menu->addAction(tr("没有插件往这里加东西"))->setEnabled(false);
    });
}

bool PluginRuntime::HasPluginsMenuItems() const {
    return context_.menus && !context_.menus->Registry().Ordered(Plugins::SlotId::kMenuPlugins).empty();
}

} // namespace War3Map::QtApp
