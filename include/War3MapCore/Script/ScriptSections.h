#pragma once
// 插件脚本段：生成 JASS 主脚本时，编辑器在固定锚点依次调用已登记的段，让插件写自己的受管代码。
// 段只在锚点写自己那几行，读不到也改不了别处；输入只有它声明的自有成员和编辑器给的地形地面。
// 登记时核对：（插件 id, 段 id）唯一；每个输入都是同一插件登记的、随脚本输入一起捕获的自有成员（core 不受此限）；
// 同一锚点按 order → 插件 id → 段 id 的顺序写出，与登记先后无关。
// 插件登记第一个段时，登记表给它补登脚本段缓存成员 audastra\<插件 id>\script-sections.json（core 除外）。
// 插件在（停用也算）时每次生成都写这份缓存；插件不在时按缓存把段原样插回（Script/ScriptSectionCache.h）。

#include "War3MapCore/MapData/MapTerrain.h"
#include "War3MapCore/Plugins/ContributionRegistry.h"
#include "War3MapCore/Plugins/OwnedMembers.h"
#include "War3MapCore/Types.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>

namespace War3Map::MapData {
struct WarVKMapSettings;
} // namespace War3Map::MapData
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
inline constexpr std::size_t kScriptAnchorCount = 4;
// 缓存里的锚点名：globals、functions、main_begin、main_end。
[[nodiscard]] std::string_view ScriptAnchorName(ScriptAnchor anchor) noexcept;

// 一个段在各锚点写出的原始文本（含缩进与换行），按 ScriptAnchor 下标；空串表示该锚点没写。
using ScriptAnchorTexts = std::array<std::string, kScriptAnchorCount>;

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
    [[nodiscard]] virtual const std::optional<MapData::TerrainGround>& TerrainGround() const = 0;
};

// 一次生成里某个段的实例：准备时已读好输入，之后在每个锚点各调用一次。
class ScriptSectionInstance {
public:
    virtual ~ScriptSectionInstance() = default;
    virtual void Emit(ScriptAnchor anchor, ScriptSectionWriter& writer) const = 0;
};

// 本次生成里用到的段：实例与它所属的插件（写出时报的诊断归到这个插件名下）。
// 插件不在时没有实例，cachedAnchors 是按缓存插回的原始文本。
struct ScriptSectionUse {
    std::string pluginId;
    std::shared_ptr<const ScriptSectionInstance> instance;
    std::string sectionId;
    std::shared_ptr<const ScriptAnchorTexts> cachedAnchors;
};

// 本次生成里插件段在各锚点实际写出的文本（只记有实例的段），供写缓存用。
struct GeneratedScriptSection {
    std::string pluginId, sectionId;
    ScriptAnchorTexts anchors;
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
    // 段代码来自插件包时为清单里的插件版本（写进脚本段缓存）；编进编辑器的插件留空，缓存写 builtin。
    std::string pluginVersion;
};

class ScriptSectionRegistry {
public:
    // 自有成员表须比本登记表活得久；登记段时会往里补登插件的脚本段缓存成员。
    explicit ScriptSectionRegistry(Plugins::OwnedMemberRegistry& ownedMembers) noexcept : owned_(ownedMembers) {}

    [[nodiscard]] Status Add(ScriptSection section, int order = 0);
    void RemovePlugin(std::string_view pluginId) { entries_.RemovePlugin(pluginId); }
    [[nodiscard]] std::span<const Plugins::ContributionRegistry<ScriptSection>::Entry> Ordered() const noexcept {
        return entries_.Ordered();
    }
    // 段的输入、缓存成员、哪些成员影响脚本都查这张表。
    [[nodiscard]] const Plugins::OwnedMemberRegistry& OwnedMembers() const noexcept { return owned_; }

private:
    Plugins::OwnedMemberRegistry& owned_;
    Plugins::ContributionRegistry<ScriptSection> entries_;
};

// 编辑器内置的脚本段（迁出前由内置的 warvk 登记 WarVK 受管初始化）。与 Plugins::BuiltinOwnedMembers() 同一次组装，不可修改。
// 这里登记的是插件贡献了哪些段；生成时插件在不在另看 MapScriptBuildRequest::pluginPresent。
[[nodiscard]] const ScriptSectionRegistry& BuiltinScriptSections();

// WarVK 受管初始化段（audastra\warvk.ini）；测试用它直接给定设置。段的命令和 JASS 行由 WarVK 包里的 Lua 生成
// （Plugins/OfficialLua.h），编辑器只解析设置；包没装或 Lua 出错时写出阶段报 PLUGIN_SCRIPT_SECTION_FAILED。
inline constexpr std::string_view kWarVKScriptSectionId = "init";
[[nodiscard]] ScriptSection WarVKScriptSection();
[[nodiscard]] ScriptSectionUse WarVKScriptSectionFor(const MapData::WarVKMapSettings& settings);
// 搬进 Lua 之前的 C++ 版，只给对照测试用；金样冻结、Lua 版对上之后删掉（渲染会话 12-16 第 4 条）。
[[nodiscard]] ScriptSection LegacyWarVKScriptSection();
[[nodiscard]] ScriptSectionUse LegacyWarVKScriptSectionFor(const MapData::WarVKMapSettings& settings);

} // namespace War3Map::Script
