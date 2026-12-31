// 插件的受限 Lua 宿主（PluginLuaHost）：登记、调用、值的转换、require 只读快照、沙盒逃逸、预算（含 C 里的模式匹配）。
#include "War3MapCore/Plugins/PluginLuaHost.h"
#include "War3MapCore/Plugins/WorldMarkers.h"
#include "War3MapCore/Plugins/PluginManifest.h"
#include "War3MapCore/Plugins/PluginState.h"
#include "War3MapCore/Plugins/PluginToolPaths.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <iostream>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace {
using namespace War3Map;
using namespace War3Map::Plugins;
using Json = nlohmann::json;

void Require(bool condition, std::string_view reason) {
    if (!condition) throw std::runtime_error(std::string(reason));
}

std::vector<std::byte> Bytes(std::string_view text) {
    const auto* first = reinterpret_cast<const std::byte*>(text.data());
    return {first, first + text.size()};
}

bool HasCode(const std::vector<Diagnostic>& diagnostics, std::string_view code) {
    return std::any_of(diagnostics.begin(), diagnostics.end(), [&](const Diagnostic& item) { return item.code == code; });
}

std::string Codes(const std::vector<Diagnostic>& diagnostics) {
    std::string text;
    for (const auto& item : diagnostics) text += item.code + " " + item.message + "; ";
    return text;
}

constexpr std::string_view kManifest = R"({
  "schema": 1, "id": "sample", "name": "Sample", "version": "1.2.3", "api": "^1.0",
  "runtimes": { "lua": { "main": "lua/main.lua" } },
  "permissions": ["map.read", "map.edit"],
  "contributes": { "commands": [{ "id": "count", "title": "统计", "handler": "count" }] }
})";

// 没有清单命令的插件：main.lua 不必返回 count。
constexpr std::string_view kPlainManifest = R"({
  "schema": 1, "id": "sample", "name": "Sample", "version": "1.2.3", "api": "^1.0",
  "runtimes": { "lua": { "main": "lua/main.lua" } },
  "permissions": ["map.read", "map.edit"]
})";

PluginManifest Manifest(std::string_view text = kManifest) {
    auto parsed = ParsePluginManifest(Bytes(text));
    Require(parsed.Succeeded() && parsed.value, "测试清单解析失败：" + Codes(parsed.diagnostics));
    return *parsed.value;
}

struct Fixture {
    std::vector<std::pair<std::string, std::string>> toolCalls;
    std::vector<std::string> logs;
    std::vector<std::string> notices;
    std::map<std::string, std::string, std::less<>> settings;
    std::vector<WorldMarker> markers;
    PluginLuaHost* host = nullptr;
    std::function<Result<std::string>(std::string_view, std::string_view)> tool;

    PluginLuaServices Services() {
        PluginLuaServices services;
        services.callTool = [this](std::string_view name, std::string_view arguments) -> Result<std::string> {
            toolCalls.emplace_back(name, arguments);
            if (tool) return tool(name, arguments);
            if (name == "fail") return Result<std::string>::Failure("Tools", "TOOL_FAILED", "工具失败了");
            return Result<std::string>::Success(R"({"ok":true,"echo":)" + std::string(arguments) + "}");
        };
        services.log = [this](PluginLogLevel level, std::string_view text) {
            logs.push_back(std::string(PluginLogLevelName(level)) + ":" + std::string(text));
        };
        services.notify = [this](PluginLogLevel, std::string_view title, std::string_view text) {
            notices.push_back(std::string(title) + "|" + std::string(text));
        };
        services.settingGet = [this](std::string_view key) -> std::optional<std::string> {
            const auto found = settings.find(key);
            if (found == settings.end()) return std::nullopt;
            return found->second;
        };
        services.settingSet = [this](std::string_view key, std::string_view value) {
            settings[std::string(key)] = std::string(value);
            return Status::Ok();
        };
        services.worldMarkersSet = [this](std::string_view json) {
            auto parsed = ParseWorldMarkers(json);
            if (!parsed.Succeeded() || !parsed.value) return Status{parsed.diagnostics};
            markers = std::move(*parsed.value);
            return Status::Ok();
        };
        services.selection = [] { return std::string(R"({"module":"objects","ids":["hfoo"]})"); };
        return services;
    }
};

Result<std::unique_ptr<PluginLuaHost>> LoadWith(Fixture& fixture, std::map<std::string, std::string> files,
    PluginLuaLimits limits = {}, std::string_view manifest = kManifest) {
    PluginLuaLoad load;
    load.manifest = Manifest(manifest);
    for (auto& [path, text] : files) load.files.emplace(path, Bytes(text));
    load.limits = limits;
    load.services = fixture.Services();
    auto result = PluginLuaHost::Load(std::move(load));
    if (result.Succeeded() && result.value) fixture.host = result.value->get();
    return result;
}

std::unique_ptr<PluginLuaHost> MustLoad(Fixture& fixture, std::map<std::string, std::string> files, PluginLuaLimits limits = {},
    std::string_view manifest = kManifest) {
    auto result = LoadWith(fixture, std::move(files), limits, manifest);
    Require(result.Succeeded() && result.value, "插件应能加载：" + Codes(result.diagnostics));
    return std::move(*result.value);
}

constexpr std::string_view kMain = R"lua(
local util = require("util.text")
local counted = 0
audastra.operators.register{
  id = "rename", title = "重命名选中", description = "示例",
  menus = { "contextMenus.objects.item", { slot = "menus.map", group = "map", order = 5 } },
  poll = function(ctx) return ctx.enabled == true end,
  execute = function(ctx)
    local result, err = audastra.tools.call("objects_list", { limit = ctx.limit })
    if not result then error(err) end
    counted = counted + 1
    return { echoed = result.echo.limit, label = util.upper("ok"), counted = counted }
  end,
}
audastra.panels.register{
  id = "summary", title = "概览", host = "shell", side = "right", redrawOn = { "map.opened" },
  draw = function(layout, ctx)
    layout:label("对象数：" .. tostring(ctx.count))
    local row = layout:row()
    row:button{ operator = "rename", text = "重命名" }
    row:prop{ key = "enabled", type = "bool", text = "启用" }
    local box = layout:box{ title = "详情" }
    box:separator()
    box:list{ rows = { { text = "a" }, { text = "b" } } }
  end,
}
audastra.events.on("map.opened", function(payload) audastra.log("opened " .. payload.path) end)
audastra.events.on("map.opened", function(payload) error("第二个订阅出错") end)
audastra.events.on("map.saved", function(payload) audastra.log("saved") end)
return {
  count = function(args) return { n = #args.items } end,
  echo = function(args) return args end,
}
)lua";

constexpr std::string_view kUtil = R"lua(
local M = {}
function M.upper(s) return string.upper(s) end
return M
)lua";

std::map<std::string, std::string> Files(std::string_view main = kMain) {
    return {{"lua/main.lua", std::string(main)}, {"lua/util/text.lua", std::string(kUtil)}, {"data/info.json", R"({"x":1})"},
        {"icons/big.png", std::string(1024, 'P')}};
}

void TestRegistrationAndCalls() {
    Fixture fixture;
    auto host = MustLoad(fixture, Files());
    Require(host->Id() == "sample", "插件 id");
    const auto ops = host->Operators();
    Require(ops.size() == 2, "两个操作（登记一个 + 清单命令一个）");
    Require(ops[0].id == "rename" && ops[0].hasPoll && ops[0].placements.size() == 2, "rename 的登记");
    Require(ops[0].placements[1].slot == "menus.map" && ops[0].placements[1].group == "map" && ops[0].placements[1].order == 5, "位置");
    Require(ops[1].id == "count" && ops[1].handler == "count" && ops[1].title == "统计", "清单命令登记成操作");
    Require(host->Panels().size() == 1 && host->Panels()[0].redrawOn.size() == 1, "面板");
    const auto events = host->Events();
    Require(events.size() == 2 && events[0] == "map.opened" && events[1] == "map.saved", "事件排序去重");
    Require(host->HasHandler("count") && host->HasHandler("echo") && !host->HasHandler("nope"), "处理函数");
    Require(host->RetainedFileBytes() == kMain.size() + kUtil.size() + 7, "只留文本文件（png 不留）");

    auto poll = host->PollOperator("rename", R"({"enabled":true})");
    Require(poll.Succeeded() && poll.value && *poll.value, "poll 为真");
    poll = host->PollOperator("rename", R"({"enabled":false})");
    Require(poll.Succeeded() && poll.value && !*poll.value, "poll 为假");
    poll = host->PollOperator("count", "{}");
    Require(poll.Succeeded() && poll.value && *poll.value, "清单命令总是可用");

    auto executed = host->ExecuteOperator("rename", R"({"limit":7})");
    Require(executed.Succeeded() && executed.value, "execute 成功：" + Codes(executed.diagnostics));
    const auto output = Json::parse(*executed.value);
    Require(output["echoed"] == 7 && output["label"] == "OK" && output["counted"] == 1, "execute 结果：" + *executed.value);
    Require(fixture.toolCalls.size() == 1 && fixture.toolCalls[0].first == "objects_list"
        && fixture.toolCalls[0].second == R"({"limit":7})", "工具调用参数");
    executed = host->ExecuteOperator("rename", R"({"limit":1})");
    Require(executed.Succeeded() && Json::parse(*executed.value)["counted"] == 2, "状态在两次调用之间保留");

    auto counted = host->ExecuteOperator("count", R"({"items":[1,2,3]})");
    Require(counted.Succeeded() && Json::parse(*counted.value)["n"] == 3, "清单命令执行处理函数");
    auto handler = host->CallHandler("echo", R"({"b":[1,{"c":null}],"a":"文字"})");
    Require(handler.Succeeded() && *handler.value == R"({"a":"文字","b":[1,{"c":null}]})", "处理函数往返（键排序、null）：" + *handler.value);

    auto drawn = host->DrawPanel("summary", R"({"count":12})");
    Require(drawn.Succeeded() && drawn.value, "画面板：" + Codes(drawn.diagnostics));
    const auto layout = Json::parse(*drawn.value);
    Require(layout["kind"] == "column" && layout["items"].size() == 3, "布局根节点：" + *drawn.value);
    Require(layout["items"][0]["text"] == "对象数：12", "label");
    Require(layout["items"][1]["kind"] == "row" && layout["items"][1]["items"][0]["operator"] == "rename"
        && layout["items"][1]["items"][1]["key"] == "enabled", "row 里的 button 和 prop");
    Require(layout["items"][2]["title"] == "详情" && layout["items"][2]["items"][1]["kind"] == "list", "box 和 list");

    const auto failed = host->DispatchEvent("map.opened", R"({"path":"a.w3x"})");
    Require(failed.size() == 1 && HasCode(failed, "PLUGIN_LUA_EVENT"), "一个订阅出错不影响另一个");
    Require(std::any_of(fixture.logs.begin(), fixture.logs.end(), [](const std::string& line) { return line == "info:opened a.w3x"; }),
        "第一个订阅照常执行");
    Require(host->DispatchEvent("theme.changed", "{}").empty(), "没订阅的事件不调用");
}

void TestServices() {
    Fixture fixture;
    auto host = MustLoad(fixture, Files(R"lua(
return {
  settings = function()
    assert(audastra.settings.set("panel/width", { w = 3 }))
    local v = audastra.settings.get("panel/width")
    local ok, err = pcall(audastra.settings.get, "../escape")
    return { w = v.w, rejected = not ok, missing = audastra.settings.get("none") == nil }
  end,
  notify = function() audastra.notify{ level = "warning", title = "标题", text = "内容" }; return true end,
  selection = function() return audastra.selection.get() end,
  failing = function()
    local r, err = audastra.tools.call("fail", {})
    return { r = r == nil, err = err }
  end,
  read = function()
    local text = audastra.plugin.read("data/info.json")
    local none, err = audastra.plugin.read("icons/big.png")
    local ok = pcall(audastra.plugin.read, "../plugin.json")
    return { text = text, none = none == nil, escape = not ok, id = audastra.plugin.id, version = audastra.plugin.version }
  end,
  print = function() print("a", 1, true); audastra.log("warning", "注意") end,
}
)lua"), {}, kPlainManifest);
    auto settings = host->CallHandler("settings", "{}");
    Require(settings.Succeeded() && *settings.value == R"({"missing":true,"rejected":true,"w":3})", "设置：" + settings.value.value_or(Codes(settings.diagnostics)));
    Require(fixture.settings.contains("plugins/settings/sample/panel/width"), "设置键经 PluginSettingsKey 拼出完整键");
    Require(host->CallHandler("notify", "{}").Succeeded() && fixture.notices.size() == 1 && fixture.notices[0] == "标题|内容", "通知");
    auto selection = host->CallHandler("selection", "{}");
    Require(selection.Succeeded() && Json::parse(*selection.value)["ids"][0] == "hfoo", "当前选择");
    auto failing = host->CallHandler("failing", "{}");
    Require(failing.Succeeded() && Json::parse(*failing.value)["err"].get<std::string>().find("TOOL_FAILED") != std::string::npos,
        "工具失败返回 nil 和原因");
    auto read = host->CallHandler("read", "{}");
    Require(read.Succeeded(), "读插件文件：" + Codes(read.diagnostics));
    const auto readJson = Json::parse(*read.value);
    Require(readJson["text"] == R"({"x":1})" && readJson["none"] == true && readJson["escape"] == true
        && readJson["id"] == "sample" && readJson["version"] == "1.2.3", "plugin.read：" + *read.value);
    Require(host->CallHandler("print", "{}").Succeeded(), "print");
    Require(std::find(fixture.logs.begin(), fixture.logs.end(), "info:a\t1\ttrue") != fixture.logs.end()
        && std::find(fixture.logs.begin(), fixture.logs.end(), "warning:注意") != fixture.logs.end(), "print 和 log 进插件日志");
}

void TestSandbox() {
    Fixture fixture;
    auto host = MustLoad(fixture, Files(R"lua(
return {
  probe = function()
    local names = { "io", "os", "package", "debug", "coroutine", "load", "loadfile", "dofile", "collectgarbage",
      "loadstring", "rawlen_absent" }
    local present = {}
    for _, name in ipairs(names) do if _G[name] ~= nil then present[#present + 1] = name end end
    if string.dump then present[#present + 1] = "string.dump" end
    if math.random or math.randomseed then present[#present + 1] = "math.random" end
    return { present = present }
  end,
  gc = function() return setmetatable({}, { __gc = function() end }) end,
  meta = function() local t = setmetatable({}, { __index = function() return 5 end }); return t.x end,
  missing = function() return require("nope") end,
  escape = function() return require("..secret") end,
  move = function() local t = { 1, 2, 3 }; table.move(t, 1, 3, 2); return t end,
  bigmove = function() local t = {}; table.move(t, 1, 1000000000000, 2); return 1 end,
  rep = function() return #string.rep("", 1000000000000000) end,
  sparse = function() return { [1] = 1, [3] = 3 } end,
  mixed = function() return { 1, a = 2 } end,
  binary = function() return "\255\254" end,
  fn = function() return function() end end,
}
)lua"), {}, kPlainManifest);
    auto probe = host->CallHandler("probe", "{}");
    Require(probe.Succeeded() && *probe.value == R"({"present":{}})", "沙盒里没有危险库和函数：" + probe.value.value_or(Codes(probe.diagnostics)));
    auto gc = host->CallHandler("gc", "{}");
    Require(!gc.Succeeded() && HasCode(gc.diagnostics, "PLUGIN_LUA_ERROR") && gc.diagnostics[0].message.find("__gc") != std::string::npos,
        "元表不能带 __gc");
    auto meta = host->CallHandler("meta", "{}");
    Require(meta.Succeeded() && *meta.value == "5", "普通元表照常可用");
    auto missing = host->CallHandler("missing", "{}");
    Require(!missing.Succeeded() && missing.diagnostics[0].message.find("找不到模块") != std::string::npos, "require 不存在的模块");
    Require(!host->CallHandler("escape", "{}").Succeeded(), "require 不能跳出插件目录");
    auto move = host->CallHandler("move", "{}");
    Require(move.Succeeded() && *move.value == "[1,1,2,3]", "table.move 的 Lua 实现与 C 版一致：" + move.value.value_or(""));
    auto bigmove = host->CallHandler("bigmove", "{}");
    Require(HasCode(bigmove.diagnostics, "PLUGIN_LUA_BUDGET"), "table.move 大范围按预算停下");
    auto rep = host->CallHandler("rep", "{}");
    Require(HasCode(rep.diagnostics, "PLUGIN_LUA_BUDGET"), "空串重复很多次按预算停下");
    Require(!host->CallHandler("sparse", "{}").Succeeded(), "有空洞的数组不能交给编辑器");
    Require(!host->CallHandler("mixed", "{}").Succeeded(), "数组项和命名键混用不能交给编辑器");
    Require(!host->CallHandler("binary", "{}").Succeeded(), "非 UTF-8 字符串不能交给编辑器");
    Require(!host->CallHandler("fn", "{}").Succeeded(), "函数不能交给编辑器");
    Require(host->CallHandler("meta", "{}").Succeeded(), "出错之后状态仍可用");
}

void TestBudgets() {
    Fixture fixture;
    PluginLuaLimits limits;
    limits.callTimeout = std::chrono::milliseconds(1500);
    limits.memoryBytes = 8ull * 1024 * 1024;
    auto host = MustLoad(fixture, Files(R"lua(
return {
  loop = function() while true do end end,
  pattern = function() return (string.rep("a", 200000):find(string.rep(".-", 8) .. "b")) end,
  gsub = function() return (string.gsub(string.rep("a", 200000), string.rep("a?", 30) .. string.rep("a", 30), "")) end,
  plain = function() return (string.rep("a", 1000000):find(string.rep("a", 100000) .. "b", 1, true)) end,
  memory = function() local t = {}; for i = 1, 10000000 do t[i] = { i } end; return #t end,
  pcallLoop = function() local function f() while true do end end; while true do pcall(f) end end,
  xpcallLoop = function() local function f() while true do end end; while true do xpcall(f, function(e) return e end) end end,
  sorts = function() local t = {}; for i = 1, 100000 do t[i] = 100000 - i end; while true do table.sort(t) end end,
  shared = function() local t = {}; for i = 1, 40 do t = { t, t } end; return t end,
  bigRefs = function() local s = string.rep("x", 1000000); local t = {}; for i = 1, 100 do t[i] = s end; return t end,
  ok = function() return ("abc"):find("b") end,
  empty = function() return { list = audastra.emptyArray, none = audastra.null, map = {} } end,
}
)lua"), limits, kPlainManifest);
    const auto timed = [&](std::string_view handler, std::string_view code) {
        const auto start = std::chrono::steady_clock::now();
        auto result = host->CallHandler(handler, "{}");
        const auto elapsed = std::chrono::steady_clock::now() - start;
        Require(HasCode(result.diagnostics, code), std::string(handler) + " 应报 " + std::string(code) + "：" + Codes(result.diagnostics));
        Require(elapsed < std::chrono::seconds(5), std::string(handler) + " 应在预算内停下");
    };
    timed("loop", "PLUGIN_LUA_BUDGET");
    timed("pattern", "PLUGIN_LUA_BUDGET");
    timed("gsub", "PLUGIN_LUA_BUDGET");
    timed("plain", "PLUGIN_LUA_BUDGET");
    timed("memory", "PLUGIN_LUA_MEMORY");
    // pcall / xpcall 接不住超预算的错误；C 里的排序按数据量计步。
    timed("pcallLoop", "PLUGIN_LUA_BUDGET");
    timed("xpcallLoop", "PLUGIN_LUA_BUDGET");
    timed("sorts", "PLUGIN_LUA_BUDGET");
    // 交给编辑器的值边转边计大小：共享子表套 40 层、同一个大字符串引用很多次，都在转换中途停下。
    for (const auto* handler : {"shared", "bigRefs"}) {
        const auto start = std::chrono::steady_clock::now();
        auto result = host->CallHandler(handler, "{}");
        Require(!result.Succeeded(), std::string(handler) + " 应被拒绝");
        Require(std::chrono::steady_clock::now() - start < std::chrono::seconds(5), std::string(handler) + " 应在转换中途停下");
    }
    auto empty = host->CallHandler("empty", "{}");
    Require(empty.Succeeded() && *empty.value == R"({"list":[],"map":{},"none":null})", "空数组、null、空表：" + (empty.value ? *empty.value : Codes(empty.diagnostics)));
    auto ok = host->CallHandler("ok", "{}");
    Require(ok.Succeeded() && *ok.value == "2", "超预算之后下一次调用照常：" + Codes(ok.diagnostics));
    Require(host->MemoryPeak() <= limits.memoryBytes, "内存峰值不超过上限");
}

// 一条指令或一次 C 调用就很重的写法：%b 配对扫描、utf8.len、format %q、表头插入、长串比较。
// 每种都写成停不下来的循环，要求在墙钟预算加 0.5 秒内停下（看门狗 + 按数据量计步）。
void TestHeavyCalls() {
    Fixture fixture;
    PluginLuaLimits limits;
    limits.callTimeout = std::chrono::milliseconds(1500);
    auto host = MustLoad(fixture, Files(R"lua(
return {
  balance = function() return (string.rep("(", 30000000):find("%b()")) end,
  utf8len = function() local s = string.rep("a", 30000000); while true do utf8.len(s) end end,
  quoted = function() local s = string.rep("a", 4000000); while true do local _ = ("%q"):format(s) end end,
  front = function() local t = {}; for i = 1, 1000000 do t[i] = i end; while true do table.insert(t, 1, 0); table.remove(t, 1) end end,
  compare = function()
    local a, b = string.rep("a", 12000000), string.rep("a", 11999999) .. "a"
    while true do local _ = (a == b) end
  end,
  append = function() local t = {}; for i = 1, 200000 do table.insert(t, i) end; for i = 1, 200000 do table.remove(t) end; return #t end,
  frontFloat = function()
    local t = {}; for i = 1, 100000 do t[i] = i end
    for _ = 1, 200 do table.insert(t, 1.0, 0); table.remove(t, 1.0) end
    return #t
  end,
}
)lua"), limits, kPlainManifest);
    for (const auto* handler : {"balance", "utf8len", "quoted", "front", "compare"}) {
        const auto start = std::chrono::steady_clock::now();
        auto result = host->CallHandler(handler, "{}");
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
        Require(HasCode(result.diagnostics, "PLUGIN_LUA_BUDGET"), std::string(handler) + " 应报 PLUGIN_LUA_BUDGET：" + Codes(result.diagnostics));
        Require(elapsed < limits.callTimeout + std::chrono::milliseconds(500),
            std::string(handler) + " 停得太晚：" + std::to_string(elapsed.count()) + " ms");
    }
    // 往末尾追加、从末尾删不搬移，照常便宜：20 万次在预算里做完。
    auto append = host->CallHandler("append", "{}");
    Require(append.Succeeded() && *append.value == "0", "末尾追加和删除不该按表长计费：" + Codes(append.diagnostics));
    // 位置写成浮点 1.0 也按搬移数计费：200 次表头插入加删除，每次搬 10 万项，超过 2000 万步的预算（不计费时直接跑完）。
    auto frontFloat = host->CallHandler("frontFloat", "{}");
    Require(HasCode(frontFloat.diagnostics, "PLUGIN_LUA_BUDGET"), "浮点位置绕过了插入/删除计费：" + Codes(frontFloat.diagnostics));
}

void TestLoadFailures() {
    Fixture fixture;
    auto missingHandler = LoadWith(fixture, Files("return {}"));
    Require(HasCode(missingHandler.diagnostics, "PLUGIN_LUA_HANDLER_MISSING"), "清单处理函数缺失：" + Codes(missingHandler.diagnostics));
    auto syntax = LoadWith(fixture, Files("return {"));
    Require(HasCode(syntax.diagnostics, "PLUGIN_LUA_ERROR"), "语法错误");
    auto late = LoadWith(fixture, Files(R"lua(
return {
  count = function()
    audastra.operators.register{ id = "late", title = "x", execute = function() end }
  end,
}
)lua"));
    Require(late.Succeeded() && late.value, "加载成功");
    auto lateCall = (*late.value)->CallHandler("count", "{}");
    Require(!lateCall.Succeeded() && lateCall.diagnostics[0].message.find("只能在 main.lua 加载时登记") != std::string::npos, "加载后不能登记");
    auto badId = LoadWith(fixture, Files(R"lua(
audastra.operators.register{ id = "Bad Id", title = "x", execute = function() end }
return { count = function() end }
)lua"));
    Require(!badId.Succeeded(), "操作 id 不合法");
    auto badSlot = LoadWith(fixture, Files(R"lua(
audastra.operators.register{ id = "x", title = "x", menus = { "Bad" }, execute = function() end }
return { count = function() end }
)lua"));
    Require(!badSlot.Succeeded(), "插槽 id 不合法");
    auto unknownField = LoadWith(fixture, Files(R"lua(
audastra.operators.register{ id = "x", title = "x", colour = "red", execute = function() end }
return { count = function() end }
)lua"));
    Require(!unknownField.Succeeded(), "操作里不认识的字段报错");
    auto loop = LoadWith(fixture, Files("while true do end"), [] { PluginLuaLimits l; l.loadTimeout = std::chrono::milliseconds(800); return l; }());
    Require(HasCode(loop.diagnostics, "PLUGIN_LUA_BUDGET"), "加载时死循环按预算停下");
    auto process = LoadWith(fixture, Files(), {}, R"({
      "schema": 1, "id": "sample", "name": "Sample", "version": "1.0.0", "api": "^1.0",
      "runtimes": { "lua": { "main": "lua/main.lua" } }, "permissions": ["process"] })");
    Require(HasCode(process.diagnostics, "PLUGIN_LUA_PERMISSION"), "受限 Lua 不能申请 process");
    // game.env 只给危险层（清单有 unsafe），和插件目录同一条规则。
    auto env = LoadWith(fixture, Files(), {}, R"({
      "schema": 1, "id": "sample", "name": "Sample", "version": "1.0.0", "api": "^1.0",
      "runtimes": { "lua": { "main": "lua/main.lua" } }, "permissions": ["game.env"] })");
    Require(HasCode(env.diagnostics, "PLUGIN_LUA_PERMISSION"), "标准层不能申请 game.env");
    auto unsafeEnv = LoadWith(fixture, Files(), {}, R"({
      "schema": 1, "id": "sample", "name": "Sample", "version": "1.0.0", "api": "^1.0",
      "runtimes": { "lua": { "main": "lua/main.lua" } }, "permissions": ["map.read", "game.env"],
      "unsafe": { "testedEditors": ["0.6.0"] } })");
    Require(unsafeEnv.Succeeded(), "危险层可以申请 game.env：" + Codes(unsafeEnv.diagnostics));
    auto noEntry = LoadWith(fixture, {{"lua/other.lua", "return {}"}});
    Require(HasCode(noEntry.diagnostics, "PLUGIN_LUA_ENTRY"), "没有入口文件");
}

void TestQueuedEvents() {
    Fixture fixture;
    auto host = MustLoad(fixture, Files(R"lua(
local seen = {}
audastra.events.on("map.saved", function(p) seen[#seen + 1] = p.n end)
return {
  count = function() end,
  emit = function()
    audastra.tools.call("emit", {})
    return #seen
  end,
  seen = function() return seen end,
}
)lua"));
    fixture.tool = [&](std::string_view, std::string_view) {
        // 插件执行中，工具发出事件：先排队，外层调用结束后再送。
        (void)fixture.host->DispatchEvent("map.saved", R"({"n":1})");
        (void)fixture.host->DispatchEvent("map.saved", R"({"n":2})");
        return Result<std::string>::Success("{}");
    };
    auto emitted = host->CallHandler("emit", "{}");
    Require(emitted.Succeeded() && *emitted.value == "0", "执行中发出的事件不插队");
    auto seen = host->CallHandler("seen", "{}");
    Require(seen.Succeeded() && *seen.value == "[1,2]", "外层调用结束后按顺序送达：" + seen.value.value_or(""));
}

// 设置描述（contributes.settings）：没设过的键按默认值读，设过的读设的值；布局给设置页用；写错的描述整个插件不加载。
constexpr std::string_view kSettingsManifest = R"({
  "schema": 1, "id": "sample", "name": "Sample", "version": "1.2.3", "api": "^1.0",
  "runtimes": { "lua": { "main": "lua/main.lua" } },
  "permissions": ["map.read"],
  "contributes": { "settings": { "schema": "settings.json" } }
})";

void TestSettingsSchema() {
    constexpr std::string_view main = R"lua(
audastra.operators.register{ id = "read", title = "读设置", execute = function()
  return { level = audastra.settings.get("level"), mode = audastra.settings.get("mode"), other = audastra.settings.get("other") }
end }
return {}
)lua";
    const std::string schema = R"({"fields":[
      {"key":"level","type":"integer","text":"等级","default":3,"min":1,"max":10,"description":"说明"},
      {"key":"mode","type":"enum","text":"模式","default":"b","items":[{"value":"a","text":"甲"},{"value":"b","text":"乙"}]}]})";
    Fixture fixture;
    auto loaded = LoadWith(fixture, {{"lua/main.lua", std::string(main)}, {"settings.json", schema}}, {}, kSettingsManifest);
    Require(loaded.Succeeded() && loaded.value, "有设置描述的插件加载：" + Codes(loaded.diagnostics));
    auto& host = **loaded.value;
    auto read = host.ExecuteOperator("read", "{}");
    Require(read.Succeeded() && *read.value == R"({"level":3,"mode":"b"})", "没设过按默认值读：" + read.value.value_or(Codes(read.diagnostics)));
    fixture.settings["plugins/settings/sample/level"] = "7";
    read = host.ExecuteOperator("read", "{}");
    Require(read.Succeeded() && *read.value == R"({"level":7,"mode":"b"})", "设过的读设的值");
    const auto layout = Json::parse(host.SettingsLayout());
    Require(layout["kind"] == "column" && layout["items"].size() == 3 && layout["items"][0]["kind"] == "prop"
        && layout["items"][0]["default"] == 3 && layout["items"][0]["max"] == 10 && layout["items"][1]["kind"] == "label"
        && layout["items"][2]["items"].size() == 2, "设置页布局：" + std::string(host.SettingsLayout()));

    const auto refused = [&](const std::string& text) {
        Fixture other;
        auto result = LoadWith(other, {{"lua/main.lua", std::string(main)}, {"settings.json", text}}, {}, kSettingsManifest);
        return HasCode(result.diagnostics, "PLUGIN_SETTINGS_SCHEMA_INVALID");
    };
    Require(refused(R"({"fields":[{"key":"level","type":"integer","text":"等级"}]})"), "缺默认值");
    Require(refused(R"({"fields":[{"key":"level","type":"integer","text":"等级","default":1.5}]})"), "整数字段给了小数");
    Require(refused(R"({"fields":[{"key":"level","type":"integer","text":"等级","default":20,"max":10}]})"), "默认值超出范围");
    Require(refused(R"({"fields":[{"key":"mode","type":"enum","text":"模式","default":"c","items":[{"value":"a","text":"甲"}]}]})"), "默认值不在枚举里");
    Require(refused(R"({"fields":[{"key":"a","type":"bool","text":"x","default":true},{"key":"a","type":"bool","text":"y","default":true}]})"), "键重复");
    Require(refused(R"({"fields":[{"key":"../grants","type":"bool","text":"x","default":true}]})"), "键不合法");
    Require(refused(R"({"fields":[{"key":"a","type":"bool","text":"x","default":true,"color":"red"}]})"), "不认识的项");
    Require(refused("not json"), "不是 JSON");
    Fixture missing;
    auto noFile = LoadWith(missing, {{"lua/main.lua", std::string(main)}}, {}, kSettingsManifest);
    Require(HasCode(noFile.diagnostics, "PLUGIN_LUA_SETTINGS"), "没有设置描述文件");
}

// 性能出口（渲染会话审查 f）：地图有 5000 个对象时，列出全部对象的面板在默认预算内一次画完，
// 数据分页取自编辑器工具（每页 128 个，与 objects_list 的上限相同）。
void TestLargePanel() {
    constexpr std::string_view main = R"lua(
local rows = {}
local function refresh()
  rows = {}
  local offset = 0
  while true do
    local page = audastra.tools.call("objects_list", { kind = "unit", page = { offset = offset, limit = 128 } })
    for _, item in ipairs(page.items) do rows[#rows + 1] = { text = item.id .. " " .. item.name, operator = "pick", args = { id = item.id } } end
    offset = offset + #page.items
    if not page.truncated then break end
  end
end
audastra.operators.register{ id = "pick", title = "选中", execute = function() end }
audastra.operators.register{ id = "refresh", title = "刷新", execute = function() refresh(); return #rows end }
audastra.panels.register{ id = "all", title = "全部对象", draw = function(layout)
  layout:label(#rows .. " 个对象", { style = "heading" })
  layout:list{ rows = rows, height = 400 }
  layout:canvas{ width = 200, height = 80, operator = "pick",
    shapes = { { kind = "rect", x = 0, y = 0, w = 200 * #rows / 5000, h = 10, fill = "#40c090", id = "bar" } } }
end }
return {}
)lua";
    Fixture fixture;
    fixture.tool = [](std::string_view, std::string_view arguments) {
        const auto args = Json::parse(arguments);
        const int offset = args["page"]["offset"].get<int>(), limit = args["page"]["limit"].get<int>();
        Json items = Json::array();
        for (int i = offset; i < std::min(offset + limit, 5000); ++i) {
            char id[8];
            std::snprintf(id, sizeof(id), "h%03X", i);
            items.push_back({{"id", id}, {"name", "单位" + std::to_string(i)}});
        }
        return Result<std::string>::Success(Json{{"ok", true}, {"items", items}, {"total", 5000},
            {"truncated", offset + limit < 5000}}.dump());
    };
    auto host = MustLoad(fixture, {{"lua/main.lua", std::string(main)}}, {}, kPlainManifest);
    const auto started = std::chrono::steady_clock::now();
    auto refreshed = host->ExecuteOperator("refresh", "{}");
    Require(refreshed.Succeeded() && *refreshed.value == "5000", "分页取完 5000 个对象：" + refreshed.value.value_or(Codes(refreshed.diagnostics)));
    auto drawn = host->DrawPanel("all", "{}");
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started);
    Require(drawn.Succeeded() && drawn.value, "5000 行的面板在默认预算内画完：" + Codes(drawn.diagnostics));
    const auto layout = Json::parse(*drawn.value);
    Require(layout["items"][1]["rows"].size() == 5000, "列表 5000 行");
    Require(layout["items"][2]["kind"] == "canvas" && layout["items"][2]["shapes"][0]["id"] == "bar"
        && layout["items"][2]["shapes"][0]["w"] == 200, "画布的形状原样交给界面");
    Require(elapsed < std::chrono::milliseconds(2000), "取数加画面板不到 2 秒：" + std::to_string(elapsed.count()) + " 毫秒");
}

// 清单 mcpTools：参数 schema 从插件目录读出、核对是对象；处理函数按 Agent 工具调用。
constexpr std::string_view kToolManifest = R"({
  "schema": 1, "id": "sample", "name": "Sample", "version": "1.2.3", "api": "^1.0",
  "runtimes": { "lua": { "main": "lua/main.lua" } },
  "permissions": ["map.read", "map.edit"],
  "contributes": { "mcpTools": [{ "name": "sample_echo", "description": "回显", "inputSchema": "tools/echo.json",
    "permission": "edit", "handler": "echo" }] }
})";

void TestAgentTools() {
    constexpr std::string_view main = "return { echo = function(args) return { got = args.n } end }";
    Fixture fixture;
    auto loaded = LoadWith(fixture, {{"lua/main.lua", std::string(main)}, {"tools/echo.json", R"({"type":"object"})"}}, {}, kToolManifest);
    Require(loaded.Succeeded() && loaded.value, "有 Agent 工具的插件加载：" + Codes(loaded.diagnostics));
    auto& host = **loaded.value;
    Require(host.AgentTools().size() == 1 && host.AgentTools()[0].edit && host.AgentTools()[0].handler == "echo", "工具登记");
    auto echoed = host.CallHandler("echo", R"({"n":5})");
    Require(echoed.Succeeded() && *echoed.value == R"({"got":5})", "工具调用");
    const auto refused = [&](std::map<std::string, std::string> files) {
        Fixture other;
        files.emplace("lua/main.lua", std::string(main));
        return HasCode(LoadWith(other, std::move(files), {}, kToolManifest).diagnostics, "PLUGIN_LUA_TOOL_SCHEMA");
    };
    Require(refused({}), "没有 schema 文件");
    Require(refused({{"tools/echo.json", "[]"}}), "schema 不是对象");
    Require(refused({{"tools/echo.json", R"({"type":"string"})"}}), "schema 不是 object 类型");
    Require(refused({{"tools/echo.json", "{"}}), "schema 不是 JSON");
}

// 读 SDK 示例插件目录（sdk/plugins/examples/<name>）里的全部文件和清单。
PluginLuaLoad SampleLoad(std::string_view name) {
    const std::filesystem::path root = std::filesystem::path(AUDASTRA_SDK_DIR) / "examples" / std::string(name);
    PluginLuaLoad load;
    std::string manifestText;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(root)) {
        if (!entry.is_regular_file()) continue;
        std::ifstream input(entry.path(), std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
        const auto relative = entry.path().lexically_relative(root).generic_string();
        if (relative == "plugin.json") manifestText = text;
        load.files.emplace(relative, Bytes(text));
    }
    load.manifest = Manifest(manifestText);
    return load;
}

// SDK 示例插件 objcount（sdk/plugins/examples/objcount）按文档写法能加载、能用。
void TestSamplePlugin() {
    auto load = SampleLoad("objcount");
    Fixture fixture;
    fixture.tool = [](std::string_view name, std::string_view arguments) {
        Require(name == "objects_list", "示例只调 objects_list");
        const auto args = Json::parse(arguments);
        Require(args["scope"] == "custom" && args["page"]["limit"] == 1, "示例的参数");
        const auto kind = args["kind"].get<std::string>();
        return Result<std::string>::Success(R"({"ok":true,"items":[],"total":)" + std::to_string(kind.size()) + "}");
    };
    load.services = fixture.Services();
    auto loaded = PluginLuaHost::Load(std::move(load));
    Require(loaded.Succeeded() && loaded.value, "示例插件加载：" + Codes(loaded.diagnostics));
    auto& host = **loaded.value;
    Require(host.Operators().size() == 3 && host.Panels().size() == 1 && host.Events().size() == 2, "示例插件的登记");
    Require(host.SettingsLayout().find("allKinds") != std::string_view::npos, "示例插件有设置页");
    Require(host.AgentTools().size() == 1 && host.AgentTools()[0].name == "objcount_custom" && !host.AgentTools()[0].edit
        && Json::parse(host.AgentTools()[0].inputSchema)["required"][0] == "kind", "示例插件的 Agent 工具");
    auto counted = host.CallHandler("countTool", R"({"kind":"unit"})");
    Require(counted.Succeeded() && *counted.value == R"({"custom":4,"kind":"unit"})", "Agent 工具：" + counted.value.value_or(Codes(counted.diagnostics)));
    auto refreshed = host.ExecuteOperator("refresh", R"({"source":"commands"})");
    Require(refreshed.Succeeded() && *refreshed.value == R"({"ability":7,"item":4,"unit":4})", "刷新：" + refreshed.value.value_or(Codes(refreshed.diagnostics)));
    fixture.settings["plugins/settings/objcount/allKinds"] = "true";
    refreshed = host.ExecuteOperator("refresh", "{}");
    Require(refreshed.Succeeded() && Json::parse(*refreshed.value).size() == 7, "打开“统计全部七类”以后统计七类");
    auto drawn = host.DrawPanel("summary", "{}");
    Require(drawn.Succeeded() && drawn.value->find("单位：4") != std::string::npos, "面板：" + drawn.value.value_or(Codes(drawn.diagnostics)));
    auto poll = host.PollOperator("show-id", R"({"object_type":"unit","object_id":""})");
    Require(poll.Succeeded() && !*poll.value, "没选中对象时右键项不出现");
    poll = host.PollOperator("show-id", R"({"object_type":"unit","object_id":"h000","custom":true})");
    Require(poll.Succeeded() && *poll.value, "选中对象时右键项出现");
    Require(host.ExecuteOperator("show-id", R"({"object_type":"unit","object_id":"h000","custom":true})").Succeeded()
        && std::find(fixture.logs.begin(), fixture.logs.end(), "info:unit h000（自定义：true）") != fixture.logs.end(), "右键项写日志");
    auto units = host.ExecuteOperator("count-units", "{}");
    Require(units.Succeeded() && *units.value == R"({"units":4})" && !fixture.notices.empty(), "清单命令");
    Require(host.DispatchEvent("map.opened", R"({"path":"x.w3x"})").empty(), "事件处理不出错");
}

// SDK 示例插件 minimapmarks：面板放在世界页（host = world）；开图后分页读完小地图图标；画布点选、列表双击；读取失败时提示。
void TestWorldPanelSample() {
    auto load = SampleLoad("minimapmarks");
    Fixture fixture;
    bool failing = false;
    fixture.tool = [&failing](std::string_view name, std::string_view arguments) {
        // 和真实工具一样：读小地图图标要地图身份（editor_state 给的 binding_token）。
        if (name == "editor_state") return Result<std::string>::Success(R"({"ok":true,"opened":true,"binding_token":"tok-1"})");
        Require(name == "editor_query_minimap_markers", "示例只调 editor_state 和 editor_query_minimap_markers");
        const auto args = Json::parse(arguments);
        if (args.value("binding_token", std::string()) != "tok-1")
            return Result<std::string>::Failure("Tools", "LIVE_EDITOR_IDENTITY_REQUIRED", "要带 binding_token。");
        if (failing) return Result<std::string>::Failure("Tools", "LIVE_EDITOR_BUSY", "地图写任务正在执行。");
        const int offset = args.value("offset", 0), end = std::min(offset + 256, 300);
        Json rows = Json::array();
        for (int i = offset; i < end; ++i)
            rows.push_back({{"row", i}, {"type", i % 3}, {"x", i % 256}, {"y", (i * 7) % 256}, {"bgra", {0, 128, 255, 255}},
                {"origin", "generated"}});
        return Result<std::string>::Success(Json{{"ok", true}, {"count", 300}, {"rows", rows}, {"next_offset", end}}.dump());
    };
    load.services = fixture.Services();
    auto loaded = PluginLuaHost::Load(std::move(load));
    Require(loaded.Succeeded() && loaded.value, "世界页示例加载：" + Codes(loaded.diagnostics));
    auto& host = **loaded.value;
    Require(host.Panels().size() == 1 && host.Panels()[0].host == "world" && host.Panels()[0].side == "right", "面板放在世界页右侧");
    Require(host.DispatchEvent("map.opened", "{}").empty() && fixture.toolCalls.size() == 3, "开图后取一次身份、分两页读完 300 个图标");
    const auto draw = [&host]() {
        auto drawn = host.DrawPanel("map", "{}");
        Require(drawn.Succeeded() && drawn.value, "世界页示例画面板：" + Codes(drawn.diagnostics));
        return Json::parse(*drawn.value);
    };
    const auto find = [](const Json& layout, std::string_view kind) {
        for (const auto& item : layout["items"])
            if (item.value("kind", std::string()) == kind) return item;
        throw std::runtime_error("面板里没有 " + std::string(kind));
    };
    auto layout = draw();
    auto canvas = find(layout, "canvas");
    Require(canvas["operator"] == "pick" && canvas["shapes"].size() == 301 && canvas["shapes"][1]["fill"] == "#ff8000"
        && canvas["shapes"][6]["id"] == 5 && canvas["shapes"][6]["w"] == 6, "画布：一个边框加 300 个图标，颜色按 BGRA 换成 #rrggbb");
    Require(find(layout, "list")["rows"].size() == 300 && find(layout, "list")["rows"][2]["text"].get<std::string>().find("玩家起始点") == 0,
        "列表 300 行，类型写成名字");
    auto picked = host.ExecuteOperator("pick", R"({"source":"panel","args":{"x":10,"y":40,"id":5}})");
    Require(picked.Succeeded() && *picked.value == "5", "画布点中第 5 个图标：" + picked.value.value_or(Codes(picked.diagnostics)));
    layout = draw();
    Require(find(layout, "canvas")["shapes"][6]["w"] == 10 && find(layout, "canvas")["shapes"][6]["stroke"] == "#ffffff"
        && layout.dump().find("选中：玩家起始点") != std::string::npos, "选中的图标放大描白，下面写出它");
    picked = host.ExecuteOperator("pick", R"({"source":"panel","args":{"row":7}})");
    Require(picked.Succeeded() && *picked.value == "7", "列表双击选中第 7 个");
    Require(host.ExecuteOperator("pick", R"({"source":"panel","args":{"x":300,"y":300}})").Succeeded()
        && draw().dump().find("选中：") == std::string::npos, "点在空处取消选中");
    failing = true;
    auto refreshed = host.ExecuteOperator("refresh", R"({"source":"commands"})");
    Require(refreshed.Succeeded() && *refreshed.value == "0" && !fixture.notices.empty()
        && draw().dump().find("地图写任务正在执行") != std::string::npos, "读取失败：清空、提示，面板写出原因");
}

// 状态区（平台设计 §11.3）：Lua 读写的就是宿主那张表；写一次修订号加 1，写同样的值不加；设置写入也加；
// 键、值、键数有上限，写失败返回 nil 和原因、状态不变。format.shortest 和编辑器写设置文件的写法相同。
void TestStateAndFormat() {
    ClearPluginStateForTesting();
    std::vector<std::string> heard;
    SetPluginStateListener([&](std::string_view plugin, std::string_view key) { heard.push_back(std::string(plugin) + "/" + std::string(key)); });
    Fixture fixture;
    auto host = MustLoad(fixture, {{"lua/main.lua", R"lua(
return {
  write = function(args)
    local ok, why = audastra.state.set(args.key, args.value)
    return { ok = ok == true, why = why or "" }
  end,
  read = function(args) return { value = audastra.state.get(args.key) } end,
  setting = function(args) return { ok = audastra.settings.set("clock", 3) == true } end,
  fmt = function(args)
    local out = {}
    for i, v in ipairs(args.values) do out[i] = audastra.format.shortest(v) end
    local fixed = {}
    for i, v in ipairs(args.values) do fixed[i] = audastra.format.fixed(v, 3) end
    local inf, why = audastra.format.shortest(math.huge)
    local parsed = {}
    for i, t in ipairs(args.texts) do
      local v = audastra.format.parseFixed(t)
      parsed[i] = v == nil and "nil" or audastra.format.shortest(v)
    end
    local big = pcall(audastra.format.shortest, 9007199254740993)
    return { text = out, fixed = fixed, inf = inf == nil and why ~= nil, parsed = parsed, big = big,
      jass = audastra.format.jassString('Sky\\A "x".mdx'), ints = audastra.format.shortest(3) }
  end,
}
)lua"}}, {}, kPlainManifest);
    const auto call = [&](std::string_view handler, std::string_view input) {
        auto result = host->CallHandler(handler, input);
        Require(result.Succeeded() && result.value, std::string(handler) + "：" + Codes(result.diagnostics));
        return Json::parse(*result.value);
    };
    Require(PluginRevision("sample") == 0, "starts at revision 0");
    Require(call("write", R"({"key":"lighting.hours","value":13.5})")["ok"] == true, "write a number");
    Require(PluginStateGet("sample", "lighting.hours") == std::optional<std::string>("13.5") && PluginRevision("sample") == 1,
        "the host sees the Lua value; revision moves");
    Require(call("write", R"({"key":"lighting.hours","value":13.5})")["ok"] == true && PluginRevision("sample") == 1,
        "same value does not move the revision");
    Require(PluginStateSet("sample", "lighting.commands", R"(["a","b"])").Succeeded(), "native side writes");
    Require(call("read", R"({"key":"lighting.commands"})")["value"] == Json::parse(R"(["a","b"])"), "Lua reads the native value");
    Require(call("read", R"({"key":"nothing"})")["value"].is_null(), "missing key reads nil");
    const auto badKey = call("write", R"({"key":".bad","value":1})");
    Require(badKey["ok"] == false && !badKey["why"].get<std::string>().empty(), "bad key refused with a reason");
    const auto big = call("write", R"({"key":"big","value":")" + std::string(17 * 1024, 'x') + R"("})");
    Require(big["ok"] == false && !PluginStateGet("sample", "big"), "values over 16 KiB refused");
    const auto before = PluginRevision("sample");
    Require(call("setting", "{}")["ok"] == true && PluginRevision("sample") == before + 1, "a settings write moves the revision too");
    Require(!PluginStateSet("sample", "k", "{bad").Succeeded(), "native side needs JSON");
    for (int i = 0; i < 300; ++i) (void)PluginStateSet("other", "k" + std::to_string(i), "1");
    Require(!PluginStateGet("other", "k256") && PluginStateGet("other", "k255"), "at most 256 keys");
    Require(PluginStateSet("sample", "lighting.hours", "null").Succeeded() && !PluginStateGet("sample", "lighting.hours"), "null deletes");
    Require(std::find(heard.begin(), heard.end(), "sample/lighting.hours") != heard.end(), "the listener hears writes");
    const auto formatted = call("fmt", R"({"values":[300000,4,0.5,0.1,-12.25,1e-7,-0.0001],"texts":["1.5","1e5","0x10"," 2","+1","-0.25"]})");
    Require(formatted["text"] == Json::parse(R"(["300000","4","0.5","0.1","-12.25","0.0000001","-0.0001"])"),
        "shortest fixed decimal: " + formatted["text"].dump());
    Require(formatted["fixed"] == Json::parse(R"(["300000","4","0.5","0.1","-12.25","0","0"])"), "fixed 3 digits: " + formatted["fixed"].dump());
    Require(formatted["inf"] == true && formatted["big"] == false && formatted["ints"] == "3", "non-finite gives nil+why; >2^53 integers error");
    Require(formatted["parsed"] == Json::parse(R"(["1.5","nil","nil","nil","nil","-0.25"])"), "parseFixed: " + formatted["parsed"].dump());
    Require(formatted["jass"] == R"("Sky\\A \"x\".mdx")", "jassString: " + formatted["jass"].get<std::string>());
    SetPluginStateListener({});
    ClearPluginStateForTesting();
}

// 交给插件的工具结果里截本机路径的字段清单（PluginToolPaths.h）和 tools.reference.json 的结果形状一致：
// 形状里键名含 path、folder、file 的字段都在清单里（除了 editor_state.map_file，它是文件的状态），
// 清单里的字段（除了 editor_state.map）都能在形状里找到。
void TestToolPathFields() {
    std::ifstream file(std::filesystem::path(AUDASTRA_SDK_DIR) / "api" / "tools.reference.json", std::ios::binary);
    const auto reference = Json::parse(std::string((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>()));
    std::vector<std::pair<std::string, std::string>> found;
    const std::function<void(const std::string&, const Json&, const std::string&)> walk =
        [&](const std::string& tool, const Json& node, const std::string& prefix) {
            if (!node.is_object()) return;
            for (auto item = node.begin(); item != node.end(); ++item) {
                auto lowered = item.key();
                std::transform(lowered.begin(), lowered.end(), lowered.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                const auto path = prefix + item.key();
                if (item->is_array()) {
                    if (!item->empty()) walk(tool, item->front(), path + "[].");
                } else if (item->is_object()) {
                    walk(tool, *item, path + ".");
                } else if (lowered.find("path") != std::string::npos || lowered.find("folder") != std::string::npos
                    || lowered.find("file") != std::string::npos) {
                    found.emplace_back(tool, path);
                }
            }
        };
    for (const auto& tool : reference.at("tools"))
        if (tool.contains("resultShapes"))
            for (const auto& shape : tool.at("resultShapes")) walk(tool.at("name").get<std::string>(), shape, "");
    const auto fields = War3Map::Plugins::PluginToolPathFields();
    const auto listed = [&](const std::string& tool, const std::string& path) {
        return std::any_of(fields.begin(), fields.end(), [&](const auto& field) { return field.tool == tool && field.field == path; });
    };
    Require(!found.empty(), "结果形状里有路径字段");
    for (const auto& [tool, path] : found)
        Require(listed(tool, path) || (tool == "editor_state" && path == "map_file"), "路径字段没有登记：" + tool + " " + path);
    for (const auto& field : fields) {
        if (field.tool == "editor_state" && field.field == "map") continue;
        Require(std::any_of(found.begin(), found.end(), [&](const auto& item) { return item.first == field.tool && item.second == field.field; }),
            "清单里的字段在结果形状里找不到：" + std::string(field.tool) + " " + std::string(field.field));
    }
}

} // namespace

// R4：插件自己的地图设置。宿主给了服务才有；get 返回表，set 收表、把 JSON 交给宿主，宿主拒绝时返回 nil 和原因。
void TestMapSettings() {
    const std::string main = R"lua(
audastra.operators.register{ id = "bump", title = "加一", execute = function(ctx)
  local value, err = audastra.map_settings.get()
  if not value then error(err) end
  value.count = (value.count or 0) + 1
  local ok, why = audastra.map_settings.set(value)
  return { ok = ok == true, why = why, count = value.count, mode = value.mode }
end }
audastra.operators.register{ id = "bad", title = "传错", execute = function(ctx) audastra.map_settings.set("x") end }
)lua";
    constexpr std::string_view manifest = R"({"schema":1,"id":"sample","name":"Sample","version":"1.2.3","api":"^1.0",
"runtimes":{"lua":{"main":"lua/main.lua"}},"permissions":["map.read","map.edit"]})";
    Fixture fixture;
    std::string stored = R"({"count":2,"mode":"a"})";
    bool refuse = false;
    PluginLuaLoad load;
    load.manifest = Manifest(manifest);
    load.files.emplace("lua/main.lua", Bytes(main));
    load.services = fixture.Services();
    load.services.mapSettingsGet = [&]() { return Result<std::string>::Success(stored); };
    load.services.mapSettingsSet = [&](std::string_view value) {
        if (refuse) return Status::Failure("Plugins", "PLUGIN_MAP_SETTINGS_DENIED", "插件不能改地图设置：只读");
        stored = std::string(value);
        return Status::Ok();
    };
    auto loaded = PluginLuaHost::Load(std::move(load));
    Require(loaded.Succeeded() && loaded.value, "地图设置插件应能加载：" + Codes(loaded.diagnostics));
    auto& host = **loaded.value;
    auto bumped = host.ExecuteOperator("bump", "{}");
    Require(bumped.Succeeded() && *bumped.value == R"({"count":3,"mode":"a","ok":true})", "读改写：" + bumped.value.value_or(Codes(bumped.diagnostics)));
    Require(stored == R"({"count":3,"mode":"a"})", "交给宿主的 JSON：" + stored);
    refuse = true;
    bumped = host.ExecuteOperator("bump", "{}");
    Require(bumped.Succeeded() && bumped.value->find("只读") != std::string::npos && bumped.value->find(R"("ok":false)") != std::string::npos,
        "宿主拒绝时返回原因：" + bumped.value.value_or(Codes(bumped.diagnostics)));
    Require(!host.ExecuteOperator("bad", "{}").Succeeded(), "set 要传表");
    // 没声明 mapSettings（宿主不给服务）：调用报错。
    Fixture plain;
    auto without = MustLoad(plain, {{"lua/main.lua", main}}, {}, manifest);
    const auto refused = without->ExecuteOperator("bump", "{}");
    Require(!refused.Succeeded() && Codes(refused.diagnostics).find("mapSettings") != std::string::npos, "没有地图设置：" + Codes(refused.diagnostics));
}

// 操作的 pick：写法和拒绝。
void TestOperatorPick() {
    const auto load = [](std::string_view pick) {
        Fixture fixture;
        return LoadWith(fixture, {{"lua/main.lua", "audastra.operators.register{ id = \"p\", title = \"x\", pick = " + std::string(pick)
            + ", execute = function(ctx) return ctx.pick end }\nreturn { count = function() end }"}});
    };
    auto simple = load("\"point\"");
    Require(simple.Succeeded() && simple.value, "种类写成一个名字：" + Codes(simple.diagnostics));
    const auto one = (*simple.value)->Operators();
    Require(one[0].pick && one[0].pick->kinds == std::vector<std::string>{"point"} && !one[0].pick->keep && one[0].pick->hint.empty(),
        "只写种类时其余用默认");
    Require(!one[1].pick, "清单命令没有 pick");
    auto full = load("{ kinds = { \"units\", \"doodads\", \"units\" }, hint = \"要替换的树\", keep = true }");
    Require(full.Succeeded() && full.value, "完整写法：" + Codes(full.diagnostics));
    const auto two = (*full.value)->Operators();
    Require(two[0].pick->kinds == std::vector<std::string>{"units", "doodads"} && two[0].pick->keep && two[0].pick->hint == "要替换的树",
        "种类去重，提示和连续点选");
    auto passed = (*full.value)->ExecuteOperator("p", R"({"pick":{"kind":"units","source_index":3}})");
    Require(passed.Succeeded() && *passed.value == R"({"kind":"units","source_index":3})", "点到的东西在 ctx.pick 里");
    for (const std::string_view bad : {"\"trees\"", "{}", "{ kinds = {} }", "{ kinds = { \"point\" }, keep = 1 }",
             "{ kinds = { \"point\" }, radius = 3 }", "7"})
        Require(!load(bad).Succeeded(), "写错的 pick 要拒绝：" + std::string(bad));
}

// 世界页标记：各种形状、写错时整份拒绝、数量上限；没有世界页的环境调用直接报错。
void TestWorldMarkers() {
    const auto parsed = ParseWorldMarkers(R"([{"kind":"circle","x":1,"y":2,"radius":64,"color":"#ff8000"},
        {"kind":"cross","x":0,"y":0,"radius":32},{"kind":"rect","left":-64,"bottom":-32,"right":64,"top":32},
        {"kind":"line","points":[{"x":0,"y":0},{"x":10,"y":0},{"x":10,"y":10}]}])");
    Require(parsed.Succeeded() && parsed.value && parsed.value->size() == 4, "四种标记：" + Codes(parsed.diagnostics));
    const auto& markers = *parsed.value;
    Require(markers[0].kind == WorldMarker::Kind::Circle && markers[0].radius == 64 && markers[0].color[0] == 1.0f
        && std::abs(markers[0].color[1] - 128.0f / 255.0f) < 1e-6f && markers[0].color[2] == 0.0f, "圆和颜色");
    Require(markers[2].points == std::vector<std::array<float, 2>>{{-64, -32}, {64, 32}} && markers[3].points.size() == 3, "矩形和折线");
    Require(ParseWorldMarkers("{}").value->empty() && ParseWorldMarkers("[]").value->empty(), "空表清掉全部");
    for (const std::string_view bad : {"3", "[3]", "[{}]", R"([{"kind":"star"}])", R"([{"kind":"circle","x":1,"y":2}])",
             R"([{"kind":"circle","x":1,"y":2,"radius":0}])", R"([{"kind":"circle","x":1e9,"y":2,"radius":5}])",
             R"([{"kind":"circle","x":1,"y":2,"radius":5,"color":"red"}])", R"([{"kind":"circle","x":1,"y":2,"radius":5,"z":1}])",
             R"([{"kind":"rect","left":1,"bottom":0,"right":0,"top":1}])", R"([{"kind":"line","points":[{"x":0,"y":0}]}])",
             R"([{"kind":"line","points":[{"x":0,"y":0},[1,2]]}])"}) {
        const auto result = ParseWorldMarkers(bad);
        Require(!result.Succeeded() && Codes(result.diagnostics).find("PLUGIN_WORLD_MARKERS_INVALID") != std::string::npos,
            "写错的标记要拒绝：" + std::string(bad));
    }
    const auto many = [](std::size_t count) {
        Json list = Json::array();
        for (std::size_t i = 0; i < count; ++i) list.push_back({{"kind", "cross"}, {"x", 0}, {"y", 0}, {"radius", 8}});
        return ParseWorldMarkers(list.dump());
    };
    Require(many(kWorldMarkerLimit).Succeeded() && !many(kWorldMarkerLimit + 1).Succeeded(), "数量上限");
    // 很大的圆每个 512 段：117 个还画得下，118 个超过合计上限，说明原因。
    const auto circles = [](std::size_t count) {
        Json list = Json::array();
        for (std::size_t i = 0; i < count; ++i) list.push_back({{"kind", "circle"}, {"x", 0}, {"y", 0}, {"radius", 3000}});
        return ParseWorldMarkers(list.dump());
    };
    const auto tooMany = circles(118);
    Require(circles(117).Succeeded() && !tooMany.Succeeded() && tooMany.diagnostics.front().message.find("第 118 个") != std::string::npos,
        "展开后的线段合计上限");

    Fixture fixture;
    auto host = MustLoad(fixture, {{"lua/main.lua", R"lua(
audastra.operators.register{ id = "draw", title = "画", execute = function(ctx)
  local ok, why = audastra.world.set_markers(ctx.markers)
  return { ok = ok == true, why = why or "" }
end }
return { count = function() end })lua"}});
    auto drawn = host->ExecuteOperator("draw", R"({"markers":[{"kind":"cross","x":5,"y":6,"radius":8}]})");
    Require(drawn.Succeeded() && Json::parse(*drawn.value).at("ok") == true && fixture.markers.size() == 1, "画上去返回 true：" + Codes(drawn.diagnostics));
    drawn = host->ExecuteOperator("draw", R"({"markers":[{"kind":"cross"}]})");
    Require(drawn.Succeeded() && Json::parse(*drawn.value).at("ok") == false && !Json::parse(*drawn.value).at("why").get<std::string>().empty()
        && fixture.markers.size() == 1, "写错时返回 nil 和原因，原来的标记不动：" + Codes(drawn.diagnostics));
    drawn = host->ExecuteOperator("draw", R"({"markers":{}})");
    Require(drawn.Succeeded() && fixture.markers.empty(), "空表清掉");
}

// SDK 示例插件 measure：工具条按钮、连续点选、标记；开图时清空。
void TestMeasureSample() {
    auto load = SampleLoad("measure");
    Fixture fixture;
    load.services = fixture.Services();
    auto loaded = PluginLuaHost::Load(std::move(load));
    Require(loaded.Succeeded() && loaded.value, "测距示例加载：" + Codes(loaded.diagnostics));
    auto& host = **loaded.value;
    const auto ops = host.Operators();
    Require(ops.size() == 2 && ops[0].placements[0].slot == "world.toolbar" && ops[0].pick && ops[0].pick->keep, "工具条按钮和连续点选");
    const auto usable = [&host] { const auto poll = host.PollOperator("clear", "{}"); return poll.value && *poll.value; };
    Require(!usable(), "没有点时不能清除");
    Require(host.ExecuteOperator("add", R"({"pick":{"kind":"point","x":0,"y":0,"z":12}})").Succeeded() && fixture.markers.size() == 1
        && fixture.notices.empty(), "第一个点只画叉");
    const auto second = host.ExecuteOperator("add", R"({"pick":{"kind":"point","x":300,"y":400}})");
    Require(second.Succeeded() && Json::parse(*second.value)["length"] == 500.0 && fixture.markers.size() == 3
        && fixture.markers[2].kind == WorldMarker::Kind::Line && fixture.notices.size() == 1, "第二个点画出线并报总长");
    Require(usable() && host.ExecuteOperator("clear", "{}").Succeeded() && fixture.markers.empty() && !usable(), "清除");
    Require(host.ExecuteOperator("add", R"({"pick":{"kind":"point","x":1,"y":1}})").Succeeded()
        && host.DispatchEvent("map.opened", "{}").empty() && fixture.markers.empty(), "开图时清空");
}

int main() {
    const std::pair<const char*, void (*)()> tests[] = {
        {"map-settings", TestMapSettings},
        {"registration-and-calls", TestRegistrationAndCalls},
        {"services", TestServices},
        {"sandbox", TestSandbox},
        {"budgets", TestBudgets},
        {"heavy-calls", TestHeavyCalls},
        {"load-failures", TestLoadFailures},
        {"queued-events", TestQueuedEvents},
        {"settings-schema", TestSettingsSchema},
        {"agent-tools", TestAgentTools},
        {"large-panel", TestLargePanel},
        {"sample-plugin", TestSamplePlugin},
        {"sample-world-panel", TestWorldPanelSample},
        {"operator-pick", TestOperatorPick},
        {"world-markers", TestWorldMarkers},
        {"sample-measure", TestMeasureSample},
        {"tool-path-fields", TestToolPathFields},
        {"state-and-format", TestStateAndFormat},
    };
    int failures = 0;
    for (const auto& [name, test] : tests) {
        try {
            test();
            std::cout << "PASS " << name << '\n';
        } catch (const std::exception& error) {
            ++failures;
            std::cout << "FAIL " << name << ": " << error.what() << '\n';
        }
    }
    return failures == 0 ? 0 : 1;
}
