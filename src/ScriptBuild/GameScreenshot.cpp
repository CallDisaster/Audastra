#include "GameScreenshot.h"
#include "War3MapCore/IO/FileBytes.h"
#include "War3MapCore/Runtime/GameLayout.h"

#include <array>
#include <algorithm>
#include <cstring>
#include <iterator>
#include <set>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <psapi.h>
#include <tlhelp32.h>
#endif

namespace War3Map::Script::detail {
namespace {

template<class T = std::filesystem::path> Result<T> Fail(const char* code, std::string message) {
    return Result<T>::Failure("Map.Test", code, std::move(message));
}

#ifdef _WIN32
std::set<std::wstring> Screenshots(const std::filesystem::path& directory) {
    std::set<std::wstring> names;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(directory, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        auto name = it->path().filename().wstring();
        for (auto& c : name) if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
        if (name.size() > 4 && name.ends_with(L".tga")) names.insert(it->path().filename().wstring());
    }
    return names;
}

bool Read(HANDLE process, std::uintptr_t address, void* buffer, std::size_t bytes) {
    SIZE_T read = 0;
    return ReadProcessMemory(process, reinterpret_cast<LPCVOID>(address), buffer, bytes, &read) && read == bytes;
}
bool Write(HANDLE process, std::uintptr_t address, std::uint32_t value) {
    SIZE_T written = 0;
    return WriteProcessMemory(process, reinterpret_cast<LPVOID>(address), &value, sizeof(value), &written) && written == sizeof(value);
}
struct ScreenshotImage {
    std::shared_ptr<void> file; // 只读租约：看的和截图时用的是同一份文件
    Runtime::LaidOutImage image;
    Runtime::ScreenshotRequest request;
};
Result<ScreenshotImage> OpenScreenshotImage(const std::filesystem::path& expected) {
    const auto handle = CreateFileW(expected.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
    ScreenshotImage found{std::shared_ptr<void>(handle, [](void* h) { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }), {}, {}};
    BY_HANDLE_FILE_INFORMATION info{};
    const auto refuse = [] { return Fail<ScreenshotImage>("MAP_TEST_SCREENSHOT_UNSUPPORTED", "截图要用 1.22 到 1.27 的魔兽；在设置里选的 Game.dll 里找不到它自己的截图功能。"); };
    if (handle == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(handle, &info)
        || info.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_DIRECTORY)) return refuse();
    const auto bytes = IO::ReadFileBytes(expected, 256ull * 1024 * 1024);
    auto image = bytes.Succeeded() ? Runtime::LayOutImage(*bytes.value) : std::nullopt;
    const auto request = image ? Runtime::FindScreenshotRequest(image->bytes, image->base) : std::nullopt;
    if (!request) return refuse();
    found.image = std::move(*image);
    found.request = *request;
    return Result<ScreenshotImage>::Success(std::move(found));
}
// 写标志的那段代码装在 base 时应有的样子：两处标志的地址跟着装载地址变。
std::vector<unsigned char> ExpectedHandler(const ScreenshotImage& game, std::uint32_t base) {
    const auto first = game.image.bytes.begin() + game.request.handler;
    std::vector<unsigned char> code;
    std::transform(first, first + game.request.handlerBytes, std::back_inserter(code), [](std::byte value) { return std::to_integer<unsigned char>(value); });
    const auto written = game.image.base + game.request.flag, moved = base + game.request.flag;
    for (std::size_t at = 0; at + sizeof(written) <= code.size(); ++at)
        if (std::memcmp(code.data() + at, &written, sizeof(written)) == 0) std::memcpy(code.data() + at, &moved, sizeof(moved));
    return code;
}
#endif

} // namespace

Result<VerifiedScreenshot> QualifyGameScreenshot(void* processHandle, std::uintptr_t base, const std::filesystem::path& expected) {
#ifdef _WIN32
    const auto process = static_cast<HANDLE>(processHandle);
    // 只向那个数据槽置位，不执行入口代码。入口可能已由其他合法组件改写，
    // 因此位置按持有只读租约的磁盘文件找，再核对映射PE头和目标数据页。
    const auto opened = OpenScreenshotImage(expected);
    if (!opened.Succeeded()) return {std::nullopt, opened.diagnostics};
    const auto& game = *opened.value;
    const auto handle = static_cast<HANDLE>(game.file.get());
    std::array<unsigned char, 1024> header{};
    std::array<unsigned char, 1024> diskHeader{}; LARGE_INTEGER zero{}; DWORD headerBytes = 0;
    if (!SetFilePointerEx(handle, zero, nullptr, FILE_BEGIN)
        || !ReadFile(handle, diskHeader.data(), static_cast<DWORD>(diskHeader.size()), &headerBytes, nullptr)
        || headerBytes != diskHeader.size() || !Read(process, base, header.data(), header.size()))
        return Fail<VerifiedScreenshot>("MAP_TEST_SCREENSHOT_UNSUPPORTED", "Game.dll映射头与已核验磁盘映像不符，拒绝截图。");
    // DOS存根不属于PE结构身份；只忽略[0x40,e_lfanew)，DOS头和全部PE结构仍严格核对。
    IMAGE_DOS_HEADER dos{}; std::memcpy(&dos, diskHeader.data(), sizeof(dos));
    if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 64 || static_cast<std::size_t>(dos.e_lfanew) > diskHeader.size() - sizeof(IMAGE_NT_HEADERS32)
        || base > 0xffffffffull)
        return Fail<VerifiedScreenshot>("MAP_TEST_SCREENSHOT_UNSUPPORTED", "截图映像的PE32基址不可确认。");
    IMAGE_NT_HEADERS32 nt{}; std::memcpy(&nt, diskHeader.data() + dos.e_lfanew, sizeof(nt));
    if (nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_I386
        || nt.FileHeader.SizeOfOptionalHeader != sizeof(IMAGE_OPTIONAL_HEADER32)
        || nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC || !nt.FileHeader.NumberOfSections || nt.FileHeader.NumberOfSections > 96
        || static_cast<std::size_t>(dos.e_lfanew) + sizeof(nt) + nt.FileHeader.NumberOfSections * sizeof(IMAGE_SECTION_HEADER) > diskHeader.size())
        return Fail<VerifiedScreenshot>("MAP_TEST_SCREENSHOT_UNSUPPORTED", "无法完整核对PE签名、可选头和节表，拒绝截图。");
    const bool stubChanged = !std::equal(header.begin() + 64, header.begin() + dos.e_lfanew, diskHeader.begin() + 64);
    std::copy(diskHeader.begin() + 64, diskHeader.begin() + dos.e_lfanew, header.begin() + 64);
    const bool originalHeader = header == diskHeader;
    const auto imageBaseOffset = static_cast<std::size_t>(dos.e_lfanew) + offsetof(IMAGE_NT_HEADERS32, OptionalHeader)
        + offsetof(IMAGE_OPTIONAL_HEADER32, ImageBase);
    const auto actualBase = static_cast<std::uint32_t>(base);
    std::memcpy(diskHeader.data() + imageBaseOffset, &actualBase, sizeof(actualBase));
    if (!originalHeader && header != diskHeader)
        return Fail<VerifiedScreenshot>("MAP_TEST_SCREENSHOT_UNSUPPORTED", "Game.dll的DOS头或PE结构除合法基址外与已核验映像不符，拒绝截图。");
    if (base > 0xffffffffull - game.request.flag)
        return Fail<VerifiedScreenshot>("MAP_TEST_SCREENSHOT_UNSUPPORTED", "截图数据槽超出PE32地址范围。");
    const auto flag = base + game.request.flag;
    std::vector<unsigned char> code(game.request.handlerBytes);
    MEMORY_BASIC_INFORMATION page{};
    if (flag > 0xffffffffull || !VirtualQueryEx(process, reinterpret_cast<void*>(flag), &page, sizeof(page))
        || page.AllocationBase != reinterpret_cast<void*>(base) || page.Type != MEM_IMAGE || page.State != MEM_COMMIT
        || (page.Protect & (PAGE_GUARD | PAGE_NOACCESS))
        || !((page.Protect & 0xff) == PAGE_READWRITE || (page.Protect & 0xff) == PAGE_WRITECOPY)
        || flag + sizeof(std::uint32_t) > reinterpret_cast<std::uintptr_t>(page.BaseAddress) + page.RegionSize
        || !Read(process, base + game.request.handler, code.data(), code.size()))
        return Fail<VerifiedScreenshot>("MAP_TEST_SCREENSHOT_UNSUPPORTED", "已核验映像的截图数据页或入口不可确认，拒绝截图。");
    return Result<VerifiedScreenshot>::Success({flag, code != ExpectedHandler(game, actualBase), game.file, stubChanged});
#else
    (void)processHandle; (void)base; (void)expected;
    return Fail<VerifiedScreenshot>("MAP_TEST_SCREENSHOT_UNSUPPORTED", "当前平台不支持游戏截图。");
#endif
}

Result<std::filesystem::path> CollectNativeGameScreenshot(const std::filesystem::path& directory,
    std::uint32_t timeoutMs, const std::function<Result<ScreenshotSent>()>& request) {
#ifdef _WIN32
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    const auto attrs = GetFileAttributesW(directory.c_str());
    if (ec || attrs == INVALID_FILE_ATTRIBUTES || attrs & FILE_ATTRIBUTE_REPARSE_POINT)
        return Fail("MAP_TEST_SCREENSHOT_DIRECTORY", "截图目录不可确认或是重解析点。");
    const auto before = Screenshots(directory);
    const auto sent = request();
    if (!sent.Succeeded() || !sent.value) return {std::nullopt, sent.diagnostics};
    const ULONGLONG settle = sent.value->shared ? 500 : 0;
    const auto started = GetTickCount64();
    ULONGLONG seen = 0;
    for (;;) {
        std::optional<std::filesystem::path> completed;
        for (const auto& name : Screenshots(directory)) {
            if (before.contains(name)) continue;
            const auto path = directory / name;
            const auto file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (file == INVALID_HANDLE_VALUE) continue;
            BY_HANDLE_FILE_INFORMATION info{}; std::array<unsigned char,18> header{}; DWORD count = 0;
            bool valid = GetFileInformationByHandle(file, &info) && !(info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT))
                && ReadFile(file, header.data(), static_cast<DWORD>(header.size()), &count, nullptr) && count == header.size()
                && header[1] == 0 && header[2] == 2 && (header[16] == 24 || header[16] == 32);
            const auto width = header[12] + 256 * header[13], height = header[14] + 256 * header[15];
            const auto bytes = (static_cast<std::uint64_t>(info.nFileSizeHigh) << 32) + info.nFileSizeLow;
            valid = valid && width && height && width <= 16384 && height <= 16384 && bytes <= 256u * 1024u * 1024u
                && bytes >= 18u + header[0] + static_cast<std::uint64_t>(width) * height * (header[16] / 8);
            CloseHandle(file);
            if (!valid) continue;
            if (sent.value->shared && (width != sent.value->width || height != sent.value->height)) continue; // 别的魔兽存的
            if (completed) return Fail("MAP_TEST_SCREENSHOT_AMBIGUOUS", "本次请求产生多张新截图，未选择其中一张冒充确定帧。");
            completed = path;
        }
        const auto now = GetTickCount64();
        // 时限只管还没等到的；已经看见的就等满 settle，不然最后半秒里写出来的图会被说成没有。
        if (completed) {
            if (!seen) seen = now;
            if (now - seen >= settle) return Result<std::filesystem::path>::Success(*completed);
        } else if (now - started >= timeoutMs + settle) {
            return Fail("MAP_TEST_SCREENSHOT_TIMEOUT", "游戏已收到本次原生截图键，但没有写出可确认的新TGA。");
        }
        Sleep(25);
    }
#else
    (void)directory;(void)timeoutMs;(void)request;
    return Fail("MAP_TEST_SCREENSHOT_UNSUPPORTED", "当前平台不支持游戏截图。");
#endif
}

Result<std::filesystem::path> RequestGameKeyScreenshot(const std::filesystem::path& gameRoot,
    std::uint32_t timeoutMs, const std::function<Result<MapTestInputReceipt>()>& request) {
#ifdef _WIN32
    const auto image = OpenScreenshotImage(gameRoot / L"Game.dll");
    if (!image.Succeeded()) return {std::nullopt, image.diagnostics};
    bool shared = false;
    auto result = CollectNativeGameScreenshot(gameRoot / L"Screenshots", timeoutMs, [&]() -> Result<ScreenshotSent> {
    const auto sent = request();
    if (!sent.Succeeded() || !sent.value) return sent.diagnostics.empty()
        ? Fail<ScreenshotSent>("MAP_TEST_SCREENSHOT_INPUT", "截图键没有可确认的发送结果。") : Result<ScreenshotSent>{std::nullopt, sent.diagnostics};
    const auto snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE) return Fail<ScreenshotSent>("MAP_TEST_SCREENSHOT_PROCESS_QUERY", "无法确认截图目录是否只有一个游戏写入者。");
    struct Snapshot { HANDLE value; ~Snapshot() { CloseHandle(value); } } processSnapshot{snapshot};
    PROCESSENTRY32W entry{}; entry.dwSize = sizeof(entry); std::vector<ScreenshotWriter> writers;
    bool complete = Process32FirstW(snapshot, &entry) != FALSE;
    if (complete) do {
        if (CompareStringOrdinal(entry.szExeFile, -1, L"war3.exe", -1, TRUE) != CSTR_EQUAL) continue;
        // 本进程已由发送者持有的原句柄验证；不能再依赖后来被拒绝的新OpenProcess。
        if (entry.th32ProcessID == sent.value->processId) { writers.push_back({entry.th32ProcessID,false,false}); continue; }
        const auto process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, entry.th32ProcessID);
        std::array<wchar_t,32768> path{}; DWORD length = static_cast<DWORD>(path.size());
        const bool read = process && QueryFullProcessImageNameW(process, 0, path.data(), &length);
        if (process) CloseHandle(process);
        writers.push_back({entry.th32ProcessID, read, read && CompareStringOrdinal(path.data(), static_cast<int>(length),
            (gameRoot / L"war3.exe").c_str(), -1, TRUE) == CSTR_EQUAL});
    } while (Process32NextW(snapshot, &entry));
    if (complete && GetLastError() != ERROR_NO_MORE_FILES) complete = false;
    const auto others = OtherScreenshotWriters(sent.value->processId, complete, writers);
    if (!others.Succeeded()) return {std::nullopt, others.diagnostics};
    shared = *others.value;
    return Result<ScreenshotSent>::Success({sent.value->width, sent.value->height, shared});
    });
    if (result.Succeeded()) result.diagnostics.push_back({DiagnosticSeverity::Info, "Map.Test", "MAP_TEST_SCREENSHOT_NATIVE_KEY",
        std::string("经本次进程/创建时间/Job/窗口输入租约发送原生截图键，采集游戏新写TGA；未请求进程内存权限。")
            + (shared ? "同一个游戏目录里还有别的魔兽在跑，这一张按画面大小认出来。" : ""), {}});
    return result;
#else
    (void)gameRoot;(void)timeoutMs;(void)request;
    return Fail("MAP_TEST_SCREENSHOT_UNSUPPORTED", "当前平台不支持游戏截图。");
#endif
}

Result<bool> OtherScreenshotWriters(std::uint32_t originalProcessId, bool complete, std::span<const ScreenshotWriter> writers) {
    unsigned original = 0;
    bool others = !complete;
    for (const auto& writer : writers) {
        if (writer.processId == originalProcessId) ++original;
        else if (!writer.querySucceeded || writer.sameImage) others = true;
    }
    if (!originalProcessId || original != 1) return Fail<bool>("MAP_TEST_SCREENSHOT_NO_GAME", "发完截图键以后，本次测试的游戏进程已经不在了。");
    return Result<bool>::Success(others);
}

Result<std::filesystem::path> RequestGameScreenshot(void* processHandle, const std::filesystem::path& gameRoot, std::uint32_t timeoutMs) {
#ifdef _WIN32
    const auto process = static_cast<HANDLE>(processHandle);
    std::array<HMODULE, 1024> modules{};
    DWORD needed = 0;
    if (!K32EnumProcessModulesEx(process, modules.data(), static_cast<DWORD>(sizeof(modules)), &needed, LIST_MODULES_32BIT))
        return Fail("MAP_TEST_SCREENSHOT_MODULES", "无法列出游戏进程的模块（Win32=" + std::to_string(GetLastError()) + "）。");
    const auto expected = (gameRoot / L"Game.dll").lexically_normal();
    std::uintptr_t base = 0;
    for (DWORD index = 0; index < needed / sizeof(HMODULE) && index < modules.size(); ++index) {
        std::array<wchar_t, 32768> path{};
        const auto length = K32GetModuleFileNameExW(process, modules[index], path.data(), static_cast<DWORD>(path.size()));
        if (length && CompareStringOrdinal(path.data(), static_cast<int>(length), expected.c_str(), -1, TRUE) == CSTR_EQUAL) {
            base = reinterpret_cast<std::uintptr_t>(modules[index]); break;
        }
    }
    if (!base) return Fail("MAP_TEST_SCREENSHOT_GAME_MODULE", "游戏还没有载入所选目录的 Game.dll，暂时不能截图。");
    const auto qualified = QualifyGameScreenshot(process, base, expected);
    if (!qualified.Succeeded()) return {std::nullopt, qualified.diagnostics};
    const auto flag = qualified.value->flag;
    const bool eventChanged = qualified.value->eventChanged;
    std::uint32_t pending = 0;
    if (!Read(process, flag, &pending, sizeof(pending)))
        return Fail("MAP_TEST_SCREENSHOT_MEMORY", "无法读取游戏的截图状态。");
    if (pending) return Fail("MAP_TEST_SCREENSHOT_BUSY", "游戏上一张截图还没存完，稍后再试。");
    const auto directory = gameRoot / L"Screenshots";
    std::error_code ec;
    std::filesystem::create_directories(directory, ec);
    const auto before = Screenshots(directory);
    if (!Write(process, flag, 1)) return Fail("MAP_TEST_SCREENSHOT_MEMORY", "无法向游戏发出截图请求（Win32=" + std::to_string(GetLastError()) + "）。");
    const auto started = GetTickCount64();
    ULONGLONG cleared = 0;
    while (GetTickCount64() - started < timeoutMs) {
        Sleep(50);
        if (WaitForSingleObject(process, 0) == WAIT_OBJECT_0) return Fail("MAP_TEST_SCREENSHOT_ENDED", "游戏在截图前退出了。");
        if (!Read(process, flag, &pending, sizeof(pending)) || pending) continue;
        // 标志清零表示游戏的保存函数已经返回；新文件不再被写入（可只读独占打开）才算写完。
        if (!cleared) cleared = GetTickCount64();
        for (const auto& name : Screenshots(directory)) {
            if (before.contains(name)) continue;
            const auto path = directory / name;
            const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, nullptr);
            if (file == INVALID_HANDLE_VALUE) continue;
            CloseHandle(file);
            auto result = Result<std::filesystem::path>::Success(path);
            result.diagnostics.push_back({DiagnosticSeverity::Info, "Map.Test", "MAP_TEST_SCREENSHOT_IDENTITY",
                std::string("磁盘文件、映射头与数据页已核验；入口字节") + (eventChanged ? "已改变" : "与原版一致")
                    + (qualified.value->dosStubChanged ? "；DOS存根变化已按边界忽略" : "；DOS存根原样")
                    + "；只请求游戏自带截图标志，不执行或改写入口。", std::nullopt});
            return result;
        }
        if (GetTickCount64() - cleared >= 1000)
            return Fail("MAP_TEST_SCREENSHOT_NOT_SAVED", "游戏处理了截图请求，但没有在 Screenshots 目录写出新图片（磁盘空间或目录权限）。");
    }
    // 没有画出新帧：撤回标志，免得以后突然多出一张截图。
    if (Read(process, flag, &pending, sizeof(pending)) && pending) (void)Write(process, flag, 0);
    return Fail("MAP_TEST_SCREENSHOT_TIMEOUT", "磁盘文件、映射头与数据页已核验；入口字节" + std::string(eventChanged ? "已改变" : "与原版一致")
        + "。游戏在 " + std::to_string(timeoutMs / 1000) + " 秒内没有画出新的一帧（可能最小化、暂停或卡在载入）。");
#else
    (void)processHandle; (void)gameRoot; (void)timeoutMs;
    return Fail("MAP_TEST_SCREENSHOT_UNSUPPORTED", "当前平台不支持游戏截图。");
#endif
}

} // namespace War3Map::Script::detail
