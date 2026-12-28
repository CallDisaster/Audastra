#include "War3MapCore/Script/GameCrashReport.h"

#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace War3Map;
void Require(bool value, const char* message) { if (!value) throw std::runtime_error(message); }

// 照游戏出错报告的格式写的，名字和数字都是编的。
constexpr auto kReport =
    "==============================================================================\r\n"
    "Warcraft III (build 52240)\r\n\r\n"
    "Exe:      D:\\Some Folder\\Game\\war3.exe\r\n"
    "Time:     Jan  2, 2026  3:04:05.678 PM\r\n"
    "User:     someone\r\n"
    "Computer: SOMEPC\r\n"
    "------------------------------------------------------------------------------\r\n\r\n"
    "This application has encountered a critical error:\r\n\r\n"
    "FATAL ERROR!\r\n\r\n"
    "Program:\tD:\\Some Folder\\Game\\war3.exe\r\n"
    "Exception:\t0xC0000005 (ACCESS_VIOLATION) at 0023:6F001234\r\n\r\n"
    "The instruction at '0x6F001234' referenced memory at '0x00000010'.\r\n"
    "The memory could not be 'read'.\r\n\r\n\r\n"
    "War3Build: 1.27.0.52240\r\n"
    "Played Maps\\test.w3x\r\n"
    "Player  0 someone         \tRace Human\tStartLoc  0\r\n"
    "------------------------------------------------------------------------------\r\n\r\n"
    "----------------------------------------\r\n"
    "    Stack Trace (Manual)\r\n"
    "----------------------------------------\r\n\r\n"
    "Address  Frame    Logical addr  Module\r\n\r\n"
    "6F001234 0019F000 0001:00000234 D:\\Some Folder\\Game\\Game.dll\r\n"
    "00401234 0019FF00 0001:00000234 D:\\Some Folder\\Game\\war3.exe\r\n\r\n"
    "----------------------------------------\r\n"
    "    Loaded Modules\r\n"
    "----------------------------------------\r\n"
    "0x6F000000 - 0x6FBB6000 D:\\Some Folder\\Game\\Game.dll\r\n";

void KeepsTheUsefulLinesOnly() {
    const auto report = Script::ParseGameCrashReport(kReport);
    Require(report && report->reasons == std::vector<std::string>{"Exception: 0xC0000005 (ACCESS_VIOLATION) at 0023:6F001234",
        "The instruction at '0x6F001234' referenced memory at '0x00000010'.", "The memory could not be 'read'."}, "reasons without the program path");
    Require(report->stack == std::vector<std::string>{"Game.dll 0001:00000234", "war3.exe 0001:00000234"}, "module names and offsets only");
    Require(report->Summary() == "0xC0000005 (ACCESS_VIOLATION)，Game.dll 0001:00000234", "one line for the dialog");
    for (const auto* hidden : {"someone", "SOMEPC", "Some Folder"})
        Require(report->Lines().find(hidden) == std::string::npos, "names and paths stay out of the log");
}

void OtherErrorsAndDamagedText() {
    const auto report = Script::ParseGameCrashReport("This application has encountered a critical error:\n\nNot enough memory resources are available.\n\n"
        "Program:\tC:\\war3.exe\n------\n");
    Require(report && report->stack.empty() && report->Summary() == "Not enough memory resources are available.", "errors without an exception");
    Require(!Script::ParseGameCrashReport("") && !Script::ParseGameCrashReport("Player 0\nno error here\n"), "text without an error is not a report");
    std::string deep = "Address  Frame    Logical addr  Module\n";
    for (int i = 0; i < 100; ++i) deep += "6F001234 0019F000 0001:00000234 C:\\Game.dll\n";
    const auto bounded = Script::ParseGameCrashReport("encountered a critical error\nReason \xC4\xE3\n---\n" + deep);
    Require(bounded && bounded->stack.size() == 16 && bounded->reasons == std::vector<std::string>{"Reason ??"}, "the stack is bounded and the text stays readable");
}

void SaysWhichGameTheRuntimeNeeds() {
    auto text = std::string(kReport);
    text.replace(text.find("Game.dll\r\n"), 8, "YDWar3.dll");
    const auto report = Script::ParseGameCrashReport(text);
    Require(report && report->stack.front() == "YDWar3.dll 0001:00000234", "the runtime is the innermost module");
    for (const std::uint16_t old : {std::uint16_t{22}, std::uint16_t{23}}) {
        const auto advice = report->Advice(IO::FileVersion{1, old, 0, 6352});
        Require(advice.find("1." + std::to_string(old) + ".0.6352") != std::string::npos && advice.find("1.24") != std::string::npos, "an old game with the runtime");
    }
    Require(report->Advice(IO::FileVersion{1, 24, 1, 6374}).empty() && report->Advice(IO::FileVersion{1, 20, 4, 6074}).empty()
        && report->Advice(std::nullopt).empty(), "other games, or a game without a version");
    Require(Script::ParseGameCrashReport(kReport)->Advice(IO::FileVersion{1, 23, 0, 6352}).empty(), "the game itself crashed");
}

void FindsTheNewestOneOfThisRun() {
    using namespace std::chrono_literals;
    const auto root = std::filesystem::temp_directory_path() / ("audastra-crash-report-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root / "Errors" / "2026-01-02 03.04.05 Crash.txt.d");
    const auto start = std::filesystem::file_time_type::clock::now();
    const auto write = [&](const char* name, std::string_view text, std::chrono::seconds offset) {
        std::ofstream(root / "Errors" / name, std::ios::binary) << text;
        std::filesystem::last_write_time(root / "Errors" / name, start + offset);
    };
    Require(!Script::FindGameCrashReport(root / "missing", start), "no folder, no report");
    write("2026-01-01 01.00.00 Crash.txt", kReport, -60s);
    write("notes.txt", kReport, 90s);
    Require(!Script::FindGameCrashReport(root, start), "older reports and other files do not count");
    write("2026-01-02 03.04.05 Crash.txt", kReport, 5s);
    write("2026-01-02 03.04.00 Crash.txt", "encountered a critical error\nEarlier\n", 1s);
    const auto found = Script::FindGameCrashReport(root, start);
    Require(found && found->file.filename() == "2026-01-02 03.04.05 Crash.txt" && found->stack.size() == 2, "the newest report of the run");
    Require(found->Lines().starts_with("2026-01-02 03.04.05 Crash.txt\nException: "), "the log names the file");
    std::error_code ignored; std::filesystem::remove_all(root, ignored);
}
}

int main() {
    try { KeepsTheUsefulLinesOnly(); OtherErrorsAndDamagedText(); SaysWhichGameTheRuntimeNeeds(); FindsTheNewestOneOfThisRun();
        std::cout << "Game crash report tests passed\n"; return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
