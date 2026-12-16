#include "War3MapCore/Plugins/OfficialNativeParts.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <set>

namespace War3Map::Plugins {
namespace {

using enum OfficialNativePartKind;
constexpr std::string_view kToolRemoval = "R5：处理函数搬进 WarVK 的原生 DLL（AudastraHostV1）后删除";

constexpr std::array<OfficialNativePart, 13> kParts{{
    {"warvk", AgentTool, "map_test_prepare_warvk_link", kToolRemoval},
    {"warvk", AgentTool, "map_warvk_get", kToolRemoval},
    {"warvk", AgentTool, "map_warvk_set", kToolRemoval},
    {"warvk", AgentTool, "map_warvk_far_doodad_set", kToolRemoval},
    {"warvk", AgentTool, "world_surface_material_list", kToolRemoval},
    {"warvk", AgentTool, "world_surface_material_get", kToolRemoval},
    {"warvk", AgentTool, "world_surface_material_set", kToolRemoval},
    {"warvk", AgentTool, "world_surface_material_remove", kToolRemoval},
    {"warvk", AgentTool, "world_surface_material_validate", kToolRemoval},
    {"warvk", AgentTool, "world_surface_material_detail_list", kToolRemoval},
    {"warvk", AgentTool, "world_surface_material_detail_set", kToolRemoval},
    {"warvk", AgentTool, "world_surface_material_detail_remove", kToolRemoval},
    {"warvk", MapSettingsLogic, "warvk", "R5：地形量做成宿主值、云海盒提示改成描述里的检查后删除"},
}};

Result<InstalledNativeTool> Fail(std::string message) {
    return Result<InstalledNativeTool>::Failure("Plugins", "PLUGIN_NATIVE_TOOL_INVALID", "原生 Agent 工具描述：" + std::move(message));
}

bool ToolName(const std::string& name) {
    if (name.empty() || name.size() > 64 || name.front() < 'a' || name.front() > 'z') return false;
    return std::all_of(name.begin(), name.end(), [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; });
}

} // namespace

std::span<const OfficialNativePart> OfficialNativeParts() { return kParts; }

std::vector<std::string_view> OfficialNativeToolNames(std::string_view pluginId) {
    std::vector<std::string_view> names;
    for (const auto& part : kParts)
        if (part.pluginId == pluginId && part.kind == AgentTool) names.push_back(part.name);
    return names;
}

Result<InstalledNativeTool> ParseInstalledNativeTool(std::span<const std::byte> bytes) {
    if (bytes.size() > kNativeToolFileMaxBytes) return Fail("文件超过 64 KiB。");
    const auto json = nlohmann::json::parse(reinterpret_cast<const char*>(bytes.data()),
        reinterpret_cast<const char*>(bytes.data()) + bytes.size(), nullptr, false);
    if (json.is_discarded() || !json.is_object()) return Fail("不是 JSON 对象。");
    static constexpr std::array<std::string_view, 5> kKeys{"name", "description", "permission", "properties", "required"};
    for (const auto& [key, value] : json.items())
        if (std::find(kKeys.begin(), kKeys.end(), key) == kKeys.end()) return Fail("不认识的键“" + key + "”。");
    InstalledNativeTool tool;
    const auto text = [&](std::string_view key, std::size_t limit, std::string& out) {
        const auto found = json.find(std::string(key));
        if (found == json.end() || !found->is_string()) return false;
        out = found->get<std::string>();
        return !out.empty() && out.size() <= limit;
    };
    if (!text("name", 64, tool.name) || !ToolName(tool.name)) return Fail("name 只用小写字母、数字和下划线，以字母开头，最多 64 个字符。");
    if (!text("description", 4096, tool.description)) return Fail(tool.name + " 的 description 要有，最多 4096 字节。");
    if (!text("permission", 16, tool.permission)
        || (tool.permission != "query" && tool.permission != "edit" && tool.permission != "external"))
        return Fail(tool.name + " 的 permission 只能是 query、edit 或 external。");
    const auto properties = json.find("properties");
    if (properties == json.end() || !properties->is_object()) return Fail(tool.name + " 的 properties 要是对象。");
    for (const auto& [key, value] : properties->items()) {
        if (key == "project_identity" || key == "expected_revision" || key == "binding_token")
            return Fail(tool.name + " 的 properties 不写 " + key + "，由工具宿主补上。");
        if (!value.is_object()) return Fail(tool.name + " 的参数 " + key + " 要是对象。");
    }
    tool.properties = properties->dump();
    const auto required = json.find("required");
    if (required == json.end() || !required->is_array()) return Fail(tool.name + " 的 required 要是数组（可以为空）。");
    std::set<std::string> seen;
    for (const auto& item : *required) {
        if (!item.is_string() || !properties->contains(item.get<std::string>()) || !seen.insert(item.get<std::string>()).second)
            return Fail(tool.name + " 的 required 只能列 properties 里的参数，不重复。");
        tool.required.push_back(item.get<std::string>());
    }
    return Result<InstalledNativeTool>::Success(std::move(tool));
}

} // namespace War3Map::Plugins
