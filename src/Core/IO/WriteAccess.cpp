#include "War3MapCore/IO/WriteAccess.h"

#include "War3MapCore/IO/PathText.h"

#ifdef _WIN32
#include <windows.h>
#endif

#include <cstddef>

namespace War3Map::IO {

bool RunsRestricted() noexcept {
#ifdef _WIN32
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return false;
    bool restricted = IsTokenRestricted(token) != FALSE;
    // 完整性级别低于普通程序的，除了专门开放的几个文件夹，哪里都写不了。
    alignas(TOKEN_MANDATORY_LABEL) std::byte label[sizeof(TOKEN_MANDATORY_LABEL) + SECURITY_MAX_SID_SIZE];
    DWORD bytes = 0;
    if (!restricted && GetTokenInformation(token, TokenIntegrityLevel, label, sizeof(label), &bytes)) {
        const auto sid = reinterpret_cast<const TOKEN_MANDATORY_LABEL*>(label)->Label.Sid;
        const auto count = *GetSidSubAuthorityCount(sid);
        restricted = count != 0 && *GetSidSubAuthority(sid, count - 1u) < SECURITY_MANDATORY_MEDIUM_RID;
    }
    CloseHandle(token);
    return restricted;
#else
    return false;
#endif
}

std::string CannotWriteText(std::string what, const std::filesystem::path& path, std::uint32_t systemError) {
    std::string reason = "Windows 错误 " + std::to_string(systemError);
    std::string advice;
#ifdef _WIN32
    switch (systemError) {
    case ERROR_ACCESS_DENIED:
        reason = "没有写入权限";
        advice = RunsRestricted() ? "编辑器是由别的程序（例如 AI 工具）在受限的环境里打开的，请关掉它，自己双击打开 Audastra 再试。"
            : "请换到能写入的文件夹（Program Files 里默认不能写），或以管理员身份运行 Audastra。";
        break;
    case ERROR_WRITE_PROTECT: reason = "磁盘有写保护"; break;
    case ERROR_DISK_FULL:
    case ERROR_HANDLE_DISK_FULL: reason = "磁盘满了"; advice = "请先腾出一些空间。"; break;
    case ERROR_SHARING_VIOLATION:
    case ERROR_LOCK_VIOLATION: reason = "正被别的程序占用"; break;
    case ERROR_FILE_EXISTS:
    case ERROR_ALREADY_EXISTS: reason = "已经有同名的文件或文件夹"; break;
    case ERROR_FILENAME_EXCED_RANGE: reason = "路径太长"; break;
    default: break;
    }
#endif
    return std::move(what) + "：" + reason + "。" + advice + "\n" + PathUtf8(path);
}

} // namespace War3Map::IO
