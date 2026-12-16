#pragma once

#include "War3MapCore/MapData/WarVKMapSettings.h"
#include "War3MapCore/Types.h"

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// WarVK 实机联动（W1）的编辑器一端：编辑器用 map-test 启动游戏时给出管道名，游戏里的 WarVK 建管道，
// 编辑器连上去发光照命令和视口镜头。协议以 WarVK 计划文档附录“编辑器与 WarVK 对接的字段”为准：
// 每条消息是小端 uint32 长度加 UTF-8 JSON（1 字节到 1 MiB）。界面、MCP 和以后的命令行共用这一份客户端。
namespace War3Map::Services {

inline constexpr int kWarVKLiveLinkProtocolVersion = 1;
inline constexpr std::size_t kWarVKLiveLinkFrameMaxBytes = 1u << 20;
inline constexpr std::size_t kWarVKLiveLinkBatchMaxEntries = 256;

// 一局测试的配对。管道名由编辑器给：map-test 先起 32 位启动器，再由启动器创建游戏，编辑器拿不到游戏进程号。
// 启动器把环境变量原样传给游戏（只去掉 AUDASTRA_TEST_*）。
struct WarVKLiveLinkPairing {
    std::wstring pipeName; // WarVKLiveLink_<编辑器进程号>_<128 位随机数的 32 位十六进制>
    std::uint32_t peerProcessId = 0;
    // WARVK_LIVELINK=1、WARVK_LIVELINK_PEER=<编辑器进程号>、WARVK_LIVELINK_PIPE=<管道名>。
    std::vector<std::pair<std::wstring, std::wstring>> environment;
};
[[nodiscard]] Result<WarVKLiveLinkPairing> CreateWarVKLiveLinkPairing();

// 分帧。编码拒绝空消息和超过 1 MiB 的消息。
[[nodiscard]] Result<std::vector<std::byte>> EncodeWarVKLiveLinkFrame(std::string_view json);
class WarVKLiveLinkFrameReader {
public:
    // 追加收到的字节，完整的消息移入 frames。长度为 0 或超过上限时失败，此后不再解析（连接应断开）。
    [[nodiscard]] Status Append(std::span<const std::byte> bytes, std::vector<std::string>& frames);
private:
    std::vector<std::byte> buffer_;
    bool failed_ = false;
};

// 一条 warvk:v1 命令。id 是编辑器对象的十进制 id（64 位，JSON 里用字符串）；全局命令留空，消息里不带 id。
// 设置类命令（名字最后一段以 set 开头）在同一对象上只留最后一条；新建、销毁等是合并边界。
struct WarVKLiveLinkEntry {
    std::string id;
    std::string command;
    bool operator==(const WarVKLiveLinkEntry&) const = default;
};
// 发出前的命令检查（与 WarVK 命令表的文本限制相同）：warvk:v1; 开头、ASCII 可见字符、至多 512 字节、16 个参数；
// id 为空或十进制数字。
[[nodiscard]] Status ValidateWarVKLiveLinkEntry(const WarVKLiveLinkEntry& entry);

// 魔兽镜头对象的字段（角度用度，坐标与裁剪面用世界单位），外加编辑器视口的宽高比。
struct WarVKLiveLinkCamera {
    double targetX = 0, targetY = 0, zOffset = 0;
    double rotation = 90, angleOfAttack = 304, targetDistance = 1650, roll = 0;
    double fieldOfView = 70, farZ = 5000, nearZ = 100, aspect = 4.0 / 3.0;
    bool operator==(const WarVKLiveLinkCamera&) const = default;
};

// 游戏实际采用的镜头（含被镜头边界夹住后的目标点与 targetZ）和这一帧的矩阵。
// view / projection 是 D3D 行矩阵，按行平铺；行向量顺序 world * view * projection。
struct WarVKLiveLinkCameraState {
    WarVKLiveLinkCamera camera;
    double targetZ = 0;
    int width = 0, height = 0;
    std::array<double, 4> viewport{};
    std::array<double, 16> view{}, projection{};
};

struct WarVKLiveLinkResult {
    bool ok = false;
    std::string id;
    std::string command;                 // batch 回执：按顺序对上的发出命令（其他回执为空）
    std::string error;
    std::optional<std::int64_t> warvkId; // 新建成功时 WarVK 给的 id
    bool coalesced = false;              // 被同批后一条覆盖
    std::vector<std::string> clamped;    // 镜头字段被游戏夹住的名字
};

enum class WarVKLiveLinkEventKind {
    Welcome,      // 握手完成，可以发命令；随后应整份发送当前状态
    Epoch,        // 游戏里重进了地图：旧代数的命令都已失效，应整份重发
    Ack,          // 一条消息的逐条结果
    CameraState,  // 游戏实际镜头
    Disconnected, // 连接结束（游戏退出、对方断开或协议错误），message 说明原因
};

struct WarVKLiveLinkEvent {
    WarVKLiveLinkEventKind kind = WarVKLiveLinkEventKind::Disconnected;
    std::int64_t mapEpoch = 0;
    int width = 0, height = 0;
    std::uint32_t gamePid = 0;
    std::optional<bool> celestialMotionEnabled, timeColorGradingEnabled;
    std::string messageType; // Ack 对应的请求类型：batch / camera / clock / reset
    std::uint64_t seq = 0;
    std::vector<WarVKLiveLinkResult> results;
    std::optional<WarVKLiveLinkCameraState> cameraState;
    std::string message;
};

struct WarVKLiveLinkClientOptions {
    // 等游戏建管道的时间：游戏启动和读图都要时间。
    std::chrono::milliseconds connectTimeout{std::chrono::minutes(10)};
    // 发出未回执的上限；超出时新命令留在待发区里合并，不堆积。
    std::size_t maxBatchesInFlight = 4;
    std::size_t maxCamerasInFlight = 2;
    // 有新事件时在工作线程里调用（只用来唤醒拥有者，例如投递到界面线程；不要在里面调用客户端）。
    std::function<void()> wake;
};

struct WarVKLiveLinkClientStatus {
    bool connected = false;  // 管道已连上
    bool welcomed = false;   // 已收到 welcome，命令可以发出
    bool finished = false;   // 连接已结束
    std::int64_t mapEpoch = 0;
    std::uint32_t gamePid = 0;
    std::size_t pendingEntries = 0, batchesInFlight = 0, camerasInFlight = 0;
};

// 一条持久连接。所有管道读写都在工作线程里，Post* 只入队、不阻塞调用线程。
// 收到 welcome 之前不发命令（之前入队的在握手后发出）；epoch 时清掉待发区与在途记录，等拥有者整份重发。
class WarVKLiveLinkClient final {
public:
    // pipeName 是不带 \\.\pipe\ 前缀的管道名。连接在工作线程里等待，失败以 Disconnected 事件报告。
    [[nodiscard]] static Result<std::unique_ptr<WarVKLiveLinkClient>> Start(std::wstring pipeName,
        WarVKLiveLinkClientOptions options = {});
    ~WarVKLiveLinkClient();
    WarVKLiveLinkClient(const WarVKLiveLinkClient&) = delete;
    WarVKLiveLinkClient& operator=(const WarVKLiveLinkClient&) = delete;

    // 逐条检查后入队；有一条不合格就整批拒绝，不入队。
    [[nodiscard]] Status Post(std::span<const WarVKLiveLinkEntry> entries);
    void PostCamera(const WarVKLiveLinkCamera& camera); // 只留最新的一份
    void PostClock(bool hold, double hours);
    void PostReset();
    [[nodiscard]] std::vector<WarVKLiveLinkEvent> TakeEvents();
    [[nodiscard]] WarVKLiveLinkClientStatus Snapshot() const;
    // 断开连接并结束工作线程（析构时自动调用）。
    void Stop();

private:
    WarVKLiveLinkClient();
    struct State;
    std::shared_ptr<State> state_;
};

// 把待发命令并入待发区：设置类命令与同一对象、同名的上一条待发命令合并（只留后来的，位置也移到后面），
// 但不跨过新建、销毁等边界。独立出来供测试。
void MergeWarVKLiveLinkEntries(std::vector<WarVKLiveLinkEntry>& pending, std::span<const WarVKLiveLinkEntry> entries);

// 地图 WarVK 设置（MapData::WarVKInitCommands 的文本，存图与联动共用）改动后要发的内容。
// full：握手或重进地图后整份发送。否则只发文本变了的命令；有命令消失（设置被清掉）时，
// 设置命令无法“撤销”，于是先复原（reset 撤掉联动做过的一切并恢复它改过的字段），再整份发送。
struct WarVKLiveLinkSettingsUpdate {
    bool reset = false;
    std::vector<WarVKLiveLinkEntry> entries;
};
[[nodiscard]] WarVKLiveLinkSettingsUpdate PlanWarVKLiveLinkSettingsUpdate(
    std::span<const std::string> previous, std::span<const std::string> current, bool full);

// 引用灯的命令分成灯 id 前后两半：存图时中间接 JASS 的 I2S(灯变量)，联动时接编辑器 id（联动层再换成 WarVK id）。
struct WarVKLiveLinkObjectCommand {
    std::string head, tail;
    [[nodiscard]] std::string With(std::string_view id) const { return head + std::string(id) + tail; }
    bool operator==(const WarVKLiveLinkObjectCommand&) const = default;
};
// 一盏点光的命令文字（WarVK 包里的 Lua 生成，存图初始化用的是同一份）。id 是编辑器 id 的十进制文字。
struct WarVKLiveLinkLight {
    std::string id;
    std::string create, position, color, radius, destroy;
    bool castsShadow = false;
    WarVKLiveLinkObjectCommand shadow;  // 按 castsShadow 的 setShadowEnabled
    bool operator==(const WarVKLiveLinkLight&) const = default;
};

// 点光（编辑器对象）改动后要发的条目，条目 id 是编辑器 id。full：整份新建。否则先删消失的，再建新出现的，
// 位置、颜色强度、半径的命令文字变了的各发一条设置。新建的灯勾了投影时紧跟一条 setShadowEnabled(b:1)，
// 已有的灯投影改了时发 b:1 或 b:0。这里只比较文字，不生成命令。
[[nodiscard]] std::vector<WarVKLiveLinkEntry> PlanWarVKLiveLinkPointLights(
    std::span<const WarVKLiveLinkLight> previous, std::span<const WarVKLiveLinkLight> current, bool full);

// 联动要跟随的地图内容：设置类命令、对象（点光）与点光阴影设置的命令文字，都由 WarVK 包里的 Lua 生成
// （Plugins/WarVKPackageCommands.h），和存图初始化同一份。pointShadowConfig 是设置值：值变了就重发
// （即使写出的文字因为位数相同），和搬进 Lua 之前一样。
struct WarVKLiveLinkMapState {
    std::vector<std::string> settings;
    std::vector<WarVKLiveLinkLight> pointLights;
    std::optional<WarVKLiveLinkObjectCommand> pointShadow;
    std::optional<MapData::WarVKPointShadowConfig> pointShadowConfig;
    bool operator==(const WarVKLiveLinkMapState&) const = default;
};
// WarVK 包 Lua 的 commandSet 结果（JSON 对象文本：settings、lights、pointShadow）。读不懂时失败（WARVK_LIVELINK_COMMANDS）。
// pointShadowConfig 不在结果里，由调用方按设置填。
[[nodiscard]] Result<WarVKLiveLinkMapState> ParseWarVKLiveLinkMapState(std::string_view json);
// 存图初始化的命令顺序（设置命令；逐盏 create，第一盏之后写了点光阴影设置时 setShadowConfig，勾了投影的
// setShadowEnabled），灯的 WarVK id 从 firstId 起按序（新进程从 1 起）。世界页预览按它模拟游戏。
[[nodiscard]] std::vector<std::string> WarVKInitCommandSequence(const WarVKLiveLinkMapState& state, std::uint64_t firstId);
// 搬进 Lua 之前的 C++ 版，只给对照测试和本模块的测试用；金样冻结、Lua 版对上之后删掉。
[[nodiscard]] std::vector<WarVKLiveLinkLight> LegacyWarVKLiveLinkLights(std::span<const MapData::WarVKPointLight> lights);
[[nodiscard]] WarVKLiveLinkObjectCommand LegacyWarVKLiveLinkShadowConfig(const MapData::WarVKPointShadowConfig& config);
[[nodiscard]] Result<WarVKLiveLinkMapState> LegacyWarVKLiveLinkMapStateOf(const MapData::WarVKMapSettings& settings);
// 整体计划：先设置后对象，与存图初始化的顺序相同。设置需要复原时，复原也撤掉了联动建的对象，对象整份重建。
// 点光阴影设置：有灯时在对象之后发 setShadowConfig，对象参数是第一盏灯的 d:<编辑器 id>（由联动层换成 WarVK id）；
// 整份发送、配置变了或之前没有灯时才发。清掉设置没有命令能做到（分辨率与偏移留在游戏里），按设置消失处理：
// 先复原再整份发送。
[[nodiscard]] WarVKLiveLinkSettingsUpdate PlanWarVKLiveLinkUpdate(
    const WarVKLiveLinkMapState& previous, const WarVKLiveLinkMapState& current, bool full);

// 游戏回报的昼夜开关（welcome、ack 里的 celestialMotionEnabled、timeColorGradingEnabled）为开，而编辑器已发出
// 太阳方向或太阳颜色：开着的那项会每帧覆盖它（天体运行覆盖方向，按时间调色覆盖颜色）。地图脚本或游戏里的设置
// 可能在编辑器关掉之后又打开了它们。没报或报关时不算。
struct WarVKLiveLinkDayNightOverride {
    bool sunDirection = false, sunColor = false;
    bool operator==(const WarVKLiveLinkDayNightOverride&) const = default;
};
[[nodiscard]] WarVKLiveLinkDayNightOverride WarVKLiveLinkDayNightOverrides(const WarVKLiveLinkMapState& sent,
    std::optional<bool> celestialMotionEnabled, std::optional<bool> timeColorGradingEnabled);

// 编辑器视口镜头：War3RenderCameraV2 的字段（眼睛 = 目标 + 距离·(cos仰角·cos偏航, cos仰角·sin偏航, sin仰角)），
// 加上从完成帧量出的水平视角与沿视线的近、远裁剪距离。
struct WarVKLiveLinkEditorView {
    double targetX = 0, targetY = 0, targetZ = 0, distance = 0, yawRadians = 0, pitchRadians = 0;
    double horizontalFieldOfView = 0; // 度：视口宽度上的水平视角
    double aspect = 0;                // 视口宽 / 高
    double nearZ = 0, farZ = 0;
};

// 游戏能接受的镜头范围：地图 WarVK 设置的镜头上限（camera.setLimits），没设时为 1.27a 的默认值。
struct WarVKLiveLinkCameraLimits {
    double maxDistance = 10000;
    double nearClip = 100;
};

// 编辑器视口的水平视角（度）对应的魔兽 FIELD_OF_VIEW：使游戏画面的水平范围与视口相同（公式见实现，由 W1 验收的投影矩阵定出）。
// 游戏的世界区是窗口宽 × 0.75 高、投影横纵比固定为 16:9，所以物体的横纵比例只在游戏窗口为 4:3（世界区为 16:9）时与视口一致；对齐的是看到的范围。
[[nodiscard]] double WarVKLiveLinkFieldOfView(double horizontalDegrees);

// 游戏这一帧的近/远裁剪面，从回传的投影矩阵反推（D3D 左手行矩阵：near = −P32/P22，far = P32/(1 − P22)）。
// 不依赖镜头字段里的 nearZ：WarVK 只在请求过近裁剪面时才记录它。矩阵给不出有限的 0 < near < far 时返回空。
[[nodiscard]] std::optional<std::array<double, 2>> WarVKLiveLinkClipPlanes(const WarVKLiveLinkCameraState& state);

// 视口镜头换成魔兽镜头字段：方位 = 偏航 + 180°，俯仰 = −仰角（落在 0..360），距离照搬（超出游戏上限时由回执报告被夹），
// 目标点高度差记为 zOffset（groundZ 为编辑器地形在目标点的高度；夹在游戏的 [0, 4096]，没有地形时为 0），
// 远裁剪面不超过镜头上限，近裁剪面不小于游戏下限。输入非有限或越界时失败。
[[nodiscard]] Result<WarVKLiveLinkCamera> WarVKLiveLinkCameraFromEditor(const WarVKLiveLinkEditorView& view,
    std::optional<double> groundZ, const WarVKLiveLinkCameraLimits& limits);

} // namespace War3Map::Services
