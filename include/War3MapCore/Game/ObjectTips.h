#pragma once

#include <cstddef>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>

// YDWE / KKWE 自带的技能说明（ydwetip.txt）：伤害类型、法球和攻击特效的关系、已知的问题等，按技能编号写。
//
// 运行时从作者自己的 YDWE / KKWE 目录读，不随编辑器分发；没有这个目录时没有说明。
//   新布局：share/<语言>/ydwe/ydwetip.txt    旧布局（YDWE 1.31、KKWE 等）：share/mpq/units/ui/ydwetip.txt
namespace War3Map::Game {

class ObjectTips {
public:
    // [编号] 段里的 YDWEtip="…"。同一编号先加入的优先；空的说明不收。
    void AddText(std::string_view text);
    [[nodiscard]] const std::string* Find(std::string_view rawcode) const;
    [[nodiscard]] std::size_t Size() const noexcept { return tips_.size(); }

private:
    std::map<std::string, std::string, std::less<>> tips_;
};

// toolRoot 的写法与 YdweOverlayRoots 相同：YDWE 根目录、其 ui 子目录或旧布局的 share/mpq。
[[nodiscard]] ObjectTips LoadObjectTips(const std::filesystem::path& toolRoot, std::string_view language = "zh-CN");

} // namespace War3Map::Game
