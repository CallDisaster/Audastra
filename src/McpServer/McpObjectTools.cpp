#include "McpObjectTools.h"
#include "McpToolInternal.h"
#include "War3MapCore/ObjectData/ObjectFieldLimits.h"
#include "War3MapCore/Services/ObjectFieldText.h"
#include "War3MapCore/Text/WarcraftText.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <type_traits>

namespace War3Map::Mcp {
namespace {
using namespace ObjectData;
using namespace Services;
QJsonObject String() { return {{"type", "string"}}; }
QJsonObject Id() { return {{"type", "string"}, {"minLength", 4}, {"maxLength", 4}, {"pattern", "^[ -~]{4}$"}}; }
QJsonObject Page() {
    return BasicSchema({{"offset", QJsonObject{{"type", "integer"}, {"minimum", 0}}},
        {"limit", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 128}}}});
}
std::optional<ObjectType> Kind(const QString& name) {
    for (const auto type : {ObjectType::Unit, ObjectType::Item, ObjectType::Ability, ObjectType::Buff,
        ObjectType::Destructable, ObjectType::Doodad, ObjectType::Upgrade})
        if (name == QString::fromUtf8(ToString(type))) return type;
    return {};
}
struct Pagination { int offset = 0; int limit = 64; };
Result<Pagination> DecodePage(const QJsonObject& arguments) {
    Pagination result;
    if (!arguments.contains("page")) return Result<Pagination>::Success(result);
    if (!arguments.value("page").isObject())
        return Result<Pagination>::Failure("MCP", "OBJECT_PAGE_INVALID", "page 必须是 offset/limit 对象。");
    const auto page = arguments.value("page").toObject();
    for (auto it = page.begin(); it != page.end(); ++it)
        if (it.key() != "offset" && it.key() != "limit")
            return Result<Pagination>::Failure("MCP", "OBJECT_PAGE_INVALID", "page 含未知字段。");
    for (const auto& key : {"offset", "limit"}) {
        if (!page.contains(key)) continue;
        const auto value = ParseInt32(page, key);
        if (!value.Succeeded()) { Result<Pagination> failed; failed.diagnostics = value.diagnostics; return failed; }
        if (std::string_view(key) == "offset") result.offset = *value.value;
        else result.limit = *value.value;
    }
    if (result.offset < 0 || result.limit < 1 || result.limit > 128)
        return Result<Pagination>::Failure("MCP", "OBJECT_PAGE_BUDGET", "offset>=0、limit=1..128。");
    return Result<Pagination>::Success(result);
}
Result<Value> DecodeValue(const QJsonValue& value) {
    if (value.isBool()) return Result<Value>::Success(Value{value.toBool()});
    if (value.isString()) {
        const auto text = value.toString().toUtf8();
        if (text.size() > 65536 || text.contains('\0'))
            return Result<Value>::Failure("MCP", "OBJECT_VALUE_BUDGET", "字符串最多 65536 UTF-8 字节，不能含 NUL。");
        return Result<Value>::Success(Value{text.toStdString()});
    }
    if (value.isDouble()) {
        const double number = value.toDouble();
        if (!std::isfinite(number) || std::abs(number) > static_cast<double>((std::numeric_limits<float>::max)()))
            return Result<Value>::Failure("MCP", "OBJECT_NUMBER_INVALID", "数值必须有限且在 float 范围内。");
        if (std::floor(number) == number && number >= (std::numeric_limits<std::int32_t>::min)() &&
            number <= (std::numeric_limits<std::int32_t>::max)())
            return Result<Value>::Success(Value{static_cast<std::int32_t>(number)});
        return Result<Value>::Success(Value{static_cast<float>(number)});
    }
    if (value.isArray()) {
        const auto array = value.toArray();
        if (array.size() > 256) return Result<Value>::Failure("MCP", "OBJECT_LIST_BUDGET", "列表最多 256 项。");
        RawcodeListValue result;
        for (const auto& item : array) {
            if (!item.isString() || item.toString().size() > 256)
                return Result<Value>::Failure("MCP", "OBJECT_LIST_ITEM_INVALID", "列表项必须是最多 256 字符的字符串。");
            result.values.push_back(item.toString().toStdString());
        }
        return Result<Value>::Success(Value{std::move(result)});
    }
    return Result<Value>::Failure("MCP", "OBJECT_VALUE_TYPE", "字段值只接受真实数值、布尔、字符串或有序字符串数组。");
}
QJsonObject FieldJson(const ObjectFieldRow& row) {
    const auto* field = row.definition;
    QJsonObject result{{"field", QString::fromStdString(row.key.fieldId)}, {"raw_key", QString::fromStdString(row.sourceKey)},
        {"display_name", field ? QString::fromStdString(field->displayName) : QString::fromStdString(row.sourceKey)},
        {"type", field ? QString::fromStdString(field->valueType) : QStringLiteral("unknown")},
        {"value", row.value ? ObjectValueJson(*row.value, field) : QJsonValue(QJsonValue::Null)},
        {"default_value", row.defaultValue ? ObjectValueJson(*row.defaultValue, field) : QJsonValue(QJsonValue::Null)},
        {"overridden", row.overridden}, {"editable", row.editable}, {"value_source", QString::fromStdString(row.valueSource)},
        {"reason", QString::fromStdString(row.reason)}};
    if (row.key.level && *row.key.level > 0) result.insert("level", static_cast<qint64>(*row.key.level));
    if (row.key.variation && *row.key.variation > 0) result.insert("variation", static_cast<qint64>(*row.key.variation));
    if (row.key.dataIndex) result.insert("data_index", static_cast<qint64>(*row.key.dataIndex));
    if (field) {
        result.insert("minimum", QString::fromStdString(field->minimum));
        result.insert("maximum", QString::fromStdString(field->maximum));
        result.insert("ordered_list", field->isList);
        if (const auto tip = NegativeValueTip(*field); !tip.empty())
            result.insert("negative_value", QString::fromUtf8(tip.data(), static_cast<qsizetype>(tip.size())));
        if (const auto tip = row.value ? ValueTip(*field, *row.value) : std::string_view{}; !tip.empty())
            result.insert("note", QString::fromUtf8(tip.data(), static_cast<qsizetype>(tip.size())));
    }
    return result;
}
// 字符串表引用换成原文，颜色代码和换行都照原样：改写说明的人要看得到原来是怎么上色的。
NameResolutionContext FormattedStrings(const ObjectCommandContext& context) {
    NameResolutionContext names;
    names.mapDocument = context.nameMap;
    names.standardObjects = context.standard;
    names.preserveStringFormatting = true;
    return names;
}
// 改完后要提醒的事：原来上了颜色的文字现在没有颜色了；数值填成负数，而游戏里试过会出问题；按钮位置会让游戏崩溃，
// 或者图标藏起来了、技能开着时显示的那一个还在；新填的值本身有要留意的（ValueTip）。
QJsonArray EditNotes(const ObjectCommandPlan& plan, const ObjectCommandContext& context) {
    auto beforeContext = context; beforeContext.document = &plan.before;
    auto afterContext = context; afterContext.document = &plan.after;
    const auto beforeRows = ReadObjectFields(beforeContext, plan.subject.rawcode);
    const auto afterRows = ReadObjectFields(afterContext, plan.subject.rawcode);
    QJsonArray notes;
    if (!beforeRows.Succeeded() || !afterRows.Succeeded()) return notes;
    const auto names = FormattedStrings(context);
    std::set<ButtonKind> placed; // 看过的按钮位置：X、Y 都改了也只说一次
    for (const auto& row : *afterRows.value) {
        const auto old = std::find_if(beforeRows.value->begin(), beforeRows.value->end(),
            [&](const ObjectFieldRow& candidate) { return candidate.key == row.key; });
        if (!row.definition || !row.value || (old != beforeRows.value->end() && old->value == row.value)) continue;
        auto label = QString::fromStdString(row.definition->displayName);
        if (row.key.level && *row.key.level > 0) label += QStringLiteral("（等级 %1）").arg(*row.key.level);
        if (const auto tip = ValueTip(*row.definition, *row.value); !tip.empty())
            notes.append(QStringLiteral("%1：%2").arg(label, QString::fromUtf8(tip.data(), static_cast<qsizetype>(tip.size()))));
        if (const auto kind = ButtonOf(*row.definition)) {
            if (!placed.insert(*kind).second) continue;
            const auto position = ReadButton(*afterRows.value, *kind), closed = ReadButton(*afterRows.value, ButtonKind::Closed);
            if (position.Where() == ButtonPosition::Place::Crash)
                notes.append(QStringLiteral("%1：现在是 %2。%3").arg(label, QString::fromStdString(position.Text()),
                    QString::fromStdString(std::string(NegativeValueTip(*row.definition)))));
            else if (kind == ButtonKind::Ordinary && position.Where() == ButtonPosition::Place::Hidden
                && (closed.x || closed.y) && closed.Where() != ButtonPosition::Place::Hidden)
                notes.append(QStringLiteral("图标藏起来了，可是这个技能开着的时候显示的是“按钮位置 - 关闭”，那一对还是 %1。也要藏就把 aubx 填 0、auby 填 -11。")
                    .arg(QString::fromStdString(closed.Text())));
        } else if (const auto* number = std::get_if<std::int32_t>(&*row.value)) {
            const auto tip = NegativeValueTip(*row.definition);
            if (*number < 0 && !tip.empty())
                notes.append(QStringLiteral("%1 = %2：%3").arg(label).arg(*number).arg(QString::fromUtf8(tip.data(), static_cast<qsizetype>(tip.size()))));
        } else if (old != beforeRows.value->end() && old->value && row.definition->referenceTypes.empty()) {
            const auto colour = Text::LostColourCode(ResolveName(names, ValueToDisplayString(*old->value)).displayName,
                ResolveName(names, ValueToDisplayString(*row.value)).displayName);
            if (!colour.empty())
                notes.append(QStringLiteral("%1：原文用了颜色代码（%2…|r），新文字里一个都没有。作者没有要求去掉颜色时，照原文的上色方式补上，再写一次。")
                    .arg(label, QString::fromStdString(colour)));
        }
        if (notes.size() == 32) break;
    }
    return notes;
}
std::optional<QJsonObject> FieldFilterError(const QJsonArray& filter) {
    if (filter.size() > 128) return Failure("OBJECT_FIELDS_BUDGET", "fields最多128项。");
    for (const auto& field : filter) if (!field.isString() || field.toString().isEmpty() || field.toString().size() > 128)
        return Failure("OBJECT_FIELD_ADDRESS_INVALID", "fields各项必须是1..128字符的字段键。");
    return std::nullopt;
}
bool FieldSelected(const QJsonArray& filter, const ObjectFieldRow& row) {
    return filter.isEmpty() || std::any_of(filter.begin(), filter.end(), [&](const QJsonValue& field) {
        return field.toString() == QString::fromStdString(row.key.fieldId) ||
            field.toString().compare(QString::fromStdString(row.sourceKey), Qt::CaseInsensitive) == 0;
    });
}
// 选中的字段。没有写值的字段默认不列，一个单位就有几十个；点了名、或者说了要列时接在后面。
std::vector<ObjectFieldRow> SelectFields(const ObjectCommandContext& context, const std::string& id,
    const std::vector<ObjectFieldRow>& fields, const QJsonArray& filter, bool includeUnset) {
    std::vector<ObjectFieldRow> selected;
    const auto take = [&](const std::vector<ObjectFieldRow>& rows) {
        for (const auto& row : rows) if (FieldSelected(filter, row)) selected.push_back(row);
    };
    take(fields);
    if (includeUnset || !filter.isEmpty()) take(UnsetObjectFields(context, id, fields));
    return selected;
}
QJsonObject AuditJson(const ObjectDeletionAssessment& assessment, qsizetype limit = 128) { // 每一类最多列 limit 条
    QJsonArray reasons, definite, possible, coverage;
    for (const auto& row : assessment.reasons) {
        if (reasons.size() >= limit) break;
        reasons.append(QJsonObject{{"code", QString::fromStdString(row.code)},
        {"source", QString::fromStdString(row.source)}, {"message", QString::fromStdString(row.message)}});
    }
    const auto appendReferences = [&](QJsonArray& output, const std::vector<IndexedObjectReference>& input, bool uncertain) {
        for (const auto& row : input) {
            if (output.size() >= limit) break;
            output.append(QJsonObject{{"source", QString::fromStdString(row.memberName)},
                {"location", QString::fromStdString(row.location)}, {"field", QString::fromStdString(row.fieldId)},
                {"possible", uncertain}});
        }
    };
    appendReferences(definite, assessment.objectReferences.definite, false);
    appendReferences(possible, assessment.objectReferences.possible, true);
    for (const auto& row : assessment.untypedGuiReferences) {
        if (possible.size() >= limit) break;
        possible.append(QJsonObject{
        {"owner", QString::fromStdString(row.owner)}, {"owner_id", QString::fromStdString(row.ownerId)},
        {"detail", QString::fromStdString(row.detail)}, {"possible", true}});
    }
    for (const auto& row : assessment.scriptHints) {
        if (possible.size() >= limit) break;
        possible.append(QJsonObject{{"source", QString::fromStdString(row.source)},
        {"line", static_cast<qint64>(row.line)}, {"byte_offset", QString::number(row.byteOffset)}, {"possible", true}});
    }
    // 全部审计诊断保留；引用细节和覆盖由同一服务取得，不能由协议声称已全覆盖。
    for (const auto& row : assessment.coverage) {
        if (coverage.size() >= limit) break;
        QString state;
        switch (row.state) {
        case ReferenceInputState::Missing: state = "missing"; break;
        case ReferenceInputState::Ready: state = "ready"; break;
        case ReferenceInputState::Partial: state = "partial"; break;
        case ReferenceInputState::Invalid: state = "invalid"; break;
        case ReferenceInputState::Ambiguous: state = "ambiguous"; break;
        case ReferenceInputState::Unreadable: state = "unreadable"; break;
        }
        coverage.append(QJsonObject{{"member", QString::fromStdString(row.memberName)}, {"state", state},
            {"detail", QString::fromStdString(row.detail)}});
    }
    // 运行时才算出编号的地方：要作者或助手自己看一眼。
    QJsonArray computed;
    for (const auto& place : assessment.computedIds) {
        if (computed.size() >= limit) break;
        computed.append(place.function.empty()
            ? QJsonObject{{"source", QString::fromStdString(place.source)}, {"line", static_cast<qint64>(place.line)}}
            : QJsonObject{{"trigger_id", QString::number(place.triggerId)}, {"function", QString::fromStdString(place.function)}});
    }
    const auto more = [&](std::size_t count) { return count > static_cast<std::size_t>(limit); };
    const auto possibleCount = assessment.objectReferences.possible.size() + assessment.untypedGuiReferences.size() + assessment.scriptHintCount;
    return {{"reasons", reasons}, {"definite_references", definite}, {"possible_references", possible}, {"coverage", coverage},
        {"definite_count", QString::number(assessment.objectReferences.definite.size())},
        {"possible_count", QString::number(possibleCount)}, {"coverage_count", QString::number(assessment.coverage.size())},
        {"truncated", more(assessment.objectReferences.definite.size()) || more(possibleCount) || more(assessment.coverage.size())
            || more(assessment.computedIdCount)},
        {"dynamic_value_count", QString::number(assessment.computedIdCount)}, {"computed_ids", computed}, {"complete", false}};
}
// 删一个或一批：逐个查引用。有一个不能删就整批不删，说出是哪几个、为什么；都没有问题时只差作者点头。这里从不真的删。
constexpr int kDeletionsAtOnce = 32;
QJsonObject DeletionRefusal(const QJsonObject& arguments, ObjectType type, const ObjectCommandContext& context, const ObjectToolHost& host) {
    if (!host.audit) return Failure("OBJECT_DELETE_AUDIT_UNAVAILABLE", "未接通工程引用审计，删除被拒绝。");
    const auto many = arguments.value("ids").toArray();
    if (arguments.contains("id") != many.isEmpty())
        return Failure("OBJECT_ARGUMENT_REQUIRED", "id 和 ids 写一个：删一个写 id，一次删几个写 ids。");
    if (many.size() > kDeletionsAtOnce)
        return Failure("OBJECT_DELETE_TOO_MANY", "一次最多删 " + std::to_string(kDeletionsAtOnce) + " 个，作者才看得过来；分几次来。");
    std::vector<ObjectKey> subjects;
    for (const auto& id : many.isEmpty() ? QJsonArray{arguments.value("id")} : many)
        if (const ObjectKey key{type, id.toString().toStdString()}; std::ranges::find(subjects, key) == subjects.end()) subjects.push_back(key);
    std::vector<ObjectDeletionAssessment> audited;
    Status blocked, undecided;
    QJsonArray reports;
    for (const auto& subject : subjects) {
        auto assessment = host.audit(subject, subjects);
        const auto plan = PlanObjectDeletion(context, subject.rawcode, assessment);
        const bool asks = !plan.diagnostics.empty() && plan.diagnostics.front().code == kObjectDeletionNeedsAuthor;
        auto& list = asks ? undecided : blocked;
        list.diagnostics.insert(list.diagnostics.end(), plan.diagnostics.begin(), plan.diagnostics.end());
        auto report = AuditJson(assessment, std::max<qsizetype>(8, 128 / static_cast<qsizetype>(subjects.size())));
        report.insert("id", QString::fromStdString(subject.rawcode));
        reports.append(report);
        audited.push_back(std::move(assessment));
    }
    auto failed = Failure(blocked.diagnostics.empty() ? undecided : blocked);
    if (many.isEmpty()) failed.insert("reference_audit", reports.first());
    else failed.insert("reference_audits", reports);
    if (blocked.diagnostics.empty() && host.needsAuthor) host.needsAuthor(std::move(audited));
    return failed;
}
QJsonObject ChangesJson(const ObjectCommandPlan& plan, const ObjectCommandContext& context) {
    QJsonArray items;
    auto beforeContext = context; beforeContext.document = &plan.before;
    auto afterContext = context; afterContext.document = &plan.after;
    const auto beforeFields = ReadObjectFields(beforeContext, plan.subject.rawcode);
    const auto afterFields = ReadObjectFields(afterContext, plan.subject.rawcode);
    const auto valueAt = [&](const auto& fields, const ModificationKey& key, const std::optional<Value>& fallback) {
        if (fields.Succeeded()) for (const auto& row : *fields.value)
            if (row.key == key && row.value) return ObjectValueJson(*row.value, row.definition);
        return fallback ? ObjectValueJson(*fallback) : QJsonValue(QJsonValue::Null);
    };
    const auto objectAt = [&](const ObjectCommandContext& current, const auto& fields) -> QJsonValue {
        const auto* record = current.document ? current.document->FindObject(plan.subject) : nullptr;
        const auto* standard = current.standard ? current.standard->Find(plan.subject.type, plan.subject.rawcode) : nullptr;
        if (!record && !standard) return QJsonValue(QJsonValue::Null);
        QJsonArray values;
        if (fields.Succeeded()) for (const auto& field : *fields.value) {
            if (values.size() == 128) break;
            values.append(FieldJson(field));
        }
        return QJsonObject{{"id", QString::fromStdString(plan.subject.rawcode)},
            {"parent_id", record && record->parentRawcode ? QJsonValue(QString::fromStdString(*record->parentRawcode)) : QJsonValue(QJsonValue::Null)},
            {"fields", values}, {"total", fields.Succeeded() ? static_cast<qint64>(fields.value->size()) : 0},
            {"truncated", fields.Succeeded() && fields.value->size() > 128}};
    };
    for (const auto& change : plan.changes.changes) {
        const ObjectFieldDefinition* definition = nullptr;
        if (change.modification) {
            const auto match = ResolveObjectField(afterContext, change.object.rawcode, change.modification->fieldId,
                change.modification->level, change.modification->variation);
            if (match.Succeeded()) definition = match.value->definition;
        }
        QJsonObject item{{"kind", "object"}, {"object_id", QString::fromStdString(change.object.rawcode)},
            {"object_kind", QString::fromUtf8(ToString(change.object.type))},
            {"title", QString::fromStdString(change.object.rawcode)}, {"target", QString::fromStdString(change.object.rawcode)},
            {"before", change.before ? ObjectValueJson(*change.before, definition) : QJsonValue(QJsonValue::Null)},
            {"after", change.after ? ObjectValueJson(*change.after, definition) : QJsonValue(QJsonValue::Null)}};
        if (change.modification) {
            item.insert("field", QString::fromStdString(change.modification->fieldId));
            const auto address = ResolveObjectField(afterContext, change.object.rawcode, change.modification->fieldId,
                change.modification->level, change.modification->variation);
            const auto& key = address.Succeeded() ? address.value->modification : *change.modification;
            item.insert("before", valueAt(beforeFields, key, change.before));
            item.insert("after", valueAt(afterFields, key, change.after));
            if (key.level && *key.level > 0) item.insert("level", static_cast<qint64>(*key.level));
            if (key.variation && *key.variation > 0) item.insert("variation", static_cast<qint64>(*key.variation));
        } else {
            item.insert("before", objectAt(beforeContext, beforeFields));
            item.insert("after", objectAt(afterContext, afterFields));
        }
        items.append(item);
    }
    return {{"objects", plan.changes.Empty() ? 0 : 1}, {"items", items}};
}
} // namespace

QJsonValue ObjectValueJson(const ObjectData::Value& value, const ObjectData::ObjectFieldDefinition* definition) {
    if (definition && (definition->valueType == "bool" || definition->valueType == "boolean"))
        if (const auto* integer = std::get_if<std::int32_t>(&value)) return *integer != 0;
    if (definition && definition->isList) if (const auto* text = std::get_if<std::string>(&value)) {
        QJsonArray result;
        if (text->empty() || *text == "_") return result;
        for (const auto& part : QString::fromStdString(*text).split(',')) result.append(part);
        return result;
    }
    return std::visit([](const auto& item) -> QJsonValue {
        using T = std::decay_t<decltype(item)>;
        if constexpr (std::is_same_v<T, std::int32_t> || std::is_same_v<T, float> || std::is_same_v<T, bool>) return item;
        else if constexpr (std::is_same_v<T, std::string>) return QString::fromStdString(item);
        else if constexpr (std::is_same_v<T, RawcodeListValue>) {
            QJsonArray result; for (const auto& id : item.values) result.append(QString::fromStdString(id)); return result;
        } else if constexpr (std::is_same_v<T, UnknownBytesValue>) return QJsonObject{{"opaque", true}, {"bytes", QString::number(item.bytes.size())}};
        else return QString::fromStdString(item.value);
    }, value);
}

std::vector<ToolDefinition> ObjectToolDefinitions() {
    const auto kind = QJsonObject{{"type", "string"}, {"enum", QJsonArray{"unit", "item", "ability", "buff", "destructable", "doodad", "upgrade"}}};
    auto properties = QJsonObject{{"kind", kind}, {"project_identity", String()},
        {"expected_revision", QJsonObject{{"type", "string"}}}, {"page", Page()}};
    std::vector<ToolDefinition> result;
    const auto add = [&](const char* name, const char* description, QJsonObject fields, QJsonArray required, ToolPermission permission) {
        ToolDefinition tool;
        tool.name = QString::fromUtf8(name); tool.description = QString::fromUtf8(description);
        tool.inputSchema = BasicSchema(std::move(fields), std::move(required));
        tool.permission = permission; tool.maxResponseBytes = 1024 * 1024;
        result.push_back(std::move(tool));
    };
    auto list = properties;
    list.insert("scope", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"standard", "custom", "all"}}, {"default", "all"}});
    list.insert("query", QJsonObject{{"type", "string"}, {"maxLength", 256}});
    add("objects_list", "分页读取七类物编的 id、名称、来源及父对象；page.limit 上限128。name 是物体自己的名字，display_name 是编辑器里显示的："
        "战役英雄用专名，同名的带区分用的后缀，如“水元素 (等级 1)”；跟作者说到某个物体时用 display_name，query 两个都查。返回当前 project_identity/revision供后续修改使用。",
        list, {"kind"}, ToolPermission::Query);
    auto get = properties; get.insert("id", Id());
    get.insert("fields", QJsonObject{{"type", "array"}, {"maxItems", 128}, {"items", String()}});
    const auto unset = QJsonObject{{"type", "boolean"}, {"default", false},
        {"description", "原版和地图里都没有写值的字段也列出来，像步兵的投射物图像；objects_get 里它们的 value_source 是 unset。fields 点了名的不用带"}};
    get.insert("include_unset", unset);
    add("objects_get", "读取对象当前值、继承默认值、中文字段名、原始键、类型和覆盖状态。fields可筛选原生四字节键或LNI键，字段结果有界分页。"
        "值是字符串表引用（TRIGSTR_）时，display_value 是原文，颜色代码和换行都照原样。",
        get, {"kind", "id"}, ToolPermission::Query);
    auto set = properties; set.remove("page"); set.insert("id", Id());
    set.insert("changes", QJsonObject{{"type", "array"}, {"minItems", 1}, {"maxItems", 128},
        {"items", BasicSchema({{"field", String()}, {"level", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 1024}}},
            {"variation", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 1024}}}, {"value", QJsonObject{}},
            {"allow_out_of_range", QJsonObject{{"type", "boolean"}, {"description", "只对这一项放行，意思同外层的"}}}},
            {"field", "value"})}});
    const auto beyond = QJsonObject{{"type", "boolean"}, {"default", false},
        {"description", "作者明确要范围以外的数值（如 -10 的生命回复）时为 true；数量一类的字段填负数可能让游戏崩溃，看 objects_get 的 negative_value。"
            "藏图标的写法（按钮位置 X 填 0、Y 填 -11，两个一起写）不用带"}};
    set.insert("allow_out_of_range", beyond);
    add("objects_set_fields", "原子修改1..128个字段并进入共用事务/撤销栈。数值按类型/范围校验，布尔用true/false，列表用有序字符串数组，引用必须实际存在。返回前后值和新修订，不保存。"
        "只改作者要的字段；改写文字前先读原文，沿用它的颜色代码（|cffRRGGBB…|r）和换行（|n）。返回里有 notes 时照着处理。",
        set, {"kind", "id", "changes", "project_identity", "expected_revision"}, ToolPermission::Edit);
    auto create = properties; create.remove("page"); create.insert("base_id", Id()); create.insert("new_id", Id()); create.insert("name", String());
    add("objects_create", "复制已有标准或自定义对象；new_id省略时分配不冲突的四字节id，name写进物体的名字（科技每一级各有一个名字，这里只写第1级，其余用objects_set_fields）。创建也必须绑定修订，进入原事务/撤销栈，不保存。",
        create, {"kind", "base_id", "project_identity", "expected_revision"}, ToolPermission::Edit);
    auto remove = properties; remove.remove("page"); remove.insert("id", Id());
    remove.insert("ids", QJsonObject{{"type", "array"}, {"maxItems", kDeletionsAtOnce}, {"items", Id()}, {"description", "一次删几个同类的对象，和 id 写一个"}});
    add("objects_delete", "删除自定义对象。先查还有没有地方在用：确定在用的不删，返回都在哪里，先改掉那些地方。没有确定的引用时，"
        "编辑器弹出窗口，把可能在用的地方列给作者，作者点了“删除”才删，返回 deleted；作者没同意就到此为止，不要再试。"
        "要删几个就一次写进 ids，作者只用点一次。插件和外部程序调用时不弹窗，只返回查到的，要删就请作者在物体编辑器里选中它，看过引用后自己确认。",
        remove, {"kind", "project_identity", "expected_revision"}, ToolPermission::Edit);
    auto text = properties; text.remove("page"); text.remove("expected_revision"); text.remove("project_identity");
    text.insert("id", Id()); text.insert("all", QJsonObject{{"type", "boolean"}, {"default", false}});
    text.insert("fields", QJsonObject{{"type", "array"}, {"maxItems", 128}, {"items", String()}});
    text.insert("include_unset", unset);
    add("objects_text", "把对象字段读成紧凑文本，一行一个：显示名 (字段[:等级]) = 值  // 引用对象名；装饰物冒号后面是第几种变化。默认只列已覆盖的字段，all=true 列全部有值的；fields 点了名的都列。改几行后交给 objects_apply_text。",
        text, {"kind", "id"}, ToolPermission::Query);
    auto applyText = properties; applyText.remove("page"); applyText.insert("id", Id());
    applyText.insert("text", QJsonObject{{"type", "string"}, {"minLength", 1}, {"maxLength", 262144}});
    applyText.insert("allow_out_of_range", beyond);
    add("objects_apply_text", "按 objects_text 的写法修改字段：只写要改的行，括号里的字段键决定改哪一项，显示名和 // 注释忽略。值写数字、\"文本\"、'A000'、true/false 或 ['A000','A001']。1..128 行整批校验、整批生效，错误带行号；进入撤销栈，不保存。"
        "只写作者要改的字段；改写文字时沿用原文的颜色代码（|cffRRGGBB…|r）和换行（|n）。返回里有 notes 时照着处理。",
        applyText, {"kind", "id", "text", "project_identity", "expected_revision"}, ToolPermission::Edit);
    auto options = properties; options.insert("field", String()); options.insert("id", Id());
    add("objects_field_options", "分页查询字段真实枚举或可选引用对象。受对象/技能限制的字段可提供id；不会要求猜rawcode。布尔返回真/假，列表选项仅为条目。",
        options, {"kind", "field"}, ToolPermission::Query);
    return result;
}

QJsonObject InvokeObjectTool(const QString& name, const QJsonObject& arguments, const ObjectToolHost& host) {
    if (!host.identity || !host.context) return Failure("OBJECT_HOST_UNAVAILABLE", "物编宿主上下文未接通。");
    const auto definitions = ObjectToolDefinitions();
    const auto definition = std::find_if(definitions.begin(), definitions.end(), [&](const ToolDefinition& tool) { return tool.name == name; });
    if (definition == definitions.end()) return Failure("OBJECT_OPERATION_UNSUPPORTED", "没有此物编工具。");
    const auto properties = definition->inputSchema.value("properties").toObject();
    for (const auto& required : definition->inputSchema.value("required").toArray())
        if (!arguments.contains(required.toString())) return Failure("OBJECT_ARGUMENT_REQUIRED", "缺少参数：" + required.toString().toStdString());
    for (auto it = arguments.begin(); it != arguments.end(); ++it) {
        if (!properties.contains(it.key())) return Failure("OBJECT_ARGUMENT_UNKNOWN", "未知参数：" + it.key().toStdString());
        const auto type = properties.value(it.key()).toObject().value("type").toString();
        if ((type == "string" && !it.value().isString()) || (type == "array" && !it.value().isArray()) ||
            (type == "object" && !it.value().isObject()) || (type == "boolean" && !it.value().isBool()))
            return Failure("OBJECT_ARGUMENT_TYPE", "参数类型不符：" + it.key().toStdString());
    }
    const auto type = Kind(arguments.value("kind").toString());
    if (!type) return Failure("OBJECT_KIND_INVALID", "kind 必须是七类物编之一。");
    const bool write = name == "objects_set_fields" || name == "objects_apply_text" || name == "objects_create" || name == "objects_delete";
    const auto identity = host.identity();
    if (write || arguments.contains("expected_revision") || arguments.contains("project_identity")) {
        if (!arguments.value("project_identity").isString() || !arguments.value("expected_revision").isString() ||
            arguments.value("project_identity") != identity.value("project_identity") || arguments.value("expected_revision") != identity.value("revision"))
            return Failure("OBJECT_REVISION_CONFLICT", "地图身份或修订已变化；重新查询物编后再操作。");
    }
    const auto context = host.context(*type);
    if (!context.Succeeded()) return Failure(context);
    const auto page = DecodePage(arguments);
    if (!page.Succeeded()) return Failure(page);
    const auto finish = [&](QJsonObject result) {
        const auto current = host.identity();
        result.insert("project_identity", current.value("project_identity"));
        result.insert("revision", current.value("revision"));
        for (const auto* key : {"transaction_id", "transaction_revision", "transaction_active"})
            if (current.contains(key)) result.insert(key, current.value(key));
        result.insert("kind", QString::fromUtf8(ToString(*type)));
        return result;
    };
    if (name == "objects_list") {
        const auto scope = arguments.value("scope").toString("all");
        if (scope != "standard" && scope != "custom" && scope != "all") return Failure("OBJECT_SCOPE_INVALID", "scope须为standard/custom/all。");
        auto rows = ListObjects(*context.value, scope == "standard" ? ObjectListScope::Standard : scope == "custom" ? ObjectListScope::Custom : ObjectListScope::All);
        if (!rows.Succeeded()) return Failure(rows);
        const auto query = arguments.value("query").toString();
        if (query.size() > 256) return Failure("OBJECT_QUERY_BUDGET", "query最多256字符。");
        QJsonArray items; qint64 total = 0;
        for (const auto& row : *rows.value) {
            if (!QString::fromStdString(row.key.rawcode).contains(query, Qt::CaseInsensitive) &&
                !QString::fromStdString(row.name).contains(query, Qt::CaseInsensitive) &&
                !QString::fromStdString(row.nameResolution.displayName).contains(query, Qt::CaseInsensitive)) continue;
            if (total >= page.value->offset && items.size() < page.value->limit) items.append(QJsonObject{
                {"id", QString::fromStdString(row.key.rawcode)}, {"stable_id", QString::number(row.stableId)},
                {"name", QString::fromStdString(row.name)}, {"display_name", QString::fromStdString(row.nameResolution.displayName)},
                {"raw_value", QString::fromStdString(row.nameResolution.rawValue)},
                {"name_state", QString::fromUtf8(NameResolutionStateName(row.nameResolution.state))},
                {"name_reason", QString::fromStdString(row.nameResolution.reason)},
                {"name_reference", QString::fromStdString(row.nameResolution.reference)},
                {"icon_path", QString::fromStdString(row.nameResolution.iconPath)}, {"source", QString::fromStdString(row.source)},
                {"parent_id", row.parent ? QJsonValue(QString::fromStdString(*row.parent)) : QJsonValue(QJsonValue::Null)}});
            ++total;
        }
        return finish({{"ok", true}, {"items", items}, {"total", total}, {"offset", page.value->offset}, {"limit", page.value->limit},
            {"truncated", total > static_cast<qint64>(page.value->offset) + items.size()}});
    }
    if (name == "objects_get") {
        auto fields = ReadObjectFields(*context.value, arguments.value("id").toString().toStdString());
        if (!fields.Succeeded()) return Failure(fields);
        const auto filter = arguments.value("fields").toArray();
        if (const auto invalid = FieldFilterError(filter)) return *invalid;
        QJsonArray items; qint64 total = 0;
        for (const auto& row : SelectFields(*context.value, arguments.value("id").toString().toStdString(), *fields.value, filter,
                arguments.value("include_unset").toBool())) {
            if (total >= page.value->offset && items.size() < page.value->limit) {
                auto item = FieldJson(row);
                if (row.value) {
                    const auto raw = ValueToDisplayString(*row.value);
                    const auto resolved = ResolveName(FormattedStrings(*context.value), raw);
                    item.insert("raw_value", QString::fromStdString(raw));
                    item.insert("display_value", QString::fromStdString(resolved.displayName));
                    item.insert("value_name_state", QString::fromStdString(std::string(NameResolutionStateName(resolved.state))));
                    item.insert("value_name_reason", QString::fromStdString(resolved.reason));
                }
                items.append(item);
            }
            ++total;
        }
        QJsonObject read{{"ok", true}, {"id", arguments.value("id")}, {"fields", items}, {"total", total},
            {"offset", page.value->offset}, {"limit", page.value->limit}, {"truncated", total > page.value->offset + items.size()}};
        if (const auto tip = host.tip ? host.tip({*type, arguments.value("id").toString().toStdString()}) : std::string{}; !tip.empty())
            read.insert("ydwe_tip", QString::fromStdString(tip));
        return finish(std::move(read));
    }
    if (name == "objects_text") {
        const auto id = arguments.value("id").toString().toStdString();
        auto fields = ReadObjectFields(*context.value, id);
        if (!fields.Succeeded()) return Failure(fields);
        const auto filter = arguments.value("fields").toArray();
        if (const auto invalid = FieldFilterError(filter)) return *invalid;
        const auto rows = SelectFields(*context.value, id, *fields.value, filter, arguments.value("include_unset").toBool());
        // 行尾注释：引用字段写出对象名；字符串表引用写出原文（带颜色代码和换行，可以直接拿来改）。
        std::map<ObjectType, std::map<std::string, std::string>> objectNames;
        const auto names = FormattedStrings(*context.value);
        const auto namer = [&](const ObjectFieldRow& row, const std::string& raw) -> std::string {
            if (row.definition && !row.definition->referenceTypes.empty()) {
                std::string out;
                for (std::size_t start = 0; start <= raw.size();) {
                    const auto comma = raw.find(',', start);
                    const auto item = raw.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
                    start = comma == std::string::npos ? raw.size() + 1 : comma + 1;
                    for (const auto targetType : row.definition->referenceTypes) {
                        auto [cache, fresh] = objectNames.try_emplace(targetType);
                        if (fresh) if (const auto target = host.context(targetType); target.Succeeded())
                            if (const auto listed = ListObjects(*target.value, ObjectListScope::All); listed.Succeeded())
                                for (const auto& object : *listed.value) cache->second.emplace(object.key.rawcode, object.nameResolution.displayName);
                        if (const auto found = cache->second.find(item); found != cache->second.end() && !found->second.empty()) {
                            out += (out.empty() ? "" : "、") + found->second;
                            break;
                        }
                    }
                }
                return out;
            }
            const auto resolved = ResolveName(names, raw);
            return resolved.state == NameResolutionState::Resolved && resolved.displayName != raw ? QuotedFieldText(resolved.displayName) : std::string{};
        };
        ObjectFieldTextOptions options;
        options.all = arguments.value("all").toBool() || arguments.value("include_unset").toBool() || !filter.isEmpty();
        auto rendered = RenderObjectFieldText(rows, options, namer);
        if (!rendered.Succeeded()) return Failure(rendered);
        return finish({{"ok", true}, {"id", arguments.value("id")}, {"text", QString::fromStdString(*rendered.value)},
            {"all", options.all}});
    }
    if (name == "objects_field_options") {
        const auto fieldName = arguments.value("field").toString().toStdString();
        const ObjectFieldDefinition* field = nullptr;
        if (arguments.contains("id")) {
            const auto match = ResolveObjectField(*context.value, arguments.value("id").toString().toStdString(), fieldName);
            if (!match.Succeeded()) return Failure(match);
            field = match.value->definition;
        } else {
            field = context.value->schema ? context.value->schema->FindNative(*type, fieldName) : nullptr;
            if (!field && context.value->schema) {
                const auto match = context.value->schema->MatchSourceField(*type, fieldName);
                if (match.safeToEdit) field = match.definition;
            }
        }
        if (!field) return Failure("OBJECT_FIELD_UNSUPPORTED", "字段定义不明确；提供实际对象id或从objects_get取得field。");
        if (!field->nativeValueType) return Failure("OBJECT_FIELD_TYPE_UNSUPPORTED", "字段存储类型未确认，不能提供可写的自由值选项。");
        if (!arguments.contains("id") && (!field->useSpecific.empty() || !field->notSpecific.empty()))
            return Failure("OBJECT_FIELD_CONTEXT_REQUIRED", "此字段受实际对象类型限制；请提供id以检查适用性。");
        QJsonArray options;
        const bool boolean = field->valueType == "bool" || field->valueType == "boolean";
        if (boolean) {
            options.append(QJsonObject{{"value", true}, {"name", "真"}}); options.append(QJsonObject{{"value", false}, {"name", "假"}});
        }
        if (!boolean) for (const auto& choice : field->choices) {
            QJsonValue value(QString::fromStdString(choice.value));
            if (field->nativeValueType == NativeValueType::Int32) {
                bool ok = false; const auto number = QString::fromStdString(choice.value).toInt(&ok); if (ok) value = number;
            }
            options.append(QJsonObject{{"value", value}, {"name", QString::fromStdString(choice.displayName)}});
        }
        for (const auto targetType : field->referenceTypes) {
            auto target = host.context(targetType);
            if (!target.Succeeded()) return Failure(target);
            const auto rows = ListObjects(*target.value, ObjectListScope::All);
            if (!rows.Succeeded()) return Failure(rows);
            for (const auto& row : *rows.value) options.append(QJsonObject{{"value", QString::fromStdString(row.key.rawcode)},
                {"id", QString::fromStdString(row.key.rawcode)}, {"kind", QString::fromUtf8(ToString(targetType))},
                {"name", QString::fromStdString(row.nameResolution.displayName)}, {"source", QString::fromStdString(row.source)}});
        }
        QJsonArray items;
        for (qsizetype i = page.value->offset; i < options.size() && items.size() < page.value->limit; ++i) items.append(options[i]);
        return finish({{"ok", true}, {"field", QString::fromStdString(field->fieldId)}, {"ordered_list", field->isList},
            {"items", items}, {"total", options.size()}, {"offset", page.value->offset}, {"limit", page.value->limit},
            {"truncated", options.size() > page.value->offset + items.size()},
            {"free_value", options.isEmpty() && field->referenceTypes.empty() && field->choices.empty() && !boolean}});
    }
    if (!write || !host.commit) return Failure("OBJECT_OPERATION_UNSUPPORTED", "当前宿主没有此物编编辑操作。");
    Result<ObjectCommandPlan> plan;
    const bool beyondLimits = arguments.value("allow_out_of_range").toBool(false);
    if (name == "objects_set_fields") {
        const auto requested = arguments.value("changes").toArray();
        if (requested.isEmpty() || requested.size() > 128) return Failure("OBJECT_CHANGE_BUDGET", "一批需要1..128项。");
        std::vector<ObjectFieldChange> changes;
        for (const auto& value : requested) {
            if (!value.isObject()) return Failure("OBJECT_CHANGE_INVALID", "每项须为field/level/value对象。");
            const auto change = value.toObject();
            for (auto it = change.begin(); it != change.end(); ++it)
                if (it.key() != "field" && it.key() != "level" && it.key() != "variation" && it.key() != "value" && it.key() != "allow_out_of_range")
                    return Failure("OBJECT_CHANGE_INVALID", "字段修改含未知参数：" + it.key().toStdString());
            if (!change.value("field").isString() || !change.contains("value"))
                return Failure("OBJECT_CHANGE_INVALID", "字段修改必须提供字符串field和value。");
            if (change.contains("allow_out_of_range") && !change.value("allow_out_of_range").isBool())
                return Failure("OBJECT_CHANGE_INVALID", "allow_out_of_range 需要 true/false。");
            auto decoded = DecodeValue(change.value("value"));
            if (!decoded.Succeeded()) return Failure(decoded);
            ObjectFieldChange row{change.value("field").toString().toStdString(), {}, {}, std::move(*decoded.value)};
            for (const auto& key : {"level", "variation"}) if (change.contains(key)) {
                const auto index = ParseInt32(change, key);
                if (!index.Succeeded()) return Failure(index);
                if (*index.value < 1 || *index.value > 1024) return Failure("OBJECT_FIELD_ADDRESS_INVALID", "等级/变化需1..1024。");
                if (std::string_view(key) == "level") row.level = static_cast<std::uint32_t>(*index.value);
                else row.variation = static_cast<std::uint32_t>(*index.value);
            }
            row.beyondLimits = beyondLimits || change.value("allow_out_of_range").toBool();
            changes.push_back(std::move(row));
        }
        plan = PlanObjectFieldChanges(*context.value, arguments.value("id").toString().toStdString(), changes);
    } else if (name == "objects_apply_text") {
        const auto id = arguments.value("id").toString().toStdString();
        auto parsed = ParseObjectFieldText(arguments.value("text").toString().toStdString(), *type);
        if (!parsed.Succeeded()) return Failure(parsed);
        std::vector<ObjectFieldChange> changes;
        for (auto& row : *parsed.value) {
            row.change.beyondLimits = beyondLimits;
            changes.push_back(row.change);
        }
        plan = PlanObjectFieldChanges(*context.value, id, changes);
        // 整批失败时逐行复核，把问题落到行号上；仍整批拒绝。
        if (!plan.Succeeded() && changes.size() > 1) {
            const auto fieldOf = [&](const ObjectFieldChange& change) {
                const auto match = ResolveObjectField(*context.value, id, change.field, change.level, change.variation);
                return match.Succeeded() ? match.value->definition : nullptr;
            };
            std::vector<Diagnostic> located;
            for (const auto& row : *parsed.value) {
                auto single = PlanObjectFieldChanges(*context.value, id, std::span(&row.change, 1));
                // 按钮位置要 X、Y 一起看：单独一行不成立时，带上这一批里的另一半再看。
                if (const auto* own = single.Succeeded() ? nullptr : fieldOf(row.change); own && ButtonOf(*own)) {
                    std::vector<ObjectFieldChange> both{row.change};
                    for (const auto& other : changes)
                        if (const auto* half = fieldOf(other); half && half != own && ButtonOf(*half) == ButtonOf(*own)) both.push_back(other);
                    if (both.size() > 1) single = PlanObjectFieldChanges(*context.value, id, both);
                }
                for (auto diagnostic : single.diagnostics) if (diagnostic.severity == DiagnosticSeverity::Error) {
                    diagnostic.message = "第 " + std::to_string(row.line) + " 行：" + diagnostic.message;
                    located.push_back(std::move(diagnostic));
                }
            }
            if (!located.empty()) plan.diagnostics = std::move(located);
        } else if (!plan.Succeeded()) {
            for (auto& diagnostic : plan.diagnostics)
                diagnostic.message = "第 " + std::to_string(parsed.value->front().line) + " 行：" + diagnostic.message;
        }
    } else if (name == "objects_create") {
        plan = PlanObjectCreation(*context.value, arguments.value("base_id").toString().toStdString(),
            arguments.contains("new_id") ? std::optional{arguments.value("new_id").toString().toStdString()} : std::nullopt,
            arguments.contains("name") ? std::optional{arguments.value("name").toString().toStdString()} : std::nullopt);
    } else return DeletionRefusal(arguments, *type, *context.value, host);
    if (!plan.Succeeded()) return Failure(plan);
    const auto changes = ChangesJson(*plan.value, *context.value);
    const auto latest = host.identity();
    if (latest.value("project_identity") != identity.value("project_identity") || latest.value("revision") != identity.value("revision"))
        return Failure("OBJECT_REVISION_CONFLICT", "物编校验期间地图身份或修订变化；整批未发布。");
    if (plan.value->HasChanges()) {
        const auto committed = host.commit(*plan.value);
        if (!committed.Succeeded()) return Failure(committed);
    }
    QJsonObject written{{"ok", true}, {"id", QString::fromStdString(plan.value->subject.rawcode)},
        {"stable_id", QString::number(MakeObjectStableId(plan.value->subject))}, {"changed", plan.value->HasChanges()},
        {"saved", false}, {"changes", changes}};
    if (const auto notes = EditNotes(*plan.value, *context.value); !notes.isEmpty()) written.insert("notes", notes);
    return finish(std::move(written));
}

} // namespace War3Map::Mcp
