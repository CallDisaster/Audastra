#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace War3Map::Services {

// 测试时另外装进游戏、会参加计算的：地图里的 Lua 用哪个环境跑，扩展函数库是哪些文件。
// 每台电脑各按自己装了什么来挑，几台电脑打一局时要拿来比：不一样的话就各算各的。
struct MapTestExtras {
    enum class Engine : std::uint8_t {
        None,
        Own,  // 编辑器自带的 Lua 环境
        Ydwe, // YDWE 的运行库，Lua 引擎也用它的
        Kkwe, // KKWE 的运行库，按它启用了的插件
    };
    struct File {
        std::string name;       // 小写，不带文件夹
        std::uint64_t mark = 0; // 内容的指纹：SHA-256 的前 8 个字节
        static void Fields(auto& self, auto& archive) { archive(self.name, self.mark); }
        bool operator==(const File&) const = default;
    };
    Engine engine = Engine::None;
    std::vector<File> files; // 按名字排好
    static void Fields(auto& self, auto& archive) { archive(self.engine, self.files); }
    bool operator==(const MapTestExtras&) const = default;
};
inline constexpr const char* kMapTestOwnLuaFile = "audastra-warcraft-bootstrap.dll"; // 自带的 Lua 环境就在启动组件里

} // namespace War3Map::Services
