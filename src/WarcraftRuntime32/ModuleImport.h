#pragma once

#include <windows.h>

namespace Audastra::Runtime32 {

// 把一个模块导入表里的某个函数换成自己的：只有这个模块自己的调用会走到新函数，别的模块照旧。
// 按名字找传函数名，按序号找传 MAKEINTRESOURCEA(序号)；library 为空时在所有库里按名字找。
// 返回原来的函数；没有导入它、或写不进去时返回空，错误码在 GetLastError。
[[nodiscard]] void* ReplaceImport(HMODULE module, const char* library, const char* function, void* replacement);

template <class Function>
[[nodiscard]] bool ReplaceImport(HMODULE module, const char* library, const char* function, Function replacement, Function& original) {
    // 先记下原函数再换：换上以后别的线程马上可能调用。
    if (void* found = ReplaceImport(module, library, function, nullptr)) {
        original = reinterpret_cast<Function>(found);
        return ReplaceImport(module, library, function, reinterpret_cast<void*>(replacement)) != nullptr;
    }
    return false;
}

} // namespace Audastra::Runtime32
