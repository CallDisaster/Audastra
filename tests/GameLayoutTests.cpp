// 在 Game.dll 里找几处位置：自己拼一个样子相同的小程序文件，改坏哪一处就说缺哪一样。
// 命令行里给出真的 Game.dll 时，再看每一个都找得全。
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/IO/FileVersion.h"
#include "War3MapCore/Runtime/GameBuild.h"
#include "War3MapCore/Runtime/GameLayout.h"
#include "services/Game127File.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <functional>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace {
using namespace War3Map;
using namespace War3Map::Runtime;

void Require(bool condition, const std::string& what) { if (!condition) throw std::runtime_error(what); }

constexpr std::uint32_t kBase = 0x6F000000, kCodeAt = 0x1000, kReadAt = 0x3000, kDataAt = 0x5000, kSize = 0x7000, kSectionBytes = 0x1800;

// 三节：代码、只读数据、能改写的数据；磁盘上一节接一节，和装进内存以后的位置不同。
class Program {
public:
    Program() : file_(0x400 + 3 * kSectionBytes) {
        Put(0, 2, 0x5a4d); Put(0x3c, 4, 0x80);
        Put(0x80, 4, 0x4550); Put(0x84, 2, 0x14c); Put(0x86, 2, 3); Put(0x94, 2, 0xe0);
        Put(0x98, 2, 0x10b); Put(0x98 + 28, 4, kBase); Put(0x98 + 56, 4, kSize);
        const std::uint32_t traits[] = {0x60000020, 0x40000040, 0xC0000040}, places[] = {kCodeAt, kReadAt, kDataAt};
        for (std::uint32_t i = 0; i < 3; ++i) {
            const auto at = 0x98 + 0xe0 + i * 40;
            Put(at + 8, 4, 0x1900); // 内存里比文件里长一截，多出来的是零
            Put(at + 12, 4, places[i]); Put(at + 16, 4, kSectionBytes); Put(at + 20, 4, 0x400 + i * kSectionBytes); Put(at + 36, 4, traits[i]);
        }
    }
    void Write(std::uint32_t at, std::string_view bytes) { std::memcpy(file_.data() + InFile(at), bytes.data(), bytes.size()); }
    void Dword(std::uint32_t at, std::uint32_t value) { Put(InFile(at), 4, value); }
    void Pointer(std::uint32_t at, std::uint32_t target) { Dword(at, kBase + target); }
    // 一个类：类名、说明、虚表。
    void Class(std::uint32_t at, std::string_view name, std::uint32_t table) {
        Pointer(kDataAt + at, kReadAt); // 类名前面两项：公用的虚表、运行时用的空位
        Write(kDataAt + at + 8, ".?AV" + std::string(name) + "@@");
        const auto described = kReadAt + 0x100 + at;
        Pointer(described + 12, kDataAt + at); Pointer(described + 16, kReadAt);
        Pointer(table - 4, described);
    }
    [[nodiscard]] std::vector<std::byte>& File() { return file_; }

private:
    static std::uint32_t InFile(std::uint32_t at) { return 0x400 + (at < kReadAt ? at - kCodeAt : at < kDataAt ? kSectionBytes + at - kReadAt : 2 * kSectionBytes + at - kDataAt); }
    void Put(std::uint32_t at, int bytes, std::uint32_t value) { for (int i = 0; i < bytes; ++i) file_.at(at + i) = static_cast<std::byte>(value >> (8 * i)); }
    std::vector<std::byte> file_;
};

constexpr std::uint32_t kMenu = 0x1100, kLan = 0x1200, kSelect = 0x1300, kMenuTable = 0x3400, kLanTable = 0x3500, kListTable = 0x3600;
constexpr std::uint32_t kFinalName = 0x3010, kDraftName = 0x3040, kFinal = 0x5800, kDraft = 0x5804, kLimit = 0x1400;

Program Game() {
    Program game;
    game.Write(kMenu, std::string_view("\x8b\x44\x24\x04\x56\x8b\xf1\x8b\x48\x08\x83\xf9\x21\x77\x50", 15));
    game.Write(kLan, std::string_view("\x55\x8b\xec\x8b\x45\x08\x56\x8b\xf1\x8b\x48\x08\x83\xf9\x0d\x0f\x87", 17));
    game.Write(kSelect, std::string_view("\x56\x8b\xf1\xc7\x86\xf8\x01\x00\x00\xff\xff\xff\xff", 13));
    game.Write(kLimit, std::string_view("\x85\xc0\x0f\x84\x10\x01\x00\x00\x3d\x00\x00\x80\x00\x0f\x87", 15));
    game.Write(kLimit + 0x40, std::string_view("\x33\xc0\x0f\x84\x10\x01\x00\x00\x3d\x00\x00\x80\x00\x0f\x87", 15)); // 前面不是 test eax,eax：别的地方的 8 MB
    game.Class(0x000, "CMainMenu", kMenuTable);
    game.Class(0x040, "CLocalMultiplayerJoin", kLanTable);
    game.Class(0x080, "CListBoxWar3", kListTable);
    game.Class(0x0c0, "CMainMenuGlue", 0x3a00); // 名字开头一样的别的类
    game.Pointer(kMenuTable + 12, kMenu); game.Pointer(kLanTable + 12, kLan); game.Pointer(kListTable + 0x14c, kSelect);
    game.Write(kFinalName, "Replay\\LastReplay.w3g"); game.Write(kDraftName, "TempReplay.w3g");
    game.Pointer(kFinal, kFinalName); game.Pointer(kDraft, kDraftName);
    game.Dword(kDraftName - 4, 0x3f800000); // 文字前面紧挨着一个小数
    game.Pointer(kReadAt + 0x80, kDraftName); // 只读的地方也写着它：不算
    return game;
}
GameLayoutSearch Find(Program& game) {
    const auto image = LayOutImage(game.File());
    Require(image && image->base == kBase && image->bytes.size() == kSize, "the file could not be laid out");
    return FindGameLayout(image->bytes, image->base);
}

void EveryPlaceIsFound() {
    auto game = Game();
    const auto found = Find(game);
    Require(found.layout && found.missing.empty(), "not found: " + found.missing);
    const auto& layout = *found.layout;
    Require(layout.mainMenu == kMenu && layout.lanScreen == kLan && layout.list == kListTable, "the screens");
    Require(layout.replayDraft == kDraft && layout.replayFinal == kFinal, "the replay names");
    Require(layout.sizeLimits == std::vector<std::uint32_t>{kLimit + 9}, "the size limit");
    // 装在别的地址：里面的指针都跟着变。
    auto image = *LayOutImage(game.File());
    constexpr std::uint32_t moved = 0x01230000;
    for (std::uint32_t at = kReadAt; at + 4 <= kSize; at += 4) {
        std::uint32_t value = 0;
        std::memcpy(&value, image.bytes.data() + at, 4);
        if (value < kBase || value >= kBase + kSize) continue;
        value += moved - kBase;
        std::memcpy(image.bytes.data() + at, &value, 4);
    }
    const auto elsewhere = FindGameLayout(image.bytes, moved);
    Require(elsewhere.layout && elsewhere.layout->mainMenu == kMenu && elsewhere.layout->replayDraft == kDraft, "loaded at another address");
    Require(!FindGameLayout(image.bytes, kBase).layout, "the address it is loaded at matters");
}
void EveryChangeIsNoticed() {
    const std::pair<const char*, std::function<void(Program&)>> changes[] = {
        {"主菜单", [](Program& game) { game.Write(kMenu + 12, "\x22"); }},
        {"主菜单", [](Program& game) { game.Pointer(kMenuTable + 12, kDraftName); }},
        {"主菜单", [](Program& game) { game.Pointer(0x3b00, kReadAt + 0x100); }}, // 有两张虚表：不知道是哪一张
        {"“局域网”画面", [](Program& game) { game.Write(kLan, std::string(17, '\x90')); }},
        {"“局域网”画面", [](Program& game) { game.Write(kDataAt + 0x040 + 8, ".?AVSomethingElse@@"); }},
        {"列表", [](Program& game) { game.Write(kSelect + 5, "\xf4"); }},
        {"录像", [](Program& game) { game.Dword(kFinal, 0); }},
        {"录像", [](Program& game) { game.Pointer(kDraft + 8, kDraftName); }}};
    for (const auto& [part, change] : changes) {
        auto game = Game();
        change(game);
        const auto found = Find(game);
        Require(!found.layout && found.missing.find(part) != found.missing.npos, std::string("expected to miss ") + part + ", got " + found.missing);
    }
    auto free = Game();
    free.Write(kLimit, std::string(15, '\x90'));
    Require(Find(free).layout && Find(free).layout->sizeLimits.empty(), "a game without the limit is fine");
}
// 后台测试和截图用到的两处；bytes 是各版本里那一小段代码的写法。
constexpr std::uint32_t kPause = 0x1500, kResumeName = 0x3080, kOwnName = 0x30a0, kShot = 0x1800, kShotFlag = 0x5900;
void PauseAndScreenshot() {
    const auto pause = [](Program& game) { const auto image = LayOutImage(game.File()); return image ? FindPauseGame(image->bytes, image->base) : std::nullopt; };
    const auto shot = [](Program& game) { const auto image = LayOutImage(game.File()); return image ? FindScreenshotRequest(image->bytes, image->base) : std::nullopt; };
    const std::string old("\x81\xec\x68\x01\x00\x00\xa1\x00\x50\x00\x6f\x33\xc4", 13), later = "\x55\x8b\xec" + old;
    const auto unseen = [](const std::string& begin) {
        auto game = Game();
        game.Write(kResumeName, "RESUME_GAME_NOTIFY"); game.Write(kOwnName, "PAUSE_GAME_NOTIFY");
        game.Write(kPause - 0x20, std::string(0x20, '\xcc')); game.Write(kPause, begin);
        game.Pointer(kPause + 0x101, kOwnName); game.Pointer(kPause + 0x121, kResumeName);
        game.Write(kPause + 0x150, std::string_view("\xc2\x14\x00\xcc\xcc\xcc", 6));
        return game;
    };
    const std::string cmp("\x81\x39\x12\x02\x00\x00", 6), one("\xb8\x01\x00\x00\x00", 5);
    const auto oldShot = [&] {
        auto game = Game();
        game.Write(kShot, cmp + one + "\x75\x05\xa3"); game.Pointer(kShot + 14, kShotFlag); game.Write(kShot + 18, "\xc3");
        return game;
    };
    const auto laterShot = [&] {
        auto game = Game();
        game.Write(kShot, "\x8b\x15"); game.Pointer(kShot + 2, kShotFlag);
        game.Write(kShot + 6, one + cmp + "\x0f\x44\xd0\x89\x15"); game.Pointer(kShot + 22, kShotFlag); game.Write(kShot + 26, "\xc3");
        return game;
    };
    for (const auto& begin : {old, later}) { auto game = unseen(begin); Require(pause(game) == kPause, "the pause function"); }
    for (const auto& [make, bytes] : {std::pair<std::function<Program()>, std::uint32_t>{oldShot, 19u}, {laterShot, 27u}}) {
        auto game = make();
        const auto found = shot(game);
        Require(found && found->flag == kShotFlag && found->handler == kShot && found->handlerBytes == bytes, "the screenshot flag");
    }
    const std::function<void(Program&)> pauses[] = {
        [](Program& game) { game.Write(kResumeName, "OTHER"); },
        [](Program& game) { game.Pointer(kPause + 0x200, kResumeName); },                                   // 两处用到：不知道是哪一处
        [](Program& game) { game.Write(kPause, "\xe9"); },                                                  // 开头已经被别的程序改过
        [](Program& game) { game.Write(kPause + 0x150, std::string_view("\xc2\x10\x00\xcc", 4)); },          // 参数个数不一样
        [](Program& game) { game.Write(kPause - 0x20, std::string(0x20, '\x90')); }};
    for (const auto& change : pauses) { auto game = unseen(old); change(game); Require(!pause(game), "another pause function is not touched"); }
    const std::function<void(Program&)> shots[] = {
        [](Program& game) { game.Write(kShot, "\x82"); },
        [&](Program& game) { game.Write(kShot + 0x100, cmp); },
        [](Program& game) { game.Pointer(kShot + 14, kReadAt + 0x40); },                                     // 不能改写的地方
        [](Program& game) { game.Write(kShot + 12, "\x06"); }};
    for (const auto& change : shots) { auto game = oldShot(); change(game); Require(!shot(game), "another screenshot handler is not used"); }
    auto other = laterShot(); other.Pointer(kShot + 2, kShotFlag + 4);
    Require(!shot(other), "both places name the same flag");
    auto plain = Game();
    Require(!pause(plain) && !shot(plain), "a game without them");
}
void BrokenFilesAreRefused() {
    auto game = Game();
    const auto file = game.File();
    for (std::size_t size = 0; size < file.size(); size += size < 0x400 ? 1 : 61) {
        const std::vector<std::byte> part(file.begin(), file.begin() + static_cast<std::ptrdiff_t>(size)); // 自己的一块内存：读过头查得出来
        Require(!LayOutImage(part), "a cut file is refused");
        static_cast<void>(FindGameLayout(part, kBase));
        static_cast<void>(FindPauseGame(part, kBase));
        static_cast<void>(FindScreenshotRequest(part, kBase));
    }
    for (std::size_t at = 0; at < 0x200; ++at)
        for (const auto value : {0x00, 0x7f, 0xff}) {
            auto changed = file;
            changed[at] = static_cast<std::byte>(value);
            if (const auto image = LayOutImage(changed)) static_cast<void>(FindGameLayout(image->bytes, image->base));
            static_cast<void>(FindGameLayout(changed, kBase));
        }
}
void VersionsAreRead() {
    Require(!IO::ReadFileVersion(std::filesystem::temp_directory_path() / L"Audastra 没有这个文件.dll"), "no file, no version");
    Require(IO::VersionText({1, 24, 4, 6387}) == "1.24.4.6387" && IO::FileVersion{1, 27} < IO::FileVersion{1, 27, 1, 7085}, "text and order");
#ifdef _WIN32
    wchar_t system[MAX_PATH]{};
    Require(GetSystemDirectoryW(system, MAX_PATH) != 0, "the system folder");
    const auto version = IO::ReadFileVersion(std::filesystem::path(system) / L"kernel32.dll");
    Require(version && version->first >= 6, "the version of a system file");
#endif
}
void TheBuildIsRecognised() {
    const auto recognised = [](const std::string& file) { return IsGame127a(std::as_bytes(std::span(file))); };
    const auto file = Game127File();
    Require(recognised(file), "the 1.27a build");
    for (const std::size_t at : {0u, 0x3du, 0x100u, 0x108u, 0x100u + 28, 0x100u + 41}) {
        auto other = file;
        other[at] ^= 0x10;
        Require(!recognised(other), "another build");
    }
    for (std::size_t size = 0; size < 0x100 + 44; ++size) Require(!recognised(file.substr(0, size)), "a cut header");
    auto patched = file + std::string(4096, 'x'); // 后面改过什么都不管
    Require(recognised(patched), "a patched file is still that build");
}
void RealGames(std::span<char*> files) {
    std::string missing; // 每一个都看完再说
    for (const std::filesystem::path path : files) {
        const auto file = IO::ReadFileBytes(path, 256ull * 1024 * 1024);
        Require(file.Succeeded(), "read " + path.string());
        const auto image = LayOutImage(*file.value);
        const auto found = image ? FindGameLayout(image->bytes, image->base) : GameLayoutSearch{};
        const auto version = IO::ReadFileVersion(path);
        std::cout << (version ? IO::VersionText(*version) : "?");
        if (found.layout) {
            std::cout << std::hex << " menu " << found.layout->mainMenu << " lan " << found.layout->lanScreen << " list " << found.layout->list << " replay "
                << found.layout->replayDraft << ' ' << found.layout->replayFinal << " limits";
            for (const auto at : found.layout->sizeLimits) std::cout << ' ' << at;
            const auto pause = FindPauseGame(image->bytes, image->base);
            const auto shot = FindScreenshotRequest(image->bytes, image->base);
            if (!pause || !shot) missing += '\n' + path.string() + (pause ? "" : ": no pause function") + (shot ? "" : ": no screenshot flag");
            std::cout << " pause " << pause.value_or(0) << " shot " << (shot ? shot->flag : 0);
            std::cout << std::dec << (IsGame127a(std::span(*file.value).first((std::min)(file.value->size(), kGameHeaderBytes))) ? " 1.27a" : "") << '\n';
        } else {
            std::cout << " missing " << found.missing << '\n';
            missing += '\n' + path.string() + ": " + found.missing;
        }
    }
    Require(missing.empty(), missing);
}
} // namespace

int main(int argc, char** argv) {
    const std::pair<const char*, std::function<void()>> tests[] = {{"every place is found", EveryPlaceIsFound}, {"every change is noticed", EveryChangeIsNoticed},
        {"pause and screenshot", PauseAndScreenshot},
        {"broken files are refused", BrokenFilesAreRefused}, {"versions are read", VersionsAreRead}, {"the build is recognised", TheBuildIsRecognised}, {"real games", [&] { RealGames(std::span(argv, static_cast<std::size_t>(argc)).subspan(1)); }}};
    int failed = 0;
    for (const auto& [name, run] : tests) {
        try { run(); std::cout << "ok " << name << '\n'; }
        catch (const std::exception& error) { ++failed; std::cout << "FAILED " << name << ": " << error.what() << '\n'; }
    }
    return failed;
}
