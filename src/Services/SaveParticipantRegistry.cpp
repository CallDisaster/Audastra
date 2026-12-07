#include "War3MapCore/Services/SaveParticipantRegistry.h"

#include "War3MapCore/Plugins/PluginManifest.h"

#include <utility>

namespace War3Map::Services {
namespace {
Status Fail(const char* code, std::string message) {
    return Status::Failure("Plugins.SaveParticipants", code, std::move(message));
}
} // namespace

Status SaveParticipantRegistry::Add(SaveParticipant participant, int order) {
    const std::string label = participant.pluginId + "/" + participant.id;
    if (participant.pluginId.empty() || participant.id.empty() || participant.id.size() > 64 || !participant.run)
        return Fail("SAVE_PARTICIPANT_INVALID", "保存参与者“" + label + "”缺少插件 id、参与者 id 或执行函数。");
    const bool core = participant.pluginId == Plugins::kCorePluginId;
    if (!core && !Plugins::ValidatePluginId(participant.pluginId).Succeeded())
        return Fail("SAVE_PARTICIPANT_INVALID", "保存参与者“" + label + "”的插件 id 不合法。");
    if (participant.hook != SaveHook::ContributeMembers) {
        if (!participant.writes.empty())
            return Fail("SAVE_PARTICIPANT_WRITES_OUTSIDE_CONTRIBUTE",
                "保存参与者“" + label + "”不在写入挂点，不能声明要写的成员。");
    } else {
        if (participant.writes.empty())
            return Fail("SAVE_PARTICIPANT_WRITES_MISSING", "保存参与者“" + label + "”在写入挂点，但没有声明要写的成员。");
        for (const auto& member : participant.writes) {
            if (Plugins::OwnedMemberKey(member).empty())
                return Fail("SAVE_PARTICIPANT_INVALID", "保存参与者“" + label + "”声明了空的成员路径。");
            if (core) continue;
            const auto* owner = owned_.FindByMember(member);
            if (!owner)
                return Fail("SAVE_PARTICIPANT_MEMBER_NOT_OWNED",
                    "保存参与者“" + label + "”声明写“" + member + "”，但这个成员不是插件“" + participant.pluginId + "”登记的自有成员。");
            if (owner->pluginId != participant.pluginId)
                return Fail("SAVE_PARTICIPANT_MEMBER_FOREIGN",
                    "保存参与者“" + label + "”声明写“" + member + "”，这个成员属于插件“" + owner->pluginId + "”。");
        }
    }
    auto pluginId = participant.pluginId;
    auto id = participant.id;
    return entries_.Add(std::move(pluginId), std::move(id), order, std::move(participant));
}

std::vector<SaveParticipant> SaveParticipantRegistry::Ordered() const {
    std::vector<SaveParticipant> participants;
    participants.reserve(entries_.Size());
    for (const auto& entry : entries_.Ordered()) participants.push_back(entry.item);
    return participants;
}

} // namespace War3Map::Services
