#pragma once

#include "JsonRpc.h"
#include "War3MapCore/Types.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/Services/MapScriptTargetSelection.h"

#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>

#include <cstdint>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>

namespace War3Map {
class EditorSession;
namespace ObjectData { class LniObjectDocument; }
namespace Trigger { class TriggerDocument; class UiCatalog; }
namespace Services { class CampaignSession; }
}

namespace War3Map::Mcp {

class McpWorkspace;
class McpTerrain;

/// MCP 工具处理函数签名
using ToolHandler = std::function<QJsonValue(const QJsonObject& params)>;

/// MCP 资源提供函数签名
using ResourceHandler = std::function<QJsonValue(const QString& uri)>;

enum class ToolPermission : std::uint8_t { Query = 1, Edit = 2, Save = 4, External = 8 };

struct ToolPolicy {
    // 旧 stdio 默认保持既有工具可用；宿主按作者设置传入明确权限。
    bool allowQuery = true;
    bool allowEdit = true;
    bool allowSave = true;
    bool allowExternal = true;
    QSet<QString> disabledTools;

    [[nodiscard]] bool Allows(ToolPermission permission) const noexcept;
};

// 规则（插件 P3a，渲染会话审定 E）：MCP 工具不得写插件的启用与授权设置（plugins/grants/*、plugins/enabled、
// plugins/disabled、plugins/project/*）。以后增加任何写编辑器设置的工具，都必须先用
// Plugins::IsProtectedPluginSettingsKey（War3MapCore/Plugins/PluginConsent.h）拒绝这些键；启用第三方插件只能由用户在插件页确认。
struct ToolDefinition {
    QString name;
    QString description;
    QJsonObject inputSchema;
    ToolHandler handler;
    // 0 表示沿用旧工具行为；设置后按最终 JSON-RPC stdio 字节数限流。
    std::size_t maxResponseBytes = 0;
    ToolPermission permission = ToolPermission::Query;
    // 有界写工具先约束外层 request id，避免编辑成功后才因回执预算被拒绝。
    // 0 保留既有工具行为；额度按 JSON 编码后的 id 字节数计算。
    std::size_t maxRequestIdBytes = 0;
    // 明确由宿主生成的PNG结果转成MCP image content，正文不重复携带Base64。
    bool pngImageResult = false;
    // 登记这个工具的插件 id；编辑器自带为 core。只供插件清单与按插件启停使用，不写进 tools/list。
    QString source = QStringLiteral("core");
};

// 有些客户端把可选参数也当必填：没有值时填 null，续页用的 cursor 各项都填空文字。这些按没写处理；
// 必填的、本来就可以是 null 的照原样留下，由参数核对去说。
[[nodiscard]] QJsonObject DropBlankArguments(const QJsonObject& arguments, const QJsonObject& inputSchema);

struct ResourceDefinition {
    QString uri;
    QString name;
    QString description;
    QString mimeType;
    ResourceHandler handler;
};

/// 与传输无关的 MCP dispatcher；旧 stdio 默认 2024-11-05。
/// 嵌入和 HTTP 均串行调用，不复制领域文档或 overlay。
class McpServer {
public:
    McpServer();
    ~McpServer();

    /// 设置工作区路径（打开地图项目）
    void SetWorkspace(const std::filesystem::path& projectRoot,
                      const std::filesystem::path& uiDataRoot);
    // 仅进程启动配置设置；协议请求只能选择已配置目标，不能传执行器路径。
    void SetLuaMapTarget(Services::LuaMapTargetRequest target) { luaMapTarget_ = std::move(target); }
    [[nodiscard]] const std::optional<Services::LuaMapTargetRequest>& LuaMapTarget() const noexcept { return luaMapTarget_; }

    /// 注册工具；同名已登记时拒绝（不覆盖）并记下，返回 false。可信宿主替换处理器用 SetToolHandler。
    bool RegisterTool(ToolDefinition tool);
    // 被拒绝的重名登记，每条为“名字 (来源)”。
    [[nodiscard]] const QStringList& RejectedDuplicateTools() const noexcept { return rejectedDuplicates_; }
    [[nodiscard]] bool HasTool(const QString& name) const { return tools_.contains(name); }
    // 工具登记的权限档；没有这个工具时为空。插件按 sdk/plugins/api/tools.json 的档位核对它。
    [[nodiscard]] std::optional<ToolPermission> ToolPermissionOf(const QString& name) const {
        const auto found = tools_.find(name);
        return found == tools_.end() ? std::nullopt : std::optional<ToolPermission>(found->second.permission);
    }
    // 工具的登记信息；没有这个工具时为空。插件 SDK 的工具参考（sdk/plugins/api/tools.reference.json）由它导出。
    [[nodiscard]] const ToolDefinition* FindTool(const QString& name) const {
        const auto found = tools_.find(name);
        return found == tools_.end() ? nullptr : &found->second;
    }
    // 各插件登记的工具数（按 ToolDefinition::source）。
    [[nodiscard]] QMap<QString, int> ToolCountsBySource() const;

    /// 可信 GUI 宿主替换既有处理器，保留 schema 与权限，不能由协议调用。
    [[nodiscard]] bool SetToolHandler(const QString& name, ToolHandler handler);
    void SetToolPolicy(ToolPolicy policy);
    [[nodiscard]] const ToolPolicy& Policy() const noexcept { return toolPolicy_; }
    [[nodiscard]] bool IsToolEnabled(const QString& name) const;
    // 仅真实提供通知通道时声明 listChanged；HTTP JSON-only 不安装 sink。
    void SetNotificationSink(std::function<void(const QByteArray&)> sink);
    [[nodiscard]] static bool SupportsProtocolVersion(const QString& version) noexcept;

    /// 注册资源
    void RegisterResource(ResourceDefinition resource);
    void ClearResources();
    void RemoveResourcesByPrefix(const QString& prefix);

    /// 处理单条 JSON-RPC 请求，返回响应（notification 返回空）
    std::optional<JsonRpcResponse> HandleMessage(const QByteArray& line);

    /// 与 tools/call 相同的工具存在、启用与参数 schema 核对。可信宿主绕过 JSON-RPC 直接派发工具（如后台异步执行）时
    /// 必须先调用；通过返回空，否则返回 tools/call 会给出的同一 JSON-RPC 错误对象（code、message、data）。
    [[nodiscard]] std::optional<QJsonObject> ValidateToolArguments(const QString& name, const QJsonObject& arguments) const;
    /// 运行日志：tools/call 与宿主直接派发共用同一格式，记工具名、参数名、成败与用时；参数值可能是脚本或大段数据，不记。
    static void LogToolCall(const QString& name, const QStringList& argumentNames, bool failed,
        std::int64_t elapsedMs, const std::string& detail);
    /// 运行日志附注：工具结果首条诊断的代码和说明的第一行，没有诊断时为空。运行日志会随错误报告离开作者的电脑：
    /// 诊断里要附作者写的代码时放在换行以后，只给调用者看，不进日志。
    [[nodiscard]] static std::string ToolLogDetail(const QJsonObject& result);

    /// 运行 stdio 事件循环（阻塞）
    void RunStdio();

    /// 获取安全 MCP 工作区或其底层 EditorSession（初始化失败时为 null）。
    [[nodiscard]] McpWorkspace* Workspace() const noexcept;
    [[nodiscard]] EditorSession* Session() const noexcept;
    [[nodiscard]] McpTerrain* Terrain() const noexcept;
    // 可信 GUI 宿主可注入活动战役；独立 MCP 打开时也使用同一服务，不能另写归档。
    void SetCampaign(std::shared_ptr<Services::CampaignSession> campaign) { campaign_ = std::move(campaign); }
    [[nodiscard]] const std::shared_ptr<Services::CampaignSession>& Campaign() const noexcept { return campaign_; }
    void SetCampaignCallbacks(std::function<bool()> beforeWrite, std::function<void()> changed) {
        campaignBeforeWrite_ = std::move(beforeWrite); campaignChanged_ = std::move(changed);
    }
    [[nodiscard]] bool PrepareCampaignWrite() const { return !campaignBeforeWrite_ || campaignBeforeWrite_(); }
    void NotifyCampaignChanged() const { if (campaignChanged_) campaignChanged_(); }
    void SetCampaignBackupOptionsProvider(std::function<Result<InPlaceSaveOptions>()> provider) {
        campaignBackupOptions_ = std::move(provider);
    }
    [[nodiscard]] Result<InPlaceSaveOptions> CampaignBackupOptions() const;
    [[nodiscard]] const std::string& DocumentId() const noexcept { return documentId_; }
    [[nodiscard]] std::uint64_t DocumentGeneration() const noexcept { return terrainGeneration_; }
    [[nodiscard]] const std::vector<Diagnostic>& InitializationDiagnostics() const noexcept {
        return initializationDiagnostics_;
    }

private:
    JsonRpcResponse HandleInitialize(const JsonRpcRequest& req);
    JsonRpcResponse HandleToolsList(const JsonRpcRequest& req);
    JsonRpcResponse HandleToolsCall(const JsonRpcRequest& req);
    JsonRpcResponse HandleResourcesList(const JsonRpcRequest& req);
    JsonRpcResponse HandleResourcesRead(const JsonRpcRequest& req);
    void NotifyToolsChanged();
    // 工具不存在或被宿主权限/单项开关禁用时的 JSON-RPC 错误对象；可用时为空。
    [[nodiscard]] std::optional<QJsonObject> ToolAvailabilityError(const QString& name) const;

    std::unique_ptr<McpWorkspace> workspace_;
    std::shared_ptr<Services::CampaignSession> campaign_;
    std::function<bool()> campaignBeforeWrite_;
    std::function<void()> campaignChanged_;
    std::function<Result<InPlaceSaveOptions>()> campaignBackupOptions_;
    std::optional<Services::LuaMapTargetRequest> luaMapTarget_;
    // 后声明，保证先销毁借用 workspace 的只读地形适配器。
    std::unique_ptr<McpTerrain> terrain_;
    std::string documentId_;
    std::uint64_t terrainGeneration_ = 0;
    std::vector<Diagnostic> initializationDiagnostics_;
    std::filesystem::path projectRoot_;
    std::filesystem::path uiDataRoot_;
    std::unordered_map<QString, ToolDefinition> tools_;
    QStringList rejectedDuplicates_;
    std::vector<ResourceDefinition> resources_;
    ToolPolicy toolPolicy_;
    std::function<void(const QByteArray&)> notificationSink_;
    bool initialized_ = false;
};

} // namespace War3Map::Mcp
