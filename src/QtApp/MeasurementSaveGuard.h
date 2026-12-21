#pragma once
#include <filesystem>
#include <string>
#include <system_error>

namespace War3Map::QtApp {
// --measure-world-save 会把打开的地图写回原文件，只许用在测量副本上：地图必须直接放在测量输出目录或它的上一级目录里。
// 按实际路径比较（符号链接、目录联接先解析到真身），有多个硬链接的文件也拒绝（写回会改到另一个名字下的原图）。
// 允许时返回空串，否则返回原因。输出目录可以还没建。
[[nodiscard]] inline std::string MeasurementSaveRefusal(const std::filesystem::path& map, const std::filesystem::path& output) {
    namespace fs = std::filesystem;
    std::error_code error;
    if (map.empty() || output.empty()) return "没有给出地图或测量输出目录。";
    const auto file = fs::canonical(map, error);
    if (error || !fs::is_regular_file(file, error) || error) return "找不到地图文件，或无法解析它的实际路径。";
    const auto links = fs::hard_link_count(file, error);
    if (error || links != 1) return "地图文件有其它硬链接，写回会改到别处的文件。";
    auto directory = fs::weakly_canonical(fs::absolute(output, error), error);
    if (error) return "无法解析测量输出目录的实际路径。";
    if (!directory.has_filename()) directory = directory.parent_path(); // 去掉结尾的分隔符，免得“上一级”还是它自己
    const auto home = file.parent_path();
    for (const auto& allowed : {directory, directory.parent_path()}) {
        std::error_code compare;
        if (fs::is_directory(allowed, compare) && !compare && fs::equivalent(home, allowed, compare) && !compare) return {};
    }
    return "地图不在测量输出目录或它的上一级目录里；这个开关会写回地图文件，只能用在测量副本上。";
}
} // namespace War3Map::QtApp
