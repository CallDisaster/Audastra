#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>
#include "War3MapCore/Services/ObjectCommands.h"

#include <functional>
#include <optional>
#include <vector>

namespace War3Map::QtProject { class EditorProject; }
namespace War3Map::QtApp {

// 在所属线程调用；持有空文档等上下文的生命周期，复用物编宿主的完整来源检查。
using LiveObjectContextProvider = std::function<Result<Services::ObjectCommandContext>(ObjectData::ObjectType)>;
[[nodiscard]] LiveObjectContextProvider MakeLiveObjectContextProvider(
    QtProject::EditorProject& project, const QJsonObject& currentIdentity);

// 要删的物体都查过，只差作者点头：查到的都在这里，问作者时照着列。
struct ObjectDeletionRequest {
    std::vector<Services::ObjectDeletionAssessment> assessments;
    QStringList unreadScripts;
};

// 可信 GUI 适配：不访问控件，只使用 EditorProject 和原有对象撤销命令。
// needsAuthor：objects_delete 只差作者点头时写进这里；返回的仍是“没有删除，要作者决定”。
[[nodiscard]] QJsonObject InvokeLiveObjectTool(QtProject::EditorProject& project,
    const QString& name, const QJsonObject& arguments, const QJsonObject& currentIdentity,
    std::optional<ObjectDeletionRequest>* needsAuthor = nullptr);

} // namespace War3Map::QtApp
