#pragma once
// 插件贡献的通用登记表：按（插件 id, 贡献 id）唯一，重名报错而不是覆盖；
// 顺序由 order → 插件 id → 贡献 id 决定，与登记先后无关，保证同样的插件组合得到同样的执行顺序。

#include "War3MapCore/Types.h"

#include <algorithm>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace War3Map::Plugins {

template <class T>
class ContributionRegistry {
public:
    struct Entry {
        std::string pluginId;
        std::string id;
        int order = 0;
        T item;
    };

    [[nodiscard]] Status Add(std::string pluginId, std::string id, int order, T item) {
        if (pluginId.empty() || id.empty())
            return Status::Failure("Plugins", "PLUGIN_CONTRIBUTION_INVALID", "贡献缺少插件 id 或贡献 id。");
        if (Find(pluginId, id))
            return Status::Failure("Plugins", "PLUGIN_CONTRIBUTION_DUPLICATE",
                "插件“" + pluginId + "”重复登记了“" + id + "”。");
        Entry entry{std::move(pluginId), std::move(id), order, std::move(item)};
        const auto position = std::upper_bound(entries_.begin(), entries_.end(), entry, Before);
        entries_.insert(position, std::move(entry));
        ++revision_;
        return Status::Ok();
    }

    // 停用插件时整体移除它的贡献。
    void RemovePlugin(std::string_view pluginId) {
        const auto removed = std::erase_if(entries_, [&](const Entry& entry) { return entry.pluginId == pluginId; });
        if (removed != 0) ++revision_;
    }

    [[nodiscard]] const Entry* Find(std::string_view pluginId, std::string_view id) const {
        const auto found = std::find_if(entries_.begin(), entries_.end(),
            [&](const Entry& entry) { return entry.pluginId == pluginId && entry.id == id; });
        return found == entries_.end() ? nullptr : &*found;
    }

    [[nodiscard]] std::span<const Entry> Ordered() const noexcept { return entries_; }
    [[nodiscard]] std::size_t Size() const noexcept { return entries_.size(); }
    // 每次增删加一，供缓存判断是否需要重建。
    [[nodiscard]] std::uint64_t Revision() const noexcept { return revision_; }

private:
    static bool Before(const Entry& left, const Entry& right) {
        return std::tie(left.order, left.pluginId, left.id) < std::tie(right.order, right.pluginId, right.id);
    }

    std::vector<Entry> entries_;
    std::uint64_t revision_ = 0;
};

} // namespace War3Map::Plugins
