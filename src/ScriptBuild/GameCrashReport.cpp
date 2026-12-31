#include "War3MapCore/Script/GameCrashReport.h"

#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Text/TextUtil.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdio>
#include <functional>
#include <memory>
#include <sstream>
#include <system_error>
#include <thread>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#include <winevt.h>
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

std::string Module(std::string_view entry) { return Text::LowerAscii(entry.substr(0, entry.rfind(' '))); }

// 游戏的声音库启动时把游戏目录里这几种文件都装进来，别人做的插件多半就这样装；除了它自己带的，都是后来放进去的。
bool IsPlugin(std::string_view module) {
    static constexpr std::array<std::string_view, 5> own{"mp3dec.asi", "mssdolby.m3d", "msseax2.m3d", "mssfast.m3d", "reverb3.flt"};
    return (module.ends_with(".asi") || module.ends_with(".mix") || module.ends_with(".m3d") || module.ends_with(".flt"))
        && std::ranges::find(own, module) == own.end();
}

// 出错的位置常常停在系统库里，看不出什么；从里往外第一个不是系统库的，才说明得了问题。
// 停在 Storm.dll 里也一样，不过只有调用它的是插件时才往外找：游戏自己调用的，照旧写 Storm.dll。
const std::string* Culprit(const std::vector<std::string>& stack) {
    static constexpr std::array<std::string_view, 5> system{"ntdll.dll", "kernel32.dll", "kernelbase.dll", "msvcrt.dll", "ucrtbase.dll"};
    const std::string* storm = nullptr;
    for (const auto& entry : stack) {
        const auto module = Module(entry);
        if (std::ranges::find(system, module) != system.end()) continue;
        if (module == "storm.dll") { if (!storm) storm = &entry; continue; }
        return storm && !IsPlugin(module) ? storm : &entry;
    }
    return storm ? storm : stack.empty() ? nullptr : &stack.front();
}
// 物编里的错会让游戏崩在固定的几个地方。地址是用同一张图在各个版本的游戏里试出来的，1.27b 遇到前两种都不会崩。
using KnownPlaces = std::array<std::pair<IO::FileVersion, std::string_view>, 6>;
// 显示命令按钮的那段代码不看位置对不对，按钮不在 4×3 的格子里就崩在这里；1.27b 自己把按钮挪到空格子里。
constexpr KnownPlaces kShowsCommandButton{{
    {{1, 22, 0, 6328}, "0001:0036B81E"}, {{1, 24, 1, 6374}, "0001:0036CE8E"}, {{1, 24, 4, 6387}, "0001:0036CF4E"},
    {{1, 25, 1, 6397}, "0001:0036C1DE"}, {{1, 26, 0, 6401}, "0001:0036C40E"}, {{1, 27, 0, 52240}, "0001:0038BCE3"}}};
// 载入地图时照着原始物体准备技能和物品，表里没有那一行就崩在这里。
constexpr KnownPlaces kReadsOriginalObject{{
    {{1, 22, 0, 6328}, "0001:004B7AF0"}, {{1, 24, 1, 6374}, "0001:004C8210"}, {{1, 24, 4, 6387}, "0001:004C8290"},
    {{1, 25, 1, 6397}, "0001:004C7560"}, {{1, 26, 0, 6401}, "0001:004C7790"}, {{1, 27, 0, 52240}, "0001:0017AFF0"}}};
// 事件里的数字都是十六进制，新的 Windows 在前面加 0x。
std::optional<std::uint64_t> Hex(std::string_view text) {
    if (text.starts_with("0x") || text.starts_with("0X")) text.remove_prefix(2);
    std::uint64_t value = 0;
    const auto end = text.data() + text.size();
    const auto read = std::from_chars(text.data(), end, value, 16);
    return !text.empty() && read.ec == std::errc{} && read.ptr == end ? std::optional(value) : std::nullopt;
}
bool IsAt(const KnownPlaces& places, const IO::FileVersion& game, std::string_view place) {
    return std::ranges::any_of(places, [&](const auto& known) { return known.first == game && place.ends_with(known.second); });
}
// Windows 事件里按顺序写着的各项。
std::vector<std::string> EventFields(std::string_view xml) {
    std::vector<std::string> fields;
    for (auto at = xml.find("<Data", std::min(xml.find("<EventData"), xml.size())); at != std::string_view::npos && fields.size() < 32;
        at = xml.find("<Data", at + 1)) {
        const auto open = xml.find('>', at);
        if (open == std::string_view::npos) break;
        const auto end = xml[open - 1] == '/' ? open + 1 : xml.find('<', open);
        fields.push_back(Visible(xml.substr(open + 1, end == std::string_view::npos ? 0 : end - open - 1)));
    }
    return fields;
}
constexpr std::string_view kFailFast = "FAIL_FAST";
#ifdef _WIN32
// 应用程序日志里 age 毫秒以内符合 which 的记录，从新到旧逐条交给 take，它要的那条到了就停；
// 还没写时每隔一会儿再看，最多等 patience 这么久。
void ReadApplicationEvents(const std::wstring& which, std::uint64_t age, std::chrono::milliseconds patience,
    const std::function<bool(std::string_view)>& take) {
    struct Close { void operator()(void* handle) const { EvtClose(handle); } };
    using Handle = std::unique_ptr<void, Close>;
    const auto until = std::chrono::steady_clock::now() + patience;
    const auto query = L"*[System[" + which + L" and TimeCreated[timediff(@SystemTime) <= " + std::to_wstring(age) + L"]]]";
    for (;;) {
        const Handle results(EvtQuery(nullptr, L"Application", query.c_str(), EvtQueryChannelPath | EvtQueryReverseDirection));
        if (!results) return;
        for (int looked = 0; looked < 64; ++looked) {
            EVT_HANDLE next = nullptr;
            DWORD count = 0, bytes = 0, properties = 0;
            if (!EvtNext(results.get(), 1, &next, 2000, 0, &count) || count == 0) break;
            const Handle event(next);
            EvtRender(nullptr, event.get(), EvtRenderEventXml, 0, nullptr, &bytes, &properties);
            std::wstring wide(bytes / sizeof(wchar_t), L'\0');
            if (wide.empty() || !EvtRender(nullptr, event.get(), EvtRenderEventXml, static_cast<DWORD>(wide.size() * sizeof(wchar_t)), wide.data(), &bytes, &properties)) continue;
            std::string xml(wide.size(), '?'); // 用得着的几项都是英文和数字
            std::ranges::transform(wide, xml.begin(), [](wchar_t c) { return c < 0x80 ? static_cast<char>(c) : '?'; });
            if (take(xml)) return;
        }
        if (std::chrono::steady_clock::now() >= until) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
}
#endif
} // namespace

std::optional<GameCrashReport> ParseGameCrashReport(std::string_view text) {
    GameCrashReport report;
    enum class Part { Header, Reasons, Details, Stack } part = Part::Header;
    while (!text.empty()) {
        const auto end = text.find('\n');
        const auto line = Visible(text.substr(0, end));
        text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
        if (constexpr std::string_view played = "Played "; part != Part::Header && report.map.empty() && line.starts_with(played))
            report.map = line.substr(played.size());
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
    std::filesystem::file_time_type since, const std::filesystem::path& map) {
    std::vector<std::filesystem::path> folders{gameDirectory / "Errors"};
#ifdef _WIN32
    // 游戏装在 Program Files 里、没有写权限时，Windows 把它写的文件转存到这里。
    std::array<wchar_t, 32768> local{};
    if (const auto length = GetEnvironmentVariableW(L"LOCALAPPDATA", local.data(), static_cast<DWORD>(local.size())); length && length < local.size())
        folders.push_back(std::filesystem::path(local.data()) / "VirtualStore" / gameDirectory.relative_path() / "Errors");
#endif
    std::vector<std::pair<std::filesystem::file_time_type, std::filesystem::path>> written;
    for (const auto& folder : folders) {
        std::error_code error;
        for (std::filesystem::directory_iterator entry(folder, error), end; !error && entry != end; entry.increment(error)) {
            if (!Text::LowerAscii(IO::PathUtf8(entry->path().filename())).ends_with("crash.txt")) continue;
            std::error_code unreadable;
            const auto at = entry->last_write_time(unreadable);
            if (!unreadable && at >= since) written.emplace_back(at, entry->path());
        }
    }
    std::ranges::sort(written, std::greater{});
    const auto ours = Text::LowerAscii(IO::PathUtf8(std::filesystem::path(map).make_preferred()));
    for (auto& [at, file] : written) {
        const auto bytes = IO::ReadFileBytes(file, kMaximumBytes);
        if (!bytes.Succeeded() || !bytes.value) continue;
        auto report = ParseGameCrashReport({reinterpret_cast<const char*>(bytes.value->data()), bytes.value->size()});
        if (!report || (!report->map.empty() && !Text::LowerAscii(report->map).ends_with(ours))) continue;
        report->file = std::move(file);
        return report;
    }
    return std::nullopt;
}

std::optional<GameCrashReport> ParseWindowsCrashEvent(std::string_view xml, std::uint32_t process, std::uint64_t created) {
    // 前十项依次是：程序名、版本、时间戳，模块名、版本、时间戳，错误代码、模块里的位置，进程号、进程启动的时刻。
    const auto fields = EventFields(xml);
    if (fields.size() < 10 || Hex(fields[8]) != process || Hex(fields[9]) != created) return std::nullopt;
    const auto code = Hex(fields[6]), place = Hex(fields[7]);
    if (!code || !place || fields[3].empty()) return std::nullopt;
    static constexpr std::array<std::pair<std::uint64_t, std::string_view>, 5> names{{{0xC0000005, "ACCESS_VIOLATION"}, {0xC00000FD, "STACK_OVERFLOW"},
        {0xC0000374, "HEAP_CORRUPTION"}, {0xC0000409, kFailFast}, {0xC000001D, "ILLEGAL_INSTRUCTION"}}};
    const auto name = std::ranges::find(names, *code, &std::pair<std::uint64_t, std::string_view>::first);
    const auto number = [](const char* format, std::uint64_t value) {
        std::array<char, 32> text{};
        std::snprintf(text.data(), text.size(), format, static_cast<unsigned long long>(value));
        return std::string(text.data());
    };
    GameCrashReport report;
    report.reasons.push_back("Exception: " + number("0x%08llX", *code) + (name == names.end() ? "" : " (" + std::string(name->second) + ")"));
    if (!fields[4].empty()) report.reasons.push_back("Module version: " + fields[4]); // 插件和渲染器各版本的位置不一样
    // 游戏的代码从模块开头往后 0x1000 开始，写成和游戏自己的报告一样的地址，已经知道的几处才认得出来。
    const bool game = Text::LowerAscii(fields[3]) == "game.dll" && *place >= 0x1000;
    report.stack.push_back(fields[3] + (game ? number(" 0001:%08llX", *place - 0x1000) : number(" +0x%llX", *place)));
    return report;
}

std::optional<std::string> ParseWindowsFastFail(std::string_view xml, std::string_view report) {
    // 第 6 到 15 项和上一条差不多：程序、模块、位置、错误代码，再加子代码；后面有一项是编号。
    const auto fields = EventFields(xml);
    if (report.empty() || fields.size() < 16 || std::ranges::find(fields.begin() + 15, fields.end(), report) == fields.end()) return std::nullopt;
    const auto code = Hex(fields[13]);
    if (Hex(fields[12]) != 0xC0000409 || !code) return std::nullopt;
    static constexpr std::array<std::pair<std::uint64_t, std::string_view>, 5> names{{{2, "STACK_COOKIE_CHECK_FAILURE"}, {3, "CORRUPT_LIST_ENTRY"},
        {5, "INVALID_ARG"}, {7, "FATAL_APP_EXIT"}, {8, "RANGE_CHECK_FAILURE"}}};
    const auto name = std::ranges::find(names, *code, &std::pair<std::uint64_t, std::string_view>::first);
    return "Fast fail code: " + std::to_string(*code) + (name == names.end() ? "" : " (" + std::string(name->second) + ")");
}

std::optional<GameCrashReport> FindWindowsCrashEvent(std::uint32_t process, std::uint64_t created, std::chrono::milliseconds patience) {
    std::optional<GameCrashReport> found;
#ifdef _WIN32
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    // 从这个进程启动时算起，两头各放宽一分钟。
    const auto age = (((std::uint64_t{now.dwHighDateTime} << 32) | now.dwLowDateTime) - created) / 10'000 + 120'000;
    std::string report; // 第 13 项是这次出错的编号，下面那条里也写着
    ReadApplicationEvents(L"Provider[@Name='Application Error'] and EventID=1000", age, patience, [&](std::string_view xml) {
        found = ParseWindowsCrashEvent(xml, process, created);
        if (!found) return false;
        if (const auto fields = EventFields(xml); fields.size() > 12) report = fields[12];
        return true;
    });
    if (found && !report.empty() && found->reasons.front().find(kFailFast) != std::string::npos)
        ReadApplicationEvents(L"Provider[@Name='Windows Error Reporting'] and EventID=1001", age, patience, [&](std::string_view xml) {
            auto why = ParseWindowsFastFail(xml, report);
            if (!why) return false;
            found->reasons.push_back(std::move(*why));
            return true;
        });
#else
    (void)process; (void)created; (void)patience;
#endif
    return found;
}

std::string GameCrashReport::Summary() const {
    std::string text = reasons.empty() ? std::string() : reasons.front();
    if (constexpr std::string_view prefix = "Exception:"; text.starts_with(prefix)) {
        text = Text::TrimAsciiControlSpaceCopy(std::string_view(text).substr(prefix.size()));
        if (const auto at = text.find(" at "); at != std::string::npos) text.erase(at);
    }
    if (const auto* place = Culprit(stack)) text += (text.empty() ? "" : "，") + *place;
    return text;
}

std::string GameCrashReport::Advice(const std::optional<IO::FileVersion>& game) const {
    const auto* place = Culprit(stack);
    const auto module = place ? Module(*place) : std::string();
    if (module == "game.dll" && game && IsAt(kReadsOriginalObject, *game, *place))
        return "多半是有自定义技能或物品的原始物体在这个版本的游戏里没有，常见的是从别的版本的地图里拿来的。"
            "错误列表里的 OBJECT_BASE_MISSING_CRASH 写着是哪几个，删掉它们，或者照一个现有的重新做。";
    if (module == "game.dll" && game && IsAt(kShowsCommandButton, *game, *place))
        return "多半是有技能、单位或物品的按钮位置不在 4×3 的格子里，选中单位、要显示这个按钮时就会这样。"
            "到物体编辑器里改：按钮位置 X 填 0 到 3，Y 填 0 到 2；要藏起来，X 填 0、Y 填 -11，两个一起填。";
    // YDWE 1.32.13 的 ydwar3.dll 在 1.22 和 1.23 里开局几秒就出错，1.24 以后的都正常。
    if (module.starts_with("yd") && game && *game >= IO::FileVersion{1, 22} && *game < IO::FileVersion{1, 24})
        return "YDWE 的运行库在 1.22 和 1.23 里会这样出错，设置里选的魔兽是 " + IO::VersionText(*game) + "，请换成 1.24 到 1.27 的。";
    if (IsPlugin(module)) return "出错的是游戏目录里装的插件 " + place->substr(0, place->rfind(' ')) + "，先把它移出游戏目录再测试。";
    // 显卡驱动给 Direct3D 和 OpenGL 各有一个模块，一个出错时另一个常常好用。NVIDIA 的 Vulkan 也在 nvoglv 里：
    // 经过 d3d9.dll 走到那里的，是换掉了 d3d9.dll 的渲染器，不是选了 OpenGL。
    const auto begins = [&](const auto&... names) { return (module.starts_with(names) || ...); };
    const bool openGl = (begins("nvoglv", "atiogl", "atio6") || (module.starts_with("ig") && module.ends_with("icd32.dll")))
        && std::ranges::none_of(stack, [](const auto& entry) { return Module(entry).starts_with("d3d"); });
    if (openGl || begins("nvd3dum", "atiu", "aticfx", "atidx", "amdxx", "igdumd", "igd9"))
        return std::string("出错的地方在显卡驱动里，可能是驱动，也可能是图里的模型或贴图。可以在“设置 → 地图测试”把渲染方式换成 ")
            + (openGl ? "Direct3D" : "OpenGL") + " 再试，也可以换一个版本的显卡驱动。";
    return {};
}

std::string GameCrashReport::Lines() const {
    std::string text = file.empty() ? std::string("Windows 事件记录（应用程序日志）") : IO::PathUtf8(file.filename());
    for (const auto* list : {&reasons, &stack}) for (const auto& line : *list) text += '\n' + line;
    return text;
}

} // namespace War3Map::Script
