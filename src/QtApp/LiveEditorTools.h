#pragma once

#include "McpServer.h"
#include "War3MapCore/Services/ProjectSearch.h"

#include <QJsonArray>
#include <QObject>
#include <QString>
#include <QStringList>

#include <filesystem>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace War3Map::QtProject { class EditorProject; }

namespace War3Map::QtApp {
struct ObjectDeletionRequest;

// 带 project_identity / expected_revision 的工具 schema 增加 binding_token，并把身份字段（及 expected）移出必填；
// 移出的字段写入 tokenFields，由调用入口在未给令牌时检查。
QJsonObject WithBindingToken(QJsonObject schema, QStringList* tokenFields = nullptr);

// 嵌入 AI 和外部 MCP 共用的活动文档适配。借用唯一 GUI project，
// 不打开另一份 McpWorkspace；所有调用须在 GUI 线程串行。
class LiveEditorTools final : public QObject {
    Q_OBJECT
public:
    using ProjectSearchRevisionQuery = std::function<std::string()>;
    using ProjectSearchPageQuery = std::function<Result<Services::ProjectSearchPage>(
        std::string_view expectedContextRevision, std::string_view query,
        const Services::ProjectSearchOptions& options, std::size_t pageLimit,
        const Services::ProjectSearchCursor* cursor)>;
    using ProjectSearchPrepare = std::function<void(std::function<void(const Status&)> ready)>;
    explicit LiveEditorTools(QtProject::EditorProject& project, QObject* parent = nullptr);
    ~LiveEditorTools() override;
    [[nodiscard]] Mcp::McpServer& Server() noexcept;
    void SetSaveHandler(std::function<bool(const std::filesystem::path&, bool, bool, bool)> handler);
    void SetValidationSaveHandler(std::function<bool(const std::filesystem::path&)> handler);
    void SetBeforeWrite(std::function<bool()> handler);
    // 编辑器自己的助手要删自定义物体：引用查过，由 ask 去问作者，作者答了（或问不成）叫一次 answer，成功就是已经删掉。
    // 只有 InvokeAsync 会问；Invoke（外部程序、插件）没有人等着答，照旧只返回查到的。
    void SetDeletionQuestion(std::function<void(ObjectDeletionRequest request, std::function<void(const Status&)> answer)> ask);
    void SetLuaTestHandler(std::function<QJsonObject(bool submit)> handler);
    // map_test_start / map_test_stop / map_test_eval：参数已校验，返回工具结果。
    void SetMapTestHandler(std::function<QJsonObject(const QString&, const QJsonObject&)> handler);
    void SetWorldViewportHandler(std::function<QJsonObject(const QString&, const QJsonObject&)> handler);
    void SetGameUiHandler(std::function<QJsonObject(const QString&, const QJsonObject&)> handler);
    // 可信窗口注入与 UI 相同的同步 owned-page 查询；不存借用 context 或跨调用 span。revision 是拿来回答的那份内容的修订。
    // prepare 把那份内容整理到不早于这一刻，好了（或整理不了）在编辑器线程上叫一次，可能当场就叫；不给时直接查询。
    // current 说明那份内容就是现在的内容；别人在整理期间又改过时是 false，结果照样给出，但不附带新的绑定令牌。
    void SetProjectSearchQuery(ProjectSearchRevisionQuery revision, ProjectSearchPageQuery query,
        ProjectSearchPrepare prepare = {}, std::function<bool()> current = {});
    void SetPolicy(Mcp::ToolPolicy policy);
    void SetSkillRoot(const std::filesystem::path& root);
    [[nodiscard]] QJsonObject Invoke(const QString& name, const QJsonObject& arguments);
    // 异步执行活动地图工具：须在 GUI 线程调用，重型触发器查询/编辑/检查在后台线程或非阻塞定时器完成，
    // 并在 GUI 线程经 done 返回与 Invoke 相同结构的 JSON 结果，不阻塞界面事件循环。
    void InvokeAsync(const QString& name, const QJsonObject& arguments, std::function<void(QJsonObject)> done);
    [[nodiscard]] QJsonArray Tools();
    [[nodiscard]] QStringList RegisteredToolNames() const;
    // 第三方插件清单里的 Agent 工具（mcpTools）：与内置工具同一套活动记录、权限策略和慢调用记录，来源记插件 id。
    // 参数由处理函数自己核对；插件在处理函数里再调编辑器工具时，照常核对身份与修订。名字已被占用时返回 false。
    bool RegisterPluginTool(const QString& pluginId, const QString& name, const QString& description,
        Mcp::ToolPermission permission, QJsonObject inputSchema, std::function<QJsonObject(const QJsonObject&)> handler);
    // 联机时别人的修改也让修订前进。AI 手里的修订或令牌只落后这些步，而且别人没有动它这次点名的触发器、变量和物体，
    // 写工具按现在的修订执行；动过就照常拒绝，让它重新读取。不这样，几个人一起改时 AI 的写入总是过期。
    struct RoomChange {
        std::uint64_t before = 0, after = 0;
        std::vector<War3Map::StableId> records; // 触发器、类别、变量
        QStringList objects;                    // 物体编号
        bool map = false;                       // 动了摆放、区域、镜头、声音、文字或地图设置
        bool assets = false;                    // 动了导入文件
    };
    void NoteRoomChange(RoomChange change);
    // 写命令正在后台计算：这期间别人的修改先不写进地图。
    [[nodiscard]] bool Writing() const noexcept;
    // 联机时 editor_state 里带的房间概况；没有联机时返回空对象。
    void SetRoomState(std::function<QJsonObject()> provider);
    // joining 返回 true 时按“正忙”拒绝：刚进房间、内容还没对照完。forbidden 返回房主没让改的理由，能改时为空；只问会改地图的工具。
    void HoldWhile(std::function<bool()> joining, std::function<QString(const QString& tool)> forbidden);

signals:
    void Activity(const QJsonObject& event);
    void Changed();

private:
    class Impl;
    std::shared_ptr<Impl> impl_;
};

} // namespace War3Map::QtApp
