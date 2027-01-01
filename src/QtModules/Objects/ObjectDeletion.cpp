#include "ObjectModule.h"
#include "ObjectModuleShared.h"
#include "Widgets/ObjectTreeBrowser.h"

#include "DeletionReportText.h"
#include "EditorProject.h"
#include "Modules/ModuleHost.h"
#include "ObjectClassification.h"
#include "ObjectNames.h"
#include "ObjectPlanCommit.h"
#include "War3MapCore/ObjectData/LniObjectCodec.h"
#include "War3MapCore/ObjectData/ObjectFieldSchema.h"
#include "War3MapCore/ObjectData/ObjectReferenceIndex.h"
#include "War3MapCore/Services/ObjectCommands.h"
#include "War3MapCore/Trigger/TriggerDocument.h"

#include <QApplication>
#include <QMessageBox>
#include <QPushButton>
#include <QSortFilterProxyModel>
#include <QTableView>

#include <algorithm>
#include <optional>
#include <set>
#include <utility>

namespace War3Map::Modules {

using namespace ObjectData;
using namespace ObjectDetail;

namespace {

// 删除确认里每类最多列几处；其余只给数量，细节在物体管理里看。
constexpr qsizetype kListed = 6;

QString ObjectLabel(const QtProject::EditorProject& project, const ObjectKey& key) {
    const auto name = ResolveProjectObjectPresentation(project, key).name;
    const auto id = U8(key.rawcode);
    return name.isEmpty() || name == id ? id : QStringLiteral("%1（%2）").arg(name, id);
}

// 引用位置换成作者的说法：哪个物体的哪个字段 / 地图上放置的实例；放置类按目标合并成一行计数。
QString ReferencePlace(const QtProject::EditorProject& project, const IndexedObjectReference& reference) {
    if (reference.ownerObject) {
        const QString owner = ObjectLabel(project, *reference.ownerObject);
        if (reference.origin == IndexedReferenceOrigin::ObjectParent) return QObject::tr("%1 以它为父物体").arg(owner);
        QString field = U8(reference.fieldId);
        if (const auto* definition = project.objectFieldSchema_
                ? project.objectFieldSchema_->FindNative(reference.ownerObject->type, reference.fieldId) : nullptr;
            definition && !definition->displayName.empty())
            field = QStringLiteral("%1（%2）").arg(U8(definition->displayName), field);
        return QObject::tr("%1 的字段 %2").arg(owner, field);
    }
    const auto table = [&] { return U8(ResolveProjectStringText(project, reference.fieldId).value_or(reference.fieldId)); };
    switch (reference.origin) {
    case IndexedReferenceOrigin::Technology: return QObject::tr("地图设置的科技可用性");
    case IndexedReferenceOrigin::RandomUnitTable: return QObject::tr("地图设置的随机单位组“%1”").arg(table());
    case IndexedReferenceOrigin::RandomItemTable: return QObject::tr("地图设置的随机物品表“%1”").arg(table());
    default: return U8(reference.location);
    }
}

bool Placement(const IndexedObjectReference& reference) {
    return !reference.ownerObject && reference.placementIndex.has_value();
}

void AppendList(QString& body, const QStringList& rows, qsizetype total) {
    for (qsizetype i = 0; i < std::min(rows.size(), kListed); ++i) body += QStringLiteral("\n• ") + rows[i];
    if (total > kListed) body += QObject::tr("\n……另有 %1 处").arg(total - kListed);
}

QString MapChangedWhileAsking() { return QObject::tr("等作者确认的时候地图换了或者重新打开过，没有删除。"); }

Services::ObjectCommandContext DeletionContext(const QtProject::EditorProject& project, ObjectType type) {
    Services::ObjectCommandContext context;
    context.type = type;
    context.document = project.objectDocuments_[static_cast<std::size_t>(type)].get();
    context.standard = project.standardCatalog_.get();
    context.schema = project.objectFieldSchema_.get();
    return context;
}

} // namespace

// 删之前查到的。作者点头之前看的就是这些。
struct ObjectModule::Deletion {
    ObjectType type{};
    QStringList targets;
    std::vector<Services::ObjectDeletionAssessment> assessments;
    QStringList refusals; // 还有地方确定在用：不能删
    Status problem;       // 来源读不全、原版物体这类，作者也判断不了
    QString findings;     // 可能在用的、查不到的地方
};

// 助手来问的那一个。窗口开着的时候作者照常编辑，答的时候先看地图改过没有。
struct ObjectModule::DeletionQuestion {
    Deletion deletion;
    QString text; // 作者看到的
    std::optional<std::pair<std::uint64_t, std::uint64_t>> stamp;
    std::function<void(const Status&)> answer;
    QPointer<QMessageBox> box;
};

// 第几次打开的地图、改到了哪一步。记不准的时候为空，当作改过。
std::optional<std::pair<std::uint64_t, std::uint64_t>> ObjectModule::EditStamp() const {
    if (!project_->editTrackingReady_ || project_->editTrackingFailed_) return std::nullopt;
    return std::pair{project_->editRevision_.Generation(), project_->editRevision_.Revision()};
}

ObjectModule::Deletion ObjectModule::ReviewDeletion(ObjectType type, const QStringList& targets) const {
    const auto scripts = project_->CaptureDeletionScripts();
    std::vector<ObjectKey> subjects;
    for (const auto& id : targets) subjects.push_back({type, id.toStdString()});
    std::vector<Services::ObjectDeletionAssessment> assessments;
    for (const auto& subject : subjects) assessments.push_back(project_->AssessDeletion(subject, &scripts, subjects));
    return ReviewDeletion(std::move(assessments), scripts.unread);
}

ObjectModule::Deletion ObjectModule::ReviewDeletion(
    std::vector<Services::ObjectDeletionAssessment> assessments, const QStringList& unreadScripts) const {
    Deletion deletion;
    deletion.type = assessments.front().subject.type;
    QStringList possible, gui, scripts;
    qsizetype guiTotal = 0, scriptTotal = 0;
    for (const auto& assessment : assessments) {
        deletion.targets << U8(assessment.subject.rawcode);
        const QString label = ObjectLabel(*project_, assessment.subject);
        const auto list = [&](QStringList& rows, const std::vector<IndexedObjectReference>& references) {
            qsizetype placed = 0;
            for (const auto& reference : references) {
                if (Placement(reference)) { ++placed; continue; }
                const auto row = tr("%1：%2").arg(label, ReferencePlace(*project_, reference));
                if (!rows.contains(row)) rows << row; // 同一个字段的各级只说一次
            }
            if (placed != 0) rows << tr("%1：地图上放置了 %2 处").arg(label).arg(placed);
        };
        list(deletion.refusals, assessment.objectReferences.definite);
        list(possible, assessment.objectReferences.possible);
        std::set<std::string> owners;
        for (const auto& usage : assessment.untypedGuiReferences)
            if (owners.insert(usage.ownerId).second) gui << tr("%1：触发器“%2”").arg(label, U8(usage.owner));
        guiTotal += static_cast<qsizetype>(owners.size());
        for (const auto& hint : assessment.scriptHints) scripts << tr("%1：%2").arg(label, QtProject::ScriptPlaceText(*project_, hint.source, hint.line));
        scriptTotal += static_cast<qsizetype>(assessment.scriptHintCount);
    }
    // 来源读不全、原版物体等作者也判断不了的情况在这里就拒绝，不去问。
    for (const auto& assessment : assessments) {
        const auto plan = Services::PlanObjectDeletion(DeletionContext(*project_, deletion.type), assessment.subject.rawcode, assessment);
        if (!plan.diagnostics.empty() && plan.diagnostics.front().code == Services::kObjectDeletionNeedsAuthor) continue;
        deletion.problem.diagnostics = plan.diagnostics;
        break;
    }
    if (const auto total = possible.size() + guiTotal + scriptTotal; total == 0) {
        deletion.findings = tr("\n\n没有找到引用。");
    } else {
        deletion.findings = tr("\n\n没有找到确定的引用，但下面这些地方出现了同样的编号，不能确定是不是在用它：");
        AppendList(deletion.findings, possible + gui + scripts, total);
    }
    // 这些地方和具体是哪个物体无关，同一批只列一次。
    if (const auto& any = assessments.front(); any.computedIdCount != 0) {
        deletion.findings += tr("\n\n下面这些地方运行时才算出编号，看不出会不会用到：");
        QStringList places;
        for (const auto& place : any.computedIds) places << QtProject::ComputedIdPlaceText(*project_, place);
        AppendList(deletion.findings, places, static_cast<qsizetype>(any.computedIdCount));
    }
    if (!unreadScripts.isEmpty()) {
        deletion.findings += tr("\n\n这些脚本没能读出来，没有检查：");
        AppendList(deletion.findings, unreadScripts, unreadScripts.size());
    }
    deletion.findings += tr("\n删除后可以撤销。");
    deletion.assessments = std::move(assessments);
    return deletion;
}

QString ObjectModule::DeletionSubject(const Deletion& deletion) const {
    return deletion.targets.size() == 1 ? ObjectLabel(*project_, {deletion.type, deletion.targets.front().toStdString()})
                                        : tr("%1 个自定义物体").arg(deletion.targets.size());
}

// 作者点了头：整批算出删掉以后的样子，一次撤销放回全部。
Result<Services::ObjectCommandPlan> ObjectModule::PlanDeletion(const Deletion& deletion) const {
    using Plan = Result<Services::ObjectCommandPlan>;
    const auto* document = project_->objectDocuments_[static_cast<std::size_t>(deletion.type)].get();
    if (!document) return Plan::Failure("Object", "OBJECT_NOT_IN_MAP", "地图里已经没有这类物体。");
    const QString label = deletion.targets.size() == 1 ? tr("删除物体 %1").arg(deletion.targets.front())
                                                       : tr("删除 %1 个物体").arg(deletion.targets.size());
    Services::ObjectCommandPlan whole{deletion.assessments.front().subject, *document, *document, {}, label.toStdString()};
    for (const auto& assessment : deletion.assessments) {
        auto context = DeletionContext(*project_, deletion.type);
        context.document = &whole.after;
        auto plan = Services::PlanConfirmedObjectDeletion(context, assessment.subject.rawcode, assessment, true);
        if (!plan.Succeeded()) return plan;
        whole.after = std::move(plan.value->after);
    }
    return Plan::Success(std::move(whole));
}

void ObjectModule::DeleteSelectedObject() {
    const int index = currentObjectType_;
    if (index < 0 || index >= static_cast<int>(project_->objectDocuments_.size())) return;
    const auto type = static_cast<ObjectType>(index);
    // 目录多选优先；列表页只删当前行。原版物体不能删，只出现在目录里时不进入候选。
    QStringList targets = SelectedCustomObjects();
    if (targets.isEmpty() && objectListView_ && objectFilter_) {
        const auto current = objectListView_->currentIndex();
        const auto* object = current.isValid() ? objectListModel_->ObjectAt(objectFilter_->mapToSource(current).row()) : nullptr;
        if (object && object->parentRawcode) targets << U8(object->key.rawcode);
    }
    if (targets.isEmpty()) {
        ShowStatus(tr("只能删除地图里的自定义物体"), 5000);
        return;
    }
    if (!EnsureObjectDocument(index)) return;

    const QString title = tr("删除物体");
    const auto fail = [this](const std::vector<Diagnostic>& diagnostics) {
        project_->AddDiagnostics(diagnostics);
        ShowStatus(tr("未删除：%1").arg(diagnostics.empty() ? tr("删除失败") : U8(diagnostics.front().message)), 8000);
    };
    auto stamp = EditStamp();
    auto deletion = ReviewDeletion(type, targets);
    for (QString asked;;) {
        const QString subject = DeletionSubject(deletion);
        if (!deletion.refusals.isEmpty()) {
            QString body = tr("不能删除%1，它还在被使用：").arg(subject);
            AppendList(body, deletion.refusals, deletion.refusals.size());
            body += tr("\n\n先改掉这些引用再删除。");
            project_->AddDiagnostic(tr("警告"), tr("物体数据"), QStringLiteral("OBJECT_DELETE_REFERENCED"), body);
            ShowStatus(tr("未删除：物体还在被使用"), 7000);
            if (confirm_) {
                (void)confirm_(title, body, false);
                return;
            }
            QMessageBox box(QMessageBox::Warning, title, body, QMessageBox::NoButton, page_);
            QPushButton* show = box.addButton(tr("查看引用"), QMessageBox::ActionRole);
            box.addButton(tr("关闭"), QMessageBox::RejectRole);
            box.exec();
            if (box.clickedButton() == show && host_)
                host_->Navigate({"manager", "object", Kind(type) + ':' + targets.front(), {}});
            return;
        }
        if (!deletion.problem.Succeeded()) return fail(deletion.problem.diagnostics);
        const QString body = tr("删除%1？").arg(subject) + deletion.findings;
        if (body == asked) break; // 问的时候地图改过，查到的还是这些
        bool accepted = false;
        if (confirm_) {
            accepted = confirm_(title, body, true);
        } else {
            QMessageBox box(QMessageBox::Question, title, body, QMessageBox::NoButton, page_);
            QPushButton* remove = box.addButton(tr("删除"), QMessageBox::DestructiveRole);
            QPushButton* cancel = box.addButton(tr("取消"), QMessageBox::RejectRole);
            box.setDefaultButton(cancel);
            box.exec();
            accepted = box.clickedButton() == remove;
        }
        if (!accepted) return;
        const auto now = EditStamp();
        if (stamp && stamp == now) break;
        if (stamp && now && stamp->first != now->first) return; // 已经是另一次打开的地图
        asked = body; stamp = now;
        deletion = ReviewDeletion(type, targets);
    }
    auto plan = PlanDeletion(deletion);
    if (!plan.Succeeded()) return fail(plan.diagnostics);
    const QString subject = DeletionSubject(deletion);
    CommitObjectCreation(index, std::move(plan.value->after), {}, U8(plan.value->label));
    ShowStatus(tr("已删除%1").arg(subject), 5000);
}

bool ObjectModule::AskToDelete(QWidget* window, std::vector<Services::ObjectDeletionAssessment> assessments,
    const QStringList& unreadScripts, std::function<void(const Status&)> answer) {
    const auto refuse = [&](const char* code, const QString& why) { answer(Status::Failure("Object", code, why.toStdString())); return false; };
    if (assessments.empty()) return refuse("OBJECT_DELETE_EMPTY", tr("没有说要删哪个物体。"));
    if (deletionQuestion_) return refuse("OBJECT_DELETE_ASKING", tr("已经有一个删除在等作者确认，等作者答了再来。"));
    QString why;
    if (!EnsureObjectDocument(static_cast<int>(assessments.front().subject.type), &why)) return refuse("OBJECT_DOCUMENT_UNAVAILABLE", why);
    const auto question = deletionQuestion_ = std::make_shared<DeletionQuestion>(
        DeletionQuestion{ReviewDeletion(std::move(assessments), unreadScripts), {}, EditStamp(), std::move(answer), {}});
    if (const auto blocked = DeletionBlocked(question->deletion); !blocked.Succeeded()) { AnswerDeletion(blocked); return false; }
    question->text = DeletionRequestText(question->deletion);
    const QString title = tr("助手想删除物体");
    if (confirm_) {
        if (confirm_(title, question->text, true)) AgreeToDeletion(); else WithdrawDeletion({});
        return deletionQuestion_ != nullptr;
    }

    auto* box = new QMessageBox(QMessageBox::Question, title, question->text, QMessageBox::NoButton, window);
    question->box = box;
    box->setObjectName(QStringLiteral("objectDeletionQuestion"));
    box->setTextFormat(Qt::PlainText);
    QPushButton* remove = box->addButton(tr("删除"), QMessageBox::DestructiveRole);
    QPushButton* keep = box->addButton(tr("不删"), QMessageBox::RejectRole);
    remove->setObjectName(QStringLiteral("deletionAgree"));
    keep->setObjectName(QStringLiteral("deletionDecline"));
    box->setDefaultButton(keep);
    // 点了“删除”不一定马上删得了（正在保存、地图刚改过），窗口由下面自己收。
    QObject::disconnect(remove, &QPushButton::clicked, nullptr, nullptr);
    connect(remove, &QPushButton::clicked, this, &ObjectModule::AgreeToDeletion);
    connect(box, &QMessageBox::finished, this, [this] { WithdrawDeletion({}); });
    // 它挂着的窗口没了，也算作者没有同意；排到下一拍，整个编辑器正在关的时候就不会再来。
    connect(box, &QObject::destroyed, this, [this] { WithdrawDeletion({}); }, Qt::QueuedConnection);
    // 作者可能正在别处打字：不抢光标，按回车也只会是“不删”。
    box->setWindowModality(Qt::NonModal);
    box->setAttribute(Qt::WA_ShowWithoutActivating);
    box->show();
    box->raise();
    QApplication::alert(window ? window : box);
    return true;
}

// 助手要删的每一个都写出名字：作者没有选中它们，只说个数不知道是哪几个。
QString ObjectModule::DeletionRequestText(const Deletion& deletion) const {
    QStringList names;
    for (const auto& id : deletion.targets) names << ObjectLabel(*project_, {deletion.type, id.toStdString()});
    const QString kind = KindName(deletion.type);
    return (names.size() == 1 ? tr("助手想删除这个%1：%2。").arg(kind, names.front())
                              : tr("助手想删除这 %1 个%2：%3。").arg(names.size()).arg(kind, names.join(QStringLiteral("、")))) + deletion.findings;
}

Status ObjectModule::DeletionBlocked(const Deletion& deletion) const {
    if (deletion.refusals.isEmpty()) return deletion.problem;
    QString why = tr("没有删除%1，它还在被使用：").arg(DeletionSubject(deletion));
    AppendList(why, deletion.refusals, deletion.refusals.size());
    return Status::Failure("Object", "OBJECT_DELETE_REFERENCED", why.toStdString());
}

void ObjectModule::AgreeToDeletion() {
    const auto question = deletionQuestion_;
    if (!question) return;
    if (project_->savingMap_ || project_->mapOpening_ > 0) return ShowStatus(tr("正在保存或者打开地图，等它完了再点一次“删除”"), 5000);
    const auto fail = [this](const Status& status) {
        project_->AddDiagnostics(status.diagnostics);
        ShowStatus(tr("未删除：%1").arg(U8(status.diagnostics.front().message)), 8000);
        AnswerDeletion(status);
    };
    if (const auto now = EditStamp(); !question->stamp || question->stamp != now) {
        if (question->stamp && now && question->stamp->first != now->first) return WithdrawDeletion(MapChangedWhileAsking());
        question->deletion = ReviewDeletion(question->deletion.type, question->deletion.targets);
        question->stamp = now;
        if (const auto blocked = DeletionBlocked(question->deletion); !blocked.Succeeded()) return fail(blocked);
        const auto text = DeletionRequestText(question->deletion);
        if (std::exchange(question->text, text) != text && question->box) { // 换成现在查到的，作者看过再点一次
            question->box->setText(text);
            return ShowStatus(tr("等的时候地图改过，窗口里已经换成现在查到的"), 8000);
        }
    }
    const auto plan = PlanDeletion(question->deletion);
    if (!plan.Succeeded()) return fail(Status{plan.diagnostics});
    const QString subject = DeletionSubject(question->deletion);
    if (const auto committed = QtProject::CommitObjectCommandPlan(*project_, *plan.value); !committed.Succeeded()) return fail(committed);
    ShowStatus(tr("已删除%1").arg(subject), 5000);
    AnswerDeletion(Status::Ok());
}

void ObjectModule::MapReplaced() { WithdrawDeletion(MapChangedWhileAsking()); }

void ObjectModule::WithdrawDeletion(const QString& why) {
    if (!deletionQuestion_) return;
    AnswerDeletion(Status::Failure("Object", why.isEmpty() ? "OBJECT_DELETE_DECLINED" : "OBJECT_DELETE_WITHDRAWN",
        (why.isEmpty() ? tr("作者没有同意删除，都还在。") : why).toStdString()));
}

void ObjectModule::AnswerDeletion(const Status& status) {
    const auto question = std::exchange(deletionQuestion_, nullptr);
    if (!question) return;
    if (question->box) {
        question->box->disconnect(this);
        question->box->hide();
        question->box->deleteLater();
    }
    question->answer(status);
}

} // namespace War3Map::Modules
