#include "War3MapCore/Plugins/PluginMapSettings.h"

#include "War3MapCore/PluginEntries.h"
#include "War3MapCore/Text/ShortestDecimal.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <map>
#include <mutex>
#include <set>

namespace War3Map::Plugins {
namespace {

using Json = nlohmann::json;
using OrderedJson = nlohmann::ordered_json;

constexpr std::string_view kDomain = "Plugins.MapSettings";
constexpr std::size_t kMaxTextBytes = 128, kMaxDescriptionBytes = 1024, kMaxChecks = 64, kMaxConditions = 8;
constexpr std::size_t kMaxEnumValues = 64, kMaxItems = 16, kMaxGroups = 32;

// ---------------------------------------------------------------- 描述文件

struct SchemaError {
    std::string message;
};
[[noreturn]] void Bad(std::string message) { throw SchemaError{std::move(message)}; }

bool Lower(char c) { return c >= 'a' && c <= 'z'; }
bool Alpha(char c) { return Lower(c) || (c >= 'A' && c <= 'Z'); }
bool Digit(char c) { return c >= '0' && c <= '9'; }

// 字段键：小写字母开头，字母数字，可以用点分段（camera.limits、lighting.celestialMotion）。
bool FieldKey(std::string_view key) {
    if (key.empty() || key.size() > 64 || !Lower(key.front()) || key.back() == '.') return false;
    char previous = 0;
    for (const char c : key) {
        if (c == '.' ? previous == '.' : !(Alpha(c) || Digit(c))) return false;
        previous = c;
    }
    return true;
}
// 项、列的键：小写字母开头，字母数字。
bool ItemKey(std::string_view key) {
    return !key.empty() && key.size() <= 32 && Lower(key.front())
        && std::all_of(key.begin(), key.end(), [](char c) { return Alpha(c) || Digit(c); });
}
bool ObjectName(std::string_view name) {
    return !name.empty() && name.size() <= 96 && (Alpha(name.front()) || name.front() == '_')
        && std::all_of(name.begin(), name.end(), [](char c) { return Alpha(c) || Digit(c) || c == '_'; });
}

std::string CodePrefix(std::string_view pluginId) {
    std::string prefix;
    for (const char c : pluginId) prefix += c == '-' ? '_' : static_cast<char>(Lower(c) ? c - 'a' + 'A' : c);
    return prefix + "_";
}

const Json* Member(const Json& object, const char* name) {
    const auto found = object.find(name);
    return found == object.end() ? nullptr : &*found;
}

std::string String(const Json& object, const char* name, std::size_t maxBytes, const std::string& where, bool required = false) {
    const auto* value = Member(object, name);
    if (!value) {
        if (required) Bad(where + " 缺少 " + name + "。");
        return {};
    }
    if (!value->is_string()) Bad(where + " 的 " + name + " 要是字符串。");
    auto text = value->get<std::string>();
    if (text.size() > maxBytes) Bad(where + " 的 " + name + " 超过 " + std::to_string(maxBytes) + " 字节。");
    return text;
}

std::optional<double> Number(const Json& object, const char* name, const std::string& where) {
    const auto* value = Member(object, name);
    if (!value) return std::nullopt;
    if (!value->is_number()) Bad(where + " 的 " + name + " 要是数。");
    const auto number = value->get<double>();
    if (!std::isfinite(number)) Bad(where + " 的 " + name + " 要是有限的数。");
    return number;
}

int SmallInteger(const Json& object, const char* name, int low, int high, const std::string& where) {
    const auto* value = Member(object, name);
    if (!value) return -1;
    if (!value->is_number_integer() || value->get<std::int64_t>() < low || value->get<std::int64_t>() > high)
        Bad(where + " 的 " + name + " 要是 " + std::to_string(low) + "–" + std::to_string(high) + " 的整数。");
    return static_cast<int>(value->get<std::int64_t>());
}

void OnlyKeys(const Json& object, std::initializer_list<const char*> allowed, const std::string& where) {
    for (auto it = object.begin(); it != object.end(); ++it) {
        if (std::none_of(allowed.begin(), allowed.end(), [&](const char* name) { return it.key() == name; }))
            Bad(where + " 不认识的属性“" + it.key() + "”。");
    }
}

std::optional<MapSettingType> TypeOf(std::string_view name) {
    static const std::pair<std::string_view, MapSettingType> kTypes[] = {
        {"enum", MapSettingType::Enum}, {"number", MapSettingType::Number}, {"integer", MapSettingType::Integer},
        {"switch", MapSettingType::Switch}, {"string", MapSettingType::String}, {"rawcodes", MapSettingType::Rawcodes},
        {"tuple", MapSettingType::Tuple}, {"table", MapSettingType::Table}, {"color", MapSettingType::Color},
        {"flag", MapSettingType::Flag}};
    for (const auto& [text, type] : kTypes) if (text == name) return type;
    return std::nullopt;
}

std::string CheckValue(const MapSettingField& field, Json& value, std::string_view path, bool lines);

void ParseCommon(const Json& json, MapSettingField& field, const std::string& where, bool legacyAllowed) {
    field.text = String(json, "text", kMaxTextBytes, where);
    field.description = String(json, "description", kMaxDescriptionBytes, where);
    field.objectName = String(json, "objectName", 96, where);
    if (!field.objectName.empty()) {
        if (!legacyAllowed) Bad(where + " 的 objectName 只给沿用旧界面名字的安装目录插件。");
        if (!ObjectName(field.objectName)) Bad(where + " 的 objectName 只能用字母、数字和下划线。");
    }
}

// 数值框的步长、前后缀、回绕：只影响界面。
void ParseSpin(const Json& json, MapSettingField& field, const std::string& where) {
    if (const auto step = Number(json, "step", where)) {
        if (*step <= 0) Bad(where + " 的 step 要大于 0。");
        field.step = *step;
    }
    field.prefix = String(json, "prefix", 32, where);
    field.suffix = String(json, "suffix", 32, where);
    if (const auto* wrap = Member(json, "wrap")) {
        if (!wrap->is_boolean()) Bad(where + " 的 wrap 要是布尔值。");
        field.wrap = wrap->get<bool>();
        if (field.wrap && (!field.minimum || !field.maximum)) Bad(where + " 写了 wrap，要有 min 和 max。");
    }
}

// 枚举值、整数可选值的显示名：与 values 等长。
void ParseLabels(const Json& json, MapSettingField& field, std::size_t count, const std::string& where) {
    const auto* labels = Member(json, "labels");
    if (!labels) return;
    if (!labels->is_array() || labels->size() != count) Bad(where + " 的 labels 要和 values 一样多。");
    for (const auto& label : *labels) {
        if (!label.is_string() || label.get<std::string>().empty() || label.get<std::string>().size() > kMaxTextBytes)
            Bad(where + " 的 labels 要是不超过 128 字节的非空字符串。");
        field.labels.push_back(label.get<std::string>());
    }
}

void ParseNumberRange(const Json& json, MapSettingField& field, const std::string& where) {
    field.minimum = Number(json, "min", where);
    field.maximum = Number(json, "max", where);
    if (const auto* exclusive = Member(json, "maxExclusive")) {
        if (!exclusive->is_boolean()) Bad(where + " 的 maxExclusive 要是布尔值。");
        field.maximumExclusive = exclusive->get<bool>();
        if (field.maximumExclusive && !field.maximum) Bad(where + " 写了 maxExclusive 却没有 max。");
    }
    if (field.minimum && field.maximum && *field.minimum > *field.maximum) Bad(where + " 的 min 大于 max。");
    field.decimals = SmallInteger(json, "decimals", 0, 9, where);
    field.quantize = SmallInteger(json, "quantize", 0, 9, where);
}

void ParseDefault(const Json& json, MapSettingField& field, const std::string& where, bool hostAllowed) {
    const auto* value = Member(json, "default");
    if (!value) return;
    if (value->is_object()) {
        if (!hostAllowed || field.type != MapSettingType::Number) Bad(where + " 的宿主默认值只给表格的数字列。");
        OnlyKeys(*value, {"host", "offset"}, where + " 的 default");
        field.hostDefault = String(*value, "host", 32, where + " 的 default", true);
        if (field.hostDefault != "map.centerX" && field.hostDefault != "map.centerY" && field.hostDefault != "groundHeight")
            Bad(where + " 的宿主默认值只能是 map.centerX、map.centerY、groundHeight。");
        if (const auto offset = Number(*value, "offset", where + " 的 default")) {
            if (field.hostDefault != "groundHeight") Bad(where + " 的 offset 只给 groundHeight。");
            field.hostOffset = *offset;
        }
        return;
    }
    auto copy = *value;
    if (const auto problem = CheckValue(field, copy, field.key, false); !problem.empty())
        Bad(where + " 的默认值不合法：" + problem);
    field.defaultJson = copy.dump();
}

MapSettingField ParseItem(const Json& json, const std::string& owner, bool column, bool legacyAllowed) {
    if (!json.is_object()) Bad(owner + " 的项要是对象。");
    MapSettingField item;
    item.key = String(json, "key", 32, owner, true);
    const auto where = owner + " 的“" + item.key + "”";
    if (!ItemKey(item.key)) Bad(where + "：项的键要以小写字母开头，只用字母和数字。");
    if (column && Member(json, "derived")) {
        OnlyKeys(json, {"key", "type", "text", "description", "objectName", "derived", "decimals"}, where);
        if (String(json, "type", 16, where, true) != "number") Bad(where + "：派生列的 type 要是 number。");
        item.derived = String(json, "derived", 32, where, true);
        if (item.derived != "heightAboveGround") Bad(where + "：派生列只能是 heightAboveGround。");
        ParseCommon(json, item, where, legacyAllowed);
        item.decimals = SmallInteger(json, "decimals", 0, 9, where);
        return item;
    }
    const auto type = TypeOf(String(json, "type", 16, where, true));
    if (!type || (*type != MapSettingType::Number && *type != MapSettingType::Integer && *type != MapSettingType::Color
        && *type != MapSettingType::Flag)) Bad(where + "：项的 type 只能是 number、integer、color、flag。");
    item.type = *type;
    switch (item.type) {
    case MapSettingType::Number:
        OnlyKeys(json, {"key", "type", "text", "description", "objectName", "min", "max", "maxExclusive", "decimals", "quantize",
            "default", "step", "prefix", "suffix", "wrap"}, where);
        ParseNumberRange(json, item, where);
        ParseSpin(json, item, where);
        break;
    case MapSettingType::Integer:
        OnlyKeys(json, {"key", "type", "text", "description", "objectName", "min", "max", "values", "default", "step", "prefix",
            "suffix", "labels"}, where);
        item.minimum = Number(json, "min", where);
        item.maximum = Number(json, "max", where);
        if (const auto* values = Member(json, "values")) {
            if (!values->is_array() || values->empty() || values->size() > kMaxEnumValues)
                Bad(where + " 的 values 要是 1–64 个整数。");
            for (const auto& value : *values) {
                if (!value.is_number_integer()) Bad(where + " 的 values 要是整数。");
                item.integers.push_back(value.get<std::int64_t>());
            }
        }
        ParseSpin(json, item, where);
        if (item.wrap) Bad(where + " 的 wrap 只给 number。");
        if (Member(json, "labels") && item.integers.empty()) Bad(where + " 的 labels 要配 values。");
        ParseLabels(json, item, item.integers.size(), where);
        break;
    case MapSettingType::Color:
        OnlyKeys(json, {"key", "type", "text", "description", "objectName", "quantize", "default"}, where);
        item.quantize = SmallInteger(json, "quantize", 0, 9, where);
        break;
    default:
        OnlyKeys(json, {"key", "type", "text", "description", "objectName", "default"}, where);
        break;
    }
    ParseCommon(json, item, where, legacyAllowed);
    ParseDefault(json, item, where, column);
    return item;
}

std::vector<MapSettingField> ParseItems(const Json& json, const char* name, const std::string& where, bool column,
    bool legacyAllowed) {
    const auto* list = Member(json, name);
    if (!list || !list->is_array() || list->empty() || list->size() > kMaxItems)
        Bad(where + " 的 " + name + " 要是 1–16 项。");
    std::vector<MapSettingField> items;
    std::set<std::string> keys;
    for (const auto& value : *list) {
        auto item = ParseItem(value, where, column, legacyAllowed);
        if (!keys.insert(item.key).second) Bad(where + " 的项“" + item.key + "”重复。");
        items.push_back(std::move(item));
    }
    std::size_t stored = 0;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (!items[i].derived.empty()) continue;
        if (items[i].type == MapSettingType::Flag && i + 1 != items.size()
            && std::any_of(items.begin() + static_cast<std::ptrdiff_t>(i) + 1, items.end(),
                [](const MapSettingField& later) { return later.derived.empty(); }))
            Bad(where + " 的 flag 只能是最后一个存储的项。");
        if (items[i].type != MapSettingType::Flag) ++stored;
    }
    if (stored == 0) Bad(where + " 至少要有一个 flag 以外的项。");
    if (column && std::any_of(items.begin(), items.end(), [](const MapSettingField& item) { return !item.derived.empty(); })) {
        for (const char* axis : {"x", "y", "z"}) {
            const auto found = std::find_if(items.begin(), items.end(), [&](const MapSettingField& item) { return item.key == axis; });
            if (found == items.end() || found->type != MapSettingType::Number || !found->derived.empty())
                Bad(where + " 的派生列 heightAboveGround 要有数字列 x、y、z。");
        }
    }
    return items;
}

MapSettingField ParseField(const Json& json, std::size_t index, bool legacyAllowed) {
    const auto owner = "fields[" + std::to_string(index) + "]";
    if (!json.is_object()) Bad(owner + " 要是对象。");
    MapSettingField field;
    field.key = String(json, "key", 64, owner, true);
    const auto where = "字段“" + field.key + "”";
    if (!FieldKey(field.key)) Bad(where + "：键要以小写字母开头，只用字母、数字和点。");
    const auto type = TypeOf(String(json, "type", 16, where, true));
    if (!type || *type == MapSettingType::Color || *type == MapSettingType::Flag)
        Bad(where + "：type 只能是 enum、number、integer、switch、string、rawcodes、tuple、table。");
    field.type = *type;
    switch (field.type) {
    case MapSettingType::Enum: {
        OnlyKeys(json, {"key", "type", "text", "description", "objectName", "values", "default", "always", "labels"}, where);
        const auto* values = Member(json, "values");
        if (!values || !values->is_array() || values->empty() || values->size() > kMaxEnumValues)
            Bad(where + " 的 values 要是 1–64 个字符串。");
        for (const auto& value : *values) {
            if (!value.is_string() || value.get<std::string>().empty() || value.get<std::string>().size() > 64)
                Bad(where + " 的 values 要是不超过 64 字节的非空字符串。");
            const auto text = value.get<std::string>();
            if (std::any_of(text.begin(), text.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == ','; }))
                Bad(where + " 的 values 不能含控制字符或逗号。");
            if (std::find(field.values.begin(), field.values.end(), text) != field.values.end())
                Bad(where + " 的 values 重复：“" + text + "”。");
            field.values.push_back(text);
        }
        ParseLabels(json, field, field.values.size(), where);
        break;
    }
    case MapSettingType::Number:
        OnlyKeys(json, {"key", "type", "text", "description", "objectName", "min", "max", "maxExclusive", "decimals", "quantize",
            "default", "always", "step", "prefix", "suffix", "wrap"}, where);
        ParseNumberRange(json, field, where);
        ParseSpin(json, field, where);
        break;
    case MapSettingType::Integer:
        OnlyKeys(json, {"key", "type", "text", "description", "objectName", "min", "max", "default", "always", "step", "prefix",
            "suffix"}, where);
        field.minimum = Number(json, "min", where);
        field.maximum = Number(json, "max", where);
        ParseSpin(json, field, where);
        if (field.wrap) Bad(where + " 的 wrap 只给 number。");
        break;
    case MapSettingType::Switch:
        // implied 的条件引用别的字段，等所有字段读完再解析（ParseImplied）。
        OnlyKeys(json, {"key", "type", "text", "description", "objectName", "implied"}, where);
        break;
    case MapSettingType::String: {
        OnlyKeys(json, {"key", "type", "text", "description", "objectName", "maxBytes", "format", "default", "always"}, where);
        const auto maxBytes = SmallInteger(json, "maxBytes", 1, 65536, where);
        field.maxBytes = maxBytes < 0 ? 4096 : static_cast<std::size_t>(maxBytes);
        field.format = String(json, "format", 32, where);
        if (!field.format.empty() && field.format != "modelPath") Bad(where + " 的 format 只能是 modelPath。");
        break;
    }
    case MapSettingType::Rawcodes: {
        OnlyKeys(json, {"key", "type", "text", "description", "objectName", "maxItems", "objectType", "removeText", "inspector",
            "countObjectName", "removeObjectName"}, where);
        const auto maxItems = SmallInteger(json, "maxItems", 1, 1024, where);
        field.maxItems = maxItems < 0 ? 64 : static_cast<std::size_t>(maxItems);
        field.objectType = String(json, "objectType", 16, where);
        static constexpr std::string_view kObjectTypes[] = {"unit", "item", "ability", "buff", "upgrade", "doodad", "destructable"};
        if (!field.objectType.empty() && std::find(std::begin(kObjectTypes), std::end(kObjectTypes), field.objectType) == std::end(kObjectTypes))
            Bad(where + " 的 objectType 只能是 unit、item、ability、buff、upgrade、doodad、destructable。");
        field.removeText = String(json, "removeText", 32, where);
        if (const auto* inspector = Member(json, "inspector")) {
            const auto inner = where + " 的 inspector";
            if (!inspector->is_object()) Bad(inner + " 要是对象。");
            if (field.objectType.empty()) Bad(where + " 写了 inspector 就要写 objectType。");
            OnlyKeys(*inspector, {"text", "objectName"}, inner);
            field.inspectorText = String(*inspector, "text", 32, inner, true);
            if (field.inspectorText.empty()) Bad(inner + " 的 text 不能为空。");
            field.inspectorObjectName = String(*inspector, "objectName", 96, inner);
            if (!field.inspectorObjectName.empty()) {
                if (!legacyAllowed) Bad(inner + " 的 objectName 只给沿用旧界面名字的安装目录插件。");
                if (!ObjectName(field.inspectorObjectName)) Bad(inner + " 的 objectName 只能用字母、数字和下划线。");
            }
        }
        break;
    }
    case MapSettingType::Tuple:
        OnlyKeys(json, {"key", "type", "text", "description", "objectName", "items"}, where);
        field.items = ParseItems(json, "items", where, false, legacyAllowed);
        if (std::any_of(field.items.begin(), field.items.end(), [](const MapSettingField& item) { return !item.derived.empty(); }))
            Bad(where + "：派生列只给表格。");
        break;
    case MapSettingType::Table: {
        OnlyKeys(json, {"key", "type", "text", "description", "objectName", "columns", "maxRows", "countObjectName", "addObjectName",
            "removeObjectName"}, where);
        field.items = ParseItems(json, "columns", where, true, legacyAllowed);
        const auto maxRows = SmallInteger(json, "maxRows", 1, 4096, where);
        field.maxItems = maxRows < 0 ? 256 : static_cast<std::size_t>(maxRows);
        break;
    }
    default:
        break;
    }
    ParseCommon(json, field, where, legacyAllowed);
    for (auto [name, target] : {std::pair{"countObjectName", &field.countObjectName}, std::pair{"addObjectName", &field.addObjectName},
             std::pair{"removeObjectName", &field.removeObjectName}}) {
        *target = String(json, name, 96, where);
        if (target->empty()) continue;
        if (!legacyAllowed) Bad(where + " 的 " + name + " 只给沿用旧界面名字的安装目录插件。");
        if (!ObjectName(*target)) Bad(where + " 的 " + name + " 只能用字母、数字和下划线。");
    }
    if (const auto* always = Member(json, "always")) {
        if (!always->is_boolean()) Bad(where + " 的 always 要是布尔值。");
        field.always = always->get<bool>();
    }
    ParseDefault(json, field, where, false);
    if (field.always && field.defaultJson.empty()) Bad(where + " 写了 always，要有 default。");
    return field;
}

std::vector<MapSettingCondition> ParseConditions(const Json* when, const PluginMapSettingsSchema& schema, const std::string& where);

MapSettingCheck ParseCheck(const Json& json, const PluginMapSettingsSchema& schema, std::size_t index) {
    const auto where = "checks[" + std::to_string(index) + "]";
    if (!json.is_object()) Bad(where + " 要是对象。");
    OnlyKeys(json, {"code", "severity", "message", "when"}, where);
    MapSettingCheck check;
    check.code = String(json, "code", 64, where, true);
    const auto prefix = CodePrefix(schema.pluginId);
    if (!check.code.starts_with(prefix) || check.code.size() == prefix.size()
        || !std::all_of(check.code.begin(), check.code.end(), [](char c) { return (c >= 'A' && c <= 'Z') || Digit(c) || c == '_'; }))
        Bad(where + " 的 code 要以“" + prefix + "”开头，只用大写字母、数字和下划线。");
    const auto severity = String(json, "severity", 16, where);
    if (severity == "info") check.severity = DiagnosticSeverity::Info;
    else if (severity.empty() || severity == "warning") check.severity = DiagnosticSeverity::Warning;
    else Bad(where + " 的 severity 只能是 info 或 warning。");
    check.message = String(json, "message", kMaxDescriptionBytes, where, true);
    if (check.message.empty()) Bad(where + " 的 message 不能为空。");
    check.when = ParseConditions(Member(json, "when"), schema, where);
    return check;
}

// switch 的 implied：{"value": 布尔, "when": [条件]}。条件不能引用这个字段自己。
void ParseImplied(const Json& json, MapSettingField& field, const PluginMapSettingsSchema& schema) {
    const auto* implied = Member(json, "implied");
    if (!implied) return;
    const auto where = "字段“" + field.key + "”的 implied";
    if (!implied->is_object()) Bad(where + " 要是对象。");
    OnlyKeys(*implied, {"value", "when"}, where);
    const auto* value = Member(*implied, "value");
    if (!value || !value->is_boolean()) Bad(where + " 的 value 要是布尔值。");
    field.impliedJson = value->dump();
    field.impliedWhen = ParseConditions(Member(*implied, "when"), schema, where);
    for (const auto& condition : field.impliedWhen)
        if (condition.key == field.key) Bad(where + " 的条件不能引用字段自己。");
}

std::vector<MapSettingCondition> ParseConditions(const Json* when, const PluginMapSettingsSchema& schema, const std::string& where) {
    std::vector<MapSettingCondition> conditions;
    if (!when || !when->is_array() || when->empty() || when->size() > kMaxConditions)
        Bad(where + " 的 when 要是 1–8 个条件。");
    for (const auto& item : *when) {
        if (!item.is_object()) Bad(where + " 的条件要是对象。");
        OnlyKeys(item, {"key", "present", "equals"}, where + " 的条件");
        MapSettingCondition condition;
        condition.key = String(item, "key", 64, where + " 的条件", true);
        const auto* field = schema.Find(condition.key);
        if (!field) Bad(where + " 的条件引用了不存在的字段“" + condition.key + "”。");
        const auto* present = Member(item, "present");
        const auto* equals = Member(item, "equals");
        if ((present != nullptr) == (equals != nullptr)) Bad(where + " 的条件要写 present 或 equals 其中一个。");
        if (present) {
            if (!present->is_boolean() || !present->get<bool>()) Bad(where + " 的 present 只能是 true。");
            condition.present = true;
        } else {
            auto copy = *equals;
            if (const auto problem = CheckValue(*field, copy, field->key, false); !problem.empty())
                Bad(where + " 的 equals 不合法：" + problem);
            condition.equalsJson = copy.dump();
        }
        conditions.push_back(std::move(condition));
    }
    return conditions;
}

// ---------------------------------------------------------------- 值

bool ParseRowId(std::string_view text, std::uint64_t& id) {
    if (text.empty() || text.front() == '0') return false;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), id);
    return parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && id != 0;
}

std::string CheckNumber(const MapSettingField& field, Json& value, std::string_view path) {
    if (!value.is_number()) return std::string(path) + " 要是数。";
    const auto number = value.get<double>();
    if (!std::isfinite(number)) return std::string(path) + " 要是有限的数。";
    if ((field.minimum && number < *field.minimum)
        || (field.maximum && (field.maximumExclusive ? number >= *field.maximum : number > *field.maximum))) {
        std::string range = (field.minimum ? Text::ShortestDecimal(*field.minimum) : std::string("…")) + "–"
            + (field.maximum ? Text::ShortestDecimal(*field.maximum) : std::string("…"));
        return std::string(path) + " 要在 " + range + (field.maximumExclusive ? "（不含上限）" : "") + " 之间。";
    }
    if (!Text::WritableDecimal(number)) return std::string(path) + " 无法写成十进制数。";
    value = number;
    return {};
}

std::string CheckInteger(const MapSettingField& field, Json& value, std::string_view path) {
    std::int64_t number = 0;
    if (value.is_number_integer()) number = value.get<std::int64_t>();
    else if (value.is_number_float() && std::isfinite(value.get<double>()) && std::trunc(value.get<double>()) == value.get<double>()
        && std::abs(value.get<double>()) < 9.0e15) number = static_cast<std::int64_t>(value.get<double>());
    else return std::string(path) + " 要是整数。";
    if (!field.integers.empty() && std::find(field.integers.begin(), field.integers.end(), number) == field.integers.end()) {
        std::string allowed;
        for (const auto item : field.integers) allowed += (allowed.empty() ? "" : "、") + std::to_string(item);
        return std::string(path) + " 只能是 " + allowed + "。";
    }
    if ((field.minimum && static_cast<double>(number) < *field.minimum) || (field.maximum && static_cast<double>(number) > *field.maximum))
        return std::string(path) + " 超出范围。";
    value = number;
    return {};
}

std::string CheckColor(Json& value, std::string_view path) {
    if (!value.is_array() || value.size() != 3) return std::string(path) + " 要是三个 0–1 的数 [红, 绿, 蓝]。";
    for (auto& component : value) {
        if (!component.is_number() || !std::isfinite(component.get<double>()) || component.get<double>() < 0
            || component.get<double>() > 1) return std::string(path) + " 的各分量要在 0–1 之间。";
        if (!Text::WritableDecimal(component.get<double>())) return std::string(path) + " 无法写成十进制数。";
        component = component.get<double>();
    }
    return {};
}

// 校验并规范化一组项（tuple 的值、table 的一行）。row 为真时允许并要求 "id"。
std::string CheckItems(const std::vector<MapSettingField>& items, Json& value, std::string_view path, bool row) {
    if (!value.is_object()) return std::string(path) + " 要是对象。";
    for (auto it = value.begin(); it != value.end(); ++it) {
        if (row && it.key() == "id") continue;
        const auto found = std::find_if(items.begin(), items.end(),
            [&](const MapSettingField& item) { return item.key == it.key() && item.derived.empty(); });
        if (found == items.end()) return std::string(path) + " 不认识的项“" + it.key() + "”。";
    }
    for (const auto& item : items) {
        if (!item.derived.empty()) continue;
        const auto itemPath = std::string(path) + "." + item.key;
        if (!value.contains(item.key)) {
            if (item.type == MapSettingType::Flag) { value[item.key] = false; continue; }
            return itemPath + " 缺少。";
        }
        auto& entry = value[item.key];
        std::string problem;
        switch (item.type) {
        case MapSettingType::Number: problem = CheckNumber(item, entry, itemPath); break;
        case MapSettingType::Integer: problem = CheckInteger(item, entry, itemPath); break;
        case MapSettingType::Color: problem = CheckColor(entry, itemPath); break;
        case MapSettingType::Flag: if (!entry.is_boolean()) problem = itemPath + " 要是布尔值。"; break;
        default: break;
        }
        if (!problem.empty()) return problem;
    }
    return {};
}

std::string CheckValue(const MapSettingField& field, Json& value, std::string_view path, bool lines) {
    switch (field.type) {
    case MapSettingType::Enum:
        if (!value.is_string() || std::find(field.values.begin(), field.values.end(), value.get<std::string>()) == field.values.end()) {
            std::string allowed;
            for (const auto& item : field.values) allowed += (allowed.empty() ? "" : "、") + item;
            return std::string(path) + " 只能是 " + allowed + "。";
        }
        return {};
    case MapSettingType::Number:
    case MapSettingType::Integer:
    case MapSettingType::Color:
    case MapSettingType::Flag:
        if (field.type == MapSettingType::Number) return CheckNumber(field, value, path);
        if (field.type == MapSettingType::Integer) return CheckInteger(field, value, path);
        if (field.type == MapSettingType::Color) return CheckColor(value, path);
        return value.is_boolean() ? std::string{} : std::string(path) + " 要是布尔值。";
    case MapSettingType::Switch:
        return value.is_boolean() ? std::string{} : std::string(path) + " 要是布尔值（不设置时去掉这个键）。";
    case MapSettingType::String: {
        if (!value.is_string()) return std::string(path) + " 要是字符串。";
        const auto text = value.get<std::string>();
        if (text.size() > field.maxBytes) return std::string(path) + " 超过 " + std::to_string(field.maxBytes) + " 字节。";
        if (lines && std::any_of(text.begin(), text.end(), [](char c) { return static_cast<unsigned char>(c) < 0x20; }))
            return std::string(path) + " 不能含控制字符。";
        if (field.format == "modelPath" && !text.empty() && !Text::IsRelativeModelPath(text))
            return std::string(path) + " 要是以 .mdx 或 .mdl 结尾的相对路径（反斜杠分隔），不含引号、冒号或控制字符。";
        return {};
    }
    case MapSettingType::Rawcodes: {
        if (!value.is_array()) return std::string(path) + " 要是四字符物编 ID 的数组。";
        std::vector<std::string> codes;
        for (const auto& item : value) {
            if (!item.is_string() || !Text::IsCommandRawcode(item.get<std::string>()))
                return std::string(path) + " 的每一项要是四字符物编 ID。";
            codes.push_back(item.get<std::string>());
        }
        std::sort(codes.begin(), codes.end());
        if (std::adjacent_find(codes.begin(), codes.end()) != codes.end()) return std::string(path) + " 有重复的 ID。";
        if (codes.size() > field.maxItems)
            return std::string(path) + " 最多 " + std::to_string(field.maxItems) + " 项，当前 " + std::to_string(codes.size()) + " 项。";
        value = codes;
        return {};
    }
    case MapSettingType::Tuple:
        return CheckItems(field.items, value, path, false);
    case MapSettingType::Table: {
        if (!value.is_array()) return std::string(path) + " 要是行的数组。";
        std::map<std::uint64_t, Json> rows;
        for (auto& row : value) {
            if (!row.is_object() || !row.contains("id") || !row["id"].is_string())
                return std::string(path) + " 的每一行要有字符串 id。";
            std::uint64_t id = 0;
            if (!ParseRowId(row["id"].get<std::string>(), id))
                return std::string(path) + " 的行 id“" + row["id"].get<std::string>() + "”要是不以 0 开头的非零十进制整数。";
            const auto rowPath = std::string(path) + "." + row["id"].get<std::string>();
            if (const auto problem = CheckItems(field.items, row, rowPath, true); !problem.empty()) return problem;
            if (!rows.emplace(id, row).second) return std::string(path) + " 的行 id " + std::to_string(id) + " 重复。";
        }
        if (rows.size() > field.maxItems)
            return std::string(path) + " 最多 " + std::to_string(field.maxItems) + " 行，当前 " + std::to_string(rows.size()) + " 行。";
        Json sorted = Json::array();
        for (auto& [id, row] : rows) sorted.push_back(std::move(row));
        value = std::move(sorted);
        return {};
    }
    }
    return std::string(path) + " 的类型不认识。";
}

Result<std::string> Fail(const char* code, std::string message) {
    return Result<std::string>::Failure(std::string(kDomain), code, std::move(message));
}

// 校验整个值对象并规范化（就地改）。lines 格式不收未知键。
Result<std::string> Normalize(const PluginMapSettingsSchema& schema, Json& value) {
    if (!value.is_object()) return Fail("PLUGIN_MAP_SETTING_TYPE", "地图设置的值要是对象。");
    for (auto it = value.begin(); it != value.end();) {
        if (schema.Find(it.key())) { ++it; continue; }
        if (schema.format == MapSettingsFormat::Lines)
            return Fail("PLUGIN_MAP_SETTING_UNKNOWN_KEY", "不认识的设置键“" + it.key() + "”；不忽略未知内容。");
        ++it;
    }
    for (const auto& field : schema.fields) {
        if (!value.contains(field.key)) {
            if (field.always) value[field.key] = Json::parse(field.defaultJson);
            continue;
        }
        auto& entry = value[field.key];
        if (const auto problem = CheckValue(field, entry, field.key, schema.format == MapSettingsFormat::Lines); !problem.empty())
            return Fail("PLUGIN_MAP_SETTING_INVALID", problem);
        // 空集合、空表格、空字符串等于不设置。
        if ((field.type == MapSettingType::Rawcodes || field.type == MapSettingType::Table) && entry.empty()) value.erase(field.key);
        else if (field.type == MapSettingType::String && entry.get<std::string>().empty() && !field.always) value.erase(field.key);
    }
    return Result<std::string>::Success(value.dump());
}

std::vector<std::string_view> Split(std::string_view text, char separator) {
    std::vector<std::string_view> parts;
    for (std::size_t start = 0;;) {
        const auto end = text.find(separator, start);
        parts.push_back(text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start));
        if (end == std::string_view::npos) return parts;
        start = end + 1;
    }
}

// lines 格式的一行 tuple 文本 → 对象。flag 开着时末尾多一项“1”。
bool ParseItemsText(const std::vector<MapSettingField>& items, std::string_view text, Json& output, std::string& problem,
    std::string_view path) {
    auto parts = Split(text, ',');
    std::size_t required = 0;
    const MapSettingField* flag = nullptr;
    for (const auto& item : items) {
        if (!item.derived.empty()) continue;
        if (item.type == MapSettingType::Flag) flag = &item;
        else required += item.type == MapSettingType::Color ? 3 : 1;
    }
    output = Json::object();
    if (flag) {
        output[flag->key] = false;
        if (parts.size() == required + 1) {
            if (parts.back() != "1") {
                problem = std::string(path) + " 的最后一项（" + flag->key + "）只能是 1；关着时省略。";
                return false;
            }
            output[flag->key] = true;
            parts.pop_back();
        }
    }
    if (parts.size() != required) {
        problem = std::string(path) + " 要有 " + std::to_string(required) + " 个用逗号分开的值" + (flag ? "（" + flag->key + " 开着时末尾加 1）" : "")
            + "。";
        return false;
    }
    std::size_t at = 0;
    for (const auto& item : items) {
        if (!item.derived.empty() || item.type == MapSettingType::Flag) continue;
        if (item.type == MapSettingType::Integer) {
            std::int64_t number = 0;
            const auto part = parts[at++];
            const auto parsed = std::from_chars(part.data(), part.data() + part.size(), number);
            if (part.empty() || parsed.ec != std::errc{} || parsed.ptr != part.data() + part.size()) {
                problem = std::string(path) + "." + item.key + " 要是整数。";
                return false;
            }
            output[item.key] = number;
            continue;
        }
        const std::size_t count = item.type == MapSettingType::Color ? 3 : 1;
        Json numbers = Json::array();
        for (std::size_t i = 0; i < count; ++i) {
            double number = 0;
            if (!Text::ParseFixedDecimal(parts[at++], number)) {
                problem = std::string(path) + "." + item.key + " 要是十进制数。";
                return false;
            }
            numbers.push_back(number);
        }
        output[item.key] = item.type == MapSettingType::Color ? numbers : numbers[0];
    }
    return true;
}

Result<std::string> ParseLines(const PluginMapSettingsSchema& schema, std::span<const std::byte> bytes) {
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    Json value = Json::object();
    std::set<std::string_view> seen;
    std::map<std::string, Json> tables;
    bool header = false;
    for (auto line : Split(text, '\n')) {
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        if (line.empty()) continue;
        const auto equals = line.find('=');
        if (equals == std::string_view::npos) return Fail("PLUGIN_MAP_SETTING_SYNTAX", "设置行缺少“=”。");
        const auto key = line.substr(0, equals);
        const auto entry = line.substr(equals + 1);
        if (!seen.insert(key).second) return Fail("PLUGIN_MAP_SETTING_DUPLICATE", "设置键“" + std::string(key) + "”重复。");
        if (!schema.headerKey.empty() && key == schema.headerKey) {
            if (entry != schema.headerValue)
                return Fail("PLUGIN_MAP_SETTING_HEADER", "只支持 " + schema.headerKey + "=" + schema.headerValue + " 的设置。");
            header = true;
            continue;
        }
        const auto* field = schema.Find(key);
        if (field && field->type != MapSettingType::Table) {
            std::string problem;
            switch (field->type) {
            case MapSettingType::Enum: value[field->key] = std::string(entry); break;
            case MapSettingType::Number: {
                double number = 0;
                if (!Text::ParseFixedDecimal(entry, number)) problem = field->key + " 要是十进制数。";
                else value[field->key] = number;
                break;
            }
            case MapSettingType::Integer: {
                std::int64_t number = 0;
                const auto parsed = std::from_chars(entry.data(), entry.data() + entry.size(), number);
                if (entry.empty() || parsed.ec != std::errc{} || parsed.ptr != entry.data() + entry.size()) problem = field->key + " 要是整数。";
                else value[field->key] = number;
                break;
            }
            case MapSettingType::Switch:
                if (entry == "1") value[field->key] = true;
                else if (entry == "0") value[field->key] = false;
                else problem = field->key + " 只能是 0 或 1；不设置时省略该行。";
                break;
            case MapSettingType::String:
                if (entry.empty()) problem = field->key + " 不能为空；不设置时省略该行。";
                else value[field->key] = std::string(entry);
                break;
            case MapSettingType::Rawcodes: {
                Json codes = Json::array();
                if (!entry.empty()) for (const auto part : Split(entry, ',')) codes.push_back(std::string(part));
                for (std::size_t i = 1; i < codes.size(); ++i)
                    if (codes[i - 1].get<std::string>() >= codes[i].get<std::string>()) problem = field->key + " 要排好序且不重复。";
                value[field->key] = std::move(codes);
                break;
            }
            case MapSettingType::Tuple: {
                Json items;
                if (ParseItemsText(field->items, entry, items, problem, field->key)) value[field->key] = std::move(items);
                break;
            }
            default:
                break;
            }
            if (!problem.empty()) return Fail("PLUGIN_MAP_SETTING_INVALID", problem);
            continue;
        }
        const MapSettingField* table = nullptr;
        for (const auto& candidate : schema.fields)
            if (candidate.type == MapSettingType::Table && key.size() > candidate.key.size() + 1 && key.starts_with(candidate.key)
                && key[candidate.key.size()] == '.') table = &candidate;
        if (!table) return Fail("PLUGIN_MAP_SETTING_UNKNOWN_KEY", "不认识的设置键“" + std::string(key) + "”；不忽略未知内容。");
        const auto digits = key.substr(table->key.size() + 1);
        std::uint64_t id = 0;
        if (!ParseRowId(digits, id))
            return Fail("PLUGIN_MAP_SETTING_INVALID", "行键“" + std::string(key) + "”要是 " + table->key + ".<非零十进制 id>。");
        Json row;
        std::string problem;
        if (!ParseItemsText(table->items, entry, row, problem, key)) return Fail("PLUGIN_MAP_SETTING_INVALID", problem);
        row["id"] = std::string(digits);
        tables[table->key].push_back(std::move(row));
    }
    if (!schema.headerKey.empty() && !header)
        return Fail("PLUGIN_MAP_SETTING_HEADER", "设置缺少 " + schema.headerKey + "=" + schema.headerValue + "。");
    for (auto& [key, rows] : tables) value[key] = std::move(rows);
    return Normalize(schema, value);
}

std::string JoinItems(const std::vector<MapSettingField>& items, const Json& value) {
    std::string text;
    const auto add = [&](const std::string& part) { text += (text.empty() ? "" : ",") + part; };
    for (const auto& item : items) {
        if (!item.derived.empty()) continue;
        const auto& entry = value.at(item.key);
        switch (item.type) {
        case MapSettingType::Number: add(Text::ShortestDecimal(entry.get<double>())); break;
        case MapSettingType::Integer: add(std::to_string(entry.get<std::int64_t>())); break;
        case MapSettingType::Color: for (const auto& component : entry) add(Text::ShortestDecimal(component.get<double>())); break;
        case MapSettingType::Flag: if (entry.get<bool>()) add("1"); break;
        default: break;
        }
    }
    return text;
}

Result<std::vector<std::byte>> ToBytes(const std::string& text, std::size_t maxBytes) {
    if (text.size() > maxBytes)
        return Result<std::vector<std::byte>>::Failure(std::string(kDomain), "PLUGIN_MAP_SETTING_SIZE",
            "设置写出后 " + std::to_string(text.size()) + " 字节，超过 " + std::to_string(maxBytes) + " 字节。");
    const auto* first = reinterpret_cast<const std::byte*>(text.data());
    return Result<std::vector<std::byte>>::Success(std::vector<std::byte>(first, first + text.size()));
}

} // namespace

const MapSettingField* PluginMapSettingsSchema::Find(std::string_view key) const {
    const auto found = std::find_if(fields.begin(), fields.end(), [&](const MapSettingField& field) { return field.key == key; });
    return found == fields.end() ? nullptr : &*found;
}

Result<PluginMapSettingsSchema> ParsePluginMapSettingsSchema(std::string_view pluginId, std::span<const std::byte> bytes,
    bool legacyAllowed) {
    using Output = Result<PluginMapSettingsSchema>;
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    const auto json = Json::parse(text, nullptr, false);
    try {
        if (json.is_discarded() || !json.is_object()) Bad("描述文件不是 JSON 对象。");
        OnlyKeys(json, {"storage", "page", "fields", "checks"}, "描述文件");
        PluginMapSettingsSchema schema;
        schema.pluginId = std::string(pluginId);
        const auto* fields = Member(json, "fields");
        if (!fields || !fields->is_array() || fields->empty() || fields->size() > kPluginMapSettingsMaxFields)
            Bad("fields 要是 1–128 个字段。");
        std::set<std::string> keys;
        for (std::size_t i = 0; i < fields->size(); ++i) {
            auto field = ParseField((*fields)[i], i, legacyAllowed);
            if (!keys.insert(field.key).second) Bad("字段“" + field.key + "”重复。");
            schema.fields.push_back(std::move(field));
        }
        for (std::size_t i = 0; i < fields->size(); ++i)
            if (schema.fields[i].type == MapSettingType::Switch) ParseImplied((*fields)[i], schema.fields[i], schema);
        // 表格的行键写成“键.<id>”，不能和别的字段撞。
        for (const auto& table : schema.fields) {
            if (table.type != MapSettingType::Table) continue;
            for (const auto& other : schema.fields)
                if (other.key.size() > table.key.size() && other.key.starts_with(table.key) && other.key[table.key.size()] == '.')
                    Bad("字段“" + other.key + "”和表格“" + table.key + "”的行键撞名。");
        }
        if (const auto* storage = Member(json, "storage")) {
            if (!storage->is_object()) Bad("storage 要是对象。");
            OnlyKeys(*storage, {"format", "maxBytes", "header", "order"}, "storage");
            const auto format = String(*storage, "format", 16, "storage");
            if (format == "lines") {
                if (!legacyAllowed) Bad("storage.format 的 lines 只给沿用旧成员写法的安装目录插件；第三方插件用 json。");
                schema.format = MapSettingsFormat::Lines;
            } else if (!format.empty() && format != "json") {
                Bad("storage.format 只能是 json 或 lines。");
            }
            if (const auto* maxBytes = Member(*storage, "maxBytes")) {
                if (!maxBytes->is_number_integer() || maxBytes->get<std::int64_t>() < 16
                    || maxBytes->get<std::int64_t>() > static_cast<std::int64_t>(kPluginMapSettingsMaxBytes))
                    Bad("storage.maxBytes 要是 16–1048576 的整数。");
                schema.maxBytes = static_cast<std::size_t>(maxBytes->get<std::int64_t>());
            }
            if (const auto* header = Member(*storage, "header")) {
                if (schema.format != MapSettingsFormat::Lines) Bad("storage.header 只给 lines 格式。");
                if (!header->is_object()) Bad("storage.header 要是对象。");
                OnlyKeys(*header, {"key", "value"}, "storage.header");
                schema.headerKey = String(*header, "key", 64, "storage.header", true);
                schema.headerValue = String(*header, "value", 64, "storage.header", true);
                if (!FieldKey(schema.headerKey) || schema.Find(schema.headerKey)) Bad("storage.header 的键要合法并且不和字段撞名。");
                if (schema.headerValue.empty() || std::any_of(schema.headerValue.begin(), schema.headerValue.end(),
                    [](char c) { return static_cast<unsigned char>(c) < 0x20; })) Bad("storage.header 的值不能为空或含控制字符。");
            }
            if (const auto* order = Member(*storage, "order")) {
                if (!order->is_array()) Bad("storage.order 要是字段键的数组。");
                std::set<std::string> listed;
                for (const auto& key : *order) {
                    if (!key.is_string() || !schema.Find(key.get<std::string>())) Bad("storage.order 里有不存在的字段。");
                    if (!listed.insert(key.get<std::string>()).second) Bad("storage.order 里“" + key.get<std::string>() + "”重复。");
                    schema.order.push_back(key.get<std::string>());
                }
                if (listed.size() != schema.fields.size()) Bad("storage.order 要列出每个字段恰好一次。");
            }
        }
        if (schema.format == MapSettingsFormat::Lines && schema.order.empty()) Bad("lines 格式要写 storage.order。");
        if (schema.order.empty()) for (const auto& field : schema.fields) schema.order.push_back(field.key);
        schema.section = schema.pluginId;
        if (const auto* page = Member(json, "page")) {
            if (!page->is_object()) Bad("page 要是对象。");
            OnlyKeys(*page, {"title", "section", "objectName", "groups"}, "page");
            schema.title = String(*page, "title", kMaxTextBytes, "page");
            if (const auto section = String(*page, "section", 64, "page"); !section.empty()) {
                if (!FieldKey(section)) Bad("page.section 要以小写字母开头，只用字母、数字和点。");
                schema.section = section;
            }
            schema.objectName = String(*page, "objectName", 96, "page");
            if (!schema.objectName.empty() && (!legacyAllowed || !ObjectName(schema.objectName)))
                Bad("page.objectName 只给沿用旧界面名字的安装目录插件，并且只能用字母、数字和下划线。");
            if (const auto* groups = Member(*page, "groups")) {
                if (!groups->is_array() || groups->size() > kMaxGroups) Bad("page.groups 要是最多 32 组的数组。");
                std::set<std::string> grouped;
                for (const auto& item : *groups) {
                    if (!item.is_object()) Bad("page.groups 的每一组要是对象。");
                    OnlyKeys(item, {"title", "fields"}, "page.groups");
                    MapSettingGroup group;
                    group.title = String(item, "title", kMaxTextBytes, "page.groups", true);
                    const auto* list = Member(item, "fields");
                    if (!list || !list->is_array() || list->empty()) Bad("page.groups 的“" + group.title + "”要列出字段。");
                    for (const auto& key : *list) {
                        if (!key.is_string() || !schema.Find(key.get<std::string>())) Bad("page.groups 里有不存在的字段。");
                        if (!grouped.insert(key.get<std::string>()).second) Bad("字段“" + key.get<std::string>() + "”出现在两个组里。");
                        group.fields.push_back(key.get<std::string>());
                    }
                    schema.groups.push_back(std::move(group));
                }
            }
        }
        if (const auto* checks = Member(json, "checks")) {
            if (!checks->is_array() || checks->size() > kMaxChecks) Bad("checks 要是最多 64 条的数组。");
            for (std::size_t i = 0; i < checks->size(); ++i) schema.checks.push_back(ParseCheck((*checks)[i], schema, i));
        }
        return Output::Success(std::move(schema));
    } catch (const SchemaError& error) {
        return Output::Failure(std::string(kDomain), "PLUGIN_MAP_SETTINGS_SCHEMA_INVALID",
            "插件“" + std::string(pluginId) + "”的地图设置描述：" + error.message);
    }
}

std::string EmptyMapSettingsValue(const PluginMapSettingsSchema& schema) {
    Json value = Json::object();
    for (const auto& field : schema.fields) if (field.always) value[field.key] = Json::parse(field.defaultJson);
    return value.dump();
}

Result<std::string> ParseMapSettingsMember(const PluginMapSettingsSchema& schema, std::span<const std::byte> bytes) {
    if (bytes.empty() || bytes.size() > schema.maxBytes)
        return Fail("PLUGIN_MAP_SETTING_SIZE", "设置为空或超过 " + std::to_string(schema.maxBytes) + " 字节。");
    if (schema.format == MapSettingsFormat::Lines) return ParseLines(schema, bytes);
    const std::string_view text(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    auto value = Json::parse(text, nullptr, false);
    if (value.is_discarded()) return Fail("PLUGIN_MAP_SETTING_SYNTAX", "设置不是合法的 JSON。");
    return Normalize(schema, value);
}

Result<std::string> NormalizeMapSettingsValue(const PluginMapSettingsSchema& schema, std::string_view valueJson) {
    auto value = Json::parse(valueJson, nullptr, false);
    if (value.is_discarded()) return Fail("PLUGIN_MAP_SETTING_SYNTAX", "设置值不是合法的 JSON。");
    return Normalize(schema, value);
}

Result<std::vector<std::byte>> SerializeMapSettingsMember(const PluginMapSettingsSchema& schema, std::string_view valueJson) {
    using Output = Result<std::vector<std::byte>>;
    auto value = Json::parse(valueJson, nullptr, false);
    if (value.is_discarded()) return Output::Failure(std::string(kDomain), "PLUGIN_MAP_SETTING_SYNTAX", "设置值不是合法的 JSON。");
    if (auto normalized = Normalize(schema, value); !normalized.Succeeded()) return {std::nullopt, normalized.diagnostics};
    if (schema.format == MapSettingsFormat::Json) {
        OrderedJson output = OrderedJson::object();
        for (const auto& key : schema.order) if (value.contains(key)) output[key] = OrderedJson::parse(value[key].dump());
        for (auto it = value.begin(); it != value.end(); ++it)
            if (!schema.Find(it.key())) output[it.key()] = OrderedJson::parse(it.value().dump());
        return ToBytes(output.dump(2) + "\n", schema.maxBytes);
    }
    std::string text;
    if (!schema.headerKey.empty()) text += schema.headerKey + "=" + schema.headerValue + "\n";
    for (const auto& key : schema.order) {
        if (!value.contains(key)) continue;
        const auto& field = *schema.Find(key);
        const auto& entry = value[key];
        switch (field.type) {
        case MapSettingType::Enum:
        case MapSettingType::String: text += key + "=" + entry.get<std::string>() + "\n"; break;
        case MapSettingType::Number: text += key + "=" + Text::ShortestDecimal(entry.get<double>()) + "\n"; break;
        case MapSettingType::Integer: text += key + "=" + std::to_string(entry.get<std::int64_t>()) + "\n"; break;
        case MapSettingType::Switch: text += key + "=" + (entry.get<bool>() ? "1" : "0") + "\n"; break;
        case MapSettingType::Rawcodes: {
            text += key + "=";
            for (std::size_t i = 0; i < entry.size(); ++i) text += (i ? "," : "") + entry[i].get<std::string>();
            text += "\n";
            break;
        }
        case MapSettingType::Tuple: text += key + "=" + JoinItems(field.items, entry) + "\n"; break;
        case MapSettingType::Table:
            for (const auto& row : entry) text += key + "." + row["id"].get<std::string>() + "=" + JoinItems(field.items, row) + "\n";
            break;
        default: break;
        }
    }
    return ToBytes(text, schema.maxBytes);
}

bool SameMapSettingsValue(const PluginMapSettingsSchema& schema, std::string_view a, std::string_view b) {
    auto left = Json::parse(a, nullptr, false), right = Json::parse(b, nullptr, false);
    if (left.is_discarded() || right.is_discarded()) return false;
    if (!Normalize(schema, left).Succeeded() || !Normalize(schema, right).Succeeded()) return false;
    return left == right;
}

namespace {
bool ConditionsHold(const std::vector<MapSettingCondition>& conditions, const Json& value) {
    return std::all_of(conditions.begin(), conditions.end(), [&](const MapSettingCondition& condition) {
        if (!value.contains(condition.key)) return false;
        return condition.present || value[condition.key] == Json::parse(condition.equalsJson);
    });
}
} // namespace

std::vector<Diagnostic> EvaluateMapSettingsChecks(const PluginMapSettingsSchema& schema, std::string_view valueJson) {
    std::vector<Diagnostic> diagnostics;
    auto value = Json::parse(valueJson, nullptr, false);
    if (value.is_discarded() || !Normalize(schema, value).Succeeded()) return diagnostics;
    for (const auto& check : schema.checks)
        if (ConditionsHold(check.when, value)) diagnostics.push_back({check.severity, std::string(kDomain), check.code, check.message, {}});
    return diagnostics;
}

std::optional<std::string> ImpliedMapSettingValue(const PluginMapSettingsSchema& schema, std::string_view valueJson, std::string_view key) {
    const auto* field = schema.Find(key);
    auto value = Json::parse(valueJson, nullptr, false);
    if (!field || field->impliedJson.empty() || value.is_discarded() || !Normalize(schema, value).Succeeded()) return std::nullopt;
    if (value.contains(field->key) || !ConditionsHold(field->impliedWhen, value)) return std::nullopt;
    return field->impliedJson;
}

std::optional<std::uint64_t> NextMapSettingsRowId(const PluginMapSettingsSchema& schema, std::string_view valueJson,
    std::string_view tableKey) {
    auto value = Json::parse(valueJson, nullptr, false);
    const auto* field = schema.Find(tableKey);
    if (value.is_discarded() || !field || field->type != MapSettingType::Table || !Normalize(schema, value).Succeeded())
        return std::nullopt;
    std::uint64_t highest = 0;
    if (value.contains(tableKey))
        for (const auto& row : value[std::string(tableKey)]) {
            std::uint64_t id = 0;
            if (ParseRowId(row["id"].get<std::string>(), id)) highest = (std::max)(highest, id);
        }
    if (highest == (std::numeric_limits<std::uint64_t>::max)()) return std::nullopt;
    return highest + 1;
}

namespace {
struct RuntimeState {
    std::mutex mutex;
    PluginMapSettingsEntries loaded;
    // 官方层按登记的描述字节缓存：插件包登记换了（测试里会换）就重新解析。持有字节，地址不会被重用。
    std::vector<std::shared_ptr<const std::vector<std::byte>>> officialKeys;
    std::shared_ptr<const PluginMapSettingsEntries> merged;
};
RuntimeState& Runtime() {
    static RuntimeState state;
    return state;
}
} // namespace

void SetLoadedPluginMapSettings(PluginMapSettingsEntries entries) {
    auto& state = Runtime();
    const std::lock_guard lock(state.mutex);
    state.loaded = std::move(entries);
    state.merged.reset();
}

std::shared_ptr<const PluginMapSettingsEntries> RuntimePluginMapSettings() {
    const auto packages = RegisteredInstalledPluginPackages().packages;
    std::vector<std::shared_ptr<const std::vector<std::byte>>> keys;
    for (const auto& package : packages)
        if (package.mapSettings && package.mapSettings->schema) keys.push_back(package.mapSettings->schema);
    auto& state = Runtime();
    const std::lock_guard lock(state.mutex);
    if (state.merged && keys == state.officialKeys) return state.merged;
    auto merged = std::make_shared<PluginMapSettingsEntries>();
    for (const auto& package : packages) {
        if (!package.mapSettings || !package.mapSettings->schema) continue;
        // 扫描时校验过；这里再解析一次，失败（不该发生）就不登记，不用半份描述。
        auto schema = ParsePluginMapSettingsSchema(package.id, *package.mapSettings->schema, true);
        if (schema.Succeeded() && schema.value)
            merged->push_back({package.id, package.mapSettings->title, package.mapSettings->member, std::move(*schema.value)});
    }
    for (const auto& entry : state.loaded)
        if (!FindPluginMapSettings(*merged, entry.pluginId)) merged->push_back(entry);
    state.officialKeys = std::move(keys);
    state.merged = std::move(merged);
    return state.merged;
}

const PluginMapSettingsEntry* FindPluginMapSettings(const PluginMapSettingsEntries& entries, std::string_view pluginId) {
    const auto found = std::find_if(entries.begin(), entries.end(), [&](const PluginMapSettingsEntry& entry) { return entry.pluginId == pluginId; });
    return found == entries.end() ? nullptr : &*found;
}

} // namespace War3Map::Plugins
