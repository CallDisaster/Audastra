#pragma once
#include "War3MapCore/Types.h"
#include "War3MapCore/RenderPluginV2.h"
#include "War3MapCore/RenderPluginModelLayers.h"
#include <algorithm>
#include <cstddef>
#include <vector>

namespace War3Map::Render {
// 插件是否接受材质层的“不投影”位（WAR3_RENDER_MODEL_NO_SHADOW_CAST，核心 0.1.30）。
// 旧插件没有这个能力，收到这一位会把整份场景当未知位拒绝，所以提交前必须先查。
[[nodiscard]] inline bool ModelNoShadowCastSupported(const War3RenderPluginApiV2* api, War3RendererHandle handle) noexcept {
    std::uint32_t flags = 0;
    return api && handle && api->apiVersion == WAR3_RENDER_PLUGIN_API_V2
        && api->structSize >= offsetof(War3RenderPluginApiV2, getModelLayerCapabilities) + sizeof(api->getModelLayerCapabilities)
        && api->getModelLayerCapabilities && api->getModelLayerCapabilities(handle, &flags) == 0
        && (flags & WAR3_RENDER_MODEL_LAYER_CAP_NO_SHADOW_CAST) != 0;
}

// 按插件能力准备要提交的层表。插件支持、或没有层带这一位时原样使用；否则提交去掉这一位的副本，
// 并给出警告：编辑器辅助模型（阻断器点击方块、坏模型占位）在 WarVK 光照下会投影。
// 警告每个渲染器只给一次：warned 由调用方按渲染器保存（换渲染器时随调用方对象重建或清零），已给过就只去位不再警告。
// 副本由本对象持有，必须活到插件调用返回。
class ModelShadowCastLayers {
public:
    [[nodiscard]] const War3RenderModelLayerV2* Prepare(const War3RenderModelLayerV2* layers, std::size_t count, bool supported,
        bool& warned) {
        if (supported || !layers || !count || std::none_of(layers, layers + count, [](const War3RenderModelLayerV2& layer) {
                return (layer.flags & WAR3_RENDER_MODEL_NO_SHADOW_CAST) != 0;
            })) return layers;
        stripped_.assign(layers, layers + count);
        for (auto& layer : stripped_) layer.flags &= ~WAR3_RENDER_MODEL_NO_SHADOW_CAST;
        if (warned) return stripped_.data();
        warned = true;
        warning_ = {{{DiagnosticSeverity::Warning, "Render.Model", "MODEL_NO_SHADOW_CAST_UNSUPPORTED",
            "当前渲染插件不认“不投影”标记，编辑器辅助模型（阻断器点击方块、坏模型占位）开着 WarVK 光照时会投出影子；请更新渲染插件。",
            std::nullopt}}};
        return stripped_.data();
    }
    [[nodiscard]] const Status& Warning() const noexcept { return warning_; }
    // 把警告并进另一个状态的诊断里（不改变成败）。
    void AppendTo(Status& status) const {
        status.diagnostics.insert(status.diagnostics.end(), warning_.diagnostics.begin(), warning_.diagnostics.end());
    }
private:
    std::vector<War3RenderModelLayerV2> stripped_;
    Status warning_;
};
} // namespace War3Map::Render
