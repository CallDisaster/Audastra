#pragma once
// 插件的地图级设置：清单 contributes.mapSettings 指向的描述文件。值存在插件自有的地图成员里，
// 编辑器在地图设置页用原生控件画出来，撤销走地图设置撤销栈；助手和 MCP 用 map_plugin_settings_get/set 读写。
//
// 描述文件：
//   { "storage": { "format": "json" | "lines", "maxBytes": 65536, "header": {"key": "schema", "value": "1"},
//                  "order": ["键", ...] },
//     "page":    { "title": "...", "section": "...", "objectName": "...", "groups": [ {"title": "...", "fields": ["键"]} ] },
//     "fields":  [ 字段, ... ],
//     "checks":  [ {"code": "<大写插件 id>_...", "severity": "info" | "warning", "message": "...",
//                   "when": [ {"key": "...", "present": true} | {"key": "...", "equals": 值} ] } ] }
//
// 字段：{ "key", "type", "text", "description", "objectName", "always", "default", ... }
//   只影响界面的属性：number/integer 的 "step"、"prefix"、"suffix"，number 的 "wrap"；enum 与带 values 的 integer 的
//   "labels"（显示名，与 values 等长）；rawcodes 的 "objectType"、"removeText"；switch 的
//   "implied": {"value": 布尔, "when": [条件]}（不设置时实际按 value 生效，界面显示实际值）。
//   enum      "values": ["a", "b"]；值是字符串
//   number    "min"、"max"、"maxExclusive"、"decimals"（界面显示位数）、"quantize"（界面改值时取到的位数）
//   integer   "min"、"max"，或 "values": [128, 256]（只许这些值）
//   switch    开、关、不设置三态；值是布尔，不设置时没有这个键
//   string    "maxBytes"、"format": "modelPath"
//   rawcodes  四字符物编 ID 的集合，"maxItems"，按字节序排好、不重复；值是字符串数组，空集合等于不设置
//   tuple     "items": [number | integer | color | flag ...]；值是对象（按项的键）
//   table     "columns": 同 tuple 的项，再加只显示的派生列；"maxRows"。每行有 u64 的 id（十进制字符串），
//             新行的 id 是已有最大 id 加 1；值是按 id 升序的行数组，每行对象带 "id" 和各列
//   color     三个 0–1 浮点，值是 [r, g, b]；flag 只能是 tuple/table 的最后一项，值是布尔
//   列的 "default" 可以是数，也可以是宿主给的值：{"host": "map.centerX" | "map.centerY"}、
//   {"host": "groundHeight", "offset": 200}（这一行 x、y 处的地面高度加偏移）。
//   派生列 {"key": "...", "type": "number", "derived": "heightAboveGround"}：z 减去 (x, y) 处的地面高度，只显示，改它就改 z。
//
// 存储格式：
//   json   第三方插件用。成员是一个 JSON 对象；认识的键按描述校验，不认识的原样保留，写出时排在认识的键后面。
//   lines  只给声明了 legacy 成员的安装目录插件（沿用已有的文件写法）。每行“键=值”；第一行是 header；
//          tuple 用逗号连成一行，flag 开着时末尾写“,1”；table 每行写成“键.<id>=…”；数字是最短往返的定点十进制；
//          未知键、重复键、header 不对一律拒绝。
//
// 值在界面、工具和插件之间传 JSON 文本；规范形式里对象的键按字典序，always 字段总在。
#include "War3MapCore/Types.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Plugins {

enum class MapSettingType { Enum, Number, Integer, Switch, String, Rawcodes, Tuple, Table, Color, Flag };

struct MapSettingCondition {
    std::string key;
    bool present = false;       // {"present": true}
    std::string equalsJson;     // {"equals": 值}；空表示只看有没有设
};

struct MapSettingField {
    std::string key;
    MapSettingType type = MapSettingType::Number;
    std::string text, description, objectName;
    bool always = false;
    // 字段或列的默认值（JSON 文本）；没写时为空。宿主给的默认值见 hostDefault。
    std::string defaultJson;
    std::string hostDefault;  // map.centerX、map.centerY、groundHeight
    double hostOffset = 0;
    std::string derived;      // heightAboveGround：只显示的派生列
    std::optional<double> minimum, maximum;
    bool maximumExclusive = false;
    int decimals = -1;
    int quantize = -1;
    std::vector<std::string> values;
    std::vector<std::int64_t> integers;
    std::size_t maxBytes = 0, maxItems = 0;
    std::string format;
    std::vector<MapSettingField> items;  // tuple 的项、table 的列
    // 只影响界面、不影响存储的属性。
    double step = 0;                     // number、integer：微调步长；0 为控件默认
    std::string prefix, suffix;          // number、integer：数值框前后缀（如“°”）
    bool wrap = false;                   // number：到头回绕（方位角）
    std::vector<std::string> labels;     // enum、带 values 的 integer：每个值的显示名，与 values 一一对应
    std::string objectType;              // rawcodes：物编类别（unit、item、ability、buff、upgrade、doodad、destructable），界面显示头像和名字
    std::string removeText;              // rawcodes：“移除所选”按钮的文字
    // rawcodes 的 "inspector"：物体编辑器里给当前对象一个勾选（在不在这个集合里），文字 inspectorText，
    // objectName 只给沿用旧界面名字的安装目录插件。要写 objectType（只在这一类对象上显示）。
    std::string inspectorText, inspectorObjectName;
    // rawcodes、table：计数、添加、删除控件的 objectName。没写时是 objectName 加 Count、Add、Remove；
    // 只给沿用旧界面名字的安装目录插件（WarVK 填回旧页面的名字）。rawcodes 没有添加按钮，不写 addObjectName。
    std::string countObjectName, addObjectName, removeObjectName;
    // switch：不设置时实际按 impliedJson 生效的条件（如设了太阳方向时天体运行按关写出）。界面显示实际值，不改存储。
    std::vector<MapSettingCondition> impliedWhen;
    std::string impliedJson;
};

struct MapSettingCheck {
    std::string code, message;
    DiagnosticSeverity severity = DiagnosticSeverity::Warning;
    std::vector<MapSettingCondition> when;
};

struct MapSettingGroup {
    std::string title;
    std::vector<std::string> fields;
};

enum class MapSettingsFormat { Json, Lines };

struct PluginMapSettingsSchema {
    std::string pluginId;
    MapSettingsFormat format = MapSettingsFormat::Json;
    std::size_t maxBytes = 65536;
    std::string headerKey, headerValue;
    std::vector<std::string> order;  // 写出顺序：每个字段键恰好一次
    std::string title, section, objectName;
    std::vector<MapSettingGroup> groups;
    std::vector<MapSettingField> fields;
    std::vector<MapSettingCheck> checks;
    [[nodiscard]] const MapSettingField* Find(std::string_view key) const;
};

inline constexpr std::size_t kPluginMapSettingsMaxFields = 128;
inline constexpr std::size_t kPluginMapSettingsMaxBytes = 1024 * 1024;

// legacyAllowed：插件在安装目录并且清单声明了 legacy 成员时为真，才可以用 lines 格式和 objectName。
// 失败码 PLUGIN_MAP_SETTINGS_SCHEMA_INVALID，消息写明哪个字段哪里不对。
[[nodiscard]] Result<PluginMapSettingsSchema> ParsePluginMapSettingsSchema(std::string_view pluginId,
    std::span<const std::byte> bytes, bool legacyAllowed);

// 成员不存在时的值：只有 always 字段（取默认值）。
[[nodiscard]] std::string EmptyMapSettingsValue(const PluginMapSettingsSchema& schema);
// 读成员字节，得到规范的值 JSON 文本。
[[nodiscard]] Result<std::string> ParseMapSettingsMember(const PluginMapSettingsSchema& schema, std::span<const std::byte> bytes);
// 校验值并给出规范形式（键排序、always 补默认值、行按 id 排序、flag 补 false、空集合去掉）。
[[nodiscard]] Result<std::string> NormalizeMapSettingsValue(const PluginMapSettingsSchema& schema, std::string_view valueJson);
// 校验后写出成员字节。
[[nodiscard]] Result<std::vector<std::byte>> SerializeMapSettingsMember(const PluginMapSettingsSchema& schema,
    std::string_view valueJson);
// 两个值在规范形式下相等（数按值比，-0 等于 0）。任一个不合法时为假。
[[nodiscard]] bool SameMapSettingsValue(const PluginMapSettingsSchema& schema, std::string_view a, std::string_view b);
// 描述里 checks 的提醒（不阻止修改和保存）。
[[nodiscard]] std::vector<Diagnostic> EvaluateMapSettingsChecks(const PluginMapSettingsSchema& schema, std::string_view valueJson);
// switch 不设置、implied 的条件成立时实际生效的值（JSON 文本）；设了值或条件不成立时为空。
[[nodiscard]] std::optional<std::string> ImpliedMapSettingValue(const PluginMapSettingsSchema& schema, std::string_view valueJson,
    std::string_view key);
// 新行的 id：已有最大 id 加 1，没有行时为 1；已到 u64 上限时为空。
[[nodiscard]] std::optional<std::uint64_t> NextMapSettingsRowId(const PluginMapSettingsSchema& schema,
    std::string_view valueJson, std::string_view tableKey);

// 运行时登记的插件地图设置：官方插件包（登记插件包时，PluginEntries.h 的 InstalledMapSettings）和
// 加载成功的第三方插件（编辑器加载插件后登记）两层合起来。编辑器、MCP、命令行都查这一张。
struct PluginMapSettingsEntry {
    std::string pluginId, title, member;  // member：归档内路径
    PluginMapSettingsSchema schema;
};
using PluginMapSettingsEntries = std::vector<PluginMapSettingsEntry>;
// 第三方插件这一层（整层替换）；与官方插件重名的忽略。
void SetLoadedPluginMapSettings(PluginMapSettingsEntries entries);
[[nodiscard]] std::shared_ptr<const PluginMapSettingsEntries> RuntimePluginMapSettings();
[[nodiscard]] const PluginMapSettingsEntry* FindPluginMapSettings(const PluginMapSettingsEntries& entries, std::string_view pluginId);

} // namespace War3Map::Plugins
