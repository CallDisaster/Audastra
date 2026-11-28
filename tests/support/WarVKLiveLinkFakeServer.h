#pragma once

// WarVK 实机联动的离线测试：本进程扮演游戏一侧的假管道服务端，按 WarVK 计划文档附录的字段收发。
// Core 客户端测试与界面控制器测试共用；不启动游戏，不连接任何真实 WarVK。
#include "War3MapCore/Services/WarVKLiveLink.h"

#include <Windows.h>

#include <nlohmann/json.hpp>

#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

namespace War3Map::Testing {

inline void RequireLiveLink(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

inline std::string WarVKCommand(std::string_view name, std::string_view parameters = {}) {
    return "warvk:v1;" + std::string(name) + (parameters.empty() ? "" : ";" + std::string(parameters));
}

inline nlohmann::json WarVKWelcome(std::int64_t epoch, std::uint32_t pid = GetCurrentProcessId()) {
    return nlohmann::json{{"type", "welcome"}, {"version", 1}, {"gamePid", pid}, {"mapEpoch", epoch}, {"width", 1902},
        {"height", 963}, {"celestialMotionEnabled", true}, {"timeColorGradingEnabled", false}};
}

// 游戏一侧的假服务端：单实例、FIRST_PIPE_INSTANCE、拒绝远程客户端，核对客户端进程号（与 WarVK 的设置相同）。
class WarVKLiveLinkFakeServer {
public:
    explicit WarVKLiveLinkFakeServer(const std::wstring& name) {
        pipe_ = CreateNamedPipeW((L"\\\\.\\pipe\\" + name).c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 64 * 1024, 64 * 1024, 0, nullptr);
        RequireLiveLink(pipe_ != INVALID_HANDLE_VALUE, "create fake server pipe");
    }
    ~WarVKLiveLinkFakeServer() { Close(); }
    WarVKLiveLinkFakeServer(const WarVKLiveLinkFakeServer&) = delete;
    WarVKLiveLinkFakeServer& operator=(const WarVKLiveLinkFakeServer&) = delete;

    void Accept() {
        const BOOL connected = ConnectNamedPipe(pipe_, nullptr);
        RequireLiveLink(connected || GetLastError() == ERROR_PIPE_CONNECTED, "fake server accepts the editor");
        ULONG client = 0;
        RequireLiveLink(GetNamedPipeClientProcessId(pipe_, &client) && client == GetCurrentProcessId(), "client pid is the paired editor");
    }
    nlohmann::json Read() {
        std::uint8_t header[4];
        ReadExact(header, 4);
        const std::uint32_t length = header[0] | (header[1] << 8) | (header[2] << 16) | (static_cast<std::uint32_t>(header[3]) << 24);
        RequireLiveLink(length > 0 && length <= Services::kWarVKLiveLinkFrameMaxBytes, "frame length in range");
        std::string text(length, '\0');
        ReadExact(text.data(), length);
        return nlohmann::json::parse(text);
    }
    void Write(const nlohmann::json& message) {
        const auto frame = Services::EncodeWarVKLiveLinkFrame(message.dump());
        RequireLiveLink(frame.Succeeded(), "encode server frame");
        DWORD written = 0;
        RequireLiveLink(WriteFile(pipe_, frame.value->data(), static_cast<DWORD>(frame.value->size()), &written, nullptr)
            && written == frame.value->size(), "server write");
    }
    // 等一段时间仍没有新数据。
    bool Quiet(std::chrono::milliseconds wait) {
        std::this_thread::sleep_for(wait);
        DWORD available = 0;
        RequireLiveLink(PeekNamedPipe(pipe_, nullptr, 0, nullptr, &available, nullptr), "peek fake server pipe");
        return available == 0;
    }
    void Close() {
        if (pipe_ != INVALID_HANDLE_VALUE) {
            DisconnectNamedPipe(pipe_);
            CloseHandle(pipe_);
            pipe_ = INVALID_HANDLE_VALUE;
        }
    }

private:
    void ReadExact(void* data, std::size_t size) {
        auto* out = static_cast<char*>(data);
        while (size) {
            DWORD read = 0;
            RequireLiveLink(ReadFile(pipe_, out, static_cast<DWORD>(size), &read, nullptr) && read > 0, "server read");
            out += read;
            size -= read;
        }
    }
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
};

} // namespace War3Map::Testing
