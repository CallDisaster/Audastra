#include "EditorProject.h"

#include "War3MapCore/Game/GameDataSource.h"
#include "War3MapCore/Game/ObjectTips.h"
#include "War3MapCore/Game/SoundChannels.h"
#include "War3MapCore/Game/WorldEditStringLoader.h"
#include "War3MapCore/Trigger/UiCatalog.h"

#include <QTimer>

// 显示文本字符串表：YDWE share 覆盖层 → 游戏 MPQ → 英文原版（见 WorldEditStringLoader.h）。
// 触发器目录与物编共用同一份；UI 数据根或游戏目录变化后按需重新载入。
namespace War3Map::QtProject {

std::filesystem::path EditorProject::UiToolRoot() const {
    // 触发器实际使用的数据根优先；尚未载入触发器时用持久化的 UI 根，最后用额外图标目录（通常就是 YDWE 根）。
    if (auto root = ResolveUiDataRoot(); !root.empty() && !Trigger::UiCatalog::IsGameRoot(root)) return root;
    if (!uiDataRoot_.empty()) return uiDataRoot_;
    return extraIconDir_;
}

EditorProject::PreparedWorldEditStrings EditorProject::PrepareWorldEditStrings(
    const std::filesystem::path& toolRoot, const std::filesystem::path& gameRoot) {
    PreparedWorldEditStrings prepared;
    prepared.toolRoot = toolRoot;
    prepared.gameRoot = gameRoot;
    Game::WorldEditStringSources sources;
    sources.toolRoot = toolRoot;
    std::optional<Game::GameDataSource> game;
    if (!gameRoot.empty()) {
        auto mounted = Game::GameDataSource::Mount(gameRoot);
        if (mounted.Succeeded() && mounted.value) game.emplace(std::move(*mounted.value));
    }
    sources.game = game ? &*game : nullptr;
    prepared.strings = std::make_shared<const Game::WorldEditStrings>(Game::LoadWorldEditStrings(sources));
    // 声音通道与 EAX 名称随同一次游戏挂载读取，名称用刚载入的字符串表；读不到时为空表，界面只显示原值。
    Game::SoundTables tables;
    if (game) {
        const auto text = [&](const char* path) -> std::optional<std::string> {
            const auto data = game->ReadFile(path);
            if (!data.Succeeded() || !data.value || data.value->size() > 2u * 1024u * 1024u) return std::nullopt;
            return std::string(reinterpret_cast<const char*>(data.value->data()), data.value->size());
        };
        if (const auto data = text("UI\\WorldEditData.txt")) tables.channels = Game::ParseSoundChannels(*data, prepared.strings.get());
        if (const auto data = text("UI\\SoundInfo\\EAXDefs.slk")) tables.eaxSettings = Game::ParseSoundEaxSettings(*data, prepared.strings.get());
    }
    prepared.soundTables = std::make_shared<const Game::SoundTables>(std::move(tables));
    prepared.objectTips = std::make_shared<const Game::ObjectTips>(Game::LoadObjectTips(toolRoot));
    return prepared;
}

std::shared_ptr<const Game::WorldEditStrings> EditorProject::CurrentWorldEditStrings() {
    const auto toolRoot = UiToolRoot();
    if (worldEditStrings_ && toolRoot == worldEditStringsToolRoot_ && war3GameRoot_ == worldEditStringsGameRoot_) {
        return worldEditStrings_;
    }
    auto prepared = PrepareWorldEditStrings(toolRoot, war3GameRoot_);
    worldEditStrings_ = std::move(prepared.strings);
    soundTables_ = std::move(prepared.soundTables);
    objectTips_ = std::move(prepared.objectTips);
    worldEditStringsToolRoot_ = toolRoot;
    worldEditStringsGameRoot_ = war3GameRoot_;
    return worldEditStrings_;
}

std::shared_ptr<const Game::SoundTables> EditorProject::CurrentSoundTables() {
    CurrentWorldEditStrings();
    return soundTables_;
}

std::string EditorProject::ObjectTip(ObjectData::ObjectType type, const std::string& rawcode) {
    if (type != ObjectData::ObjectType::Ability && type != ObjectData::ObjectType::Buff) return {};
    CurrentWorldEditStrings();
    const auto& document = objectDocuments_[static_cast<std::size_t>(type)];
    std::string id = rawcode;
    for (int depth = 0; objectTips_ && depth < 8; ++depth) {
        if (const auto* text = objectTips_->Find(id)) return *text;
        const auto* record = document ? document->FindObject({type, id}) : nullptr;
        if (!record || !record->parentRawcode) break;
        id = *record->parentRawcode;
    }
    return {};
}

void EditorProject::ApplyWorldEditStrings(Trigger::UiCatalog& catalog) {
    catalog.SetStrings(CurrentWorldEditStrings());
}

void EditorProject::RefreshWorldEditStrings() {
    RefreshWorldEditStringsFrom(worldEditStrings_);
}

void EditorProject::RefreshWorldEditStringsUsing(PreparedWorldEditStrings prepared) {
    auto previous = worldEditStrings_;
    // 后台任务还在读共享目录时不换表，交给 RefreshWorldEditStringsFrom 的延后重试（届时按当前来源现读）。
    if (uiCatalogBackgroundReaders_ == 0 && prepared.strings && prepared.soundTables
        && prepared.toolRoot == UiToolRoot() && prepared.gameRoot == war3GameRoot_) {
        worldEditStrings_ = std::move(prepared.strings);
        soundTables_ = std::move(prepared.soundTables);
        objectTips_ = std::move(prepared.objectTips);
        worldEditStringsToolRoot_ = std::move(prepared.toolRoot);
        worldEditStringsGameRoot_ = std::move(prepared.gameRoot);
    }
    RefreshWorldEditStringsFrom(std::move(previous));
}

void EditorProject::RefreshWorldEditStringsFrom(std::shared_ptr<const Game::WorldEditStrings> previous) {
    // 后台任务还在读共享目录时稍后再换字符串表；比较基准仍是第一次调用时的旧表。
    if (uiCatalogBackgroundReaders_ > 0) {
        QTimer::singleShot(50, this, [this, previous = std::move(previous)]() mutable { RefreshWorldEditStringsFrom(std::move(previous)); });
        return;
    }
    const auto current = CurrentWorldEditStrings();
    if (current == previous) return;
    if (uiCatalog_) uiCatalog_->SetStrings(current);
    emit WorldEditStringsChanged();
}

} // namespace War3Map::QtProject
