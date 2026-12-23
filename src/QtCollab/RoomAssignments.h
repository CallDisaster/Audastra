#pragma once

#include "RoomSession.h"

#include <QObject>
#include <QString>

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace War3Map::QtCollab {

// 任务清单里“请谁做”的那部分：别人请本机时先问作者；作者答应交给内置 AI 的，开一轮让它做，做完把结果写回清单。
// 本机请别人做的，有了结果告诉作者。
class RoomAssignments final : public QObject {
    Q_OBJECT
public:
    struct Assistant {
        // 在后台开一轮，返回会话编号；开始不了时为空，原因写进 error。
        std::function<QString(const QString& title, const QString& text, QString& error)> start;
        std::function<void(const QString& session)> stop, show;
    };
    using Actions = std::vector<std::pair<std::string, QString>>;
    using Notify = std::function<void(const char* key, int level, const QString& title, const QString& text, Actions actions)>;
    enum class Answer { Take, Trust, Decline }; // Trust：同意，这个人这次联机里再请就不问了

    RoomAssignments(RoomSession& session, Assistant assistant, Notify notify, std::function<void(const std::string& key)> withdraw, QObject* parent = nullptr);

    void Accept(std::uint64_t task, bool agent);
    // 通知上写着哪一件，按钮就只对那一件有效。
    [[nodiscard]] bool Asked(Answer answer) const;
    void Reply(Answer answer);
    [[nodiscard]] bool CanShowAssistant() const { return !lastSession_.isEmpty(); }
    void ShowAssistant() const { if (assistant_.show) assistant_.show(lastSession_); }
    void AssistantFinished(const QString& session, bool success, const QString& answer);

private:
    void Changed();
    void Ended();
    void Ask();
    void Start(const Collab::RoomTask& task);
    void NoteResult(const Collab::RoomTask& before, const Collab::RoomTask* now);
    [[nodiscard]] const Collab::RoomTask* Find(std::uint64_t id) const;
    [[nodiscard]] bool OwnAssistantHas(const Collab::RoomTask& task) const;

    RoomSession& session_;
    Assistant assistant_;
    Notify notify_;
    std::function<void(const std::string&)> withdraw_;
    std::map<std::uint64_t, Collab::RoomTask> known_; // 上次看到的清单
    std::map<std::uint64_t, QString> working_;        // 本机的 AI 正在做的事和它的会话
    std::set<std::uint64_t> accepted_;                // 作者答应交给 AI、还没领到的
    std::set<std::uint32_t> trusted_;
    std::uint64_t asking_ = 0;                        // 通知上问的是哪一件
    QString lastSession_;
};

} // namespace War3Map::QtCollab
