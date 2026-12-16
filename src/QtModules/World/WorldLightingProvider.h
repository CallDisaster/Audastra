#pragma once
// 世界页一侧的 world.lighting 宿主（平台设计 §11.3，接口 AudastraLightingV1.h）：载入官方插件包登记的提供者 DLL，
// 实现 AudastraHostV1，按镜头和地图状态调 evaluate，把结果交回世界页。
// - 只在界面线程上用。evaluate 里只读：stateSet 返回非 0、notify 丢弃，各写一条日志（同一条只写一次）。
// - 返回值不为 0：这一帧用默认光照，调用方提示一次。evaluate 里崩溃（访问违例等）由 SEH 接住：本进程不再调用这个
//   提供者，世界页改用默认光照，不停用插件；下次启动照常载入。
// - 输出由这里预填（environment = baseEnvironment，阴影/地表光是默认值），提供者只改它认识的字段。

#include "War3MapCore/Plugins/AudastraLightingV1.h"
#include "War3MapCore/Render/DayNightLighting.h"
#include "War3MapCore/Types.h"

#include <array>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace War3Map::Plugins { struct InstalledPluginPackage; }

namespace War3Map::Modules {

// 提供者经 host 查的宿主数据。各项可为空（相应的 host 函数返回“没有”）。
struct WorldLightingHostData {
    // 本插件设置的 JSON 文字；没有这个键为空。世界页按自己当前的值回答（探针在本进程改过的也算）。
    std::function<std::optional<std::string>(std::string_view key)> readSetting;
    // 自有成员当前的字节：没有这个成员为空；读不了时 second 为 false。
    std::function<std::pair<std::optional<std::vector<std::byte>>, bool>(std::string_view member)> readOwnedMember;
    // 地形视线求交：命中时给交点高度。
    std::function<std::optional<float>(const std::array<double, 3>& origin, const std::array<double, 3>& direction, float maxDistance)>
        raycastTerrain;
    // 地图在这一时刻的单位光、地形光（没有 DNC 时为空）。
    std::function<std::pair<std::optional<Render::SceneLight>, std::optional<Render::SceneLight>>(float hours)> sampleDayNight;
    // 右下角通知（来源 plugin:<id>）。
    std::function<void(int level, const std::string& title, const std::string& text)> notify;
    // 崩溃标记的目录（插件账本旁）：lighting-<插件 id>-<PID>.marker，16 字节：第 0 字节是状态，第 8–15 字节是进程创建时间。
    // 每次调 create/evaluate/destroy 前把状态改成 1、返回后改成 0（映射内存，只改一个字节，不 flush）。
    // Load 时发现已结束的进程留下的 1（崩在提供者里，SEH 接不住的那种：__fastfail、堆损坏），删掉标记，本次运行不再载入它，
    // 重启编辑器后再试。“已结束”按 PID 加创建时间判断（PID 会被复用）。已结束进程留下的 0 顺手删掉；正常销毁时删自己的。
    // 连续两次运行都崩在里面（lighting-<插件 id>.crashes 记次数和 DLL 的 SHA-256）就一直跳过，直到 DLL 换了（装了新版）。
    // 用过提供者又正常结束的运行把次数清零。空则不做。
    std::filesystem::path crashMarkerDirectory;
};

struct WorldLightingResult {
    std::uint32_t validMask = 0;
    War3RenderEnvironmentV2 environment{};
    War3RenderSunShadowsV2 sunShadows{};
    War3RenderTerrainLightV2 terrainLight{};
    std::optional<War3RenderPointLightsV2> pointLights;
    float minNearClip = 0;
    std::vector<Diagnostic> diagnostics; // 这一次 addDiagnostic 报的（码已核对前缀）
};

class WorldLightingProvider {
public:
    // 载入包登记的第一个提供者。DLL 按安装清单核对后载入（Plugins::LoadInstalledPluginModule），之后不卸载。
    [[nodiscard]] static std::unique_ptr<WorldLightingProvider> Load(const Plugins::InstalledPluginPackage& package,
        WorldLightingHostData host, std::string& error);
    // 测试用：直接给函数表（不经 DLL）。
    [[nodiscard]] static std::unique_ptr<WorldLightingProvider> FromTable(std::string pluginId, const AudastraLightingProviderV1* table,
        WorldLightingHostData host, std::string& error);
    ~WorldLightingProvider();
    WorldLightingProvider(const WorldLightingProvider&) = delete;
    WorldLightingProvider& operator=(const WorldLightingProvider&) = delete;

    // 0 成功；提供者返回的非 0 原样返回；崩溃返回 kCrashed，之后每次都返回 kCrashed。
    static constexpr int kCrashed = -0x7fffffff;
    int Evaluate(const AudastraLightingInputV1& input, WorldLightingResult& result);
    [[nodiscard]] bool Crashed() const noexcept { return crashed_; }
    [[nodiscard]] unsigned long CrashCode() const noexcept { return crashCode_; }
    [[nodiscard]] const std::string& PluginId() const noexcept { return pluginId_; }
    [[nodiscard]] const std::string& ProviderId() const noexcept { return providerId_; }
    // 上次运行崩在这个插件的提供者里（留下的崩溃标记）时返回 true，并删掉那些标记。Load 先调它。
    [[nodiscard]] static bool TakeCrashMarkers(const std::filesystem::path& directory, std::string_view pluginId);
    // 测试用：模拟重启编辑器（清掉“本次运行不再载入”的记录）。
    static void ForgetRunSkipsForTesting();

private:
    WorldLightingProvider() = default;
    bool Create(std::string& error);
    void LogOnce(int level, const std::string& text);
    void SetMarker(bool inside);

    static void Log(void* context, int level, const char* text);
    static void Notify(void* context, int level, const char* title, const char* text);
    static std::size_t ReadSetting(void* context, const char* key, char* buffer, std::size_t size);
    static std::size_t StateGet(void* context, const char* key, char* buffer, std::size_t size);
    static int StateSet(void* context, const char* key, const char* jsonValue);
    static std::uint64_t PluginRevisionOf(void* context);
    static std::size_t ReadOwnedMember(void* context, const char* member, void* buffer, std::size_t size);
    static int RaycastTerrain(void* context, const float origin[3], const float direction[3], float maxDistance, float* hitZ);
    static std::uint32_t SampleDayNight(void* context, float hours, AudastraSceneLightV1* unit, AudastraSceneLightV1* terrain);
    static void AddDiagnostic(void* context, int severity, const char* code, const char* text);

    std::string pluginId_, providerId_;
    void* module_ = nullptr;
    const AudastraLightingProviderV1* table_ = nullptr;
    void* self_ = nullptr;
    AudastraHostV1 host_{};
    WorldLightingHostData data_;
    bool evaluating_ = false;
    bool crashed_ = false;
    unsigned long crashCode_ = 0;
    std::vector<Diagnostic>* collecting_ = nullptr;
    std::vector<std::string> logged_; // 已写过的日志（去重）
    void* marker_ = nullptr;          // 崩溃标记文件的句柄（HANDLE），没有时为空
    void* markerMapping_ = nullptr;   // 文件映射（HANDLE）
    void* markerView_ = nullptr;      // 映射的 16 字节；SetMarker 只改第 0 字节
    std::filesystem::path markerPath_;
};

} // namespace War3Map::Modules
