#pragma once
#include "War3MapCore/Services/NameResolution.h"

#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/ObjectFieldLimits.h"
#include "War3MapCore/ObjectData/ObjectFieldSchema.h"
#include "War3MapCore/ObjectData/StandardObjectCatalog.h"
#include "War3MapCore/Services/ObjectDeletionAssessment.h"

#include <array>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace War3Map::Services {

// 领域命令借用当前已确认的只读来源。不存在的来源不能用猜测的空目录补齐。
struct ObjectCommandContext {
    ObjectData::ObjectType type = ObjectData::ObjectType::Unit;
    const ObjectData::LniObjectDocument* document = nullptr;
    const ObjectData::StandardObjectCatalog* standard = nullptr;
    const ObjectData::ObjectFieldSchema* schema = nullptr;
    std::array<const ObjectData::LniObjectDocument*, 7> documents{};
    const MapDocument* nameMap = nullptr; // 当前 WTS overlay 的借用视图，仅用于名称展示。
    std::shared_ptr<const ObjectData::SkinFieldOverlay> appearance = {}; // 新版地图另存的名称、图标；没有时为空。
};

enum class ObjectListScope { Standard, Custom, All };

struct ObjectListRow {
    ObjectData::ObjectKey key;
    StableId stableId = 0;
    std::string name;   // 物体自己的名字；编辑器里显示的在 nameResolution.displayName
    std::string source; // standard / map_override / custom
    std::optional<std::string> parent;
    NameResolution nameResolution;
};

struct ObjectFieldRow {
    ObjectData::ModificationKey key;
    std::string sourceKey;
    const ObjectData::ObjectFieldDefinition* definition = nullptr;
    std::optional<ObjectData::Value> value;
    std::optional<ObjectData::Value> defaultValue;
    bool overridden = false;
    bool editable = false;
    std::string valueSource;
    std::string reason;
    bool appearance = false; // 当前值来自外观文件（war3mapSkin.*）
};

struct ObjectFieldChange {
    std::string field;
    std::optional<std::uint32_t> level;
    std::optional<std::uint32_t> variation;
    ObjectData::Value value;
    bool beyondLimits = false; // 作者明确要范围以外的数值（界面里按住 Shift 打开）
};

// 只有全部字段校验、LNI 序列化与复解析完成，才返回拥有前后状态的计划。
// 宿主在核对 expected_revision 后，一次进入原有撤销栈或 EditorSession。
struct ObjectCommandPlan {
    // 外观字段改成和普通物编相同的值时，changes 为空但仍要提交。
    [[nodiscard]] bool HasChanges() const { return !changes.Empty() || before.EditedAppearanceFields() != after.EditedAppearanceFields(); }
    ObjectData::ObjectKey subject;
    ObjectData::LniObjectDocument before;
    ObjectData::LniObjectDocument after;
    ObjectData::ObjectSemanticDiff changes;
    std::string label;
};

[[nodiscard]] Result<std::vector<ObjectListRow>> ListObjects(
    const ObjectCommandContext& context, ObjectListScope scope);
// 读取资格不自动授予写入资格；宿主发布已规划命令前也复核同一入口。
[[nodiscard]] Status VerifyObjectWriteSource(const ObjectCommandContext& context, const std::string& id);
// 复核实际文档差异中所有对象的前后父链；subject 或旧查询不能代替此发布门。
[[nodiscard]] Status VerifyObjectDocumentWriteSources(const ObjectCommandContext& context,
    const ObjectData::LniObjectDocument& before, const ObjectData::LniObjectDocument& after);
[[nodiscard]] Result<std::vector<ObjectFieldRow>> ReadObjectFields(
    const ObjectCommandContext& context, const std::string& id);
// 这个对象用得上、可是原版和地图里都没有写值的字段（valueSource 为 "unset"），接在 ReadObjectFields 的结果后面用。
// 单独一个入口：一个单位就有几十个，大多数用处只要有值的。
[[nodiscard]] std::vector<ObjectFieldRow> UnsetObjectFields(const ObjectCommandContext& context, const std::string& id,
    std::span<const ObjectFieldRow> fields);
// 一个按钮位置现在的 X 和 Y。rows 是同一个对象的全部字段。
[[nodiscard]] ObjectData::ButtonPosition ReadButton(std::span<const ObjectFieldRow> rows, ObjectData::ButtonKind kind);
// 地图里游戏一要显示就会崩溃的按钮位置，按 id 排好；原版物体的都在格子里，不用查。
struct CrashingButton {
    ObjectData::ObjectKey object;
    std::string name;
    ObjectData::ButtonKind kind = ObjectData::ButtonKind::Ordinary;
    ObjectData::ButtonPosition position;
};
[[nodiscard]] std::vector<CrashingButton> FindCrashingButtons(const ObjectCommandContext& context);
// 原始物体找不到的自定义物体（多半是从别的版本的地图里拿来的），按 id 排好。技能和物品会让游戏一进图就崩溃，单位在游戏里造不出来。
// 原始物体就是自己的那种不在内：转成编辑用的文档以后，它和改过的原版物体没有区别。
struct BaselessObject {
    ObjectData::ObjectKey object;
    std::string name;
    std::string base; // 沿着父物体一路找下去，找不到的那一个
};
[[nodiscard]] std::vector<BaselessObject> FindBaselessObjects(const ObjectCommandContext& context);
[[nodiscard]] Result<ObjectData::ObjectFieldMatch> ResolveObjectField(
    const ObjectCommandContext& context, const std::string& id,
    const std::string& field, std::optional<std::uint32_t> level = {},
    std::optional<std::uint32_t> variation = {});
[[nodiscard]] Result<ObjectCommandPlan> PlanObjectFieldChanges(
    const ObjectCommandContext& context, const std::string& id,
    std::span<const ObjectFieldChange> changes);
[[nodiscard]] Result<ObjectCommandPlan> PlanObjectCreation(
    const ObjectCommandContext& context, const std::string& baseId,
    const std::optional<std::string>& newId, const std::optional<std::string>& name);

// 一次新建多个同类对象：只复制一次文档，最后整体校验回读一次。
// 自动 id 依次取第一个空位（首字母见 NewObjectRules.h），与逐个新建得到的 id 相同。
inline constexpr std::size_t kMaxObjectCreationBatch = 4096;
struct ObjectCreationRequest {
    std::string baseId;
    std::optional<std::string> name;
    std::vector<ObjectFieldChange> fields;
};
struct ObjectCreationBatchPlan {
    ObjectCommandPlan plan;               // subject 为本批第一个新对象
    std::vector<std::string> createdIds;  // 与请求同序
};
// 失败时 failedRequest（若给出）写入出错的请求序号。
[[nodiscard]] Result<ObjectCreationBatchPlan> PlanObjectCreationBatch(
    const ObjectCommandContext& context, std::span<const ObjectCreationRequest> requests,
    std::size_t* failedRequest = nullptr);
// 不经作者点头就不删：还在被使用、看不全、原版物体各有各的原因；别的都没有问题、只差作者同意时是 kObjectDeletionNeedsAuthor。
// 当前审计证明不了代码和运行时算出的编号都查全了，所以没有“不用问就能删”的情况。
inline constexpr const char* kObjectDeletionNeedsAuthor = "OBJECT_DELETE_NEEDS_AUTHOR";
[[nodiscard]] Result<ObjectCommandPlan> PlanObjectDeletion(
    const ObjectCommandContext& context, const std::string& id,
    const ObjectDeletionAssessment& assessment);
// 作者看过同一份审计后确认删除自定义物体。确定的引用、读不全的来源、原版物体仍拒绝；
// 只有“可能引用”和静态检查覆盖不到的部分由作者确认放行（authorConfirmed 必须来自作者本人的操作）。
[[nodiscard]] Result<ObjectCommandPlan> PlanConfirmedObjectDeletion(
    const ObjectCommandContext& context, const std::string& id,
    const ObjectDeletionAssessment& assessment, bool authorConfirmed);
} // namespace War3Map::Services
