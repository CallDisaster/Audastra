// 给作者看的插件说明：权限白话、插件会加什么、贡献计数，以及插件日志。
#include "War3MapCore/Plugins/PluginDescription.h"

#include "War3MapCore/Plugins/HookChain.h"
#include "War3MapCore/Plugins/PluginReliability.h"

#include <windows.h>

#include <algorithm>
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

std::string_view PluginHookModeText(PluginHookMode mode) {
    switch (mode) {
    case PluginHookMode::Around: return "包住调用";
    case PluginHookMode::Before: return "调用前";
    case PluginHookMode::After: return "调用后";
    case PluginHookMode::Replace: return "整个替掉";
    }
    return "包住调用";
}

std::vector<std::string> PluginInternalsSummaries(std::span<const PluginRecord> records) {
    std::vector<HookInfo> all;
    for (const auto& record : records)
        if (record.manifest && record.manifest->unsafe)
            for (const auto& hook : record.manifest->unsafe->hooks)
                all.push_back({record.id, hook.target, hook.reason, hook.mode, hook.priority});
    const auto conflicts = FindHookConflicts(all, {});
    std::vector<std::string> summaries;
    for (const auto& record : records) {
        std::vector<std::string> parts;
        if (record.manifest) {
            for (const auto& service : record.manifest->provides) parts.push_back("替换 " + service);
            if (record.manifest->unsafe)
                for (const auto& hook : record.manifest->unsafe->hooks) {
                    auto part = hook.target + "（" + std::string(PluginHookModeText(hook.mode)) + "）";
                    std::vector<std::string> others;
                    for (const auto& other : all)
                        if (other.target == hook.target && other.pluginId != record.id) others.push_back(other.pluginId);
                    const bool conflicted = std::any_of(conflicts.begin(), conflicts.end(), [&](const HookConflict& conflict) {
                        return conflict.target == hook.target; });
                    if (!others.empty()) part += (conflicted ? "，冲突：和 " : "，和 ") + Listed(others) + " 在同一处";
                    parts.push_back(std::move(part));
                }
        }
        std::string summary;
        for (const auto& part : parts) summary += (summary.empty() ? "" : "；") + part;
        summaries.push_back(std::move(summary));
    }
    return summaries;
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
    if (!c.lightingProviders.empty())
        lines.push_back("视口光照：" + Listed(Names(c.lightingProviders, [](const LightingProviderDecl& item) { return item.id; })));
    if (!c.assetChecks.empty())
        lines.push_back("资源检查提醒：" + Listed(Names(c.assetChecks, [](const AssetCheckDecl& item) { return item.code; })));
    if (!manifest.legacy.Empty()) lines.push_back("沿用已发布的成员、工具名或设置键（只限官方插件）");
    // 底层改动放在最后、逐项写明（平台设计 §8.4：插件页和确认框逐项列出它挂的每一处和要替换的每个服务）。
    if (!manifest.provides.empty()) lines.push_back("替换编辑器的部件：" + Listed(manifest.provides));
    if (manifest.unsafe)
        for (const auto& hook : manifest.unsafe->hooks)
            lines.push_back("底层改动：" + hook.target + "（" + std::string(PluginHookModeText(hook.mode)) + "）：" + hook.reason);
    if (lines.empty()) lines.push_back("不往编辑器里加任何东西");
    return lines;
}

std::vector<std::pair<std::string, std::size_t>> PluginContributionCounts(const PluginContributions& c) {
    const std::vector<std::pair<std::string, std::size_t>> all{{"ownedMembers", c.ownedMembers.size()},
        {"settings", c.settings.size()}, {"mapSettings", c.mapSettings.size()}, {"commands", c.commands.size()},
        {"mcpTools", c.mcpTools.size()}, {"saveValidators", c.saveValidators.size()}, {"scriptSections", c.scriptSections.size()},
        {"uiLibraries", c.uiLibraries.size()}, {"strings", c.strings.size()}, {"skills", c.skills.size()},
        {"renderBackends", c.renderBackends.size()}, {"assetChecks", c.assetChecks.size()}, {"nativeTools", c.nativeTools.size()},
        {"lightingProviders", c.lightingProviders.size()}};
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
