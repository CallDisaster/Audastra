#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

// 多开测试：编辑器、启动器和游戏里的启动组件之间说一个测试窗口怎么开、走到了哪一步。
namespace War3Map::Runtime {

struct MatchWindow {
    std::string name;            // 玩家名，UTF-8，1 到 15 字节
    std::string title;           // 窗口标题，UTF-8；空着用游戏自己的
    std::string announcement;    // 编辑器开的那一局的公告，原样交给游戏
    std::int32_t left = 0, top = 0, width = 0, height = 0; // 整个窗口放在哪里，屏幕上的实际像素；宽为 0 时由游戏自己定
    bool quiet = false;          // 出现时不抢前台
    bool silent = false;         // 没有声音
    bool systemGraphics = false; // 用系统的 d3d9.dll，不装载游戏目录里的那个
    [[nodiscard]] bool operator==(const MatchWindow&) const = default;
};

// 走到哪一步，挂在游戏主窗口的这个属性上，值是步骤加一；编辑器从外面看得到。
inline constexpr wchar_t kMatchStageProperty[] = L"Audastra.MatchStage.V1";
enum class MatchStage : std::uint32_t {
    Starting, // 游戏在启动
    Menu,     // 主菜单出来了
    Looking,  // 在“局域网”里等着看见这一局
    Joining,  // 看见了，正在进去
    Joined,   // 进来了
    Refused,  // 主机没让进
};

inline constexpr std::size_t kMatchNameBytes = 15, kMatchTitleBytes = 120, kMatchAnnouncementBytes = 600;

[[nodiscard]] inline bool ValidMatchWindow(const MatchWindow& window) {
    const auto text = [](const std::string& value, std::size_t limit) {
        if (value.size() > limit) return false;
        for (const char one : value) if (static_cast<unsigned char>(one) < 0x20) return false;
        return true;
    };
    const auto& packet = window.announcement;
    return !window.name.empty() && text(window.name, kMatchNameBytes) && text(window.title, kMatchTitleBytes)
        && packet.size() >= 16 && packet.size() <= kMatchAnnouncementBytes && packet[0] == '\xF7' && packet[1] == '\x30'
        && static_cast<unsigned char>(packet[2]) + 256u * static_cast<unsigned char>(packet[3]) == packet.size()
        && window.width >= 0 && window.height >= 0 && window.width <= 16384 && window.height <= 16384 && !window.width == !window.height
        && window.left >= -65536 && window.left <= 65536 && window.top >= -65536 && window.top <= 65536;
}

// 命令行里的写法：只有数字、小写十六进制、负号和分号，不用加引号。
[[nodiscard]] inline std::wstring WriteMatchWindow(const MatchWindow& window) {
    std::wstring text = L"1";
    for (const auto number : {window.left, window.top, window.width, window.height,
        static_cast<std::int32_t>(window.quiet) | static_cast<std::int32_t>(window.silent) << 1 | static_cast<std::int32_t>(window.systemGraphics) << 2})
        text += L";" + std::to_wstring(number);
    for (const auto* bytes : {&window.name, &window.title, &window.announcement}) {
        text += L';';
        for (const char one : *bytes) for (const int shift : {4, 0}) text += L"0123456789abcdef"[static_cast<unsigned char>(one) >> shift & 15];
    }
    return text;
}

[[nodiscard]] inline std::optional<MatchWindow> ReadMatchWindow(std::wstring_view text) {
    std::array<std::wstring_view, 9> parts;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        const auto end = text.find(L';');
        if ((end == text.npos) != (i + 1 == parts.size())) return std::nullopt;
        parts[i] = text.substr(0, end);
        text.remove_prefix(end == text.npos ? text.size() : end + 1);
    }
    std::array<std::int32_t, 6> numbers{};
    for (std::size_t i = 0; i < numbers.size(); ++i) {
        const bool negative = parts[i].starts_with(L'-');
        const auto digits = parts[i].substr(negative ? 1 : 0);
        if (digits.empty() || digits.size() > 6) return std::nullopt;
        for (const wchar_t one : digits) {
            if (one < L'0' || one > L'9') return std::nullopt;
            numbers[i] = numbers[i] * 10 + (one - L'0');
        }
        if (negative) numbers[i] = -numbers[i];
    }
    MatchWindow window;
    const std::array<std::string*, 3> bytes{&window.name, &window.title, &window.announcement};
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        const auto hex = parts[numbers.size() + i];
        if (hex.size() % 2 || hex.size() > 2 * kMatchAnnouncementBytes) return std::nullopt;
        for (std::size_t at = 0; at < hex.size(); at += 2) {
            int value = 0;
            for (const wchar_t one : hex.substr(at, 2)) {
                const int digit = one >= L'0' && one <= L'9' ? one - L'0' : one >= L'a' && one <= L'f' ? one - L'a' + 10 : -1;
                if (digit < 0) return std::nullopt;
                value = value * 16 + digit;
            }
            *bytes[i] += static_cast<char>(value);
        }
    }
    window.left = numbers[1]; window.top = numbers[2]; window.width = numbers[3]; window.height = numbers[4];
    window.quiet = numbers[5] & 1; window.silent = numbers[5] & 2; window.systemGraphics = numbers[5] & 4;
    if (numbers[0] != 1 || numbers[5] < 0 || numbers[5] > 7 || !ValidMatchWindow(window)) return std::nullopt;
    return window;
}

} // namespace War3Map::Runtime
