#include "War3MapCore/LuaSandbox/LuaSandbox.h"

#include "lauxlib.h"
#include "lualib.h"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <string>

// 构建时由核验过的 lstrlib.c 生成的计步版本（src/LuaSandbox/CMakeLists.txt），只给插件状态用。
int audastra_luaopen_string_budgeted(lua_State* L);

// 生成的 lstrlib 在模式匹配的每一步、明文查找之前调用这两个函数。
void audastra_match_step(lua_State* L) {
    auto& budget = War3Map::LuaSandbox::BudgetOf(L);
    if ((++budget.matchSteps & 1023u) != 0) return;
    War3Map::LuaSandbox::Charge(L, 1024);
}

void audastra_plain_find_step(lua_State* L, std::size_t subject, std::size_t pattern) {
    // memchr + memcmp 的最坏情况约为 主题长度 × 模式长度 字节；按每 64 字节一条指令记。
    const auto worst = pattern > 1 && subject > (std::numeric_limits<std::uint64_t>::max)() / pattern
        ? (std::numeric_limits<std::uint64_t>::max)() : static_cast<std::uint64_t>(subject) * (pattern > 1 ? pattern : 1);
    War3Map::LuaSandbox::Charge(L, worst / 64 + 1);
}

namespace War3Map::LuaSandbox {
namespace {

// 每块前面记下这块的实际字节数，释放和缩小时不依赖 Lua 传进来的旧大小。
struct alignas(std::max_align_t) Allocation { std::size_t bytes; };

void Hook(lua_State* lua, lua_Debug*) {
    const int interval = lua_gethookcount(lua);
    Charge(lua, static_cast<std::uint64_t>(interval > 0 ? interval : kDefaultHookInterval));
}

// 插件状态的 setmetatable：拒绝 __gc（关闭状态时跑终结器没有预算）。
int GuardedSetMetatable(lua_State* L) {
    if (lua_type(L, 2) == LUA_TTABLE) {
        lua_pushliteral(L, "__gc");
        const bool finalizer = lua_rawget(L, 2) != LUA_TNIL;
        lua_pop(L, 1);
        if (finalizer) return luaL_error(L, "插件不能在元表里设 __gc。");
    }
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, 1);
    return 1;
}

// 插件状态的 string.rep：空串（连同空分隔符）重复很多次时 C 版只空转，钩子数不到。
int GuardedRep(lua_State* L) {
    std::size_t text = 0, separator = 0;
    luaL_checklstring(L, 1, &text);
    const lua_Integer count = luaL_checkinteger(L, 2);
    luaL_optlstring(L, 3, "", &separator);
    if (count > 0) Charge(L, static_cast<std::uint64_t>(count) / 64 + 1);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, 1);
    return 1;
}

// table.move 的 Lua 实现：与 5.3 的 C 版同样先取后存、按方向避开重叠，但每一步都在钩子计数里。
constexpr const char* kTableMove = R"lua(
local type, error, mathtype = type, error, math.type
return function(a1, f, e, t, a2)
  if a2 == nil then a2 = a1 end
  if type(a1) ~= "table" then error("bad argument #1 to 'move' (table expected)", 2) end
  if type(a2) ~= "table" then error("bad argument #5 to 'move' (table expected)", 2) end
  if mathtype(f) ~= "integer" or mathtype(e) ~= "integer" or mathtype(t) ~= "integer" then
    error("bad argument to 'move' (integer expected)", 2)
  end
  if e >= f then
    if t > e or t <= f or a1 ~= a2 then
      for i = 0, e - f do a2[t + i] = a1[f + i] end
    else
      for i = e - f, 0, -1 do a2[t + i] = a1[f + i] end
    end
  end
  return a2
end
)lua";

} // namespace

void Charge(lua_State* lua, std::uint64_t cost) {
    auto& budget = BudgetOf(lua);
    budget.instructions = cost > (std::numeric_limits<std::uint64_t>::max)() - budget.instructions
        ? (std::numeric_limits<std::uint64_t>::max)() : budget.instructions + cost;
    if (budget.instructions > budget.instructionLimit) {
        budget.budgetExceeded = true;
        luaL_error(lua, "%s", budget.instructionMessage);
    }
    if (std::chrono::steady_clock::now() >= budget.deadline) {
        budget.budgetExceeded = true;
        luaL_error(lua, "%s", budget.timeoutMessage);
    }
}

void Budget::Arm(std::uint64_t instructionBudget, std::chrono::milliseconds timeout) noexcept {
    instructionLimit = instructionBudget;
    instructions = 0;
    budgetExceeded = false;
    memoryExceeded = false;
    const auto now = std::chrono::steady_clock::now();
    const auto room = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::time_point::max() - now);
    deadline = timeout.count() <= 0 ? now : now + (std::min)(timeout, room);
}

void* Allocate(void* opaque, void* block, std::size_t, std::size_t newBytes) noexcept {
    auto& budget = *static_cast<Budget*>(opaque);
    auto* allocation = block ? static_cast<Allocation*>(block) - 1 : nullptr;
    const auto oldBytes = allocation ? allocation->bytes : 0;
    if (newBytes == 0) {
        std::free(allocation);
        budget.used -= (std::min)(oldBytes, budget.used);
        return nullptr;
    }
    if (newBytes > (std::numeric_limits<std::size_t>::max)() - sizeof(Allocation)) return nullptr;
    const auto requested = newBytes + sizeof(Allocation);
    // Lua 分配器契约：缩小不能失败。
    if (allocation && requested <= oldBytes) {
        auto* smaller = static_cast<Allocation*>(std::realloc(allocation, requested));
        if (!smaller) return block;
        smaller->bytes = requested;
        budget.used -= oldBytes - requested;
        return smaller + 1;
    }
    const auto retained = budget.used - (std::min)(oldBytes, budget.used);
    if (requested > budget.limit || retained > budget.limit - requested) {
        budget.memoryExceeded = true;
        return nullptr;
    }
    auto* replacement = static_cast<Allocation*>(std::realloc(allocation, requested));
    if (!replacement) { budget.memoryExceeded = true; return nullptr; }
    replacement->bytes = requested;
    budget.used = retained + requested;
    budget.peak = (std::max)(budget.peak, budget.used);
    return replacement + 1;
}

Budget& BudgetOf(lua_State* lua) noexcept {
    void* opaque = nullptr;
    lua_getallocf(lua, &opaque);
    return *static_cast<Budget*>(opaque);
}

void InstallHook(lua_State* lua, int interval) noexcept {
    lua_sethook(lua, Hook, LUA_MASKCOUNT, interval > 0 ? interval : kDefaultHookInterval);
}

void RemoveHook(lua_State* lua) noexcept {
    lua_sethook(lua, nullptr, 0, 0);
}

void OpenSafeLibraries(lua_State* lua, const SafeLibraryOptions& options) {
    luaL_requiref(lua, "_G", luaopen_base, 1); lua_pop(lua, 1);
    luaL_requiref(lua, "table", luaopen_table, 1); lua_pop(lua, 1);
    luaL_requiref(lua, "string", options.plugin ? audastra_luaopen_string_budgeted : luaopen_string, 1); lua_pop(lua, 1);
    luaL_requiref(lua, "math", luaopen_math, 1); lua_pop(lua, 1);
    luaL_requiref(lua, "utf8", luaopen_utf8, 1); lua_pop(lua, 1);
    lua_rawgeti(lua, LUA_REGISTRYINDEX, LUA_RIDX_GLOBALS);
    // 不能加载代码或文件。
    for (const char* name : {"dofile", "loadfile", "load", "collectgarbage"}) {
        lua_pushnil(lua);
        lua_setfield(lua, -2, name);
    }
    lua_getfield(lua, -1, "string");
    lua_pushnil(lua);
    lua_setfield(lua, -2, "dump");
    lua_pop(lua, 1);
    if (options.plugin) {
        lua_getfield(lua, -1, "math");
        for (const char* name : {"random", "randomseed"}) {
            lua_pushnil(lua);
            lua_setfield(lua, -2, name);
        }
        lua_pop(lua, 1);
        lua_getfield(lua, -1, "setmetatable");
        lua_pushcclosure(lua, GuardedSetMetatable, 1);
        lua_setfield(lua, -2, "setmetatable");
        lua_getfield(lua, -1, "string");
        lua_getfield(lua, -1, "rep");
        lua_pushcclosure(lua, GuardedRep, 1);
        lua_setfield(lua, -2, "rep");
        lua_pop(lua, 1);
        lua_getfield(lua, -1, "table");
        if (luaL_loadbufferx(lua, kTableMove, std::char_traits<char>::length(kTableMove), "=table.move", "t") != LUA_OK)
            lua_error(lua);
        lua_call(lua, 0, 1);
        lua_setfield(lua, -2, "move");
        lua_pop(lua, 1);
    }
    lua_pop(lua, 1);
}

} // namespace War3Map::LuaSandbox
