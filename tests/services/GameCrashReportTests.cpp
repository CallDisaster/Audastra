#include "War3MapCore/Script/GameCrashReport.h"

#include <chrono>
#include <fstream>
#include <initializer_list>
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

// 调用栈由里到外是这几个模块的一份报告。
Script::GameCrashReport Crash(std::initializer_list<const char*> modules) {
    std::string text = "encountered a critical error:\nException:\t0xC0000005 (ACCESS_VIOLATION) at 0023:6F001234\n---\nAddress  Frame    Logical addr  Module\n";
    for (const auto* module : modules) text += "6F001234 0019F000 0001:00000234 C:\\Windows\\Some Folder\\" + std::string(module) + "\n";
    return *Script::ParseGameCrashReport(text);
}

// 停在系统库里的那几行说明不了什么，看是谁调用的；是显卡驱动时写明换哪一种渲染方式。
void NamesTheDriverBehindSystemLibraries() {
    const IO::FileVersion game{1, 27, 0, 52240};
    const auto driver = Crash({"ntdll.dll", "KERNELBASE.dll", "nvd3dum.dll", "d3d9.dll", "Game.dll", "KERNEL32.DLL"});
    Require(driver.Summary() == "0xC0000005 (ACCESS_VIOLATION)，nvd3dum.dll 0001:00000234", "the caller instead of the system library");
    Require(driver.Lines().find("ntdll.dll 0001:00000234") != std::string::npos, "the log keeps every line");
    for (const auto* module : {"nvd3dum.dll", "nvd3dumx_cfg.dll", "atiumdag.dll", "aticfx32.dll", "igdumdim32.dll"}) {
        const auto advice = Crash({"ntdll.dll", module, "Game.dll"}).Advice(game);
        Require(advice.find("换成 OpenGL") != std::string::npos && advice.find("设置 → 地图测试") != std::string::npos, "the Direct3D half of the driver");
    }
    for (const auto* module : {"nvoglv32.dll", "atioglxx.dll", "ig9icd32.dll"})
        Require(Crash({module, "opengl32.dll", "Game.dll"}).Advice(std::nullopt).find("换成 Direct3D") != std::string::npos, "the OpenGL half of the driver");
    Require(Crash({"Game.dll", "nvd3dum.dll"}).Advice(game).empty() && Crash({"d3d9.dll", "nvd3dum.dll"}).Advice(game).empty(), "somebody else crashed");
    Require(Crash({"nvoglv32.dll", "d3d9.dll", "Game.dll"}).Advice(game).empty(), "another renderer in the place of Direct3D");
    const auto system = Crash({"ntdll.dll", "KERNEL32.DLL"});
    Require(system.Summary().ends_with("ntdll.dll 0001:00000234") && system.Advice(game).empty(), "nothing but system libraries");
    Require(Crash({"ntdll.dll", "ydwar3.dll"}).Advice(IO::FileVersion{1, 23, 0, 6352}).find("1.24") != std::string::npos, "the runtime behind a system library");
}

// 按钮位置超出格子的那一种，写明去哪里改；别的版本、别的地址、别人调用的都不算。
void NamesTheButtonOutsideTheGrid() {
    const auto crash = [](const std::string& place, const char* module = "Game.dll") {
        return *Script::ParseGameCrashReport("encountered a critical error:\nException:\t0xC0000005 (ACCESS_VIOLATION) at 0023:6F38BCE3\n---\n"
            "Address  Frame    Logical addr  Module\n6F38BCE3 0019F000 " + place + " C:\\Games\\" + module + "\n6F38D75B 0019F010 0001:0038C75B C:\\Games\\Game.dll\n");
    };
    const auto advice = crash("0001:0038BCE3").Advice(IO::FileVersion{1, 27, 0, 52240});
    Require(advice.find("按钮位置 X 填 0 到 3，Y 填 0 到 2") != std::string::npos && advice.find("-11") != std::string::npos, "where to look and what to write");
    Require(!crash("0001:0036C40E").Advice(IO::FileVersion{1, 26, 0, 6401}).empty(), "every version has its own place");
    Require(crash("0001:0038BCE3").Advice(IO::FileVersion{1, 26, 0, 6401}).empty() && crash("0001:0038BCE4").Advice(IO::FileVersion{1, 27, 0, 52240}).empty()
        && crash("0001:0038BCE3").Advice(std::nullopt).empty() && crash("0001:0038BCE3", "d3d9.dll").Advice(IO::FileVersion{1, 27, 0, 52240}).empty(), "nothing else");
}

// 技能或物品的原始物体在游戏里没有：说清楚是哪一类错，并指到错误列表里写着名字的那一条。
void NamesTheMissingOriginal() {
    const auto advice = [](const std::string& place, std::optional<IO::FileVersion> game) {
        return Script::ParseGameCrashReport("encountered a critical error:\nException:\t0xC0000005 (ACCESS_VIOLATION) at 0023:6F17BFF0\n---\n"
            "Address  Frame    Logical addr  Module\n6F17BFF0 0019F000 " + place + " C:\\Games\\Game.dll\n")->Advice(game);
    };
    for (const auto& [game, place] : {std::pair{IO::FileVersion{1, 22, 0, 6328}, "0001:004B7AF0"}, std::pair{IO::FileVersion{1, 24, 1, 6374}, "0001:004C8210"},
             std::pair{IO::FileVersion{1, 24, 4, 6387}, "0001:004C8290"}, std::pair{IO::FileVersion{1, 25, 1, 6397}, "0001:004C7560"},
             std::pair{IO::FileVersion{1, 26, 0, 6401}, "0001:004C7790"}, std::pair{IO::FileVersion{1, 27, 0, 52240}, "0001:0017AFF0"}})
        Require(advice(place, game).find("OBJECT_BASE_MISSING_CRASH") != std::string::npos, "every version has its own place");
    Require(advice("0001:0017AFF0", IO::FileVersion{1, 26, 0, 6401}).empty() && advice("0001:0017AFF1", IO::FileVersion{1, 27, 0, 52240}).empty()
        && advice("0001:0017AFF0", std::nullopt).empty(), "nothing else");
}

// 游戏目录里装的插件出错，写明是哪一个；它调用 Storm.dll 出的错也算它的。
void NamesThePluginOfThePlayer() {
    const IO::FileVersion game{1, 27, 0, 52240};
    for (const auto& report : {Crash({"Storm.dll", "Some_Mod 0.1.asi", "Some_Mod 0.1.asi", "ntdll.dll", "KERNEL32.DLL"}),
             Crash({"ntdll.dll", "Storm.dll", "Storm.dll", "Some_Mod 0.1.asi"}), Crash({"Some_Mod 0.1.asi", "Game.dll"})}) {
        Require(report.Summary() == "0xC0000005 (ACCESS_VIOLATION)，Some_Mod 0.1.asi 0001:00000234", "the plugin instead of the library it called");
        Require(report.Advice(game) == "出错的是游戏目录里装的插件 Some_Mod 0.1.asi，先把它移出游戏目录再测试。", "which one to take away");
    }
    for (const auto* kind : {"Wide.mix", "Sound.M3D", "Echo.flt"})
        Require(Crash({"ntdll.dll", kind}).Advice(std::nullopt).find(kind) != std::string::npos, "every kind of file the game loads on its own");
    for (const auto* own : {"Mp3dec.asi", "Mssdolby.m3d", "Msseax2.m3d", "Mssfast.m3d", "Reverb3.flt"})
        Require(Crash({own, "mss32.dll", "Game.dll"}).Advice(game).empty(), "files that came with the game");
    for (const auto& report : {Crash({"Storm.dll", "Game.dll", "Some_Mod 0.1.asi"}), Crash({"Storm.dll", "ntdll.dll"}), Crash({"Storm.dll"})})
        Require(report.Summary().ends_with("，Storm.dll 0001:00000234") && report.Advice(game).empty(), "called by the game, or nobody knows by whom");
    Require(Crash({"Game.dll", "Some_Mod 0.1.asi"}).Advice(game).empty(), "the game itself crashed");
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
    // 同一个游戏目录里还开着别的一局时，按打的是哪张图认；没有写的说不准，照旧算这一局的。
    Require(found->map == "Maps\\test.w3x" && found->Lines().find("Maps") == std::string::npos, "the map is known but stays out of the log");
    Require(Script::FindGameCrashReport(root, start, "maps/Test.w3x")->file == found->file, "the report of this map");
    const auto other = Script::FindGameCrashReport(root, start, "Maps/Audastra/0123456789abcdef/test.w3x");
    Require(other && other->file.filename() == "2026-01-02 03.04.00 Crash.txt" && other->map.empty(), "the report of another map is somebody else's");
    std::error_code ignored; std::filesystem::remove_all(root, ignored);
}
}

int main() {
    try { KeepsTheUsefulLinesOnly(); OtherErrorsAndDamagedText(); SaysWhichGameTheRuntimeNeeds(); NamesTheDriverBehindSystemLibraries(); NamesTheButtonOutsideTheGrid(); NamesTheMissingOriginal(); NamesThePluginOfThePlayer(); FindsTheNewestOneOfThisRun();
        std::cout << "Game crash report tests passed\n"; return 0;
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}
