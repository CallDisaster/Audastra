#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace War3Map::IO {

// 别的程序开着一个文件、不让人换掉它时，是哪些程序。
struct FileHolders {
    bool held = false;                 // 现在换不掉
    std::vector<std::string> programs; // 给作者看的名字，像“World Editor（worldedit.exe）”；查不出来时为空
    // 放在一句话开头用：“甲、乙”；查不出来时是“别的程序”。
    [[nodiscard]] std::string Names() const;
};

// 用能换掉它的权限开一下，马上关上；不读也不写。没有这个文件，或者换不掉是因为别的原因时，held 是 false。
[[nodiscard]] FileHolders WhoHolds(const std::filesystem::path& path);

} // namespace War3Map::IO
