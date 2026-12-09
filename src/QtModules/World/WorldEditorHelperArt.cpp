#include "WorldEditorHelperArt.h"

#include "War3MapCore/Image/TextureImage.h"
#include "War3MapCore/Render/MdxModel.h"
#include "War3MapCore/Resources/ImportTable.h"
#include "War3MapCore/Text/TextUtil.h"

#include <charconv>
#include <cmath>
#include <optional>
#include <string>

namespace War3Map::Modules {
namespace {

constexpr std::size_t kMaxTableBytes = 2 * 1024 * 1024;
constexpr std::size_t kMaxModelBytes = 4 * 1024 * 1024;
constexpr std::size_t kMaxTextureBytes = 4 * 1024 * 1024;
constexpr std::size_t kMaxTexturePixels = 1024 * 1024;

// 替身用的颜色、尺寸：原版两个辅助模型（128 单位立方体）的几何体颜色与 ClickHelperColor 的透明度。
// 只在游戏数据读不到时使用。
constexpr float kHelperEdge = 128;
constexpr std::array<float, 3> kClickHelperRgb{0.9647f, 0.0f, 1.0f};
constexpr float kClickHelperScale = 0.4f, kClickHelperAlpha = 96.0f / 255.0f;
constexpr std::array<float, 3> kInvalidModelRgb{0.0f, 1.0f, 0.0471f};

std::string Lower(std::string_view text) { return Text::LowerAscii(text); }

std::optional<std::string> ProfileValue(const Text::ProfileSections& sections, std::string_view section, std::string_view key) {
    const auto found = sections.find(Lower(section));
    if (found == sections.end()) return std::nullopt;
    const auto entry = found->second.find(Lower(key));
    if (entry == found->second.end()) return std::nullopt;
    auto value = std::string(Text::TrimCWhitespace(entry->second));
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') value = value.substr(1, value.size() - 2);
    return value.empty() ? std::nullopt : std::optional(std::move(value));
}

Result<std::vector<std::byte>> ReadBytes(const Services::PlacementPresentationResourceReader& read, std::string_view path,
    std::size_t maximum) {
    auto canonical = Resources::CanonicalImportPath(path);
    if (!canonical.Succeeded()) return {std::nullopt, std::move(canonical.diagnostics)};
    auto resource = read(*canonical.value, maximum);
    if (!resource.Succeeded()) return {std::nullopt, std::move(resource.diagnostics)};
    return Result<std::vector<std::byte>>::Success(std::move(resource.value->bytes));
}

// 原版写 .mdl，资源里是 .mdx；没有扩展名的补 .mdx。
std::string ModelPath(std::string path) {
    const auto lower = Lower(path);
    if (lower.ends_with(".mdl")) path.replace(path.size() - 4, 4, ".mdx");
    else if (!lower.ends_with(".mdx")) path += ".mdx";
    return path;
}

std::optional<float> ParseFloat(std::string_view text) {
    float value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size() || !std::isfinite(value)) return std::nullopt;
    return value;
}

// ARGB，每项 0..255。
std::optional<std::array<float, 4>> ParseArgb(std::string_view text) {
    const auto parts = Text::SplitPlain(text, ',');
    if (parts.size() != 4) return std::nullopt;
    std::array<int, 4> argb{};
    for (std::size_t i = 0; i < 4; ++i) {
        const auto part = Text::TrimCWhitespace(parts[i]);
        const auto [end, error] = std::from_chars(part.data(), part.data() + part.size(), argb[i]);
        if (error != std::errc{} || end != part.data() + part.size() || argb[i] < 0 || argb[i] > 255) return std::nullopt;
    }
    return std::array<float, 4>{argb[1] / 255.0f, argb[2] / 255.0f, argb[3] / 255.0f, argb[0] / 255.0f};
}

Result<std::shared_ptr<const Render::OwnedStaticModelAsset>> BakeFromGame(const Services::PlacementPresentationResourceReader& read,
    const std::string& modelPath, float scale, std::array<float, 4> tint) {
    auto bytes = ReadBytes(read, modelPath, kMaxModelBytes);
    if (!bytes.Succeeded()) return {std::nullopt, std::move(bytes.diagnostics)};
    auto parsed = Render::ParseMdx(*bytes.value);
    if (!parsed.Succeeded()) return {std::nullopt, std::move(parsed.diagnostics)};
    Render::EditorHelperModelInput input;
    input.model = &*parsed.value;
    input.scale = scale;
    input.tint = tint;
    for (const auto& texture : parsed.value->textures) {
        if (texture.replaceableId != 0 || texture.path.empty()) { input.textures.emplace_back(); continue; }
        auto data = ReadBytes(read, texture.path, kMaxTextureBytes);
        if (!data.Succeeded()) return {std::nullopt, std::move(data.diagnostics)};
        auto decoded = Image::DecodeTexture(texture.path, *data.value, kMaxTexturePixels);
        if (!decoded.Succeeded()) return {std::nullopt, std::move(decoded.diagnostics)};
        input.textures.emplace_back(std::move(*decoded.value));
    }
    return Render::CreateEditorHelperModelAsset(input);
}

std::string Reasons(const std::vector<Diagnostic>& diagnostics) {
    std::string text;
    for (const auto& diagnostic : diagnostics) {
        if (diagnostic.severity != DiagnosticSeverity::Error && diagnostic.severity != DiagnosticSeverity::Warning) continue;
        if (!text.empty()) text += "；";
        text += diagnostic.message;
    }
    return text.empty() ? std::string("原因未知") : text;
}

} // namespace

Result<std::shared_ptr<const WorldEditorHelperArt>> LoadWorldEditorHelperArt(const Services::PlacementPresentationResourceReader& read) try {
    auto art = std::make_shared<WorldEditorHelperArt>();
    const auto fallback = [&art](const char* name, const std::string& reason) {
        art->diagnostics.push_back({DiagnosticSeverity::Warning, "World.Helper", "WORLD_HELPER_ART_FALLBACK",
            std::string("WE 编辑器辅助模型（") + name + "）不可用，改用同样大小的程序画棋盘立方体：" + reason, std::nullopt});
    };
    Text::ProfileSections sections;
    std::string tableIssue;
    if (!read) {
        tableIssue = "没有游戏资源来源";
    } else if (auto table = ReadBytes(read, "UI\\WorldEditData.txt", kMaxTableBytes); table.Succeeded()) {
        std::string_view text(reinterpret_cast<const char*>(table.value->data()), table.value->size());
        if (text.starts_with("\xEF\xBB\xBF")) text.remove_prefix(3);
        sections = Text::ParseProfile(text);
    } else {
        tableIssue = "UI\\WorldEditData.txt 读不到：" + Reasons(table.diagnostics);
    }

    // 点击辅助：模型、缩放、染色三项都要有。
    {
        std::string issue = tableIssue;
        const auto model = ProfileValue(sections, "WorldEditArt", "ClickHelper");
        const auto scaleText = ProfileValue(sections, "WorldEditMisc", "ClickHelperScale");
        const auto colorText = ProfileValue(sections, "WorldEditColors", "ClickHelperColor");
        const auto scale = scaleText ? ParseFloat(*scaleText) : std::nullopt;
        const auto color = colorText ? ParseArgb(*colorText) : std::nullopt;
        if (issue.empty() && (!model || !scale || *scale <= 0 || !color))
            issue = "WorldEditData 缺少或写错 ClickHelper、ClickHelperScale、ClickHelperColor";
        if (issue.empty()) {
            auto baked = BakeFromGame(read, ModelPath(*model), *scale, *color);
            if (baked.Succeeded()) { art->clickHelper = std::move(*baked.value); art->clickHelperFromGame = true; }
            else issue = ModelPath(*model) + "：" + Reasons(baked.diagnostics);
        }
        if (!art->clickHelper) {
            fallback("点击辅助", issue);
            auto cube = Render::CreateCheckerCubeAsset(kHelperEdge * kClickHelperScale, kClickHelperRgb, kClickHelperAlpha);
            if (!cube.Succeeded()) return {std::nullopt, std::move(cube.diagnostics)};
            art->clickHelper = std::move(*cube.value);
        }
    }
    // 坏模型占位：原尺寸、不透明。
    {
        std::string issue = tableIssue;
        const auto model = ProfileValue(sections, "WorldEditArt", "InvalidModel");
        if (issue.empty() && !model) issue = "WorldEditData 缺少 InvalidModel";
        if (issue.empty()) {
            auto baked = BakeFromGame(read, ModelPath(*model), 1.0f, {1, 1, 1, 1});
            if (baked.Succeeded()) { art->invalidModel = std::move(*baked.value); art->invalidModelFromGame = true; }
            else issue = ModelPath(*model) + "：" + Reasons(baked.diagnostics);
        }
        if (!art->invalidModel) {
            fallback("坏模型占位", issue);
            auto cube = Render::CreateCheckerCubeAsset(kHelperEdge, kInvalidModelRgb, 1.0f);
            if (!cube.Succeeded()) return {std::nullopt, std::move(cube.diagnostics)};
            art->invalidModel = std::move(*cube.value);
        }
    }
    return Result<std::shared_ptr<const WorldEditorHelperArt>>::Success(std::move(art));
} catch (const std::exception&) {
    return Result<std::shared_ptr<const WorldEditorHelperArt>>::Failure("World.Helper", "WORLD_HELPER_ART_FAILED",
        "WE 编辑器辅助模型准备失败。");
}

} // namespace War3Map::Modules
