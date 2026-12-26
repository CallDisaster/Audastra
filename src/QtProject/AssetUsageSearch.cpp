#include "AssetUsageSearch.h"

#include "Icons/IconProvider.h"
#include "ProjectQuerySources.h"

#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/MapDocument.h"
#include "War3MapCore/ObjectData/ObjectTypes.h"
#include "War3MapCore/Services/ResourceUsages.h"

#include <algorithm>
#include <string_view>

namespace War3Map::QtProject {
namespace {

bool IsModel(const QString& key) { return key.endsWith(QLatin1String(".mdx")) || key.endsWith(QLatin1String(".mdl")); }
bool IsTexture(const QString& key) {
    return key.endsWith(QLatin1String(".blp")) || key.endsWith(QLatin1String(".tga")) || key.endsWith(QLatin1String(".dds"));
}

} // namespace

AssetUsageSearch::AssetUsageSearch(const EditorProject& project, const QString& path)
    : matcher_(path.toStdString()), companion_(Services::FindResourceCompanion(path.toStdString())),
      variations_(Services::FindResourceVariations(path.toStdString())) {
    const auto objects = CaptureProjectObjectSources(project);
    const auto edited = project.mapEdits_ ? project.mapEdits_->SharedSnapshot() : nullptr;
    const Services::ResourceUsageInputs inputs{project.triggerDocument_.get(), objects, edited ? edited.get() : project.mapDocument_.get()};
    usages_ = Services::FindResourceUsages(inputs, matcher_, variations_);
    if (companion_) companionUsages_ = Services::FindResourceUsages(inputs, companion_->matcher);
    for (const auto& source : objects)
        if (source.state != Services::ProjectSearchState::Ready && source.state != Services::ProjectSearchState::Missing)
            unread_ << QString::fromStdString(std::string(ObjectData::NativeFileName(source.type)));
    const auto self = EditorProject::AssetKey(path);
    const auto inGame = [&](const QString& name) { return project.iconProvider_ && project.iconProvider_->HasGameFile(name); };
    // 贴图先找 .tga：图里放一个 .tga，游戏自带的同名 .blp 就用不上了。
    replacesGameFile_ = inGame(IsModel(self) ? self.chopped(4) + QStringLiteral(".mdx") : self)
        || (self.endsWith(QLatin1String(".tga")) && inGame(self.chopped(4) + QStringLiteral(".blp")));

    const auto member = [&](const char* name) {
        files_.push_back({QString::fromLatin1(name), [&project, name = std::string(name)]() -> std::optional<std::vector<std::byte>> {
            auto bytes = project.ReadMapMember(name);
            return bytes.Succeeded() ? std::move(bytes.value) : std::nullopt;
        }});
    };
    if (!project.campaignScope_) for (const auto* name : {"war3mapSkin.txt", "war3mapMisc.txt", "war3mapExtra.txt"}) member(name);
    imported_ = files_.size();
    // 模型里只写着贴图和别的模型，找声音、脚本这些时不用读它们。
    const bool models = IsModel(self) || IsTexture(self);
    auto assets = project.AssetFiles([&](const QString& key) {
        if (key == self) return false;
        if (IsModel(key)) return models;
        for (const auto* extension : {".j", ".lua", ".txt", ".fdf", ".toc", ".slk", ".ini"})
            if (key.endsWith(QLatin1String(extension))) return true;
        return false;
    }, unread_);
    files_.insert(files_.end(), std::make_move_iterator(assets.begin()), std::make_move_iterator(assets.end()));
    for (const auto& entry : project.AssetEntries())
        if (EditorProject::AssetKey(entry.path).endsWith(QLatin1String(".ai"))) skipped_ << entry.path;
    script_ = files_.size();
    if (!project.campaignScope_) for (const auto* name : {"war3map.j", "scripts\\war3map.j", "war3map.lua"}) member(name);
}

bool AssetUsageSearch::Step() {
    const auto generated = [](const std::vector<Services::Usage>& usages) {
        return std::any_of(usages.begin(), usages.end(), [](const auto& usage) {
            return usage.module == Services::UsageModule::Triggers || usage.module == Services::UsageModule::Variables
                || usage.module == Services::UsageModule::Sounds;
        });
    };
    if (next_ == script_ && (generated(usages_) || generated(companionUsages_))) next_ = files_.size();
    if (Finished()) return false;
    const auto at = next_++;
    const auto& file = files_[at];
    const auto bytes = file.read();
    if (!bytes) {
        if (at >= imported_ && at < script_) unread_ << file.path;
        return true;
    }
    const auto text = Services::ResourcePathMatcher::Normalize({reinterpret_cast<const char*>(bytes->data()), bytes->size()});
    Look(text, matcher_, file.path, usages_);
    if (companion_) Look(text, companion_->matcher, file.path, companionUsages_);
    // 图里自带物体表格时，装饰物的模型写在表格里。
    if (file.path.endsWith(QLatin1String(".slk"), Qt::CaseInsensitive))
        for (const auto& variation : variations_) Look(text, variation.matcher, file.path, usages_);
    return true;
}

void AssetUsageSearch::Look(std::string_view text, const Services::ResourcePathMatcher& path, const QString& file,
    std::vector<Services::Usage>& usages) {
    const auto count = path.Count(text);
    if (count == 0) return;
    Services::Usage usage;
    usage.module = Services::UsageModule::Files;
    usage.ownerId = "file:" + file.toStdString();
    usage.owner = file.toStdString();
    usage.place = Services::UsagePlace::File;
    usage.detail = std::to_string(count);
    usages.push_back(std::move(usage));
}

} // namespace War3Map::QtProject
