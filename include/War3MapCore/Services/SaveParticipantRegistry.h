#pragma once
// 插件保存参与者的登记表。登记时核对：
// - （插件 id, 参与者 id）唯一，重复登记拒绝；
// - ContributeMembers 必须声明要写的成员，且每个成员都登记在同一插件名下的自有成员表里（core 不受此限）；
//   没人登记的成员（例如 war3map.j）和别的插件的成员都拒绝；
// - 其他挂点不写成员，声明了写入也拒绝；
// - 执行顺序由 order → 插件 id → 参与者 id 决定，与登记先后无关；同一挂点内按此顺序执行。

#include "War3MapCore/Plugins/ContributionRegistry.h"
#include "War3MapCore/Plugins/OwnedMembers.h"
#include "War3MapCore/Services/MapSaveService.h"

#include <cstddef>
#include <string_view>
#include <vector>

namespace War3Map::Services {

class SaveParticipantRegistry {
public:
    // 自有成员表须比本登记表活得久；归属在登记时核对一次。
    explicit SaveParticipantRegistry(const Plugins::OwnedMemberRegistry& ownedMembers) noexcept : owned_(ownedMembers) {}

    [[nodiscard]] Status Add(SaveParticipant participant, int order = 0);
    void RemovePlugin(std::string_view pluginId) { entries_.RemovePlugin(pluginId); }

    // 按确定顺序复制出全部参与者，供 MapSaveTask::participants 使用。
    [[nodiscard]] std::vector<SaveParticipant> Ordered() const;
    [[nodiscard]] std::size_t Size() const noexcept { return entries_.Size(); }

private:
    const Plugins::OwnedMemberRegistry& owned_;
    Plugins::ContributionRegistry<SaveParticipant> entries_;
};

} // namespace War3Map::Services
