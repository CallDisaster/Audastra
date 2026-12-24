#include "War3MapCore/Match/MatchPlan.h"

#include "War3MapCore/Hash.h"

#include <windows.h>
#include <dxgi1_4.h>
#include <shellscalingapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <random>
#include <utility>

namespace War3Map::Match {
namespace {

// 一段 UTF-8 的头 limit 个字节，不切断一个字。
std::string_view Head(std::string_view text, std::size_t limit) {
    if (text.size() <= limit) return text;
    while (limit && (static_cast<unsigned char>(text[limit]) & 0xC0) == 0x80) --limit;
    return text.substr(0, limit);
}
bool UsableName(std::string_view text) {
    if (text.empty() || std::any_of(text.begin(), text.end(), [](char one) { return static_cast<unsigned char>(one) < 0x20; })) return false;
    return MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), static_cast<int>(text.size()), nullptr, 0) > 0;
}

DWORD GameVideoSetting(const wchar_t* name) {
    DWORD value = 0, bytes = sizeof(value);
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Blizzard Entertainment\\Warcraft III\\Video", name, RRF_RT_REG_DWORD, nullptr, &value, &bytes);
    return value;
}

} // namespace

std::vector<SeatChoice> UsualChoices(const Table& table, std::size_t windows) {
    std::vector<SeatChoice> choices(table.seats.size());
    for (std::size_t i = 0; i < choices.size(); ++i) {
        if (table.seats[i].computer) choices[i] = {SeatUse::Computer, table.seats[i].skill};
        else if (windows) { choices[i].use = SeatUse::Window; --windows; }
    }
    return choices;
}
bool ChoosesRace(const Seat& seat) { return seat.race & 0x40; }
bool Fits(const Table& table, const std::vector<SeatChoice>& choices) {
    if (choices.size() != table.seats.size() || !WindowsIn(choices)) return false;
    for (std::size_t i = 0; i < choices.size(); ++i) {
        const auto& [use, skill, race] = choices[i];
        if (skill > 2 || (table.seats[i].computer && use != SeatUse::Computer)) return false;
        if (race && (!ChoosesRace(table.seats[i]) || (race != 1 && race != 2 && race != 4 && race != 8 && race != 0x20))) return false;
    }
    return true;
}
std::size_t WindowsIn(const std::vector<SeatChoice>& choices) {
    return static_cast<std::size_t>(std::count_if(choices.begin(), choices.end(), [](const auto& choice) { return choice.use == SeatUse::Window; }));
}

namespace {
struct RaceLetter { char letter; std::uint8_t race; };
constexpr std::array<RaceLetter, 5> kRaces{{{'h', 1}, {'o', 2}, {'n', 4}, {'u', 8}, {'r', 0x20}}};
}
std::string WriteChoices(const std::vector<SeatChoice>& choices) {
    std::string text;
    for (const auto& choice : choices) {
        if (!text.empty()) text += ',';
        text += choice.use == SeatUse::Window ? "w" : choice.use == SeatUse::Computer ? "c" + std::to_string(choice.skill) : "-";
        for (const auto& [letter, race] : kRaces) if (race == choice.race) (text += ':') += letter;
    }
    return text;
}
std::optional<std::vector<SeatChoice>> ReadChoices(std::string_view text) {
    std::vector<SeatChoice> choices;
    for (bool more = !text.empty(); more;) {
        const auto end = text.find(',');
        auto one = text.substr(0, end);
        more = end != text.npos;
        text.remove_prefix(more ? end + 1 : text.size());
        SeatChoice choice;
        if (one.size() >= 2 && one[one.size() - 2] == ':') {
            const auto race = std::ranges::find(kRaces, one.back(), &RaceLetter::letter);
            if (race == kRaces.end()) return std::nullopt;
            choice.race = race->race;
            one.remove_suffix(2);
        }
        if (one == "w") choice.use = SeatUse::Window;
        else if (one.size() == 2 && one[0] == 'c' && one[1] >= '0' && one[1] <= '2') { choice.use = SeatUse::Computer; choice.skill = static_cast<std::uint8_t>(one[1] - '0'); }
        else if (one != "-") return std::nullopt;
        choices.push_back(choice);
    }
    return choices;
}

std::string SeatTitle(std::uint8_t colour) {
    constexpr std::array names{"红", "蓝", "青", "紫", "黄", "橙", "绿", "粉", "灰", "淡蓝", "暗绿", "棕"};
    return "玩家 " + std::to_string(colour + 1) + (colour < names.size() ? "（" + std::string(names[colour]) + "）" : std::string());
}
std::vector<std::string> PlayerNames(std::string_view author, const std::vector<std::uint8_t>& colours, std::size_t main) {
    const std::string own(UsableName(author) ? Head(author, kMaximumName) : std::string_view());
    std::vector<std::string> names;
    for (std::size_t i = 0; i < colours.size(); ++i) {
        const auto number = std::to_string(colours[i] + 1), plain = "玩家" + number;
        auto numbered = own.empty() ? plain : std::string(Head(own, kMaximumName - number.size())) + number;
        // 作者自己的名字恰好就是“名字2”这样的，别和二号窗口撞上。
        names.push_back(i == main && !own.empty() ? own : numbered == own ? plain : std::move(numbered));
    }
    return names;
}
std::vector<std::string> MemberNames(const std::vector<std::string>& names) {
    std::vector<std::string> result;
    for (std::size_t i = 0; i < names.size(); ++i) {
        const auto wanted = UsableName(names[i]) ? names[i] : "玩家" + std::to_string(i + 1);
        std::string name(Head(wanted, kMaximumName));
        for (std::size_t number = 2; std::ranges::find(result, name) != result.end(); ++number) {
            const auto text = std::to_string(number);
            name = std::string(Head(wanted, kMaximumName - text.size())) + text;
        }
        result.push_back(std::move(name));
    }
    return result;
}
std::string LanPlayerName() {
    // 游戏按字节存 UTF-8，要用同一个 ANSI 接口读回来。
    std::array<char, 256> text{};
    DWORD bytes = static_cast<DWORD>(text.size());
    if (RegGetValueA(HKEY_CURRENT_USER, "Software\\Blizzard Entertainment\\Warcraft III\\String", "userlocal", RRF_RT_REG_SZ, nullptr, text.data(), &bytes) != ERROR_SUCCESS) return {};
    const std::string name(text.data());
    return UsableName(name) ? name : std::string();
}

std::vector<Area> ArrangeWindows(const Area& screen, std::size_t count, double aspect, const Frame& frame) {
    std::size_t columns = 0, rows = 0;
    std::int32_t height = 0; // 画面的高
    for (std::size_t across = 1; across <= count; ++across) {
        const auto down = (count + across - 1) / across;
        const auto fits = static_cast<std::int32_t>((std::min)(screen.height / static_cast<double>(down) - frame.caption, screen.width / static_cast<double>(across) / aspect));
        if (fits > height) { height = fits; columns = across; rows = down; }
    }
    std::vector<Area> areas;
    if (!columns) return areas;
    const auto width = static_cast<std::int32_t>(std::lround(height * aspect)), tall = height + frame.caption;
    const auto left = screen.left + (screen.width - width * static_cast<std::int32_t>(columns)) / 2;
    const auto top = screen.top + (screen.height - tall * static_cast<std::int32_t>(rows)) / 2;
    for (std::size_t i = 0; i < count; ++i)
        areas.push_back({left + width * static_cast<std::int32_t>(i % columns) - frame.hidden, top + tall * static_cast<std::int32_t>(i / columns), width + 2 * frame.hidden, tall + frame.hidden});
    return areas;
}

bool Overlap(const Area& a, const Area& b) {
    return a.left < b.left + b.width && b.left < a.left + a.width && a.top < b.top + b.height && b.top < a.top + a.height;
}
std::optional<Area> FreeSpot(const Area& screen, const std::vector<Area>& taken, std::int32_t width, std::int32_t height) {
    // 空地总有一个角贴着屏幕的边，或者贴着哪个窗口的边。
    std::vector<std::int32_t> lefts{screen.left + screen.width - width, screen.left}, tops{screen.top + screen.height - height, screen.top};
    for (const auto& area : taken) {
        lefts.insert(lefts.end(), {area.left + area.width, area.left - width});
        tops.insert(tops.end(), {area.top + area.height, area.top - height});
    }
    std::ranges::sort(lefts, std::greater{});
    std::ranges::sort(tops, std::greater{});
    for (const auto left : lefts) for (const auto top : tops) {
        const Area spot{left, top, width, height};
        if (left < screen.left || top < screen.top || left + width > screen.left + screen.width || top + height > screen.top + screen.height) continue;
        if (std::ranges::none_of(taken, [&](const auto& area) { return Overlap(area, spot); })) return spot;
    }
    return std::nullopt;
}
std::vector<Area> ArrangeWindowsBeside(const Area& screen, std::size_t count, double aspect, const Frame& frame, std::int32_t width, std::int32_t height) {
    auto areas = ArrangeWindows(screen, count, aspect, frame);
    if (!width || FreeSpot(screen, areas, width, height)) return areas;
    const auto spare = frame.hidden + 8; // 窗口的宽取整以后，一排可能多出几个像素
    auto narrow = ArrangeWindows({screen.left, screen.top, screen.width - width - spare, screen.height}, count, aspect, frame);
    auto low = ArrangeWindows({screen.left, screen.top, screen.width, screen.height - height - spare}, count, aspect, frame);
    auto& larger = low.empty() || (!narrow.empty() && narrow.front().height >= low.front().height) ? narrow : low;
    return larger.empty() ? areas : larger;
}

std::vector<Area> ArrangeWindowsOn(void* monitor, std::size_t count, std::int32_t width, std::int32_t height) {
    const auto screen = monitor ? static_cast<HMONITOR>(monitor) : MonitorFromPoint({}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO info{sizeof(info), {}, {}, 0};
    if (!GetMonitorInfoW(screen, &info)) return {};
    UINT dpi = USER_DEFAULT_SCREEN_DPI, vertical = 0;
    (void)GetDpiForMonitor(screen, MDT_EFFECTIVE_DPI, &dpi, &vertical);
    const auto metric = [dpi](int index) { return GetSystemMetricsForDpi(index, dpi); };
    const auto border = metric(SM_CXSIZEFRAME) + metric(SM_CXPADDEDBORDER), caption = metric(SM_CYCAPTION) + border;
    const auto across = GameVideoSetting(L"reswidth"), down = GameVideoSetting(L"resheight");
    return ArrangeWindowsBeside({info.rcWork.left, info.rcWork.top, info.rcWork.right - info.rcWork.left, info.rcWork.bottom - info.rcWork.top}, count,
        across && down ? static_cast<double>(across) / down : 4.0 / 3, {caption, border - 1}, width ? width + 2 * border : 0, height + caption + border);
}

MemoryAmount MemoryFor(std::size_t windows, std::size_t withWarVK, std::uint64_t mapBytes) {
    constexpr std::uint64_t mebibyte = 1024 * 1024;
    // 实测，每个窗口：小图 200 MB 内存，7 MB 的图 350 MB，345 MB 的图 860 MB。带光影的另有一个画面进程：
    // 小图 0.9 GB 内存、0.5 GB 显存，345 MB 的图 1.45 GB 内存、0.9 GB 显存。
    const auto more = mapBytes + mapBytes / 2;
    return {windows * (350 * mebibyte + more) + withWarVK * (950 * mebibyte + more), windows * 60 * mebibyte + withWarVK * (560 * mebibyte + mapBytes)};
}
MemoryAmount ReadSpareMemory() {
    MemoryAmount spare;
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory)) spare.system = memory.ullAvailPhys;
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return spare;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter; // 第一块就是游戏会用的那块
    Microsoft::WRL::ComPtr<IDXGIAdapter3> current;
    DXGI_QUERY_VIDEO_MEMORY_INFO video{};
    if (SUCCEEDED(factory->EnumAdapters1(0, &adapter)) && SUCCEEDED(adapter.As(&current))
        && SUCCEEDED(current->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &video)) && video.Budget > video.CurrentUsage)
        spare.video = video.Budget - video.CurrentUsage;
    return spare;
}
bool HasWarVK(const std::filesystem::path& gameRoot) {
    const auto file = gameRoot / L"d3d9.dll";
    DWORD ignored = 0;
    const auto bytes = GetFileVersionInfoSizeW(file.c_str(), &ignored);
    std::vector<std::byte> info(bytes);
    if (!bytes || !GetFileVersionInfoW(file.c_str(), 0, bytes, info.data())) return false;
    struct { WORD language, codePage; }* translation = nullptr;
    UINT length = 0;
    if (!VerQueryValueW(info.data(), L"\\VarFileInfo\\Translation", reinterpret_cast<void**>(&translation), &length) || length < sizeof(*translation)) return false;
    std::array<wchar_t, 64> key{};
    swprintf_s(key.data(), key.size(), L"\\StringFileInfo\\%04x%04x\\ProductName", translation->language, translation->codePage);
    const wchar_t* product = nullptr;
    return VerQueryValueW(info.data(), key.data(), reinterpret_cast<void**>(const_cast<wchar_t**>(&product)), &length) && length && std::wstring_view(product) == L"WarVK";
}

Result<MatchMap> ReadSeatedMap(const std::filesystem::path& map, const std::filesystem::path& gameRoot, const std::vector<SeatChoice>& choices, const std::vector<Seat>& offered) {
    auto read = ReadMatchMap(map, gameRoot);
    if (!read.Succeeded()) return read;
    auto& seats = read.value->table.seats;
    if (!Fits(read.value->table, choices) || (!offered.empty() && offered != seats))
        return Result<MatchMap>::Failure("Map.Match", "MATCH_SEATS_CHANGED", "地图的玩家设置和刚才选座位时不一样了，请重新选一次。");
    for (std::size_t i = 0; i < seats.size(); ++i) {
        seats[i].computer = choices[i].use == SeatUse::Computer;
        seats[i].skill = choices[i].skill;
        if (choices[i].race) seats[i].race = choices[i].race | 0x40;
    }
    return read;
}

Result<LocalMatch> OpenLocalMatch(const LocalMatchRequest& request) {
    auto map = ReadSeatedMap(request.map, request.gameRoot, request.choices, request.offered);
    if (!map.Succeeded()) return {std::nullopt, std::move(map.diagnostics)};
    auto table = std::move(map.value->table);
    LocalMatch match;
    MatchServer::Setup setup;
    std::size_t main = 0;
    for (std::size_t i = 0; i < table.seats.size(); ++i) {
        if (request.choices[i].use != SeatUse::Window) continue;
        if (i == request.main) main = match.colours.size();
        setup.game.seats.push_back(i);
        match.colours.push_back(table.seats[i].colour);
    }
    std::random_device random;
    setup.game.mapPath = request.gamePath;
    setup.game.check = map.value->check;
    setup.game.table = std::move(table);
    setup.game.key = random();
    setup.game.seed = random();
    auto server = MatchServer::Open(std::move(setup));
    if (!server.Succeeded()) return {std::nullopt, std::move(server.diagnostics)};
    match.server = std::move(*server.value);
    match.names = PlayerNames(request.author, match.colours, main);
    for (std::size_t player = 0; player < match.colours.size(); ++player) {
        Runtime::MatchWindow window;
        window.name = match.names[player];
        window.title = SeatTitle(match.colours[player]);
        window.announcement = match.server->Announcement(player);
        if (player < request.areas.size()) {
            const auto& area = request.areas[player];
            window.left = area.left; window.top = area.top; window.width = area.width; window.height = area.height;
        }
        // 作者听着的是主窗口；其余的不出声，出现时也不抢到它前面。
        window.quiet = window.silent = player != main;
        window.systemGraphics = request.graphicsOnlyMain && player != main;
        match.windows.insert(player == main ? match.windows.begin() : match.windows.end(), std::move(window));
    }
    return Result<LocalMatch>::Success(std::move(match));
}

} // namespace War3Map::Match
