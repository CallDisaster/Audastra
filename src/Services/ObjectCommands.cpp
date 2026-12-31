#include "War3MapCore/Services/ObjectCommands.h"
#include "War3MapCore/ObjectData/LevelCount.h"
#include "War3MapCore/ObjectData/NewObjectRules.h"
#include "War3MapCore/ObjectData/SkinFieldOverlay.h"
#include "War3MapCore/ObjectData/UnsetFields.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <tuple>
#include <type_traits>

namespace War3Map::Services {
namespace {
using namespace ObjectData;

template<class T, class U> Result<T> CopyFailure(const Result<U>& source) {
    Result<T> result;
    result.diagnostics = source.diagnostics;
    return result;
}
template<class T> Result<T> CopyFailure(const Status& source) {
    Result<T> result;
    result.diagnostics = source.diagnostics;
    return result;
}
template<class T> Result<T> Fail(const char* code, std::string message) {
    return Result<T>::Failure("Object.Commands", code, std::move(message));
}
bool ValidId(std::string_view value) {
    return value.size() == 4 && std::all_of(value.begin(), value.end(), [](unsigned char c) {
        return c >= 0x20 && c <= 0x7e;
    });
}
std::string Lower(std::string_view value) {
    std::string result(value);
    for (auto& c : result) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return result;
}
std::vector<std::string> Components(std::string_view input) {
    std::vector<std::string> result;
    std::string token;
    bool quoted = false;
    for (std::size_t i = 0; i < input.size(); ++i) {
        const char c = input[i];
        if (c == '"') {
            if (quoted && i + 1 < input.size() && input[i + 1] == '"') { token += c; ++i; }
            else quoted = !quoted;
        } else if (c == ',' && !quoted) {
            result.push_back(std::move(token)); token.clear();
        } else token += c;
    }
    if (quoted) return {};
    result.push_back(std::move(token));
    return result;
}
struct Chain {
    std::vector<const ObjectRecord*> records; // 当前对象到远父
    const StandardObjectEntry* base = nullptr;
    ObjectFieldContext field;
};
Result<Chain> Inheritance(const ObjectCommandContext& context, const std::string& id, bool requireSchema = true) {
    if (!ValidId(id)) return Fail<Chain>("OBJECT_ID_INVALID", "对象 id 必须是四字节可打印 ASCII。");
    if (!context.standard || (requireSchema && !context.schema))
        return Fail<Chain>("OBJECT_METADATA_UNAVAILABLE", "尚未加载同一来源的标准物编和字段元数据，不能猜测字段。");
    Chain result;
    std::set<std::string> seen;
    std::string current = id;
    for (std::size_t depth = 0; depth < 128; ++depth) {
        if (!seen.insert(current).second)
            return Fail<Chain>("OBJECT_PARENT_CYCLE", "物编父链存在循环：" + current);
        const auto* record = context.document ? context.document->FindObject({context.type, current}) : nullptr;
        // 经父链到达的原版对象地图修改不继承（见 IsStandardObjectOverride）。
        if (record && depth > 0 && IsStandardObjectOverride(*record)) record = nullptr;
        if (record) result.records.push_back(record);
        if (record && record->parentRawcode) { current = *record->parentRawcode; continue; }
        result.base = context.standard->Find(context.type, current);
        if (!result.base)
            return Fail<Chain>("OBJECT_BASE_UNAVAILABLE", "对象或其标准父对象不存在：" + current);
        result.field = FieldContextOf({context.type, id}, *result.base, result.records);
        return Result<Chain>::Success(std::move(result));
    }
    return Fail<Chain>("OBJECT_PARENT_BUDGET", "对象父链超过 128 层，未修改。");
}
void SortByAddress(std::vector<ObjectFieldRow>& rows) {
    std::sort(rows.begin(), rows.end(), [](const ObjectFieldRow& a, const ObjectFieldRow& b) {
        return std::tie(a.key.fieldId, a.key.level, a.key.dataIndex, a.key.variation) <
            std::tie(b.key.fieldId, b.key.level, b.key.dataIndex, b.key.variation);
    });
}
// 老图里不写等级的那一条管着每一级：没有单独写过的各级显示它的值。
void SpreadOverLevels(ObjectType type, std::span<const ObjectFieldRow> written, std::span<ObjectFieldRow> rows) {
    for (const auto& all : written) if (CoversEveryLevel(type, all.key))
        for (auto& row : rows) if (row.key.fieldId == all.key.fieldId && !row.overridden) {
            row.value = all.value;
            row.valueSource = all.valueSource;
        }
}
ObjectFieldMatch MatchModification(const ObjectCommandContext& context, const Chain& chain,
    const ModificationKey& key) {
    auto match = context.schema->MatchNativeField(context.type, key, chain.field);
    if (!match.definition) {
        const auto index = key.level && *key.level > 0 ? std::optional<std::uint32_t>{*key.level - 1} : std::nullopt;
        match = context.schema->MatchSourceField(context.type, key.fieldId, chain.field, index);
    }
    return match;
}
Result<LniObjectDocument> EmptyOrCopy(const ObjectCommandContext& context) {
    if (context.document) {
        if (!context.document->IsStructurallySafe())
            return Fail<LniObjectDocument>("OBJECT_DOCUMENT_UNSAFE", "此类物编结构不安全，原文保持不变。");
        return Result<LniObjectDocument>::Success(*context.document);
    }
    const auto parsed = LniObjectCodec(context.type).Parse({});
    const auto* empty = parsed.Succeeded() ? dynamic_cast<LniObjectDocument*>(parsed.document.get()) : nullptr;
    if (!empty) return Fail<LniObjectDocument>("OBJECT_EMPTY_DOCUMENT_FAILED", "无法建立经典空物编文档。");
    return Result<LniObjectDocument>::Success(*empty);
}
Result<ObjectCommandPlan> Seal(ObjectCommandPlan plan) {
    LniObjectCodec codec(plan.subject.type);
    const auto valid = codec.Validate(plan.after);
    if (!valid.Succeeded()) return CopyFailure<ObjectCommandPlan>(valid);
    const auto encoded = codec.Serialize(plan.after);
    if (!encoded.Succeeded()) return CopyFailure<ObjectCommandPlan>(encoded);
    const auto parsed = codec.Parse(*encoded.value);
    const auto* decoded = parsed.Succeeded() ? dynamic_cast<LniObjectDocument*>(parsed.document.get()) : nullptr;
    if (!decoded || !DiffObjects(plan.after.Objects(), decoded->Objects()).Empty())
        return Fail<ObjectCommandPlan>("OBJECT_PLAN_ROUNDTRIP_FAILED", "修改后的物编未能无损回读，整批未发布。");
    plan.changes = DiffObjects(plan.before.Objects(), plan.after.Objects());
    return Result<ObjectCommandPlan>::Success(std::move(plan));
}
bool Exists(const ObjectCommandContext& context, ObjectType type, const std::string& id) {
    const auto* document = context.documents[static_cast<std::size_t>(type)];
    if (type == context.type && context.document) document = context.document;
    return (document && document->FindObject({type, id})) || (context.standard && context.standard->Find(type, id));
}
std::string FormatEnumChoicesHint(const ObjectFieldDefinition& field) {
    constexpr std::size_t kMaxListedChoices = 24;
    std::string out = field.canBeEmpty ? "；可选值（可留空 \"\"）：" : "；可选值：";
    const std::size_t limit = std::min(field.choices.size(), kMaxListedChoices);
    for (std::size_t i = 0; i < limit; ++i) {
        if (i > 0) out += "、";
        const auto& item = field.choices[i];
        out += item.value;
        if (!item.displayName.empty() && item.displayName != item.value) {
            out += "（";
            out += item.displayName;
            out += "）";
        }
    }
    if (field.choices.size() > kMaxListedChoices) {
        out += "……等共 " + std::to_string(field.choices.size()) + " 项，可用 objects_field_options 查询全部";
    }
    return out;
}
Result<Value> Normalize(const ObjectCommandContext& context, const ObjectFieldDefinition& field, const Value& input, FieldRange range) {
    if (!field.nativeValueType) return Fail<Value>("OBJECT_FIELD_TYPE_UNSUPPORTED", field.fieldId + " 的存储类型未确认。");
    const bool boolean = field.valueType == "bool" || field.valueType == "boolean";
    if (boolean && !std::holds_alternative<bool>(input))
        return Fail<Value>("OBJECT_BOOLEAN_REQUIRED", field.fieldId + " 需要 true/false。");
    std::string text;
    if (field.isList) {
        const auto* list = std::get_if<RawcodeListValue>(&input);
        if (!list) return Fail<Value>("OBJECT_ORDERED_LIST_REQUIRED", field.fieldId + " 需要有序字符串数组，不能用逗号文字代替。");
        if (list->values.size() > 256) return Fail<Value>("OBJECT_LIST_BUDGET", "一个字段最多提供 256 个有序条目。");
        for (const auto& value : list->values) {
            if (value.empty() || value.find_first_of(",\r\n") != std::string::npos || value.find('\0') != std::string::npos)
                return Fail<Value>("OBJECT_LIST_ITEM_INVALID", field.fieldId + " 的列表项为空或含分隔符。");
            if (!text.empty()) text += ',';
            text += value;
        }
    } else if (const auto* stringValue = std::get_if<std::string>(&input)) text = *stringValue;
    else if (const auto* rawcodeValue = std::get_if<RawcodeValue>(&input)) text = rawcodeValue->value;
    else if (const auto* enumValue = std::get_if<EnumValue>(&input)) text = enumValue->value;
    else if (const auto* pathValue = std::get_if<AssetPathValue>(&input)) text = pathValue->value;
    else if (const auto* localizedValue = std::get_if<LocalizedStringValue>(&input)) text = localizedValue->value;
    else if (std::holds_alternative<RawcodeListValue>(input))
        return Fail<Value>("OBJECT_SCALAR_REQUIRED", field.fieldId + " 不是列表字段。");
    else text = ValueToDisplayString(input);
    if (boolean) text = std::get<bool>(input) ? "1" : "0";
    if (text.size() > 65536 || text.find('\0') != std::string::npos || std::holds_alternative<UnknownBytesValue>(input))
        return Fail<Value>("OBJECT_VALUE_INVALID", field.fieldId + " 的值超出预算、含 NUL 或是未知字节。");
    if (!field.referenceTypes.empty()) {
        const auto values = field.isList ? std::get<RawcodeListValue>(input).values : std::vector<std::string>{text};
        for (const auto& id : values) {
            if ((id.empty() || id == "_") && field.canBeEmpty) continue;
            if (!ValidId(id) || std::none_of(field.referenceTypes.begin(), field.referenceTypes.end(),
                [&](ObjectType type) { return Exists(context, type, id); }))
                return Fail<Value>("OBJECT_REFERENCE_NOT_FOUND", field.fieldId + " 引用不存在或未确认的对象：" + id +
                    "；先用 objects_field_options 查询该字段可选对象。");
        }
    }
    if (!field.choices.empty()) {
        const auto values = field.isList ? std::get<RawcodeListValue>(input).values : std::vector<std::string>{text};
        for (const auto& choice : values) {
            if (choice.empty() && field.canBeEmpty) continue;
            if (std::none_of(field.choices.begin(), field.choices.end(), [&](const ObjectFieldChoice& item) { return item.value == choice; }))
                return Fail<Value>("OBJECT_ENUM_INVALID", field.fieldId + " 不接受选项：" + choice + FormatEnumChoicesHint(field));
        }
    }
    std::optional<double> numeric;
    Value value;
    if (boolean) { value = std::int32_t{std::get<bool>(input) ? 1 : 0}; numeric = std::get<bool>(input) ? 1.0 : 0.0; }
    else switch (*field.nativeValueType) {
    case NativeValueType::Int32: {
        const auto* integer = std::get_if<std::int32_t>(&input);
        if (!integer) return Fail<Value>("OBJECT_INTEGER_REQUIRED", field.fieldId + " 需要 int32 整数。");
        value = *integer; numeric = static_cast<double>(*integer); break;
    }
    case NativeValueType::Real:
    case NativeValueType::Unreal:
        if (const auto* real = std::get_if<float>(&input); real && std::isfinite(*real)) { value = *real; numeric = *real; }
        else if (const auto* integer = std::get_if<std::int32_t>(&input)) { value = static_cast<float>(*integer); numeric = static_cast<float>(*integer); }
        else return Fail<Value>("OBJECT_REAL_REQUIRED", field.fieldId + " 需要有限的 real 数值。");
        break;
    case NativeValueType::String:
        if (!field.isList && !std::holds_alternative<std::string>(input) && !std::holds_alternative<RawcodeValue>(input) &&
            !std::holds_alternative<EnumValue>(input) && !std::holds_alternative<AssetPathValue>(input) &&
            !std::holds_alternative<LocalizedStringValue>(input))
            return Fail<Value>("OBJECT_STRING_REQUIRED", field.fieldId + " 需要字符串。");
        value = std::move(text);
        break;
    }
    if (numeric) {
        const auto limits = LimitsOf(field, range);
        if (!limits) return Fail<Value>("OBJECT_RANGE_UNSUPPORTED", field.fieldId + " 的范围元数据无法确认：" + field.minimum + " / " + field.maximum);
        if (!limits->Contains(*numeric)) {
            std::string message = field.fieldId + " 的范围是 " + LimitsText(*limits) + "。";
            if (range == FieldRange::Listed) {
                message += "作者确实要范围以外的值时，带上 allow_out_of_range=true。";
                if (const auto tip = NegativeValueTip(field); *numeric < 0 && !tip.empty()) message += "注意：" + std::string(tip);
            }
            return Fail<Value>("OBJECT_VALUE_OUT_OF_RANGE", std::move(message));
        }
    }
    return Result<Value>::Success(std::move(value));
}
} // namespace

Status VerifyObjectWriteSource(const ObjectCommandContext& context, const std::string& id) {
    const auto chain = Inheritance(context, id, false);
    if (!chain.Succeeded()) return {chain.diagnostics};
    if (!chain.value->base->nativeOverridesSupported)
        return Status::Failure("Object.Commands", "OBJECT_CATALOG_READ_ONLY",
            "基础对象来自地图或战役 SLK/profile，当前只支持读取，尚未支持此来源的原生覆盖写回。");
    return Status::Ok();
}

Status VerifyObjectDocumentWriteSources(const ObjectCommandContext& context,
    const LniObjectDocument& before, const LniObjectDocument& after) {
    if (!context.standard) return Status::Failure("Object.Command", "OBJECT_METADATA_UNAVAILABLE", "没有当前有效物编目录，未授予文档写入资格。");
    std::set<std::string> changed;
    for (const auto& change : DiffObjects(before.Objects(), after.Objects()).changes) {
        if (change.object.type != context.type)
            return Status::Failure("Object.Command", "OBJECT_PLAN_SCOPE_MISMATCH", "物编文档差异包含其他类别，未授予写入资格。");
        changed.insert(change.object.rawcode);
    }
    for (const auto& id : changed) {
        const ObjectKey key{context.type, id};
        const bool existed = before.FindObject(key) || context.standard->Find(context.type, id);
        const bool exists = after.FindObject(key) || context.standard->Find(context.type, id);
        if (!existed && !exists)
            return Status::Failure("Object.Command", "OBJECT_PLAN_SUBJECT_MISSING", "差异对象不在当前目录或文档中，未授予写入资格。");
        auto current = context;
        if (existed) {
            current.document = &before;
            const auto checked = VerifyObjectWriteSource(current, id);
            if (!checked.Succeeded()) return checked;
        }
        if (exists) {
            current.document = &after;
            const auto checked = VerifyObjectWriteSource(current, id);
            if (!checked.Succeeded()) return checked;
        }
    }
    return Status::Ok();
}

Result<std::vector<ObjectListRow>> ListObjects(const ObjectCommandContext& context, ObjectListScope scope) {
    if (!context.standard) return Fail<std::vector<ObjectListRow>>("OBJECT_CATALOG_UNAVAILABLE", "未加载标准物编目录，不能把缺少来源当作空目录。");
    std::map<std::string, ObjectListRow> rows;
    if (scope != ObjectListScope::Custom) for (const auto& item : context.standard->Entries()) {
        if (item.key.type != context.type) continue;
        rows.emplace(item.key.rawcode, ObjectListRow{item.key, MakeObjectStableId(item.key), item.displayName, "standard", {}});
    }
    if (context.document) for (const auto& item : context.document->Objects()) {
        const bool custom = item.parentRawcode.has_value();
        if ((scope == ObjectListScope::Custom && !custom) || (scope == ObjectListScope::Standard && custom)) continue;
        rows.insert_or_assign(item.key.rawcode, ObjectListRow{item.key, item.stableId, item.key.rawcode,
            custom ? "custom" : "map_override", item.parentRawcode});
    }
    std::vector<ObjectListRow> result;
    result.reserve(rows.size());
    ProjectSearchObjectSource source;
    source.type = context.type;
    source.state = context.document ? ProjectSearchState::Ready : ProjectSearchState::Missing;
    if (context.document) source.records = context.document->Objects();
    source.appearance = context.appearance; source.edited = context.document;
    NameResolutionContext names;
    names.objects = std::span(&source, 1); names.standardObjects = context.standard; names.mapDocument = context.nameMap;
    for (auto& [id, row] : rows) {
        (void)id;
        row.nameResolution = ResolveObjectName(names, row.key);
        row.name = row.nameResolution.plainName.empty() ? row.nameResolution.displayName : row.nameResolution.plainName;
        result.push_back(std::move(row));
    }
    return Result<std::vector<ObjectListRow>>::Success(std::move(result));
}

Result<ObjectFieldMatch> ResolveObjectField(const ObjectCommandContext& context, const std::string& id,
    const std::string& field, std::optional<std::uint32_t> level, std::optional<std::uint32_t> variation) {
    const auto chain = Inheritance(context, id);
    if (!chain.Succeeded()) return CopyFailure<ObjectFieldMatch>(chain);
    if (field.empty() || field.size() > 128 || (level && *level > 1024) || (variation && *variation > 1024))
        return Fail<ObjectFieldMatch>("OBJECT_FIELD_ADDRESS_INVALID", "字段键或等级/变化超出预算。");
    if (level && variation) return Fail<ObjectFieldMatch>("OBJECT_FIELD_ADDRESS_INVALID", "等级与变化不能同时提供。");
    ObjectFieldMatch match;
    if (const auto* definition = context.schema->FindNative(context.type, field)) {
        if ((level && context.type != ObjectType::Ability && context.type != ObjectType::Upgrade) ||
            (variation && context.type != ObjectType::Doodad) ||
            (definition->repeat == 0 && (level || variation)) ||
            (definition->repeat > 0 && ((level && *level == 0) || (variation && *variation == 0))))
            return Fail<ObjectFieldMatch>("OBJECT_FIELD_ADDRESS_INVALID", "字段不接受此等级/变化；重复字段使用从 1 开始的编号。");
        ModificationKey key{definition->fieldId};
        if (context.type == ObjectType::Doodad) key.variation = variation.value_or(definition->repeat > 0 ? 1u : 0u);
        else if (definition->repeat > 0) key.level = level.value_or(1u);
        key.dataIndex = static_cast<std::uint32_t>(std::max(0, definition->data));
        match = context.schema->MatchNativeField(context.type, key, chain.value->field);
    } else {
        if ((level && context.type != ObjectType::Ability && context.type != ObjectType::Upgrade) ||
            (variation && context.type != ObjectType::Doodad) || (level && *level == 0) || (variation && *variation == 0))
            return Fail<ObjectFieldMatch>("OBJECT_FIELD_ADDRESS_INVALID", "此物编类别不接受该等级/变化地址。");
        const auto index = level && *level > 0 ? std::optional<std::uint32_t>{*level - 1} : std::nullopt;
        match = context.schema->MatchSourceField(context.type, field, chain.value->field, index);
        if (level && match.definition && match.definition->repeat == 0)
            match.safeToEdit = false;
        if (level && match.modification.level != level) match.safeToEdit = false;
        if (variation && match.modification.variation != variation) match.safeToEdit = false;
    }
    if (!match.definition || !match.safeToEdit)
        return Fail<ObjectFieldMatch>("OBJECT_FIELD_UNSUPPORTED", id + "/" + field + "：" + match.reason);
    return Result<ObjectFieldMatch>::Success(std::move(match));
}

Result<std::vector<ObjectFieldRow>> ReadObjectFields(const ObjectCommandContext& context, const std::string& id) {
    const auto chain = Inheritance(context, id);
    if (!chain.Succeeded()) return CopyFailure<std::vector<ObjectFieldRow>>(chain);
    std::vector<ObjectFieldRow> rows;
    const auto find = [&](const ModificationKey& key) {
        return std::find_if(rows.begin(), rows.end(), [&](const ObjectFieldRow& row) { return row.key == key; });
    };
    for (const auto& [sourceKey, sourceValue] : chain.value->base->fields) {
        const auto components = Components(sourceValue);
        std::vector<ObjectFieldMatch> matches;
        auto match = context.schema->MatchSourceField(context.type, sourceKey, chain.value->field);
        if (match.definition && match.safeToEdit) matches.push_back(match);
        else for (std::size_t part = 0; part < components.size() && part < 1024; ++part) {
            auto indexed = context.schema->MatchSourceField(context.type, sourceKey, chain.value->field, static_cast<std::uint32_t>(part));
            if (indexed.definition && indexed.safeToEdit) matches.push_back(std::move(indexed));
        }
        for (const auto& field : matches) {
            std::string text(sourceValue);
            if (field.sourceIndex) {
                if (*field.sourceIndex >= components.size()) continue;
                text = components[*field.sourceIndex];
            } else if (Lower(field.definition->sourceTable) == "profile") {
                if (components.empty()) continue;
                text.clear();
                for (const auto& component : components) { if (!text.empty()) text += ','; text += component; }
            }
            auto value = ParseSourceValue(*field.definition, text);
            if (!value) continue;
            const auto existing = find(field.modification);
            if (existing != rows.end()) {
                if (existing->defaultValue != value) { existing->editable = false; existing->reason = "多个标准来源值冲突。"; }
            } else rows.push_back({field.modification, sourceKey, field.definition, value, value, false,
                context.document ? context.document->IsStructurallySafe() : true, "standard:" + chain.value->base->key.rawcode, {}});
        }
    }
    for (std::size_t position = chain.value->records.size(); position > 0; --position) {
        const auto& record = *chain.value->records[position - 1];
        for (const auto& modification : record.modifications) {
            const auto match = MatchModification(context, *chain.value, modification.key);
            const auto key = match.definition ? match.modification : modification.key;
            auto existing = find(key);
            const bool own = record.key.rawcode == id;
            if (existing == rows.end()) {
                rows.push_back({key, modification.key.fieldId, match.definition, modification.value, {}, own,
                    match.safeToEdit && !modification.valueWasOpaque && !std::holds_alternative<UnknownBytesValue>(modification.value),
                    "map:" + record.key.rawcode, match.reason});
            } else {
                existing->defaultValue = existing->value;
                existing->value = modification.value;
                existing->overridden = own;
                existing->valueSource = "map:" + record.key.rawcode;
                existing->editable = existing->editable && match.safeToEdit && !modification.valueWasOpaque &&
                    !std::holds_alternative<UnknownBytesValue>(modification.value);
            }
        }
    }
    if (context.appearance) {
        const auto* record = context.document ? context.document->FindObject({context.type, id}) : nullptr;
        for (const auto* modification : context.appearance->Fields(id, record, context.document)) {
            const auto match = MatchModification(context, *chain.value, modification->key);
            const auto key = match.definition ? match.modification : modification->key;
            const bool safe = match.safeToEdit && !modification->valueWasOpaque && !std::holds_alternative<UnknownBytesValue>(modification->value);
            auto existing = std::find_if(rows.begin(), rows.end(), [&](const ObjectFieldRow& row) { return SameFieldAddress(row.key, key); });
            if (existing == rows.end()) {
                rows.push_back({key, modification->key.fieldId, match.definition, modification->value, {}, true, safe, {}, match.reason});
                existing = std::prev(rows.end());
            } else {
                if (existing->appearance) continue;
                if (!existing->overridden) existing->defaultValue = existing->value;
                existing->value = modification->value;
                existing->overridden = true;
                existing->editable = existing->editable && safe;
            }
            existing->valueSource = "skin:" + id;
            existing->appearance = true;
        }
    }
    // 原版表里每种装饰物都写着十种变化的颜色，只列实有的几种；地图里自己写了的照列。
    if (context.type == ObjectType::Doodad) {
        const auto counted = std::ranges::find_if(rows, [](const auto& row) { return row.definition && IsLevelCountField(*row.definition); });
        const auto count = counted != rows.end() && counted->value ? LevelCountValue(*counted->value) : std::nullopt;
        if (count) std::erase_if(rows, [&](const auto& row) {
            return !row.overridden && row.definition && row.definition->repeat > 0 && RepeatIndex(row.key) > *count;
        });
    }
    SpreadOverLevels(context.type, rows, rows);
    SortByAddress(rows);
    if (!chain.value->base->nativeOverridesSupported) for (auto& row : rows) {
        row.editable = false;
        row.reason = "基础对象使用地图或战役 SLK/profile；当前只支持读取，尚未支持此来源的原生覆盖写回。";
    }
    return Result<std::vector<ObjectFieldRow>>::Success(std::move(rows));
}

std::vector<ObjectFieldRow> UnsetObjectFields(const ObjectCommandContext& context, const std::string& id,
    std::span<const ObjectFieldRow> fields) {
    std::vector<ObjectFieldRow> unset;
    const auto chain = Inheritance(context, id);
    if (!chain.Succeeded()) return unset;
    const auto& base = *chain.value->base;
    const bool editable = base.nativeOverridesSupported && (!context.document || context.document->IsStructurallySafe());
    std::vector<LevelFieldValue> known;
    known.reserve(fields.size());
    for (const auto& row : fields) if (row.definition && row.value) known.push_back({row.key, row.definition, *row.value});
    for (auto& field : FindUnsetFields(*context.schema, id, base, known)) {
        auto sourceKey = SourceKeyOf(*field.definition, RepeatIndex(field.key));
        unset.push_back({std::move(field.key), std::move(sourceKey), field.definition, field.value, field.value, false, editable, "unset", {}});
    }
    SpreadOverLevels(context.type, fields, unset);
    SortByAddress(unset);
    return unset;
}

ButtonPosition ReadButton(std::span<const ObjectFieldRow> rows, ButtonKind kind) {
    ButtonPosition position;
    for (const auto& row : rows) if (row.definition && row.value) position.Read(kind, *row.definition, *row.value);
    return position;
}

namespace {
std::map<std::string, std::string> ListedNames(const ObjectCommandContext& context) {
    std::map<std::string, std::string> names;
    if (const auto listed = ListObjects(context, ObjectListScope::All); listed.Succeeded())
        for (const auto& row : *listed.value) names.emplace(row.key.rawcode, row.nameResolution.displayName);
    return names;
}
} // namespace

std::vector<BaselessObject> FindBaselessObjects(const ObjectCommandContext& context) {
    std::vector<BaselessObject> found;
    if (!context.document || !context.standard || !context.standard->Count(context.type)) return found;
    for (const auto& record : context.document->Objects()) {
        if (!record.parentRawcode) continue;
        std::set<std::string_view> passed{record.key.rawcode};
        std::string_view base = *record.parentRawcode;
        // 父物体也可能是图里的自定义物体：单位那样写，游戏就造不出来；别的物体沿着找下去，绕回来的也算找不到。
        while (context.type != ObjectType::Unit && passed.insert(base).second && !context.standard->Find(context.type, base)) {
            const auto* parent = context.document->FindObject({context.type, std::string(base)});
            if (!parent || IsStandardObjectOverride(*parent)) break;
            base = *parent->parentRawcode;
        }
        if (!context.standard->Find(context.type, base)) found.push_back({record.key, {}, std::string(base)});
    }
    if (found.empty()) return found;
    const auto names = ListedNames(context);
    for (auto& item : found) if (const auto name = names.find(item.object.rawcode); name != names.end()) item.name = name->second;
    std::ranges::stable_sort(found, {}, [](const auto& item) -> const std::string& { return item.object.rawcode; });
    return found;
}

std::vector<CrashingButton> FindCrashingButtons(const ObjectCommandContext& context) {
    std::vector<CrashingButton> found;
    if (!context.document || !context.standard || !context.schema) return found;
    // 读一个对象的全部字段要走整条父链。自己写的值超出格子，或者父对象也是地图自己的（X、Y 可能各在一处），才值得读。
    std::set<std::string_view> custom;
    for (const auto& record : context.document->Objects()) if (!IsStandardObjectOverride(record)) custom.insert(record.key.rawcode);
    const auto suspicious = [&](const ObjectRecord& record) {
        const bool inherits = !IsStandardObjectOverride(record) && custom.contains(*record.parentRawcode);
        return std::any_of(record.modifications.begin(), record.modifications.end(), [&](const ObjectModification& change) {
            const auto* field = context.schema->FindNative(context.type, change.key.fieldId);
            const auto button = field ? ButtonOf(*field) : std::nullopt;
            if (!button) return Lower(change.key.fieldId).find("buttonpos") != std::string::npos; // 按来源名写的
            ButtonPosition alone;
            alone.Read(*button, *field, change.value);
            return inherits || alone.Where() != ButtonPosition::Place::Panel;
        });
    };
    std::map<std::string, std::string> names;
    for (const auto& record : context.document->Objects()) {
        if (!suspicious(record)) continue;
        const auto rows = ReadObjectFields(context, record.key.rawcode);
        if (!rows.Succeeded()) continue;
        for (const auto kind : {ButtonKind::Ordinary, ButtonKind::Closed, ButtonKind::Learn}) {
            const auto position = ReadButton(*rows.value, kind);
            if (position.Where() != ButtonPosition::Place::Crash) continue;
            if (names.empty()) names = ListedNames(context);
            const auto name = names.find(record.key.rawcode);
            found.push_back({record.key, name == names.end() ? std::string{} : name->second, kind, position});
        }
    }
    std::stable_sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.object.rawcode < b.object.rawcode; });
    return found;
}

namespace {
Status CopyStatus(const Status& source) { return source; }
template<class U> Status CopyStatus(const Result<U>& source) { return Status{source.diagnostics}; }
Status FailStatus(const char* code, std::string message) { return Status::Failure("Object.Commands", code, std::move(message)); }

// 字段修改的共同前置：写回资格、单批上限与修改前的字段行。
Result<std::vector<ObjectFieldRow>> PrepareFieldChanges(const ObjectCommandContext& context, const std::string& id,
    std::size_t count) {
    const auto writable = VerifyObjectWriteSource(context, id);
    if (!writable.Succeeded()) return CopyFailure<std::vector<ObjectFieldRow>>(writable);
    if (count == 0 || count > 128)
        return Fail<std::vector<ObjectFieldRow>>("OBJECT_CHANGE_BUDGET", "一批需要 1..128 个字段。");
    return ReadObjectFields(context, id);
}

// 这一批里真正改了的按钮位置字段。
struct MovedButton {
    ButtonKind kind;
    const ObjectFieldDefinition* definition;
    std::int32_t value;
    bool beyondLimits;
};

// 按钮位置要看改完以后的 X 和 Y：在格子里、或者是藏图标的 X = 0、Y = -11，直接收；别的要作者明确说，超出格子的那一项自己带着放行。
// 只改其中一个也照样看一对：X 还是 2 的时候把 Y 填成 -11，或者图标藏着的时候只改 X，都会让游戏崩溃。
Status CheckButtonPositions(const std::vector<ObjectFieldRow>& before, const std::vector<MovedButton>& moved) {
    for (const auto& half : moved) {
        auto position = ReadButton(before, half.kind);
        bool asked = false;
        for (const auto& other : moved) if (other.kind == half.kind) {
            position.Read(half.kind, *other.definition, Value{other.value});
            asked = asked || other.beyondLimits;
        }
        if (position.Where() != ButtonPosition::Place::Crash) continue;
        const auto limits = LimitsOf(*half.definition);
        if (asked && (half.beyondLimits || (limits && limits->Contains(half.value)))) continue;
        return FailStatus("OBJECT_VALUE_OUT_OF_RANGE", half.definition->fieldId + "：改完以后这个按钮位置是 " + position.Text() + "。" +
            std::string(NegativeValueTip(*half.definition)) + "作者知道会这样还是要填时，带上 allow_out_of_range=true。");
    }
    return Status::Ok();
}

// 在工作文档上就地写入一批字段。context 读取修改前的状态，可以就是 after 本身（批量新建）。
Status ApplyFieldChanges(const ObjectCommandContext& context, LniObjectDocument& after, const ObjectKey& subject,
    const std::vector<ObjectFieldRow>& fields, std::span<const ObjectFieldChange> changes) {
    const auto& id = subject.rawcode;
    std::vector<ModificationKey> seen;
    std::vector<MovedButton> moved;
    std::optional<std::pair<std::uint32_t, std::uint32_t>> raisedLevels;
    if (!after.FindObject(subject)) {
        const auto added = after.AddOriginalObject(id);
        if (!added.Succeeded()) return CopyStatus(added);
    }
    for (const auto& change : changes) {
        const auto match = ResolveObjectField(context, id, change.field, change.level, change.variation);
        if (!match.Succeeded()) return CopyStatus(match);
        const auto& canonical = match.value->modification;
        if (std::find(seen.begin(), seen.end(), canonical) != seen.end())
            return FailStatus("OBJECT_DUPLICATE_FIELD", "同一批重复修改精确字段地址：" + change.field);
        seen.push_back(canonical);
        const auto old = std::find_if(fields.begin(), fields.end(), [&](const ObjectFieldRow& row) { return row.key == canonical; });
        auto normalized = Normalize(context, *match.value->definition, change.value, FieldRange::Forced);
        // 地图里本来就在范围以外的值，原样交回来（整段文字改了其中一行）不算超出范围。
        const bool unchanged = normalized.Succeeded() && old != fields.end() && old->value == normalized.value;
        const auto* number = normalized.Succeeded() ? std::get_if<std::int32_t>(&*normalized.value) : nullptr;
        if (const auto button = ButtonOf(*match.value->definition); button && number) {
            if (!unchanged) moved.push_back({*button, match.value->definition, *number, change.beyondLimits}); // X 和 Y 一起看，见后面
        } else if (!change.beyondLimits && !unchanged)
            normalized = Normalize(context, *match.value->definition, change.value, FieldRange::Listed);
        if (!normalized.Succeeded()) return CopyStatus(normalized);
        *normalized.value = WithEditorLineBreaks(std::move(*normalized.value), old != fields.end() && old->value ? &*old->value : nullptr);
        if (old != fields.end() && !old->editable)
            return FailStatus("OBJECT_FIELD_READ_ONLY", change.field + "：" + old->reason);
        ModificationKey target = canonical;
        if (context.document) if (const auto* record = context.document->FindObject(subject)) {
            for (const auto& modification : record->modifications) {
                const auto chain = Inheritance(context, id);
                const auto existing = MatchModification(context, *chain.value, modification.key);
                if (existing.definition && existing.modification == canonical) { target = modification.key; break; }
            }
        }
        // 提高技能等级数：新等级沿用上一级的值一起写入（与物编界面同一规则），本批明确改到的等级不覆盖。
        if (ObjectData::IsLevelCountField(*match.value->definition) && old != fields.end() && old->value) {
            const auto oldCount = ObjectData::LevelCountValue(*old->value);
            const auto newCount = ObjectData::LevelCountValue(*normalized.value);
            if (oldCount && newCount && *newCount > *oldCount) raisedLevels = std::pair{*oldCount, *newCount};
        }
        const auto applied = after.SetModification(subject, target, std::move(*normalized.value));
        if (!applied.Succeeded()) return CopyStatus(applied);
        if (old != fields.end() && old->appearance) after.MarkAppearanceFieldEdited(id, target);
    }
    if (const auto placed = CheckButtonPositions(fields, moved); !placed.Succeeded()) return placed;
    if (raisedLevels) {
        std::vector<ObjectData::LevelFieldValue> known;
        for (const auto& row : fields)
            if (row.definition && row.value && ObjectData::IsPerLevelField(*row.definition, row.key))
                known.push_back({row.key, row.definition, *row.value});
        for (const auto& fill : ObjectData::FillAddedLevels(known, raisedLevels->first, raisedLevels->second)) {
            if (std::find(seen.begin(), seen.end(), fill.key) != seen.end()) continue;
            const auto applied = after.SetModification(subject, fill.key, fill.value);
            if (!applied.Succeeded()) return CopyStatus(applied);
        }
    }
    return Status::Ok();
}

// 新建时起的名字。
ObjectFieldChange NameOfNew(ObjectType type, const std::string& name) {
    const auto place = NameFieldOfNew(type);
    return {std::string(place.field), place.level, {}, name};
}

// 在工作文档上新建一个对象（不封口）。自动 id 从 counter 起找第一个空位，并把 counter 推到其后，
// 供同一批连续新建时不再从头扫描；单个新建从 0 开始，结果与逐个新建一致。
Result<std::string> AddCreatedObject(const ObjectCommandContext& context, LniObjectDocument& after,
    const std::string& baseId, const std::optional<std::string>& requestedId, std::uint32_t& counter) {
    const auto base = Inheritance(context, baseId);
    if (!base.Succeeded()) return CopyFailure<std::string>(base);
    if (!base.value->base->nativeOverridesSupported)
        return Fail<std::string>("OBJECT_CATALOG_READ_ONLY", "基础对象来自地图或战役 SLK/profile，当前只支持读取，未创建或复制对象。");
    const auto shared = SharesIdsWith(context.type);
    const auto taken = [&](const std::string& candidate) {
        return Exists(context, context.type, candidate) || (shared && Exists(context, *shared, candidate));
    };
    std::string id = requestedId.value_or("");
    if (!requestedId) {
        constexpr std::string_view alphabet = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
        for (; counter < 46656; ++counter) {
            std::string candidate(4, '0'); candidate[0] = FirstLetterOfNew(context.type, baseId);
            auto value = counter;
            for (std::size_t i = 4; i > 1; --i) { candidate[i - 1] = alphabet[value % 36]; value /= 36; }
            if (!taken(candidate)) { id = std::move(candidate); ++counter; break; }
        }
    }
    if (!ValidId(id) || !std::all_of(id.begin(), id.end(), [](unsigned char c) {
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
    })) return Fail<std::string>("OBJECT_NEW_ID_INVALID", "新 id 必须是四位英文字母或数字；自动分配空间可能已满。");
    if (Exists(context, context.type, id)) return Fail<std::string>("OBJECT_ID_EXISTS", "对象 id 已存在：" + id);
    if (taken(id)) return Fail<std::string>("OBJECT_ID_SHARED", "id " + id
        + " 已经是另一类对象的：单位和物品、装饰物和可破坏物、技能和魔法效果各用同一套编号，重号时游戏或脚本分不出是哪一个。请换一个。");
    // 来源可能就在 after 里（批量新建）：先取出需要的内容，新增对象后旧指针不再使用。
    const auto* source = context.document ? context.document->FindObject({context.type, baseId}) : nullptr;
    const bool cloneCustom = source && source->parentRawcode;
    const auto inherited = source && !source->parentRawcode ? source->modifications : decltype(source->modifications){};
    const auto added = cloneCustom ? after.CloneCustomObject({context.type, baseId}, id) : after.AddObject(id, baseId);
    if (!added.Succeeded()) return CopyFailure<std::string>(added);
    if (!cloneCustom) after.MarkCreated(id);
    for (const auto& field : inherited) {
        const auto applied = after.SetModification({context.type, id}, field.key, field.value);
        if (!applied.Succeeded()) return CopyFailure<std::string>(applied);
    }
    return Result<std::string>::Success(std::move(id));
}
} // namespace

Result<ObjectCommandPlan> PlanObjectFieldChanges(const ObjectCommandContext& context, const std::string& id,
    std::span<const ObjectFieldChange> changes) {
    const auto fields = PrepareFieldChanges(context, id, changes.size());
    if (!fields.Succeeded()) return CopyFailure<ObjectCommandPlan>(fields);
    auto before = EmptyOrCopy(context);
    if (!before.Succeeded()) return CopyFailure<ObjectCommandPlan>(before);
    ObjectCommandPlan plan{{context.type, id}, *before.value, *before.value, {}, "Agent 修改物编 " + id};
    const auto applied = ApplyFieldChanges(context, plan.after, plan.subject, *fields.value, changes);
    if (!applied.Succeeded()) return CopyFailure<ObjectCommandPlan>(applied);
    return Seal(std::move(plan));
}

Result<ObjectCommandPlan> PlanObjectCreation(const ObjectCommandContext& context, const std::string& baseId,
    const std::optional<std::string>& requestedId, const std::optional<std::string>& name) {
    auto before = EmptyOrCopy(context);
    if (!before.Succeeded()) return CopyFailure<ObjectCommandPlan>(before);
    ObjectCommandPlan plan{{context.type, {}}, *before.value, *before.value, {}, {}};
    std::uint32_t counter = 0;
    auto created = AddCreatedObject(context, plan.after, baseId, requestedId, counter);
    if (!created.Succeeded()) return CopyFailure<ObjectCommandPlan>(created);
    plan.subject.rawcode = *created.value;
    plan.label = "Agent 创建物编 " + plan.subject.rawcode;
    if (name) {
        auto targetContext = context; targetContext.document = &plan.after;
        const std::array<ObjectFieldChange, 1> changes{NameOfNew(context.type, *name)};
        const auto fields = PrepareFieldChanges(targetContext, plan.subject.rawcode, changes.size());
        if (!fields.Succeeded()) return CopyFailure<ObjectCommandPlan>(fields);
        const auto renamed = ApplyFieldChanges(targetContext, plan.after, plan.subject, *fields.value, changes);
        if (!renamed.Succeeded()) return CopyFailure<ObjectCommandPlan>(renamed);
    }
    return Seal(std::move(plan));
}

Result<ObjectCreationBatchPlan> PlanObjectCreationBatch(const ObjectCommandContext& context,
    std::span<const ObjectCreationRequest> requests, std::size_t* failedRequest) {
    if (requests.empty() || requests.size() > kMaxObjectCreationBatch)
        return Fail<ObjectCreationBatchPlan>("OBJECT_CREATION_BATCH_BUDGET",
            "一次批量新建需要 1.." + std::to_string(kMaxObjectCreationBatch) + " 个对象。");
    auto before = EmptyOrCopy(context);
    if (!before.Succeeded()) return CopyFailure<ObjectCreationBatchPlan>(before);
    ObjectCreationBatchPlan batch{{{context.type, {}}, *before.value, *before.value, {}, "Agent 批量创建物编"}, {}};
    auto& after = batch.plan.after;
    // 后续对象的 id 分配、继承链与字段读取都看本批已新建的对象。
    auto working = context;
    working.document = &after;
    working.documents[static_cast<std::size_t>(context.type)] = &after;
    std::map<char, std::uint32_t> counters;
    batch.createdIds.reserve(requests.size());
    for (std::size_t index = 0; index < requests.size(); ++index) {
        const auto& request = requests[index];
        const auto failed = [&](const auto& source) {
            if (failedRequest) *failedRequest = index;
            return CopyFailure<ObjectCreationBatchPlan>(source);
        };
        if (request.baseId.empty()) {
            if (failedRequest) *failedRequest = index;
            return Fail<ObjectCreationBatchPlan>("OBJECT_BASE_MISSING", "批量新建的每一项都需要基础对象。");
        }
        auto created = AddCreatedObject(working, after, request.baseId, std::nullopt,
            counters[FirstLetterOfNew(context.type, request.baseId)]);
        if (!created.Succeeded()) return failed(created);
        const ObjectKey subject{context.type, *created.value};
        std::vector<ObjectFieldChange> changes;
        changes.reserve(request.fields.size() + 1);
        if (request.name) changes.push_back(NameOfNew(context.type, *request.name));
        changes.insert(changes.end(), request.fields.begin(), request.fields.end());
        if (!changes.empty()) {
            const auto fields = PrepareFieldChanges(working, subject.rawcode, changes.size());
            if (!fields.Succeeded()) return failed(fields);
            const auto applied = ApplyFieldChanges(working, after, subject, *fields.value, changes);
            if (!applied.Succeeded()) return failed(applied);
        }
        batch.createdIds.push_back(subject.rawcode);
    }
    batch.plan.subject.rawcode = batch.createdIds.front();
    auto sealed = Seal(std::move(batch.plan));
    if (!sealed.Succeeded() || !sealed.value) return CopyFailure<ObjectCreationBatchPlan>(sealed);
    batch.plan = std::move(*sealed.value);
    return Result<ObjectCreationBatchPlan>::Success(std::move(batch));
}

Result<ObjectCommandPlan> PlanObjectDeletion(const ObjectCommandContext& context, const std::string& id,
    const ObjectDeletionAssessment& assessment) {
    const ObjectKey key{context.type, id};
    if (!context.document || !context.document->FindObject(key))
        return Fail<ObjectCommandPlan>("OBJECT_NOT_IN_MAP", "标准游戏对象不能删除；当前地图中没有该自定义对象或覆盖。");
    if (assessment.subject != key) return Fail<ObjectCommandPlan>("OBJECT_DELETE_AUDIT_MISMATCH", "引用审计不属于当前对象。");
    if (assessment.disposition == ObjectDeletionDisposition::BlockedReferences)
        return Fail<ObjectCommandPlan>("OBJECT_DELETE_REFERENCED", "没有删除 " + id + "：它还在被使用，先改掉这些引用。");
    return Fail<ObjectCommandPlan>("OBJECT_DELETE_COVERAGE_INCOMPLETE",
        "没有删除 " + id + "：没找到确定的引用，但代码里的、运行时才算出的编号查不全，要由作者决定。"
        "把列出的位置告诉作者；要删就请作者在物体编辑器里选中它删除，看过引用后自己确认。");
}

namespace {
// 作者看过审计后可以自行判断的“不确定”项：只是可能引用，或静态检查覆盖不到。
// 其余原因（目标不唯一、原版对象、来源未载入或读坏）不交给作者确认，直接拒绝；新增原因默认也拒绝。
bool AuthorReviewable(std::string_view code) {
    static constexpr std::string_view kReviewable[] = {
        "possible-object-reference", "trigger-source-unverified", "wct-custom-code", "trigger-custom-text",
        "dynamic-gui-value", "untyped-gui-reference", "possible-script-reference", "script-hints-truncated",
        "dynamic-values-truncated", "script-source-unverified", "source-incomplete"};
    return std::find(std::begin(kReviewable), std::end(kReviewable), code) != std::end(kReviewable);
}
} // namespace

Result<ObjectCommandPlan> PlanConfirmedObjectDeletion(const ObjectCommandContext& context, const std::string& id,
    const ObjectDeletionAssessment& assessment, bool authorConfirmed) {
    const ObjectKey key{context.type, id};
    const auto* record = context.document ? context.document->FindObject(key) : nullptr;
    if (!record) return Fail<ObjectCommandPlan>("OBJECT_NOT_IN_MAP", "当前地图中没有自定义物体 " + id + "。");
    if (!record->parentRawcode)
        return Fail<ObjectCommandPlan>("OBJECT_DELETE_ORIGINAL", "原版物体不能删除，只能清除地图里对它的修改。");
    if (assessment.subject != key) return Fail<ObjectCommandPlan>("OBJECT_DELETE_AUDIT_MISMATCH", "引用审计不属于当前对象。");
    // 确定的引用（物编字段、放置实例等已知类型）不交给作者跳过：删了会留下坏引用。
    if (!assessment.objectReferences.definite.empty())
        return Fail<ObjectCommandPlan>("OBJECT_DELETE_REFERENCED",
            id + " 仍被使用：" + assessment.objectReferences.definite.front().location + "。先改掉这些引用再删除。");
    // 原图没有的成员（Missing）不含引用；读到一半、读坏或来源重复的成员看不全，不能删。
    for (const auto& coverage : assessment.coverage) {
        if (coverage.state == ReferenceInputState::Ready || coverage.state == ReferenceInputState::Missing) continue;
        return Fail<ObjectCommandPlan>("OBJECT_DELETE_COVERAGE_INCOMPLETE",
            coverage.memberName + " 未能完整读取，不能确认是否用到 " + id + "。");
    }
    for (const auto& reason : assessment.reasons)
        if (!AuthorReviewable(reason.code))
            return Fail<ObjectCommandPlan>("OBJECT_DELETE_COVERAGE_INCOMPLETE", reason.message);
    // 能列出的不确定位置随报告一并记录，均不阻断；放行由作者显式确认决定。
    ReferenceAuditReport report;
    report.subject = key;
    report.documentFingerprint = context.document->DocumentFingerprint();
    report.inspectedSources = RequiredReferenceSources();
    for (const auto& possible : assessment.objectReferences.possible)
        report.references.push_back({ReferenceSource::ObjectData, possible.location, "类型不确定的同名编号", false});
    for (const auto& usage : assessment.untypedGuiReferences)
        report.references.push_back({ReferenceSource::Trigger, usage.owner, "GUI 参数里的同名编号", false});
    for (const auto& hint : assessment.scriptHints)
        report.references.push_back({ReferenceSource::Jass, hint.source + ":" + std::to_string(hint.line), "代码里的同名文字", false});
    auto token = ReferenceAuditAuthority::IssueDeletionToken(report, authorConfirmed);
    if (!token.Succeeded() || !token.value) return CopyFailure<ObjectCommandPlan>(token);
    ObjectCommandPlan plan{key, *context.document, *context.document, {}, "删除物体 " + id};
    if (auto removed = plan.after.DeleteObject(key, *token.value); !removed.Succeeded())
        return CopyFailure<ObjectCommandPlan>(removed);
    return Seal(std::move(plan));
}

} // namespace War3Map::Services
