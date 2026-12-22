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
constexpr auto kKey = "room/programs";
constexpr qsizetype kMaximumKnown = 2000;

bool IsProgram(const QString& path) {
    static const QStringList endings{"dll", "exe", "com", "scr", "bat", "cmd", "ps1", "vbs", "wsf", "msi", "ocx", "cpl", "pif", "lnk", "asi", "mix", "m3d", "flt"};
    return endings.contains(QFileInfo(path).suffix().toLower());
}
} // namespace

RoomPrograms::RoomPrograms(const QtProject::EditorProject& project, bool remember) : project_(project), remember_(remember) {
    if (!remember_) return;
    const auto saved = QSettings().value(kKey).toMap();
    for (auto it = saved.begin(); it != saved.end(); ++it) known_.insert(it.key(), it.value().toBool());
}

std::vector<RoomPrograms::File> RoomPrograms::Present() const {
    std::vector<File> files;
    for (const auto& entry : project_.AssetEntries()) {
        if (!IsProgram(entry.path)) continue;
        const auto read = QtProject::ReadOwnedMapAsset(project_, entry.path, QtProject::kOwnedAssetReadMaxBytes);
        files.push_back({entry.path, entry.size, read.Succeeded() ? QString::fromStdString(read.value->sha256)
            : QStringLiteral("%1 %2").arg(entry.size).arg(entry.path.toLower())}); // 太大读不进来的也要问
    }
    return files;
}

void RoomPrograms::MapReceived() { Receive(Present()); }

void RoomPrograms::FilesReceived(std::span<const Collab::ItemKey> assets) {
    if (std::ranges::none_of(assets, [](const auto& key) { return IsProgram(QString::fromStdString(key.id)); })) return;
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

void RoomPrograms::Remember() const {
    if (!remember_ || known_.size() > kMaximumKnown) return;
    QVariantMap saved;
    for (auto it = known_.begin(); it != known_.end(); ++it) saved.insert(it.key(), it.value());
    QSettings().setValue(kKey, saved);
}

} // namespace War3Map::QtCollab
