#include "War3MapCore/Game/ObjectTips.h"

#include "War3MapCore/Game/WorldEditStringLoader.h"

#include <cctype>
#include <span>

namespace War3Map::Game {
namespace {

std::string_view Trim(std::string_view text) {
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    return text;
}

bool SameKey(std::string_view left, std::string_view right) {
    if (left.size() != right.size()) return false;
    for (std::size_t i = 0; i < left.size(); ++i)
        if (std::tolower(static_cast<unsigned char>(left[i])) != std::tolower(static_cast<unsigned char>(right[i]))) return false;
    return true;
}

} // namespace

void ObjectTips::AddText(std::string_view text) {
    std::string current;
    while (!text.empty()) {
        const auto end = text.find('\n');
        const auto line = Trim(text.substr(0, end));
        text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
        if (line.starts_with('[')) {
            const auto close = line.find(']');
            current = close == std::string_view::npos ? std::string{} : std::string(Trim(line.substr(1, close - 1)));
            continue;
        }
        if (current.empty()) continue;
        const auto equals = line.find('=');
        if (equals == std::string_view::npos || !SameKey(Trim(line.substr(0, equals)), "YDWEtip")) continue;
        auto value = Trim(line.substr(equals + 1));
        if (value.size() >= 2 && value.front() == '"' && value.back() == '"') value = Trim(value.substr(1, value.size() - 2));
        if (!value.empty()) tips_.try_emplace(current, value);
    }
}

const std::string* ObjectTips::Find(std::string_view rawcode) const {
    const auto found = tips_.find(rawcode);
    return found == tips_.end() ? nullptr : &found->second;
}

ObjectTips LoadObjectTips(const std::filesystem::path& toolRoot, std::string_view language) {
    constexpr std::size_t kMaximumBytes = 4 * 1024 * 1024;
    ObjectTips tips;
    for (const auto& root : YdweOverlayRoots(toolRoot, language)) {
        // 新布局的说明放在覆盖层旁边（share/<语言>/ydwe），旧布局放在覆盖层里（units/ui）。
        const auto beside = root.parent_path();
        for (const auto& [base, file] : {std::pair{beside, "ydwe\\ydwetip.txt"}, std::pair{root, "ui\\ydwetip.txt"}})
            if (const auto bytes = ReadOverlayFile(std::span(&base, 1), file, kMaximumBytes)) tips.AddText(DecodeGameText(*bytes));
    }
    return tips;
}

} // namespace War3Map::Game
