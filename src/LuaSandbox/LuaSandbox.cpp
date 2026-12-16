#include "War3MapCore/LuaSandbox/LuaSandbox.h"

#include "lauxlib.h"
#include "lualib.h"

#include <algorithm>
#include <condition_variable>
#include <cstdlib>
#include <limits>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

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

// pcall / xpcall：超了指令或时间预算以后不能被接住接着跑。原样调用；返回时预算已超，就按预算错误重新抛出。
// 否则 `while true do pcall(f) end` 里 f 每次在钩子处报错都被接住，调用永远停不下来。
// 内存不在这里查：分配失败后 Lua 会先整理一次再重试，重试成功时标记已置位但脚本其实没出错；内存错误本身也受指令和时间预算约束。
int GuardedProtectedCall(lua_State* L) {
    const int arguments = lua_gettop(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, arguments, LUA_MULTRET);
    const auto& budget = BudgetOf(L);
    if (budget.budgetExceeded)
        return luaL_error(L, "%s", budget.instructions > budget.instructionLimit ? budget.instructionMessage : budget.timeoutMessage);
    return lua_gettop(L);
}

// 插件状态里在 C 里一口气做完、钩子数不到的库函数：调用前按输入规模计步。
// Insert/Remove 只按要搬移的项数计（往末尾追加、从末尾删不搬移，照常便宜）。
enum class CostKind : lua_Integer { Sort, Length, Text, Unpack, AllStrings, Insert, Remove };

int ChargedCall(lua_State* L) {
    const auto kind = static_cast<CostKind>(lua_tointeger(L, lua_upvalueindex(2)));
    std::uint64_t cost = 1;
    if (kind == CostKind::Sort || kind == CostKind::Length) {
        luaL_checktype(L, 1, LUA_TTABLE);
        const auto n = static_cast<std::uint64_t>((std::max)(luaL_len(L, 1), lua_Integer{0}));
        std::uint64_t log = 1;
        while ((std::uint64_t{1} << log) < n && log < 63) ++log;
        // 排序约 n·log2(n) 次比较；concat 按项数。
        cost += kind == CostKind::Sort ? n * log : n;
    } else if (kind == CostKind::Text) {
        std::size_t length = 0;
        if (lua_type(L, 1) == LUA_TSTRING) lua_tolstring(L, 1, &length);
        cost += length / 16;
    } else if (kind == CostKind::AllStrings) {
        // string.format：真正的数据在后面的参数里（%s、%q）。
        for (int index = 1, top = lua_gettop(L); index <= top; ++index) {
            std::size_t length = 0;
            if (lua_type(L, index) == LUA_TSTRING) lua_tolstring(L, index, &length);
            cost += length / 16;
        }
    } else if (kind == CostKind::Insert || kind == CostKind::Remove) {
        luaL_checktype(L, 1, LUA_TTABLE);
        const lua_Integer n = luaL_len(L, 1);
        const bool positioned = kind == CostKind::Insert ? lua_gettop(L) == 3 : !lua_isnoneornil(L, 2);
        // 位置按 table.insert/remove 自己的读法（luaL_checkinteger）取：1.0、"1" 这类也当整数 1，同样计费。
        int exact = 0;
        const lua_Integer at = positioned ? lua_tointegerx(L, 2, &exact) : 0;
        if (exact && at >= 1 && at <= n) cost += static_cast<std::uint64_t>(n - at) + 1;
    } else {
        const auto first = luaL_optinteger(L, 2, 1);
        const auto last = lua_isnoneornil(L, 3) ? (lua_type(L, 1) == LUA_TTABLE ? luaL_len(L, 1) : 0) : luaL_checkinteger(L, 3);
        if (last >= first) cost += static_cast<std::uint64_t>(last) - static_cast<std::uint64_t>(first);
    }
    Charge(L, cost);
    const int arguments = lua_gettop(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, arguments, LUA_MULTRET);
    return lua_gettop(L);
}

void WrapCharged(lua_State* L, const char* name, CostKind kind) {
    lua_getfield(L, -1, name);
    lua_pushinteger(L, static_cast<lua_Integer>(kind));
    lua_pushcclosure(L, ChargedCall, 2);
    lua_setfield(L, -2, name);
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

namespace {

// 看门狗：一个常驻线程记着正在执行的调用和它们的截止时间。到时间还没结束，就把那个状态的钩子改成每条指令一次，
// 下一条指令就按超时停下。只靠钩子计数时，两次检查之间一条指令（长串比较、拼接）或一次 C 调用可能很重，
// 叠起来能超时很久；有了看门狗，超时最多多出一个 C 调用的时间。
// Lua 5.3 的 lua_sethook 可以异步调用（ldebug.c：hookmask 是原子值，最多多触发一次钩子）；插件状态不开 coroutine，
// 只有主线程。互斥量保证调用结束（UnwatchCall 返回）以后看门狗不再碰这个状态；
// 它改过的钩子计数由下一次 WatchedCall 重新 InstallHook 复原。
class Watchdog {
public:
    static Watchdog& Instance() {
        // 不析构：进程退出时线程随之结束，避免静态析构顺序问题。
        static auto* watchdog = new Watchdog;
        return *watchdog;
    }
    void Watch(lua_State* lua, std::chrono::steady_clock::time_point deadline) {
        {
            std::lock_guard lock(mutex_);
            calls_[lua] = Entry{deadline, false};
        }
        wake_.notify_one();
    }
    void Unwatch(lua_State* lua) noexcept {
        std::lock_guard lock(mutex_);
        calls_.erase(lua);
    }

private:
    struct Entry {
        std::chrono::steady_clock::time_point deadline;
        bool fired = false;
    };
    Watchdog() { std::thread([this] { Run(); }).detach(); }
    void Run() {
        std::unique_lock lock(mutex_);
        for (;;) {
            const auto now = std::chrono::steady_clock::now();
            auto next = std::chrono::steady_clock::time_point::max();
            for (auto& [lua, entry] : calls_) {
                if (entry.fired) continue;
                if (entry.deadline <= now) {
                    lua_sethook(lua, Hook, LUA_MASKCOUNT, 1);
                    entry.fired = true;
                } else {
                    next = (std::min)(next, entry.deadline);
                }
            }
            if (next == std::chrono::steady_clock::time_point::max()) wake_.wait(lock);
            else wake_.wait_until(lock, next);
        }
    }
    std::mutex mutex_;
    std::condition_variable wake_;
    std::unordered_map<lua_State*, Entry> calls_;
};

} // namespace

WatchedCall::WatchedCall(lua_State* lua, int interval) : lua_(lua) {
    InstallHook(lua, interval);
    Watchdog::Instance().Watch(lua, BudgetOf(lua).deadline);
}

WatchedCall::~WatchedCall() {
    Watchdog::Instance().Unwatch(lua_);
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
    for (const char* name : {"pcall", "xpcall"}) {
        lua_getfield(lua, -1, name);
        lua_pushcclosure(lua, GuardedProtectedCall, 1);
        lua_setfield(lua, -2, name);
    }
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
        for (const char* name : {"upper", "lower", "reverse", "byte", "sub"}) WrapCharged(lua, name, CostKind::Text);
        WrapCharged(lua, "format", CostKind::AllStrings);
        lua_pop(lua, 1);
        lua_getfield(lua, -1, "utf8");
        for (const char* name : {"len", "offset", "codepoint"}) WrapCharged(lua, name, CostKind::Text);
        lua_pop(lua, 1);
        lua_getfield(lua, -1, "table");
        WrapCharged(lua, "sort", CostKind::Sort);
        WrapCharged(lua, "concat", CostKind::Length);
        WrapCharged(lua, "unpack", CostKind::Unpack);
        WrapCharged(lua, "insert", CostKind::Insert);
        WrapCharged(lua, "remove", CostKind::Remove);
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
