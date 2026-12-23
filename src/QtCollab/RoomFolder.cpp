#include "RoomFolder.h"

#include "../QtCommon/MapLibrary.h"
#include "War3MapCore/Hash.h"

#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>

#include <array>

namespace War3Map::QtCollab {
namespace {
constexpr qint64 kMaximumChatBytes = 256 * 1024 * 1024, kTidyChatBytes = 16 * 1024 * 1024;

QString Text(const std::string& text) { return QString::fromUtf8(text.data(), static_cast<qsizetype>(text.size())); }
QJsonObject ReadJson(const QString& file) {
    QFile input(file);
    return input.open(QIODevice::ReadOnly) && input.size() < 1024 * 1024 ? QJsonDocument::fromJson(input.readAll()).object() : QJsonObject{};
}
// 来自别人电脑的文件名：只留下能当文件夹名的字。
QString SafeName(QString name) {
    name = QFileInfo(name).completeBaseName();
    name.replace(QRegularExpression(QStringLiteral(R"([\x00-\x1f<>:"/\\|?*])")), QStringLiteral("_"));
    name = name.trimmed().left(80);
    while (name.endsWith(QLatin1Char('.')) || name.endsWith(QLatin1Char(' '))) name.chop(1);
    static const QRegularExpression reserved(QStringLiteral("^(con|prn|aux|nul|com\\d|lpt\\d|backups)$"), QRegularExpression::CaseInsensitiveOption);
    return name.isEmpty() || reserved.match(name).hasMatch() ? QStringLiteral("Map") : name;
}
QString Sha(const QString& file) {
    const auto hash = Sha256File(std::filesystem::path(file.toStdWString()));
    return hash.Succeeded() ? Text(*hash.value) : QString();
}
} // namespace

namespace { QString chosenRoot; }
void RoomFolder::UseLibraryRoot(const QString& folder) { chosenRoot = folder; }
QString RoomFolder::LibraryRoot() {
    const auto root = chosenRoot.isEmpty() ? QtCommon::MapLibraryRoot() : chosenRoot;
    (void)QDir().mkpath(root);
    return root;
}

RoomFolder RoomFolder::OfMap(const QString& mapFile, bool create) {
    const QFileInfo info(mapFile);
    const QDir root(LibraryRoot());
    const auto parent = info.absoluteDir();
    if (QDir::cleanPath(parent.absolutePath() + QStringLiteral("/..")).compare(QDir::cleanPath(root.absolutePath()), Qt::CaseInsensitive) == 0)
        return RoomFolder(parent.absolutePath());
    // 不在 Map 里的地图不搬动，只在 Map 里给它留一个放联机记录的文件夹，用原路径认回来。
    const auto name = SafeName(info.fileName());
    for (int index = 1; index < 1000; ++index) {
        const RoomFolder folder(root.filePath(index == 1 ? name : QStringLiteral("%1 (%2)").arg(name).arg(index)));
        const auto source = ReadJson(folder.Team(QStringLiteral("room.json"))).value(QLatin1String("source")).toString();
        if (source.compare(info.absoluteFilePath(), Qt::CaseInsensitive) == 0) return folder;
        if (QFileInfo::exists(folder.folder_)) continue;
        if (!create || !QDir().mkpath(folder.Team())) break;
        QSaveFile record(folder.Team(QStringLiteral("room.json")));
        if (record.open(QIODevice::WriteOnly)) {
            record.write(QJsonDocument(QJsonObject{{QStringLiteral("source"), info.absoluteFilePath()}}).toJson());
            (void)record.commit();
        }
        return folder;
    }
    return {};
}

RoomFolder RoomFolder::ForRoom(const std::string& roomKey, const QString& mapName) {
    const QDir root(LibraryRoot());
    for (const auto& entry : root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
        const RoomFolder folder(entry.absoluteFilePath());
        if (!roomKey.empty() && folder.RoomKey() == roomKey && ReadJson(folder.Team(QStringLiteral("room.json"))).value(QLatin1String("source")).toString().isEmpty())
            return folder;
    }
    const auto name = SafeName(mapName);
    for (int index = 1; index < 1000; ++index) {
        const RoomFolder folder(root.filePath(index == 1 ? name : QStringLiteral("%1 (%2)").arg(name).arg(index)));
        if (QFileInfo::exists(folder.folder_)) continue;
        if (QDir().mkpath(folder.Team())) return folder;
        break;
    }
    return {};
}

QString RoomFolder::Team(const QString& name) const {
    const QDir team(QDir(folder_).filePath(QStringLiteral("team")));
    return name.isEmpty() ? team.path() : team.filePath(name);
}

QString RoomFolder::MapFile() const {
    const auto name = ReadJson(Team(QStringLiteral("room.json"))).value(QLatin1String("file")).toString();
    if (name.isEmpty() || name.contains(QLatin1Char('/')) || name.contains(QLatin1Char('\\'))) return {};
    const auto file = QDir(folder_).filePath(name);
    return QFileInfo::exists(file) ? file : QString();
}
std::string RoomFolder::RoomKey() const { return ReadJson(Team(QStringLiteral("room.json"))).value(QLatin1String("room")).toString().toStdString(); }
QString RoomFolder::PlacedSha(const QString& file) const {
    return ReadJson(Team(QStringLiteral("room.json"))).value(QLatin1String("placed")).toObject().value(QFileInfo(file).fileName()).toString();
}

std::string RoomFolder::EnsureRoomKey() {
    if (auto key = RoomKey(); !key.empty()) return key;
    std::array<std::uint8_t, 16> bytes{};
    Collab::FillRandom(bytes.data(), bytes.size());
    const auto key = QByteArray(reinterpret_cast<const char*>(bytes.data()), static_cast<qsizetype>(bytes.size())).toHex().toStdString();
    Remember(key, {}, {});
    return key;
}

void RoomFolder::Remember(const std::string& roomKey, const QString& mapFile, const std::string& sha256) const {
    const auto file = Team(QStringLiteral("room.json"));
    auto json = ReadJson(file);
    json.insert(QStringLiteral("room"), Text(roomKey));
    if (!mapFile.isEmpty()) {
        json.insert(QStringLiteral("file"), QFileInfo(mapFile).fileName());
        QJsonObject placed;
        const auto known = json.value(QLatin1String("placed")).toObject();
        for (auto it = known.begin(); it != known.end(); ++it) if (QFileInfo::exists(QDir(folder_).filePath(it.key()))) placed.insert(it.key(), it.value());
        placed.insert(QFileInfo(mapFile).fileName(), Text(sha256));
        json.insert(QStringLiteral("placed"), placed);
    }
    (void)QDir().mkpath(Team());
    QSaveFile output(file);
    if (output.open(QIODevice::WriteOnly)) { output.write(QJsonDocument(json).toJson()); (void)output.commit(); }
}

namespace {
void WriteChat(const QString& file, std::vector<Collab::ChatEntry> entries) {
    QSaveFile output(file);
    Collab::ItemWriter out;
    out.Text(Collab::PackMessage(Collab::ChatMessage{std::move(entries)}));
    const auto bytes = out.Take();
    if (output.open(QIODevice::WriteOnly)) { output.write(bytes.data(), static_cast<qint64>(bytes.size())); (void)output.commit(); }
}
} // namespace

std::vector<Collab::ChatEntry> RoomFolder::LoadChat() const {
    std::vector<Collab::ChatEntry> entries;
    QFile input(Team(QStringLiteral("chat.bin")));
    if (!input.open(QIODevice::ReadOnly) || input.size() > kMaximumChatBytes) return entries;
    const auto bytes = input.readAll();
    Collab::ItemReader in({bytes.constData(), static_cast<std::size_t>(bytes.size())});
    while (in.Ok() && !in.Finished()) { // 写到一半断电时最后一段读不出来，前面的照常可用
        const auto message = Collab::UnpackMessage<Collab::ChatMessage>(in.Text());
        if (!message) break;
        entries.insert(entries.end(), message->entries.begin(), message->entries.end());
    }
    DropOldPictures(entries);
    if (bytes.size() > kTidyChatBytes) { input.close(); WriteChat(input.fileName(), entries); } // 旧图片已经不留，趁这时把文件写小
    return entries;
}

void RoomFolder::DropChat(std::size_t count) const {
    if (!Valid() || !count) return;
    auto entries = LoadChat();
    entries.resize(entries.size() - (std::min)(entries.size(), count));
    WriteChat(Team(QStringLiteral("chat.bin")), std::move(entries));
}

void RoomFolder::AppendChat(const std::vector<Collab::ChatEntry>& entries) const {
    if (entries.empty() || !Valid()) return;
    QFile output(Team(QStringLiteral("chat.bin")));
    if (!output.open(QIODevice::Append)) return;
    Collab::ItemWriter out;
    out.Text(Collab::PackMessage(Collab::ChatMessage{entries}));
    const auto bytes = out.Take();
    output.write(bytes.data(), static_cast<qint64>(bytes.size()));
}

template <class T> std::optional<T> RoomFolder::Load(const char* name) const {
    QFile input(Team(QLatin1String(name)));
    if (!input.open(QIODevice::ReadOnly) || input.size() > kMaximumChatBytes) return std::nullopt;
    const auto bytes = input.readAll();
    return Collab::UnpackMessage<T>({bytes.constData(), static_cast<std::size_t>(bytes.size())});
}

template <class T> void RoomFolder::Save(const char* name, const T& message) const {
    if (!Valid()) return;
    QSaveFile output(Team(QLatin1String(name)));
    if (!output.open(QIODevice::WriteOnly)) return;
    const auto bytes = Collab::PackMessage(message);
    output.write(bytes.data(), static_cast<qint64>(bytes.size()));
    (void)output.commit();
}

std::vector<Collab::RoomTask> RoomFolder::LoadTasks() const {
    auto message = Load<Collab::TasksMessage>("tasks.bin");
    return message && message->tasks.size() <= Collab::RoomTask::kMaximumCount ? std::move(message->tasks) : std::vector<Collab::RoomTask>{};
}
void RoomFolder::SaveTasks(const std::vector<Collab::RoomTask>& tasks) const { Save("tasks.bin", Collab::TasksMessage{tasks}); }

std::vector<Collab::RoomChannel> RoomFolder::LoadChannels() const {
    auto message = Load<Collab::ChannelsMessage>("channels.bin");
    return message && message->channels.size() <= Collab::RoomChannel::kMaximumCount ? std::move(message->channels) : std::vector<Collab::RoomChannel>{};
}
void RoomFolder::SaveChannels(const std::vector<Collab::RoomChannel>& channels) const { Save("channels.bin", Collab::ChannelsMessage{channels}); }

QString RoomFolder::Place(const QString& file, bool move, const Collab::MapFile& map, const std::string& roomKey, const QString& open) const {
    const QDir folder(folder_);
    const auto suffix = QFileInfo(Text(map.name)).suffix().compare(QLatin1String("w3m"), Qt::CaseInsensitive) == 0 ? QStringLiteral("w3m") : QStringLiteral("w3x");
    const auto name = SafeName(Text(map.name));
    const auto old = MapFile();
    const auto same = [](const QString& left, const QString& right) {
        return !right.isEmpty() && QFileInfo(left).absoluteFilePath().compare(QFileInfo(right).absoluteFilePath(), Qt::CaseInsensitive) == 0;
    };
    if (same(file, old)) {
        Remember(roomKey, file, map.sha256);
        return file;
    }
    // 腾出位置：放进来以后没动过的就删掉，在本机单独改过的收进 backups。
    const auto clear = [&](const QString& there) {
        if (!QFileInfo::exists(there)) return true;
        if (same(there, open)) return false;
        if (const auto placed = PlacedSha(there); !placed.isEmpty() && Sha(there) == placed) return QFile::remove(there);
        const QDir backups(folder.filePath(QStringLiteral("backups")));
        if (!QDir().mkpath(backups.path())) return false;
        const auto kept = QStringLiteral("%1-%2").arg(QFileInfo(there).completeBaseName(), QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss-zzz")));
        return QFile::rename(there, backups.filePath(kept + QLatin1Char('.') + QFileInfo(there).suffix()));
    };
    if (!old.isEmpty()) (void)clear(old);
    for (int index = 1; index < 100; ++index) {
        const auto target = folder.filePath((index == 1 ? name : QStringLiteral("%1 (%2)").arg(name).arg(index)) + QLatin1Char('.') + suffix);
        if (!clear(target)) continue;
        if (!(move && QFile::rename(file, target)) && !QFile::copy(file, target)) return {};
        if (move) (void)QFile::remove(file);
        Remember(roomKey, target, map.sha256);
        return target;
    }
    return {};
}

LocalMapMatch FindLocalMap(const Collab::MapFile& map, const RoomFolder& folder, const QStringList& recentMaps) {
    LocalMapMatch match;
    const auto wanted = Text(map.sha256);
    QStringList candidates;
    if (const auto own = folder.MapFile(); !own.isEmpty()) candidates << own;
    QDirIterator library(RoomFolder::LibraryRoot(), {QStringLiteral("*.w3x"), QStringLiteral("*.w3m")}, QDir::Files, QDirIterator::Subdirectories);
    while (library.hasNext()) candidates << library.next();
    candidates << recentMaps;
    candidates.removeDuplicates();
    const auto name = Text(map.name);
    for (const auto& file : candidates) {
        const QFileInfo info(file);
        if (!info.isFile()) continue;
        // 大小相同才值得整份核对。
        if (static_cast<std::uint64_t>(info.size()) == map.size && Sha(file) == wanted) { match.same = file; return match; }
        const bool own = file == folder.MapFile();
        if (own || (match.similar.isEmpty() && info.fileName().compare(name, Qt::CaseInsensitive) == 0)) match.similar = own || match.similar.isEmpty() ? file : match.similar;
    }
    return match;
}

} // namespace War3Map::QtCollab
