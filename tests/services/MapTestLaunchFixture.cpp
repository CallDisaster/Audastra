#include <windows.h>
#include <dwmapi.h>
#include "../../src/WarcraftRuntime32/OwnLua/LuaMailboxRuntime.h"
#include "../../src/WarcraftRuntime32/Japi/RuntimeTestWriter.h"
#include "../../src/WarcraftRuntime32/GameTest/WindowInput.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {
using namespace Audastra::Runtime32;
unsigned mouseDowns = 0, mouseUps = 0, qDowns = 0;
LRESULT CALLBACK InputWindowProc(HWND window, UINT message, WPARAM key, LPARAM point) {
    if (message == WM_LBUTTONDOWN) ++mouseDowns;
    if (message == WM_LBUTTONUP) ++mouseUps;
    if (message == WM_KEYDOWN && key == 'Q') ++qDowns;
    if (message == WM_CLOSE) { DestroyWindow(window); return 0; }
    if (message == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcW(window, message, key, point);
}
int InputFixture(const std::filesystem::path& marker, DWORD timeout) {
    WNDCLASSW type{}; type.lpfnWndProc = DefWindowProcW; type.hInstance = GetModuleHandleW(nullptr); type.lpszClassName = L"AudastraOwnedInputFixture";
    if (!RegisterClassW(&type)) return 81;
    const auto window = CreateWindowW(type.lpszClassName, L"owned hidden input fixture", WS_OVERLAPPEDWINDOW, 0, 0, 640, 480, nullptr, nullptr, type.hInstance, nullptr);
    if (!window || !GameTest::InstallWindowInput(window)) return 82;
    SetWindowLongPtrW(window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(InputWindowProc));
    // 同进程的大型隐藏辅助窗口不能夺走游戏输入；主窗口DWM隐身但保持逻辑可见。
    BOOL cloak = TRUE;
    if (FAILED(DwmSetWindowAttribute(window, DWMWA_CLOAK, &cloak, sizeof(cloak)))) return 84;
    ShowWindow(window, SW_SHOWNOACTIVATE);
    WNDCLASSW utility{}; utility.lpfnWndProc = DefWindowProcW; utility.hInstance = type.hInstance;
    utility.lpszClassName = L"AudastraHiddenLargerUtilityFixture";
    if (!RegisterClassW(&utility)) return 85;
    const auto auxiliary = CreateWindowW(utility.lpszClassName, L"owned utility fixture", WS_OVERLAPPEDWINDOW,
        0, 0, 2048, 1536, nullptr, nullptr, type.hInstance, nullptr);
    if (!auxiliary || !GameTest::InstallWindowInput(auxiliary) || IsWindowVisible(auxiliary)) return 86;
    const auto start = GetTickCount64(); bool held = false, cursor = false, modifierAlias = false;
    while (GetTickCount64() - start < timeout) {
        MSG message{};
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            if (message.message == WM_QUIT) {
                std::ofstream output(marker); output << mouseDowns << ',' << mouseUps << ',' << qDowns << ',' << held << ',' << cursor << ',' << modifierAlias;
                return 0;
            }
            TranslateMessage(&message); DispatchMessageW(&message);
        }
        POINT position{}; cursor |= GameTest::WindowInputCursor(window, position);
        held |= (GameTest::WindowInputKey(VK_LBUTTON, true) & 0x8000) != 0;
        if (GameTest::WindowInputKey(VK_CONTROL, false) & 0x8000) modifierAlias |= (GameTest::WindowInputKey(VK_LCONTROL, false) & 0x8000) != 0;
        BYTE keyboard[256]{}; (void)GameTest::WindowInputKeyboard(keyboard);
        Sleep(1);
    }
    DestroyWindow(window); return 83;
}
std::wstring Value(int argc, wchar_t** argv, std::wstring_view flag) {
    for (int index = 2; index + 1 < argc; ++index) if (argv[index] == flag) return argv[index + 1];
    return {};
}
std::string HexText(std::wstring_view text) {
    std::string result;
    for (const auto c : text) {
        if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f'))) return {};
        result += static_cast<char>(c);
    }
    return result;
}
int OwnedFixture(int argc, wchar_t** argv) {
    const auto raw = Value(argc, argv, L"--lua-mailbox-handle");
    if (raw.empty()) return 60;
    const auto handle = reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(std::stoull(raw)));
    const auto nonce = Value(argc, argv, L"--lua-session-nonce"), sha = Value(argc, argv, L"--lua-map-sha256");
    const auto marker = std::filesystem::path(Value(argc, argv, L"--marker"));
    if (nonce.size() != 32 || sha.size() != 64 || marker.empty()) return 61;
    if (Value(argc, argv, L"--startup-failure") == L"yes") {
        std::ofstream output(std::filesystem::path(Value(argc, argv, L"--receipt")), std::ios::binary);
        output << R"({"schema":"audastra-warcraft-launch-v1","errorStage":"bootstrap","errorWin32":13,"ownedLua":{"failureText":"original pre-handshake failure"}})";
        output.close(); return 13;
    }
    if (std::wstring_view(argv[1]) == L"--owned-child") {
        auto* mailbox = static_cast<LuaTestMailbox*>(MapViewOfFile(handle, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0, sizeof(LuaTestMailbox)));
        if (!mailbox) return 62;
        OwnLua::LuaMailboxRuntime runtime(*mailbox);
        if (!runtime.Attach(HexText(nonce), HexText(sha))) return 63;
        if (!runtime.Report(LuaReloadResult::RuntimeError, "original launch fixture asynchronous diagnostic")) return 64;
        if (Value(argc, argv, L"--spoof-pid") == L"yes") mailbox->gameProcessId ^= 0x40000000u;
        const auto start = GetTickCount64();
        while (GetTickCount64() - start < 1400) {
            if (auto change = runtime.Take())
                if (!runtime.Complete(change->sequence, LuaReloadResult::Success, "original fixture ACK")) return 65;
            Sleep(10);
        }
        runtime.Stop(); UnmapViewOfFile(mailbox);
        std::ofstream output(marker, std::ios::binary); output << "owned child completed naturally";
        return output ? 0 : 66;
    }
    const auto forbidden = Value(argc, argv, L"--forbidden-handle");
    if (!forbidden.empty()) {
        auto* view = MapViewOfFile(reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(std::stoull(forbidden))), FILE_MAP_READ, 0, 0, 16);
        if (view) {
            const bool leaked = std::memcmp(view, "not-for-child", 13) == 0;
            UnmapViewOfFile(view);
            if (leaked) return 67;
        }
    }
    const auto game = Value(argc, argv, L"--game");
    std::wstring command = L"\"" + game + L"\" --owned-child";
    for (int index = 2; index < argc; ++index) {
        const std::wstring argument = argv[index];
        if (argument.find(L'"') != std::wstring::npos) return 68;
        command += L" \"" + argument + L"\"";
    }
    SIZE_T bytes = 0; InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    std::vector<std::byte> storage(bytes);
    auto* attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
    if (!InitializeProcThreadAttributeList(attributes, 1, 0, &bytes)) return 69;
    if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
        const_cast<HANDLE*>(&handle), sizeof(handle), nullptr, nullptr)) { DeleteProcThreadAttributeList(attributes); return 70; }
    STARTUPINFOEXW startup{}; startup.StartupInfo.cb = sizeof(startup); startup.lpAttributeList = attributes;
    PROCESS_INFORMATION process{};
    const bool created = CreateProcessW(game.c_str(), command.data(), nullptr, nullptr, TRUE,
        EXTENDED_STARTUPINFO_PRESENT | DETACHED_PROCESS, nullptr, nullptr, &startup.StartupInfo, &process) != FALSE;
    DeleteProcThreadAttributeList(attributes);
    if (!created) return 71;
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
    Sleep(250);
    return 0;
}
}

int wmain(int argc, wchar_t** argv) {
    // 多开时启动器拿到的 Lua 参数：要有编号，不能有邮箱。
    if (argc >= 2 && std::wstring_view(argv[1]) == L"--match-lua") {
        std::ofstream file(std::filesystem::path(Value(argc, argv, L"--marker")), std::ios::binary);
        file << HexText(Value(argc, argv, L"--lua-session-nonce")) << (Value(argc, argv, L"--lua-mailbox-handle").empty() ? "" : " mailbox");
        return file ? 0 : 75;
    }
    if (argc >= 2 && (std::wstring_view(argv[1]) == L"--owned-parent" || std::wstring_view(argv[1]) == L"--owned-child"))
        return OwnedFixture(argc, argv);
    // 像启动器那样开一个游戏进程，写好回执，照着游戏的代码退出：--bridge 游戏 退出码 阶段 回执 [游戏弹出的提示]
    if ((argc == 6 || argc == 7) && std::wstring_view(argv[1]) == L"--bridge") {
        std::wstring command = L"\"" + std::wstring(argv[2]) + L"\" --exit-code " + argv[3] + L" 400";
        STARTUPINFOW startup{}; startup.cb = sizeof(startup);
        PROCESS_INFORMATION process{};
        if (!CreateProcessW(argv[2], command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) return 9;
        DWORD code = 0;
        const bool known = WaitForSingleObject(process.hProcess, 10000) == WAIT_OBJECT_0 && GetExitCodeProcess(process.hProcess, &code);
        CloseHandle(process.hThread); CloseHandle(process.hProcess);
        std::ofstream receipt(std::filesystem::path(argv[5]), std::ios::binary);
        receipt << R"({"schema":"audastra-warcraft-launch-v1","errorStage":")" << std::filesystem::path(argv[4]).string() << R"(","errorWin32":0)";
        if (argc == 7) receipt << R"(,"messageBoxes":1,"messageBoxText":")" << std::filesystem::path(argv[6]).string() << '"';
        receipt << '}';
        return known && receipt ? static_cast<int>(code) : 10;
    }
    if (argc != 4) return 2;
    const std::wstring mode = argv[1];
    const std::filesystem::path marker = argv[2];
    const auto milliseconds = std::stoul(argv[3]);
    if (milliseconds > 60000) return 3;
    if (mode == L"--input-window") return InputFixture(marker, static_cast<DWORD>(milliseconds));
    if (mode == L"--exit-code") { Sleep(static_cast<DWORD>(milliseconds)); return std::stoi(argv[2]); }
    if (mode == L"--evidence") {
        Audastra::Runtime32::Japi::RuntimeTestWriter writer;
        writer.Loaded(); writer.Installed(0, std::string(64, 'b')); writer.Hello(7);
        if (!writer.Report(7, 3, 0, std::string(64, 'b'))) return 71;
        Sleep(static_cast<DWORD>(milliseconds));
        std::ofstream file(marker, std::ios::binary); file << "original fixture reported its own test evidence";
        return file ? 0 : 72;
    }
    // 宿主额外交给游戏进程树的环境变量（WarVK 联动配对）原样写进标记文件。
    if (mode == L"--environment") {
        wchar_t value[512]{};
        const auto length = GetEnvironmentVariableW(L"WARVK_LIVELINK_PIPE", value, 512);
        if (!length || length >= 512) return 73;
        std::ofstream file(marker, std::ios::binary);
        for (DWORD i = 0; i < length; ++i) file.put(value[i] < 128 ? static_cast<char>(value[i]) : '?');
        return file ? 0 : 74;
    }
    if (mode == L"--child") {
        Sleep(static_cast<DWORD>(milliseconds));
        std::ofstream file(marker, std::ios::binary); file << "child completed naturally";
        return file ? 0 : 4;
    }
    if (mode != L"--parent") return 5;
    wchar_t executable[32768]{};
    const auto count = GetModuleFileNameW(nullptr, executable, 32768);
    if (!count || count >= 32768) return 6;
    // 输入夹具标记路径由测试自己拥有，禁止控制字符/引号，参数用标准Windows引号。
    if (marker.wstring().find(L'"') != std::wstring::npos) return 7;
    std::wstring command = L"\"" + std::wstring(executable, count) + L"\" --child \"" + marker.wstring()
        + L"\" " + std::to_wstring(milliseconds);
    STARTUPINFOW startup{}; startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) return 8;
    CloseHandle(process.hThread); CloseHandle(process.hProcess);
    // 给completion-port接收线程取得子原句柄留出明确窗口；parent在child之前自然结束。
    Sleep(250);
    return 0;
}
