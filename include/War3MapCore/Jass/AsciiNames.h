#pragma once

#include "War3MapCore/Jass/NameLetters.h"
#include "War3MapCore/Jass/Preprocessor.h"
#include "War3MapCore/Types.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// 名字里的中文。作者可以用中文给变量、函数起名；游戏和外部编译器的名字只认 ASCII，
// 编译前由这里统一换掉，报错时再换回作者写的样子。
namespace War3Map::Jass {

// 非 ASCII 的字逐个换成 u 加四位十六进制码点（超过四位的用 v 加六位），其余不动：变量 → u53d8u91cf。
// 逐字换，所以 vJass 拼出来的名字（库名_成员名、LIBRARY_库名）换完仍然对得上；同一个名字每次换出来都一样。
[[nodiscard]] std::string AsciiName(std::string_view name);
// 只换名字里不能用的字符（如变量名里的全角括号），能用的留着给人看。生成脚本时用。
[[nodiscard]] std::string ScriptName(std::string_view name);

struct AsciiNames {
    struct Name {
        std::string before, after;
        std::uint32_t line = 0; // 第一次出现的行
        std::size_t uses = 0;
    };
    std::string text;
    std::vector<Name> names;                // 按第一次出现的顺序
    std::vector<std::uint32_t> characters;  // 换掉的字，从小到大
    SourceLexicalView view;                 // 给了来源视图时，换完以后的视图
};

// 注释、字符串和 rawcode 之外有没有非 ASCII 字符。
[[nodiscard]] bool HasWideCharacters(std::string_view script);

// 把整份脚本里的名字换成 ASCII。注释、rawcode 和普通字符串原样保留；按名字找变量或函数的调用
// （“实数变量的值”事件、ExecuteFunc 等），参数字符串跟着换。展开宏之前也能用：//! textmacro 的名字和参数名一起换。
[[nodiscard]] Result<AsciiNames> UseAsciiNames(std::string_view script, const SourceLexicalView* view = nullptr);

// 把报错里换过的名字换回作者写的。
[[nodiscard]] std::string RestoreNames(std::string_view message, const AsciiNames& names);

} // namespace War3Map::Jass
