#pragma once
// 样子和 Game.dll 相同的小程序文件，自己拼的：多开、后台测试要接上的几处都有，可以带版本号。
#include "../services/VersionedGameFile.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace GameFile {

inline constexpr std::uint32_t kBase = 0x6F000000, kCodeAt = 0x1000, kReadAt = 0x3000, kDataAt = 0x5000, kSize = 0x7000, kSectionBytes = 0x1800;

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
    // 第四节：写着 1.<second>.<third>.<fourth> 的版本资源，照 VersionedGameFile 的搬过来，只改它装在哪里。
    void SetVersion(std::uint16_t second, std::uint16_t third, std::uint16_t fourth) {
        constexpr std::uint32_t from = 0x200, bytes = 0x400, optional = 0x98, section = optional + 0xe0 + 3 * 40;
        const auto versioned = VersionedGameFile(second, third, fourth);
        const auto at = static_cast<std::uint32_t>(file_.size());
        file_.resize(at + bytes);
        std::memcpy(file_.data() + at, versioned.data() + from, bytes);
        Put(at + 0x48, 4, kSize + 0x58);
        Put(0x86, 2, 4); Put(0x96, 2, 0x2002);
        Put(optional + 32, 4, 0x1000); Put(optional + 36, 4, 0x200); Put(optional + 56, 4, kSize + 0x1000); Put(optional + 60, 4, 0x400);
        Put(optional + 68, 2, 3); Put(optional + 92, 4, 16); Put(optional + 112, 4, kSize); Put(optional + 116, 4, 0xb4);
        Put(section + 8, 4, bytes); Put(section + 12, 4, kSize); Put(section + 16, 4, bytes); Put(section + 20, 4, at); Put(section + 36, 4, 0x40000040);
    }
    [[nodiscard]] std::vector<std::byte>& File() { return file_; }
    [[nodiscard]] std::string Text() const { return {reinterpret_cast<const char*>(file_.data()), file_.size()}; }

private:
    static std::uint32_t InFile(std::uint32_t at) { return 0x400 + (at < kReadAt ? at - kCodeAt : at < kDataAt ? kSectionBytes + at - kReadAt : 2 * kSectionBytes + at - kDataAt); }
    void Put(std::uint32_t at, int bytes, std::uint32_t value) { for (int i = 0; i < bytes; ++i) file_.at(at + i) = static_cast<std::byte>(value >> (8 * i)); }
    std::vector<std::byte> file_;
};

inline constexpr std::uint32_t kMenu = 0x1100, kLan = 0x1200, kSelect = 0x1300, kMenuTable = 0x3400, kLanTable = 0x3500, kListTable = 0x3600;
inline constexpr std::uint32_t kFinalName = 0x3010, kDraftName = 0x3040, kFinal = 0x5800, kDraft = 0x5804, kLimit = 0x1400;

// 多开测试要接的几处。
inline Program Game() {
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

// 再加上暂停、继续游戏的函数（Runtime::FindPauseGame）；begin 是它开头的写法，1.22 和后来的不一样。
inline constexpr std::uint32_t kPause = 0x1500, kResumeName = 0x3080, kOwnName = 0x30a0;
inline constexpr std::string_view kOldPause("\x81\xec\x68\x01\x00\x00\xa1\x00\x50\x00\x6f\x33\xc4", 13);
inline Program GameWithPause(std::string_view begin = kOldPause) {
    auto game = Game();
    game.Write(kResumeName, "RESUME_GAME_NOTIFY"); game.Write(kOwnName, "PAUSE_GAME_NOTIFY");
    game.Write(kPause - 0x20, std::string(0x20, '\xcc')); game.Write(kPause, begin);
    game.Pointer(kPause + 0x101, kOwnName); game.Pointer(kPause + 0x121, kResumeName);
    game.Write(kPause + 0x150, std::string_view("\xc2\x14\x00\xcc\xcc\xcc", 6));
    return game;
}

} // namespace GameFile
