#pragma once
// 受限 Lua 的公共部分：限内存的分配器、指令计数与墙钟的钩子、只开安全库。模板宿主（LuaTemplateSandbox）
// 和插件宿主（PluginLuaHost）共用这一处实现，规则改动只改这里。用到 Lua 的头文件，只给 Lua 宿主自己包含。

#include <chrono>
#include <cstddef>
#include <cstdint>

struct lua_State;

namespace War3Map::LuaSandbox {

// 一个 Lua 状态的预算。分配器的 opaque 指针就是它（lua_newstate(Allocate, &budget)），钩子经 lua_getallocf 找回。
struct Budget {
    std::size_t limit = 0;          // 内存上限（字节，含分配头）
    std::size_t used = 0, peak = 0;
    std::uint64_t instructionLimit = 0;
    std::uint64_t instructions = 0;
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::time_point::max();
    std::uint32_t matchSteps = 0;    // 插件用的模式匹配步数（每 1024 步折成 1024 条指令）
    bool memoryExceeded = false;     // 分配超过上限（Lua 报内存错误）
    bool budgetExceeded = false;     // 指令或墙钟超过上限（钩子抛错）
    // 钩子抛出的错误文字，由宿主按自己的口径给。
    const char* instructionMessage = "执行步数超过上限（可能是死循环）";
    const char* timeoutMessage = "执行超时";
    // 宿主自己的数据；lua_getextraspace 也可以用，这里给不想占额外空间的宿主。
    void* owner = nullptr;

    // 开始一次调用：清掉指令计数和“超过”标记，按 timeout 设墙钟。内存计数保留（状态里的对象还在）。
    void Arm(std::uint64_t instructionBudget, std::chrono::milliseconds timeout) noexcept;
};

// lua_Alloc：opaque 是 Budget*。缩小永远成功（Lua 的分配器契约）；放大超过上限返回空并记 memoryExceeded。
void* Allocate(void* opaque, void* block, std::size_t oldSize, std::size_t newSize) noexcept;

// 从状态找回它的预算（分配器的 opaque）。
[[nodiscard]] Budget& BudgetOf(lua_State* lua) noexcept;

// 往预算里记 cost 条指令，超过指令数或墙钟就记 budgetExceeded 并抛 Lua 错误。C 函数里的长循环用它计数。
void Charge(lua_State* lua, std::uint64_t cost);

// 每 interval 条指令检查一次指令数和墙钟，超过就记 budgetExceeded 并抛 Lua 错误。
inline constexpr int kDefaultHookInterval = 10000;
void InstallHook(lua_State* lua, int interval = kDefaultHookInterval) noexcept;
void RemoveHook(lua_State* lua) noexcept;

// 一次受看门狗看管的调用（在 Budget::Arm 之后建）：装上 interval 的钩子，并登记截止时间；到时间还在跑，
// 看门狗把钩子改成每条指令一次，下一条指令就按超时停下。析构时撤销登记。同一状态同时只能有一个。
class WatchedCall {
public:
    WatchedCall(lua_State* lua, int interval);
    ~WatchedCall();
    WatchedCall(const WatchedCall&) = delete;
    WatchedCall& operator=(const WatchedCall&) = delete;

private:
    lua_State* lua_;
};

struct SafeLibraryOptions {
    // 插件宿主再收紧（模板宿主保持原样，输出逐字节不变）：
    // - 去掉 math.random、math.randomseed（结果要可复现）；
    // - string 用构建时生成的计步版本：模式匹配和明文查找在 C 里也计入预算，坏模式不能卡住界面；
    // - setmetatable 拒绝带 __gc 的元表（关闭状态时跑终结器没有预算）；
    // - table.move 换成 Lua 写的等价实现（C 版移动空位不分配内存，钩子又数不到）；
    //   string.rep 拒绝把空串重复超过 2^24 次（同理）。
    bool plugin = false;
};

// 只开 base、table、string、math、utf8，并去掉 dofile、loadfile、load、collectgarbage、string.dump。
// print、require 由宿主自己换成收集输出、只读内存里文件的版本。必须在保护调用里执行（可能内存不足）。
void OpenSafeLibraries(lua_State* lua, const SafeLibraryOptions& options = {});

} // namespace War3Map::LuaSandbox
