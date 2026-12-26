#include "EditorProject.h"
#include "Icons/IconProvider.h"
#include "ProjectLuaFolder.h"

#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/MapDocument.h"
#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/Services/CampaignService.h"
#include "War3MapCore/Trigger/TriggerCodec.h"

#include <optional>

// 删除资源前的路径查找：逐个来源读入、查找后即释放，不把整张地图同时放进内存。
// 查找规则由 Services::ArchivePathSearch 统一提供，这里只负责给出“当前内容”。
namespace War3Map::QtProject {
namespace {

constexpr std::uint64_t kMaxScanBytes = 64ull * 1024 * 1024;

bool ScannableAsset(const QString& key) {
    for (const auto* extension : {".mdx", ".mdl", ".j", ".lua", ".txt", ".fdf", ".toc", ".slk", ".ini"})
        if (key.endsWith(QLatin1String(extension))) return true;
    return false;
}

} // namespace

EditorProject::AssetMentionScan EditorProject::FindAssetMentions(const QStringList& paths) const {
    AssetMentionScan scan;
    std::vector<std::string> targets;
    for (const auto& path : paths) targets.push_back(path.toStdString());
    Services::ArchivePathSearch search(targets);
    const auto scanBytes = [&](std::string name, std::vector<std::byte> bytes) {
        search.Look({std::move(name), std::move(bytes)});
        ++scan.scannedMembers;
    };
    // 地图自带的成员：缺失是正常的（例如没有 war3mapSkin.w3u），只有脚本必须至少读到一份。
    const auto scanSource = [&](const std::string& name) {
        auto bytes = ReadMapMember(name);
        if (!bytes.Succeeded() || !bytes.value) return false;
        scanBytes(name, std::move(*bytes.value));
        return true;
    };

    bool script = false;
    for (const auto* name : {"war3map.j", "scripts\\war3map.j", "war3map.lua"}) script = scanSource(name) || script;
    if (!script) scan.unread << QStringLiteral("war3map.j");
    // 载入画面和声音按当前内容，还没保存的也算；读不成表时照原文件找。
    const auto edited = mapEdits_ ? mapEdits_->SharedSnapshot() : nullptr;
    const auto* map = edited ? edited.get() : mapDocument_.get();
    const auto scanText = [&](std::string name, const std::string& text) {
        const auto* data = reinterpret_cast<const std::byte*>(text.data());
        scanBytes(std::move(name), {data, data + text.size()});
    };
    if (map && map->Settings()) scanText("war3map.w3i", map->Settings()->loadingScreen.path + '\n' + map->Settings()->prologueScreen.path);
    else scanSource("war3map.w3i");
    if (map && map->Sounds()) {
        std::string files;
        for (const auto& sound : map->Sounds()->entries) files += sound.filePath + '\n';
        scanText("war3map.w3s", files);
    } else scanSource("war3map.w3s");
    for (const auto* name : {"war3map.wts", "war3mapMisc.txt", "war3mapSkin.txt", "war3mapExtra.txt",
             "war3mapSkin.w3u", "war3mapSkin.w3t", "war3mapSkin.w3b", "war3mapSkin.w3d", "war3mapSkin.w3a",
             "war3mapSkin.w3h", "war3mapSkin.w3q"})
        scanSource(name);

    // 触发器：有未保存修改时按当前文档编码（与修改指纹同一写法，只读文本），否则读地图里的原文件。
    if (triggerDirty_ && triggerDocument_) {
        auto encoded = Trigger::WtgWctCodec{}.EncodeForIdentity(*triggerDocument_);
        if (encoded.Succeeded() && encoded.value) {
            scanBytes("war3map.wtg", std::move(encoded.value->wtg));
            scanBytes("war3map.wct", std::move(encoded.value->wct));
        } else {
            scan.unread << QStringLiteral("war3map.wtg") << QStringLiteral("war3map.wct");
        }
    } else {
        scanSource("war3map.wtg");
        scanSource("war3map.wct");
    }

    // 物编：有修改的类型按当前文档渲染为 LNI 文本，其余读地图里的 native 文件。
    for (std::size_t index = 0; index < objectDocuments_.size(); ++index) {
        const auto& document = objectDocuments_[index];
        const std::string name(ObjectData::NativeFileName(static_cast<ObjectData::ObjectType>(index)));
        if (!document || !objectDirty_[index]) {
            scanSource(name);
            continue;
        }
        auto text = ObjectData::LniObjectCodec(document->Type()).Serialize(*document);
        if (text.Succeeded() && text.value) scanBytes(name, std::move(*text.value));
        else scan.unread << QString::fromStdString(name);
    }

    // 资源：当前路径（含改名、待导入与 Lua 草稿），只读可能写路径的类型。
    VisitAssetBytes(ScannableAsset, [&](const QString& path, std::vector<std::byte> bytes) {
        scanBytes(path.toStdString(), std::move(bytes));
    }, scan.unread);
    scan.mentions = search.Take();
    return scan;
}

bool EditorProject::ReplacesGameFile(const QString& path) const {
    if (!iconProvider_) return false;
    const auto key = AssetKey(path);
    const auto inGame = [&](const char* written, const char* read) {
        return key.endsWith(QLatin1String(written)) && iconProvider_->HasGameFile(key.chopped(4) + QLatin1String(read));
    };
    // 贴图先找 .tga：图里放一个 .tga，游戏自带的同名 .blp 就用不上了。
    return iconProvider_->HasGameFile(key) || inGame(".mdl", ".mdx") || inGame(".tga", ".blp");
}

std::vector<EditorProject::AssetFile> EditorProject::AssetFiles(const std::function<bool(const QString& key)>& accept,
    QStringList& unread) const {
    using Bytes = std::optional<std::vector<std::byte>>;
    std::vector<AssetFile> files;
    const auto& folder = LuaFolderSource();
    if (folder.Active()) {
        for (const auto& file : folder.Snapshot()->files)
            if (const auto path = QString::fromStdString(file.path); accept(AssetKey(path)))
                files.push_back({path, [bytes = file.bytes]() -> Bytes { return *bytes; }});
    } else if (folder.Linked() && !folder.Missing()) {
        unread << QStringLiteral("*.lua");
    }
    const bool foldersLua = folder.Linked() && !folder.Missing();
    for (auto& entry : AssetEntries()) {
        const auto key = AssetKey(entry.path);
        if (!accept(key) || (foldersLua && key.endsWith(QLatin1String(".lua")))) continue;
        const auto path = entry.path;
        files.push_back({path, [this, entry = std::move(entry)]() -> Bytes {
            if (entry.ownedPayload) return *entry.ownedPayload;
            Result<std::vector<std::byte>> read;
            if (!entry.diskPath.isEmpty())
                read = IO::ReadFileBytes(std::filesystem::path(entry.diskPath.toStdWString()), kMaxScanBytes);
            else if (entry.originalPath.isEmpty() || entry.ambiguous) return std::nullopt;
            else if (campaignScope_) read = campaignScope_->ReadMember(campaignScope_->Revision(), entry.originalPath.toStdString());
            else read = ReadMapMember(entry.originalPath.toStdString());
            return read.Succeeded() ? std::move(read.value) : std::nullopt;
        }});
    }
    return files;
}

void EditorProject::VisitAssetBytes(const std::function<bool(const QString& key)>& accept,
    const std::function<void(const QString& path, std::vector<std::byte> bytes)>& visit, QStringList& unread) const {
    for (const auto& file : AssetFiles(accept, unread)) {
        if (auto bytes = file.read()) visit(file.path, std::move(*bytes));
        else unread << file.path;
    }
}

} // namespace War3Map::QtProject
