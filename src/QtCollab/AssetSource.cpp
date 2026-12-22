#include "AssetSource.h"

#include "War3MapCore/Collab/AssetItems.h"
#include "War3MapCore/MapArchiveSession.h"

#include <QFile>

#include <algorithm>

namespace War3Map::QtCollab {
using namespace Collab;
using QtProject::AssetEntry;
using QtProject::AssetState;
using QtProject::EditorProject;
namespace {
std::string_view View(const std::vector<std::byte>& bytes) { return {reinterpret_cast<const char*>(bytes.data()), bytes.size()}; }
std::optional<ItemKey> KeyOf(const QString& path) { return MakeAssetItemKey(path.toStdString()); }
const ItemValue& Nothing() {
    static const auto value = EncodeAssetItem({});
    return value;
}
} // namespace

struct AssetSource::Files {
    const EditorProject* project = nullptr;
    std::vector<AssetEntry> entries;
    std::map<ItemKey, const AssetEntry*> rows;

    // 这个路径现在的内容；没有文件时也是一份内容（Nothing）。太大、有几份来源或读不出来时为空。
    [[nodiscard]] ItemValue Read(const ItemKey& key) const {
        const auto row = rows.find(key);
        if (row == rows.end()) return Nothing();
        const auto& entry = *row->second;
        if (entry.ambiguous || entry.size < 0 || static_cast<std::uint64_t>(entry.size) > kMaximumAssetBytes) return nullptr;
        const auto path = entry.path.toStdString();
        const auto encode = [&](std::string_view bytes) {
            auto value = EncodeAssetItem({true, entry.runtimeLuaDraft, path, bytes});
            return ReadableAssetItem(key, value) ? value : nullptr;
        };
        if (entry.ownedPayload) return encode(View(*entry.ownedPayload));
        if (!entry.diskPath.isEmpty()) {
            QFile file(entry.diskPath);
            if (!file.open(QIODevice::ReadOnly) || file.size() > static_cast<qint64>(kMaximumAssetBytes)) return nullptr;
            const auto bytes = file.readAll();
            return encode({bytes.constData(), static_cast<std::size_t>(bytes.size())});
        }
        if (!project->archiveSession_) return nullptr;
        const auto bytes = project->archiveSession_->ReadMember(entry.originalPath.toStdString());
        return bytes.Succeeded() ? encode(View(*bytes.value)) : nullptr;
    }
};

AssetSource::Files AssetSource::Look(const AssetState& state) const {
    Files files{project_, project_->AssetEntries(state), {}};
    for (const auto& entry : files.entries) if (auto key = KeyOf(entry.path)) files.rows.emplace(std::move(*key), &entry);
    return files;
}

std::set<ItemKey> AssetSource::Touched(const AssetState& before, const AssetState& after) const {
    std::set<ItemKey> touched;
    const auto add = [&](const QString& path) { if (!path.isEmpty()) if (auto key = KeyOf(path)) touched.insert(std::move(*key)); };
    const auto missing = [&](const AssetState& from, const AssetState& in) {
        for (const auto& entry : from.imports) if (std::ranges::find(in.imports, entry) == in.imports.end()) add(entry.archivePath);
        for (const auto& edit : from.edits) if (std::ranges::find(in.edits, edit) == in.edits.end()) { add(edit.from); add(edit.to); }
    };
    missing(before, after);
    missing(after, before);
    return touched;
}

Result<std::map<ItemKey, ItemValue>> AssetSource::Reset() {
    known_.clear();
    skipped_.clear();
    if (project_) {
        last_ = project_->CaptureAssets();
        file_ = project_->archiveSession_ ? project_->archiveSession_->SourceSha256() : std::string{};
        const auto files = Look(last_);
        for (const auto& key : Touched({}, last_)) {
            if (auto value = files.Read(key)) known_.emplace(key, std::move(value));
            else skipped_.insert(key);
        }
    }
    return Result<std::map<ItemKey, ItemValue>>::Success(known_);
}

std::vector<SharedState::LocalEdit> AssetSource::Collect() {
    std::vector<SharedState::LocalEdit> edits;
    if (!project_) return edits;
    auto state = project_->CaptureAssets();
    const auto file = project_->archiveSession_ ? project_->archiveSession_->SourceSha256() : std::string{};
    const bool saved = file != file_; // 保存过：没保存的修改都进了新文件，动过的路径全部再看一遍
    if (!saved && state == last_) return edits;
    auto touched = Touched(last_, state);
    touched.insert(skipped_.begin(), skipped_.end());
    if (saved) for (const auto& [key, value] : known_) touched.insert(key);
    const auto now = Look(state);
    std::optional<Files> before;
    for (const auto& key : touched) {
        auto value = now.Read(key);
        const auto known = known_.find(key);
        ItemValue old;
        if (known != known_.end()) old = known->second;
        else if (saved || skipped_.contains(key)) old = Nothing();
        else {
            if (!before) before = Look(last_);
            old = before->Read(key);
        }
        if (!value || !old) { skipped_.insert(key); continue; } // 换掉的那份太大也不发：撤销时还不回去
        skipped_.erase(key);
        if (SameValue(value, old)) continue;
        known_[key] = value;
        edits.push_back({key, std::move(old), std::move(value)});
    }
    last_ = std::move(state);
    file_ = file;
    return edits;
}

std::vector<ItemKey> AssetSource::Apply(Items items) {
    std::vector<ItemKey> refused;
    const auto refuseAll = [&] {
        refused.clear();
        for (const auto& [key, value] : items) refused.push_back(key);
        return refused;
    };
    if (!project_) return refuseAll();
    const auto before = project_->CaptureAssets();
    auto state = before;
    std::map<ItemKey, const MapArchiveMember*> members;
    if (project_->archiveSession_) for (const auto& member : project_->archiveSession_->Members())
        if (auto key = MakeAssetItemKey(member.name)) members.emplace(std::move(*key), &member);
    const auto import = [&](const QString& path, std::string_view bytes, bool draft) {
        const auto* first = reinterpret_cast<const std::byte*>(bytes.data());
        state.imports.push_back({path, {}, static_cast<qint64>(bytes.size()), std::make_shared<const std::vector<std::byte>>(first, first + bytes.size()), draft});
    };
    const auto imported = [&](const ItemKey& key) { return std::ranges::any_of(state.imports, [&](const auto& entry) { return KeyOf(entry.archivePath) == key; }); };
    // 移动过的文件，哪一头被动到都先拆成“原处删掉、新处放一份”，两头才能各管各的。
    for (auto& edit : state.edits) {
        const auto from = KeyOf(edit.from), to = edit.to.isEmpty() ? std::nullopt : KeyOf(edit.to);
        if (!from || !to || std::ranges::none_of(items, [&](const auto& item) { return item.first == *from || item.first == *to; })) continue;
        const auto member = members.find(*from);
        if (member != members.end() && !imported(*to)) import(edit.to, View(member->second->data), false);
        edit.to.clear();
    }
    for (const auto& [key, value] : items) {
        if (!value) continue; // 房间重开以后没人再提起它：内容不动，只是不再盯着
        const auto item = DecodeAssetItem(*value);
        const auto path = item ? QString::fromUtf8(item->path.data(), static_cast<qsizetype>(item->path.size())) : QString();
        if (!item || (item->present && !EditorProject::CheckAssetPath(path).isEmpty())) { refused.push_back(key); continue; }
        std::erase_if(state.imports, [&](const auto& entry) { return KeyOf(entry.archivePath) == key; });
        std::erase_if(state.edits, [&](const auto& edit) { return KeyOf(edit.from) == key; });
        const auto member = members.find(key);
        const bool original = member != members.end();
        if (item->present) {
            if (!original || item->draft || View(member->second->data) != item->bytes) import(path, item->bytes, item->draft);
        } else if (original) state.edits.push_back({QString::fromStdString(member->second->name), {}});
    }
    if (state != before && !project_->PublishAssetState(std::move(state), EditOperation::Restore).Succeeded()) return refuseAll();
    for (const auto& [key, value] : items) {
        if (std::ranges::find(refused, key) != refused.end()) continue;
        skipped_.erase(key);
        if (value) known_[key] = value; else known_.erase(key);
    }
    last_ = project_->CaptureAssets();
    return refused;
}

} // namespace War3Map::QtCollab
