#pragma once
// 路径阻断器的占地格子：单独一层地面贴花（不投影、混合、不写深度、编辑器深度偏移）。每格按阻断器自己的路径贴图
// 上色、贴着地形（四角最高再抬 2，见 Render::CreatePathingSlabAsset）。阻断器、显隐或地形变了由世界页整层重建；
// 主场景换代或渲染器重启后按父场景身份重新提交。
#include "War3MapCore/Render/ModelAnimation.h"
#include "War3MapCore/Render/WorldModelScene.h"

#include <QObject>
#include <QPointer>
#include <QTimer>

#include <memory>
#include <vector>

namespace War3Map::Modules {
class WorldViewport;

class WorldPathingSlabLayer final : public QObject {
public:
    explicit WorldPathingSlabLayer(WorldViewport* viewport, QObject* parent = nullptr);
    ~WorldPathingSlabLayer() override;
    // inputs 已按显隐筛好。和上次同一份地形、同样输入时不重建，返回 false；重建了（含清空）返回 true。
    bool Show(std::vector<Render::PathingSlabInput> inputs, std::shared_ptr<const MapData::TerrainGridSnapshot> terrain,
        Render::AnimationSession session);
    void RebindParent();
    void Clear();
    [[nodiscard]] std::size_t Cells() const noexcept { return cells_; }
    [[nodiscard]] std::size_t OmittedOffTerrain() const noexcept { return omittedOffTerrain_; }
    [[nodiscard]] bool Submitted() const noexcept { return submitted_; }
    [[nodiscard]] const Status& LastStatus() const noexcept { return status_; }
private:
    void Submit();
    static constexpr std::uint64_t LayerId = 0x50415448534c4142ull; // "PATHSLAB"
    QPointer<WorldViewport> viewport_;
    QTimer timer_;
    std::vector<Render::PathingSlabInput> inputs_;
    std::shared_ptr<const MapData::TerrainGridSnapshot> terrain_;
    std::shared_ptr<const Render::AnimatedModelScene> scene_;
    std::shared_ptr<const Render::AnimationFrame> frame_;
    std::size_t cells_ = 0, omittedOffTerrain_ = 0;
    std::uint64_t parentEpoch_ = 0, failedEpoch_ = 0;
    bool submitted_ = false;
    Status status_;
};

} // namespace War3Map::Modules
