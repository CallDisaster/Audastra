#include "LiveObjectTools.h"
#include "EditorProject.h"
#include "ObjectContextProvider.h"
#include "ObjectPlanCommit.h"
#include "McpObjectTools.h"
#include "McpToolInternal.h"

#include "War3MapCore/Feedback/RunLog.h"
#include "War3MapCore/MapArchiveSession.h"
#include "War3MapCore/MapData/MapDataEditSession.h"
#include "War3MapCore/Mpq/MpqArchive.h"
#include "War3MapCore/ObjectData/NativeObjectCodec.h"
#include "War3MapCore/Workspace.h"

#include <array>
#include <memory>
#include <optional>

namespace War3Map::QtApp {
namespace {
using namespace ObjectData;
using QtProject::EditorProject;

class LiveObjectHost {
public:
    LiveObjectHost(EditorProject& project, QJsonObject identity, std::optional<ObjectDeletionRequest>* needsAuthor)
        : project_(project), identity_(std::move(identity)), context_(QtProject::MakeObjectContextProvider(project)),
          needsAuthor_(needsAuthor) {}
    Mcp::ObjectToolHost Host() {
        return {
            [this] {
                return QJsonObject{{"project_identity", identity_.value("project_identity")},
                    {"revision", QString::number(project_.editRevision_.Revision())}};
            },
            [this](ObjectType type) { return Context(type); },
            [this](const Services::ObjectCommandPlan& plan) { return Commit(plan); },
            [this](const ObjectKey& key, std::span<const ObjectKey> together) {
                if (!scripts_) scripts_ = project_.CaptureDeletionScripts(); // 一次删几个时只读一遍
                return project_.AssessDeletion(key, &*scripts_, together);
            },
            [this](std::vector<Services::ObjectDeletionAssessment> found) {
                if (needsAuthor_) *needsAuthor_ = ObjectDeletionRequest{std::move(found), scripts_ ? scripts_->unread : QStringList{}};
            },
            [this](const ObjectKey& key) { return project_.ObjectTip(key.type, key.rawcode); }
        };
    }
    Result<Services::ObjectCommandContext> Context(ObjectType type) {
        RunLog::SlowScope slowScope("物编工具：准备上下文");
        return context_(type);
    }
private:
    Status Commit(const Services::ObjectCommandPlan& plan) {
        // 先按查询时的工程修订拒绝过期上下文，再交给共用提交（核对当前文档并入该分类撤销栈）。
        const auto current = Context(plan.subject.type);
        if (!current.Succeeded()) return {current.diagnostics};
        {
            RunLog::SlowScope slowFingerprint("物编工具：核对文档指纹");
            if (!current.value->document || current.value->document->DocumentFingerprint() != plan.before.DocumentFingerprint())
                return Status::Failure("Object.Live", "OBJECT_PLAN_STALE", "命令不属于当前物编文档；地图未修改。");
        }
        RunLog::SlowScope slowCommit("物编工具：提交修改（含界面通知）");
        return QtProject::CommitObjectCommandPlan(project_, plan);
    }
    EditorProject& project_;
    QJsonObject identity_;
    QtProject::ObjectContextProvider context_;
    std::optional<EditorProject::DeletionScripts> scripts_;
    std::optional<ObjectDeletionRequest>* needsAuthor_;
};
} // namespace

LiveObjectContextProvider MakeLiveObjectContextProvider(EditorProject& project, const QJsonObject& currentIdentity) {
    Q_UNUSED(currentIdentity);
    return QtProject::MakeObjectContextProvider(project);
}

QJsonObject InvokeLiveObjectTool(EditorProject& project, const QString& name, const QJsonObject& arguments,
    const QJsonObject& currentIdentity, std::optional<ObjectDeletionRequest>* needsAuthor) {
    LiveObjectHost host(project, currentIdentity, needsAuthor);
    return Mcp::InvokeObjectTool(name, arguments, host.Host());
}

} // namespace War3Map::QtApp
