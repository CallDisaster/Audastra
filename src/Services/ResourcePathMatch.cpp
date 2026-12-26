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

// 这个模块名加载的是不是它。文件夹之间写点或者斜杠都行；地图可以自己加搜索目录（package.path），
// 所以只写路径后半截的也算；文件夹里的 init.lua 可以只写文件夹。
bool LoadsModule(std::string_view stem, std::string_view name) {
    const auto tail = [name](std::string_view path) {
        if (name.empty() || name.size() > path.size()) return false;
        const auto begin = path.size() - name.size();
        return (begin == 0 || path[begin - 1] == '\\') && std::equal(name.begin(), name.end(), path.begin() + static_cast<std::ptrdiff_t>(begin),
            [](char written, char actual) { return written == actual || (written == '.' && actual == '\\'); });
    };
    constexpr std::string_view kInit = "\\init";
    return tail(stem) || (stem.ends_with(kInit) && tail(stem.substr(0, stem.size() - kInit.size())));
}

// 从这里开始写着的模块名，到引号、空白或者括号为止。
std::string_view ModuleAt(std::string_view text) {
    std::size_t length = 0;
    while (length < text.size() && static_cast<unsigned char>(text[length]) > ' ' && std::string_view("\"')").find(text[length]) == std::string_view::npos) ++length;
    auto name = text.substr(0, length);
    if (name.ends_with('\\')) name.remove_suffix(1); // 脚本里，字符串中间的引号前面有一个反斜杠
    return name;
}

std::size_t CountModules(std::string_view text, std::string_view stem) {
    constexpr std::string_view kEntry = "exec-lua:", kRequire = "require";
    std::size_t count = 0;
    for (auto at = text.find(kEntry); at != std::string_view::npos; at = text.find(kEntry, at + kEntry.size())) {
        auto rest = text.substr(at + kEntry.size());
        rest.remove_prefix(std::min(rest.find_first_not_of(" \t\\\""), rest.size()));
        if (LoadsModule(stem, ModuleAt(rest))) ++count;
    }
    for (auto at = text.find_first_of("\"'"); at != std::string_view::npos; at = text.find_first_of("\"'", at + 1)) {
        const auto name = ModuleAt(text.substr(at + 1));
        if (!LoadsModule(stem, name)) continue;
        auto before = text.substr(0, at);
        const auto skip = [&before](std::string_view characters) {
            while (!before.empty() && characters.find(before.back()) != std::string_view::npos) before.remove_suffix(1);
        };
        skip(" \t\\");
        if (before.ends_with(kEntry)) continue; // 上面数过了
        skip(" \t(,"); // require("a")、require "a"、pcall(require, "a")
        const bool required = before.ends_with(kRequire)
            && (before.size() == kRequire.size() || !WordCharacter(before[before.size() - kRequire.size() - 1]));
        // 没有写明是加载的，带着文件夹才认：模块名常常列在表里，再挨个 require。
        if (required || name.find_first_of(".\\") != std::string_view::npos) ++count;
    }
    return count;
}

} // namespace

ResourcePathMatcher::ResourcePathMatcher(std::string_view path) {
    stem_ = Normalize(path);
    module_ = ExtensionOf(stem_) == ".lua";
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
    if (stem_.empty()) return 0;
    std::size_t count = 0;
    for (auto position = normalized.find(stem_); position != std::string_view::npos; position = normalized.find(stem_, position + 1)) {
        const char before = position == 0 ? '\0' : normalized[position - 1];
        const bool folder = fileNameOnly_ && before == '\\'; // 只看文件名时，前面的文件夹随便是哪个
        if (PathCharacter(before) && !folder) continue;
        const auto rest = normalized.substr(position + stem_.size());
        const bool whole = std::any_of(extensions_.begin(), extensions_.end(), [&](const std::string& extension) {
            return rest.starts_with(extension) && (rest.size() == extension.size() || !WordCharacter(rest[extension.size()]));
        });
        const bool bare = extensions_.size() > 1 && (folder || stem_.find('\\') != std::string::npos)
            && (rest.empty() || !PathCharacter(rest.front()));
        if (whole || bare) ++count;
    }
    return module_ ? count + CountModules(normalized, stem_) : count;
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

std::vector<ResourceVariation> FindResourceVariations(std::string_view path) {
    std::vector<ResourceVariation> variations;
    const auto name = FileNameOf(path);
    const auto extension = ExtensionOf(path);
    if (!IsModel(ResourcePathMatcher::Normalize(extension))) return variations;
    const auto stem = path.substr(0, path.size() - extension.size());
    std::uint32_t number = 0, digit = 1;
    for (std::size_t length = 1; length <= 3 && length < name.size() - extension.size(); ++length, digit *= 10) {
        const char c = stem[stem.size() - length];
        if (c < '0' || c > '9') break;
        number += static_cast<std::uint32_t>(c - '0') * digit;
        if (c == '0' && length > 1) continue; // 编号不补零
        std::string model(stem.substr(0, stem.size() - length));
        model += extension;
        ResourcePathMatcher matcher(model);
        variations.push_back({std::move(model), std::move(matcher), number});
    }
    return variations;
}

} // namespace War3Map::Services
