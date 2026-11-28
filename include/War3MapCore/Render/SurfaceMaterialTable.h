#pragma once

#include "War3MapCore/Render/WorldModelScene.h"
#include "War3MapCore/Types.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Render {
// 地图的物体类型表面材质表（地图归档里的 WarVK\materials.ini）。格式与 WarVK 的同名表相同：
// 每节一个四字符 rawcode，键 normal/orm/detailNormal/detailOrm/detailAlbedo 是地图归档内的图片路径，
// normalY = gl|dx，normalScale 0..8、roughness 0..4、metallic 0..1、occlusion 0..1、specular 0..4、
// detailScale 8..65536、detailStrength 0..4、shader = surface|water（默认 surface）。“;”或“#”之后是注释。
// 同名节合并，最多 256 节。未知键、坏数值、坏节名逐行给出警告并跳过（坏数值保留原值）；
// surface 节没有任何图片时丢弃并警告；water 节不需要图片。
//
// 分层细节：[detail:名字] 小节是一套细节图（normal、orm、albedo，与 detailNormal、detailOrm、detailAlbedo 同义；
// scale 8..65536，默认 256）。名字为字母、数字与 _ - .，1–64 个字符，区分大小写；方括号内与“detail:”之后的
// 首尾空白不算，前缀只认小写且冒号前不能有空白。同名合并，最多 64 套，第 65 套起整节忽略。
// 类型节的 mask 是遮罩图（RGBA 线性 8 位，不预乘，第一套 UV；权重为各通道 ÷ 四通道之和），
// detailSets = R、G、B、A 顺序的 1–4 个细节集名，“-”为空通道，少写的通道为空。超过 4 项、有空项
// （含末尾多一个逗号）或名字不合规则时整行无效（保留之前的有效值）。读完整张表后才按名字找细节集，
// [detail:] 写在类型前后都行；找不到或没有图的细节集只跳过该通道。至少一个通道解析到时这一类型是分层的：
// 它的 detailNormal、detailOrm、detailAlbedo、detailScale 不再起作用；没有 mask 而解析到两个以上时只用
// R→A 第一个。没有一个通道解析到时照旧用单套细节，mask 不起作用。规则只在本头文件与 SurfaceMaterialDetailUsage 定义。
// 编辑器视口只画单套细节：不按遮罩时画用到的那一套；按遮罩混合时视口不画细节层（只在游戏里混合）。
//
// rawcode 与键名区分大小写，和游戏一侧读取一致。键的名称、范围与行的切分只在本头文件定义一次，
// 读表（ParseSurfaceMaterialTable）与原地编辑（SurfaceMaterialTableDocument）共用。
inline constexpr std::string_view kSurfaceMaterialTablePath = "WarVK\\materials.ini";
inline constexpr std::size_t kSurfaceMaterialTableMaxTypes = 256;
inline constexpr std::size_t kSurfaceMaterialMaxDetailSets = 64;
inline constexpr std::size_t kSurfaceMaterialDetailNameMax = 64;
inline constexpr std::size_t kSurfaceMaterialDetailChannels = 4; // 遮罩的 R、G、B、A
inline constexpr std::string_view kSurfaceMaterialDetailPrefix = "detail:";

enum class SurfaceMaterialKeyKind : std::uint8_t { Image, Number, Choice, DetailSets };

struct SurfaceMaterialKey {
    std::string_view name;  // 表里的键名
    std::string_view label; // 界面中文名
    SurfaceMaterialKeyKind kind = SurfaceMaterialKeyKind::Image;
    float minimum = 0, maximum = 0, defaultValue = 0;                   // Number
    std::array<std::string_view, 2> choices{};                          // Choice：第一个为默认
};

// 类型节的键。
inline constexpr std::array<SurfaceMaterialKey, 16> kSurfaceMaterialKeys{{
    {"shader", "着色方式", SurfaceMaterialKeyKind::Choice, 0, 0, 0, {"surface", "water"}},
    {"normal", "法线", SurfaceMaterialKeyKind::Image},
    {"orm", "ORM（遮蔽/粗糙度/金属）", SurfaceMaterialKeyKind::Image},
    {"detailNormal", "细节法线", SurfaceMaterialKeyKind::Image},
    {"detailOrm", "细节 ORM", SurfaceMaterialKeyKind::Image},
    {"detailAlbedo", "细节颜色（只取亮度）", SurfaceMaterialKeyKind::Image},
    {"normalY", "法线朝向", SurfaceMaterialKeyKind::Choice, 0, 0, 0, {"gl", "dx"}},
    {"normalScale", "法线强度", SurfaceMaterialKeyKind::Number, 0, 8, 1},
    {"roughness", "粗糙度", SurfaceMaterialKeyKind::Number, 0, 4, 1},
    {"metallic", "金属度", SurfaceMaterialKeyKind::Number, 0, 1, 1},
    {"occlusion", "遮蔽", SurfaceMaterialKeyKind::Number, 0, 1, 1},
    {"specular", "高光", SurfaceMaterialKeyKind::Number, 0, 4, 1},
    {"detailScale", "细节尺寸", SurfaceMaterialKeyKind::Number, 8, 65536, 256},
    {"detailStrength", "细节强度", SurfaceMaterialKeyKind::Number, 0, 4, 1},
    {"mask", "细节遮罩", SurfaceMaterialKeyKind::Image},
    {"detailSets", "细节集（R/G/B/A）", SurfaceMaterialKeyKind::DetailSets},
}};

// [detail:名字] 小节的键。
inline constexpr std::array<SurfaceMaterialKey, 4> kSurfaceMaterialDetailKeys{{
    {"normal", "细节法线", SurfaceMaterialKeyKind::Image},
    {"orm", "细节 ORM", SurfaceMaterialKeyKind::Image},
    {"albedo", "细节颜色（只取亮度）", SurfaceMaterialKeyKind::Image},
    {"scale", "细节尺寸", SurfaceMaterialKeyKind::Number, 8, 65536, 256},
}};

[[nodiscard]] const SurfaceMaterialKey* FindSurfaceMaterialKey(std::string_view name) noexcept;
[[nodiscard]] const SurfaceMaterialKey* FindSurfaceMaterialDetailKey(std::string_view name) noexcept;
// 细节集的图片键对应的单套细节键（normal → detailNormal、orm → detailOrm、albedo → detailAlbedo）：图片检查按它做。
[[nodiscard]] std::string_view SurfaceMaterialDetailImageKey(std::string_view detailKey) noexcept;
// 与 WarVK 相同：可带一个“+”，整段都是有限数且在范围内。
[[nodiscard]] std::optional<float> ParseSurfaceMaterialNumber(std::string_view text, const SurfaceMaterialKey& key);
// 节名：四个可打印 ASCII 字符（不含空白）。
[[nodiscard]] bool SurfaceMaterialRawcode(std::string_view text) noexcept;
// 细节集名：字母、数字与 _ - .，1–64 个字符。
[[nodiscard]] bool SurfaceMaterialDetailName(std::string_view text) noexcept;

using SurfaceMaterialDetailChannelNames = std::array<std::string, kSurfaceMaterialDetailChannels>; // 空串为空通道
// detailSets 一行的读法：problem 非空时整行无效（中文原因）。
struct SurfaceMaterialDetailSetsRead {
    SurfaceMaterialDetailChannelNames channels;
    std::string problem;
};
[[nodiscard]] SurfaceMaterialDetailSetsRead ReadSurfaceMaterialDetailSets(std::string_view text);
// 写回表里的文本：按 R、G、B、A 用“, ”连接，空通道写“-”，去掉末尾的空通道；全空时为空串。
[[nodiscard]] std::string SurfaceMaterialDetailSetsText(const SurfaceMaterialDetailChannelNames& channels);
[[nodiscard]] std::string_view SurfaceMaterialDetailChannelName(std::size_t channel) noexcept; // "R" "G" "B" "A"

// 按 WarVK 的规则决定一个类型的细节集怎么用。resolved：该通道的细节集存在且有图。
struct SurfaceMaterialDetailUse {
    std::array<bool, kSurfaceMaterialDetailChannels> used{}; // 游戏里用到的通道
    bool layered = false;   // 至少一个通道用到：detailNormal、detailOrm、detailAlbedo、detailScale 不起作用
    bool masked = false;    // 写了 mask：按遮罩混合 used 里的通道（游戏里读不到遮罩文件时退回只用第一个）
    bool firstOnly = false; // 解析到两个以上却没有 mask：只用 R→A 第一个
    [[nodiscard]] std::optional<std::size_t> Single() const noexcept; // 不按遮罩时用的那个通道
};
[[nodiscard]] SurfaceMaterialDetailUse SurfaceMaterialDetailUsage(
    const std::array<bool, kSurfaceMaterialDetailChannels>& resolved, bool hasMask) noexcept;

// 一行的读法（行内“;”或“#”之后是注释）。value 的位置指向原行，供原地改值。
struct SurfaceMaterialLine {
    enum class Kind : std::uint8_t { Blank, Section, BadSection, DetailSection, KeyValue, Bad };
    Kind kind = Kind::Blank;
    std::string_view rawcode;           // Section
    std::string_view detail;            // DetailSection：细节集名；BadSection 且 detailHeader 时为不合规的名字
    bool detailHeader = false;          // DetailSection，或以“detail:”开头而名字不合规则的 BadSection
    std::string_view key, value;        // KeyValue：已去空白
    std::size_t valueBegin = 0, valueEnd = 0; // KeyValue：value 在原行里的 [begin, end)；空值时两者都在“=”之后
    [[nodiscard]] bool Header() const noexcept {
        return kind == Kind::Section || kind == Kind::BadSection || kind == Kind::DetailSection;
    }
};
[[nodiscard]] SurfaceMaterialLine ReadSurfaceMaterialLine(std::string_view line) noexcept;

struct SurfaceMaterialTable {
    std::map<std::string, std::shared_ptr<const ModelSurfaceMaterial>, std::less<>> byRawcode;
    std::vector<Diagnostic> warnings;
    [[nodiscard]] std::shared_ptr<const ModelSurfaceMaterial> Find(std::string_view rawcode) const;
};
// 视口用的读法：分层的类型不按遮罩时把用到的那套细节集当作单套细节（路径与 scale），按遮罩时不带细节图。
[[nodiscard]] SurfaceMaterialTable ParseSurfaceMaterialTable(std::string_view text);
}
