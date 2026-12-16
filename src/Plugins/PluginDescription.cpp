// 给作者看的插件说明：权限白话、插件会加什么、贡献计数，以及插件日志。
#include "War3MapCore/Plugins/PluginDescription.h"

#include "War3MapCore/Plugins/PluginReliability.h"

#include <windows.h>

#include <fstream>

namespace War3Map::Plugins {
namespace {
constexpr std::size_t kListedNames = 8;  // 一行里最多列几个名字，其余写“等 N 个”

std::string Listed(const std::vector<std::string>& names) {
    std::string text;
    for (std::size_t index = 0; index < names.size() && index < kListedNames; ++index)
        text += (index ? "、" : "") + names[index];
    if (names.size() > kListedNames) text += " 等 " + std::to_string(names.size()) + " 个";
    return text;
}

template <class T, class Name>
std::vector<std::string> Names(const std::vector<T>& items, Name name) {
    std::vector<std::string> names;
    for (const auto& item : items) names.push_back(name(item));
    return names;
}
} // namespace

std::string_view PluginPermissionText(PluginPermission permission) {
    switch (permission) {
    case PluginPermission::MapRead: return "读取地图的成员和当前编辑状态";
    case PluginPermission::MapEdit: return "修改它自己的地图成员和地图设置（可以撤销）";
    case PluginPermission::MapSave: return "保存地图时运行它的保存检查和脚本段";
    case PluginPermission::Process: return "启动外部程序";
    case PluginPermission::Network: return "联网";
    case PluginPermission::Native: return "加载原生 DLL（只限随编辑器发布的插件）";
    case PluginPermission::GameEnv: return "往测试局里加环境变量和载荷";
    }
    return {};
}

std::vector<std::string> PluginContributionLines(const PluginManifest& manifest) {
    const auto& c = manifest.contributes;
    std::vector<std::string> lines;
    if (!c.commands.empty())
        lines.push_back("命令面板：" + std::to_string(c.commands.size()) + " 条命令（"
            + Listed(Names(c.commands, [](const CommandDecl& item) { return item.title.empty() ? item.id : item.title; })) + "）");
    if (!c.mcpTools.empty())
        lines.push_back("Agent 工具：" + Listed(Names(c.mcpTools, [](const McpToolDecl& item) {
            return item.name + (item.tier == PluginPermission::MapEdit ? "（编辑）" : "（查询）");
        })));
    if (!c.saveValidators.empty()) lines.push_back("保存检查：" + std::to_string(c.saveValidators.size()) + " 个");
    if (!c.scriptSections.empty())
        lines.push_back("会往地图脚本里写代码：脚本段 " + Listed(Names(c.scriptSections, [](const ScriptSectionDecl& item) { return item.id; })));
    if (!c.ownedMembers.empty())
        lines.push_back("地图成员：" + Listed(Names(c.ownedMembers, [&](const OwnedMemberDecl& item) {
            return "audastra\\" + manifest.id + "\\" + item.path;
        })));
    if (!c.settings.empty()) lines.push_back("编辑器设置页");
    if (!c.mapSettings.empty())
        lines.push_back("地图设置页" + (c.mapSettings.front().title.empty() ? std::string() : "：" + c.mapSettings.front().title));
    if (!c.uiLibraries.empty())
        lines.push_back("函数库包：" + Listed(Names(c.uiLibraries, [](const UiLibraryDecl& item) { return item.id; })));
    if (!c.strings.empty()) lines.push_back("文字表：" + std::to_string(c.strings.size()) + " 个");
    if (!c.skills.empty()) lines.push_back("Agent 技能（Skill）：" + Listed(Names(c.skills, [](const FileDecl& item) { return item.path; })));
    if (!c.renderBackends.empty())
        lines.push_back("渲染后端：" + Listed(Names(c.renderBackends, [](const RenderBackendDecl& item) { return item.id; })));
    if (!c.assetChecks.empty())
        lines.push_back("资源检查提醒：" + Listed(Names(c.assetChecks, [](const AssetCheckDecl& item) { return item.code; })));
    if (!manifest.legacy.Empty()) lines.push_back("沿用已发布的成员、工具名或设置键（只限官方插件）");
    // 底层改动放在最后、逐项写明（平台设计 §8.4：插件页和确认框逐项列出它挂的每一处和要替换的每个服务）。
    if (!manifest.provides.empty()) lines.push_back("替换编辑器的部件：" + Listed(manifest.provides));
    if (manifest.unsafe)
        for (const auto& hook : manifest.unsafe->hooks) {
            static constexpr std::string_view kModeText[] = {"包住调用", "调用前", "调用后", "整个替掉"};
            lines.push_back("底层改动：" + hook.target + "（" + std::string(kModeText[static_cast<int>(hook.mode)]) + "）：" + hook.reason);
        }
    if (lines.empty()) lines.push_back("不往编辑器里加任何东西");
    return lines;
}

std::vector<std::pair<std::string, std::size_t>> PluginContributionCounts(const PluginContributions& c) {
    const std::vector<std::pair<std::string, std::size_t>> all{{"ownedMembers", c.ownedMembers.size()},
        {"settings", c.settings.size()}, {"mapSettings", c.mapSettings.size()}, {"commands", c.commands.size()},
        {"mcpTools", c.mcpTools.size()}, {"saveValidators", c.saveValidators.size()}, {"scriptSections", c.scriptSections.size()},
        {"uiLibraries", c.uiLibraries.size()}, {"strings", c.strings.size()}, {"skills", c.skills.size()},
        {"renderBackends", c.renderBackends.size()}, {"assetChecks", c.assetChecks.size()}};
    std::vector<std::pair<std::string, std::size_t>> counts;
    for (const auto& key : c.Keys())
        for (const auto& item : all)
            if (item.first == key) counts.push_back(item);
    return counts;
}

Status AppendPluginLog(const std::filesystem::path& file, std::string_view line) {
    std::error_code error;
    std::filesystem::create_directories(file.parent_path(), error);
    if (const auto size = std::filesystem::file_size(file, error); !error && size >= kPluginLogMaxBytes) {
        auto old = file;
        old.replace_filename(file.stem().wstring() + L".1" + file.extension().wstring());
        if (!MoveFileExW(file.c_str(), old.c_str(), MOVEFILE_REPLACE_EXISTING))
            return Status::Failure("Plugins", "PLUGIN_LOG_WRITE", "插件日志满了，旧日志没能改名。");
    }
    std::ofstream output(file, std::ios::binary | std::ios::app);
    output << PluginLedgerTimestamp() << ' ' << line << '\n';
    output.flush();
    if (!output) return Status::Failure("Plugins", "PLUGIN_LOG_WRITE", "插件日志没有写成。");
    return Status::Ok();
}

} // namespace War3Map::Plugins
