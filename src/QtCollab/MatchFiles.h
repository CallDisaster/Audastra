#pragma once

#include <filesystem>
#include <string>

// 一起测试时收来的地图，按内容取名：同一份测试第二次就不用再传。房主和来宾都这样放。
namespace War3Map::QtCollab::MatchFiles {

[[nodiscard]] std::filesystem::path FileOf(const std::filesystem::path& folder, const std::string& sha256);
[[nodiscard]] bool Here(const std::filesystem::path& folder, const std::string& sha256); // 有，而且内容对。要读完整份，放在后台做
void DropOthers(const std::filesystem::path& folder, const std::string& sha256);          // 以前测试留下的不要了

} // namespace War3Map::QtCollab::MatchFiles
