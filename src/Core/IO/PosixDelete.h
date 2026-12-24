#pragma once

#include <windows.h>

namespace War3Map::IO {

// 按句柄删除，句柄要有 DELETE 权限。这个句柄一关，名字马上就没了；别人还开着也不用等，他手里的那份照样能读。
// 系统或文件系统不支持时返回 false，原因看 GetLastError。
[[nodiscard]] inline bool PosixDelete(HANDLE handle) noexcept {
    // FileDispositionInfoEx 的类值是 21；避免为旧目标宏扩大公共头和平台定义。
    struct { DWORD flags; } disposition{0x00000001u | 0x00000002u}; // DELETE | POSIX_SEMANTICS
    return SetFileInformationByHandle(handle, static_cast<FILE_INFO_BY_HANDLE_CLASS>(21), &disposition, sizeof(disposition)) != 0;
}

} // namespace War3Map::IO
