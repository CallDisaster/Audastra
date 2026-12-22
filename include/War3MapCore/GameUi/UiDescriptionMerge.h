#pragma once

#include "War3MapCore/GameUi/UiDescription.h"

namespace War3Map::GameUi {

// 两个人各自改过的同一份界面合成一份。
struct UiDescriptionMerge {
    struct Clash { std::string id, field; }; // 哪个框架、数值、状态或事件的哪一项；整个删掉时 field 为空
    UiDescription description;
    std::vector<Clash> clashes; // 两边都改过、没有用上 second 的地方
    std::vector<std::pair<std::string, std::string>> renamed; // 两边新建了编号相同的：second 那个从什么改成了什么
};
// base 是共同的起点。只有一边改过的都留下，同一项两边都改了用 first 的；一边删掉、另一边改过或还用着的留下。
// 合不出一份合法的描述时为空，由调用方整份取 first。
[[nodiscard]] std::optional<UiDescriptionMerge> MergeUiDescriptions(const UiDescription& base, const UiDescription& first, const UiDescription& second);

} // namespace War3Map::GameUi
