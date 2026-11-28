// WarVK 实机联动（W1）编辑器一端的离线测试：本进程扮演游戏一侧的假管道服务端，按 WarVK 计划文档附录的字段收发。
// 不启动游戏，不连接任何真实 WarVK。
#include "War3MapCore/Services/WarVKLiveLink.h"

#include <Windows.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <thread>

namespace {

using namespace War3Map;
using namespace War3Map::Services;
using Json = nlohmann::json;
using namespace std::chrono_literals;

void Require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

std::string Command(std::string_view name, std::string_view parameters = {}) {
    return "warvk:v1;" + std::string(name) + (parameters.empty() ? "" : ";" + std::string(parameters));
}

// 游戏一侧的假服务端：单实例、FIRST_PIPE_INSTANCE、拒绝远程客户端，核对客户端进程号（与 WarVK 的设置相同）。
class FakeServer {
public:
    explicit FakeServer(const std::wstring& name) {
        pipe_ = CreateNamedPipeW((L"\\\\.\\pipe\\" + name).c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS, 1, 64 * 1024, 64 * 1024, 0, nullptr);
        Require(pipe_ != INVALID_HANDLE_VALUE, "create fake server pipe");
    }
    ~FakeServer() { Close(); }
    void Accept() {
        const BOOL connected = ConnectNamedPipe(pipe_, nullptr);
        Require(connected || GetLastError() == ERROR_PIPE_CONNECTED, "fake server accepts the editor");
        ULONG client = 0;
        Require(GetNamedPipeClientProcessId(pipe_, &client) && client == GetCurrentProcessId(), "client pid is the paired editor");
    }
    Json Read() {
        std::uint8_t header[4];
        ReadExact(header, 4);
        const std::uint32_t length = header[0] | (header[1] << 8) | (header[2] << 16) | (static_cast<std::uint32_t>(header[3]) << 24);
        Require(length > 0 && length <= kWarVKLiveLinkFrameMaxBytes, "frame length in range");
        std::string text(length, '\0');
        ReadExact(text.data(), length);
        return Json::parse(text);
    }
    void Write(const Json& message) {
        const auto frame = EncodeWarVKLiveLinkFrame(message.dump());
        Require(frame.Succeeded(), "encode server frame");
        DWORD written = 0;
        Require(WriteFile(pipe_, frame.value->data(), static_cast<DWORD>(frame.value->size()), &written, nullptr)
            && written == frame.value->size(), "server write");
    }
    // 等一段时间仍没有新数据。
    bool Quiet(std::chrono::milliseconds wait) {
        std::this_thread::sleep_for(wait);
        DWORD available = 0;
        Require(PeekNamedPipe(pipe_, nullptr, 0, nullptr, &available, nullptr), "peek fake server pipe");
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
            Require(ReadFile(pipe_, out, static_cast<DWORD>(size), &read, nullptr) && read > 0, "server read");
            out += read;
            size -= read;
        }
    }
    HANDLE pipe_ = INVALID_HANDLE_VALUE;
};

WarVKLiveLinkEvent WaitEvent(WarVKLiveLinkClient& client, std::vector<WarVKLiveLinkEvent>& seen, WarVKLiveLinkEventKind kind,
    std::chrono::milliseconds timeout = 5s) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;) {
        for (auto it = seen.begin(); it != seen.end(); ++it)
            if (it->kind == kind) { auto event = std::move(*it); seen.erase(it); return event; }
        auto more = client.TakeEvents();
        seen.insert(seen.end(), std::make_move_iterator(more.begin()), std::make_move_iterator(more.end()));
        if (!more.empty()) continue;
        Require(std::chrono::steady_clock::now() < deadline, "timed out waiting for a live link event");
        std::this_thread::sleep_for(5ms);
    }
}

Json Welcome(std::int64_t epoch, std::uint32_t pid = GetCurrentProcessId()) {
    return Json{{"type", "welcome"}, {"version", 1}, {"gamePid", pid}, {"mapEpoch", epoch}, {"width", 1902}, {"height", 963},
        {"celestialMotionEnabled", true}, {"timeColorGradingEnabled", false}};
}

void TestPairingAndFrames() {
    const auto pairing = CreateWarVKLiveLinkPairing();
    Require(pairing.Succeeded(), "create pairing");
    const auto prefix = L"WarVKLiveLink_" + std::to_wstring(GetCurrentProcessId()) + L"_";
    Require(pairing.value->pipeName.starts_with(prefix) && pairing.value->pipeName.size() == prefix.size() + 32, "pipe name shape");
    Require(pairing.value->peerProcessId == GetCurrentProcessId(), "peer is this editor");
    Require(pairing.value->environment.size() == 3 && pairing.value->environment[0] == std::pair<std::wstring, std::wstring>{L"WARVK_LIVELINK", L"1"}
        && pairing.value->environment[1].second == std::to_wstring(GetCurrentProcessId())
        && pairing.value->environment[2].second == pairing.value->pipeName, "environment rows");
    Require(CreateWarVKLiveLinkPairing().value->pipeName != pairing.value->pipeName, "every pairing gets a new name");

    const auto frame = EncodeWarVKLiveLinkFrame(R"({"type":"hello","version":1})");
    Require(frame.Succeeded() && frame.value->size() == 4 + 28 && std::to_integer<int>((*frame.value)[0]) == 28, "little-endian length prefix");
    Require(!EncodeWarVKLiveLinkFrame("").Succeeded(), "empty message rejected");
    Require(!EncodeWarVKLiveLinkFrame(std::string(kWarVKLiveLinkFrameMaxBytes + 1, 'x')).Succeeded(), "oversized message rejected");
    WarVKLiveLinkFrameReader reader;
    std::vector<std::string> frames;
    auto twice = *frame.value;
    twice.insert(twice.end(), frame.value->begin(), frame.value->end());
    Require(reader.Append(std::span(twice).first(3), frames).Succeeded() && frames.empty(), "partial header waits");
    Require(reader.Append(std::span(twice).subspan(3, 30), frames).Succeeded() && frames.size() == 1, "first frame completes across appends");
    Require(reader.Append(std::span(twice).subspan(33), frames).Succeeded() && frames.size() == 2
        && frames[1] == R"({"type":"hello","version":1})", "second frame decoded");
    const std::array<std::byte, 4> zero{};
    Require(!reader.Append(zero, frames).Succeeded() && !reader.Append(std::span(*frame.value), frames).Succeeded(),
        "zero length fails and the stream stays failed");
}

void TestEntriesAndMerging() {
    Require(ValidateWarVKLiveLinkEntry({"42", Command("pointLight.setRadius", "d:42;r:900")}).Succeeded(), "valid entry");
    Require(ValidateWarVKLiveLinkEntry({"", Command("sun.setEnabled", "b:0")}).Succeeded(), "global entry has no id");
    Require(!ValidateWarVKLiveLinkEntry({"4a", Command("sun.setEnabled", "b:0")}).Succeeded(), "id must be decimal");
    Require(!ValidateWarVKLiveLinkEntry({"", "warvk:v2;sun.setEnabled;b:0"}).Succeeded(), "prefix checked");
    Require(!ValidateWarVKLiveLinkEntry({"", Command("sun.setEnabled", "b:\xE4")}).Succeeded(), "ASCII only");
    Require(!ValidateWarVKLiveLinkEntry({"", Command("x.set", std::string(510, 'r'))}).Succeeded(), "512 bytes at most");
    std::string many;
    for (int i = 0; i < 17; ++i) many += (i ? ";" : "") + std::string("r:1");
    Require(!ValidateWarVKLiveLinkEntry({"", Command("x.set", many)}).Succeeded(), "16 parameters at most");

    std::vector<WarVKLiveLinkEntry> pending;
    const WarVKLiveLinkEntry create{"42", Command("pointLight.create", "r:0;r:0;r:200;r:700;r:1;r:0.2;r:0.1;r:2")};
    const WarVKLiveLinkEntry radius800{"42", Command("pointLight.setRadius", "d:42;r:800")};
    const WarVKLiveLinkEntry radius900{"42", Command("pointLight.setRadius", "d:42;r:900")};
    const WarVKLiveLinkEntry color{"42", Command("pointLight.setColorIntensity", "d:42;r:0.2;r:0.7;r:1;r:3")};
    const WarVKLiveLinkEntry other{"43", Command("pointLight.setRadius", "d:43;r:500")};
    const WarVKLiveLinkEntry sunA{"", Command("sun.setDirection", "r:0;r:0;r:-1")};
    const WarVKLiveLinkEntry sunB{"", Command("sun.setDirection", "r:1;r:0;r:-1")};
    const std::array first{create, radius800, color, other};
    MergeWarVKLiveLinkEntries(pending, first);
    const std::array second{radius900, sunA, sunB};
    MergeWarVKLiveLinkEntries(pending, second);
    Require(pending == std::vector<WarVKLiveLinkEntry>{create, color, other, radius900, sunB},
        "settings keep the last value, move to the end, other objects stay");
    const std::array again{radius800};
    std::vector<WarVKLiveLinkEntry> bounded{radius900, create};
    MergeWarVKLiveLinkEntries(bounded, again);
    Require(bounded.size() == 3, "a create is a boundary");
}

void TestClientAgainstFakeServer() {
    const auto pairing = CreateWarVKLiveLinkPairing();
    Require(pairing.Succeeded(), "pairing for client test");
    std::atomic<int> wakes{0};
    WarVKLiveLinkClientOptions options;
    options.maxBatchesInFlight = 1;
    options.maxCamerasInFlight = 1;
    options.wake = [&] { ++wakes; };
    // 客户端先起，服务端稍后才建管道：客户端要等。
    auto started = WarVKLiveLinkClient::Start(pairing.value->pipeName, options);
    Require(started.Succeeded(), "start client");
    auto& client = **started.value;
    std::this_thread::sleep_for(150ms);
    Require(!client.Snapshot().connected && !client.Snapshot().finished, "client waits for the pipe");
    FakeServer server(pairing.value->pipeName);
    server.Accept();
    Require(server.Read() == Json{{"type", "hello"}, {"version", 1}}, "hello first");

    const WarVKLiveLinkEntry create{"18446744073709551613", Command("pointLight.create", "r:0;r:0;r:200;r:700;r:1;r:0.2;r:0.1;r:2")};
    Require(client.Post(std::span(&create, 1)).Succeeded(), "post before welcome");
    Require(!client.Post(std::array{WarVKLiveLinkEntry{"x", create.command}}).Succeeded(), "invalid entry rejected");
    Require(server.Quiet(150ms), "nothing is sent before welcome");

    std::vector<WarVKLiveLinkEvent> seen;
    server.Write(Welcome(1));
    const auto welcome = WaitEvent(client, seen, WarVKLiveLinkEventKind::Welcome);
    Require(welcome.mapEpoch == 1 && welcome.width == 1902 && welcome.height == 963 && welcome.gamePid == GetCurrentProcessId()
        && welcome.celestialMotionEnabled == true && welcome.timeColorGradingEnabled == false, "welcome fields");
    auto batch = server.Read();
    Require(batch["type"] == "batch" && batch["mapEpoch"] == 1 && batch["entries"].size() == 1
        && batch["entries"][0]["id"] == "18446744073709551613" && batch["entries"][0]["command"] == create.command,
        "queued create sent after welcome with the 64-bit id as a string");
    const auto createSeq = batch["seq"].get<std::uint64_t>();

    // 在途上限 1：未回执前新命令留在待发区合并。
    const WarVKLiveLinkEntry radius850{create.id, Command("pointLight.setRadius", "d:" + create.id + ";r:850")};
    const WarVKLiveLinkEntry radius900{create.id, Command("pointLight.setRadius", "d:" + create.id + ";r:900")};
    const WarVKLiveLinkEntry color{create.id, Command("pointLight.setColorIntensity", "d:" + create.id + ";r:0.2;r:0.7;r:1;r:3")};
    const WarVKLiveLinkEntry sun{"", Command("sun.setEnabled", "b:0")};
    for (const auto* entry : {&radius850, &radius900, &color, &sun}) Require(client.Post(std::span(entry, 1)).Succeeded(), "post while in flight");
    Require(server.Quiet(150ms), "no second batch while one is in flight");
    Require(client.Snapshot().pendingEntries == 3 && client.Snapshot().batchesInFlight == 1, "pending merged to three entries");
    server.Write(Json{{"type", "ack"}, {"seq", createSeq}, {"mapEpoch", 1},
        {"results", Json::array({Json{{"ok", true}, {"id", create.id}, {"warvkId", 7}}})}});
    const auto created = WaitEvent(client, seen, WarVKLiveLinkEventKind::Ack);
    Require(created.messageType == "batch" && created.seq == createSeq && created.results.size() == 1
        && created.results[0].ok && created.results[0].warvkId == 7, "create receipt");
    batch = server.Read();
    Require(batch["entries"].size() == 3 && batch["entries"][0]["command"] == radius900.command
        && batch["entries"][1]["command"] == color.command && !batch["entries"][2].contains("id")
        && batch["entries"][2]["command"] == sun.command, "merged batch keeps the last radius; global entry has no id");
    server.Write(Json{{"type", "ack"}, {"seq", batch["seq"]}, {"mapEpoch", 1}, {"results", Json::array({
        Json{{"ok", true}, {"id", create.id}}, Json{{"ok", true}, {"id", create.id}}, Json{{"ok", false}, {"error", "sun disabled by map"}}})}});
    const auto merged = WaitEvent(client, seen, WarVKLiveLinkEventKind::Ack);
    Require(merged.results.size() == 3 && !merged.results[2].ok && merged.results[2].error == "sun disabled by map", "failed entry reported");

    // 镜头：在途上限 1，只留最新的一份。
    WarVKLiveLinkCamera camera;
    camera.farZ = 300000;
    camera.aspect = 1.975;
    for (int i = 0; i < 3; ++i) { camera.targetX = i; client.PostCamera(camera); }
    auto first = server.Read();
    Require(first["type"] == "camera" && first["mapEpoch"] == 1 && first["farZ"] == 300000 && first["aspect"] == 1.975, "camera fields");
    Require(server.Quiet(100ms), "one camera in flight");
    server.Write(Json{{"type", "ack"}, {"seq", first["seq"]}, {"mapEpoch", 1},
        {"results", Json::array({Json{{"ok", true}, {"clamped", Json::array({"farZ"})}}})}});
    const auto cameraAck = WaitEvent(client, seen, WarVKLiveLinkEventKind::Ack);
    Require(cameraAck.messageType == "camera" && cameraAck.results[0].clamped == std::vector<std::string>{"farZ"}, "clamped fields reported");
    if (first["targetX"] != 2) {
        const auto latest = server.Read();
        Require(latest["type"] == "camera" && latest["targetX"] == 2, "only the latest pending camera is sent");
        server.Write(Json{{"type", "ack"}, {"seq", latest["seq"]}, {"mapEpoch", 1}, {"results", Json::array({Json{{"ok", true}}})}});
        (void)WaitEvent(client, seen, WarVKLiveLinkEventKind::Ack);
    }

    // 游戏实际镜头。
    Json state{{"type", "cameraState"}, {"targetX", 10.5}, {"targetY", -3}, {"targetZ", 128}, {"zOffset", 0}, {"rotation", 90},
        {"angleOfAttack", 304}, {"targetDistance", 1650}, {"roll", 0}, {"fieldOfView", 70}, {"farZ", 10000}, {"nearZ", 100},
        {"width", 1902}, {"height", 963}, {"viewport", Json::array({0, 0, 1902, 963})}};
    state["view"] = Json::array();
    state["projection"] = Json::array();
    for (int i = 0; i < 16; ++i) { state["view"].push_back(i); state["projection"].push_back(-i); }
    server.Write(state);
    const auto cameraState = WaitEvent(client, seen, WarVKLiveLinkEventKind::CameraState);
    Require(cameraState.cameraState && cameraState.cameraState->camera.targetX == 10.5 && cameraState.cameraState->targetZ == 128
        && cameraState.cameraState->camera.farZ == 10000 && cameraState.cameraState->view[15] == 15
        && cameraState.cameraState->projection[3] == -3 && cameraState.cameraState->viewport[2] == 1902, "camera state decoded");

    // 重进地图：待发区作废，之后的命令带新代数。
    Require(client.Post(std::span(&radius850, 1)).Succeeded(), "post before epoch");
    batch = server.Read();
    server.Write(Json{{"type", "epoch"}, {"mapEpoch", 2}, {"width", 1280}, {"height", 720}});
    const auto epoch = WaitEvent(client, seen, WarVKLiveLinkEventKind::Epoch);
    Require(epoch.mapEpoch == 2 && epoch.width == 1280 && client.Snapshot().mapEpoch == 2 && client.Snapshot().batchesInFlight == 0,
        "epoch resets the in-flight record");
    server.Write(Json{{"type", "ack"}, {"seq", batch["seq"]}, {"mapEpoch", 1},
        {"results", Json::array({Json{{"ok", false}, {"error", "stale mapEpoch"}}})}});
    const auto stale = WaitEvent(client, seen, WarVKLiveLinkEventKind::Ack);
    Require(stale.messageType.empty() && !stale.results[0].ok, "late receipt of the old epoch is still reported");
    Require(client.Post(std::span(&create, 1)).Succeeded(), "resend after epoch");
    batch = server.Read();
    Require(batch["mapEpoch"] == 2 && batch["entries"][0]["command"] == create.command, "resend carries the new epoch");
    server.Write(Json{{"type", "ack"}, {"seq", batch["seq"]}, {"mapEpoch", 2}, {"results", Json::array({Json{{"ok", true}, {"warvkId", 9}}})}});
    (void)WaitEvent(client, seen, WarVKLiveLinkEventKind::Ack);

    // 时钟只留最后一次；复原清掉还没发出的命令。
    client.PostClock(true, 6.5);
    auto clock = server.Read();
    Require(clock["type"] == "clock" && clock["hold"] == true && clock["hours"] == 6.5 && clock["mapEpoch"] == 2, "clock message");
    Require(client.Post(std::span(&radius900, 1)).Succeeded(), "queued behind the clock");
    client.PostReset();
    server.Write(Json{{"type", "ack"}, {"seq", clock["seq"]}, {"mapEpoch", 2}, {"results", Json::array({Json{{"ok", true}}})}});
    const auto reset = server.Read();
    Require(reset["type"] == "reset" && reset["mapEpoch"] == 2, "reset replaces commands that were not sent yet");

    // 游戏关闭管道。
    server.Close();
    const auto ended = WaitEvent(client, seen, WarVKLiveLinkEventKind::Disconnected);
    Require(!ended.message.empty() && client.Snapshot().finished && !client.Snapshot().connected, "disconnect reported");
    Require(wakes.load() > 0, "owner was woken for events");
}

void TestRejectedPeers() {
    // welcome 报告的游戏进程与管道对端不符：断开。
    {
        const auto pairing = CreateWarVKLiveLinkPairing();
        FakeServer server(pairing.value->pipeName);
        auto started = WarVKLiveLinkClient::Start(pairing.value->pipeName);
        Require(started.Succeeded(), "start client for pid mismatch");
        server.Accept();
        (void)server.Read();
        server.Write(Welcome(1, GetCurrentProcessId() + 4));
        std::vector<WarVKLiveLinkEvent> seen;
        const auto ended = WaitEvent(**started.value, seen, WarVKLiveLinkEventKind::Disconnected);
        Require(ended.message.find("不符") != std::string::npos, "pid mismatch explained");
        Require(std::none_of(seen.begin(), seen.end(), [](const auto& e) { return e.kind == WarVKLiveLinkEventKind::Welcome; }),
            "no welcome event for a mismatched peer");
    }
    // 协议版本不符。
    {
        const auto pairing = CreateWarVKLiveLinkPairing();
        FakeServer server(pairing.value->pipeName);
        auto started = WarVKLiveLinkClient::Start(pairing.value->pipeName);
        server.Accept();
        (void)server.Read();
        auto welcome = Welcome(1);
        welcome["version"] = 2;
        server.Write(welcome);
        std::vector<WarVKLiveLinkEvent> seen;
        Require(WaitEvent(**started.value, seen, WarVKLiveLinkEventKind::Disconnected).message.find("版本") != std::string::npos,
            "version mismatch explained");
    }
    // 没有游戏建管道：超时。
    {
        const auto pairing = CreateWarVKLiveLinkPairing();
        WarVKLiveLinkClientOptions options;
        options.connectTimeout = 200ms;
        auto started = WarVKLiveLinkClient::Start(pairing.value->pipeName, options);
        std::vector<WarVKLiveLinkEvent> seen;
        Require(WaitEvent(**started.value, seen, WarVKLiveLinkEventKind::Disconnected).message.find("超时") != std::string::npos,
            "connect timeout explained");
    }
    // 等待中停止：立即结束。
    {
        const auto pairing = CreateWarVKLiveLinkPairing();
        auto started = WarVKLiveLinkClient::Start(pairing.value->pipeName);
        const auto before = std::chrono::steady_clock::now();
        (*started.value)->Stop();
        Require(std::chrono::steady_clock::now() - before < 2s && (*started.value)->Snapshot().finished, "stop ends the wait");
    }
    Require(!WarVKLiveLinkClient::Start(L"bad\\name").Succeeded(), "pipe name without separators");
}

} // namespace

int main() {
    try {
        TestPairingAndFrames();
        TestEntriesAndMerging();
        TestClientAgainstFakeServer();
        TestRejectedPeers();
        std::cout << "WarVKLiveLink: all scenarios passed\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
