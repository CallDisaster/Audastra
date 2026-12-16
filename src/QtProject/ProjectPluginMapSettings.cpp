// 插件的地图级设置（R4 mapSettings 槽）：按插件描述文件读写插件自有的地图成员，撤销走地图设置撤销栈。
// 地图设置页、助手和 MCP 的 map_plugin_settings_get/set 共用；值在各处之间传规范 JSON 文本（PluginMapSettings.h）。
// 只认运行时登记了描述的插件（官方插件包、加载成功的第三方插件）；不在的插件的成员由资源层保持只读。
#include "EditorProject.h"

#include "War3MapCore/Plugins/BuiltinPlugins.h"
#include "War3MapCore/Plugins/PluginMapSettings.h"

#include <QUndoCommand>
#include <QUndoStack>

#include <memory>

namespace War3Map::QtProject {
namespace {
Status Fail(const char* code, std::string message) { return Status::Failure("Plugins.MapSettings", code, std::move(message)); }

struct Resolved {
    std::shared_ptr<const Plugins::PluginMapSettingsEntries> entries;  // 持有 entry
    const Plugins::PluginMapSettingsEntry* entry = nullptr;
    Plugins::OwnedMember spec;
};

Result<Resolved> Resolve(std::string_view pluginId) {
    Resolved resolved;
    resolved.entries = Plugins::RuntimePluginMapSettings();
    resolved.entry = Plugins::FindPluginMapSettings(*resolved.entries, pluginId);
    if (!resolved.entry)
        return Result<Resolved>::Failure("Plugins.MapSettings", "PLUGIN_MAP_SETTINGS_ABSENT",
            "插件“" + std::string(pluginId) + "”不在或没有地图设置；它在地图里的设置原样保留。");
    const auto owned = Plugins::RuntimeOwnedMembers();
    const auto* registered = owned->FindByMember(resolved.entry->member);
    if (!registered || registered->pluginId != pluginId)
        return Result<Resolved>::Failure("Plugins.MapSettings", "PLUGIN_MAP_SETTINGS_ABSENT",
            "插件“" + std::string(pluginId) + "”的地图设置成员没有登记。");
    resolved.spec = registered->item;
    return Result<Resolved>::Success(std::move(resolved));
}

QString Label(const Plugins::PluginMapSettingsEntry& entry) {
    return QString::fromStdString(entry.title.empty() ? entry.pluginId : entry.title) + QObject::tr(" 设置");
}
} // namespace

// 一条插件地图设置修改。和 WarVK 设置一样按值核对前值：其他资源改动或保存之后仍能撤销重做；
// 设置已被其他操作改掉时标为过期，不覆盖。
class PluginMapSettingsCommand final : public QUndoCommand {
public:
    PluginMapSettingsCommand(EditorProject& project, std::string pluginId, std::string before, std::string after, const QString& label)
        : QUndoCommand(label), project_(project), pluginId_(std::move(pluginId)), before_(std::move(before)), after_(std::move(after)) {}
    void undo() override { Apply(false); }
    void redo() override { if (published_) published_ = false; else Apply(true); }
    void MarkPublished() noexcept { published_ = true; }

private:
    void Apply(bool forward) {
        const auto& expected = forward ? before_ : after_;
        const auto& wanted = forward ? after_ : before_;
        Status status;
        const auto current = project_.QueryPluginMapSettings(pluginId_);
        if (!current.Succeeded() || !current.value) status.diagnostics = current.diagnostics;
        else if (const auto resolved = Resolve(pluginId_); !resolved.Succeeded() || !resolved.value)
            status.diagnostics = resolved.diagnostics;
        else if (!Plugins::SameMapSettingsValue(resolved.value->entry->schema, current.value->value, expected))
            status = Fail("PLUGIN_MAP_SETTINGS_UNDO_STALE", "插件“" + pluginId_ + "”的地图设置已被其他操作改动；此次撤销或重做未修改设置。");
        else status = project_.PublishPluginMapSettings(pluginId_, wanted, forward ? EditOperation::Redo : EditOperation::Undo);
        if (status.Succeeded()) return;
        setObsolete(true);
        for (const auto& diagnostic : status.diagnostics)
            project_.AddDiagnostic(QObject::tr("错误"), QObject::tr("地图设置"),
                QString::fromStdString(diagnostic.code), QString::fromStdString(diagnostic.message));
    }

    EditorProject& project_;
    std::string pluginId_, before_, after_;
    bool published_ = false;
};

Result<EditorProject::PluginMapSettingsView> EditorProject::QueryPluginMapSettings(std::string_view pluginId) const {
    using Output = Result<PluginMapSettingsView>;
    auto resolved = Resolve(pluginId);
    if (!resolved.Succeeded() || !resolved.value) return {std::nullopt, resolved.diagnostics};
    const auto& entry = *resolved.value->entry;
    const auto bytes = ReadOwnedMapMember(resolved.value->spec);
    if (!bytes.Succeeded() || !bytes.value) return {std::nullopt, bytes.diagnostics};
    PluginMapSettingsView view;
    view.pluginId = entry.pluginId;
    view.title = entry.title;
    view.member = entry.member;
    view.memberPresent = bytes.value->has_value();
    if (view.memberPresent) {
        auto parsed = Plugins::ParseMapSettingsMember(entry.schema, **bytes.value);
        if (!parsed.Succeeded() || !parsed.value) return {std::nullopt, parsed.diagnostics};
        view.value = std::move(*parsed.value);
    } else {
        view.value = Plugins::EmptyMapSettingsValue(entry.schema);
    }
    view.notes = Plugins::EvaluateMapSettingsChecks(entry.schema, view.value);
    return Output::Success(std::move(view));
}

Status EditorProject::PublishPluginMapSettings(std::string_view pluginId, std::string_view valueJson, EditOperation operation) {
    auto resolved = Resolve(pluginId);
    if (!resolved.Succeeded() || !resolved.value) return {resolved.diagnostics};
    const auto& entry = *resolved.value->entry;
    const auto label = Label(entry).toStdString();
    const std::string prefix = "PLUGIN_MAP_SETTINGS";
    // 忙碌、来源未核实时先报错，再写出新内容（与 WarVK 设置同一顺序）。
    if (savingMap_ || !editTrackingReady_ || editTrackingFailed_ || sourceChangeSuspected_ || sourceChangeConfirmed_)
        return PublishOwnedMemberBytes({{}, nullptr, prefix, label}, operation);
    const auto bytes = Plugins::SerializeMapSettingsMember(entry.schema, valueJson);
    if (!bytes.Succeeded() || !bytes.value) return {bytes.diagnostics};
    const auto base = ReadBaseOwnedMapMember(resolved.value->spec);
    if (!base.Succeeded() || !base.value) return {base.diagnostics};
    // 与地图里已有的内容相同（地图没有该成员时即为空设置）时不留待导入文件；按值比较，原字节不论写法都保留。
    bool sameAsBase = Plugins::SameMapSettingsValue(entry.schema, valueJson, Plugins::EmptyMapSettingsValue(entry.schema)) && !*base.value;
    if (*base.value) {
        const auto parsed = Plugins::ParseMapSettingsMember(entry.schema, **base.value);
        sameAsBase = parsed.Succeeded() && parsed.value && Plugins::SameMapSettingsValue(entry.schema, *parsed.value, valueJson);
    }
    const auto member = QString::fromStdString(entry.member);
    return PublishOwnedMemberBytes({member, sameAsBase ? nullptr : &*bytes.value, prefix, label}, operation);
}

Status EditorProject::EditPluginMapSettings(std::string_view pluginId, std::string_view valueJson, const QString& undoLabel) {
    if (!mapSettingsUndoStack_) return Fail("PLUGIN_MAP_SETTINGS_UNDO", "地图设置撤销栈未就绪。");
    const auto resolved = Resolve(pluginId);
    if (!resolved.Succeeded() || !resolved.value) return {resolved.diagnostics};
    const auto& schema = resolved.value->entry->schema;
    auto next = Plugins::NormalizeMapSettingsValue(schema, valueJson);
    if (!next.Succeeded() || !next.value) return {next.diagnostics};
    const auto before = QueryPluginMapSettings(pluginId);
    if (!before.Succeeded() || !before.value) return {before.diagnostics};
    if (Plugins::SameMapSettingsValue(schema, before.value->value, *next.value)) return Status::Ok();
    if (const auto published = PublishPluginMapSettings(pluginId, *next.value, EditOperation::Edit); !published.Succeeded()) return published;
    const auto label = undoLabel.isEmpty() ? QObject::tr("修改 %1").arg(Label(*resolved.value->entry)) : undoLabel;
    auto command = std::make_unique<PluginMapSettingsCommand>(*this, std::string(pluginId), before.value->value, *next.value, label);
    command->MarkPublished();
    mapSettingsUndoStack_->push(command.release());
    return Status::Ok();
}

} // namespace War3Map::QtProject
