#include "War3MapCore/Services/ResourcePathMatch.h"

#include "War3MapCore/Text/TextUtil.h"

#include <algorithm>

namespace War3Map::Services {
namespace {

bool WordCharacter(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'; }
bool PathCharacter(char c) { return WordCharacter(c) || c == '-' || c == '.' || c == '\\'; }
bool IsModel(std::string_view extension) { return extension == ".mdx" || extension == ".mdl"; }
bool IsTexture(std::string_view extension) { return extension == ".blp" || extension == ".tga" || extension == ".dds"; }

// 别处会把它写成哪些扩展名。模型常写 .mdl，游戏读的是 .mdx；贴图不管写哪种，游戏都先找 .tga 再找 .blp；
// 新格式的图里，写着 .blp、.tga、.tif 的读的是同名的 .dds。
std::vector<std::string> WrittenAs(std::string_view extension) {
    if (IsModel(extension)) return {".mdx", ".mdl"};
    if (extension == ".dds") return {".dds", ".blp", ".tga", ".tif"};
    if (IsTexture(extension)) return {".blp", ".tga"};
    return {std::string(extension)};
}

std::string_view FileNameOf(std::string_view path) {
    const auto slash = path.rfind('\\');
    return slash == std::string_view::npos ? path : path.substr(slash + 1);
}

// 带点的扩展名；点在文件夹名里的不算。
std::string_view ExtensionOf(std::string_view path) {
    const auto name = FileNameOf(path);
    const auto dot = name.rfind('.');
    return dot == std::string_view::npos ? std::string_view{} : name.substr(dot);
}

} // namespace

ResourcePathMatcher::ResourcePathMatcher(std::string_view path) {
    stem_ = Normalize(path);
    extensions_ = WrittenAs(ExtensionOf(stem_));
    stem_.resize(stem_.size() - ExtensionOf(stem_).size());
}

ResourcePathMatcher ResourcePathMatcher::ForFileName(std::string_view name) {
    ResourcePathMatcher matcher(name);
    matcher.fileNameOnly_ = true;
    return matcher;
}

std::string ResourcePathMatcher::Normalize(std::string_view content) {
    std::string text;
    text.reserve(content.size());
    for (auto c : content) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        else if (c == '/') c = '\\';
        if (c == '\\' && !text.empty() && text.back() == '\\') continue;
        text.push_back(c);
    }
    return text;
}

std::size_t ResourcePathMatcher::Count(std::string_view normalized) const {
    std::size_t count = 0;
    for (const auto& extension : extensions_) {
        const auto form = stem_ + extension;
        if (form.empty()) continue;
        for (auto position = normalized.find(form); position != std::string_view::npos; position = normalized.find(form, position + 1)) {
            const auto end = position + form.size();
            if ((position == 0 || !PathCharacter(normalized[position - 1])) && (end == normalized.size() || !WordCharacter(normalized[end]))) ++count;
        }
    }
    return count;
}

bool ResourcePathMatcher::IsValue(std::string_view normalized) const {
    if (stem_.empty()) return false;
    for (std::size_t begin = 0; begin <= normalized.size();) {
        const auto comma = std::min(normalized.find(',', begin), normalized.size());
        auto value = Text::TrimHorizontal(normalized.substr(begin, comma - begin));
        begin = comma + 1;
        if (fileNameOnly_) value = FileNameOf(value);
        if (!value.starts_with(stem_)) continue;
        const auto rest = value.substr(stem_.size());
        if (std::find(extensions_.begin(), extensions_.end(), rest) != extensions_.end()) return true;
        // 没写扩展名的模型和贴图：带着文件夹才认，不然随便一个词都可能撞上根目录里的文件。
        if (rest.empty() && extensions_.size() > 1 && normalized.find('\\') != std::string_view::npos) return true;
    }
    return false;
}

std::optional<ResourceCompanion> FindResourceCompanion(std::string_view path) {
    const auto key = ResourcePathMatcher::Normalize(path);
    const auto name = FileNameOf(key);
    if ((name.starts_with("disbtn") || name.starts_with("dispas")) && IsTexture(ExtensionOf(name))) {
        std::string icon(path.substr(path.size() - name.size() + 3)); // 去掉 DIS，大小写照原样
        auto matcher = ResourcePathMatcher::ForFileName(icon);
        return ResourceCompanion{std::move(icon), std::move(matcher)};
    }
    constexpr std::string_view kPortrait = "_portrait";
    const auto extension = ExtensionOf(key);
    if (IsModel(extension) && key.size() > extension.size() + kPortrait.size()
        && key.ends_with(std::string(kPortrait) + std::string(extension))) {
        std::string model(path);
        model.erase(model.size() - extension.size() - kPortrait.size(), kPortrait.size());
        auto matcher = ResourcePathMatcher(model);
        return ResourceCompanion{std::move(model), std::move(matcher)};
    }
    return std::nullopt;
}

} // namespace War3Map::Services
