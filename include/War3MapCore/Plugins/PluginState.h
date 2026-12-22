#pragma once
// 插件状态区（平台设计 §11.3）：每个插件一张内存里的键值表，值是 JSON 文本；不存盘，换工程不清。
// Lua 用 audastra.state.get/set，原生提供者用 AudastraHostV1.stateGet/stateSet，两边读写同一张表。
// 状态区或本插件的编辑器设置每被写一次，插件修订号加 1；world.lighting 的输入带这个修订号，宿主据此决定重不重调。
// 线程安全（加锁）；不依赖 Qt。

#include "War3MapCore/Types.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>

namespace War3Map::Plugins {

inline constexpr std::size_t kPluginStateMaxKeys = 256;
inline constexpr std::size_t kPluginStateMaxValueBytes = 16 * 1024;
inline constexpr std::size_t kPluginStateMaxKeyBytes = 128;

// 键：1–128 字节，字母、数字和 . _ -，不以点开头或结尾、没有连续的点。
[[nodiscard]] bool IsPluginStateKey(std::string_view key) noexcept;

// 一张键值表，上限和校验都在这里。编辑器给每个插件留一张（下面的函数）；保存时运行的 Lua 用自己的新表。
class PluginStateTable final {
public:
    [[nodiscard]] std::optional<std::string> Get(std::string_view key) const;
    // valueJson 要是合法的 JSON；"null" 删除这个键。超过键数或单值上限、键不合法时失败，状态不变。
    // changed 写明内容有没有变（可以为空）。
    Status Set(std::string_view key, std::string_view valueJson, bool* changed = nullptr);

private:
    std::map<std::string, std::string, std::less<>> values_;
};

[[nodiscard]] std::optional<std::string> PluginStateGet(std::string_view pluginId, std::string_view key);
Status PluginStateSet(std::string_view pluginId, std::string_view key, std::string_view valueJson);
[[nodiscard]] std::uint64_t PluginRevision(std::string_view pluginId);
// 插件的编辑器设置被写时由宿主调用（Lua 的 audastra.settings.set、设置页）。
void BumpPluginRevision(std::string_view pluginId);
// 状态区或设置变了以后调用（在写的那个线程上，锁外）；宿主用它安排重算。传空函数取消。
using PluginStateListener = std::function<void(std::string_view pluginId, std::string_view key)>;
void SetPluginStateListener(PluginStateListener listener);
void ClearPluginStateForTesting();

} // namespace War3Map::Plugins
