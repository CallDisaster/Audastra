#pragma once

#include <QList>
#include <QMetaObject>
#include <QString>
#include <QUndoCommand>
#include <QUndoStack>

#include <memory>

namespace War3Map::QtApp {

// 插件执行（操作或插件 Agent 工具）前后的撤销栈：失败时撤回这次新增的修改，成功时给新增的撤销项标上插件名。
// 按执行前的栈顶命令找新增的项，不按位置：撤销栈有上限，满了再加会丢最老的一条、位置不变。
// 栈顶命令要连续加满上限才会被挤掉，之后新命令可能用到它的地址，所以同时数这次加了几次；加满上限时栈里全是新的。
class PluginUndoMark {
public:
    explicit PluginUndoMark(QList<QUndoStack*> stacks) : stacks_(std::move(stacks)) {
        for (auto* stack : stacks_) {
            Entry entry;
            entry.top = stack && stack->index() > 0 ? stack->command(stack->index() - 1) : nullptr;
            entry.pushes = std::make_shared<int>(0);
            if (stack) {
                entry.connection = QObject::connect(stack, &QUndoStack::indexChanged,
                    [pushes = entry.pushes, last = std::make_shared<int>(stack->index())](int index) {
                        // 往前走或原地（满了以后再加、合并进栈顶）都算一次加；往回是撤销。
                        if (index >= *last) ++*pushes;
                        *last = index;
                    });
            }
            entries_.push_back(entry);
        }
    }
    ~PluginUndoMark() {
        for (const auto& entry : entries_) QObject::disconnect(entry.connection);
    }
    PluginUndoMark(const PluginUndoMark&) = delete;
    PluginUndoMark& operator=(const PluginUndoMark&) = delete;

    // 第 i 个栈这次新增、现在还在栈里的项数。
    [[nodiscard]] int Added(qsizetype i) const {
        auto* stack = stacks_.value(i);
        if (!stack) return 0;
        const auto& entry = entries_[i];
        const int limit = stack->undoLimit();
        if (limit > 0 && *entry.pushes >= limit) return stack->index();
        for (int at = stack->index() - 1; at >= 0; --at)
            if (stack->command(at) == entry.top) return stack->index() - 1 - at;
        if (!entry.top) return stack->index();
        return 0;  // 执行前的栈顶在当前位置之后：这次没有新增，只是撤销了
    }

    // 这次的修改有没有撤不回的部分（撤回前查）：加的次数多于上限（最早的被挤掉了）；或者加过却数不到新增项
    // （合并进了执行前的栈顶命令。现在没有命令实现 mergeWith，这是给以后加 mergeWith 的防线）。
    [[nodiscard]] bool Unrecoverable() const {
        for (qsizetype i = 0; i < stacks_.size(); ++i) {
            auto* stack = stacks_[i];
            if (!stack) continue;
            const int pushes = *entries_[i].pushes;
            if (stack->undoLimit() > 0 && pushes > stack->undoLimit()) return true;
            if (pushes > 0 && Added(i) == 0) return true;
        }
        return false;
    }

    // 撤回这次新增的项，并且不留作重做：失败的插件修改不该能用“重做”找回来。返回是否有改动。
    bool Rollback() const {
        bool changed = false;
        for (qsizetype i = 0; i < stacks_.size(); ++i) {
            const int added = Added(i);
            if (added <= 0) continue;
            auto* stack = stacks_[i];
            stack->setIndex(stack->index() - added);
            DropRedo(*stack);
            changed = true;
        }
        return changed;
    }

    // 给这次新增的项前面写上“前缀：”。命令归撤销栈所有，本身不是常量，只改显示的文字。返回是否有新增。
    bool Label(const QString& prefix) const {
        bool changed = false;
        for (qsizetype i = 0; i < stacks_.size(); ++i) {
            const int added = Added(i);
            if (added <= 0) continue;
            changed = true;
            auto* stack = stacks_[i];
            for (int at = stack->index() - added; at < stack->index(); ++at)
                if (auto* entry = const_cast<QUndoCommand*>(stack->command(at)))
                    entry->setText(QStringLiteral("%1：%2").arg(prefix, entry->text()));
        }
        return changed;
    }

private:
    // push 先删掉当前位置之后的命令；作废的命令既不执行也不进栈。push 不为作废命令发重做相关的信号，这里补发。
    static void DropRedo(QUndoStack& stack) {
        if (!stack.canRedo()) return;
        auto* discard = new QUndoCommand;
        discard->setObsolete(true);
        stack.push(discard);
        emit stack.canRedoChanged(false);
        emit stack.redoTextChanged(QString());
    }

    struct Entry {
        const QUndoCommand* top = nullptr;
        std::shared_ptr<int> pushes;
        QMetaObject::Connection connection;
    };
    QList<QUndoStack*> stacks_;
    QList<Entry> entries_;
};

} // namespace War3Map::QtApp
