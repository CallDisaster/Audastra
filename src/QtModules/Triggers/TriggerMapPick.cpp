#include "TriggerModule.h"

#include "EditorProject.h"
#include "ObjectNames.h"
#include "TriggerActionHelpers.h"
#include "TriggerDialogs.h"
#include "TriggerValuePanel.h"
#include "WorldPickBroker.h"
#include "Modules/ModuleHost.h"

#include "War3MapCore/Services/MapObjectPick.h"
#include "War3MapCore/Trigger/TriggerTypes.h"

#include <QEventLoop>
#include <QPointer>
#include <QTimer>
#include <QUndoStack>

#include <memory>
#include <utility>

// “在地图中选择”（原版 WE 参数窗口的选择单位 / 区域 / 镜头）：取值面板与参数窗口切到世界页点选预放对象，
// 选中后与从列表里选同一个 gg_ 符号、同一条撤销记录、同样的快照身份核对。
// 世界对象 → 符号的转换在 Services::ResolveMapPick；这里只负责切页、等点选、填回。
namespace War3Map::Modules {
namespace {
using Broker = QtProject::WorldPickBroker;
using TriggerActions::FirstMessage;
using Editor = Trigger::TriggerDocumentEditor;
} // namespace

// 点选开始时的触发器文档身份。点选期间触发器的任何修改都使它过期：撤销栈每次推入、撤销、重做都发出
// indexChanged（栈满时新修改挤掉最旧一条也发），文档或函数库整体替换先发 TriggerDocumentAboutToChange。
// 不比撤销栈的位置与条数：栈满后再改、撤销一步再改，两个数都不变。
struct TriggerModule::MapPickBinding {
    QObject watcher; // 监听的生命周期
    const Trigger::TriggerDocument* document = nullptr;
    const Trigger::UiCatalog* catalog = nullptr;
    QPointer<QUndoStack> stack;
    std::uint64_t navigation = 0;
    StableId ecaId = 0;
    bool changed = false;
};

struct TriggerModule::MapPickResult {
    Broker::End end = Broker::End::Cancelled;
    std::optional<TriggerValueChoice> choice; // 只在 Picked 时有值
    QString display;                          // 参数窗口里的显示名
    QString message;                          // Aborted 的原因
    std::shared_ptr<const MapPickBinding> binding;
};

void TriggerModule::SetWorldPick(QtProject::WorldPickBroker* broker) {
    CancelMapPick();
    worldPick_ = broker;
}

bool TriggerModule::MapPickAvailable(const std::string& expectedType, bool writableTarget) const {
    if (!worldPick_ || !worldPick_->HasServer() || project_.uiCatalog_ == nullptr) return false;
    const Trigger::TriggerTypeSystem types(*project_.uiCatalog_);
    return !Services::MapPickScopeFor(types, expectedType, writableTarget).Empty();
}

void TriggerModule::CancelMapPick() {
    const auto serial = std::exchange(mapPickSerial_, 0);
    if (worldPick_ && serial != 0) worldPick_->Cancel(Broker::End::Superseded, serial);
}

void TriggerModule::ReturnFromMapPick() {
    if (host_ != nullptr) host_->ActivateModule("triggers");
}

std::shared_ptr<TriggerModule::MapPickBinding> TriggerModule::BindMapPick(StableId ecaId) {
    auto binding = std::make_shared<MapPickBinding>();
    binding->document = project_.triggerDocument_.get();
    binding->catalog = project_.uiCatalog_.get();
    binding->stack = project_.triggerUndoStack_;
    binding->navigation = navigationDocumentGeneration_;
    binding->ecaId = ecaId;
    auto* raw = binding.get();
    const auto changed = [raw] { raw->changed = true; };
    connect(&project_, &QtProject::EditorProject::TriggerDocumentAboutToChange, &binding->watcher, changed);
    connect(&project_, &QtProject::EditorProject::TriggerDocumentChanged, &binding->watcher, changed);
    if (binding->stack) connect(binding->stack.data(), &QUndoStack::indexChanged, &binding->watcher, changed);
    return binding;
}

bool TriggerModule::MapPickCurrent(const MapPickBinding& binding) const {
    return !binding.changed && binding.document != nullptr && binding.document == project_.triggerDocument_.get()
        && binding.catalog == project_.uiCatalog_.get() && binding.stack && binding.stack == project_.triggerUndoStack_
        && binding.navigation == navigationDocumentGeneration_
        && Editor::FindEca(*project_.triggerDocument_, binding.ecaId) != nullptr;
}

std::shared_ptr<const TriggerModule::MapPickBinding> TriggerModule::StartMapPick(StableId ecaId,
    const std::string& expectedType, std::function<void(const MapPickResult&)> finished) {
    if (!MapPickAvailable(expectedType, false)) return nullptr;
    // 点选所用的快照：与列表同一捕获；点到对象时再核对身份，地图或分类来源变了就放弃。
    const auto captured = project_.CaptureTriggerMapObjectReferences();
    if (!captured.Succeeded() || !captured.value || !*captured.value) {
        ShowStatus(tr("预放对象不可用：%1").arg(FirstMessage(captured.diagnostics, tr("当前地图来源不可用。"))), 8000);
        return nullptr;
    }
    const std::shared_ptr<const Trigger::MapObjectReferenceSnapshot> snapshot = *captured.value;
    const Trigger::TriggerTypeSystem types(*project_.uiCatalog_, snapshot.get());
    auto scope = Services::MapPickScopeFor(types, expectedType, false);
    const auto candidates = std::make_shared<const Services::MapPickCandidates>(*snapshot, types, expectedType);
    const std::shared_ptr<const MapPickBinding> binding = BindMapPick(ecaId);
    auto picked = std::make_shared<MapPickResult>();
    picked->binding = binding;
    Broker::Request request;
    request.subject = QString::fromStdString(types.DisplayName(expectedType));
    request.categories = std::move(scope.categories);
    request.eligible = [candidates](const Services::WorldObjectId& id) { return candidates->Contains(id); };
    request.offer = [this, snapshot, expectedType, picked, binding](const Services::WorldObjectId& id) -> Broker::OfferResult {
        if (!MapPickCurrent(*binding))
            return {Broker::Verdict::Abort, tr("触发器在点选期间已修改，参数保持原值，请重新选择。")};
        if (project_.uiCatalog_ == nullptr) return {Broker::Verdict::Abort, tr("触发器函数库不可用，参数保持原值。")};
        const auto current = project_.CaptureTriggerMapObjectReferences();
        if (!current.Succeeded() || !current.value || !*current.value || (*current.value)->Identity() != snapshot->Identity())
            return {Broker::Verdict::Abort, tr("预放对象的地图或分类来源已变化，参数保持原值，请重新选择。")};
        const Trigger::TriggerTypeSystem checkTypes(*project_.uiCatalog_, snapshot.get());
        const auto resolved = Services::ResolveMapPick(*snapshot, checkTypes, expectedType, id);
        if (!resolved.Succeeded() || !resolved.value)
            return {Broker::Verdict::Reject, FirstMessage(resolved.diagnostics, tr("所选对象不能用于这个参数。"))};
        TriggerValueChoice choice;
        choice.valueKind = 1;
        choice.value = resolved.value->symbol;
        choice.mapObjectSnapshotIdentity = snapshot->Identity();
        picked->choice = std::move(choice);
        picked->display = QString::fromStdString(
            ResolveProjectReferencePresentation(project_, resolved.value->symbol, resolved.value->type).displayName);
        return {Broker::Verdict::Accept, {}};
    };
    request.finished = [this, picked, finished = std::move(finished)](Broker::End end, const QString& message) {
        mapPickSerial_ = 0;
        picked->end = end;
        picked->message = message;
        if (end != Broker::End::Picked) picked->choice.reset();
        if (finished) finished(*picked);
    };
    mapPickSerial_ = worldPick_->Begin(std::move(request));
    if (host_ != nullptr) host_->ActivateModule("world");
    return binding;
}

void TriggerModule::StartValueMapPick(StableId ecaId, std::size_t position, const std::string& expectedType) {
    (void)StartMapPick(ecaId, expectedType, [this, ecaId, position](const MapPickResult& result) {
        // 离开世界页或被顶替时作者已在别处操作，不再切回触发器页。
        if (result.end == Broker::End::Picked || result.end == Broker::End::Cancelled || result.end == Broker::End::Aborted)
            ReturnFromMapPick();
        if (!result.message.isEmpty()) ShowStatus(result.message, 8000);
        if (!result.choice) return;
        // 与列表选择同一入口：重新捕获并核对快照身份、类型与只读资格，作为一次撤销入栈。
        // 写入前再核对一次触发器身份：点选期间这条语句或其他参数被改过就不写，不按旧位置覆盖。
        QTimer::singleShot(0, this, [this, ecaId, position, choice = *result.choice, binding = result.binding]() {
            if (!binding || !MapPickCurrent(*binding)) {
                ShowStatus(tr("触发器在点选期间已修改，参数保持原值，请重新选择。"), 8000);
                return;
            }
            (void)ApplyValueChoice(ecaId, position, choice);
        });
    });
}

bool TriggerModule::WaitForDialogMapPick(StableId ecaId, TriggerParameterDialog& dialog) {
    const auto request = dialog.RequestedMapPick();
    QEventLoop loop;
    const QPointer<QEventLoop> waiting(&loop);
    auto outcome = std::make_shared<std::optional<MapPickResult>>();
    const auto binding = request.has_value()
        ? StartMapPick(ecaId, request->expectedType, [waiting, outcome](const MapPickResult& result) {
              *outcome = result;
              if (waiting) waiting->quit();
          })
        : nullptr;
    if (!binding) {
        // 没能开始（来源不可用时已在状态栏说明）：回到窗口，各参数不变。
        dialog.FinishMapPick(std::nullopt);
        return true;
    }
    // 窗口收起期间触发器页可以操作：回来时任何修改都使这个窗口作废，参数保持原值。
    if (!outcome->has_value()) loop.exec();
    if (!outcome->has_value()) {
        CancelMapPick(); // 程序退出等原因提前结束了等待：窗口不再打开
        return false;
    }
    const auto& result = **outcome;
    if (!MapPickCurrent(*binding)) {
        ShowStatus(tr("触发器在点选期间已修改，参数窗口已关闭，窗口里未应用的修改已放弃。"), 8000);
        return false;
    }
    // 离开世界页、换了工具或被新的操作顶替：作者已在别处操作，不再弹回窗口。
    if (result.end == Broker::End::Left) {
        ShowStatus(tr("已退出点选，参数窗口已关闭，窗口里未应用的修改已放弃。"), 8000);
        return false;
    }
    if (result.end == Broker::End::Superseded) {
        ShowStatus(tr("点选已被新的操作取代，参数窗口已关闭，窗口里未应用的修改已放弃。"), 8000);
        return false;
    }
    ReturnFromMapPick();
    if (!result.message.isEmpty()) ShowStatus(result.message, 8000);
    std::optional<TriggerParameterDialog::MapPickValue> value;
    if (result.choice) {
        value = TriggerParameterDialog::MapPickValue{result.choice->value, result.display,
            result.choice->mapObjectSnapshotIdentity};
    }
    dialog.FinishMapPick(value);
    return true;
}

} // namespace War3Map::Modules
