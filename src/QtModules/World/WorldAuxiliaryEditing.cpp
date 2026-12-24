#include "WorldModule.h"
#include "WorldAuxiliaryDialog.h"
#include "WorldViewport.h"
#include "EditorProject.h"
#include "Modules/ModuleHost.h"
#include "ProjectAuxiliaryEdits.h"
#include "Widgets/ElidedLabel.h"
#include "War3MapCore/MapData/PlacementEditing.h"
#include "War3MapCore/Text/TextUtil.h"

#include <QAction>
#include <QLabel>
#include <QPushButton>
#include <algorithm>
#include <limits>
#include <unordered_set>

namespace War3Map::Modules {
namespace {
void Report(QtProject::EditorProject& project, QLabel* status, const std::vector<Diagnostic>& diagnostics) {
    project.AddDiagnostics(diagnostics);
    if (status) status->setText(QObject::tr("操作未完成：%1").arg(WorldDiagnosticText(diagnostics)));
}
std::string UniqueName(std::string_view base, const MapDocument& source, MapDataKind kind, bool copy) {
    if (base.size() > 4078) return {};
    std::unordered_set<std::string> symbols;
    if (kind == MapDataKind::Regions && source.Regions())
        for (const auto& entry : source.Regions()->entries) symbols.insert(Text::ObjectScriptName(entry.name));
    if (kind == MapDataKind::Cameras && source.Cameras())
        for (const auto& entry : source.Cameras()->entries) symbols.insert(Text::ObjectScriptName(entry.name));
    for (int suffix = 1; suffix <= 100000; ++suffix) {
        const auto name = std::string(base) + (copy ? "_copy" : "") + std::to_string(suffix);
        if (!symbols.contains(Text::ObjectScriptName(name))) return name;
    }
    return {};
}
Result<Services::AuxiliaryEditRequest> ExistingRequest(const MapDocument& source,
    const std::optional<MapData::RegionId>& region, const std::optional<MapData::CameraId>& camera) {
    using Output = Result<Services::AuxiliaryEditRequest>;
    Services::AuxiliaryEditRequest request;
    if (region && source.Regions() && region->index < source.Regions()->entries.size()
        && MapData::MakeRegionId(region->index, source.Regions()->entries[region->index]) == *region) {
        request.kind = MapDataKind::Regions; request.sourceIndex = region->index;
        request.record = source.Regions()->entries[region->index];
    } else if (camera && source.Cameras() && camera->index < source.Cameras()->entries.size()
        && MapData::MakeCameraId(camera->index, source.Cameras()->entries[camera->index]) == *camera) {
        request.kind = MapDataKind::Cameras; request.sourceIndex = camera->index;
        request.record = source.Cameras()->entries[camera->index];
    } else return Output::Failure("World", "AUX_SELECTION_STALE", "所选区域或镜头已变化，请重新选择。");
    const auto member = Services::AuxiliaryEditing::MemberIdentity(source, request.kind);
    const auto key = MapData::MapFieldRowKey(source, request.kind, request.sourceIndex);
    if (!member.Succeeded()) return {std::nullopt, member.diagnostics};
    if (!key.Succeeded()) return {std::nullopt, key.diagnostics};
    request.expectedMemberSha256 = *member.value; request.expectedRowKey = *key.value;
    return Output::Success(std::move(request));
}
// 新建区域、镜头共用的准备：绑定当前地图，取好不重复的名称和编号。位置由调用者填。准备不了时在状态栏说明原因。
struct NewAuxiliary {
    Services::AuxiliaryEditRequest request;
    QtProject::AuxiliaryEditBinding binding;
    std::shared_ptr<const MapDocument> source; // 复用会话缓存的快照，不整份复制
};
std::optional<NewAuxiliary> PrepareNew(QtProject::EditorProject& project, QLabel* status, MapDataKind kind) {
    auto binding = QtProject::CaptureAuxiliaryEditBinding(project);
    if (!binding.Succeeded()) { Report(project, status, binding.diagnostics); return std::nullopt; }
    NewAuxiliary prepared{{}, std::move(*binding.value), project.mapEdits_->SharedSnapshot()};
    const auto& source = *prepared.source;
    const auto member = Services::AuxiliaryEditing::MemberIdentity(source, kind);
    if (!member.Succeeded()) { Report(project, status, member.diagnostics); return std::nullopt; }
    auto& request = prepared.request;
    request.kind = kind; request.action = Services::AuxiliaryEditAction::Create; request.expectedMemberSha256 = *member.value;
    if (kind == MapDataKind::Regions) {
        const auto number = MapData::NextRegionNumber(source);
        if (!number) { if (status) status->setText(QObject::tr("区域创建编号已用尽")); return std::nullopt; }
        request.record = MapData::RegionRecord{0, 0, 0, 0, UniqueName("Region", source, kind, false), *number, {}, {}, {255, 128, 0, 255}};
    } else {
        MapData::CameraRecord camera{0, 0, 0, 90, 304, 1650, 0, 70, 5000, 100, UniqueName("Camera", source, kind, false), std::nullopt};
        if (source.Cameras() && !source.Cameras()->entries.empty())
            camera.nearClippingPlane = source.Cameras()->entries.front().nearClippingPlane;
        request.record = std::move(camera);
    }
    return prepared;
}
}

void WorldModule::SubmitAuxiliary(Services::AuxiliaryEditRequest request,
    const QtProject::AuxiliaryEditBinding& binding, const QString& label) {
    const auto result = QtProject::ApplyAuxiliaryEditWithResult(project_, binding, std::move(request), label);
    if (!result.Succeeded()) {
        Report(project_, selectionStatus_, result.diagnostics);
        return;
    }
    // 撤销栈和文档信号可能触发重入编辑；只恢复这个提交仍然拥有的选择身份。
    if (!QtProject::AuxiliaryEditBindingCurrent(project_, result.value->binding)) return;
    CaptureAuxiliary(*project_.mapEdits_->SharedSnapshot());
    std::optional<Services::WorldObjectId> selected;
    if (const auto* region = std::get_if<MapData::RegionId>(&result.value->object)) selected = *region;
    if (const auto* camera = std::get_if<MapData::CameraId>(&result.value->object)) selected = *camera;
    if (selected) (void)SelectObjects(std::span(&*selected, 1), Services::SelectionMode::Replace);
    else ClearSelection();
    RefreshOutliner(); UpdateOverlay(); UpdateSelectionText(); UpdateAuxiliaryActions();
}

void WorldModule::ShowAuxiliaryDialog(Services::AuxiliaryEditRequest request,
    const QtProject::AuxiliaryEditBinding& binding, const MapDocument& source) {
    WorldAuxiliaryRecord record;
    if (const auto* region = std::get_if<MapData::RegionRecord>(&request.record)) record = *region;
    else if (const auto* camera = std::get_if<MapData::CameraRecord>(&request.record)) record = *camera;
    else return;
    const bool creating = request.action == Services::AuxiliaryEditAction::Create;
    auto* dialog = new WorldAuxiliaryDialog(std::move(record), source, creating, page_);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    const auto selectionVersion = worldSelection_.Version();
    connect(dialog, &QDialog::accepted, this, [this, dialog, request = std::move(request), binding,
        selectionVersion, creating]() mutable {
        if (worldSelection_.Version() != selectionVersion) {
            if (selectionStatus_) selectionStatus_->setText(tr("选择或地图来源已变化，请重新打开属性。"));
            return;
        }
        const auto value = dialog->Record();
        if (!value.Succeeded()) {
            Report(project_, selectionStatus_, value.diagnostics);
            return;
        }
        std::visit([&](const auto& record) { request.record = record; }, *value.value);
        SubmitAuxiliary(std::move(request), binding, creating ? tr("新建区域或镜头") : tr("修改区域或镜头"));
    });
    dialog->open();
}

bool WorldModule::CanCreateAuxiliary(MapDataKind kind) {
    const auto title = kind == MapDataKind::Cameras ? tr("不能新建镜头") : tr("不能新建区域");
    const auto binding = QtProject::CaptureAuxiliaryEditBinding(project_);
    if (binding.Succeeded() && project_.triggerDocument_) return true;
    // 新名称要和触发器里用到的名称核对，触发器没读出来时共用服务会拒绝；原因用触发器页的那一句，里面写着怎么解决。
    const auto reason = !binding.Succeeded() ? WorldDiagnosticText(binding.diagnostics)
        : project_.triggerStatus_.isEmpty() ? tr("这张地图的触发器还没有读出来。") : project_.triggerStatus_;
    project_.AddDiagnostics(binding.diagnostics);
    if (selectionStatus_) selectionStatus_->setText(tr("%1：%2").arg(title, reason));
    if (host_ && binding.Succeeded()) {
        War3Map::Plugins::NotificationPost post;
        post.source = "world";
        post.key = "world.auxiliary.triggers";
        post.level = War3Map::Plugins::NotificationLevel::Warning;
        post.title = title.toStdString();
        post.text = tr("新名称要和触发器核对，触发器还没有读出来。%1").arg(reason).toStdString();
        host_->PostNotification(post);
    }
    return false;
}

void WorldModule::CreateAuxiliary(MapDataKind kind) {
    if (kind != MapDataKind::Regions && kind != MapDataKind::Cameras) return;
    if (!CanCreateAuxiliary(kind)) return;
    auto prepared = PrepareNew(project_, selectionStatus_, kind);
    if (!prepared) return;
    float x = 0, y = 0;
    if (viewport_ && viewport_->SelectedCoordinate()) {
        x = viewport_->SelectedCoordinate()->position[0]; y = viewport_->SelectedCoordinate()->position[1];
    }
    if (auto* region = std::get_if<MapData::RegionRecord>(&prepared->request.record)) {
        region->left = x - 128; region->bottom = y - 128; region->right = x + 128; region->top = y + 128;
    } else if (auto* camera = std::get_if<MapData::CameraRecord>(&prepared->request.record)) {
        camera->targetX = x; camera->targetY = y;
    }
    ShowAuxiliaryDialog(std::move(prepared->request), prepared->binding, *prepared->source);
}

void WorldModule::CreateRegion(const std::array<float, 4>& bounds) {
    auto prepared = PrepareNew(project_, selectionStatus_, MapDataKind::Regions);
    if (!prepared) return;
    auto& region = std::get<MapData::RegionRecord>(prepared->request.record);
    region.left = bounds[0]; region.bottom = bounds[1]; region.right = bounds[2]; region.top = bounds[3];
    const auto label = tr("新建区域 %1").arg(QString::fromStdString(region.name));
    SubmitAuxiliary(std::move(prepared->request), prepared->binding, label);
}

void WorldModule::EditSelectedAuxiliary() {
    if (!SelectionEditable()) return;
    const auto binding = QtProject::CaptureAuxiliaryEditBinding(project_);
    if (!binding.Succeeded()) { Report(project_, selectionStatus_, binding.diagnostics); return; }
    const auto sourceShared = project_.mapEdits_->SharedSnapshot(); // 复用会话缓存的快照，不整份复制。
    const auto& source = *sourceShared;
    auto request = ExistingRequest(source, selectedRegion_, selectedCamera_);
    if (!request.Succeeded()) { Report(project_, selectionStatus_, request.diagnostics); return; }
    ShowAuxiliaryDialog(std::move(*request.value), *binding.value, source);
}

void WorldModule::DeleteSelectedAuxiliary() {
    if (!SelectionDeletable()) return;
    const auto snapshot = worldSelection_.Snapshot(SelectionContext(), *worldSelection_.Version());
    if (!snapshot.Succeeded()) { Report(project_, selectionStatus_, snapshot.diagnostics); return; }
    std::vector<MapData::PlacementId> placements;
    std::vector<MapData::RegionId> regions;
    std::vector<MapData::CameraId> cameras;
    for (const auto& id : snapshot.value->selected) {
        if (const auto* placement = std::get_if<MapData::PlacementId>(&id)) placements.push_back(*placement);
        else if (const auto* region = std::get_if<MapData::RegionId>(&id)) regions.push_back(*region);
        else if (const auto* camera = std::get_if<MapData::CameraId>(&id)) cameras.push_back(*camera);
    }
    if (regions.empty() && cameras.empty()) { DeletePlacementSelection(); return; }
    const auto binding = QtProject::CaptureAuxiliaryEditBinding(project_);
    if (!binding.Succeeded()) { Report(project_, selectionStatus_, binding.diagnostics); return; }
    const auto sourceShared = project_.mapEdits_->SharedSnapshot(); // 复用会话缓存的快照，不整份复制。
    const auto& source = *sourceShared;
    std::vector<Services::AuxiliaryEditRequest> requests;
    const auto add = [&](const std::optional<MapData::RegionId>& region, const std::optional<MapData::CameraId>& camera) {
        auto request = ExistingRequest(source, region, camera);
        if (!request.Succeeded()) { Report(project_, selectionStatus_, request.diagnostics); return false; }
        request.value->action = Services::AuxiliaryEditAction::Delete; request.value->record = std::monostate{};
        requests.push_back(std::move(*request.value));
        return true;
    };
    for (const auto& region : regions) if (!add(region, std::nullopt)) return;
    for (const auto& camera : cameras) if (!add(std::nullopt, camera)) return;
    if (placements.empty() && requests.size() == 1) {
        SubmitAuxiliary(std::move(requests.front()), *binding.value, tr("删除区域或镜头"));
        return;
    }
    // 多个区域/镜头或与摆放混选：同一共用删除命令，一次撤销恢复全部。
    const auto total = placements.size() + requests.size();
    const auto status = QtProject::DeleteWorldObjects(project_, *binding.value, placements, std::move(requests),
        tr("删除 %1 个对象").arg(total));
    if (!status.Succeeded()) {
        Report(project_, selectionStatus_, status.diagnostics);
        return;
    }
    CaptureAuxiliary(*project_.mapEdits_->SharedSnapshot());
    ClearSelection();
    RefreshOutliner(); UpdateOverlay(); UpdateSelectionText(); UpdateAuxiliaryActions();
}

void WorldModule::DuplicateSelectedAuxiliary() {
    if (!SelectionEditable() || !CanCreateAuxiliary(selectedRegion_ ? MapDataKind::Regions : MapDataKind::Cameras)) return;
    const auto binding = QtProject::CaptureAuxiliaryEditBinding(project_);
    if (!binding.Succeeded()) { Report(project_, selectionStatus_, binding.diagnostics); return; }
    const auto sourceShared = project_.mapEdits_->SharedSnapshot(); // 复用会话缓存的快照，不整份复制。
    const auto& source = *sourceShared;
    auto request = ExistingRequest(source, selectedRegion_, selectedCamera_);
    if (!request.Succeeded()) { Report(project_, selectionStatus_, request.diagnostics); return; }
    if (auto* region = std::get_if<MapData::RegionRecord>(&request.value->record)) {
        const auto number = MapData::NextRegionNumber(source);
        if (!number) { if (selectionStatus_) selectionStatus_->setText(tr("区域创建编号已用尽")); return; }
        region->name = UniqueName(region->name, source, request.value->kind, true); region->creationNumber = *number;
    } else {
        auto& camera = std::get<MapData::CameraRecord>(request.value->record);
        camera.name = UniqueName(camera.name, source, request.value->kind, true);
    }
    request.value->action = Services::AuxiliaryEditAction::Create;
    request.value->sourceIndex = 0; request.value->expectedRowKey.clear();
    SubmitAuxiliary(std::move(*request.value), *binding.value, tr("复制区域或镜头"));
}

void WorldModule::UpdateAuxiliaryActions() {
    if (!page_) return;
    const bool available = QtProject::CaptureAuxiliaryEditBinding(project_).Succeeded();
    const bool auxiliary = available && (selectedRegion_ || selectedCamera_) && SelectionEditable();
    for (const char* name : {"worldAuxiliaryProperties", "worldAuxiliaryInspectorProperties"})
        if (auto* button = page_->findChild<QPushButton*>(QLatin1String(name))) button->setEnabled(auxiliary);
    // 删除作用于全部选中的对象（可多选区域、镜头并与摆放混选）。
    if (auto* button = page_->findChild<QPushButton*>(QStringLiteral("worldDeleteAuxiliary")))
        button->setEnabled(available && SelectionDeletable());
    if (auto* button = page_->findChild<QPushButton*>(QStringLiteral("worldDuplicateAuxiliary")))
        button->setEnabled(available && SelectionEditable() && std::none_of(selectedPlacements_.begin(), selectedPlacements_.end(),
            [](const auto& id) { return id.file == MapData::PlacementFile::Units && id.rawcode == "sloc"; }));
    if (auto* button = page_->findChild<QPushButton*>(QStringLiteral("worldNewAuxiliary"))) button->setEnabled(available);
}
} // namespace War3Map::Modules
