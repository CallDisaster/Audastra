#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

// 路径和系统错误写进提示、日志和报告时的文字，一律 UTF-8。
// 不要用 path.string() 和 error_code::message()：它们是系统编码，中文会显示成乱码，系统编码里没有的字还会抛异常。
namespace War3Map::IO {

[[nodiscard]] inline std::string PathUtf8(const std::filesystem::path& path) {
    const std::u8string utf8 = path.u8string();
    return {reinterpret_cast<const char*>(utf8.data()), utf8.size()};
}

// 使用 generic 分隔符（'/'）；与原先 Workspace/EditorSession 的路径身份一致。
[[nodiscard]] inline std::string GenericPathUtf8(const std::filesystem::path& path) {
    const std::u8string utf8 = path.generic_u8string();
    return {reinterpret_cast<const char*>(utf8.data()), utf8.size()};
}

// UTF-8 文本转路径。std::filesystem::path(std::string) 在 Windows 上按系统 ANSI 代码页解读，含中文会变成别的路径。
[[nodiscard]] inline std::filesystem::path PathFromUtf8(std::string_view utf8) {
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

[[nodiscard]] inline std::string SystemErrorText(const std::error_code& error) {
    return "Windows 错误 " + std::to_string(error.value());
}

} // namespace War3Map::IO
