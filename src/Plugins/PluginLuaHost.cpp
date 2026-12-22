#include "War3MapCore/Plugins/PluginLuaHost.h"

#include "War3MapCore/LuaSandbox/LuaSandbox.h"
#include "War3MapCore/Plugins/PluginConsent.h"
#include "War3MapCore/Plugins/PluginSettingsSchema.h"
#include "War3MapCore/Plugins/PluginState.h"
#include "War3MapCore/Text/JassString.h"
#include "War3MapCore/Text/ShortestDecimal.h"
#include "War3MapCore/Plugins/SlotRegistry.h"

#include "lauxlib.h"
#include "lualib.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <deque>
#include <exception>
#include <limits>
#include <set>
#include <utility>

namespace War3Map::Plugins {
namespace {

using Json = nlohmann::json;

constexpr std::string_view kSubsystem = "Plugins.Lua";
constexpr int kMaxDepth = 64;
constexpr int kHookInterval = 1000;  // 插件状态每 1000 条指令检查一次预算
constexpr std::size_t kMaxOperators = 64, kMaxPanels = 16, kMaxEvents = 32, kMaxQueuedEvents = 64;

// 注册表里的键：取这几个静态变量的地址。
const char kInternalKey = 0;  // 前导脚本返回的内部表（ops、panels、events、layout）
const char kHandlersKey = 0;  // main.lua 返回的表
const char kLoadedKey = 0;    // require 过的模块
const char kNullKey = 0;      // audastra.null 的轻量用户数据就是这个地址
const char kEmptyArrayKey = 0;  // audastra.emptyArray：交给编辑器时是 []（空表转出去是 {}）

bool IsLocalId(std::string_view id) {
    if (id.empty() || id.size() > 48 || id[0] < 'a' || id[0] > 'z') return false;
    return std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    });
}

bool IsEventId(std::string_view id) {
    if (id.empty() || id.size() > 64) return false;
    bool segmentStart = true;
    int segments = 1;
    for (const char c : id) {
        if (c == '.') {
            if (segmentStart) return false;
            segmentStart = true;
            ++segments;
            continue;
        }
        if (segmentStart && !(c >= 'a' && c <= 'z')) return false;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))) return false;
        segmentStart = false;
    }
    return !segmentStart && segments >= 2;
}

bool ValidUtf8(std::string_view text) {
    std::size_t i = 0;
    while (i < text.size()) {
        const auto c = static_cast<unsigned char>(text[i]);
        std::size_t extra = 0;
        std::uint32_t point = 0;
        if (c < 0x80) { ++i; continue; }
        if ((c & 0xE0) == 0xC0) { extra = 1; point = c & 0x1F; }
        else if ((c & 0xF0) == 0xE0) { extra = 2; point = c & 0x0F; }
        else if ((c & 0xF8) == 0xF0) { extra = 3; point = c & 0x07; }
        else return false;
        if (i + extra >= text.size()) return false;
        for (std::size_t k = 1; k <= extra; ++k) {
            const auto next = static_cast<unsigned char>(text[i + k]);
            if ((next & 0xC0) != 0x80) return false;
            point = (point << 6) | (next & 0x3F);
        }
        if ((extra == 1 && point < 0x80) || (extra == 2 && point < 0x800) || (extra == 3 && point < 0x10000)
            || point > 0x10FFFF || (point >= 0xD800 && point <= 0xDFFF)) return false;
        i += extra + 1;
    }
    return true;
}

// 日志、通知里的文字：不是 UTF-8 的字节换成 U+FFFD，不拒绝。
std::string Sanitize(std::string_view text) {
    if (ValidUtf8(text)) return std::string(text);
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size();) {
        std::size_t length = 1;
        const auto c = static_cast<unsigned char>(text[i]);
        if ((c & 0xE0) == 0xC0) length = 2;
        else if ((c & 0xF0) == 0xE0) length = 3;
        else if ((c & 0xF8) == 0xF0) length = 4;
        if (c >= 0x80 && (i + length > text.size() || !ValidUtf8(text.substr(i, length)))) {
            out += "\xEF\xBF\xBD";
            ++i;
            continue;
        }
        out.append(text.substr(i, length));
        i += length;
    }
    return out;
}

int ClampInt(std::size_t value) {
    return static_cast<int>(std::min<std::size_t>(value, static_cast<std::size_t>((std::numeric_limits<int>::max)())));
}

std::string_view ToView(lua_State* L, int index) {
    std::size_t size = 0;
    const char* text = lua_tolstring(L, index, &size);
    return text ? std::string_view(text, size) : std::string_view{};
}

// 路径：相对插件根，“/”分隔，每段非空、不是 . 或 ..，不含反斜杠、冒号和控制字符。
bool ValidRelativePath(std::string_view path) {
    if (path.empty() || path.size() > 260 || path.front() == '/') return false;
    std::size_t start = 0;
    while (start <= path.size()) {
        const auto end = std::min(path.find('/', start), path.size());
        const auto segment = path.substr(start, end - start);
        if (segment.empty() || segment == "." || segment == "..") return false;
        for (const char c : segment)
            if (static_cast<unsigned char>(c) < 0x20 || c == '\\' || c == ':') return false;
        start = end + 1;
    }
    return true;
}

bool RetainedExtension(std::string_view path) {
    const auto dot = path.rfind('.');
    if (dot == std::string_view::npos) return false;
    std::string extension(path.substr(dot + 1));
    std::transform(extension.begin(), extension.end(), extension.begin(),
        [](unsigned char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c); });
    return extension == "lua" || extension == "json" || extension == "txt" || extension == "md" || extension == "ini"
        || extension == "csv";
}

} // namespace

std::string_view PluginLogLevelName(PluginLogLevel level) {
    switch (level) {
    case PluginLogLevel::Info: return "info";
    case PluginLogLevel::Warning: return "warning";
    case PluginLogLevel::Error: return "error";
    }
    return "info";
}

struct PluginLuaHost::State {
    LuaSandbox::Budget budget;
    lua_State* lua = nullptr;
    PluginManifest manifest;
    std::string version;
    PluginFiles files;
    std::size_t retainedBytes = 0;
    std::string moduleRoot;  // 入口所在目录，带结尾的“/”；入口在根目录时为空
    PluginLuaLimits limits;
    PluginLuaServices services;
    std::vector<PluginOperator> operators;
    std::vector<PluginPanel> panels;
    std::vector<std::string> events;
    std::optional<PluginSettingsSchema> settingsSchema;  // 清单声明了设置描述时才有
    std::vector<PluginAgentTool> agentTools;
    std::set<std::string, std::less<>> handlers;
    std::vector<std::string> requiring;
    std::deque<std::pair<std::string, std::string>> queued;
    std::size_t logBytes = 0;
    bool logTruncated = false;
    bool loading = true;
    int depth = 0;

    ~State() {
        if (!lua) return;
        // 元表不能带 __gc，关闭时没有插件代码要跑；仍给一份小预算兜底。
        budget.Arm(1'000'000, std::chrono::milliseconds(500));
        lua_close(lua);
    }

    void Log(PluginLogLevel level, std::string_view text) {
        if (!services.log) return;
        if (logBytes >= limits.logBytesPerCall) {
            if (!logTruncated) services.log(PluginLogLevel::Warning, "（这次调用写的日志太多，后面的已省略）");
            logTruncated = true;
            return;
        }
        // 单条也截到这次调用剩下的额度，一次写很长的一条不会整段进日志文件。
        const auto room = limits.logBytesPerCall - logBytes;
        if (text.size() > room) {
            text = text.substr(0, room);
            logTruncated = true;
        }
        logBytes += text.size();
        services.log(level, Sanitize(text));
        if (logTruncated) services.log(PluginLogLevel::Warning, "（这次调用写的日志太多，后面的已省略）");
    }
};

namespace {

using State = PluginLuaHost::State;

State& StateOf(lua_State* L) {
    return *static_cast<State*>(LuaSandbox::BudgetOf(L).owner);
}

// ---- Lua 值与 JSON ----

// 一次转换的开销：每个节点都计步（按 256 个一批），字节边转边累计，超过单值上限立刻停。
// 只在最后 dump 时才查大小的话，共享子表（{t, t} 套 40 层）或同一个大字符串引用几千次，C++ 一侧会先复制到几十 GB。
struct JsonCost {
    std::size_t nodes = 0;
    std::size_t bytes = 0;
    std::size_t limit = 0;
};

void Account(lua_State* L, JsonCost& cost, std::size_t bytes) {
    cost.bytes += bytes + 8;
    if (cost.bytes > cost.limit) luaL_error(L, "交给编辑器的值太大（超过 %d 字节）。", ClampInt(cost.limit));
    if ((++cost.nodes & 255u) == 0) LuaSandbox::Charge(L, 256);
}

Json ToJsonCounted(lua_State* L, int index, int depth, JsonCost& cost);

Json ToJson(lua_State* L, int index, int depth) {
    JsonCost cost;
    cost.limit = StateOf(L).limits.valueBytes;
    return ToJsonCounted(L, index, depth, cost);
}

Json ToJsonCounted(lua_State* L, int index, int depth, JsonCost& cost) {
    index = lua_absindex(L, index);
    const auto type = lua_type(L, index);
    std::size_t length = 0;
    if (type == LUA_TSTRING) lua_tolstring(L, index, &length);
    Account(L, cost, length);
    switch (type) {
    case LUA_TNIL:
        return nullptr;
    case LUA_TBOOLEAN:
        return lua_toboolean(L, index) != 0;
    case LUA_TNUMBER: {
        if (lua_isinteger(L, index)) return static_cast<std::int64_t>(lua_tointeger(L, index));
        const double number = lua_tonumber(L, index);
        if (!std::isfinite(number)) luaL_error(L, "不能把无穷大或 NaN 交给编辑器。");
        return number;
    }
    case LUA_TSTRING: {
        const auto text = ToView(L, index);
        if (!ValidUtf8(text)) luaL_error(L, "交给编辑器的字符串必须是 UTF-8。");
        return std::string(text);
    }
    case LUA_TLIGHTUSERDATA:
        if (lua_touserdata(L, index) == static_cast<const void*>(&kNullKey)) return nullptr;
        if (lua_touserdata(L, index) == static_cast<const void*>(&kEmptyArrayKey)) return Json::array();
        break;
    case LUA_TTABLE: {
        if (depth >= kMaxDepth) luaL_error(L, "交给编辑器的表嵌套太深（超过 %d 层）。", kMaxDepth);
        luaL_checkstack(L, 4, "表嵌套太深");
        std::size_t count = 0;
        lua_Integer maxKey = 0;
        bool sequence = true;
        lua_pushnil(L);
        while (lua_next(L, index) != 0) {
            if ((++count & 255u) == 0) LuaSandbox::Charge(L, 256);
            if (lua_type(L, -2) == LUA_TNUMBER && lua_isinteger(L, -2) && lua_tointeger(L, -2) >= 1)
                maxKey = std::max(maxKey, lua_tointeger(L, -2));
            else sequence = false;
            lua_pop(L, 1);
        }
        if (count == 0) return Json::object();
        if (sequence) {
            if (maxKey != static_cast<lua_Integer>(count)) luaL_error(L, "数组的下标必须从 1 起连续（不能有空洞）。");
            Json array = Json::array();
            for (lua_Integer i = 1; i <= maxKey; ++i) {
                lua_rawgeti(L, index, i);
                array.push_back(ToJsonCounted(L, -1, depth + 1, cost));
                lua_pop(L, 1);
            }
            return array;
        }
        Json object = Json::object();
        lua_pushnil(L);
        while (lua_next(L, index) != 0) {
            if (lua_type(L, -2) != LUA_TSTRING) luaL_error(L, "表里既有数组项又有命名键，或键不是字符串，不能转成 JSON。");
            const auto key = ToView(L, -2);
            if (!ValidUtf8(key)) luaL_error(L, "表的键必须是 UTF-8。");
            Account(L, cost, key.size());
            object[std::string(key)] = ToJsonCounted(L, -1, depth + 1, cost);
            lua_pop(L, 1);
        }
        return object;
    }
    default:
        break;
    }
    luaL_error(L, "%s 不能交给编辑器（只能是 nil、布尔、数字、字符串、表、audastra.null 或 audastra.emptyArray）。", luaL_typename(L, index));
    return nullptr;
}

std::string DumpJson(lua_State* L, const Json& value) {
    auto text = value.dump(-1, ' ', false, Json::error_handler_t::replace);
    if (text.size() > StateOf(L).limits.valueBytes)
        luaL_error(L, "交给编辑器的值太大（%d 字节，上限 %d）。", ClampInt(text.size()), ClampInt(StateOf(L).limits.valueBytes));
    return text;
}

void PushJson(lua_State* L, const Json& value, int depth) {
    if (depth >= kMaxDepth) luaL_error(L, "编辑器交来的值嵌套太深。");
    luaL_checkstack(L, 3, "值嵌套太深");
    switch (value.type()) {
    case Json::value_t::null:
    case Json::value_t::discarded:
        lua_pushlightuserdata(L, const_cast<char*>(&kNullKey));
        return;
    case Json::value_t::boolean:
        lua_pushboolean(L, value.get<bool>() ? 1 : 0);
        return;
    case Json::value_t::number_integer:
        lua_pushinteger(L, static_cast<lua_Integer>(value.get<std::int64_t>()));
        return;
    case Json::value_t::number_unsigned: {
        const auto number = value.get<std::uint64_t>();
        if (number <= static_cast<std::uint64_t>(LUA_MAXINTEGER)) lua_pushinteger(L, static_cast<lua_Integer>(number));
        else lua_pushnumber(L, static_cast<lua_Number>(number));
        return;
    }
    case Json::value_t::number_float:
        lua_pushnumber(L, value.get<double>());
        return;
    case Json::value_t::string: {
        const auto& text = value.get_ref<const std::string&>();
        lua_pushlstring(L, text.data(), text.size());
        return;
    }
    case Json::value_t::binary:
        lua_pushlightuserdata(L, const_cast<char*>(&kNullKey));
        return;
    case Json::value_t::array: {
        lua_createtable(L, ClampInt(value.size()), 0);
        lua_Integer i = 0;
        for (const auto& item : value) {
            PushJson(L, item, depth + 1);
            lua_rawseti(L, -2, ++i);
        }
        return;
    }
    case Json::value_t::object: {
        lua_createtable(L, 0, ClampInt(value.size()));
        for (const auto& [key, item] : value.items()) {
            lua_pushlstring(L, key.data(), key.size());
            PushJson(L, item, depth + 1);
            lua_rawset(L, -3);
        }
        return;
    }
    }
    lua_pushnil(L);
}

void PushJsonText(lua_State* L, std::string_view text) {
    if (text.size() > StateOf(L).limits.valueBytes) luaL_error(L, "编辑器交来的值太大。");
    if (text.empty()) { lua_createtable(L, 0, 0); return; }
    auto value = Json::parse(text.begin(), text.end(), nullptr, false);
    if (value.is_discarded()) luaL_error(L, "编辑器交来的值不是合法的 JSON。");
    PushJson(L, value, 0);
}

// ---- 宿主函数（host 表，只交给前导脚本） ----

PluginLogLevel ParseLevel(std::string_view level) {
    if (level == "warning" || level == "warn") return PluginLogLevel::Warning;
    if (level == "error") return PluginLogLevel::Error;
    return PluginLogLevel::Info;
}

int HostLog(lua_State* L) {
    auto& state = StateOf(L);
    const auto level = ParseLevel(ToView(L, 1));
    std::size_t size = 0;
    const char* text = luaL_tolstring(L, 2, &size);
    state.Log(level, std::string_view(text, size));
    return 0;
}

int Print(lua_State* L) {
    auto& state = StateOf(L);
    std::string line;
    const int count = lua_gettop(L);
    for (int i = 1; i <= count; ++i) {
        std::size_t size = 0;
        const char* text = luaL_tolstring(L, i, &size);
        if (i > 1) line += '\t';
        line.append(text, std::min<std::size_t>(size, state.limits.logBytesPerCall));
        lua_pop(L, 1);
        if (line.size() >= state.limits.logBytesPerCall) break;
    }
    state.Log(PluginLogLevel::Info, line);
    return 0;
}

int HostNotify(lua_State* L) {
    auto& state = StateOf(L);
    const auto level = ParseLevel(ToView(L, 1));
    std::size_t titleSize = 0, textSize = 0;
    const char* title = luaL_tolstring(L, 2, &titleSize);
    const char* text = luaL_tolstring(L, 3, &textSize);
    if (!state.services.notify) return luaL_error(L, "这个环境不提供通知。");
    const auto cleanTitle = Sanitize(std::string_view(title, std::min<std::size_t>(titleSize, 200)));
    const auto cleanText = Sanitize(std::string_view(text, std::min<std::size_t>(textSize, 2000)));
    bool failed = false;
    try { state.services.notify(level, cleanTitle, cleanText); } catch (...) { failed = true; }
    if (failed) return luaL_error(L, "编辑器发通知失败。");
    return 0;
}

std::string FirstMessage(const std::vector<Diagnostic>& diagnostics, std::string_view fallback) {
    for (const auto& diagnostic : diagnostics)
        if (diagnostic.severity == DiagnosticSeverity::Error) return diagnostic.code + "：" + diagnostic.message;
    return std::string(fallback);
}

int HostCallTool(lua_State* L) {
    auto& state = StateOf(L);
    const auto name = std::string(luaL_checkstring(L, 1));
    if (!lua_isnoneornil(L, 2)) luaL_checktype(L, 2, LUA_TTABLE);
    const auto arguments = lua_isnoneornil(L, 2) ? std::string("{}") : DumpJson(L, ToJson(L, 2, 0));
    if (arguments.front() != '{') return luaL_error(L, "工具参数必须是键值表。");
    if (!state.services.callTool) {
        lua_pushnil(L);
        lua_pushliteral(L, "这个环境不提供编辑器工具。");
        return 2;
    }
    Result<std::string> result;
    std::string failure;
    try {
        result = state.services.callTool(name, arguments);
    } catch (const std::exception& error) {
        failure = error.what();
    } catch (...) {
        failure = "编辑器工具执行时出错。";
    }
    if (!failure.empty()) {
        lua_pushnil(L);
        lua_pushlstring(L, failure.data(), failure.size());
        return 2;
    }
    if (!result.Succeeded() || !result.value) {
        const auto message = FirstMessage(result.diagnostics, "工具“" + name + "”执行失败。");
        lua_pushnil(L);
        lua_pushlstring(L, message.data(), message.size());
        return 2;
    }
    PushJsonText(L, *result.value);
    return 1;
}

int HostSettingGet(lua_State* L) {
    auto& state = StateOf(L);
    const auto key = PluginSettingsKey(state.manifest.id, luaL_checkstring(L, 1));
    if (!key.Succeeded() || !key.value) return luaL_error(L, "%s", FirstMessage(key.diagnostics, "设置键不合法。").c_str());
    if (!state.services.settingGet) return luaL_error(L, "这个环境不提供插件设置。");
    std::optional<std::string> value;
    bool failed = false;
    try { value = state.services.settingGet(*key.value); } catch (...) { failed = true; }
    if (failed) return luaL_error(L, "读插件设置失败。");
    // 没设过的键按设置描述里的默认值读。
    if (!value && state.settingsSchema)
        if (const auto* fallback = state.settingsSchema->DefaultOf(luaL_checkstring(L, 1))) value = *fallback;
    if (!value) { lua_pushnil(L); return 1; }
    PushJsonText(L, *value);
    return 1;
}

int HostSettingSet(lua_State* L) {
    auto& state = StateOf(L);
    const auto key = PluginSettingsKey(state.manifest.id, luaL_checkstring(L, 1));
    if (!key.Succeeded() || !key.value) return luaL_error(L, "%s", FirstMessage(key.diagnostics, "设置键不合法。").c_str());
    if (!state.services.settingSet) return luaL_error(L, "这个环境不提供插件设置。");
    const auto value = DumpJson(L, ToJson(L, 2, 0));
    Status status;
    bool failed = false;
    try { status = state.services.settingSet(*key.value, value); } catch (...) { failed = true; }
    if (failed || !status.Succeeded()) {
        const auto message = failed ? std::string("写插件设置失败。") : FirstMessage(status.diagnostics, "写插件设置失败。");
        lua_pushnil(L);
        lua_pushlstring(L, message.data(), message.size());
        return 2;
    }
    BumpPluginRevision(state.manifest.id);
    lua_pushboolean(L, 1);
    return 1;
}

// 状态区（PluginState.h）：值按 JSON 进出；写失败返回 nil 和原因，不抛错。
int HostStateGet(lua_State* L) {
    auto& state = StateOf(L);
    const std::string_view key = luaL_checkstring(L, 1);
    if (!IsPluginStateKey(key)) return luaL_error(L, "状态区的键不合法：%s", std::string(key).c_str());
    const auto value = state.services.state ? state.services.state->Get(key) : PluginStateGet(state.manifest.id, key);
    if (!value) { lua_pushnil(L); return 1; }
    PushJsonText(L, *value);
    return 1;
}

int HostStateSet(lua_State* L) {
    auto& state = StateOf(L);
    const std::string_view key = luaL_checkstring(L, 1);
    const auto value = lua_isnoneornil(L, 2) ? std::string("null") : DumpJson(L, ToJson(L, 2, 0));
    const auto status = state.services.state ? state.services.state->Set(key, value) : PluginStateSet(state.manifest.id, key, value);
    if (!status.Succeeded()) {
        const auto message = FirstMessage(status.diagnostics, "写状态区失败。");
        lua_pushnil(L);
        lua_pushlstring(L, message.data(), message.size());
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

// audastra.format：数字和字符串的写法都用编辑器自己的函数，插件的 Lua 不另写一份（渲染会话 12-16）。
// 数按 double 处理：整数先转 double，绝对值超过 2^53 的整数报错（转了会变值）；写不出的值返回 nil 和原因。
double FormatNumberArgument(lua_State* L, int index, const char* function) {
    if (lua_isinteger(L, index)) {
        const auto integer = lua_tointeger(L, index);
        constexpr lua_Integer kExact = lua_Integer{1} << 53;
        if (integer > kExact || integer < -kExact) luaL_error(L, "%s：整数 %I 超过 2^53，转成浮点数会变值。", function, integer);
        return static_cast<double>(integer);
    }
    return luaL_checknumber(L, index);
}

int PushFormatted(lua_State* L, const std::string& text, const char* why) {
    if (text.empty()) {
        lua_pushnil(L);
        lua_pushstring(L, why);
        return 2;
    }
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

// 最短往返定点写法（Text::ShortestDecimal），和编辑器写设置文件、生成命令用的同一种。
int HostFormatShortest(lua_State* L) {
    const auto value = FormatNumberArgument(L, 1, "format.shortest");
    return PushFormatted(L, std::isfinite(value) ? Text::ShortestDecimal(value) : std::string{}, "写不出这个数（非有限值或绝对值太大）。");
}

// 给定位数的定点写法，去掉末尾的 0，负零写成 0（Text::TrimmedFixedDecimal）。位数 1–17。
int HostFormatFixed(lua_State* L) {
    const auto value = FormatNumberArgument(L, 1, "format.fixed");
    const auto digits = luaL_checkinteger(L, 2);
    if (digits < 1 || digits > 17) return luaL_error(L, "format.fixed：位数只能是 1–17。");
    return PushFormatted(L, std::isfinite(value) ? Text::TrimmedFixedDecimal(value, static_cast<int>(digits)) : std::string{},
        "写不出这个数（非有限值或绝对值太大）。");
}

// 读定点十进制（Text::ParseFixedDecimal）：不收指数、十六进制、正号和空白，最多 32 个字符，结果是有限值；读不了返回 nil 和原因。
int HostFormatParseFixed(lua_State* L) {
    std::size_t size = 0;
    const char* text = luaL_checklstring(L, 1, &size);
    double value = 0;
    if (!Text::ParseFixedDecimal(std::string_view(text, size), value)) {
        lua_pushnil(L);
        lua_pushstring(L, "不是定点十进制数。");
        return 2;
    }
    lua_pushnumber(L, value);
    return 1;
}

// JASS 字符串字面量（Text::QuoteJassString）：外加双引号，反斜杠和双引号前加反斜杠。
int HostFormatJassString(lua_State* L) {
    std::size_t size = 0;
    const char* text = luaL_checklstring(L, 1, &size);
    const auto quoted = Text::QuoteJassString(std::string_view(text, size));
    lua_pushlstring(L, quoted.data(), quoted.size());
    return 1;
}

int HostMapSettingsGet(lua_State* L) {
    auto& state = StateOf(L);
    if (!state.services.mapSettingsGet) return luaL_error(L, "插件清单没有声明 mapSettings，没有自己的地图设置。");
    Result<std::string> value;
    bool failed = false;
    try { value = state.services.mapSettingsGet(); } catch (...) { failed = true; }
    if (failed || !value.Succeeded() || !value.value) {
        const auto message = failed ? std::string("读地图设置失败。") : FirstMessage(value.diagnostics, "读地图设置失败。");
        lua_pushnil(L);
        lua_pushlstring(L, message.data(), message.size());
        return 2;
    }
    PushJsonText(L, *value.value);
    return 1;
}

int HostMapSettingsSet(lua_State* L) {
    auto& state = StateOf(L);
    if (!state.services.mapSettingsSet) return luaL_error(L, "插件清单没有声明 mapSettings，没有自己的地图设置。");
    luaL_checktype(L, 1, LUA_TTABLE);
    const auto value = DumpJson(L, ToJson(L, 1, 0));
    Status status;
    bool failed = false;
    try { status = state.services.mapSettingsSet(value); } catch (...) { failed = true; }
    if (failed || !status.Succeeded()) {
        const auto message = failed ? std::string("写地图设置失败。") : FirstMessage(status.diagnostics, "写地图设置失败。");
        lua_pushnil(L);
        lua_pushlstring(L, message.data(), message.size());
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

int HostWorldMarkersSet(lua_State* L) {
    auto& state = StateOf(L);
    if (!state.services.worldMarkersSet) return luaL_error(L, "这个环境没有世界页，不能画标记。");
    luaL_checktype(L, 1, LUA_TTABLE);
    const auto value = DumpJson(L, ToJson(L, 1, 0));
    Status status;
    bool failed = false;
    try { status = state.services.worldMarkersSet(value); } catch (...) { failed = true; }
    if (failed || !status.Succeeded()) {
        const auto message = failed ? std::string("画世界页标记失败。") : FirstMessage(status.diagnostics, "画世界页标记失败。");
        lua_pushnil(L);
        lua_pushlstring(L, message.data(), message.size());
        return 2;
    }
    lua_pushboolean(L, 1);
    return 1;
}

int HostSaveRead(lua_State* L) {
    auto& state = StateOf(L);
    if (!state.services.saveRead) return luaL_error(L, "audastra.save.read 只能在保存检查里用。");
    luaL_checkstring(L, 1);
    Result<std::optional<std::string>> value;
    bool failed = false;
    try { value = state.services.saveRead(ToView(L, 1)); } catch (...) { failed = true; }
    if (failed || !value.Succeeded() || !value.value || !value.value->has_value()) {
        const auto message = failed ? std::string("读地图成员失败。") : FirstMessage(value.diagnostics, "地图里没有这个成员。");
        lua_pushnil(L);
        lua_pushlstring(L, message.data(), message.size());
        return 2;
    }
    const auto& text = **value.value;
    LuaSandbox::Charge(L, text.size() / 64 + 1);
    lua_pushlstring(L, text.data(), text.size());
    return 1;
}

int HostSelection(lua_State* L) {
    auto& state = StateOf(L);
    if (!state.services.selection) { lua_createtable(L, 0, 0); return 1; }
    std::string text;
    bool failed = false;
    try { text = state.services.selection(); } catch (...) { failed = true; }
    if (failed) return luaL_error(L, "读当前选择失败。");
    PushJsonText(L, text);
    return 1;
}

int HostRead(lua_State* L) {
    auto& state = StateOf(L);
    luaL_checkstring(L, 1);
    const auto path = ToView(L, 1);
    if (!ValidRelativePath(path)) return luaL_error(L, "插件文件路径不合法：%s", std::string(path).c_str());
    const auto found = state.files.find(path);
    if (found == state.files.end()) {
        lua_pushnil(L);
        lua_pushfstring(L, "插件里没有文件 %s（只能读 lua、json、txt、md、ini、csv）。", std::string(path).c_str());
        return 2;
    }
    LuaSandbox::Charge(L, found->second.size() / 64 + 1);
    lua_pushlstring(L, reinterpret_cast<const char*>(found->second.data()), found->second.size());
    return 1;
}

// ---- 登记 ----

[[noreturn]] void DeclareError(lua_State* L, const std::string& message) {
    luaL_error(L, "%s", message.c_str());
    std::terminate();  // luaL_error 不返回
}

std::string StringField(lua_State* L, const Json& spec, const char* key, std::size_t maxBytes, bool required) {
    const auto found = spec.find(key);
    if (found == spec.end() || found->is_null()) {
        if (required) DeclareError(L, std::string("缺少 ") + key + "。");
        return {};
    }
    if (!found->is_string()) DeclareError(L, std::string(key) + " 必须是字符串。");
    const auto& text = found->get_ref<const std::string&>();
    if (required && text.empty()) DeclareError(L, std::string(key) + " 不能为空。");
    if (text.size() > maxBytes) DeclareError(L, std::string(key) + " 太长。");
    return text;
}

void CheckKeys(lua_State* L, const Json& spec, std::initializer_list<std::string_view> allowed, std::string_view what) {
    for (const auto& [key, value] : spec.items()) {
        (void)value;
        if (std::find(allowed.begin(), allowed.end(), key) == allowed.end())
            DeclareError(L, std::string(what) + "里有不认识的字段“" + key + "”。");
    }
}

// pick = "point"，或 {kinds = {"units", "doodads"}, hint = "……", keep = true}。
PluginPick ParsePick(lua_State* L, const Json& value) {
    PluginPick pick;
    const auto add = [&](const Json& kind) {
        static constexpr std::string_view kKinds[] = {"point", "units", "doodads", "regions", "cameras"};
        if (!kind.is_string() || std::find(std::begin(kKinds), std::end(kKinds), kind.get_ref<const std::string&>()) == std::end(kKinds))
            DeclareError(L, "pick 的种类只能是 point、units、doodads、regions、cameras。");
        const auto& name = kind.get_ref<const std::string&>();
        if (std::find(pick.kinds.begin(), pick.kinds.end(), name) == pick.kinds.end()) pick.kinds.push_back(name);
    };
    if (value.is_string()) {
        add(value);
    } else if (value.is_object()) {
        CheckKeys(L, value, {"kinds", "hint", "keep"}, "pick");
        const auto kinds = value.find("kinds");
        if (kinds == value.end() || !(kinds->is_string() || (kinds->is_array() && !kinds->empty())))
            DeclareError(L, "pick 要写 kinds：要点什么。");
        if (kinds->is_string()) add(*kinds);
        else for (const auto& kind : *kinds) add(kind);
        pick.hint = StringField(L, value, "hint", 60, false);
        if (const auto keep = value.find("keep"); keep != value.end() && !keep->is_null()) {
            if (!keep->is_boolean()) DeclareError(L, "pick 的 keep 必须是布尔值。");
            pick.keep = keep->get<bool>();
        }
    } else {
        DeclareError(L, "pick 写成种类名，或 {kinds, hint, keep}。");
    }
    return pick;
}

PluginPlacement ParsePlacement(lua_State* L, const Json& item) {
    PluginPlacement placement;
    if (item.is_string()) {
        placement.slot = item.get<std::string>();
    } else if (item.is_object()) {
        CheckKeys(L, item, {"slot", "group", "order"}, "menus 的一项");
        placement.slot = StringField(L, item, "slot", 64, true);
        placement.group = StringField(L, item, "group", 32, false);
        if (const auto order = item.find("order"); order != item.end() && !order->is_null()) {
            if (!order->is_number_integer()) DeclareError(L, "menus 的 order 必须是整数。");
            const auto value = order->get<std::int64_t>();
            if (value < -SlotRegistry::kOrderLimit || value > SlotRegistry::kOrderLimit)
                DeclareError(L, "menus 的 order 超出范围。");
            placement.order = static_cast<int>(value);
        }
    } else {
        DeclareError(L, "menus 的每一项是插槽 id，或 {slot, group, order}。");
    }
    if (!IsValidSlotId(placement.slot)) DeclareError(L, "插槽 id 不合法：" + placement.slot);
    return placement;
}

int HostDeclare(lua_State* L) {
    auto& state = StateOf(L);
    const auto kind = std::string(luaL_checkstring(L, 1));
    if (!state.loading) return luaL_error(L, "只能在 main.lua 加载时登记%s。", kind.c_str());
    if (kind == "event") {
        const auto name = std::string(luaL_checkstring(L, 2));
        if (!IsEventId(name)) return luaL_error(L, "事件 id 不合法：%s", name.c_str());
        if (std::find(state.events.begin(), state.events.end(), name) == state.events.end()) {
            if (state.events.size() >= kMaxEvents) return luaL_error(L, "订阅的事件太多（上限 %d 种）。", static_cast<int>(kMaxEvents));
            state.events.push_back(name);
        }
        return 0;
    }
    luaL_checktype(L, 2, LUA_TTABLE);
    const auto spec = ToJson(L, 2, 0);
    if (!spec.is_object()) return luaL_error(L, "登记内容必须是键值表。");
    if (kind == "operator") {
        CheckKeys(L, spec, {"id", "title", "description", "menus", "shortcut", "hasPoll", "pick"}, "操作");
        PluginOperator op;
        op.id = StringField(L, spec, "id", 48, true);
        if (!IsLocalId(op.id)) return luaL_error(L, "操作 id 只能用小写字母、数字、- 和 _，以字母开头：%s", op.id.c_str());
        op.title = StringField(L, spec, "title", 120, true);
        op.description = StringField(L, spec, "description", 1000, false);
        op.shortcut = StringField(L, spec, "shortcut", 32, false);
        if (const auto menus = spec.find("menus"); menus != spec.end() && !menus->is_null()) {
            if (menus->is_string()) op.placements.push_back(ParsePlacement(L, *menus));
            else if (menus->is_array()) for (const auto& item : *menus) op.placements.push_back(ParsePlacement(L, item));
            else if (!(menus->is_object() && menus->empty())) return luaL_error(L, "menus 必须是插槽 id 的数组。");
            if (op.placements.size() > 16) return luaL_error(L, "一个操作最多放在 16 个位置。");
        }
        if (const auto poll = spec.find("hasPoll"); poll != spec.end() && poll->is_boolean()) op.hasPoll = poll->get<bool>();
        if (const auto pick = spec.find("pick"); pick != spec.end() && !pick->is_null()) op.pick = ParsePick(L, *pick);
        const auto same = [&](const PluginOperator& other) { return other.id == op.id; };
        if (std::any_of(state.operators.begin(), state.operators.end(), same))
            return luaL_error(L, "操作 id 重复：%s", op.id.c_str());
        if (state.operators.size() >= kMaxOperators)
            return luaL_error(L, "操作太多（上限 %d 个）。", static_cast<int>(kMaxOperators));
        state.operators.push_back(std::move(op));
        return 0;
    }
    if (kind == "panel") {
        CheckKeys(L, spec, {"id", "title", "host", "side", "redrawOn"}, "面板");
        PluginPanel panel;
        panel.id = StringField(L, spec, "id", 48, true);
        if (!IsLocalId(panel.id)) return luaL_error(L, "面板 id 只能用小写字母、数字、- 和 _，以字母开头：%s", panel.id.c_str());
        panel.title = StringField(L, spec, "title", 120, true);
        if (auto host = StringField(L, spec, "host", 16, false); !host.empty()) panel.host = std::move(host);
        if (panel.host != "shell" && panel.host != "world" && panel.host != "triggers" && panel.host != "objects")
            return luaL_error(L, "面板 host 只能是 shell、world、triggers、objects：%s", panel.host.c_str());
        if (auto side = StringField(L, spec, "side", 16, false); !side.empty()) panel.side = std::move(side);
        if (panel.side != "left" && panel.side != "right" && panel.side != "bottom")
            return luaL_error(L, "面板 side 只能是 left、right、bottom：%s", panel.side.c_str());
        if (const auto redraw = spec.find("redrawOn"); redraw != spec.end() && !redraw->is_null()) {
            if (redraw->is_array()) {
                for (const auto& item : *redraw) {
                    if (!item.is_string() || !IsEventId(item.get<std::string>()))
                        return luaL_error(L, "redrawOn 里只能写事件 id。");
                    panel.redrawOn.push_back(item.get<std::string>());
                }
            } else if (!(redraw->is_object() && redraw->empty())) {
                return luaL_error(L, "redrawOn 必须是事件 id 的数组。");
            }
        }
        const auto same = [&](const PluginPanel& other) { return other.id == panel.id; };
        if (std::any_of(state.panels.begin(), state.panels.end(), same))
            return luaL_error(L, "面板 id 重复：%s", panel.id.c_str());
        if (state.panels.size() >= kMaxPanels) return luaL_error(L, "面板太多（上限 %d 个）。", static_cast<int>(kMaxPanels));
        state.panels.push_back(std::move(panel));
        return 0;
    }
    return luaL_error(L, "不认识的登记类型：%s", kind.c_str());
}

// ---- require：只读入口目录下、加载时交进来的 .lua ----

bool ValidModuleName(std::string_view name) {
    if (name.empty() || name.size() > 128) return false;
    bool segmentStart = true;
    for (const char c : name) {
        if (c == '.') {
            if (segmentStart) return false;
            segmentStart = true;
            continue;
        }
        const bool letter = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
        if (!letter && !(c >= '0' && c <= '9')) return false;
        if (segmentStart && !letter) return false;
        segmentStart = false;
    }
    return !segmentStart;
}

void LoadChunk(lua_State* L, State& state, std::string_view path) {
    const auto found = state.files.find(path);
    if (found == state.files.end()) luaL_error(L, "插件里没有 %s。", std::string(path).c_str());
    const std::string chunk = "@" + state.manifest.id + "/" + std::string(path);
    const auto& bytes = found->second;
    LuaSandbox::Charge(L, bytes.size() / 16 + 1);
    if (luaL_loadbufferx(L, reinterpret_cast<const char*>(bytes.data()), bytes.size(), chunk.c_str(), "t") != LUA_OK)
        lua_error(L);
}

struct RequireGuard {
    std::vector<std::string>& stack;
    ~RequireGuard() { stack.pop_back(); }
};

int Require(lua_State* L) {
    auto& state = StateOf(L);
    const auto name = std::string(luaL_checkstring(L, 1));
    if (!ValidModuleName(name)) return luaL_error(L, "模块名不合法：%s", name.c_str());
    lua_rawgetp(L, LUA_REGISTRYINDEX, &kLoadedKey);
    if (lua_getfield(L, -1, name.c_str()) != LUA_TNIL) return 1;
    lua_pop(L, 1);
    if (std::find(state.requiring.begin(), state.requiring.end(), name) != state.requiring.end())
        return luaL_error(L, "模块循环 require：%s", name.c_str());
    if (state.requiring.size() >= 32) return luaL_error(L, "require 嵌套太深。");
    std::string path = state.moduleRoot + name;
    std::replace(path.begin() + static_cast<std::ptrdiff_t>(state.moduleRoot.size()), path.end(), '.', '/');
    path += ".lua";
    if (state.files.find(path) == state.files.end())
        return luaL_error(L, "找不到模块 %s（%s）；require 只认插件自己的 .lua。", name.c_str(), path.c_str());
    LoadChunk(L, state, path);
    state.requiring.push_back(name);
    {
        RequireGuard guard{state.requiring};
        lua_pushstring(L, name.c_str());
        lua_call(L, 1, 1);
    }
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_pushboolean(L, 1);
    }
    lua_pushvalue(L, -1);
    lua_setfield(L, -3, name.c_str());
    return 1;
}

// ---- 前导脚本：audastra 全局表与面板布局 ----

constexpr std::string_view kPrelude = R"lua(
local host, null, emptyArray = ...
local type, tostring, pairs, error, setmetatable, select = type, tostring, pairs, error, setmetatable, select
local ops, panels, events, handlers = {}, {}, {}, {}

local function plain(spec)
  local copy = {}
  for k, v in pairs(spec) do
    if type(v) ~= "function" then copy[k] = v end
  end
  return copy
end

local audastra = {}
audastra.null = null
audastra.emptyArray = emptyArray
audastra.plugin = { id = host.id, version = host.version, read = host.read }

function audastra.log(a, ...)
  if select("#", ...) == 0 then return host.log("info", a) end
  return host.log(tostring(a), (...))
end

function audastra.notify(spec)
  if type(spec) ~= "table" then spec = { text = spec } end
  return host.notify(spec.level or "info", spec.title or "", spec.text or "")
end

audastra.settings = { get = host.setting_get, set = host.setting_set }
-- 状态区：内存里，不存盘，和原生提供者共用；写一次插件修订号加 1。
audastra.state = { get = host.state_get, set = host.state_set }
audastra.format = { shortest = host.format_shortest, fixed = host.format_fixed, parseFixed = host.format_parse_fixed,
  jassString = host.format_jass_string }
audastra.map_settings = { get = host.map_settings_get, set = host.map_settings_set }
audastra.selection = { get = host.selection }
audastra.save = { read = host.save_read }
audastra.world = { set_markers = host.world_markers_set }
audastra.tools = { call = host.call_tool }

audastra.events = {}
function audastra.events.on(name, fn)
  if type(name) ~= "string" then error("events.on 的第一个参数是事件 id", 2) end
  if type(fn) ~= "function" then error("events.on 的第二个参数是处理函数", 2) end
  host.declare("event", name)
  local list = events[name]
  if not list then list = {}; events[name] = list end
  list[#list + 1] = fn
end

audastra.operators = {}
function audastra.operators.register(spec)
  if type(spec) ~= "table" then error("operators.register 需要一个表", 2) end
  if type(spec.execute) ~= "function" then error("操作需要 execute 函数", 2) end
  if spec.poll ~= nil and type(spec.poll) ~= "function" then error("poll 必须是函数", 2) end
  local copy = plain(spec)
  copy.hasPoll = spec.poll ~= nil
  host.declare("operator", copy)
  ops[spec.id] = { poll = spec.poll, execute = spec.execute }
end

audastra.panels = {}
function audastra.panels.register(spec)
  if type(spec) ~= "table" then error("panels.register 需要一个表", 2) end
  if type(spec.draw) ~= "function" then error("面板需要 draw 函数", 2) end
  host.declare("panel", plain(spec))
  panels[spec.id] = spec.draw
end

local Layout = {}
Layout.__index = Layout
local function push(self, item)
  local items = self.node.items
  items[#items + 1] = item
  return item
end
local function text(v)
  if v == nil then return nil end
  return tostring(v)
end
local function container(self, kind, opts)
  opts = opts or {}
  local node = { kind = kind, items = {}, title = text(opts.title) }
  push(self, node)
  return setmetatable({ node = node }, Layout)
end
function Layout:label(t, opts)
  opts = opts or {}
  push(self, { kind = "label", text = text(t) or "", style = opts.style })
end
function Layout:separator() push(self, { kind = "separator" }) end
function Layout:button(opts)
  if type(opts) ~= "table" or type(opts.operator) ~= "string" then error("button 需要 operator（本插件的操作 id）", 2) end
  push(self, { kind = "button", operator = opts.operator, text = text(opts.text), args = opts.args, enabled = opts.enabled })
end
function Layout:prop(opts)
  if type(opts) ~= "table" or type(opts.key) ~= "string" then error("prop 需要 key（本插件的设置键）", 2) end
  push(self, { kind = "prop", key = opts.key, type = opts.type or "string", text = text(opts.text),
    default = opts.default, items = opts.items, min = opts.min, max = opts.max, step = opts.step })
end
function Layout:list(opts)
  if type(opts) ~= "table" or type(opts.rows) ~= "table" then error("list 需要 rows", 2) end
  push(self, { kind = "list", rows = opts.rows, height = opts.height })
end
function Layout:progress(opts)
  if type(opts) ~= "table" then error("progress 需要 {value, max}", 2) end
  push(self, { kind = "progress", value = opts.value, max = opts.max, text = text(opts.text) })
end
-- 画布：width×height（逻辑像素），shapes 是 line、rect、text 的列表；点击时执行 operator，
-- ctx.args 里有 x、y（画布内坐标）和点中的 rect 的 id（从后往前找，没点中为 nil）。
function Layout:canvas(opts)
  if type(opts) ~= "table" or type(opts.shapes) ~= "table" then error("canvas 需要 {width, height, shapes}", 2) end
  if type(opts.width) ~= "number" or type(opts.height) ~= "number" then error("canvas 需要数值的 width 和 height", 2) end
  push(self, { kind = "canvas", width = opts.width, height = opts.height, shapes = opts.shapes,
    operator = opts.operator, background = opts.background })
end
function Layout:row(opts) return container(self, "row", opts) end
function Layout:column(opts) return container(self, "column", opts) end
function Layout:box(opts) return container(self, "box", opts) end

local function newLayout()
  local root = { kind = "column", items = {} }
  return setmetatable({ node = root }, Layout), root
end

_G.audastra = audastra
return { ops = ops, panels = panels, events = events, layout = newLayout }
)lua";

void PushHostTable(lua_State* L, State& state) {
    lua_createtable(L, 0, 12);
    lua_pushlstring(L, state.manifest.id.data(), state.manifest.id.size());
    lua_setfield(L, -2, "id");
    lua_pushlstring(L, state.version.data(), state.version.size());
    lua_setfield(L, -2, "version");
    const std::pair<const char*, lua_CFunction> functions[] = {
        {"log", HostLog}, {"notify", HostNotify}, {"call_tool", HostCallTool}, {"setting_get", HostSettingGet},
        {"setting_set", HostSettingSet}, {"selection", HostSelection}, {"read", HostRead}, {"declare", HostDeclare},
        {"map_settings_get", HostMapSettingsGet}, {"map_settings_set", HostMapSettingsSet}, {"save_read", HostSaveRead},
        {"world_markers_set", HostWorldMarkersSet},
        {"state_get", HostStateGet},
        {"state_set", HostStateSet}, {"format_shortest", HostFormatShortest}, {"format_fixed", HostFormatFixed},
        {"format_parse_fixed", HostFormatParseFixed}, {"format_jass_string", HostFormatJassString}};
    for (const auto& [name, function] : functions) {
        lua_pushcfunction(L, function);
        lua_setfield(L, -2, name);
    }
}

// ---- 受保护的调用 ----

struct Call {
    enum class Kind : std::uint8_t { Load, Poll, Execute, Draw, Handler, Event };
    Kind kind = Kind::Load;
    std::string_view name;
    std::string_view input;
    std::string output;
    bool flag = false;
    std::vector<std::string> eventErrors;
};

void PushInternal(lua_State* L, const char* field) {
    lua_rawgetp(L, LUA_REGISTRYINDEX, &kInternalKey);
    lua_getfield(L, -1, field);
    lua_remove(L, -2);
}

int Traceback(lua_State* L) {
    const char* message = lua_tostring(L, 1);
    if (!message) message = luaL_typename(L, 1);
    luaL_traceback(L, L, message, 1);
    return 1;
}

int RunLoad(lua_State* L, State& state) {
    LuaSandbox::OpenSafeLibraries(L, {.plugin = true});
    lua_rawgeti(L, LUA_REGISTRYINDEX, LUA_RIDX_GLOBALS);
    lua_pushcfunction(L, Print);
    lua_setfield(L, -2, "print");
    lua_pushcfunction(L, Require);
    lua_setfield(L, -2, "require");
    lua_pop(L, 1);
    lua_createtable(L, 0, 8);
    lua_rawsetp(L, LUA_REGISTRYINDEX, &kLoadedKey);

    if (luaL_loadbufferx(L, kPrelude.data(), kPrelude.size(), "=audastra", "t") != LUA_OK) lua_error(L);
    PushHostTable(L, state);
    lua_pushlightuserdata(L, const_cast<char*>(&kNullKey));
    lua_pushlightuserdata(L, const_cast<char*>(&kEmptyArrayKey));
    lua_call(L, 3, 1);
    lua_rawsetp(L, LUA_REGISTRYINDEX, &kInternalKey);

    const auto& entry = std::find_if(state.manifest.runtimes.begin(), state.manifest.runtimes.end(),
        [](const PluginRuntimeDecl& runtime) { return runtime.kind == PluginRuntimeDecl::Kind::Lua; })->entry;
    LoadChunk(L, state, entry);
    lua_call(L, 0, 1);
    if (lua_isnil(L, -1)) {
        lua_pop(L, 1);
        lua_createtable(L, 0, 0);
    }
    if (!lua_istable(L, -1)) return luaL_error(L, "%s 应返回一个表（放处理函数）或者不返回。", entry.c_str());
    lua_pushnil(L);
    while (lua_next(L, -2) != 0) {
        if (lua_type(L, -2) == LUA_TSTRING && lua_isfunction(L, -1)) state.handlers.insert(std::string(ToView(L, -2)));
        lua_pop(L, 1);
    }
    lua_rawsetp(L, LUA_REGISTRYINDEX, &kHandlersKey);
    return 0;
}

int RunCall(lua_State* L) {
    auto& call = *static_cast<Call*>(lua_touserdata(L, 1));
    auto& state = StateOf(L);
    lua_settop(L, 0);
    switch (call.kind) {
    case Call::Kind::Load:
        return RunLoad(L, state);
    case Call::Kind::Poll:
    case Call::Kind::Execute: {
        const auto op = std::find_if(state.operators.begin(), state.operators.end(),
            [&](const PluginOperator& item) { return item.id == call.name; });
        if (op == state.operators.end()) return luaL_error(L, "没有操作 %s。", std::string(call.name).c_str());
        if (!op->handler.empty()) {
            if (call.kind == Call::Kind::Poll) { call.flag = true; return 0; }
            lua_rawgetp(L, LUA_REGISTRYINDEX, &kHandlersKey);
            lua_getfield(L, -1, op->handler.c_str());
        } else {
            PushInternal(L, "ops");
            lua_getfield(L, -1, op->id.c_str());
            lua_getfield(L, -1, call.kind == Call::Kind::Poll ? "poll" : "execute");
        }
        if (!lua_isfunction(L, -1)) {
            if (call.kind == Call::Kind::Poll) { call.flag = true; return 0; }
            return luaL_error(L, "操作 %s 没有可执行的函数。", op->id.c_str());
        }
        PushJsonText(L, call.input);
        lua_call(L, 1, 1);
        if (call.kind == Call::Kind::Poll) call.flag = lua_toboolean(L, -1) != 0;
        else call.output = DumpJson(L, ToJson(L, -1, 0));
        return 0;
    }
    case Call::Kind::Draw: {
        PushInternal(L, "panels");
        lua_getfield(L, -1, std::string(call.name).c_str());
        if (!lua_isfunction(L, -1)) return luaL_error(L, "没有面板 %s。", std::string(call.name).c_str());
        PushInternal(L, "layout");
        lua_call(L, 0, 2);  // 布局对象、根节点
        const int root = lua_gettop(L);
        lua_pushvalue(L, root - 2);  // draw
        lua_pushvalue(L, root - 1);  // 布局对象
        PushJsonText(L, call.input);
        lua_call(L, 2, 0);
        call.output = DumpJson(L, ToJson(L, root, 0));
        return 0;
    }
    case Call::Kind::Handler: {
        lua_rawgetp(L, LUA_REGISTRYINDEX, &kHandlersKey);
        lua_getfield(L, -1, std::string(call.name).c_str());
        if (!lua_isfunction(L, -1)) return luaL_error(L, "main.lua 返回的表里没有函数 %s。", std::string(call.name).c_str());
        PushJsonText(L, call.input);
        lua_call(L, 1, 1);
        call.output = DumpJson(L, ToJson(L, -1, 0));
        return 0;
    }
    case Call::Kind::Event: {
        PushInternal(L, "events");
        lua_getfield(L, -1, std::string(call.name).c_str());
        if (!lua_istable(L, -1)) return 0;
        const int list = lua_gettop(L);
        lua_pushcfunction(L, Traceback);
        const int handler = lua_gettop(L);
        PushJsonText(L, call.input);
        const int payload = lua_gettop(L);
        const auto count = static_cast<lua_Integer>(luaL_len(L, list));
        for (lua_Integer i = 1; i <= count; ++i) {
            lua_rawgeti(L, list, i);
            lua_pushvalue(L, payload);
            if (lua_pcall(L, 1, 0, handler) != LUA_OK) {
                const auto& budget = LuaSandbox::BudgetOf(L);
                // 超预算时整次分发停下：预算是这一次分发共用的。
                if (budget.budgetExceeded || budget.memoryExceeded) lua_error(L);
                call.eventErrors.emplace_back(ToView(L, -1));
                lua_pop(L, 1);
            }
        }
        return 0;
    }
    }
    return 0;
}

} // namespace

PluginLuaHost::PluginLuaHost(std::unique_ptr<State> state) : state_(std::move(state)) {}
PluginLuaHost::~PluginLuaHost() = default;

namespace {

Result<std::string> Fail(std::string code, std::string message) {
    return Result<std::string>::Failure(std::string(kSubsystem), std::move(code), std::move(message));
}

// 跑一次受保护的调用：每次重新上预算，错误按内存、预算、脚本错误分类，并写进插件日志。
Result<std::string> Run(State& state, Call& call, std::uint64_t instructions, std::chrono::milliseconds timeout) {
    lua_State* L = state.lua;
    state.budget.Arm(instructions, timeout);
    state.logBytes = 0;
    state.logTruncated = false;
    ++state.depth;
    lua_settop(L, 0);
    lua_pushcfunction(L, Traceback);
    lua_pushcfunction(L, RunCall);
    lua_pushlightuserdata(L, &call);
    int status = LUA_OK;
    {
        // 看门狗看着这次调用：到截止时间还没结束，下一条指令就停下。
        LuaSandbox::WatchedCall watched(L, kHookInterval);
        status = lua_pcall(L, 1, 0, 1);
    }
    --state.depth;
    if (status == LUA_OK) {
        lua_settop(L, 0);
        return Result<std::string>::Success(std::move(call.output));
    }
    std::string detail(ToView(L, -1));
    lua_settop(L, 0);
    std::string code = "PLUGIN_LUA_ERROR", message;
    if (state.budget.memoryExceeded || status == LUA_ERRMEM) {
        code = "PLUGIN_LUA_MEMORY";
        message = "插件 " + state.manifest.id + " 用的内存超过上限（" + std::to_string(state.limits.memoryBytes / (1024 * 1024)) + " MiB）。";
    } else if (state.budget.budgetExceeded) {
        code = "PLUGIN_LUA_BUDGET";
        message = "插件 " + state.manifest.id + " 这次执行太久，已停下（可能是死循环）。";
    } else {
        const auto newline = detail.find('\n');
        message = "插件 " + state.manifest.id + " 出错：" + Sanitize(detail.substr(0, newline));
    }
    state.Log(PluginLogLevel::Error, message + (detail.empty() ? "" : "\n" + Sanitize(detail)));
    // 出错之后回收一次：内存超限时腾出空间，下一次调用不受影响。
    lua_gc(L, LUA_GCCOLLECT, 0);
    return Fail(std::move(code), std::move(message));
}

void DrainQueued(PluginLuaHost& host, State& state) {
    std::size_t delivered = 0;
    while (state.depth == 0 && !state.queued.empty() && delivered < kMaxQueuedEvents) {
        auto [event, payload] = std::move(state.queued.front());
        state.queued.pop_front();
        ++delivered;
        (void)host.DispatchEvent(event, payload);
    }
    if (state.depth == 0 && !state.queued.empty()) {
        state.Log(PluginLogLevel::Warning, "排队的事件太多，丢掉了 " + std::to_string(state.queued.size()) + " 个。");
        state.queued.clear();
    }
}

} // namespace

Result<std::unique_ptr<PluginLuaHost>> PluginLuaHost::Load(PluginLuaLoad load) {
    using LoadResult = Result<std::unique_ptr<PluginLuaHost>>;
    const auto fail = [](std::string code, std::string message) {
        return LoadResult::Failure(std::string(kSubsystem), std::move(code), std::move(message));
    };
    auto& manifest = load.manifest;
    const auto runtime = std::find_if(manifest.runtimes.begin(), manifest.runtimes.end(),
        [](const PluginRuntimeDecl& item) { return item.kind == PluginRuntimeDecl::Kind::Lua; });
    if (runtime == manifest.runtimes.end())
        return fail("PLUGIN_LUA_NO_RUNTIME", "插件 " + manifest.id + " 没有声明 Lua 入口（runtimes.lua）。");
    // 清单允许反斜杠，快照的相对路径一律用“/”。
    std::replace(runtime->entry.begin(), runtime->entry.end(), '\\', '/');
    if (!ValidRelativePath(runtime->entry))
        return fail("PLUGIN_LUA_ENTRY", "插件 " + manifest.id + " 的 Lua 入口路径不合法：" + runtime->entry);
    if (load.files.find(runtime->entry) == load.files.end())
        return fail("PLUGIN_LUA_ENTRY", "插件 " + manifest.id + " 里没有入口文件 " + runtime->entry + "。");
    // 和插件目录（PluginCatalog）同一条规则：三项地图权限；危险层插件（清单有 unsafe）另可申请 game.env。
    for (const auto permission : manifest.permissions) {
        if (permission != PluginPermission::MapRead && permission != PluginPermission::MapEdit && permission != PluginPermission::MapSave
            && !(permission == PluginPermission::GameEnv && manifest.unsafe))
            return fail("PLUGIN_LUA_PERMISSION", "受限 Lua 插件不能申请权限 " + std::string(PluginPermissionName(permission)) + "。");
    }

    auto state = std::make_unique<State>();
    state->limits = load.limits;
    state->services = std::move(load.services);
    state->version = FormatPluginVersion(manifest.version);
    const auto slash = runtime->entry.rfind('/');
    state->moduleRoot = slash == std::string::npos ? std::string() : runtime->entry.substr(0, slash + 1);
    // 只留下文本文件（require 和 audastra.plugin.read 用得到的），其余字节加载前就放掉。
    for (auto& [path, bytes] : load.files) {
        if (!ValidRelativePath(path) || !RetainedExtension(path)) continue;
        state->retainedBytes += bytes.size();
        if (state->retainedBytes > state->limits.retainedFileBytes)
            return fail("PLUGIN_LUA_FILES", "插件 " + manifest.id + " 的脚本和文本文件太大（上限 "
                + std::to_string(state->limits.retainedFileBytes / (1024 * 1024)) + " MiB）。");
        state->files.emplace(path, std::move(bytes));
    }
    load.files.clear();
    state->manifest = std::move(manifest);
    // 设置描述：加载 main.lua 之前核对，写错了整个插件不加载并写明哪里错。
    if (!state->manifest.contributes.settings.empty()) {
        auto path = state->manifest.contributes.settings.front().schema;
        std::replace(path.begin(), path.end(), '\\', '/');
        const auto file = ValidRelativePath(path) ? state->files.find(path) : state->files.end();
        if (file == state->files.end())
            return fail("PLUGIN_LUA_SETTINGS", "插件 " + state->manifest.id + " 里没有设置描述文件 " + path + "。");
        auto parsed = ParsePluginSettingsSchema(state->manifest.id, file->second);
        if (!parsed.Succeeded() || !parsed.value) {
            LoadResult result;
            result.diagnostics = std::move(parsed.diagnostics);
            return result;
        }
        state->settingsSchema = std::move(*parsed.value);
    }
    // Agent 工具的参数 schema：插件目录里的 JSON 文件，加载前读出并核对是对象（最多 64 KiB）。
    for (const auto& declared : state->manifest.contributes.mcpTools) {
        auto path = declared.inputSchema;
        std::replace(path.begin(), path.end(), '\\', '/');
        const auto file = ValidRelativePath(path) ? state->files.find(path) : state->files.end();
        const auto refuse = [&](const std::string& why) {
            return fail("PLUGIN_LUA_TOOL_SCHEMA", "插件 " + state->manifest.id + " 的 Agent 工具 " + declared.name + "：" + why);
        };
        if (file == state->files.end()) return refuse("没有参数 schema 文件 " + path + "。");
        if (file->second.size() > 64 * 1024) return refuse("参数 schema 文件超过 64 KiB。");
        Json schema;
        try {
            schema = Json::parse(reinterpret_cast<const char*>(file->second.data()),
                reinterpret_cast<const char*>(file->second.data()) + file->second.size());
        } catch (const Json::exception&) {
            return refuse("参数 schema 不是合法的 JSON。");
        }
        if (!schema.is_object() || !schema.contains("type") || schema["type"] != "object")
            return refuse("参数 schema 要是 type 为 object 的 JSON 对象。");
        state->agentTools.push_back({declared.name, declared.description, declared.handler, schema.dump(),
            declared.tier == PluginPermission::MapEdit});
    }
    state->budget.limit = state->limits.memoryBytes;
    state->budget.owner = state.get();
    state->budget.instructionMessage = "插件执行步数超过上限（可能是死循环）";
    state->budget.timeoutMessage = "插件执行超时";
    state->lua = lua_newstate(LuaSandbox::Allocate, &state->budget);
    if (!state->lua) return fail("PLUGIN_LUA_MEMORY", "无法为插件 " + state->manifest.id + " 建立 Lua 环境。");
    LuaSandbox::InstallHook(state->lua, kHookInterval);

    Call call;
    call.kind = Call::Kind::Load;
    auto loaded = Run(*state, call, state->limits.loadInstructions, state->limits.loadTimeout);
    if (!loaded.Succeeded()) {
        LoadResult result;
        result.diagnostics = std::move(loaded.diagnostics);
        return result;
    }
    state->loading = false;

    // 清单里声明的处理函数必须都在 main.lua 返回的表里；清单命令登记成操作。
    std::vector<std::string> missing;
    const auto need = [&](const std::string& handler) {
        if (!state->handlers.contains(handler) && std::find(missing.begin(), missing.end(), handler) == missing.end())
            missing.push_back(handler);
    };
    const auto& contributes = state->manifest.contributes;
    for (const auto& command : contributes.commands) need(command.handler);
    for (const auto& tool : contributes.mcpTools) need(tool.handler);
    for (const auto& validator : contributes.saveValidators) need(validator.handler);
    for (const auto& section : contributes.scriptSections) need(section.handler);
    if (!missing.empty()) {
        std::string list;
        for (const auto& name : missing) list += (list.empty() ? "" : "、") + name;
        return fail("PLUGIN_LUA_HANDLER_MISSING", "插件 " + state->manifest.id + " 的 main.lua 没有返回清单里声明的处理函数：" + list + "。");
    }
    for (const auto& command : contributes.commands) {
        const auto same = [&](const PluginOperator& op) { return op.id == command.id; };
        if (std::any_of(state->operators.begin(), state->operators.end(), same))
            return fail("PLUGIN_LUA_DUPLICATE", "插件 " + state->manifest.id + " 的命令 " + command.id + " 和 operators.register 登记的操作重名。");
        PluginOperator op;
        op.id = command.id;
        op.title = command.title;
        op.handler = command.handler;
        state->operators.push_back(std::move(op));
    }
    std::sort(state->events.begin(), state->events.end());
    return LoadResult::Success(std::unique_ptr<PluginLuaHost>(new PluginLuaHost(std::move(state))));
}

const std::string& PluginLuaHost::Id() const noexcept { return state_->manifest.id; }
const PluginManifest& PluginLuaHost::Manifest() const noexcept { return state_->manifest; }
std::span<const PluginOperator> PluginLuaHost::Operators() const noexcept { return state_->operators; }
std::span<const PluginPanel> PluginLuaHost::Panels() const noexcept { return state_->panels; }
std::span<const PluginAgentTool> PluginLuaHost::AgentTools() const noexcept { return state_->agentTools; }
std::span<const std::string> PluginLuaHost::Events() const noexcept { return state_->events; }
bool PluginLuaHost::HasHandler(std::string_view name) const { return state_->handlers.contains(name); }
bool PluginLuaHost::Busy() const noexcept { return state_->depth > 0; }
std::size_t PluginLuaHost::MemoryUsed() const noexcept { return state_->budget.used; }
std::size_t PluginLuaHost::MemoryPeak() const noexcept { return state_->budget.peak; }
std::size_t PluginLuaHost::RetainedFileBytes() const noexcept { return state_->retainedBytes; }
const std::string* PluginLuaHost::SettingDefault(std::string_view key) const noexcept {
    return state_->settingsSchema ? state_->settingsSchema->DefaultOf(key) : nullptr;
}

std::string_view PluginLuaHost::SettingsLayout() const noexcept {
    return state_->settingsSchema ? std::string_view(state_->settingsSchema->layoutJson) : std::string_view();
}

namespace {
Result<std::string> BusyFailure(const State& state) {
    return Fail("PLUGIN_LUA_BUSY", "插件 " + state.manifest.id + " 正在执行，不能同时再调用它。");
}
} // namespace

Result<bool> PluginLuaHost::PollOperator(std::string_view id, std::string_view contextJson) {
    auto& state = *state_;
    if (state.depth > 0) {
        Result<bool> result;
        result.diagnostics = BusyFailure(state).diagnostics;
        return result;
    }
    Call call;
    call.kind = Call::Kind::Poll;
    call.name = id;
    call.input = contextJson;
    auto ran = Run(state, call, state.limits.callInstructions, state.limits.callTimeout);
    DrainQueued(*this, state);
    Result<bool> result;
    result.diagnostics = std::move(ran.diagnostics);
    result.value = ran.Succeeded() && call.flag;
    return result;
}

Result<std::string> PluginLuaHost::ExecuteOperator(std::string_view id, std::string_view contextJson) {
    auto& state = *state_;
    if (state.depth > 0) return BusyFailure(state);
    Call call;
    call.kind = Call::Kind::Execute;
    call.name = id;
    call.input = contextJson;
    auto result = Run(state, call, state.limits.callInstructions, state.limits.callTimeout);
    DrainQueued(*this, state);
    return result;
}

Result<std::string> PluginLuaHost::DrawPanel(std::string_view id, std::string_view contextJson) {
    auto& state = *state_;
    if (state.depth > 0) return BusyFailure(state);
    Call call;
    call.kind = Call::Kind::Draw;
    call.name = id;
    call.input = contextJson;
    auto result = Run(state, call, state.limits.callInstructions, state.limits.callTimeout);
    DrainQueued(*this, state);
    return result;
}

Result<std::string> PluginLuaHost::CallHandler(std::string_view name, std::string_view argumentsJson) {
    auto& state = *state_;
    if (state.depth > 0) return BusyFailure(state);
    Call call;
    call.kind = Call::Kind::Handler;
    call.name = name;
    call.input = argumentsJson;
    auto result = Run(state, call, state.limits.callInstructions, state.limits.callTimeout);
    DrainQueued(*this, state);
    return result;
}

std::vector<Diagnostic> PluginLuaHost::DispatchEvent(std::string_view event, std::string_view payloadJson) {
    auto& state = *state_;
    if (std::find(state.events.begin(), state.events.end(), event) == state.events.end()) return {};
    if (state.depth > 0) {
        if (state.queued.size() < kMaxQueuedEvents * 4) state.queued.emplace_back(std::string(event), std::string(payloadJson));
        return {};
    }
    Call call;
    call.kind = Call::Kind::Event;
    call.name = event;
    call.input = payloadJson;
    auto ran = Run(state, call, state.limits.callInstructions, state.limits.callTimeout);
    std::vector<Diagnostic> diagnostics = std::move(ran.diagnostics);
    for (const auto& error : call.eventErrors) {
        const auto newline = error.find('\n');
        const auto message = "插件 " + state.manifest.id + " 处理事件 " + std::string(event) + " 出错：" + Sanitize(error.substr(0, newline));
        state.Log(PluginLogLevel::Error, message + "\n" + Sanitize(error));
        diagnostics.push_back({DiagnosticSeverity::Error, std::string(kSubsystem), "PLUGIN_LUA_EVENT", message, std::nullopt});
    }
    DrainQueued(*this, state);
    return diagnostics;
}

} // namespace War3Map::Plugins
