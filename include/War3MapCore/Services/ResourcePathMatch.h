#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Services {

// 一段内容里写没写到某个资源的路径。不分大小写，/ 和 \ 一样，连着的几个反斜杠（脚本里的写法）算一个；
// 扩展名照游戏找文件的办法放宽，.mdl 和 .mdx、.blp 和 .tga 算同一个。路径两头要断开，a\foo.mdx 里不算写到了 foo.mdx。
class ResourcePathMatcher {
public:
    explicit ResourcePathMatcher(std::string_view path);
    // 只看文件名，不管在哪个文件夹。
    [[nodiscard]] static ResourcePathMatcher ForFileName(std::string_view name);

    // 整理成查找用的样子。一份内容只整理一次，可以拿去查好几个路径。
    [[nodiscard]] static std::string Normalize(std::string_view content);
    // 整理过的内容里写了几次。模型和贴图没写扩展名、但是带着文件夹的也算；Lua 文件按模块名加载的也算：
    // require "a.b"、Cheat("exec-lua: \"a.b\"")，还有写在表里、带着文件夹的模块名。
    [[nodiscard]] std::size_t Count(std::string_view normalized) const;
    // 整理过的一个值就是这个路径，用逗号隔开几个的有一个是就算。没写扩展名的同样算：
    // 物编和触发器的参数里这样写，游戏都找得到。
    [[nodiscard]] bool IsValue(std::string_view normalized) const;

private:
    ResourcePathMatcher() = default;
    std::string stem_;                    // 去掉扩展名的路径（或文件名）
    std::vector<std::string> extensions_; // 带点的扩展名，别处可能写成的几种都在
    bool fileNameOnly_ = false;
    bool module_ = false; // Lua 文件
};

// 有些文件谁也不写它的路径，是游戏跟着另一个文件自己去找的：按钮图标的暂停图标（DISBTN… 跟着 BTN…，只认文件名），
// 模型的肖像（…_Portrait.mdx 跟着同名的模型）。
struct ResourceCompanion {
    std::string name; // 它跟着的那个文件：图标只有文件名，模型是完整路径
    ResourcePathMatcher matcher;
};
[[nodiscard]] std::optional<ResourceCompanion> FindResourceCompanion(std::string_view path);

// 装饰物和可破坏物有几种变化时，物编里只写 Rock.mdx，第几种变化读的是带编号的 Rock0.mdx、Rock1.mdx……
struct ResourceVariation {
    std::string name; // 物编里写的那个模型
    ResourcePathMatcher matcher;
    std::uint32_t number = 0; // 第几种变化，从 0 数起
};
// 这个文件可能是哪个模型的第几种变化。名字末尾的数字不止一种拆法：Tree12.mdx 是 Tree 的 12，也可能是 Tree1 的 2。
[[nodiscard]] std::vector<ResourceVariation> FindResourceVariations(std::string_view path);

} // namespace War3Map::Services
