#include "War3MapCore/Services/PluginSaveValidators.h"

#include "War3MapCore/Plugins/OwnedMembers.h"
#include "War3MapCore/Plugins/PluginDiagnostics.h"
#include "War3MapCore/Text/SourceEncoding.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <memory>
#include <set>
#include <string>
#include <utility>

namespace War3Map::Services {
namespace {

using Json = nlohmann::json;

constexpr std::size_t kMaxNameBytes = 2 * 1024 * 1024;       // 交给插件的成员名合计
constexpr std::size_t kMaxReadBytes = 16 * 1024 * 1024;      // 一次 audastra.save.read
constexpr std::size_t kMaxTotalReadBytes = 48 * 1024 * 1024; // 一个检查里合计

// 不是 UTF-8 的名字放不进 JSON，不列；插件按名字读不到它们，也不会把它们当成别的成员。
Json Names(const std::vector<std::string>& names, std::size_t& budget, bool& truncated) {
    auto list = Json::array();
    for (const auto& name : names) {
        if (!Text::IsUtf8(name)) continue;
        if (name.size() > budget) { truncated = true; break; }
        budget -= name.size();
        list.push_back(name);
    }
    return list;
}

Status Validate(const Plugins::PluginSavePackage& package, const Plugins::SaveValidatorDecl& decl, SaveParticipantContext& context) {
    const auto& task = context.Task();
    const auto& manifest = package.manifest;
    std::set<std::string> replaced, removed;
    std::vector<std::string> members, changed;
    for (const auto& name : task.removals) removed.insert(Plugins::OwnedMemberKey(name));
    for (const auto& member : task.replacements) {
        if (!replaced.insert(Plugins::OwnedMemberKey(member.name)).second) continue;
        changed.push_back(member.name);
        members.push_back(member.name);
    }
    for (const auto& member : context.Source().Members())
        if (const auto key = Plugins::OwnedMemberKey(member.name); !removed.contains(key) && !replaced.contains(key)) members.push_back(member.name);
    std::sort(members.begin(), members.end());

    std::size_t budget = kMaxNameBytes;
    bool truncated = false;
    Json input{{"check", decl.id}, {"inPlace", task.inPlace}};
    input["changed"] = Names(changed, budget, truncated);
    input["removed"] = Names(task.removals, budget, truncated);
    input["members"] = Names(members, budget, truncated);
    input["membersTruncated"] = truncated;

    Plugins::PluginLuaServices services;
    const auto permitted = [&](Plugins::PluginPermission permission) {
        return std::find(manifest.permissions.begin(), manifest.permissions.end(), permission) != manifest.permissions.end();
    };
    const bool mayRead = permitted(Plugins::PluginPermission::MapRead) || permitted(Plugins::PluginPermission::MapEdit);
    std::size_t readBudget = kMaxTotalReadBytes;
    services.saveRead = [&](std::string_view name) -> Result<std::optional<std::string>> {
        using R = Result<std::optional<std::string>>;
        if (!mayRead) return R::Failure("Plugins", "PLUGIN_SAVE_READ_DENIED", "插件清单没有申请 map.read 权限。");
        const auto key = Plugins::OwnedMemberKey(name);
        const auto take = [&](std::span<const std::byte> bytes) -> R {
            if (bytes.size() > kMaxReadBytes || bytes.size() > readBudget)
                return R::Failure("Plugins", "PLUGIN_SAVE_READ_TOO_LARGE", "成员太大，或者这个检查已经读了太多内容。");
            readBudget -= bytes.size();
            return R::Success(std::optional<std::string>(std::in_place, reinterpret_cast<const char*>(bytes.data()), bytes.size()));
        };
        for (const auto& member : task.replacements)
            if (Plugins::OwnedMemberKey(member.name) == key) return take(member.data);
        if (removed.contains(key) || !context.Source().HasMember(name)) return R::Success(std::nullopt);
        const auto bytes = context.Source().ReadMember(name);
        if (!bytes.Succeeded() || !bytes.value) return {std::nullopt, bytes.diagnostics};
        return take(*bytes.value);
    };

    const auto warn = [&](const std::string& why) {
        return Status{{{DiagnosticSeverity::Warning, "Plugins", "PLUGIN_SAVE_CHECK_FAILED",
            Plugins::PluginMention(manifest.id) + "的保存检查“" + decl.id + "”没有跑成：" + why + "这次保存不受它影响。", std::nullopt}}};
    };
    const auto result = Plugins::CallPluginSaveLua(package, decl.handler, input.dump(), std::move(services));
    if (!result.Succeeded() || !result.value) {
        std::string why;
        for (const auto& diagnostic : result.diagnostics) why += diagnostic.message;
        return warn(why);
    }
    // 空的 Lua 表交过来是 {}。
    if (*result.value == "null" || *result.value == "{}") return Status::Ok();
    Status status;
    if (const auto why = Plugins::ReadReportedDiagnostics(manifest.id, *result.value, "SaveCheck", status.diagnostics))
        return warn("返回的内容读不懂（" + *why + "）。");
    return status;
}

} // namespace

std::vector<SaveParticipant> PluginSaveValidators(const Plugins::PluginSavePackages& packages) {
    std::vector<SaveParticipant> participants;
    for (const auto& package : packages) {
        for (const auto& decl : package->manifest.contributes.saveValidators) {
            SaveParticipant participant;
            participant.pluginId = package->manifest.id;
            participant.id = decl.id;
            participant.hook = SaveHook::Validate;
            participant.testCopy = false;
            participant.run = [package, decl](SaveParticipantContext& context) { return Validate(*package, decl, context); };
            participants.push_back(std::move(participant));
        }
    }
    // 和登记表一样：插件 id、检查 id 的顺序，与加载先后无关。
    std::sort(participants.begin(), participants.end(), [](const SaveParticipant& left, const SaveParticipant& right) {
        return std::tie(left.pluginId, left.id) < std::tie(right.pluginId, right.id);
    });
    return participants;
}

} // namespace War3Map::Services
