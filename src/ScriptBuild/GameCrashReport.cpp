#include "War3MapCore/Script/GameCrashReport.h"

#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Text/TextUtil.h"

#include <array>
#include <sstream>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#endif

namespace War3Map::Script {
namespace {
constexpr std::size_t kMaximumBytes = 256 * 1024, kMaximumReasons = 6, kMaximumStack = 16, kMaximumLine = 300;

// 报告是英文的，只留可见的 ASCII；中文只会出现在用不上的路径里。
std::string Visible(std::string_view text) {
    std::string out;
    for (const char c : text.substr(0, kMaximumLine)) out += c >= 0x20 && c < 0x7f ? c : c == '\t' || c == '\r' ? ' ' : '?';
    return Text::TrimAsciiControlSpaceCopy(out);
}

// 73307840 003EF814 0001:00196840 C:\…\Game.dll → Game.dll 0001:00196840
std::string StackEntry(const std::string& line) {
    std::istringstream row(line);
    std::string address, frame, logical, module;
    row >> address >> frame >> logical;
    std::getline(row, module);
    if (const auto slash = module.find_last_of("\\/"); slash != std::string::npos) module.erase(0, slash + 1);
    module = Text::TrimAsciiControlSpaceCopy(module);
    return logical.find(':') == std::string::npos || module.empty() ? std::string() : module + ' ' + logical;
}
} // namespace

std::optional<GameCrashReport> ParseGameCrashReport(std::string_view text) {
    GameCrashReport report;
    enum class Part { Header, Reasons, Details, Stack } part = Part::Header;
    while (!text.empty()) {
        const auto end = text.find('\n');
        const auto line = Visible(text.substr(0, end));
        text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
        if (part == Part::Header) {
            if (line.find("encountered a critical error") != std::string::npos) part = Part::Reasons;
        } else if (part == Part::Reasons) {
            // 原因写到版本号、玩家表或分隔线为止。
            if (line.starts_with("War3Build") || line.starts_with("Played ") || line.starts_with("---")) part = Part::Details;
            else if (!line.empty() && line != "FATAL ERROR!" && !line.starts_with("Program:") && report.reasons.size() < kMaximumReasons)
                report.reasons.push_back(line);
        } else if (part == Part::Details) {
            if (line.starts_with("Address ") && line.ends_with(" Module")) part = Part::Stack;
        } else {
            const auto entry = StackEntry(line);
            if (entry.empty() && !report.stack.empty()) break;
            if (!entry.empty()) report.stack.push_back(entry);
            if (report.stack.size() == kMaximumStack) break;
        }
    }
    return report.reasons.empty() && report.stack.empty() ? std::nullopt : std::optional(std::move(report));
}

std::optional<GameCrashReport> FindGameCrashReport(const std::filesystem::path& gameDirectory,
    std::filesystem::file_time_type since) {
    std::vector<std::filesystem::path> folders{gameDirectory / "Errors"};
#ifdef _WIN32
    // 游戏装在 Program Files 里、没有写权限时，Windows 把它写的文件转存到这里。
    std::array<wchar_t, 32768> local{};
    if (const auto length = GetEnvironmentVariableW(L"LOCALAPPDATA", local.data(), static_cast<DWORD>(local.size())); length && length < local.size())
        folders.push_back(std::filesystem::path(local.data()) / "VirtualStore" / gameDirectory.relative_path() / "Errors");
#endif
    std::filesystem::path newest;
    for (const auto& folder : folders) {
        std::error_code error;
        for (std::filesystem::directory_iterator entry(folder, error), end; !error && entry != end; entry.increment(error)) {
            if (!Text::LowerAscii(IO::PathUtf8(entry->path().filename())).ends_with("crash.txt")) continue;
            std::error_code unreadable;
            const auto written = entry->last_write_time(unreadable);
            if (unreadable || written < since) continue;
            newest = entry->path(); since = written;
        }
    }
    if (newest.empty()) return std::nullopt;
    const auto bytes = IO::ReadFileBytes(newest, kMaximumBytes);
    if (!bytes.Succeeded() || !bytes.value) return std::nullopt;
    auto report = ParseGameCrashReport({reinterpret_cast<const char*>(bytes.value->data()), bytes.value->size()});
    if (report) report->file = std::move(newest);
    return report;
}

std::string GameCrashReport::Summary() const {
    std::string text = reasons.empty() ? std::string() : reasons.front();
    if (constexpr std::string_view prefix = "Exception:"; text.starts_with(prefix)) {
        text = Text::TrimAsciiControlSpaceCopy(std::string_view(text).substr(prefix.size()));
        if (const auto at = text.find(" at "); at != std::string::npos) text.erase(at);
    }
    if (!stack.empty()) text += (text.empty() ? "" : "，") + stack.front();
    return text;
}

// YDWE 1.32.13 的 ydwar3.dll 在 1.22 和 1.23 里开局几秒就出错，1.24 以后的都正常。
std::string GameCrashReport::Advice(const std::optional<IO::FileVersion>& game) const {
    if (!game || *game < IO::FileVersion{1, 22} || *game >= IO::FileVersion{1, 24}
        || stack.empty() || !Text::LowerAscii(stack.front()).starts_with("yd")) return {};
    return "YDWE 的运行库在 1.22 和 1.23 里会这样出错，设置里选的魔兽是 " + IO::VersionText(*game) + "，请换成 1.24 到 1.27 的。";
}

std::string GameCrashReport::Lines() const {
    std::string text = IO::PathUtf8(file.filename());
    for (const auto* list : {&reasons, &stack}) for (const auto& line : *list) text += '\n' + line;
    return text;
}

} // namespace War3Map::Script
