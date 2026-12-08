#pragma once

#include <QString>

#include <optional>

class QLibrary;

namespace War3Map::Modules {

// 编辑器“选择显卡”设置：world/renderAdapter 保存跨重启稳定的显卡键（空 = 跟随系统），
// world/renderAdapterName 保存选择时的显卡名，卡不在时用它说明。
inline constexpr char kRenderAdapterSettingsKey[] = "world/renderAdapter";
inline constexpr char kRenderAdapterNameSettingsKey[] = "world/renderAdapterName";

struct RenderAdapterPreference {
    QString text; // 显卡键或名称片段；空表示跟随系统
    QString name; // 用于说明的显示名
};

// 命令行 --render-adapter：只对本进程生效并覆盖设置。值为显卡键、名称片段（如 Quadro）或 default。
void SetRenderAdapterOverride(const QString& text);
[[nodiscard]] RenderAdapterPreference ReadRenderAdapterPreference();
// 把当前偏好交给已加载的渲染插件，之后新建的渲染器按它建设备。
// 返回给界面的说明：所选显卡不可用或插件不支持选择时非空，此时使用系统默认显卡。
[[nodiscard]] QString ApplyRenderAdapterPreference(QLibrary& library);

// 编辑器“渲染后端”设置：world/renderBackend 为 d3d11（默认）或 vulkan。Vulkan 插件加载或初始化失败时
// 视口退回 D3D11 并在状态行说明原因；缩略图始终用 D3D11 离屏绘制。
inline constexpr char kRenderBackendSettingsKey[] = "world/renderBackend";
enum class RenderBackend { D3D11, Vulkan };
// 设置值 d3d11 / vulkan（不区分大小写）；其他值返回空。
[[nodiscard]] std::optional<RenderBackend> ParseRenderBackend(const QString& text);
[[nodiscard]] QString RenderBackendKey(RenderBackend backend);         // d3d11 / vulkan
[[nodiscard]] QString RenderBackendDisplayName(RenderBackend backend); // D3D11 / Vulkan
// 把渲染后端载入 library：D3D11 是编辑器旁边的 war3-render-d3d11.dll；Vulkan 来自官方插件包 warvk 登记的
// renderBackends（完整路径、核对安装清单、LoadLibraryExW，见 Plugins::LoadInstalledPluginModule），之后由 library 管理卸载。
// 成功返回空，失败返回给状态行的原因。
[[nodiscard]] QString LoadRenderBackendLibrary(RenderBackend backend, QLibrary& library);
// 命令行 --render-backend：只对本进程生效并覆盖设置。
void SetRenderBackendOverride(RenderBackend backend);
// 设置缺失或值无效时为 D3D11。
[[nodiscard]] RenderBackend ReadRenderBackendPreference();
// 设置里选的是 Vulkan、这次却没有这个后端可用（这个版本没带，或者它所在的插件没启用）时，给状态行的一句说明；
// 能用、没选过、或者用了命令行覆盖时为空。视口照用 D3D11，但不悄悄换。
[[nodiscard]] QString RenderBackendPreferenceNotice();

} // namespace War3Map::Modules
