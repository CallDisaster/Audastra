#pragma once

#include <string_view>
#include <unordered_set>
#include <vector>

// 仅 ScriptBuild 内部使用。
namespace War3Map::Script::Detail {

// 脚本里用到、要按注入配置去查的名字：代码里的标识符，再加上改过名的函数原来叫什么。
// YDWE 的去泄漏库把 PolledWait 改成 YDWEPolledWaitNull，配置里仍然只写 PolledWait；YDWE 按片段查，所以对得上。
// 从编译过的脚本还原出来的地图会直接调用改过的名字。脚本自己定义了它的，不能再插一份。
template <class Token, class IsIdentifier>
[[nodiscard]] std::unordered_set<std::string_view> InjectionNames(const std::vector<Token>& tokens, IsIdentifier isIdentifier) {
    constexpr std::string_view before = "YDWE", after = "Null";
    const auto renamed = [&](std::string_view name) {
        return name.size() > before.size() + after.size() && name.starts_with(before) && name.ends_with(after);
    };
    std::unordered_set<std::string_view> names, own;
    for (std::size_t i = 0; i < tokens.size(); ++i) {
        if (!isIdentifier(tokens[i])) continue;
        const std::string_view name = tokens[i].text;
        names.insert(name);
        if (i && i + 1 < tokens.size() && tokens[i - 1].text == "function" && tokens[i + 1].text == "takes" && renamed(name)) own.insert(name);
    }
    std::vector<std::string_view> originals;
    for (const auto name : names)
        if (renamed(name) && !own.contains(name)) originals.push_back(name.substr(before.size(), name.size() - before.size() - after.size()));
    names.insert(originals.begin(), originals.end());
    return names;
}

} // namespace War3Map::Script::Detail
