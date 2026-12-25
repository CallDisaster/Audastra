#pragma once

#include <QJsonObject>
#include <QList>
#include <QString>

#include <optional>

namespace War3Map::Agent {

struct WaitingPrompt {
    QString id, text, providerId, modelId;
    bool steering = false; // 已经交给正在跑的这一轮，模型还没看到
    bool urgent = false;   // 引导没赶上这一轮：一空下来就发，停止之后也发
};

// 作者在助手忙着的时候写下的消息，每个会话一份：引导的交给正在跑的这一轮，排队的等这一轮结束再发。
// 只管顺序和去留；什么时候能发由 AgentHub 决定。
class PromptQueue final {
public:
    void Append(WaitingPrompt prompt);
    // 引导：handed 为真是这一轮接下了，否则排在最前面，一空下来就发。
    void Steer(WaitingPrompt prompt, bool handed);
    // 模型看到了这条引导。
    void Delivered(const QString& id);
    // 模型没看到这条引导：这一轮正常结束就接着发，被停下或失败时等作者决定。
    void Returned(const QString& id, bool endedWell);
    // 一轮结束：正常结束接着发下一条，被停下或失败时先停在这里。
    void RoundEnded(bool well) { paused_ = !well; }
    // 按了停止、换地图、关闭助手：现在等着的都不自己发。
    void Hold();
    // 现在该发的那条；没有时为空。引导还没有着落时谁都不发。
    [[nodiscard]] std::optional<WaitingPrompt> Next() const;
    // 取走一条；已经交给这一轮的取不走。
    std::optional<WaitingPrompt> Take(const QString& id);
    // 没能开始：放回最前面，等作者决定。
    void PutBack(WaitingPrompt prompt);
    // 接过另一份里的全部，排在后面；那一份停住了，这边也停住。
    void Adopt(PromptQueue other) { items_.append(std::move(other.items_)); paused_ = paused_ || other.paused_; }
    [[nodiscard]] bool Empty() const { return items_.isEmpty(); }
    // 给窗口的 prompt_queue 事件。
    [[nodiscard]] QJsonObject Event(bool running) const;

private:
    QList<WaitingPrompt> items_;
    bool paused_ = false;
};

} // namespace War3Map::Agent
