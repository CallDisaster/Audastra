#include "War3MapCore/Collab/AssetItems.h"

#include "LineMerge.h"
#include "War3MapCore/Collab/ItemBytes.h"
#include "War3MapCore/GameUi/UiDescriptionMerge.h"
#include "War3MapCore/Resources/ImportTable.h"
#include "War3MapCore/Services/ImportPayloadPolicy.h"

#include <algorithm>

namespace War3Map::Collab {
namespace {
constexpr std::size_t kMaximumPath = 260;
bool SourceText(std::string_view path, std::string_view bytes) {
    const auto dot = path.rfind('.');
    if (dot == std::string_view::npos || bytes.size() > 4u * 1024u * 1024u || bytes.find('\0') != std::string_view::npos) return false;
    std::string extension(path.substr(dot + 1));
    std::ranges::transform(extension, extension.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
    return extension == "lua" || extension == "j" || extension == "txt" || extension == "fdf" || extension == "toc";
}
// 界面描述按框架、数值、状态和事件的编号合并：两个人同时改一个界面，各自动过的部件都留下。
std::optional<MergedItem> MergeInterface(const ItemKey& key, std::string_view path, std::string_view base, std::string_view theirs, std::string_view mine) {
    const auto start = GameUi::ParseUiDescription(base), first = GameUi::ParseUiDescription(theirs), second = GameUi::ParseUiDescription(mine);
    if (!start.Succeeded() || !first.Succeeded() || !second.Succeeded()) return std::nullopt;
    const auto merged = GameUi::MergeUiDescriptions(*start.value, *first.value, *second.value);
    if (!merged) return std::nullopt;
    MergedItem result;
    result.value = EncodeAssetItem({true, false, path, GameUi::SerializeUiDescription(merged->description)});
    for (const auto& clash : merged->clashes) result.conflicts.push_back({key, 0, clash.field.empty() ? clash.id : clash.id + "." + clash.field, {}, {}});
    for (const auto& [from, to] : merged->renamed) result.renamed.push_back({key, from, to});
    return result;
}
} // namespace

std::optional<ItemKey> MakeAssetItemKey(std::string_view path) {
    if (path.size() > kMaximumPath) return std::nullopt;
    auto canonical = Resources::CanonicalImportPath(path);
    if (!canonical.Succeeded() || Resources::IsEditorManagedMemberPath(*canonical.value)) return std::nullopt;
    return ItemKey{ItemKind::Asset, std::move(*canonical.value)};
}

ItemValue EncodeAssetItem(const AssetItem& item) {
    ItemWriter out;
    out.Flag(item.present);
    out.Flag(item.draft);
    out.Text(item.path);
    out.Raw(item.bytes);
    return MakeItemValue(out.Take());
}

std::optional<AssetItem> DecodeAssetItem(std::string_view bytes) {
    ItemReader in(bytes);
    AssetItem item;
    item.present = in.Flag();
    item.draft = in.Flag();
    item.path = in.Text(kMaximumPath);
    if (!in.Ok()) return std::nullopt;
    item.bytes = in.Rest();
    if (item.bytes.size() > kMaximumAssetBytes || (item.draft && item.bytes.size() > Services::ImportPayloadPolicy::luaDraftBytes)) return std::nullopt;
    if (!item.present && (item.draft || !item.path.empty() || !item.bytes.empty())) return std::nullopt;
    return item;
}

bool ReadableAssetItem(const ItemKey& key, const ItemValue& value) {
    if (!value || MakeAssetItemKey(key.id) != key) return false;
    const auto item = DecodeAssetItem(*value);
    return item && (!item->present || MakeAssetItemKey(item->path) == key);
}

bool PlainlyNamed(const ItemKey& key) noexcept {
    return key.kind != ItemKind::Asset || std::ranges::all_of(key.id, [](char c) { return static_cast<unsigned char>(c) < 0x80; });
}

MergedItem MergeAssetSide(const ItemKey& key, const std::string& base, const std::string& theirs, const std::string& mine) {
    MergedItem result{MakeItemValue(theirs), {}, {}};
    const auto from = DecodeAssetItem(base), other = DecodeAssetItem(theirs), own = DecodeAssetItem(mine);
    if (from && other && own && from->present && other->present && own->present && GameUi::IsUiDescriptionMember(own->path))
        if (auto merged = MergeInterface(key, other->path == from->path ? own->path : other->path, from->bytes, other->bytes, own->bytes)) return std::move(*merged);
    if (from && other && own && from->present && other->present && own->present && SourceText(from->path, from->bytes)
        && SourceText(other->path, other->bytes) && SourceText(own->path, own->bytes)) {
        if (const auto merged = Detail::MergeLines(from->bytes, other->bytes, own->bytes)) {
            result.value = EncodeAssetItem({true, other->draft || own->draft, other->path == from->path ? own->path : other->path, merged->text});
            const auto shown = [](const std::string& text) { return text.size() <= 400 ? text : std::string{}; };
            if (merged->conflict) result.conflicts.push_back({key, 0, "lines", shown(merged->mineLost), shown(merged->theirsKept)});
            return result;
        }
    }
    result.conflicts.push_back({key, 0, "content", {}, {}});
    return result;
}

} // namespace War3Map::Collab
