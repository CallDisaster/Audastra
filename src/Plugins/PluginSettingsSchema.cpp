#include "War3MapCore/Plugins/PluginSettingsSchema.h"

#include "War3MapCore/Plugins/PluginConsent.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <set>

namespace War3Map::Plugins {
namespace {

using Json = nlohmann::json;
using SchemaResult = Result<PluginSettingsSchema>;

constexpr std::size_t kMaxText = 128;
constexpr std::size_t kMaxDescription = 512;
constexpr std::size_t kMaxStringDefault = 4096;
constexpr std::size_t kMaxItems = 256;

SchemaResult Invalid(const std::string& message) {
    return SchemaResult::Failure("Plugins", "PLUGIN_SETTINGS_SCHEMA_INVALID", "插件设置描述：" + message);
}

bool ShortText(const Json& value, std::size_t limit, bool required) {
    if (!value.is_string()) return false;
    const auto& text = value.get_ref<const std::string&>();
    return text.size() <= limit && (!required || !text.empty());
}

bool FiniteNumber(const Json& value) {
    return value.is_number() && std::isfinite(value.get<double>());
}

} // namespace

const std::string* PluginSettingsSchema::DefaultOf(std::string_view key) const {
    const auto found = std::lower_bound(defaults.begin(), defaults.end(), key,
        [](const auto& entry, std::string_view wanted) { return entry.first < wanted; });
    return found != defaults.end() && found->first == key ? &found->second : nullptr;
}

Result<PluginSettingsSchema> ParsePluginSettingsSchema(std::string_view pluginId, std::span<const std::byte> bytes) {
    Json root;
    try {
        root = Json::parse(reinterpret_cast<const char*>(bytes.data()), reinterpret_cast<const char*>(bytes.data()) + bytes.size());
    } catch (const Json::exception&) {
        return Invalid("不是合法的 JSON。");
    }
    if (!root.is_object() || root.size() != 1 || !root.contains("fields") || !root["fields"].is_array())
        return Invalid("顶层要是只有 fields 一项的对象，fields 是列表。");
    const auto& fields = root["fields"];
    if (fields.empty() || fields.size() > kPluginSettingsMaxFields)
        return Invalid("fields 要有 1 到 " + std::to_string(kPluginSettingsMaxFields) + " 项。");

    static const std::set<std::string, std::less<>> known{"key", "type", "text", "default", "description", "min", "max", "step", "items"};
    Json layout{{"kind", "column"}, {"items", Json::array()}};
    PluginSettingsSchema schema;
    std::set<std::string, std::less<>> seen;
    for (std::size_t index = 0; index < fields.size(); ++index) {
        const auto& field = fields[index];
        const auto where = "第 " + std::to_string(index + 1) + " 个字段";
        if (!field.is_object()) return Invalid(where + "要是对象。");
        for (const auto& [name, value] : field.items())
            if (!known.contains(name)) return Invalid(where + "有不认识的项“" + name + "”。");
        if (!field.contains("key") || !field["key"].is_string()) return Invalid(where + "缺 key。");
        const auto key = field["key"].get<std::string>();
        const auto checked = PluginSettingsKey(pluginId, key);
        if (!checked.Succeeded()) return Invalid(where + "的键“" + key + "”不合法。");
        if (!seen.insert(key).second) return Invalid("键“" + key + "”重复。");
        const auto label = where + "（" + key + "）";
        if (!field.contains("type") || !field["type"].is_string()) return Invalid(label + "缺 type。");
        const auto type = field["type"].get<std::string>();
        if (type != "bool" && type != "integer" && type != "number" && type != "string" && type != "enum")
            return Invalid(label + "的 type 要是 bool、integer、number、string、enum 之一。");
        if (!field.contains("text") || !ShortText(field["text"], kMaxText, true))
            return Invalid(label + "的 text 要是 1 到 " + std::to_string(kMaxText) + " 字节的文字。");
        if (field.contains("description") && !ShortText(field["description"], kMaxDescription, false))
            return Invalid(label + "的 description 最长 " + std::to_string(kMaxDescription) + " 字节。");
        const bool numeric = type == "integer" || type == "number";
        for (const char* bound : {"min", "max", "step"}) {
            if (!field.contains(bound)) continue;
            if (!numeric) return Invalid(label + "：只有 integer、number 能写 " + bound + "。");
            if (!FiniteNumber(field[bound]) || (type == "integer" && !field[bound].is_number_integer()))
                return Invalid(label + "的 " + bound + " 要是" + (type == "integer" ? "整数" : "数") + "。");
        }
        if (field.contains("step") && field["step"].get<double>() <= 0) return Invalid(label + "的 step 要大于 0。");
        if (field.contains("min") && field.contains("max") && field["min"].get<double>() > field["max"].get<double>())
            return Invalid(label + "的 min 大于 max。");
        if (field.contains("items") != (type == "enum")) return Invalid(label + "：items 只给 enum，enum 必须有 items。");
        std::vector<Json> values;
        if (type == "enum") {
            const auto& items = field["items"];
            if (!items.is_array() || items.empty() || items.size() > kMaxItems)
                return Invalid(label + "的 items 要有 1 到 " + std::to_string(kMaxItems) + " 项。");
            for (const auto& item : items) {
                if (!item.is_object() || item.size() != 2 || !item.contains("value") || !item.contains("text")
                    || !(item["value"].is_string() || FiniteNumber(item["value"])) || !ShortText(item["text"], kMaxText, true))
                    return Invalid(label + "的每个 items 要写 value（文字或数）和 text。");
                if (std::find(values.begin(), values.end(), item["value"]) != values.end())
                    return Invalid(label + "的 items 里有重复的值。");
                values.push_back(item["value"]);
            }
        }
        if (!field.contains("default")) return Invalid(label + "缺 default。");
        const auto& value = field["default"];
        bool fits = false;
        if (type == "bool") fits = value.is_boolean();
        else if (type == "integer") fits = value.is_number_integer();
        else if (type == "number") fits = FiniteNumber(value);
        else if (type == "string") fits = value.is_string() && value.get_ref<const std::string&>().size() <= kMaxStringDefault;
        else fits = std::find(values.begin(), values.end(), value) != values.end();
        if (fits && numeric) {
            const auto number = value.get<double>();
            fits = !(field.contains("min") && number < field["min"].get<double>())
                && !(field.contains("max") && number > field["max"].get<double>());
        }
        if (!fits) return Invalid(label + "的 default 和类型或范围对不上。");

        Json prop{{"kind", "prop"}, {"key", key}, {"type", type}, {"text", field["text"]}, {"default", value}};
        for (const char* copied : {"min", "max", "step", "items"})
            if (field.contains(copied)) prop[copied] = field[copied];
        layout["items"].push_back(std::move(prop));
        if (field.contains("description") && !field["description"].get_ref<const std::string&>().empty())
            layout["items"].push_back(Json{{"kind", "label"}, {"text", field["description"]}, {"style", "muted"}});
        schema.defaults.emplace_back(key, value.dump());
    }
    std::sort(schema.defaults.begin(), schema.defaults.end());
    schema.layoutJson = layout.dump();
    return SchemaResult::Success(std::move(schema));
}

} // namespace War3Map::Plugins
