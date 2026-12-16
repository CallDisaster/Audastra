#include "LiveEditorPluginSettingsTools.h"

#include "EditorProject.h"
#include "McpToolInternal.h"
#include "War3MapCore/Hash.h"
#include "War3MapCore/Plugins/BuiltinPlugins.h"
#include "War3MapCore/Plugins/PluginMapSettings.h"

#include <QJsonDocument>

#include <algorithm>

namespace War3Map::QtApp {
namespace {
using Plugins::MapSettingField;
using Plugins::MapSettingType;

QString Text(const std::string& text) { return QString::fromStdString(text); }

QString TypeName(MapSettingType type) {
    switch (type) {
    case MapSettingType::Enum: return QStringLiteral("enum");
    case MapSettingType::Number: return QStringLiteral("number");
    case MapSettingType::Integer: return QStringLiteral("integer");
    case MapSettingType::Switch: return QStringLiteral("switch");
    case MapSettingType::String: return QStringLiteral("string");
    case MapSettingType::Rawcodes: return QStringLiteral("rawcodes");
    case MapSettingType::Tuple: return QStringLiteral("tuple");
    case MapSettingType::Table: return QStringLiteral("table");
    case MapSettingType::Color: return QStringLiteral("color");
    case MapSettingType::Flag: return QStringLiteral("flag");
    }
    return {};
}

// 给 Agent 看的字段说明：键、类型、显示名、范围、可选值、tuple 的项与 table 的列。
QJsonObject FieldJson(const MapSettingField& field) {
    QJsonObject json{{"key", Text(field.key)}, {"type", TypeName(field.type)}};
    if (!field.text.empty()) json.insert("text", Text(field.text));
    if (!field.description.empty()) json.insert("description", Text(field.description));
    if (field.always) json.insert("always", true);
    if (!field.defaultJson.empty()) json.insert("default", QJsonDocument::fromJson(QByteArray::fromStdString("[" + field.defaultJson + "]")).array().first());
    if (!field.hostDefault.empty()) json.insert("host_default", Text(field.hostDefault));
    if (!field.derived.empty()) json.insert("derived", Text(field.derived));
    if (field.minimum) json.insert("min", *field.minimum);
    if (field.maximum) json.insert(field.maximumExclusive ? "exclusive_max" : "max", *field.maximum);
    if (!field.values.empty()) {
        QJsonArray values;
        for (const auto& value : field.values) values.append(Text(value));
        json.insert("values", values);
    }
    if (!field.integers.empty()) {
        QJsonArray values;
        for (const auto value : field.integers) values.append(static_cast<double>(value));
        json.insert("values", values);
    }
    if (!field.labels.empty()) {
        QJsonArray labels;
        for (const auto& label : field.labels) labels.append(Text(label));
        json.insert("labels", labels);
    }
    if ((field.type == MapSettingType::Rawcodes || field.type == MapSettingType::Table) && field.maxItems) json.insert("max_items", static_cast<int>(field.maxItems));
    if (field.type == MapSettingType::String && field.maxBytes) json.insert("max_bytes", static_cast<int>(field.maxBytes));
    if (!field.format.empty()) json.insert("format", Text(field.format));
    if (!field.objectType.empty()) json.insert("object_type", Text(field.objectType));
    if (!field.impliedJson.empty()) json.insert("implied", Text(field.impliedJson));
    if (!field.items.empty()) {
        QJsonArray items;
        for (const auto& item : field.items) items.append(FieldJson(item));
        json.insert(field.type == MapSettingType::Table ? "columns" : "items", items);
    }
    return json;
}

QJsonArray DiagnosticsJson(const std::vector<Diagnostic>& diagnostics) {
    QJsonArray rows;
    for (const auto& item : diagnostics)
        rows.append(QJsonObject{{"code", Text(item.code)}, {"message", Text(item.message)},
            {"severity", item.severity == DiagnosticSeverity::Info ? "info" : item.severity == DiagnosticSeverity::Error ? "error" : "warning"}});
    return rows;
}

// 不在的插件留在地图里的成员：只读原字节（大小、SHA-256，是 UTF-8 且不超过 64 KiB 时附正文）。
QJsonObject AbsentPluginJson(QtProject::EditorProject& project, const QtProject::EditorProject::PluginMapData& data) {
    QJsonArray members;
    for (const auto& path : data.members) {
        Plugins::OwnedMember spec;
        spec.member = path.toStdString();
        spec.maxBytes = 64 * 1024;
        spec.domain = "Plugins.MapSettings";
        spec.code = "PLUGIN_MAP_SETTINGS_MEMBER";
        spec.label = "插件“" + data.pluginId.toStdString() + "”的成员";
        QJsonObject row{{"path", path}};
        const auto bytes = project.ReadOwnedMapMember(spec);
        if (!bytes.Succeeded() || !bytes.value) {
            row.insert("error", bytes.diagnostics.empty() ? QStringLiteral("读不了") : Text(bytes.diagnostics.front().message));
        } else if (*bytes.value) {
            const auto& body = **bytes.value;
            row.insert("bytes", static_cast<double>(body.size()));
            if (const auto sha = Sha256(body); sha.Succeeded() && sha.value) row.insert("sha256", Text(*sha.value));
            const auto text = QString::fromUtf8(reinterpret_cast<const char*>(body.data()), static_cast<qsizetype>(body.size()));
            if (text.toUtf8() == QByteArray(reinterpret_cast<const char*>(body.data()), static_cast<qsizetype>(body.size()))) row.insert("text", text);
        }
        members.append(row);
    }
    return QJsonObject{{"plugin", data.pluginId}, {"present", false}, {"writable", false}, {"members", members},
        {"note", QObject::tr("插件“%1”不在，它的地图设置原样保留；只能读，不能改。").arg(data.pluginId)}};
}

QJsonObject SettingsJson(QtProject::EditorProject& project, const QString& plugin) {
    const auto id = plugin.toStdString();
    const auto entries = Plugins::RuntimePluginMapSettings();
    const auto* entry = Plugins::FindPluginMapSettings(*entries, id);
    if (!entry) {
        for (const auto& data : project.PluginDataInMap())
            if (data.pluginId == plugin && !data.present) {
                auto result = AbsentPluginJson(project, data);
                result.insert("ok", true);
                result.insert("revision", QString::number(project.editRevision_.Revision()));
                return result;
            }
        return Mcp::Failure("PLUGIN_MAP_SETTINGS_ABSENT", QObject::tr("插件“%1”不在或没有地图设置。").arg(plugin).toStdString());
    }
    const auto view = project.QueryPluginMapSettings(id);
    if (!view.Succeeded() || !view.value) return Mcp::Failure(view);
    QJsonArray fields;
    for (const auto& field : entry->schema.fields) fields.append(FieldJson(field));
    return QJsonObject{{"ok", true}, {"plugin", plugin}, {"present", true}, {"writable", true}, {"title", Text(entry->title)},
        {"member", Text(view.value->member)}, {"member_present", view.value->memberPresent},
        {"value", QJsonDocument::fromJson(QByteArray::fromStdString(view.value->value)).object()},
        {"notes", DiagnosticsJson(view.value->notes)}, {"fields", fields},
        {"revision", QString::number(project.editRevision_.Revision())}};
}

QJsonObject ListJson(QtProject::EditorProject& project) {
    QJsonArray plugins;
    const auto entries = Plugins::RuntimePluginMapSettings();
    for (const auto& entry : *entries)
        plugins.append(QJsonObject{{"plugin", Text(entry.pluginId)}, {"title", Text(entry.title)}, {"member", Text(entry.member)}, {"present", true}});
    for (const auto& data : project.PluginDataInMap()) {
        if (data.present || Plugins::FindPluginMapSettings(*entries, data.pluginId.toStdString())) continue;
        QJsonArray members;
        for (const auto& member : data.members) members.append(member);
        plugins.append(QJsonObject{{"plugin", data.pluginId}, {"present", false}, {"members", members}});
    }
    return QJsonObject{{"ok", true}, {"plugins", plugins}, {"revision", QString::number(project.editRevision_.Revision())}};
}

QJsonObject PluginId() { return {{"type", "string"}, {"pattern", "^[a-z][a-z0-9]{1,31}$"}}; }
} // namespace

std::vector<LiveWarVKTool> LivePluginMapSettingsTools() {
    std::vector<LiveWarVKTool> tools;
    tools.push_back({"map_plugin_settings_get",
        "读取插件的地图设置（地图设置里各插件的页）。不给 plugin 时列出有地图设置的插件，以及地图里带着数据、本编辑器没有的插件；"
        "给 plugin 时返回当前值 value（对象，键见 fields）、字段说明 fields（类型、范围、可选值、tuple 的项、table 的列）、"
        "提醒 notes、存放的成员 member。插件不在时只给成员的原字节信息（大小、SHA-256、UTF-8 正文），不能改。",
        Mcp::ToolPermission::Query, QJsonObject{{"plugin", PluginId()}}, {},
        [](QtProject::EditorProject& project, const QJsonObject& arguments) {
            return arguments.contains("plugin") ? SettingsJson(project, arguments.value("plugin").toString()) : ListJson(project);
        }, {}});
    tools.push_back({"map_plugin_settings_set",
        "修改插件的地图设置：set 里给出的键整项替换（tuple 给整个对象，table 给全部行、每行带 id 字符串，新行 id 取已有最大加 1），"
        "值为 null 取消该项；没给的键不变。按 map_plugin_settings_get 的 fields 校验，不合法整次拒绝。插件不在时拒绝。"
        "一次调用是地图设置撤销栈上的一条记录。", Mcp::ToolPermission::Edit,
        QJsonObject{{"plugin", PluginId()}, {"set", QJsonObject{{"type", "object"}, {"minProperties", 1}}}}, QJsonArray{"plugin", "set"}, {},
        [](QtProject::EditorProject& project, const QJsonObject& arguments) -> QJsonObject {
            const auto plugin = arguments.value("plugin").toString();
            const auto id = plugin.toStdString();
            const auto entries = Plugins::RuntimePluginMapSettings();
            const auto* entry = Plugins::FindPluginMapSettings(*entries, id);
            if (!entry) return Mcp::Failure("PLUGIN_MAP_SETTINGS_ABSENT",
                QObject::tr("插件“%1”不在或没有地图设置；它在地图里的数据只能原样保留。").arg(plugin).toStdString());
            const auto current = project.QueryPluginMapSettings(id);
            if (!current.Succeeded() || !current.value) return Mcp::Failure(current);
            auto value = QJsonDocument::fromJson(QByteArray::fromStdString(current.value->value)).object();
            const auto set = arguments.value("set").toObject();
            for (auto it = set.begin(); it != set.end(); ++it) {
                if (it.value().isNull()) value.remove(it.key());
                else value.insert(it.key(), it.value());
            }
            const auto title = entry->title.empty() ? plugin : Text(entry->title);
            const auto status = project.EditPluginMapSettings(id, QJsonDocument(value).toJson(QJsonDocument::Compact).toStdString(),
                QObject::tr("AI 修改 %1 设置").arg(title));
            if (!status.Succeeded()) return Mcp::Failure(status);
            return SettingsJson(project, plugin);
        }});
    return tools;
}

} // namespace War3Map::QtApp
