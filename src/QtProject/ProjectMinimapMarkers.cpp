#include "EditorProject.h"

#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/Services/TerrainMinimapMarkers.h"

#include <algorithm>
#include <array>

namespace War3Map::QtProject {
namespace {
Result<Services::MinimapMarkerEdits> Read(const MapArchiveSession& archive, const AssetState& assets) {
    const auto key = EditorProject::AssetKey(QString::fromLatin1(Services::kMinimapMarkerProvenance));
    const auto found = std::find_if(assets.imports.begin(), assets.imports.end(), [&](const auto& item) {
        return EditorProject::AssetKey(item.archivePath) == key;
    });
    if (found != assets.imports.end() && (!found->ownedPayload || found->ownedPayload->empty()))
        return Result<Services::MinimapMarkerEdits>::Failure("Minimap.MarkerEdits", "MINIMAP_MARKER_PROVENANCE",
            "图标编辑数据未冻结。");
    return Services::MinimapMarkerEdits::Read(archive, found == assets.imports.end() ?
        std::span<const std::byte>{} : std::span<const std::byte>(*found->ownedPayload));
}
// 图标的坐标按已保存的那张图算。尺寸或可玩范围改过还没保存时，它们和画面对不上。
bool GroundMoved(const MapArchiveSession& archive, const MapData::MapDataEditSession* edits) {
    if (!edits) return false;
    const std::array<std::string, 2> names{"war3map.w3e", "war3map.w3i"};
    const auto files = archive.CaptureExactMembers(names);
    if (!files.Succeeded() || !files.value || files.value->size() != names.size()) return false;
    if (const auto now = edits->Terrain(); now && files.value->front().present) {
        const auto saved = MapData::ParseMapTerrain(files.value->front().bytes);
        const auto before = saved.Succeeded() && saved.value ? saved.value->Snapshot() : nullptr;
        if (before && (before->header.width != now->header.width || before->header.height != now->header.height
                || before->header.offset != now->header.offset)) return true;
    }
    const auto snapshot = edits->SharedSnapshot();
    if (const auto& now = snapshot->Settings(); now && files.value->back().present) {
        const auto before = MapData::MapSettings::Parse(files.value->back().bytes);
        constexpr std::uint32_t kUsesMargins = 0x400;
        if (before.Succeeded() && before.value && (before.value->cameraMargins != now->cameraMargins
                || before.value->cameraBounds != now->cameraBounds
                || (before.value->flags & kUsesMargins) != (now->flags & kUsesMargins))) return true;
    }
    return false;
}
}

Result<Services::MinimapMarkerView> EditorProject::QueryMinimapMarkers() const {
    if (!archiveSession_ || sourceChangeSuspected_ || sourceChangeConfirmed_)
        return Result<Services::MinimapMarkerView>::Failure("Minimap.MarkerEdits", "MINIMAP_MARKER_STALE",
            "地图未打开或已变化，请重新打开。");
    if (GroundMoved(*archiveSession_, mapEdits_.get()))
        return Result<Services::MinimapMarkerView>::Failure("Minimap.MarkerEdits", "MINIMAP_MARKER_UNSAVED_GROUND",
            "地图尺寸或可玩范围改过，先保存一次，再编辑小地图图标。");
    auto state = Read(*archiveSession_, CaptureAssets());
    if (!state.Succeeded() || !state.value) return {{}, std::move(state.diagnostics)};
    return state.value->View();
}

Status EditorProject::EditMinimapMarkers(std::string_view revision, std::span<const Services::MinimapMarkerEdit> edits) {
    if (savingMap_)
        return Status::Failure("Minimap.MarkerEdits", "MINIMAP_MARKER_BUSY", "地图正在保存。");
    if (!archiveSession_ || sourceChangeSuspected_ || sourceChangeConfirmed_)
        return Status::Failure("Minimap.MarkerEdits", "MINIMAP_MARKER_STALE", "地图未打开或已变化，请重新打开。");
    if (GroundMoved(*archiveSession_, mapEdits_.get()))
        return Status::Failure("Minimap.MarkerEdits", "MINIMAP_MARKER_UNSAVED_GROUND",
            "地图尺寸或可玩范围改过，先保存一次，再编辑小地图图标。");
    auto state = Read(*archiveSession_, CaptureAssets());
    if (!state.Succeeded() || !state.value) return {std::move(state.diagnostics)};
    std::shared_ptr<const Services::TerrainMinimapMarkers> generated;
    if (std::ranges::any_of(edits, [](const auto& edit) { return edit.operation == Services::MinimapMarkerOperation::Reset; })) {
        auto made = Services::TerrainMinimapMarkers::Capture(*archiveSession_, war3GameRoot_);
        if (!made.Succeeded() || !made.value) {
            auto failed = Status::Failure("Minimap.MarkerEdits", "MINIMAP_MARKER_RESET",
                "算不出自动图标，现有的没有动。原因在问题列表里。");
            failed.diagnostics.insert(failed.diagnostics.end(), made.diagnostics.begin(), made.diagnostics.end());
            return failed;
        }
        generated = std::move(*made.value);
    }
    auto staged = state.value->Apply(revision, edits, generated ? std::span<const std::byte>(generated->Bytes())
        : std::span<const std::byte>{});
    if (!staged.Succeeded() || !staged.value) return {std::move(staged.diagnostics)};
    const auto import = QString::fromLatin1(Services::kMinimapMarkerProvenance);
    const auto key = AssetKey(import);
    const auto current = std::find_if(pendingImports_.begin(), pendingImports_.end(), [&](const auto& item) {
        return AssetKey(item.archivePath) == key;
    });
    if (current != pendingImports_.end() && current->ownedPayload && *current->ownedPayload == *staged.value)
        return Status::Ok();
    std::vector<ImportPayload> payloads{{import, std::make_shared<const std::vector<std::byte>>(std::move(*staged.value))}};
    const auto problem = AddImportPayloads(payloads, true, tr("编辑小地图图标"));
    return problem.isEmpty() ? Status::Ok() :
        Status::Failure("Minimap.MarkerEdits", "MINIMAP_MARKER_PUBLISH", problem.toStdString());
}
} // namespace War3Map::QtProject
