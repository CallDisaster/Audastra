#include "RoomPrograms.h"

#include "AssetOwnedPayload.h"
#include "EditorProject.h"
#include "War3MapCore/Collab/AssetItems.h"

#include <QFileInfo>
#include <QSettings>
#include <QStringList>

#include <algorithm>

namespace War3Map::QtCollab {
namespace {
constexpr auto kKey = "room/programs", kRoomsKey = "room/code";
constexpr qsizetype kMaximumKnown = 2000;

QHash<QString, bool> Saved(const char* key) {
    QHash<QString, bool> known;
    const auto saved = QSettings().value(key).toMap();
    for (auto it = saved.begin(); it != saved.end(); ++it) known.insert(it.key(), it.value().toBool());
    return known;
}
// 记得太多时先忘掉点过头的：大不了再问一次。没点头的一条都不能忘。
void Save(const char* key, QHash<QString, bool>& known) {
    for (auto it = known.begin(); it != known.end() && known.size() > kMaximumKnown;) it = it.value() ? known.erase(it) : std::next(it);
    QVariantMap saved;
    for (auto it = known.begin(); it != known.end(); ++it) saved.insert(it.key(), it.value());
    QSettings().setValue(key, saved);
}

bool IsProgram(const QString& path) {
    static const QStringList endings{"dll", "exe", "com", "scr", "bat", "cmd", "ps1", "vbs", "wsf", "msi", "ocx", "cpl", "pif", "lnk", "asi", "mix", "m3d", "flt"};
    return endings.contains(QFileInfo(path).suffix().toLower());
}
} // namespace

RoomPrograms::RoomPrograms(const QtProject::EditorProject& project, bool remember) : project_(project), remember_(remember) {
    if (!remember_) return;
    known_ = Saved(kKey);
    rooms_ = Saved(kRoomsKey);
}

std::vector<RoomPrograms::File> RoomPrograms::Present() const {
    std::vector<File> files;
    for (const auto& entry : project_.AssetEntries()) {
        if (!IsProgram(entry.path) && !disguised_.contains(entry.path.toLower())) continue;
        const auto read = QtProject::ReadOwnedMapAsset(project_, entry.path, QtProject::kOwnedAssetReadMaxBytes);
        files.push_back({entry.path, entry.size, read.Succeeded() ? QString::fromStdString(read.value->sha256)
            : QStringLiteral("%1 %2").arg(entry.size).arg(entry.path.toLower())}); // 太大读不进来的也要问
    }
    return files;
}

void RoomPrograms::MapReceived() { Receive(Present()); }

void RoomPrograms::FilesReceived(std::span<const Collab::ItemKey> assets) {
    bool any = false;
    for (const auto& entry : project_.AssetEntries()) {
        const auto key = Collab::MakeAssetItemKey(entry.path.toStdString());
        if (!key || std::ranges::find(assets, *key) == assets.end()) continue;
        if (!IsProgram(entry.path)) { // 改了名字的程序文件也认出来
            const auto read = QtProject::ReadOwnedMapAsset(project_, entry.path, QtProject::kOwnedAssetReadMaxBytes);
            const auto* bytes = read.Succeeded() ? read.value->bytes.get() : nullptr;
            if (!bytes || bytes->size() < 2 || (*bytes)[0] != std::byte{'M'} || (*bytes)[1] != std::byte{'Z'}) { disguised_.remove(entry.path.toLower()); continue; }
            disguised_.insert(entry.path.toLower());
        }
        any = true;
    }
    if (!any) return;
    auto files = Present();
    std::erase_if(files, [&](const File& file) {
        const auto key = Collab::MakeAssetItemKey(file.path.toStdString());
        return !key || std::ranges::find(assets, *key) == assets.end();
    });
    Receive(files);
}

void RoomPrograms::Receive(std::span<const File> files) {
    const auto before = known_.size();
    for (const auto& file : files) if (!known_.contains(file.sha256)) known_.insert(file.sha256, false);
    if (known_.size() != before) Remember();
}

std::vector<RoomPrograms::File> RoomPrograms::Waiting() const {
    if (std::ranges::none_of(known_, [](bool allowed) { return !allowed; })) return {};
    auto files = Present();
    std::erase_if(files, [this](const File& file) { return known_.value(file.sha256, true); });
    return files;
}

void RoomPrograms::Allow(std::span<const File> files) {
    for (const auto& file : files) known_.insert(file.sha256, true);
    if (!files.empty()) Remember();
}

void RoomPrograms::CodeReceived() {
    if (room_.isEmpty() || rooms_.contains(room_)) return;
    rooms_.insert(room_, false);
    Remember();
}

void RoomPrograms::AllowCode() {
    if (!CodeWaiting()) return;
    rooms_.insert(room_, true);
    Remember();
}

void RoomPrograms::Remember() {
    if (!remember_) return;
    Save(kKey, known_);
    Save(kRoomsKey, rooms_);
}

} // namespace War3Map::QtCollab
