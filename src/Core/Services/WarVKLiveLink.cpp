#include "War3MapCore/Services/WarVKLiveLink.h"

#include "War3MapCore/Render/GameProjection.h"

#include <Windows.h>
#include <bcrypt.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <iterator>
#include <map>
#include <mutex>
#include <thread>
#include <variant>

namespace War3Map::Services {
namespace {

using Json = nlohmann::json;
constexpr std::string_view kSubsystem = "WarVK.LiveLink";
constexpr std::string_view kCommandPrefix = "warvk:v1;";
constexpr std::size_t kCommandMaxBytes = 512;
constexpr std::size_t kCommandMaxParameters = 16;

std::string_view CommandName(std::string_view command) {
    if (!command.starts_with(kCommandPrefix)) return {};
    command.remove_prefix(kCommandPrefix.size());
    return command.substr(0, command.find(';'));
}

// 名字最后一段以 set 开头的是设置命令，可与同一对象的同名命令合并；其余（新建、销毁、时钟等）是合并边界。
bool IsSetting(std::string_view name) {
    const auto dot = name.rfind('.');
    return dot != std::string_view::npos && name.substr(dot + 1).starts_with("set");
}

struct OwnedHandle {
    HANDLE value = nullptr;
    OwnedHandle() = default;
    explicit OwnedHandle(HANDLE handle) : value(handle) {}
    OwnedHandle(const OwnedHandle&) = delete;
    OwnedHandle& operator=(const OwnedHandle&) = delete;
    ~OwnedHandle() { Reset(); }
    void Reset(HANDLE next = nullptr) {
        if (value && value != INVALID_HANDLE_VALUE) CloseHandle(value);
        value = next;
    }
    [[nodiscard]] bool Valid() const { return value && value != INVALID_HANDLE_VALUE; }
};

std::optional<double> Number(const Json& object, const char* key) {
    const auto found = object.find(key);
    if (found == object.end() || !found->is_number()) return std::nullopt;
    const double value = found->get<double>();
    return std::isfinite(value) ? std::optional(value) : std::nullopt;
}

std::optional<bool> Boolean(const Json& object, const char* key) {
    const auto found = object.find(key);
    return found != object.end() && found->is_boolean() ? std::optional(found->get<bool>()) : std::nullopt;
}

template <std::size_t N>
bool Numbers(const Json& object, const char* key, std::array<double, N>& out) {
    const auto found = object.find(key);
    if (found == object.end() || !found->is_array() || found->size() != N) return false;
    for (std::size_t i = 0; i < N; ++i) {
        if (!(*found)[i].is_number()) return false;
        out[i] = (*found)[i].get<double>();
    }
    return true;
}

Json CameraJson(const WarVKLiveLinkCamera& camera) {
    return Json{{"targetX", camera.targetX}, {"targetY", camera.targetY}, {"zOffset", camera.zOffset},
        {"rotation", camera.rotation}, {"angleOfAttack", camera.angleOfAttack}, {"targetDistance", camera.targetDistance},
        {"roll", camera.roll}, {"fieldOfView", camera.fieldOfView}, {"farZ", camera.farZ}, {"nearZ", camera.nearZ},
        {"aspect", camera.aspect}};
}

bool CameraFinite(const WarVKLiveLinkCamera& camera) {
    for (const double value : {camera.targetX, camera.targetY, camera.zOffset, camera.rotation, camera.angleOfAttack,
             camera.targetDistance, camera.roll, camera.fieldOfView, camera.farZ, camera.nearZ, camera.aspect})
        if (!std::isfinite(value)) return false;
    return true;
}

// 待发区里的一项：一批命令（只有队尾的批次继续合并）、时钟或复原。
struct ClockRequest { bool hold = false; double hours = 0; };
struct ResetRequest {};
using Outgoing = std::variant<std::vector<WarVKLiveLinkEntry>, ClockRequest, ResetRequest>;

} // namespace

Result<WarVKLiveLinkPairing> CreateWarVKLiveLinkPairing() {
    std::array<unsigned char, 16> random{};
    if (BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0)
        return Result<WarVKLiveLinkPairing>::Failure(std::string(kSubsystem), "LIVELINK_RANDOM_FAILED", "无法生成联动管道名的随机数。");
    static constexpr wchar_t kHex[] = L"0123456789abcdef";
    std::wstring hex;
    for (const auto byte : random) { hex.push_back(kHex[byte >> 4]); hex.push_back(kHex[byte & 15]); }
    WarVKLiveLinkPairing pairing;
    pairing.peerProcessId = GetCurrentProcessId();
    pairing.pipeName = L"WarVKLiveLink_" + std::to_wstring(pairing.peerProcessId) + L"_" + hex;
    pairing.environment = {{L"WARVK_LIVELINK", L"1"}, {L"WARVK_LIVELINK_PEER", std::to_wstring(pairing.peerProcessId)},
        {L"WARVK_LIVELINK_PIPE", pairing.pipeName}};
    return Result<WarVKLiveLinkPairing>::Success(std::move(pairing));
}

Result<std::vector<std::byte>> EncodeWarVKLiveLinkFrame(std::string_view json) {
    if (json.empty() || json.size() > kWarVKLiveLinkFrameMaxBytes)
        return Result<std::vector<std::byte>>::Failure(std::string(kSubsystem), "LIVELINK_FRAME_SIZE",
            "联动消息必须是 1 字节到 1 MiB：" + std::to_string(json.size()) + " 字节。");
    const auto length = static_cast<std::uint32_t>(json.size());
    std::vector<std::byte> frame(4 + json.size());
    for (int i = 0; i < 4; ++i) frame[static_cast<std::size_t>(i)] = static_cast<std::byte>((length >> (8 * i)) & 0xFF);
    std::memcpy(frame.data() + 4, json.data(), json.size());
    return Result<std::vector<std::byte>>::Success(std::move(frame));
}

Status WarVKLiveLinkFrameReader::Append(std::span<const std::byte> bytes, std::vector<std::string>& frames) {
    if (failed_) return Status::Failure(std::string(kSubsystem), "LIVELINK_FRAME_STREAM_FAILED", "联动消息流此前已出错。");
    buffer_.insert(buffer_.end(), bytes.begin(), bytes.end());
    std::size_t offset = 0;
    while (buffer_.size() - offset >= 4) {
        std::uint32_t length = 0;
        for (int i = 0; i < 4; ++i) length |= std::to_integer<std::uint32_t>(buffer_[offset + static_cast<std::size_t>(i)]) << (8 * i);
        if (length == 0 || length > kWarVKLiveLinkFrameMaxBytes) {
            failed_ = true;
            buffer_.clear();
            return Status::Failure(std::string(kSubsystem), "LIVELINK_FRAME_SIZE",
                "收到长度为 " + std::to_string(length) + " 的联动消息，超出 1 字节到 1 MiB。");
        }
        if (buffer_.size() - offset - 4 < length) break;
        frames.emplace_back(reinterpret_cast<const char*>(buffer_.data() + offset + 4), length);
        offset += 4 + static_cast<std::size_t>(length);
    }
    buffer_.erase(buffer_.begin(), buffer_.begin() + static_cast<std::ptrdiff_t>(offset));
    return Status::Ok();
}

Status ValidateWarVKLiveLinkEntry(const WarVKLiveLinkEntry& entry) {
    const auto fail = [&](std::string_view code, std::string message) {
        return Status::Failure(std::string(kSubsystem), std::string(code), std::move(message) + "：" + entry.command);
    };
    if (entry.id.size() > 20 || !std::all_of(entry.id.begin(), entry.id.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return Status::Failure(std::string(kSubsystem), "LIVELINK_ENTRY_ID", "联动对象 id 必须是十进制数字：" + entry.id);
    if (!entry.command.starts_with(kCommandPrefix)) return fail("LIVELINK_COMMAND_PREFIX", "命令必须以 warvk:v1; 开头");
    if (entry.command.size() > kCommandMaxBytes) return fail("LIVELINK_COMMAND_LENGTH", "命令超过 512 字节");
    if (!std::all_of(entry.command.begin(), entry.command.end(), [](char c) { return c >= 0x20 && c <= 0x7E; }))
        return fail("LIVELINK_COMMAND_TEXT", "命令只能用 ASCII 可见字符");
    if (CommandName(entry.command).empty()) return fail("LIVELINK_COMMAND_NAME", "命令缺少名字");
    const auto parameters = static_cast<std::size_t>(std::count(entry.command.begin(), entry.command.end(), ';')) - 1;
    if (parameters > kCommandMaxParameters) return fail("LIVELINK_COMMAND_PARAMETERS", "命令参数超过 16 个");
    return Status::Ok();
}

void MergeWarVKLiveLinkEntries(std::vector<WarVKLiveLinkEntry>& pending, std::span<const WarVKLiveLinkEntry> entries) {
    for (const auto& entry : entries) {
        const auto name = CommandName(entry.command);
        if (IsSetting(name)) {
            for (auto it = pending.rbegin(); it != pending.rend(); ++it) {
                const auto other = CommandName(it->command);
                if (!IsSetting(other)) break;
                if (other == name && it->id == entry.id) {
                    pending.erase(std::next(it).base());
                    break;
                }
            }
        }
        pending.push_back(entry);
    }
}

WarVKLiveLinkSettingsUpdate PlanWarVKLiveLinkSettingsUpdate(
    std::span<const std::string> previous, std::span<const std::string> current, bool full) {
    WarVKLiveLinkSettingsUpdate update;
    const auto all = [&] { for (const auto& command : current) update.entries.push_back({{}, command}); };
    if (full) { all(); return update; }
    const auto removed = std::any_of(previous.begin(), previous.end(), [&](const std::string& old) {
        return std::none_of(current.begin(), current.end(), [&](const std::string& now) { return CommandName(now) == CommandName(old); });
    });
    if (removed) {
        update.reset = true;
        all();
        return update;
    }
    for (const auto& command : current)
        if (std::find(previous.begin(), previous.end(), command) == previous.end()) update.entries.push_back({{}, command});
    return update;
}

std::optional<std::array<double, 2>> WarVKLiveLinkClipPlanes(const WarVKLiveLinkCameraState& state) {
    const double p22 = state.projection[10], p32 = state.projection[14];
    if (!std::isfinite(p22) || !std::isfinite(p32) || p22 == 0 || p22 == 1) return std::nullopt;
    const double nearZ = -p32 / p22, farZ = p32 / (1 - p22);
    if (!std::isfinite(nearZ) || !std::isfinite(farZ) || !(nearZ > 0) || !(nearZ < farZ)) return std::nullopt;
    return std::array<double, 2>{nearZ, farZ};
}

double WarVKLiveLinkFieldOfView(double horizontalDegrees) {
    // 游戏投影（Render/GameProjection.h）：竖直视角 = 0.4902613 × FIELD_OF_VIEW，P00 = 9/16 × P11。
    // 水平半角 = atan(1/P00)，令它等于视口的水平半角，反解 FIELD_OF_VIEW。
    constexpr double kDegrees = 180.0 / 3.14159265358979323846;
    const double halfHorizontal = horizontalDegrees / 2 / kDegrees;
    return 2 * std::atan(Render::kGameProjectionInverseAspect * std::tan(halfHorizontal)) * kDegrees
        / Render::kGameVerticalPerFieldOfView;
}

Result<WarVKLiveLinkCamera> WarVKLiveLinkCameraFromEditor(const WarVKLiveLinkEditorView& view,
    std::optional<double> groundZ, const WarVKLiveLinkCameraLimits& limits) {
    using Output = Result<WarVKLiveLinkCamera>;
    for (const double value : {view.targetX, view.targetY, view.targetZ, view.distance, view.yawRadians, view.pitchRadians,
             view.horizontalFieldOfView, view.aspect, view.nearZ, view.farZ, limits.maxDistance, limits.nearClip})
        if (!std::isfinite(value)) return Output::Failure(std::string(kSubsystem), "LIVELINK_CAMERA_VALUE", "视口镜头有非有限的值。");
    if (groundZ && !std::isfinite(*groundZ))
        return Output::Failure(std::string(kSubsystem), "LIVELINK_CAMERA_VALUE", "目标点的地面高度不是有限值。");
    if (view.distance <= 0 || view.aspect <= 0 || view.horizontalFieldOfView <= 0 || view.horizontalFieldOfView >= 180
        || view.farZ <= view.nearZ || limits.maxDistance <= 0 || limits.nearClip <= 0)
        return Output::Failure(std::string(kSubsystem), "LIVELINK_CAMERA_RANGE", "视口镜头的距离、视角、宽高比或裁剪面越界。");
    constexpr double kDegrees = 180.0 / 3.14159265358979323846;
    const auto turn = [](double degrees) {
        const auto wrapped = std::fmod(degrees, 360.0);
        return wrapped < 0 ? wrapped + 360.0 : wrapped;
    };
    WarVKLiveLinkCamera camera;
    camera.targetX = view.targetX;
    camera.targetY = view.targetY;
    // 魔兽的目标点高度 = 地面 + ZOFFSET，游戏把 ZOFFSET 夹在 [0, 4096]。
    camera.zOffset = groundZ ? std::clamp(view.targetZ - *groundZ, 0.0, 4096.0) : 0.0;
    // 编辑器的偏航是从目标指向眼睛，魔兽的方位是视线朝向：差 180°。仰角向上为正，魔兽俯仰 304° 即向下 56°。
    camera.rotation = turn(view.yawRadians * kDegrees + 180.0);
    camera.angleOfAttack = turn(-view.pitchRadians * kDegrees);
    camera.targetDistance = view.distance;
    camera.roll = 0;
    camera.fieldOfView = std::clamp(WarVKLiveLinkFieldOfView(view.horizontalFieldOfView), 10.0, 170.0);
    camera.farZ = (std::min)(view.farZ, limits.maxDistance);
    camera.nearZ = (std::max)(view.nearZ, limits.nearClip);
    if (camera.nearZ >= camera.farZ) camera.nearZ = limits.nearClip;
    camera.aspect = view.aspect;
    return Output::Success(camera);
}

std::vector<WarVKLiveLinkEntry> PlanWarVKLiveLinkPointLights(
    std::span<const WarVKLiveLinkLight> previous, std::span<const WarVKLiveLinkLight> current, bool full) {
    std::vector<WarVKLiveLinkEntry> entries;
    const auto find = [](std::span<const WarVKLiveLinkLight> lights, const std::string& id) {
        return std::find_if(lights.begin(), lights.end(), [&id](const WarVKLiveLinkLight& light) { return light.id == id; });
    };
    if (!full)
        for (const auto& old : previous)
            if (find(current, old.id) == current.end()) entries.push_back({old.id, old.destroy});
    for (const auto& light : current) {
        const auto before = full ? previous.end() : find(previous, light.id);
        if (before == previous.end()) {
            entries.push_back({light.id, light.create});
            if (light.castsShadow) entries.push_back({light.id, light.shadow.With(light.id)});
            continue;
        }
        for (const auto member : {&WarVKLiveLinkLight::position, &WarVKLiveLinkLight::color, &WarVKLiveLinkLight::radius})
            if (light.*member != (*before).*member) entries.push_back({light.id, light.*member});
        if (light.castsShadow != before->castsShadow) entries.push_back({light.id, light.shadow.With(light.id)});
    }
    return entries;
}

namespace {
Result<WarVKLiveLinkMapState> CommandsFailure(std::string message) {
    return Result<WarVKLiveLinkMapState>::Failure(std::string(kSubsystem), "WARVK_LIVELINK_COMMANDS", "WarVK 包给的联动命令读不懂：" + std::move(message));
}
bool CommandText(const nlohmann::json& value) {
    if (!value.is_string()) return false;
    const auto& text = value.get_ref<const std::string&>();
    return !text.empty() && text.size() <= 4096 && text.find_first_of(std::string_view("\r\n\0", 3)) == std::string::npos;
}
std::optional<WarVKLiveLinkObjectCommand> ObjectCommand(const nlohmann::json& value) {
    if (!value.is_object() || !value.contains("head") || !value.contains("tail") || !CommandText(value["head"]) || !value["tail"].is_string())
        return std::nullopt;
    return WarVKLiveLinkObjectCommand{value["head"].get<std::string>(), value["tail"].get<std::string>()};
}
// 空的 Lua 表交过来是 {}。
bool EmptyOrArray(const nlohmann::json& value) { return value.is_array() || (value.is_object() && value.empty()); }
} // namespace

Result<WarVKLiveLinkMapState> ParseWarVKLiveLinkMapState(std::string_view json) {
    const auto root = nlohmann::json::parse(json.begin(), json.end(), nullptr, false);
    if (root.is_discarded() || !root.is_object()) return CommandsFailure("结果不是对象。");
    WarVKLiveLinkMapState state;
    if (const auto found = root.find("settings"); found != root.end()) {
        if (!EmptyOrArray(*found)) return CommandsFailure("settings 不是数组。");
        if (found->is_array())
            for (const auto& item : *found) {
                if (!CommandText(item)) return CommandsFailure("settings 里有空的或带换行的命令。");
                state.settings.push_back(item.get<std::string>());
            }
    }
    if (const auto found = root.find("lights"); found != root.end()) {
        if (!EmptyOrArray(*found)) return CommandsFailure("lights 不是数组。");
        if (found->is_array())
            for (const auto& item : *found) {
                if (!item.is_object()) return CommandsFailure("lights 里有不是对象的项。");
                WarVKLiveLinkLight light;
                for (const auto& [key, target] : {std::pair{"id", &light.id}, std::pair{"create", &light.create},
                         std::pair{"position", &light.position}, std::pair{"color", &light.color}, std::pair{"radius", &light.radius},
                         std::pair{"destroy", &light.destroy}}) {
                    const auto field = item.find(key);
                    if (field == item.end() || !CommandText(*field)) return CommandsFailure(std::string("点光缺少 ") + key + "。");
                    *target = field->get<std::string>();
                }
                const auto casts = item.find("castsShadow");
                const auto shadow = item.find("shadow");
                if (casts == item.end() || !casts->is_boolean() || shadow == item.end() || !ObjectCommand(*shadow))
                    return CommandsFailure("点光缺少 castsShadow 或 shadow。");
                light.castsShadow = casts->get<bool>();
                light.shadow = *ObjectCommand(*shadow);
                state.pointLights.push_back(std::move(light));
            }
    }
    if (const auto found = root.find("pointShadow"); found != root.end()) {
        auto command = ObjectCommand(*found);
        if (!command) return CommandsFailure("pointShadow 不是 {head, tail}。");
        state.pointShadow = std::move(*command);
    }
    return Result<WarVKLiveLinkMapState>::Success(std::move(state));
}

std::vector<std::string> WarVKInitCommandSequence(const WarVKLiveLinkMapState& state, std::uint64_t firstId) {
    std::vector<std::string> commands = state.settings;
    auto id = firstId;
    for (const auto& light : state.pointLights) {
        commands.push_back(light.create);
        const auto warvkId = std::to_string(id);
        if (state.pointShadow && id == firstId) commands.push_back(state.pointShadow->With(warvkId));
        if (light.castsShadow) commands.push_back(light.shadow.With(warvkId));
        ++id;
    }
    return commands;
}

std::vector<WarVKLiveLinkLight> LegacyWarVKLiveLinkLights(std::span<const MapData::WarVKPointLight> lights) {
    std::vector<WarVKLiveLinkLight> out;
    for (const auto& light : lights) {
        const auto shadow = MapData::WarVKPointLightShadowCommand(light.castsShadow);
        out.push_back({std::to_string(light.id), MapData::WarVKPointLightCreateCommand(light), MapData::WarVKPointLightPositionCommand(light),
            MapData::WarVKPointLightColorCommand(light), MapData::WarVKPointLightRadiusCommand(light),
            MapData::WarVKPointLightDestroyCommand(light.id), light.castsShadow, {shadow.head, shadow.tail}});
    }
    return out;
}

WarVKLiveLinkObjectCommand LegacyWarVKLiveLinkShadowConfig(const MapData::WarVKPointShadowConfig& config) {
    const auto command = MapData::WarVKPointShadowConfigCommand(config);
    return {command.head, command.tail};
}

Result<WarVKLiveLinkMapState> LegacyWarVKLiveLinkMapStateOf(const MapData::WarVKMapSettings& settings) {
    auto commands = MapData::WarVKInitCommands(settings);
    if (!commands.Succeeded() || !commands.value) return {std::nullopt, commands.diagnostics};
    WarVKLiveLinkMapState state{std::move(*commands.value), LegacyWarVKLiveLinkLights(settings.pointLights), std::nullopt, settings.pointShadow};
    if (settings.pointShadow) state.pointShadow = LegacyWarVKLiveLinkShadowConfig(*settings.pointShadow);
    return Result<WarVKLiveLinkMapState>::Success(std::move(state));
}

WarVKLiveLinkSettingsUpdate PlanWarVKLiveLinkUpdate(
    const WarVKLiveLinkMapState& previous, const WarVKLiveLinkMapState& current, bool full) {
    auto update = PlanWarVKLiveLinkSettingsUpdate(previous.settings, current.settings, full);
    if (!full && !update.reset && previous.pointShadow && !current.pointShadow) {
        // 没有命令能撤销点光阴影设置：与设置消失相同，复原后整份发送。
        update = PlanWarVKLiveLinkSettingsUpdate(previous.settings, current.settings, true);
        update.reset = true;
    }
    const bool whole = full || update.reset;
    auto objects = PlanWarVKLiveLinkPointLights(previous.pointLights, current.pointLights, whole);
    update.entries.insert(update.entries.end(), std::make_move_iterator(objects.begin()), std::make_move_iterator(objects.end()));
    if (current.pointShadow && !current.pointLights.empty()
        && (whole || previous.pointShadowConfig != current.pointShadowConfig || previous.pointShadow != current.pointShadow
            || previous.pointLights.empty())) {
        const auto& anchor = current.pointLights.front().id;
        update.entries.push_back({anchor, current.pointShadow->With(anchor)});
    }
    return update;
}

WarVKLiveLinkDayNightOverride WarVKLiveLinkDayNightOverrides(const WarVKLiveLinkMapState& sent,
    std::optional<bool> celestialMotionEnabled, std::optional<bool> timeColorGradingEnabled) {
    const auto sends = [&sent](std::string_view prefix) {
        return std::any_of(sent.settings.begin(), sent.settings.end(),
            [prefix](const std::string& command) { return command.starts_with(prefix); });
    };
    return {celestialMotionEnabled == true && sends(MapData::kWarVKSunDirectionCommand),
        timeColorGradingEnabled == true && sends(MapData::kWarVKSunColorCommand)};
}

struct WarVKLiveLinkClient::State {
    std::wstring pipeName;
    WarVKLiveLinkClientOptions options;
    OwnedHandle stopEvent, wakeEvent;
    std::thread worker;

    mutable std::mutex mutex;
    std::deque<Outgoing> outgoing;
    std::optional<WarVKLiveLinkCamera> pendingCamera;
    struct InFlightRequest {
        std::string type;
        std::vector<std::string> commands; // batch 发出的命令，回执按顺序对上
    };
    std::map<std::uint64_t, InFlightRequest> inFlight; // seq → 请求（不含镜头）
    std::map<std::uint64_t, bool> camerasInFlight;
    std::vector<WarVKLiveLinkEvent> events;
    std::uint64_t nextSeq = 1;
    std::int64_t mapEpoch = 0;
    std::uint32_t gamePid = 0;
    bool connected = false, welcomed = false, finished = false;

    void Emit(WarVKLiveLinkEvent event) {
        {
            std::lock_guard lock(mutex);
            events.push_back(std::move(event));
        }
        if (options.wake) options.wake();
    }
    void Wake() const { SetEvent(wakeEvent.value); }
    void Run();
};

WarVKLiveLinkClient::WarVKLiveLinkClient() : state_(std::make_shared<State>()) {}

WarVKLiveLinkClient::~WarVKLiveLinkClient() { Stop(); }

Result<std::unique_ptr<WarVKLiveLinkClient>> WarVKLiveLinkClient::Start(std::wstring pipeName, WarVKLiveLinkClientOptions options) {
    using Output = Result<std::unique_ptr<WarVKLiveLinkClient>>;
    if (pipeName.empty() || pipeName.find_first_of(L"\\/") != std::wstring::npos || pipeName.size() > 200)
        return Output::Failure(std::string(kSubsystem), "LIVELINK_PIPE_NAME", "联动管道名无效。");
    if (options.maxBatchesInFlight == 0 || options.maxCamerasInFlight == 0)
        return Output::Failure(std::string(kSubsystem), "LIVELINK_OPTIONS", "在途上限必须大于 0。");
    std::unique_ptr<WarVKLiveLinkClient> client(new WarVKLiveLinkClient());
    auto& state = *client->state_;
    state.pipeName = std::move(pipeName);
    state.options = std::move(options);
    state.stopEvent.Reset(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    state.wakeEvent.Reset(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    if (!state.stopEvent.Valid() || !state.wakeEvent.Valid())
        return Output::Failure(std::string(kSubsystem), "LIVELINK_EVENT_CREATE", "无法创建联动线程的同步事件。");
    try {
        state.worker = std::thread([shared = client->state_] { shared->Run(); });
    } catch (const std::exception&) {
        return Output::Failure(std::string(kSubsystem), "LIVELINK_THREAD_START", "无法启动联动线程。");
    }
    return Output::Success(std::move(client));
}

void WarVKLiveLinkClient::Stop() {
    if (!state_) return;
    SetEvent(state_->stopEvent.value);
    if (state_->worker.joinable()) state_->worker.join();
}

Status WarVKLiveLinkClient::Post(std::span<const WarVKLiveLinkEntry> entries) {
    for (const auto& entry : entries) {
        auto valid = ValidateWarVKLiveLinkEntry(entry);
        if (!valid.Succeeded()) return valid;
    }
    if (entries.empty()) return Status::Ok();
    {
        std::lock_guard lock(state_->mutex);
        if (state_->outgoing.empty() || !std::holds_alternative<std::vector<WarVKLiveLinkEntry>>(state_->outgoing.back()))
            state_->outgoing.emplace_back(std::vector<WarVKLiveLinkEntry>{});
        MergeWarVKLiveLinkEntries(std::get<std::vector<WarVKLiveLinkEntry>>(state_->outgoing.back()), entries);
    }
    state_->Wake();
    return Status::Ok();
}

void WarVKLiveLinkClient::PostCamera(const WarVKLiveLinkCamera& camera) {
    if (!CameraFinite(camera)) return;
    {
        std::lock_guard lock(state_->mutex);
        state_->pendingCamera = camera;
    }
    state_->Wake();
}

void WarVKLiveLinkClient::PostClock(bool hold, double hours) {
    if (!std::isfinite(hours)) return;
    {
        std::lock_guard lock(state_->mutex);
        // 拖动时间滑块时只留最后一次。
        if (!state_->outgoing.empty() && std::holds_alternative<ClockRequest>(state_->outgoing.back()))
            state_->outgoing.back() = ClockRequest{hold, hours};
        else state_->outgoing.emplace_back(ClockRequest{hold, hours});
    }
    state_->Wake();
}

void WarVKLiveLinkClient::PostReset() {
    {
        std::lock_guard lock(state_->mutex);
        // 复原撤掉联动建的一切，此前还没发出的命令不必再发。
        state_->outgoing.clear();
        state_->outgoing.emplace_back(ResetRequest{});
    }
    state_->Wake();
}

std::vector<WarVKLiveLinkEvent> WarVKLiveLinkClient::TakeEvents() {
    std::lock_guard lock(state_->mutex);
    return std::exchange(state_->events, {});
}

WarVKLiveLinkClientStatus WarVKLiveLinkClient::Snapshot() const {
    std::lock_guard lock(state_->mutex);
    WarVKLiveLinkClientStatus status;
    status.connected = state_->connected;
    status.welcomed = state_->welcomed;
    status.finished = state_->finished;
    status.mapEpoch = state_->mapEpoch;
    status.gamePid = state_->gamePid;
    for (const auto& item : state_->outgoing)
        if (const auto* batch = std::get_if<std::vector<WarVKLiveLinkEntry>>(&item)) status.pendingEntries += batch->size();
    status.batchesInFlight = state_->inFlight.size();
    status.camerasInFlight = state_->camerasInFlight.size();
    return status;
}

void WarVKLiveLinkClient::State::Run() {
    WarVKLiveLinkEvent ended;
    ended.kind = WarVKLiveLinkEventKind::Disconnected;
    const auto finish = [&](std::string message) {
        ended.message = std::move(message);
        {
            std::lock_guard lock(mutex);
            connected = false;
            finished = true;
            ended.mapEpoch = mapEpoch;
        }
        Emit(std::move(ended));
    };

    // 等游戏建管道。SQOS 只允许对端识别本进程身份，不能冒用。
    const std::wstring path = L"\\\\.\\pipe\\" + pipeName;
    OwnedHandle pipe;
    const auto deadline = std::chrono::steady_clock::now() + options.connectTimeout;
    for (;;) {
        if (WaitForSingleObject(stopEvent.value, 0) == WAIT_OBJECT_0) return finish("联动已停止。");
        pipe.Reset(CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING,
            FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION, nullptr));
        if (pipe.Valid()) break;
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PIPE_BUSY)
            return finish("无法连接游戏的联动管道（Windows 错误 " + std::to_string(error) + "）。");
        if (std::chrono::steady_clock::now() >= deadline) return finish("等游戏建联动管道超时：游戏没有打开联动（WarVK 未启用或版本不支持）。");
        if (error == ERROR_PIPE_BUSY) WaitNamedPipeW(path.c_str(), 100);
        else WaitForSingleObject(stopEvent.value, 100);
    }
    ULONG serverPid = 0;
    GetNamedPipeServerProcessId(pipe.value, &serverPid);
    {
        std::lock_guard lock(mutex);
        connected = true;
    }

    OwnedHandle readEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr)), writeEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!readEvent.Valid() || !writeEvent.Valid()) return finish("无法创建联动读写事件。");
    std::string failure;
    // 同步写：等写完或停止。管道缓冲满时不阻塞界面线程，只阻塞本线程。
    const auto write = [&](const Json& message) {
        auto frame = EncodeWarVKLiveLinkFrame(message.dump(-1, ' ', false, Json::error_handler_t::replace));
        if (!frame.Succeeded()) { failure = frame.diagnostics.front().message; return false; }
        OVERLAPPED overlapped{};
        overlapped.hEvent = writeEvent.value;
        DWORD written = 0;
        if (!WriteFile(pipe.value, frame.value->data(), static_cast<DWORD>(frame.value->size()), nullptr, &overlapped)) {
            if (GetLastError() != ERROR_IO_PENDING) { failure = "联动管道写入失败（Windows 错误 " + std::to_string(GetLastError()) + "）。"; return false; }
            const HANDLE waits[] = {writeEvent.value, stopEvent.value};
            if (WaitForMultipleObjects(2, waits, FALSE, INFINITE) != WAIT_OBJECT_0) {
                CancelIoEx(pipe.value, &overlapped);
                GetOverlappedResult(pipe.value, &overlapped, &written, TRUE);
                failure = "联动已停止。";
                return false;
            }
        }
        if (!GetOverlappedResult(pipe.value, &overlapped, &written, TRUE) || written != frame.value->size()) {
            failure = "联动管道写入不完整。";
            return false;
        }
        return true;
    };

    // 收到 welcome 后，按在途上限发出待发区；超过 256 条的批次拆开发。
    const auto flush = [&] {
        for (;;) {
            Json message;
            {
                std::lock_guard lock(mutex);
                if (!welcomed) return true;
                if (!outgoing.empty() && inFlight.size() < options.maxBatchesInFlight) {
                    const auto seq = nextSeq++;
                    auto& item = outgoing.front();
                    if (auto* batch = std::get_if<std::vector<WarVKLiveLinkEntry>>(&item)) {
                        Json entries = Json::array();
                        InFlightRequest request{"batch", {}};
                        const auto count = (std::min)(batch->size(), kWarVKLiveLinkBatchMaxEntries);
                        for (std::size_t i = 0; i < count; ++i) {
                            Json entry{{"command", (*batch)[i].command}};
                            if (!(*batch)[i].id.empty()) entry["id"] = (*batch)[i].id;
                            entries.push_back(std::move(entry));
                            request.commands.push_back((*batch)[i].command);
                        }
                        message = Json{{"type", "batch"}, {"seq", seq}, {"mapEpoch", mapEpoch}, {"entries", std::move(entries)}};
                        batch->erase(batch->begin(), batch->begin() + static_cast<std::ptrdiff_t>(count));
                        if (batch->empty()) outgoing.pop_front();
                        inFlight.emplace(seq, std::move(request));
                    } else if (const auto* clock = std::get_if<ClockRequest>(&item)) {
                        message = Json{{"type", "clock"}, {"seq", seq}, {"mapEpoch", mapEpoch}, {"hold", clock->hold}, {"hours", clock->hours}};
                        outgoing.pop_front();
                        inFlight.emplace(seq, InFlightRequest{"clock", {}});
                    } else {
                        message = Json{{"type", "reset"}, {"seq", seq}, {"mapEpoch", mapEpoch}};
                        outgoing.pop_front();
                        inFlight.emplace(seq, InFlightRequest{"reset", {}});
                    }
                } else if (pendingCamera && camerasInFlight.size() < options.maxCamerasInFlight) {
                    const auto seq = nextSeq++;
                    message = CameraJson(*pendingCamera);
                    message["type"] = "camera";
                    message["seq"] = seq;
                    message["mapEpoch"] = mapEpoch;
                    pendingCamera.reset();
                    camerasInFlight.emplace(seq, true);
                } else {
                    return true;
                }
            }
            if (!write(message)) return false;
        }
    };

    const auto handle = [&](const std::string& text) {
        const Json message = Json::parse(text, nullptr, false);
        if (message.is_discarded() || !message.is_object() || !message.contains("type") || !message["type"].is_string()) {
            failure = "收到无法解析的联动消息。";
            return false;
        }
        const auto type = message["type"].get<std::string>();
        WarVKLiveLinkEvent event;
        event.celestialMotionEnabled = Boolean(message, "celestialMotionEnabled");
        event.timeColorGradingEnabled = Boolean(message, "timeColorGradingEnabled");
        if (type == "welcome" || type == "epoch") {
            const auto epoch = message.find("mapEpoch");
            if (epoch == message.end() || !epoch->is_number_integer()) { failure = "联动消息缺少地图代数。"; return false; }
            event.mapEpoch = epoch->get<std::int64_t>();
            event.width = static_cast<int>(Number(message, "width").value_or(0));
            event.height = static_cast<int>(Number(message, "height").value_or(0));
            if (type == "welcome") {
                const auto version = message.find("version");
                if (version == message.end() || !version->is_number_integer() || version->get<int>() != kWarVKLiveLinkProtocolVersion) {
                    failure = "游戏的联动协议版本与编辑器不符。";
                    return false;
                }
                event.gamePid = static_cast<std::uint32_t>(Number(message, "gamePid").value_or(0));
                if (event.gamePid == 0 || event.gamePid != serverPid) {
                    failure = "联动管道的对端进程与 welcome 报告的游戏进程不符。";
                    return false;
                }
                event.kind = WarVKLiveLinkEventKind::Welcome;
            } else {
                event.kind = WarVKLiveLinkEventKind::Epoch;
            }
            {
                std::lock_guard lock(mutex);
                mapEpoch = event.mapEpoch;
                if (type == "welcome") {
                    // 握手前入队的命令随后发出。
                    welcomed = true;
                    gamePid = event.gamePid;
                } else {
                    if (!welcomed) { failure = "握手前收到地图代数变化。"; return false; }
                    // 旧代数的待发与在途全部作废，由拥有者整份重发。
                    outgoing.clear();
                    inFlight.clear();
                    camerasInFlight.clear();
                }
            }
            Emit(std::move(event));
            return true;
        }
        if (type == "ack") {
            event.kind = WarVKLiveLinkEventKind::Ack;
            const auto seq = message.find("seq");
            if (seq == message.end() || !seq->is_number_unsigned()) { failure = "回执缺少序号。"; return false; }
            event.seq = seq->get<std::uint64_t>();
            if (const auto epoch = message.find("mapEpoch"); epoch != message.end() && epoch->is_number_integer())
                event.mapEpoch = epoch->get<std::int64_t>();
            if (const auto results = message.find("results"); results != message.end() && results->is_array()) {
                for (const auto& row : *results) {
                    if (!row.is_object()) continue;
                    WarVKLiveLinkResult result;
                    result.ok = Boolean(row, "ok").value_or(false);
                    if (const auto id = row.find("id"); id != row.end() && id->is_string()) result.id = id->get<std::string>();
                    if (const auto error = row.find("error"); error != row.end() && error->is_string()) result.error = error->get<std::string>();
                    if (const auto id = row.find("warvkId"); id != row.end() && id->is_number_integer()) result.warvkId = id->get<std::int64_t>();
                    result.coalesced = Boolean(row, "coalesced").value_or(false);
                    if (const auto clamped = row.find("clamped"); clamped != row.end() && clamped->is_array())
                        for (const auto& name : *clamped) if (name.is_string()) result.clamped.push_back(name.get<std::string>());
                    event.results.push_back(std::move(result));
                }
            }
            {
                std::lock_guard lock(mutex);
                if (const auto found = inFlight.find(event.seq); found != inFlight.end()) {
                    event.messageType = found->second.type;
                    const auto& commands = found->second.commands;
                    for (std::size_t i = 0; i < event.results.size() && i < commands.size(); ++i) event.results[i].command = commands[i];
                    inFlight.erase(found);
                } else if (camerasInFlight.erase(event.seq)) {
                    event.messageType = "camera";
                }
            }
            Emit(std::move(event));
            return true;
        }
        if (type == "cameraState") {
            WarVKLiveLinkCameraState state;
            auto& camera = state.camera;
            for (const auto& [key, target] : std::initializer_list<std::pair<const char*, double*>>{
                     {"targetX", &camera.targetX}, {"targetY", &camera.targetY}, {"zOffset", &camera.zOffset},
                     {"rotation", &camera.rotation}, {"angleOfAttack", &camera.angleOfAttack},
                     {"targetDistance", &camera.targetDistance}, {"roll", &camera.roll}, {"fieldOfView", &camera.fieldOfView},
                     {"farZ", &camera.farZ}, {"nearZ", &camera.nearZ}, {"aspect", &camera.aspect}, {"targetZ", &state.targetZ}})
                if (const auto value = Number(message, key)) *target = *value;
            state.width = static_cast<int>(Number(message, "width").value_or(0));
            state.height = static_cast<int>(Number(message, "height").value_or(0));
            if (!Numbers(message, "view", state.view) || !Numbers(message, "projection", state.projection)) {
                failure = "镜头状态缺少 view 或 projection 矩阵。";
                return false;
            }
            (void)Numbers(message, "viewport", state.viewport);
            event.kind = WarVKLiveLinkEventKind::CameraState;
            {
                std::lock_guard lock(mutex);
                event.mapEpoch = mapEpoch;
            }
            event.cameraState = state;
            Emit(std::move(event));
            return true;
        }
        return true; // 以后新增的消息类型：忽略，保持连接。
    };

    if (!write(Json{{"type", "hello"}, {"version", kWarVKLiveLinkProtocolVersion}}))
        return finish(failure);
    WarVKLiveLinkFrameReader reader;
    std::vector<std::byte> buffer(64 * 1024);
    OVERLAPPED readOverlapped{};
    readOverlapped.hEvent = readEvent.value;
    bool reading = false;
    for (;;) {
        if (!reading) {
            ResetEvent(readEvent.value);
            if (!ReadFile(pipe.value, buffer.data(), static_cast<DWORD>(buffer.size()), nullptr, &readOverlapped)
                && GetLastError() != ERROR_IO_PENDING) {
                const DWORD error = GetLastError();
                failure = error == ERROR_BROKEN_PIPE ? "游戏关闭了联动管道。" : "联动管道读取失败（Windows 错误 " + std::to_string(error) + "）。";
                break;
            }
            reading = true;
        }
        const HANDLE waits[] = {stopEvent.value, readEvent.value, wakeEvent.value};
        const DWORD signaled = WaitForMultipleObjects(3, waits, FALSE, INFINITE);
        if (signaled == WAIT_OBJECT_0) { failure = "联动已停止。"; break; }
        if (signaled == WAIT_OBJECT_0 + 1) {
            DWORD received = 0;
            reading = false;
            if (!GetOverlappedResult(pipe.value, &readOverlapped, &received, FALSE)) {
                const DWORD error = GetLastError();
                if (error != ERROR_MORE_DATA) {
                    failure = error == ERROR_BROKEN_PIPE ? "游戏关闭了联动管道。" : "联动管道读取失败（Windows 错误 " + std::to_string(error) + "）。";
                    break;
                }
            }
            std::vector<std::string> frames;
            if (auto appended = reader.Append(std::span(buffer.data(), received), frames); !appended.Succeeded()) {
                failure = appended.diagnostics.front().message;
                break;
            }
            bool ok = true;
            for (const auto& frame : frames) if (!(ok = handle(frame))) break;
            if (!ok) break;
        } else if (signaled != WAIT_OBJECT_0 + 2) {
            failure = "联动线程等待失败。";
            break;
        }
        if (!flush()) break;
    }
    if (reading) {
        DWORD ignored = 0;
        CancelIoEx(pipe.value, &readOverlapped);
        GetOverlappedResult(pipe.value, &readOverlapped, &ignored, TRUE);
    }
    pipe.Reset();
    finish(failure.empty() ? "联动已结束。" : failure);
}

} // namespace War3Map::Services
