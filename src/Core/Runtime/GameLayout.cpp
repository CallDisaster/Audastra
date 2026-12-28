#include "War3MapCore/Runtime/GameLayout.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <string_view>

// 这个文件也编进 32 位的启动组件，只用标准库。
namespace War3Map::Runtime {
namespace {

constexpr std::uint32_t kCode = 0x20000000, kWritable = 0x80000000; // 节的属性：能运行、能写

struct Section {
    std::uint32_t begin = 0, end = 0, fileAt = 0, fileBytes = 0, traits = 0;
};

class Image {
public:
    // headerOnly：只有文件，节还没有放到自己的位置。
    static std::optional<Image> Open(std::span<const std::byte> bytes, bool headerOnly) {
        Image image(bytes);
        std::uint32_t header = 0;
        if (!image.Read(0x3c, header) || header > 1024 * 1024 || image.Word(0) != 0x5a4d || image.Dword(header) != 0x4550) return std::nullopt;
        const auto optional = header + 24;
        if (image.Word(header + 4) != 0x14c || image.Word(optional) != 0x10b) return std::nullopt; // 32 位 x86
        image.base = image.Dword(optional + 28);
        image.size = image.Dword(optional + 56);
        const auto count = image.Word(header + 6);
        const auto table = optional + image.Word(header + 20);
        if (image.size > 256u * 1024 * 1024 || count > 96) return std::nullopt;
        for (std::uint32_t i = 0; i < count; ++i) {
            const auto at = table + i * 40;
            Section section;
            const auto bytesInMemory = image.Dword(at + 8);
            section.begin = image.Dword(at + 12);
            section.fileBytes = image.Dword(at + 16);
            section.fileAt = image.Dword(at + 20);
            section.traits = image.Dword(at + 36);
            if (!image.complete || section.begin > image.size || bytesInMemory > image.size - section.begin) return std::nullopt;
            section.end = section.begin + bytesInMemory;
            if (!headerOnly && section.end > bytes.size()) return std::nullopt;
            image.sections.push_back(section);
        }
        if (!image.complete) return std::nullopt;
        return image;
    }

    [[nodiscard]] std::uint32_t Dword(std::uint32_t at) const {
        std::uint32_t value = 0;
        if (!Read(at, value)) complete = false;
        return value;
    }
    [[nodiscard]] std::uint32_t Word(std::uint32_t at) const {
        std::uint16_t value = 0;
        if (at > bytes.size() || bytes.size() - at < sizeof(value)) { complete = false; return 0; }
        std::memcpy(&value, bytes.data() + at, sizeof(value));
        return value;
    }
    [[nodiscard]] std::span<const std::byte> Of(const Section& section) const { return bytes.subspan(section.begin, section.end - section.begin); }
    // at 起的 count 个字节都在能运行的节里时给出它们，否则为空。
    [[nodiscard]] std::span<const std::byte> Code(std::uint32_t at, std::uint32_t count) const {
        for (const auto& section : sections)
            if ((section.traits & kCode) && at >= section.begin && at < section.end && count <= section.end - at) return bytes.subspan(at, count);
        return {};
    }
    [[nodiscard]] bool Data(std::uint32_t at, std::uint32_t count, std::uint32_t traits = 0) const {
        return std::ranges::any_of(sections, [&](const Section& section) {
            return !(section.traits & kCode) && (section.traits & traits) == traits && at >= section.begin && at < section.end && count <= section.end - at;
        });
    }
    // 数据里写着这个地址的地方。
    template<class Visit> void EachPointer(std::uint32_t target, std::uint32_t traits, Visit&& visit) const {
        const auto value = loaded + target;
        for (const auto& section : sections) {
            if ((section.traits & kCode) || (section.traits & traits) != traits) continue;
            for (auto at = (section.begin + 3) & ~3u; at + 4 <= section.end; at += 4) {
                std::uint32_t found = 0;
                std::memcpy(&found, bytes.data() + at, sizeof(found));
                if (found == value) visit(at);
            }
        }
    }
    // 代码里写着这个地址的地方。
    template<class Visit> void EachUse(std::uint32_t target, Visit&& visit) const {
        const auto value = loaded + target;
        for (const auto& section : sections) {
            if (!(section.traits & kCode)) continue;
            for (auto at = section.begin; at + 4 <= section.end; ++at) {
                std::uint32_t found = 0;
                std::memcpy(&found, bytes.data() + at, sizeof(found));
                if (found == value) visit(at);
            }
        }
    }
    // 数据里以零结尾的一段文字。前面是什么不管（1.27 有一段紧跟在一个小数后面），是不是从这里开头由指着它的指针说了算。
    template<class Visit> void EachText(std::string_view text, Visit&& visit) const {
        std::vector<std::byte> wanted(text.size() + 1);
        std::memcpy(wanted.data(), text.data(), text.size());
        for (const auto& section : sections) {
            if (section.traits & kCode) continue;
            const auto part = Of(section);
            for (auto from = part.begin(); (from = std::search(from, part.end(), wanted.begin(), wanted.end())) != part.end(); ++from)
                visit(section.begin + static_cast<std::uint32_t>(from - part.begin()));
        }
    }

    std::span<const std::byte> bytes;
    std::vector<Section> sections;
    std::uint32_t base = 0, size = 0;
    std::uint32_t loaded = 0; // 实际装在哪里
    mutable bool complete = true;

private:
    explicit Image(std::span<const std::byte> all) : bytes(all) {}
    [[nodiscard]] bool Read(std::uint32_t at, std::uint32_t& value) const {
        if (at > bytes.size() || bytes.size() - at < sizeof(value)) return false;
        std::memcpy(&value, bytes.data() + at, sizeof(value));
        return true;
    }
};

// 一个类的虚表：编译器在程序里留了类名，虚表前面的那个指针经过两层说明指到类名。
std::uint32_t VirtualTable(const Image& image, std::string_view name) {
    std::vector<std::uint32_t> tables;
    image.EachText(".?AV" + std::string(name) + "@@", [&](std::uint32_t text) {
        const auto type = text - 8;
        if (!image.Data(type, 8) || image.Dword(type + 4) != 0) return;
        image.EachPointer(type, 0, [&](std::uint32_t at) {
            const auto described = at - 12; // 前三项：格式、虚表在对象里的偏移、构造偏移；要的是对象开头的那张
            if (at < 12 || !image.Data(described, 20) || image.Dword(described) || image.Dword(described + 4) || image.Dword(described + 8)) return;
            image.EachPointer(described, 0, [&](std::uint32_t before) { if (image.Data(before + 4, 4)) tables.push_back(before + 4); });
        });
    });
    return tables.size() == 1 ? tables.front() : 0;
}
// 虚表里的第几个函数；不在代码里时为 0。
std::uint32_t Method(const Image& image, std::uint32_t table, std::uint32_t slot) {
    if (!table || !image.Data(table + slot * 4, 4)) return 0;
    const auto function = image.Dword(table + slot * 4) - image.loaded;
    return image.Code(function, 64).empty() ? 0 : function;
}
bool Contains(std::span<const std::byte> code, std::initializer_list<int> wanted) {
    return !std::ranges::search(code, wanted, [](std::byte a, int b) { return std::to_integer<int>(a) == b; }).empty();
}
// 开头就读出“是哪一件事”（事件的第三个数），并且知道的恰好到第 last 件：mov ecx,[eax+8]; cmp ecx,last。
bool HandlesEvents(const Image& image, std::uint32_t function, int last) {
    return function && Contains(image.Code(function, 24), {0x8b, 0x48, 0x08, 0x83, 0xf9, last});
}
// 录像的文件名：程序里只有一个能改写的指针指着它。
std::uint32_t FileNamePointer(const Image& image, std::string_view name) {
    std::vector<std::uint32_t> found;
    image.EachText(name, [&](std::uint32_t text) { image.EachPointer(text, kWritable, [&](std::uint32_t at) { found.push_back(at); }); });
    return found.size() == 1 ? found.front() : 0;
}
// test eax,eax; jz …; cmp eax,上限; ja …：没有大小或者太大就不收。1.24 起是 8 MB，以前是 4 MB。
std::vector<std::uint32_t> SizeLimits(const Image& image) {
    std::vector<std::uint32_t> limits;
    for (const auto& section : image.sections) {
        if (!(section.traits & kCode) || section.end - section.begin < 32) continue;
        const auto code = reinterpret_cast<const unsigned char*>(image.bytes.data()) + section.begin;
        const auto last = section.end - section.begin - 7;
        for (std::uint32_t at = 8; at < last; ++at) {
            const auto* here = code + at;
            if (here[0] != 0x3d || here[1] || here[2] || (here[3] != 0x40 && here[3] != 0x80) || here[4] || here[5] != 0x0f || here[6] != 0x87) continue;
            if (here[-8] == 0x85 && here[-7] == 0xc0 && here[-6] == 0x0f && here[-5] == 0x84) limits.push_back(section.begin + at + 1);
        }
    }
    return limits;
}

// 离 at 最近的函数开头：编译器让函数从 16 的倍数开始，前面用 CC 填满。
std::uint32_t FunctionStart(const Image& image, std::uint32_t at) {
    for (auto start = at & ~15u; start >= 16 && at - start < 0x800; start -= 16)
        if (Contains(image.Code(start - 4, 4), {0xcc, 0xcc, 0xcc, 0xcc})) return start;
    return 0;
}
// at 起的代码是不是这样写的；-1 是哪个字节都行。
bool Reads(const Image& image, std::uint32_t at, std::initializer_list<int> wanted) {
    return std::ranges::equal(image.Code(at, static_cast<std::uint32_t>(wanted.size())), wanted,
        [](std::byte a, int b) { return b < 0 || std::to_integer<int>(a) == b; });
}

constexpr std::uint32_t kEventSlot = 3, kSelectRowSlot = 0x14c / 4; // 虚表里“处理一件事”“选中第几行”
constexpr int kLastMenuEvent = 0x21, kLastLanEvent = 0x0d;

} // namespace

GameLayoutSearch FindGameLayout(std::span<const std::byte> bytes, std::uint32_t base) {
    GameLayoutSearch search;
    auto image = Image::Open(bytes, false);
    if (!image) { search.missing = "它不是 32 位的程序文件"; return search; }
    image->loaded = base;
    GameLayout layout;
    layout.mainMenu = Method(*image, VirtualTable(*image, "CMainMenu"), kEventSlot);
    layout.lanScreen = Method(*image, VirtualTable(*image, "CLocalMultiplayerJoin"), kEventSlot);
    layout.list = VirtualTable(*image, "CListBoxWar3");
    layout.replayDraft = FileNamePointer(*image, "TempReplay.w3g");
    layout.replayFinal = FileNamePointer(*image, "Replay\\LastReplay.w3g");
    // 选中一行时先记下“没有选中”：mov [列表+1F8h],-1。
    const auto select = Method(*image, layout.list, kSelectRowSlot);
    if (!HandlesEvents(*image, layout.mainMenu, kLastMenuEvent)) search.missing = "找不到主菜单";
    else if (!HandlesEvents(*image, layout.lanScreen, kLastLanEvent)) search.missing = "找不到“局域网”画面";
    else if (!select || !Contains(image->Code(select, 48), {0xf8, 0x01, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff})) search.missing = "找不到“局域网”画面里的列表";
    else if (!layout.replayDraft || !layout.replayFinal) search.missing = "找不到录像的文件名";
    else {
        layout.sizeLimits = SizeLimits(*image);
        search.layout = std::move(layout);
    }
    return search;
}

std::optional<std::uint32_t> FindPauseGame(std::span<const std::byte> bytes, std::uint32_t base) {
    auto image = Image::Open(bytes, false);
    if (!image) return std::nullopt;
    image->loaded = base;
    std::vector<std::uint32_t> uses; // 只有这个函数会说“某某继续了游戏”
    image->EachText("RESUME_GAME_NOTIFY", [&](std::uint32_t text) { image->EachUse(text, [&](std::uint32_t at) { uses.push_back(at); }); });
    if (uses.size() != 1) return std::nullopt;
    const auto start = FunctionStart(*image, uses.front());
    const bool begins = Reads(*image, start, {0x81, 0xec, -1, 0x01, 0, 0, 0xa1}) || Reads(*image, start, {0x55, 0x8b, 0xec, 0x81, 0xec, -1, 0x01, 0, 0, 0xa1});
    // 自己清掉五个参数（ret 14h），后面就是填充。
    if (!start || !begins || !Contains(image->Code(uses.front(), 0x100), {0xc2, 0x14, 0x00, 0xcc})) return std::nullopt;
    return start;
}

std::optional<ScreenshotRequest> FindScreenshotRequest(std::span<const std::byte> bytes, std::uint32_t base) {
    auto image = Image::Open(bytes, false);
    if (!image) return std::nullopt;
    image->loaded = base;
    constexpr std::array key{std::byte{0x81}, std::byte{0x39}, std::byte{0x12}, std::byte{0x02}, std::byte{}, std::byte{}}; // cmp dword [ecx],212h
    std::vector<std::uint32_t> places;
    for (const auto& section : image->sections) {
        if (!(section.traits & kCode)) continue;
        const auto code = image->Of(section);
        for (auto from = code.begin(); (from = std::search(from, code.end(), key.begin(), key.end())) != code.end(); ++from)
            places.push_back(section.begin + static_cast<std::uint32_t>(from - code.begin()));
    }
    if (places.size() != 1) return std::nullopt;
    const auto at = places.front();
    ScreenshotRequest request;
    // 1.26 以前：……; mov eax,1; jne +5; mov [flag],eax; ret
    if (Reads(*image, at + 6, {0xb8, 1, 0, 0, 0, 0x75, 5, 0xa3, -1, -1, -1, -1, 0xc3})) request = {image->Dword(at + 14), at, 19};
    // 1.27：mov edx,[flag]; mov eax,1; ……; cmove edx,eax; mov [flag],edx; ret
    else if (at >= 11 && Reads(*image, at - 11, {0x8b, 0x15, -1, -1, -1, -1, 0xb8, 1, 0, 0, 0})
        && Reads(*image, at + 6, {0x0f, 0x44, 0xd0, 0x89, 0x15, -1, -1, -1, -1, 0xc3}) && image->Dword(at - 9) == image->Dword(at + 11))
        request = {image->Dword(at + 11), at - 11, 27};
    else return std::nullopt;
    request.flag -= base;
    return image->Data(request.flag, 4, kWritable) ? std::optional(request) : std::nullopt;
}

std::optional<LaidOutImage> LayOutImage(std::span<const std::byte> file) {
    const auto image = Image::Open(file, true);
    if (!image) return std::nullopt;
    LaidOutImage result;
    result.base = image->base;
    result.bytes.resize(image->size);
    const auto header = (std::min)({file.size(), result.bytes.size(), std::size_t{4096}});
    std::ranges::copy(file.first(header), result.bytes.begin());
    for (const auto& section : image->sections) {
        const auto count = (std::min)(section.fileBytes, section.end - section.begin);
        if (section.fileAt > file.size() || count > file.size() - section.fileAt) return std::nullopt;
        std::ranges::copy(file.subspan(section.fileAt, count), result.bytes.begin() + section.begin);
    }
    return result;
}

} // namespace War3Map::Runtime
