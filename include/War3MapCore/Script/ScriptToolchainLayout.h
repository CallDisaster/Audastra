#pragma once

#include "War3MapCore/Types.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace War3Map::Script {

// 生成器给每张地图的脚本都写进去的包含文件，来自 YDWE / KKWE 的 compiler/include；缺任何一个，脚本必定编译不了。
inline constexpr std::array<std::string_view, 3> kGeneratedScriptHeaders{"YDTrigger/YDTrigger.h", "YDTrigger/Globals.h", "YDTrigger/Function.h"};

// GameOnly：没有 YDWE，工具根就是游戏目录。没有包含目录和外部程序，基础脚本在保存时从游戏归档取。
enum class ScriptToolchainLayoutKind { Modern, LegacyShareMpq, LegacyXueyue = LegacyShareMpq, GameOnly };
enum class ScriptToolchainBindingKind { Missing, RegularFile, Directory, Other };
// 框架入口可用不等于全部旧扩展可执行；必须携带逐项捕获的输入进入实际阶段。
enum class ScriptToolchainExecutionPolicy { Unsupported, Modern, FrameworkInputsRequired };

struct ToolchainLayoutRequest {
    std::filesystem::path toolRoot;
    int warcraftVersion = 24; // 20 = return bug；24 = 1.24+，不是实际版本宏。
    std::optional<int> actualVersionMacro;
};

struct ScriptToolchainFileBinding {
    std::filesystem::path path;
    ScriptToolchainBindingKind kind = ScriptToolchainBindingKind::Missing;
    std::string sha256; // 普通文件才有摘要，缺失文件同样绑定以拒绝后来新增。
    std::uint64_t bytes = 0;
    std::uint64_t maxBytes = 0;
};

struct ScriptToolchainLayout {
    ScriptToolchainLayoutKind kind = ScriptToolchainLayoutKind::Modern;
    std::filesystem::path root;
    std::vector<std::filesystem::path> systemIncludes;
    std::vector<std::filesystem::path> forceIncludes;
    std::filesystem::path commonScript; // GameOnly 时两个都是空的
    std::filesystem::path blizzardScript;
    // 缺失、空或非普通文件的外部工具保持空路径；不影响现代内置阶段可用。
    std::filesystem::path waveExecutable;
    std::filesystem::path jassHelperExecutable;
    std::filesystem::path pjassExecutable;
    int versionMacro = 124;
    bool allowReturnBug = false;
    bool semanticsSupported = false; // 旧布局可识别，但未授权执行旧 rewrite/模板链。
    ScriptToolchainExecutionPolicy executionPolicy = ScriptToolchainExecutionPolicy::Unsupported;
    std::vector<ScriptToolchainFileBinding> bindingFiles;
};

// 数据根选到安装根下的 ui（现代布局）或 share/mpq（旧布局）时回到安装根；固定回溯一层/两层，不做任意父级搜索。
// 其他情况原样返回（规范化后）。
[[nodiscard]] std::filesystem::path ScriptToolchainInstallRoot(const std::filesystem::path& selected);
// 只读、有界解析关键路径与文件；旧布局只有FrameworkInputsRequired资格，不授予整链语义。
[[nodiscard]] Result<ScriptToolchainLayout> ResolveScriptToolchainLayout(const ToolchainLayoutRequest& request);
// 只验证解析时绑定的关键文件/路径，不代表整棵 include 树或外部执行仍持有租约。
[[nodiscard]] Status VerifyScriptToolchainLayout(const ScriptToolchainLayout& layout);
// 独立 UI 可以没有编译器布局；已识别但损坏/冲突的布局必须保留解析错误，旧语义仍拒绝。
[[nodiscard]] Status CheckScriptUiToolchainSemantics(const ToolchainLayoutRequest& request);

} // namespace War3Map::Script
