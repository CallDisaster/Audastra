// 由 tools/design_tokens.py 从 assets/design/tokens.json 生成，请勿手改。
#pragma once

#include <array>
#include <cstdint>
#include <string_view>

namespace War3Map::UiKit::Tokens {

struct Color {
    std::uint8_t r, g, b, a;
};

struct ThemeColors {
    Color bg;
    Color panel;
    Color raised;
    Color hover;
    Color line;
    Color text;
    Color textBody;
    Color inlineCodeAccent;
    Color muted;
    Color dim;
    Color disabled;
    Color accent;
    Color accentSoft;
    Color accentLine;
    Color selection;
    Color scrollbar;
    Color amber;
    Color violet;
    Color blue;
    Color red;
    Color fill;
    Color fill2;
    Color line2;
    Color accentText;
    Color onAccent;
    Color ok;
};

struct ThemeTokens {
    std::string_view id;
    std::string_view label;
    bool dark;
    ThemeColors colors;
};

inline constexpr std::array<ThemeTokens, 4> kThemes{{
    {"ember", "暖墨", true, {
        {25, 24, 23, 255}, // bg
        {31, 30, 28, 255}, // panel
        {38, 37, 35, 255}, // raised
        {47, 45, 43, 255}, // hover
        {52, 50, 47, 255}, // line
        {244, 241, 234, 255}, // text
        {220, 214, 203, 255}, // textBody
        {232, 166, 132, 255}, // inlineCodeAccent
        {168, 161, 150, 255}, // muted
        {128, 121, 110, 255}, // dim
        {92, 87, 80, 255}, // disabled
        {217, 119, 87, 255}, // accent
        {217, 119, 87, 36}, // accentSoft
        {138, 82, 64, 255}, // accentLine
        {94, 60, 46, 255}, // selection
        {79, 75, 70, 255}, // scrollbar
        {227, 178, 110, 255}, // amber
        {181, 157, 240, 255}, // violet
        {130, 169, 217, 255}, // blue
        {238, 79, 108, 255}, // red
        {250, 249, 245, 10}, // fill
        {250, 249, 245, 18}, // fill2
        {250, 249, 245, 36}, // line2
        {232, 166, 132, 255}, // accentText
        {26, 23, 20, 255}, // onAccent
        {99, 216, 175, 255}, // ok
    }},
    {"graphite", "石墨", true, {
        {20, 20, 22, 255}, // bg
        {25, 26, 29, 255}, // panel
        {34, 36, 41, 255}, // raised
        {43, 46, 53, 255}, // hover
        {42, 45, 52, 255}, // line
        {238, 240, 244, 255}, // text
        {213, 216, 222, 255}, // textBody
        {159, 227, 196, 255}, // inlineCodeAccent
        {142, 147, 158, 255}, // muted
        {107, 112, 123, 255}, // dim
        {85, 89, 99, 255}, // disabled
        {110, 231, 183, 255}, // accent
        {110, 231, 183, 34}, // accentSoft
        {59, 130, 102, 255}, // accentLine
        {44, 71, 63, 255}, // selection
        {59, 63, 72, 255}, // scrollbar
        {234, 179, 100, 255}, // amber
        {192, 132, 252, 255}, // violet
        {96, 165, 250, 255}, // blue
        {242, 132, 124, 255}, // red
        {255, 255, 255, 10}, // fill
        {255, 255, 255, 18}, // fill2
        {255, 255, 255, 36}, // line2
        {167, 243, 208, 255}, // accentText
        {11, 31, 23, 255}, // onAccent
        {74, 222, 128, 255}, // ok
    }},
    {"midnight", "深海", true, {
        {13, 19, 28, 255}, // bg
        {19, 28, 39, 255}, // panel
        {27, 39, 54, 255}, // raised
        {35, 51, 70, 255}, // hover
        {39, 57, 77, 255}, // line
        {235, 241, 247, 255}, // text
        {200, 213, 227, 255}, // textBody
        {159, 213, 235, 255}, // inlineCodeAccent
        {139, 160, 181, 255}, // muted
        {104, 125, 148, 255}, // dim
        {82, 101, 122, 255}, // disabled
        {125, 211, 252, 255}, // accent
        {125, 211, 252, 26}, // accentSoft
        {59, 120, 158, 255}, // accentLine
        {49, 79, 99, 255}, // selection
        {57, 80, 104, 255}, // scrollbar
        {234, 179, 100, 255}, // amber
        {194, 168, 245, 255}, // violet
        {125, 211, 252, 255}, // blue
        {242, 132, 124, 255}, // red
        {255, 255, 255, 10}, // fill
        {255, 255, 255, 18}, // fill2
        {255, 255, 255, 36}, // line2
        {186, 230, 253, 255}, // accentText
        {8, 32, 50, 255}, // onAccent
        {110, 231, 183, 255}, // ok
    }},
    {"paper", "浅色", false, {
        {239, 243, 241, 255}, // bg
        {248, 250, 249, 255}, // panel
        {255, 255, 255, 255}, // raised
        {227, 236, 231, 255}, // hover
        {210, 221, 215, 255}, // line
        {27, 40, 34, 255}, // text
        {51, 68, 60, 255}, // textBody
        {36, 107, 76, 255}, // inlineCodeAccent
        {88, 109, 99, 255}, // muted
        {110, 130, 120, 255}, // dim
        {148, 164, 156, 255}, // disabled
        {24, 107, 75, 255}, // accent
        {24, 107, 75, 20}, // accentSoft
        {122, 179, 153, 255}, // accentLine
        {167, 199, 186, 255}, // selection
        {178, 194, 186, 255}, // scrollbar
        {154, 103, 24, 255}, // amber
        {108, 73, 168, 255}, // violet
        {34, 107, 143, 255}, // blue
        {196, 56, 48, 255}, // red
        {27, 40, 34, 10}, // fill
        {27, 40, 34, 18}, // fill2
        {27, 40, 34, 36}, // line2
        {20, 92, 64, 255}, // accentText
        {255, 255, 255, 255}, // onAccent
        {30, 142, 90, 255}, // ok
    }},
}};

inline constexpr std::string_view kDefaultTheme = "ember";

inline constexpr std::array<std::string_view, 7> kUiFontFamilies{"Microsoft YaHei UI", "Microsoft YaHei", "Source Han Sans SC VF", "Source Han Sans SC", "Segoe UI Variable", "Segoe UI", "sans-serif"};
inline constexpr std::array<std::string_view, 4> kCodeFontFamilies{"JetBrains Mono", "Cascadia Mono", "Consolas", "monospace"};

namespace Size {
inline constexpr int kFontTiny = 11;
inline constexpr int kFontSmall = 12;
inline constexpr int kFontBody = 13;
inline constexpr int kFontTitle = 16;
inline constexpr int kFontHeading = 20;
inline constexpr int kRadiusNone = 0;
inline constexpr int kRadiusXs = 4;
inline constexpr int kRadiusSm = 6;
inline constexpr int kRadiusMd = 8;
inline constexpr int kRadiusLg = 12;
inline constexpr int kRadiusXl = 16;
inline constexpr int kRadiusPill = 999;
inline constexpr int kRadiusSmall = 6;
inline constexpr int kRadius = 8;
inline constexpr int kRadiusLarge = 12;
inline constexpr int kShadowPopover = 8;
inline constexpr int kShadowDialog = 12;
inline constexpr int kPopoverPadding = 6;
inline constexpr int kMenuItemHeight = 32;
inline constexpr int kRowHeight = 28;
inline constexpr int kHeaderHeight = 54;
} // namespace Size

namespace Weight {
inline constexpr int kWeightRegular = 400;
inline constexpr int kWeightMedium = 500;
inline constexpr int kWeightBold = 700;
} // namespace Weight

} // namespace War3Map::UiKit::Tokens
