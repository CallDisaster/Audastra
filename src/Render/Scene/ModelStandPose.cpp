#include "War3MapCore/Render/ModelStandPose.h"
#include "War3MapCore/Render/ModelAnimation.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace War3Map::Render {

void PoseModelAtSequenceStart(MdxModel& model, std::size_t sequence, const std::optional<MdxPoseCamera>& camera) {
    if (sequence >= model.sequences.size()) return;
    std::vector<std::vector<std::array<float, 3>>> posed(model.geosets.size());
    for (std::size_t i = 0; i < posed.size(); ++i) {
        auto& geoset = model.geosets[i];
        if (geoset.animation) {
            const auto alpha = SampleMdxGeosetAlpha(model, {i, sequence, 0, 0});
            if (alpha.Succeeded() && alpha.value) geoset.visibleInStand = *alpha.value > 0;
        }
        if (!geoset.visibleInStand || geoset.indices.empty()) continue;
        const MdxRigidSkinRequest request{i, sequence, 0, 0, camera};
        auto sampled = model.rigidStaticPreviewSource ? SampleMdxRigidStaticPreviewGeoset(model, request)
            : SampleMdxRigidSkinnedGeoset(model, request);
        if (sampled.Succeeded() && sampled.value) posed[i] = std::move(sampled.value->positions);
    }
    for (std::size_t i = 0; i < posed.size(); ++i)
        if (posed[i].size() == model.geosets[i].positions.size() && !posed[i].empty()) model.geosets[i].positions = std::move(posed[i]);
}

bool HasCameraFacingNodes(const MdxModel& model) {
    const auto faces = [](const auto& node) { return (node.flags & 0x78u) != 0; };
    return std::any_of(model.bones.begin(), model.bones.end(), faces) || std::any_of(model.helpers.begin(), model.helpers.end(), faces);
}

int PoseModelForStand(MdxModel& model) {
    if (model.sequences.empty()) return -1;
    const std::size_t sequence = FindAnimationSequence(model.sequences, "Stand", {}).value_or(0);
    PoseModelAtSequenceStart(model, sequence);
    return static_cast<int>(sequence);
}

} // namespace War3Map::Render
