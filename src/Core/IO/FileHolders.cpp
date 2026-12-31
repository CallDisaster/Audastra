#include "War3MapCore/IO/FileHolders.h"

#include "War3MapCore/IO/PathText.h"

#ifdef _WIN32
#include <windows.h>
#include <restartmanager.h>
#endif

#include <algorithm>

namespace War3Map::IO {
namespace {
#ifdef _WIN32
// 程序自己写的名字加上文件名；名字没写、就是文件名（带不带扩展名、大小写都算）时只留文件名。
std::string ProgramName(const RM_PROCESS_INFO& process) {
    std::filesystem::path file;
    if (const HANDLE handle = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process.Process.dwProcessId)) {
        std::wstring image(32768, L'\0');
        DWORD length = static_cast<DWORD>(image.size());
        if (QueryFullProcessImageNameW(handle, 0, image.data(), &length)) {
            image.resize(length);
            file = std::filesystem::path(image).filename();
        }
        CloseHandle(handle);
    }
    const auto name = PathUtf8(std::filesystem::path(process.strAppName));
    const auto same = [&process](const std::filesystem::path& other) {
        return CompareStringOrdinal(process.strAppName, -1, other.c_str(), -1, TRUE) == CSTR_EQUAL;
    };
    if (file.empty()) return name;
    if (name.empty() || same(file) || same(file.stem())) return PathUtf8(file);
    return name + "（" + PathUtf8(file) + "）";
}
#endif
} // namespace

std::string FileHolders::Names() const {
    std::string names;
    for (const auto& program : programs) names += (names.empty() ? "" : "、") + program;
    return names.empty() ? "别的程序" : names;
}

FileHolders WhoHolds(const std::filesystem::path& path) {
    FileHolders found;
#ifdef _WIN32
    // 换掉一个文件，要的是删掉它的权限。
    const HANDLE probe = CreateFileW(path.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (probe != INVALID_HANDLE_VALUE) {
        CloseHandle(probe);
        return found;
    }
    if (GetLastError() != ERROR_SHARING_VIOLATION) return found;
    found.held = true;
    // 是谁：问系统的“重启管理器”，安装程序换文件之前也是这样问的。
    DWORD session = 0;
    wchar_t key[CCH_RM_SESSION_KEY + 1]{};
    if (RmStartSession(&session, 0, key) != ERROR_SUCCESS) return found;
    const wchar_t* files[]{path.c_str()};
    if (RmRegisterResources(session, 1, files, 0, nullptr, 0, nullptr) == ERROR_SUCCESS) {
        std::vector<RM_PROCESS_INFO> list(8);
        for (int attempt = 0; attempt < 3; ++attempt) {
            UINT needed = 0, count = static_cast<UINT>(list.size());
            DWORD reasons = 0;
            const DWORD result = RmGetList(session, &needed, &count, list.data(), &reasons);
            if (result == ERROR_MORE_DATA) {
                list.resize(std::min<std::size_t>(needed + 4u, 256));
                continue;
            }
            for (UINT index = 0; result == ERROR_SUCCESS && index < count; ++index)
                if (auto name = ProgramName(list[index]); !name.empty() && std::ranges::find(found.programs, name) == found.programs.end())
                    found.programs.push_back(std::move(name));
            break;
        }
    }
    RmEndSession(session);
#else
    (void)path;
#endif
    return found;
}

} // namespace War3Map::IO
