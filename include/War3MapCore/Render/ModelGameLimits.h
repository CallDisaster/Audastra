#pragma once

#include "War3MapCore/Render/MdxModel.h"
#include "War3MapCore/Types.h"

#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace War3Map::Render {

// 单个几何体顶点多于 16384 或三角形索引多于 49152：这是 Game.dll 自己建动态环形缓冲时的分配上限（0x4000 / 0xC000），
// 不是 WarVK 定的。超出时游戏仍按完整大小 Lock 更小的缓冲，结果是这块不画或写过缓冲末尾。已发布的 WarVK 里实测整块
// 不画，视野内有它时同帧阴影还可能整帧放弃；不装 WarVK 的原版尚未实测，提示里用“可能”。恰好等于上限的能画。
// 编辑器预览照常画，作者看不出来。判定只此一处：场景载入、单模型预览、导入、保存、MCP 与命令行共用。
// 正式版与预览版都提醒；提到 WarVK 的那句只在 PluginEntriesShown("warvk") 为真时出现。
inline constexpr std::size_t kGameGeosetMaxVertices = 16384;
inline constexpr std::size_t kGameGeosetMaxIndices = 49152;
// 建议拆到的安全线（留余量），只写进提示，不参与判定。
inline constexpr std::size_t kGameGeosetSafeVertices = 16000;
inline constexpr std::size_t kGameGeosetSafeIndices = 48000;
inline constexpr std::string_view kGeosetOverGameLimitCode = "MODEL_GEOSET_OVER_GAME_LIMIT";

struct GeosetGameLimitFinding {
    std::size_t geoset = 0;   // GEOS 中的序号，从 0 起
    std::size_t vertices = 0;
    std::size_t indices = 0;  // 只数三角形组的 16 位索引
};

[[nodiscard]] bool GeosetOverGameLimit(std::size_t vertices, std::size_t indices) noexcept;
[[nodiscard]] std::vector<GeosetGameLimitFinding> FindGeosetsOverGameLimit(const MdxModel& model);
// 有超限几何体时给一条警告：列出几何体、数值、游戏上限与建议值；origin 为模型路径，供按模型定位与去重。
[[nodiscard]] std::optional<Diagnostic> GeosetGameLimitWarning(const MdxModel& model, std::string_view modelPath);
// 从 MDX 字节判定（导入、保存、MCP 用）。解析失败不在这里报告（各路径已有自己的解析诊断），返回空。
[[nodiscard]] std::optional<Diagnostic> GeosetGameLimitWarning(std::span<const std::byte> mdx, std::string_view modelPath);
// 从磁盘文件判定（资源页导入/替换用）；读不到或超过 maxBytes 时返回空，导入本身另有读取与校验。
inline constexpr std::size_t kGeosetGameLimitFileBytes = 64ull * 1024 * 1024;
[[nodiscard]] std::optional<Diagnostic> GeosetGameLimitWarningForFile(const std::filesystem::path& file,
    std::string_view modelPath, std::size_t maxBytes = kGeosetGameLimitFileBytes);
// 上面的编辑器提醒，再加上插件登记的资源检查提醒（contributes.assetChecks 的 model.geosetOverGameLimit，
// 例如 WarVK 说明它怎么处理这些几何体）。没超限时为空；有提醒时第一条总是编辑器自己的。
[[nodiscard]] std::vector<Diagnostic> GeosetGameLimitWarnings(const MdxModel& model, std::string_view modelPath);
[[nodiscard]] std::vector<Diagnostic> GeosetGameLimitWarnings(std::span<const std::byte> mdx, std::string_view modelPath);
[[nodiscard]] std::vector<Diagnostic> GeosetGameLimitWarningsForFile(const std::filesystem::path& file,
    std::string_view modelPath, std::size_t maxBytes = kGeosetGameLimitFileBytes);
// 按扩展名判断是否二进制 MDX（大小写不敏感）。
[[nodiscard]] bool IsMdxPath(std::string_view path) noexcept;

} // namespace War3Map::Render
