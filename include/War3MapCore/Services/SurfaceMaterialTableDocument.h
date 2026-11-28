#pragma once

#include "War3MapCore/Render/SurfaceMaterialTable.h"
#include "War3MapCore/Types.h"

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Services {
// 地图材质表（WarVK\materials.ini）的原地编辑，界面、MCP 与保存前检查共用。
// 只改动涉及的行：注释、未知键、坏行、空行、BOM 与每行原来的换行符都保持原样，新加的行用原文件的换行风格
// （新表为 CRLF）。读法与 Render::ParseSurfaceMaterialTable 相同（同一份键表与行读法）：同名节合并，
// 坏值不覆盖之前的好值，超过 256 种类型、64 套细节集之后的节被忽略。
inline constexpr std::string_view kSurfaceMaterialSubsystem = "Services.SurfaceMaterials";

struct SurfaceMaterialSection {
    std::string rawcode;
    std::size_t headers = 0; // 同名节头个数；大于 1 时读表已合并
    std::size_t line = 0;    // 第一个节头的行号（从 1 起）
    // 与 Render::kSurfaceMaterialKeys 对齐。values：生效的原文值（坏值不覆盖之前的好值；没写或只写了坏值时为空）。
    std::array<std::optional<std::string>, Render::kSurfaceMaterialKeys.size()> values;
    // 最后一次写的值无效：读表保留之前的值或默认值。
    std::array<bool, Render::kSurfaceMaterialKeys.size()> invalid{};
    std::vector<std::string> unknownKeys;
};

// 一套细节集（[detail:名字]），字段含义同 SurfaceMaterialSection，与 Render::kSurfaceMaterialDetailKeys 对齐。
struct SurfaceMaterialDetailSet {
    std::string name;
    std::size_t headers = 0;
    std::size_t line = 0;
    std::array<std::optional<std::string>, Render::kSurfaceMaterialDetailKeys.size()> values;
    std::array<bool, Render::kSurfaceMaterialDetailKeys.size()> invalid{};
    std::vector<std::string> unknownKeys;
    [[nodiscard]] bool HasImages() const noexcept;
};

// 一个类型的 detailSets 按表里的细节集解析的结果；怎么用的规则只在 Render::SurfaceMaterialDetailUsage。
struct SurfaceMaterialDetailResolution {
    Render::SurfaceMaterialDetailChannelNames names; // detailSets 生效值的各通道（没写时全空）
    std::array<bool, Render::kSurfaceMaterialDetailChannels> found{}, hasImages{};
    bool written = false; // detailSets 有生效值
    bool mask = false;    // mask 有非空的生效值
    Render::SurfaceMaterialDetailUse use;
};
[[nodiscard]] SurfaceMaterialDetailResolution ResolveSurfaceMaterialDetails(const SurfaceMaterialSection& section,
    const std::vector<SurfaceMaterialDetailSet>& sets);

// 检查并规整一个键的值：图片路径不能为空、不能有首尾空白、控制字符或“;”“#”（会被读成注释）；
// 数值须在键的范围内，按最短十进制写出；选项须是两个取值之一；detailSets 须是合规的 1–4 项且至少一个细节集，
// 按“a, b, -, d”写出（去掉末尾的空通道）。
[[nodiscard]] Result<std::string> NormalizeSurfaceMaterialValue(std::string_view key, std::string_view value);
// 细节集的键（normal、orm、albedo、scale），规则同上。
[[nodiscard]] Result<std::string> NormalizeSurfaceMaterialDetailValue(std::string_view key, std::string_view value);

class SurfaceMaterialTableDocument {
public:
    // 不会失败：坏行按读表规则给出警告并原样保留。
    [[nodiscard]] static SurfaceMaterialTableDocument Parse(std::string_view text);
    [[nodiscard]] std::string Text() const;
    // 等同 Render::ParseSurfaceMaterialTable(Text())。
    [[nodiscard]] Render::SurfaceMaterialTable Table() const;
    // 读表接受的类型，按第一次出现的顺序。
    [[nodiscard]] std::vector<SurfaceMaterialSection> Sections() const;
    [[nodiscard]] std::optional<SurfaceMaterialSection> Section(std::string_view rawcode) const;
    // 读表接受的细节集，按第一次出现的顺序。
    [[nodiscard]] std::vector<SurfaceMaterialDetailSet> DetailSets() const;
    [[nodiscard]] std::optional<SurfaceMaterialDetailSet> DetailSet(std::string_view name) const;
    // detailSets 生效值里写了这套细节集的类型，按表中顺序。
    [[nodiscard]] std::vector<std::string> DetailSetUsers(std::string_view name) const;

    // 改一个键。已写过时只改最后一次出现的那一行的值（行内注释保留）；没写过时加在本类型最后一节的最后一个
    // 已知键之后（没有已知键时紧跟节头）；类型不存在时在表尾新加一节。值非法、类型已满 256 种时拒绝，原文不变。
    [[nodiscard]] Status Set(std::string_view rawcode, std::string_view key, std::string_view value);
    // 删去这个键在本类型各节里的所有行；行内有注释时注释留作单独一行。没写过时不变。
    [[nodiscard]] Status Unset(std::string_view rawcode, std::string_view key);
    // 删去本类型的每一节：从节头到下一节头之前（紧挨下一节头的注释行属于下一节，保留）。类型不存在时报错。
    [[nodiscard]] Status RemoveSection(std::string_view rawcode);

    // 新建一套空细节集（只有节头）：放在最后一个细节集之后，没有细节集时放在第一个类型节（连同紧挨它的注释）之前，
    // 都没有时放在表尾。名字不合规则、已存在或已有 64 套时拒绝。
    [[nodiscard]] Status AddDetailSet(std::string_view name);
    // 改细节集的一个键，规则同 Set；细节集不存在时先按 AddDetailSet 新建。
    [[nodiscard]] Status SetDetail(std::string_view name, std::string_view key, std::string_view value);
    [[nodiscard]] Status UnsetDetail(std::string_view name, std::string_view key);
    // 删去细节集的每一节（范围同 RemoveSection）。还有类型的 detailSets 写着它时拒绝并列出这些类型。
    [[nodiscard]] Status RemoveDetailSet(std::string_view name);

private:
    struct Line {
        std::string text; // 不含行尾换行
        std::string end;  // "\r\n"、"\n" 或空（最后一行没有换行）
    };
    struct ScannedLine {
        Render::SurfaceMaterialLine read;
        int section = -1; // 所在的已接受类型序号；节外、坏节名或超出 256 种之后的节为 -1
        int detail = -1;  // 所在的已接受细节集序号；同上
    };
    struct Scan {
        std::vector<std::string> order;   // 已接受类型，按第一次出现
        std::vector<std::string> details; // 已接受细节集，按第一次出现
        std::vector<ScannedLine> lines;
        [[nodiscard]] int Find(std::string_view rawcode) const;
        [[nodiscard]] int FindDetail(std::string_view name) const;
    };
    struct Owner {
        bool detail = false;
        int index = -1;
        [[nodiscard]] bool Owns(const ScannedLine& line) const noexcept { return (detail ? line.detail : line.section) == index; }
    };
    [[nodiscard]] Scan Read() const;
    void Insert(std::size_t at, std::string text);
    void Erase(const std::vector<bool>& remove);
    void SetKey(const Scan& scan, Owner owner, std::string_view key, const std::string& text);
    void UnsetKey(const Scan& scan, Owner owner, std::string_view key);
    void RemoveOwner(const Scan& scan, Owner owner);
    [[nodiscard]] std::size_t DetailInsertPoint(const Scan& scan) const;

    std::string bom_;
    std::string eol_ = "\r\n";
    std::vector<Line> lines_;
};

// 一节在 WarVK 与编辑器里是否生效：着色为 water，或至少有一张图片（mask 不算），或 detailSets 用上了至少一套
// 有图的细节集（表面类型没有图片时整节被忽略，数值白写）。
[[nodiscard]] bool SurfaceMaterialSectionApplies(const SurfaceMaterialSection& section,
    const std::vector<SurfaceMaterialDetailSet>& sets);
// 修改让原本生效的类型不再生效（删去最后一张图、改回表面着色而没有图、或改了细节集使 detailSets 不再用上任何一套）
// 时给出提醒；整节删除不算。rawcode 为空时检查所有类型。材质面板在提交前据此确认，Agent 命令在回执里给出同一条。
[[nodiscard]] std::optional<Diagnostic> SurfaceMaterialStopsApplying(const SurfaceMaterialTableDocument& before,
    const SurfaceMaterialTableDocument& after, std::string_view rawcode);
}
