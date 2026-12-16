#include "EditorProject.h"

#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Plugins/BuiltinPlugins.h"
#include "War3MapCore/Plugins/PluginManifest.h"
#include "War3MapCore/Plugins/PluginMapData.h"

#include <algorithm>
#include <array>

// 插件留在地图里的数据：开图提示、插件页、“移除插件数据”命令和 MCP 工具共用这一处。
// 成员按 PluginMapData.h 的同一判定归属插件；移除走普通资源修改（进撤销栈，保存时生效）。
namespace War3Map::QtProject {

std::vector<EditorProject::PluginMapData> EditorProject::PluginDataInMap() const {
    std::vector<std::string> names;
    for (const auto& entry : AssetEntries()) names.push_back(entry.path.toStdString());
    std::vector<PluginMapData> result;
    const auto owned = Plugins::RuntimeOwnedMembers();
    for (const auto& plugin : Plugins::FindPluginMapMembers(names, owned.get())) {
        PluginMapData data;
        data.pluginId = QString::fromStdString(plugin.pluginId);
        for (const auto& member : plugin.members) data.members << QString::fromStdString(member);
        data.present = Plugins::PluginPresent(plugin.pluginId);
        data.hasCache = plugin.hasCache;
        result.push_back(std::move(data));
    }
    return result;
}

QString EditorProject::RemovePluginData(const QString& pluginId) {
    const auto id = pluginId.toStdString();
    if (!Plugins::ValidatePluginId(id).Succeeded()) return tr("插件 id 不合法：%1").arg(pluginId);
    if (Plugins::PluginPresent(id))
        return tr("%1在，它的数据由插件自己的页面管理，这里不整个移除。").arg(QString::fromStdString(Plugins::PluginMention(id)));
    const auto all = PluginDataInMap();
    const auto found = std::find_if(all.begin(), all.end(), [&](const PluginMapData& data) { return data.pluginId == pluginId; });
    if (found == all.end()) return tr("这张图里没有%1的数据。").arg(QString::fromStdString(Plugins::PluginMention(id)));
    // 只放行这一个插件的只读成员；同批里碰到别的插件的成员照样拒绝。
    const std::array<std::string, 1> writable{id};
    return RecordAssetEdit(tr("移除%1的数据").arg(QString::fromStdString(Plugins::PluginMention(id))), [&](AssetState& state) -> QString {
        for (const auto& member : found->members)
            if (const auto problem = RemoveAsset(state, member); !problem.isEmpty()) return member + QStringLiteral("：") + problem;
        return {};
    }, writable);
}

Result<std::optional<Script::ScriptSectionCache>> EditorProject::ReadPluginCache(const QString& pluginId) const {
    using Output = Result<std::optional<Script::ScriptSectionCache>>;
    const auto id = pluginId.toStdString();
    // 只看当前资源视图里还在的缓存（移除插件数据后就没有了），按图里的写法读。
    const auto data = PluginDataInMap();
    const auto found = std::find_if(data.begin(), data.end(), [&](const PluginMapData& item) { return item.pluginId == pluginId; });
    if (found == data.end() || !found->hasCache) return Output::Success(std::nullopt);
    const auto cacheKey = Plugins::OwnedMemberKey(Plugins::ScriptSectionCacheMember(id));
    const auto member = std::find_if(found->members.begin(), found->members.end(),
        [&](const QString& name) { return Plugins::OwnedMemberKey(name.toStdString()) == cacheKey; });
    if (member == found->members.end()) return Output::Success(std::nullopt);
    auto bytes = ReadMapMember(member->toStdString());
    if (!bytes.Succeeded() || !bytes.value) return {std::nullopt, bytes.diagnostics};
    auto cache = Script::ParseScriptSectionCache(*bytes.value, id);
    if (!cache.Succeeded() || !cache.value) return {std::nullopt, cache.diagnostics};
    return Output::Success(std::optional(std::move(*cache.value)));
}

} // namespace War3Map::QtProject
