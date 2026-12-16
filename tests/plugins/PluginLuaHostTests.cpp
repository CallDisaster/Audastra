// 插件的受限 Lua 宿主（PluginLuaHost）：登记、调用、值的转换、require 只读快照、沙盒逃逸、预算（含 C 里的模式匹配）。
#include "War3MapCore/Plugins/PluginLuaHost.h"
#include "War3MapCore/Plugins/PluginManifest.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <functional>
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
  ok = function() return ("abc"):find("b") end,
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
    auto ok = host->CallHandler("ok", "{}");
    Require(ok.Succeeded() && *ok.value == "2", "超预算之后下一次调用照常：" + Codes(ok.diagnostics));
    Require(host->MemoryPeak() <= limits.memoryBytes, "内存峰值不超过上限");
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

} // namespace

int main() {
    const std::pair<const char*, void (*)()> tests[] = {
        {"registration-and-calls", TestRegistrationAndCalls},
        {"services", TestServices},
        {"sandbox", TestSandbox},
        {"budgets", TestBudgets},
        {"load-failures", TestLoadFailures},
        {"queued-events", TestQueuedEvents},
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
