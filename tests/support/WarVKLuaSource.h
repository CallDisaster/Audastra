#pragma once
// 测试用：WarVK 包里的 Lua 直接从源码 plugins/warvk/lua/ 读（AUDASTRA_WARVK_PACKAGE_SOURCE，tests/CMakeLists.txt 给），
// 交给数据通路的宿主（Plugins::SetOfficialLuaPackageForTesting）。生成 WarVK 脚本段、联动命令之前调一次；
// 重复调不重读。随包装配的 Lua 另由 PluginHostTests 的组装包检查核对。
#include "War3MapCore/Plugins/OfficialLua.h"
#include "War3MapCore/Plugins/PluginManifest.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Testing {

inline constexpr std::array<std::string_view, 3> kWarVKLuaFiles{"lua/main.lua", "lua/warvk/commands.lua", "lua/warvk/section.lua"};

inline std::vector<std::byte> WarVKSourceBytes(std::string_view relative) {
#ifdef AUDASTRA_WARVK_PACKAGE_SOURCE
    std::ifstream file(std::filesystem::path(AUDASTRA_WARVK_PACKAGE_SOURCE) / std::filesystem::path(std::string(relative)), std::ios::binary);
    if (!file) throw std::runtime_error("读不了 plugins/warvk/" + std::string(relative));
    const std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    std::vector<std::byte> bytes(text.size());
    std::transform(text.begin(), text.end(), bytes.begin(), [](char c) { return static_cast<std::byte>(c); });
    return bytes;
#else
    (void)relative;
    throw std::runtime_error("测试没有 AUDASTRA_WARVK_PACKAGE_SOURCE");
#endif
}

inline void UseWarVKLuaFromSource() {
    static bool done = false;
    if (done) return;
    const std::string_view manifestText =
        R"({"schema":1,"id":"warvk","name":"WarVK","version":"0.0.0","api":"^1.0","runtimes":{"lua":{"main":"lua/main.lua"}}})";
    std::vector<std::byte> manifestBytes(manifestText.size());
    std::transform(manifestText.begin(), manifestText.end(), manifestBytes.begin(), [](char c) { return static_cast<std::byte>(c); });
    auto manifest = Plugins::ParsePluginManifest(manifestBytes);
    if (!manifest.Succeeded() || !manifest.value) throw std::runtime_error("测试用的 WarVK 清单读不了");
    Plugins::OfficialLuaPackage package;
    package.manifest = std::move(*manifest.value);
    for (const auto relative : kWarVKLuaFiles) package.files.emplace(std::string(relative), WarVKSourceBytes(relative));
    Plugins::SetOfficialLuaPackageForTesting("warvk", std::move(package));
    done = true;
}

} // namespace War3Map::Testing
