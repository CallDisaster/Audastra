#include "TriggerModule.h"

#include "EditorProject.h"
#include "ObjectNames.h"
#include "ProjectQuerySources.h"
#include "TriggerArgumentCommands.h"
#include "TriggerStringCommands.h"
#include "TriggerCommands.h"
#include "TriggerBlueprint.h"
#include "TriggerDialogs.h"
#include "TriggerModels.h"
#include "TriggerSentenceDelegate.h"
#include "TriggerUiText.h"
#include "TriggerValuePanel.h"

#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/ObjectData/StandardObjectCatalog.h"
#include "War3MapCore/Services/MapObjectPick.h"
#include "War3MapCore/Trigger/TriggerTypes.h"
#include "War3MapCore/Trigger/TriggerCodec.h"
#include "War3MapCore/Trigger/TriggerVariableReference.h"
#include "War3MapCore/Trigger/UiCatalog.h"

#include <QLineEdit>
#include <QCheckBox>
#include <QMessageBox>
#include <QPushButton>
#include <QTimer>
#include <QTreeView>
#include <QUndoStack>

#include <algorithm>

// 参数编辑的公共管线（参数对话框与取值面板共用）与取值面板的打开 / 应用。
namespace War3Map::Modules {
namespace {

using Editor = Trigger::TriggerDocumentEditor;

QString FirstMessage(const std::vector<Diagnostic>& diagnostics, const QString& fallback) {
    return diagnostics.empty() ? fallback : QString::fromUtf8(diagnostics.front().message);
}

// 编辑器使用 WTS 原正文（保留换行与颜色码）；显示服务的单行名字不能回写为正文。
std::optional<QString> CurrentStringBody(const QtProject::EditorProject& project, std::string_view raw) {
    const auto id = Services::StringReferenceId(raw);
    if (!id || !project.mapDocument_) return std::nullopt;
    const auto edited = project.mapEdits_ ? project.mapEdits_->SharedSnapshot() : nullptr;
    const auto& map = edited ? *edited : *project.mapDocument_;
    if (!map.Strings()) return std::nullopt;
    const auto resolved = map.Strings()->Resolve("TRIGSTR_" + std::to_string(*id));
    return resolved.Succeeded() && resolved.value ? std::optional<QString>(QString::fromStdString(
        Trigger::DecodeSourceText(std::as_bytes(std::span(resolved.value->data(), resolved.value->size()))).text)) : std::nullopt;
}

} // namespace

bool TriggerModule::ApplyArgumentEdits(StableId ecaId, const std::vector<TriggerArgumentEditRequest>& requests,
    const QString& label, std::unique_ptr<QUndoCommand> prefix, std::optional<StableId>* newNestedEcaId,
    std::optional<StableId>* newIndexOwner) {
    auto& document = *project_.triggerDocument_;
    // 参数窗口里在地图中选的预放对象：与取值面板同一核对（CheckReferenceChoice），来源变了就拒绝，不填过期编号。
    for (const auto& request : requests) {
        if (request.mapObjectSnapshotIdentity.empty()) continue;
        const auto* argument = Editor::FindArgument(document, request.argumentId);
        if (argument == nullptr) {
            RejectReferenceChoice(QStringLiteral("TRIGGER_MAP_OBJECT_CHOICE_INVALID"), tr("参数已不存在，预放对象没有写入。"));
            return false;
        }
        std::shared_ptr<const Trigger::MapObjectReferenceSnapshot> mapObjects;
        Trigger::VariableReference reference;
        if (!CheckReferenceChoice(*argument, request.valueKind, request.value, request.mapObjectSnapshotIdentity,
                request.callFunction.has_value() || !request.callArguments.empty(), mapObjects, reference)) {
            return false;
        }
    }
    // 共享文本必须通过 WTG + WTS 的共同事务，不能混入先改一半的批量标量命令。
    const TriggerArgumentEditRequest* stringRequest = nullptr;
    for (const auto& request : requests) {
        const auto* argument = Editor::FindArgument(document, request.argumentId);
        if (argument && argument->type == 3 && !argument->callEca && !argument->indexArgument &&
            Services::StringReferenceId(argument->value.text) && request.valueKind == 3 &&
            request.value != argument->value.text) {
            stringRequest = &request;
            break;
        }
    }
    if (stringRequest) {
        if (requests.size() != 1 || prefix || stringRequest->callFunction || !stringRequest->callArguments.empty()) {
            ShowStatus(tr("共享字符串请逐个编辑：点击对应参数后修改正文；这次批量修改没有应用。"), 8000);
            return false;
        }
        if (!project_.mapEdits_ || !project_.triggerUndoStack_) {
            ShowStatus(tr("当前地图的字符串表不可编辑，参数保持原值。"), 8000);
            return false;
        }
        const auto mapShared = project_.mapEdits_->SharedSnapshot(); // 复用会话缓存的快照，不整份复制。
        const auto& map = *mapShared;
        const auto objects = QtProject::CaptureProjectObjectSources(project_);
        Services::NameResolutionContext context;
        context.objects = objects;
        context.standardObjects = project_.standardCatalog_.get();
        context.mapDocument = &map;
        context.triggers = &document;
        const auto* before = Editor::FindArgument(document, stringRequest->argumentId);
        if (map.Strings()) {
            const auto existing = map.Strings()->Resolve("TRIGSTR_" + std::to_string(*Services::StringReferenceId(before->value.text)));
            if (existing.Succeeded() && existing.value && Trigger::DecodeSourceText(
                    std::as_bytes(std::span(existing.value->data(), existing.value->size()))).text == stringRequest->value)
                return true;
        }
        const auto usage = Services::CountTriggerStringUsage(context, before->value.text);
        auto scope = Services::TriggerStringEditScope::AllReferences;
        if (usage.count > 1 || !usage.complete) {
            QString message = tr("这段文字在已读取的数据中被 %1 处共用。请选择修改范围。")
                .arg(static_cast<qulonglong>(usage.count));
            if (!usage.complete) {
                message += tr("\n引用统计尚不完整，以下来源没有确定：");
                for (const auto& limitation : usage.limitations) message += QStringLiteral("\n• ") + QString::fromStdString(limitation);
            }
            QMessageBox dialog(QMessageBox::Question, tr("编辑共享字符串"), message, QMessageBox::NoButton, page_);
            dialog.setObjectName("triggerStringEditScope");
            auto* all = dialog.addButton(tr("全部一起改"), QMessageBox::AcceptRole);
            auto* only = dialog.addButton(tr("只改这一处"), QMessageBox::ActionRole);
            auto* cancel = dialog.addButton(QMessageBox::Cancel);
            dialog.setDefaultButton(cancel);
            dialog.exec();
            if (dialog.clickedButton() == only) scope = Services::TriggerStringEditScope::OnlyThisArgument;
            else if (dialog.clickedButton() != all) return false;
        }
        const auto plan = Services::PrepareTriggerStringEdit(context, stringRequest->argumentId, stringRequest->value, scope);
        if (!plan.Succeeded() || !plan.value) {
            project_.AddDiagnostics(plan.diagnostics);
            ShowStatus(FirstMessage(plan.diagnostics, tr("共享字符串修改失败，参数保持原值。")), 8000);
            return false;
        }
        auto applied = Services::ApplyTriggerStringEdit(document, *project_.mapEdits_, *plan.value);
        if (!applied.Succeeded() || !applied.value) {
            project_.AddDiagnostics(applied.diagnostics);
            ShowStatus(FirstMessage(applied.diagnostics, tr("共享字符串事务没有应用。")), 8000);
            return false;
        }
        (void)project_.ObserveMapDataEdit("编辑触发器共享字符串");
        project_.triggerUndoStack_->push(new QtProject::TriggerStringEditCommand(project_, std::move(*applied.value), label));
        emit project_.MapDocumentChanged();
        RefreshEditor(ecaId);
        return true;
    }
    std::vector<Editor::ArgumentCallDetachReceipt> detachReceipts;
    std::vector<Trigger::EcaAppendReceipt> callReceipts;
    std::vector<TriggerArgumentChange> scalarChanges;
    bool failed = false;
    QString failureMessage;
    const auto currentCall = [&document](const Trigger::ArgumentNode& argument) -> const Trigger::EcaNode* {
        return argument.callEca.has_value() && *argument.callEca < document.ecaNodes.size()
            ? &document.ecaNodes[*argument.callEca] : nullptr;
    };
    // 保持原函数：仍选函数、函数名相同且不需要重写它的参数。
    const auto keepsCall = [&](const TriggerArgumentEditRequest& request, const Trigger::ArgumentNode& argument) {
        const auto* call = currentCall(argument);
        return call != nullptr && request.valueKind == 2 && request.callArguments.empty() &&
            (!request.callFunction.has_value() || *request.callFunction == call->name.text);
    };
    // 数组变量要带下标，别的来源不带。
    const auto takesIndex = [&document](const TriggerArgumentEditRequest& request) {
        if (request.valueKind != 1) return false;
        const auto reference = Trigger::ResolveVariableReference(document, request.value);
        return reference.Succeeded() && reference.value->isArray;
    };
    std::vector<StableId> changed;
    const auto setScalar = [&](StableId argumentId, std::int32_t kind, const std::string& value) {
        const auto* argument = Editor::FindArgument(document, argumentId);
        // 标着函数却没挂函数的旧参数即使值相同也要改写，清掉标记。
        if (argument == nullptr || (argument->type == kind && argument->value.text == value && argument->insertCall == 0))
            return true;
        TriggerArgumentChange change;
        change.argumentId = argumentId;
        change.before = *argument;
        const Status status = Editor::SetScalarArgument(document, argumentId, kind, value);
        if (!status.Succeeded()) {
            failureMessage = FirstMessage(status.diagnostics, tr("参数修改失败。"));
            return false;
        }
        change.after = *Editor::FindArgument(document, argumentId);
        scalarChanges.push_back(std::move(change));
        return true;
    };

    // 1. 换来源的参数先摘除原函数或原下标（压实节点表）；2. 挂接新函数、新下标（扩展尾部）；3. 标量。
    //    失败时按相反顺序回滚，撤销栈也按同一顺序推入。
    for (const TriggerArgumentEditRequest& request : requests) {
        const auto* argument = Editor::FindArgument(document, request.argumentId);
        if (argument == nullptr || (currentCall(*argument) ? keepsCall(request, *argument)
                : !argument->indexArgument || takesIndex(request))) continue;
        auto detached = Editor::DetachArgumentCall(document, request.argumentId);
        if (!detached.Succeeded()) {
            failed = true;
            failureMessage = FirstMessage(detached.diagnostics, tr("无法替换原来的函数。"));
            break;
        }
        detachReceipts.push_back(std::move(*detached.value));
    }
    for (const TriggerArgumentEditRequest& request : requests) {
        if (failed) break;
        const auto* argument = Editor::FindArgument(document, request.argumentId);
        if (argument != nullptr && !argument->indexArgument && takesIndex(request)) {
            auto indexed = Editor::AppendArgumentIndex(document, request.argumentId, request.value);
            if (!indexed.Succeeded()) {
                failed = true;
                failureMessage = FirstMessage(indexed.diagnostics, tr("无法使用所选数组变量。"));
                break;
            }
            callReceipts.push_back(std::move(*indexed.value));
            changed.push_back(request.argumentId);
            if (newIndexOwner != nullptr && !newIndexOwner->has_value()) *newIndexOwner = request.argumentId;
            continue;
        }
        if (argument == nullptr || request.valueKind != 2 || currentCall(*argument) != nullptr ||
            !request.callFunction.has_value()) {
            continue;
        }
        auto appended = Editor::AppendArgumentCall(document, *project_.uiCatalog_, request.argumentId,
            request.expectedType, *request.callFunction);
        if (!appended.Succeeded()) {
            failed = true;
            failureMessage = FirstMessage(appended.diagnostics, tr("无法挂接所选函数。"));
            break;
        }
        const StableId nested = appended.value->rootEcaId;
        callReceipts.push_back(std::move(*appended.value));
        // 新函数自带的参数值（如局部变量读取的变量名）。
        const auto* call = Editor::FindEca(document, nested);
        for (std::size_t position = 0; call != nullptr && position < request.callArguments.size(); ++position) {
            if (position >= call->arguments.size() || call->arguments[position] >= document.argumentNodes.size()) break;
            const auto& [kind, value] = request.callArguments[position];
            if (!setScalar(document.argumentNodes[call->arguments[position]].id, kind, value)) {
                failed = true;
                break;
            }
        }
        if (!failed && request.callArguments.empty() && newNestedEcaId != nullptr && !newNestedEcaId->has_value()) {
            *newNestedEcaId = nested;
        }
    }
    for (const TriggerArgumentEditRequest& request : requests) {
        if (failed) break;
        if (request.valueKind == 2) continue;
        if (!setScalar(request.argumentId, request.valueKind, request.value)) failed = true;
    }
    if (!failed) {
        for (const auto& change : scalarChanges) changed.push_back(change.argumentId);
        if (const QString message = CheckChangedReferences(ecaId, changed); !message.isEmpty()) {
            failed = true;
            failureMessage = message;
        }
    }

    if (failed || !ValidateOrReport()) {
        for (auto it = scalarChanges.rbegin(); it != scalarChanges.rend(); ++it) {
            if (auto* argument = Editor::FindArgument(document, it->argumentId)) {
                *argument = it->before;
            }
        }
        for (auto it = callReceipts.rbegin(); it != callReceipts.rend(); ++it) {
            (void)Editor::UndoAppend(document, *it);
        }
        for (auto it = detachReceipts.rbegin(); it != detachReceipts.rend(); ++it) {
            (void)Editor::UndoDetachArgumentCall(document, *it);
        }
        if (failed) {
            project_.AddDiagnostic(tr("错误"), QStringLiteral("Trigger.Edit"),
                QStringLiteral("TRIGGER_PARAMETER_EDIT_FAILED"), failureMessage);
        }
        ShowStatus(failed ? failureMessage : tr("修改没有通过 WTG/WCT 图验证，已经回滚。"), 8000);
        if (newNestedEcaId != nullptr) newNestedEcaId->reset();
        if (newIndexOwner != nullptr) newIndexOwner->reset();
        return false;
    }

    if (!detachReceipts.empty() || !callReceipts.empty() || !scalarChanges.empty() || prefix) {
        auto* stack = project_.triggerUndoStack_;
        stack->beginMacro(label);
        if (prefix) stack->push(prefix.release());
        for (auto& receipt : detachReceipts) {
            const QString text = receipt.rootIndexId ? tr("去掉数组下标") : tr("替换函数");
            stack->push(new DetachArgumentCallUndoCommand(&document, std::move(receipt), text));
        }
        for (auto& receipt : callReceipts) {
            const QString text = receipt.rootEcaId ? tr("选择函数") : tr("选择数组变量");
            stack->push(new AppendEcaUndoCommand(&document, std::move(receipt), text));
        }
        if (!scalarChanges.empty()) {
            stack->push(new EditTriggerArgumentsUndoCommand(&document, std::move(scalarChanges), tr("修改参数值")));
        }
        stack->endMacro();
        RefreshEditor(ecaId);
    }
    return true;
}

// 参数对话框可以手填引用：改过的参数与取值面板走同一来源和类型资格。
// 赋值目标只接受真实可写变量（不能是直接值、预设或生成的触发器），读取只接受真实变量、触发器或预放对象。
QString TriggerModule::CheckChangedReferences(StableId ecaId, const std::vector<StableId>& changed) {
    auto& document = *project_.triggerDocument_;
    const auto* eca = Editor::FindEca(document, ecaId);
    if (eca == nullptr || changed.empty()) return {};
    const auto* definition = project_.uiCatalog_->Find(eca->type, eca->name.text);
    const Trigger::TriggerTypeSystem types(*project_.uiCatalog_);
    std::shared_ptr<const Trigger::MapObjectReferenceSnapshot> mapObjects;
    bool captured = false;
    // index 大于 0 是数组下标：只收整数。
    const auto check = [&](const Trigger::ArgumentNode& argument, std::size_t position, std::size_t index) -> QString {
        const bool writable = index == 0 && ((eca->name.text == "SetVariable" && position == 0) ||
            (definition && Trigger::TriggerTypeSystem::DeclaredType(*definition, position) == "AnyGlobal"));
        if (writable) {
            const auto checked = types.ValidateWritableVariable(document, argument, types.ValueType(document, argument));
            return checked.Succeeded() ? QString{} : FirstMessage(checked.diagnostics, tr("赋值目标必须是变量。"));
        }
        if (index > 0 && argument.type == 3) {
            const auto checked = types.ValidateLiteral("integer", argument.value.text);
            return checked.Succeeded() ? QString{} : tr("数组下标：%1").arg(FirstMessage(checked.diagnostics, tr("要填整数。")));
        }
        if (argument.type != 1) return {};
        auto resolved = Trigger::ResolveVariableReference(document, argument.value.text);
        if (!resolved.Succeeded()) {
            if (!captured) {
                captured = true;
                const auto snapshot = project_.CaptureTriggerMapObjectReferences();
                if (snapshot.Succeeded() && snapshot.value) mapObjects = *snapshot.value;
            }
            if (mapObjects) resolved = Trigger::ResolveVariableReference(document, argument.value.text, mapObjects.get());
        }
        const QString name = QString::fromStdString(argument.value.text);
        if (!resolved.Succeeded() || !resolved.value) return tr("“%1”不是已有的变量、触发器或预放对象。").arg(name);
        if (resolved.value->isArray && !argument.indexArgument) return tr("数组变量“%1”需要下标，请在取值面板中选择。").arg(name);
        const auto expected = index > 0 ? std::string("integer") : ResolvedArgumentType(*eca, position);
        if (!types.AcceptsVariable(expected, resolved.value->type, resolved.value->isArray)) {
            return tr("“%1”的类型“%2”不能用于“%3”参数。").arg(name,
                QString::fromStdString(types.DisplayName(resolved.value->type)), QString::fromStdString(types.DisplayName(expected)));
        }
        return {};
    };
    for (std::size_t position = 0; position < eca->arguments.size(); ++position) {
        std::size_t index = 0;
        for (const auto* argument = Editor::ArgumentAt(document, *eca, position); argument;
            argument = Editor::ArgumentAt(document, *eca, position, ++index)) {
            if (std::find(changed.begin(), changed.end(), argument->id) == changed.end()) continue;
            if (QString message = check(*argument, position, index); !message.isEmpty()) return message;
        }
    }
    return {};
}

QString TriggerModule::CheckMapObjectSnapshot(const std::string& identity,
    std::shared_ptr<const Trigger::MapObjectReferenceSnapshot>& current) {
    const auto captured = project_.CaptureTriggerMapObjectReferences();
    current = captured.Succeeded() && captured.value ? *captured.value : nullptr;
    if (identity.empty() || (current && current->Identity() == identity)) return {};
    return tr("预放对象的地图或分类来源已变化，请重新打开参数选择器。%1")
        .arg(current ? QString{} : FirstMessage(captured.diagnostics, tr("当前来源不可用。")));
}

void TriggerModule::RejectReferenceChoice(const QString& code, const QString& message) {
    project_.AddDiagnostic(tr("错误"), QStringLiteral("Trigger.MapObjects"), code, message);
    ShowStatus(message, 8000);
}

bool TriggerModule::CheckReferenceChoice(const Trigger::ArgumentNode& argument, std::int32_t valueKind,
    const std::string& value, const std::string& snapshotIdentity, bool composite,
    std::shared_ptr<const Trigger::MapObjectReferenceSnapshot>& mapObjects, Trigger::VariableReference& reference) {
    const bool sealed = !snapshotIdentity.empty();
    if (sealed && (valueKind != 1 || composite)) {
        RejectReferenceChoice(QStringLiteral("TRIGGER_MAP_OBJECT_CHOICE_INVALID"),
            tr("预放对象只允许作为只读标量引用，不能同时新建变量或函数。"));
        return false;
    }
    if (const QString stale = CheckMapObjectSnapshot(snapshotIdentity, mapObjects); !stale.isEmpty()) {
        RejectReferenceChoice(QStringLiteral("TRIGGER_MAP_OBJECT_SOURCE_CHANGED"), stale);
        return false;
    }
    const auto resolved = Trigger::ResolveVariableReference(*project_.triggerDocument_, value, mapObjects.get());
    if (!resolved.Succeeded() || !resolved.value) {
        RejectReferenceChoice(QStringLiteral("TRIGGER_PARAMETER_REFERENCE_INVALID"),
            FirstMessage(resolved.diagnostics, tr("变量引用没有可验证的来源。")));
        return false;
    }
    const bool preplaced = resolved.value->kind == Trigger::VariableReferenceKind::PreplacedObject;
    if (preplaced != sealed) {
        RejectReferenceChoice(QStringLiteral("TRIGGER_MAP_OBJECT_SNAPSHOT_REQUIRED"),
            tr("预放对象引用必须使用当前选择器捕获的来源身份。"));
        return false;
    }
    // 原来是带下标的数组变量时可以换成预放对象，下标随后一起去掉；只有标志却没有下标的坏数据照旧拒绝。
    if (preplaced && ((argument.insertIndex != 0) != argument.indexArgument.has_value() || resolved.value->isArray)) {
        RejectReferenceChoice(QStringLiteral("TRIGGER_MAP_OBJECT_ARRAY_FORBIDDEN"),
            tr("预放对象是只读标量，不能带数组下标。"));
        return false;
    }
    reference = *resolved.value;
    return true;
}

bool TriggerModule::ApplyValueChoice(StableId ecaId, std::size_t position, const TriggerValueChoice& choice, std::size_t index) {
    auto* document = project_.triggerDocument_.get();
    if (document == nullptr || project_.uiCatalog_ == nullptr || project_.triggerUndoStack_ == nullptr) {
        return false;
    }
    const auto* eca = Editor::FindEca(*document, ecaId);
    const auto* argument = eca ? Editor::ArgumentAt(*document, *eca, position, index) : nullptr;
    if (argument == nullptr) {
        return false;
    }
    const auto rejectReference = [this](const QString& code, const QString& message) {
        RejectReferenceChoice(code, message);
        return false;
    };
    // 弹层可能在地图发生编辑后才回调。只有重新捕获实际成员与物编来源后才能使用旧选择（与参数窗口同一核对）。
    // 捕获失败不禁止真实全局变量；没有来源资格的外部符号则由同一 resolver 拒绝。
    std::shared_ptr<const Trigger::MapObjectReferenceSnapshot> mapObjects;
    Trigger::VariableReference reference;
    const bool composite = choice.callFunction.has_value() || !choice.callArguments.empty() || choice.newVariableType.has_value();
    const bool reads = choice.valueKind == 1 && !choice.newVariableType;
    if ((reads || !choice.mapObjectSnapshotIdentity.empty()) && !CheckReferenceChoice(
            *argument, choice.valueKind, choice.value,
            choice.mapObjectSnapshotIdentity, composite, mapObjects, reference)) {
        return false;
    }
    if (reads) {
        const Trigger::TriggerTypeSystem types(*project_.uiCatalog_, mapObjects.get());
        const auto* trigger = Editor::FindTrigger(*document, eca->sourceTriggerId);
        const auto locals = trigger ? types.CollectLocals(*document, *trigger) : std::vector<Trigger::LocalVariable>{};
        const auto expected = index > 0 ? std::string("integer") : types.ExpectedType(*document, *eca, position, locals);
        if (!types.AcceptsVariable(expected, reference.type, reference.isArray)) {
            return rejectReference(QStringLiteral("TRIGGER_PARAMETER_REFERENCE_TYPE"),
                tr("所选引用的类型“%1”不能用于“%2”参数。")
                    .arg(QString::fromStdString(reference.type), QString::fromStdString(expected)));
        }
        const auto* definition = project_.uiCatalog_->Find(eca->type, eca->name.text);
        const bool writable = index == 0 && ((eca->name.text == "SetVariable" && position == 0) ||
            (definition && Trigger::TriggerTypeSystem::DeclaredType(*definition, position) == "AnyGlobal"));
        // 数组变量挂上下标以后再核对（ApplyArgumentEdits 里同一规则）。
        if (writable && !reference.isArray) {
            auto replacement = *argument;
            replacement.type = 1;
            replacement.value.text = choice.value;
            replacement.callEca.reset();
            replacement.insertCall = 0;
            replacement.indexArgument.reset();
            replacement.insertIndex = 0;
            const auto checked = types.ValidateWritableVariable(*document, replacement, reference.type);
            if (!checked.Succeeded()) return rejectReference(QStringLiteral("TRIGGER_PARAMETER_NOT_WRITABLE"),
                FirstMessage(checked.diagnostics, tr("所选引用不能作为赋值目标。")));
        }
    }
    TriggerArgumentEditRequest request;
    request.argumentId = argument->id;
    request.valueKind = choice.valueKind;
    request.value = choice.value;
    request.callFunction = choice.callFunction;
    request.callArguments = choice.callArguments;
    request.expectedType = index > 0 ? std::string("integer") : ResolvedArgumentType(*eca, position);
    // “新建并使用”：变量与参数绑定作为同一次修改、一次撤销（原型 R04）。
    std::unique_ptr<QUndoCommand> prefix;
    if (choice.newVariableType) {
        const Status added = Editor::AddVariable(*document, choice.value, *choice.newVariableType);
        if (!added.Succeeded()) {
            ShowStatus(tr("无法新建变量：%1").arg(FirstMessage(added.diagnostics, tr("未知错误"))), 8000);
            return false;
        }
        prefix = std::make_unique<AddVariableUndoCommand>(document, choice.value, *choice.newVariableType, false, tr("新建变量"));
    }
    std::optional<StableId> nested;
    if (!ApplyArgumentEdits(ecaId, {request}, tr("设置参数"), std::move(prefix), &nested)) {
        if (choice.newVariableType) (void)Editor::RemoveVariable(*document, choice.value);
        return false;
    }
    // 新挂接的函数有自己的参数：继续在参数对话框里填写。
    if (nested) {
        const auto* call = Editor::FindEca(*document, *nested);
        if (call != nullptr && !call->arguments.empty() && page_ && page_->isVisible()) {
            EditEcaParameters(*nested);
        }
    }
    return true;
}


bool TriggerModule::EditScalarArgument(StableId ecaId, std::size_t position, const QRect& anchor) {
    auto* document = project_.triggerDocument_.get();
    if (document == nullptr || project_.uiCatalog_ == nullptr || blueprint_ == nullptr) return false;
    const auto* eca = Editor::FindEca(*document, ecaId);
    if (eca == nullptr || position >= eca->arguments.size() || eca->arguments[position] >= document->argumentNodes.size()) return false;
    const auto& argument = document->argumentNodes[eca->arguments[position]];
    if (argument.type != 3) return false;
    const std::string type = ResolvedArgumentType(*eca, position);
    const Trigger::TriggerTypeSystem types(*project_.uiCatalog_);
    const auto kind = types.LiteralKind(type);
    const bool integer = kind == Trigger::TriggerTypeSystem::Literal::Integer;
    const bool real = kind == Trigger::TriggerTypeSystem::Literal::Real;
    const bool text = kind == Trigger::TriggerTypeSystem::Literal::String;
    if (!integer && !real && !text) return false;
    const auto body = text ? CurrentStringBody(project_, argument.value.text) : std::nullopt;
    if (body && (body->contains(QLatin1Char('\n')) || body->contains(QLatin1Char('\r')))) return false;

    auto* editor = new QLineEdit(blueprint_->viewport());
    editor->setObjectName("blueprintScalarEditor");
    const auto displayed = ResolveProjectName(project_, argument.value.text, type);
    editor->setText(body.value_or(QString::fromStdString(argument.value.text)));
    editor->setToolTip(QString::fromStdString(displayed.reason));
    const QPoint origin = blueprint_->viewport()->mapFromGlobal(anchor.topLeft());
    editor->setGeometry(QRect(origin, QSize(160, 24)));
    editor->selectAll();
    editor->setFocus();
    {
        auto cell = CellOf(ecaId);
        cell.field = TriggerParameterDialog::FieldOf(std::move(cell.field), position);
        const auto* definition = project_.uiCatalog_->Find(eca->type, eca->name.text);
        const auto labels = definition ? TriggerUiText::PlaceholderLabels(*definition) : std::vector<std::string>{};
        if (position < labels.size()) cell.label = labels[position];
        new UiKit::FieldPresence::Stay(Fields(), std::move(cell), editor);
    }
    auto submitted = std::make_shared<bool>(false);
    auto submit = [this, editor, submitted, originalInput = editor->text(), ecaId, argumentId = argument.id, type, integer, real]() {
        if (*submitted) return;
        *submitted = true;
        if (editor->text() == originalInput) { editor->deleteLater(); return; }
        if (project_.uiCatalog_ == nullptr) { editor->deleteLater(); return; }
        const QString text = integer || real ? editor->text().trimmed() : editor->text();
        const Trigger::TriggerTypeSystem types(*project_.uiCatalog_);
        const Status checked = types.ValidateLiteral(type, text.toStdString());
        if (!checked.Succeeded()) {
            ShowStatus(FirstMessage(checked.diagnostics, tr("固定值无效，未修改参数。")), 5000);
            editor->setFocus();
            editor->selectAll();
            // Return 同时触发 returnPressed/editingFinished；本轮只报一次，下一轮允许作者改正。
            QTimer::singleShot(0, editor, [submitted] { *submitted = false; });
            return;
        }
        TriggerArgumentEditRequest request;
        request.argumentId = argumentId;
        request.valueKind = 3;
        request.value = text.toStdString();
        editor->deleteLater();
        ApplyArgumentEdits(ecaId, {request}, tr("编辑参数"), nullptr, nullptr);
    };
    connect(editor, &QLineEdit::editingFinished, this, submit);
    connect(editor, &QLineEdit::returnPressed, this, submit);
    editor->show();
    return true;
}

void TriggerModule::OpenValuePanel(StableId ecaId, std::size_t position, const QRect& anchor, std::size_t index) {
    if (project_.triggerDocument_ == nullptr || project_.uiCatalog_ == nullptr) {
        return;
    }
    CancelMapPick();
    if (valuePanel_) valuePanel_->close();
    std::shared_ptr<const Trigger::MapObjectReferenceSnapshot> mapObjects;
    QString captureFailure;
    bool writable = false;
    if (const auto* eca = Editor::FindEca(*project_.triggerDocument_, ecaId)) {
        const auto* definition = project_.uiCatalog_->Find(eca->type, eca->name.text);
        writable = index == 0 && ((eca->name.text == "SetVariable" && position == 0) ||
            (definition && Trigger::TriggerTypeSystem::DeclaredType(*definition, position) == "AnyGlobal"));
        const Trigger::TriggerTypeSystem types(*project_.uiCatalog_);
        const auto expected = index > 0 ? std::string("integer") : ResolvedArgumentType(*eca, position);
        // 普通数字、文本及赋值目标不枚举全图实例；预放来源只在相应只读参数中捕获
        // （单位、物品，以及可在地图中选的可破坏物、区域、镜头）。
        if (!writable && (types.Accepts(expected, "unit") || types.Accepts(expected, "item")
                || !Services::MapPickScopeFor(types, expected, false).Empty())) {
            const auto captured = project_.CaptureTriggerMapObjectReferences();
            if (captured.Succeeded() && captured.value) mapObjects = *captured.value;
            else captureFailure = FirstMessage(captured.diagnostics, tr("当前地图来源不可用。"));
        }
    }
    auto* panel = new TriggerValuePanel(*project_.triggerDocument_, *project_.uiCatalog_, ecaId, position,
        [this](const std::string& type) { return ObjectsFor(type); }, CategoryIcons(), page_, mapObjects, captureFailure, index);
    if (const auto* eca = Editor::FindEca(*project_.triggerDocument_, ecaId)) {
        const auto* argument = Editor::ArgumentAt(*project_.triggerDocument_, *eca, position, index);
        if (argument && !argument->callEca) {
            auto shown = ResolveProjectReferencePresentation(project_, argument->value.text, panel->ExpectedType());
            if (showRawValues_ && showRawValues_->isChecked()) { shown.displayName = shown.rawValue; shown.iconPath.clear(); }
            panel->SetReferencePresentation(shown,
                project_.iconProvider_->IconForTexture(QString::fromStdString(shown.iconPath)),
                CurrentStringBody(project_, argument->value.text));
        }
    }
    panel->SetChosen([this, ecaId, position, index, anchor](const TriggerValueChoice& choice) {
        QTimer::singleShot(0, this, [this, ecaId, position, index, anchor, choice]() {
            const auto indexed = [&] {
                const auto* eca = project_.triggerDocument_ ? Editor::FindEca(*project_.triggerDocument_, ecaId) : nullptr;
                return eca && Editor::ArgumentAt(*project_.triggerDocument_, *eca, position, index + 1);
            };
            const bool before = indexed();
            // 刚换成数组变量：接着填下标（与 WE 相同）。
            if (ApplyValueChoice(ecaId, position, choice, index) && !before && indexed()) OpenValuePanel(ecaId, position, anchor, index + 1);
        });
    });
    panel->SetEditIndex([this, ecaId, position, index, anchor]() {
        QTimer::singleShot(0, this, [this, ecaId, position, index, anchor]() { OpenValuePanel(ecaId, position, anchor, index + 1); });
    });
    panel->SetEditCall([this](StableId callId) {
        QTimer::singleShot(0, this, [this, callId]() { EditEcaParameters(callId); });
    });
    // 与列表里的预放对象同一份快照来源：能列出才能在地图中选。
    if (mapObjects && MapPickAvailable(panel->ExpectedType(), writable)) {
        panel->SetMapPick([this, ecaId, position, expected = panel->ExpectedType()]() {
            QTimer::singleShot(0, this, [this, ecaId, position, expected]() { StartValueMapPick(ecaId, position, expected); });
        });
    }
    auto cell = CellOf(ecaId);
    cell.field = TriggerParameterDialog::FieldOf(std::move(cell.field), position);
    panel->ShowPeople(Fields(), std::move(cell));
    valuePanel_ = panel;
    panel->ShowAt(anchor);
}

UiKit::FieldPresence* TriggerModule::Fields() const { return host_ ? host_->Fields() : nullptr; }

UiKit::FieldPlace TriggerModule::CellOf(StableId ecaId) const {
    const auto path = Editor::PathToCall(*project_.triggerDocument_, ecaId);
    UiKit::FieldPlace cell{"triggers", "statement", std::to_string(Editor::EcaOwnerTrigger(*project_.triggerDocument_, path.statement)),
        std::to_string(path.statement), {}, {}, true};
    for (const auto position : path.positions) cell.field = TriggerParameterDialog::FieldOf(std::move(cell.field), position);
    return cell;
}

std::optional<QColor> TriggerModule::VisitorAt(const QModelIndex& index, std::size_t position) const {
    const auto* fields = Fields();
    const auto* eca = fields && !fields->Others().empty() ? ecaModel_->EcaAt(index) : nullptr;
    if (!eca) return std::nullopt;
    const auto id = std::to_string(eca->id), outer = std::to_string(position);
    for (const auto& person : fields->Others()) {
        const auto& at = person.at;
        if (at.module == "triggers" && at.kind == "statement" && at.id == id && at.field.substr(0, at.field.find('/')) == outer) return person.color;
    }
    return std::nullopt;
}

void TriggerModule::NoteCodePlace() {
    if (!codePeople_) return;
    if (!codeTarget_) { codePeople_->SetPlace({}); codeStay_->Set(std::nullopt); return; }
    const bool global = codeTarget_->kind == Trigger::CodeBlockKind::GlobalHeader;
    UiKit::FieldPlace cell{"triggers", global ? "globals" : "trigger", {}, global ? std::string{} : std::to_string(codeTarget_->triggerId),
        "code", tr("代码").toStdString(), true};
    codePeople_->SetPlace(cell);
    codeStay_->Set(codeDraftPending_ ? std::optional(std::move(cell)) : std::nullopt);
}

std::function<QIcon(const QString&)> TriggerModule::CategoryIcons() const {
    return [this](const QString& categoryId) {
        return project_.iconProvider_ != nullptr ? project_.iconProvider_->IconForCategory(categoryId) : QIcon{};
    };
}

std::string TriggerModule::ResolvedArgumentType(const Trigger::EcaNode& eca, std::size_t position) const {
    const auto& document = *project_.triggerDocument_;
    const Trigger::TriggerTypeSystem types(*project_.uiCatalog_);
    const auto* trigger = Editor::FindTrigger(*project_.triggerDocument_, eca.sourceTriggerId);
    const auto locals = trigger == nullptr ? std::vector<Trigger::LocalVariable>{} : types.CollectLocals(document, *trigger);
    return types.ExpectedType(document, eca, position, locals);
}

TriggerValuePanel* TriggerModule::ValuePanel() const {
    return valuePanel_.data();
}

void TriggerModule::EditFirstArgument() {
    const QModelIndex index = ecaView_->currentIndex().siblingAtColumn(0);
    const auto* eca = ecaModel_->EcaAt(index);
    if (eca == nullptr) {
        return;
    }
    QStyleOptionViewItem option;
    option.rect = ecaView_->visualRect(index);
    option.widget = ecaView_;
    option.font = ecaView_->font();
    option.decorationSize = ecaView_->iconSize();
    option.features = QStyleOptionViewItem::HasDisplay | QStyleOptionViewItem::HasDecoration;
    const auto token = sentenceDelegate_->TokenByOrder(option, index, 0);
    if (!token) {
        EditSelectedEca(); // 没有参数：打开对话框（显示语句说明）
        return;
    }
    ecaView_->scrollTo(index);
    OpenValuePanel(eca->id, token->position,
        QRect(ecaView_->viewport()->mapToGlobal(token->rect.topLeft()), token->rect.size()));
}

std::vector<TriggerValueObject> TriggerModule::ObjectsFor(const std::string& uiType) const {
    std::vector<TriggerValueObject> objects;
    for (auto& choice : ProjectObjectChoices(project_, uiType))
        objects.push_back({std::move(choice.rawcode), std::move(choice.name), std::move(choice.searchName)});
    return objects;
}

} // namespace War3Map::Modules
