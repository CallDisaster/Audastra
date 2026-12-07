#pragma once
// 插件脚本段：生成 JASS 主脚本时，编辑器在固定锚点依次调用已登记的段，让插件写自己的受管代码。
// 段只在锚点写自己那几行，读不到也改不了别处；输入只有它声明的自有成员和编辑器给的地形地面。
// 登记时核对：（插件 id, 段 id）唯一；每个输入都是同一插件登记的、随脚本输入一起捕获的自有成员（core 不受此限）；
// 同一锚点按 order → 插件 id → 段 id 的顺序写出，与登记先后无关。

#include "War3MapCore/MapData/WarVKMapSettings.h"
#include "War3MapCore/Plugins/ContributionRegistry.h"
#include "War3MapCore/Plugins/OwnedMembers.h"
#include "War3MapCore/Types.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Script {

enum class ScriptAnchor : std::uint8_t {
    Globals,    // globals 块里：触发器变量之后、随机组变量之前
    Functions,  // “Main Initialization”横幅之后、function main 之前，可以定义函数
    MainBegin,  // main 的局部变量之后、镜头边界之前
    MainEnd,    // RunInitializationTriggers 之后
};

// 段在锚点写出时使用的接口；写出的行沿用当前缩进，Begin/End 调整缩进。
class ScriptSectionWriter {
public:
    virtual ~ScriptSectionWriter() = default;
    virtual void Line(std::string_view text) = 0;
    virtual void Begin() = 0;
    virtual void End() = 0;
    // 本锚点之前已经写出的全部脚本，只读。
    [[nodiscard]] virtual std::string_view WrittenText() const = 0;
    virtual void Report(Diagnostic diagnostic) = 0;
    // 段准备时要求过地形地面才有值；读不到地形时为空。
    [[nodiscard]] virtual const std::optional<MapData::WarVKMapGround>& TerrainGround() const = 0;
};

// 一次生成里某个段的实例：准备时已读好输入，之后在每个锚点各调用一次。
class ScriptSectionInstance {
public:
    virtual ~ScriptSectionInstance() = default;
    virtual void Emit(ScriptAnchor anchor, ScriptSectionWriter& writer) const = 0;
};

// 本次生成里用到的段：实例与它所属的插件（写出时报的诊断归到这个插件名下）。
struct ScriptSectionUse {
    std::string pluginId;
    std::shared_ptr<const ScriptSectionInstance> instance;
};

struct ScriptSectionRequest {
    // 与 ScriptSection::inputs 一一对应的最终字节（待保存的编辑优先）；成员不存在时为空。
    std::span<const std::optional<std::vector<std::byte>>> members;
    bool luaTarget = false;
    // 联动测试的副本：段自己的场景对象（例如点光）交给联动建，副本里不建；设置类指令照写。
    bool omitObjects = false;
};

struct PreparedScriptSection {
    // 为空表示本图不需要这一段。
    std::shared_ptr<const ScriptSectionInstance> instance;
    // omitObjects 时这一次实际没有建的对象数。
    std::size_t omittedObjects = 0;
    // 要编辑器从待保存的 war3map.w3e 求地形地面。
    bool needsTerrainGround = false;
    // 准备阶段的诊断（含错误）；有 error 时整次生成失败。编辑器收下时标上插件身份（PluginDiagnostics.h）。
    std::vector<Diagnostic> diagnostics;
};

struct ScriptSection {
    std::string pluginId, id;
    // 读取的自有成员（登记时的写法）。
    std::vector<std::string> inputs;
    std::function<PreparedScriptSection(const ScriptSectionRequest&)> prepare;
};

class ScriptSectionRegistry {
public:
    // 自有成员表须比本登记表活得久。
    explicit ScriptSectionRegistry(const Plugins::OwnedMemberRegistry& ownedMembers) noexcept : owned_(ownedMembers) {}

    [[nodiscard]] Status Add(ScriptSection section, int order = 0);
    void RemovePlugin(std::string_view pluginId) { entries_.RemovePlugin(pluginId); }
    [[nodiscard]] std::span<const Plugins::ContributionRegistry<ScriptSection>::Entry> Ordered() const noexcept {
        return entries_.Ordered();
    }

private:
    const Plugins::OwnedMemberRegistry& owned_;
    Plugins::ContributionRegistry<ScriptSection> entries_;
};

// 编辑器内置的脚本段（迁出前由内置的 warvk 登记 WarVK 受管初始化）。不可修改。
[[nodiscard]] const ScriptSectionRegistry& BuiltinScriptSections();

// WarVK 受管初始化段（audastra\warvk.ini）；测试用它直接给定设置。
inline constexpr std::string_view kWarVKScriptSectionId = "init";
[[nodiscard]] ScriptSection WarVKScriptSection();
[[nodiscard]] ScriptSectionUse WarVKScriptSectionFor(const MapData::WarVKMapSettings& settings);

} // namespace War3Map::Script
