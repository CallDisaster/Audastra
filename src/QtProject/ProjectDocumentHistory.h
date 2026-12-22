#pragma once

#include "War3MapCore/Types.h"

#include <QByteArray>
#include <QMetaObject>
#include <QPointer>
#include <QString>

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

class QUndoCommand;
class QUndoStack;

namespace War3Map::Trigger { struct EncodedTriggerDocument; }

namespace War3Map::QtProject {
class EditorProject;

// 将现有撤销栈的文档状态持久化。不执行命令，也不创建另一条会话内的编辑路径。
class ProjectDocumentHistory {
public:
    static constexpr std::size_t MaximumBytes = 64u * 1024u * 1024u;
    static constexpr auto Member = "overlay/editor/document-history.bin";
    explicit ProjectDocumentHistory(EditorProject& project);
    ~ProjectDocumentHistory();

    void Reset();
    void ResetTriggers();
    // 停用期间不记录状态，写出的工程没有撤销步骤；恢复时从当前状态重新开始记。
    void Suspend(bool on);
    void RefreshSavedObjects();
    [[nodiscard]] bool NeedsCapture(std::size_t scope) const;
    static std::optional<std::string> TriggerFingerprint(const EditorProject& project,
        Trigger::EncodedTriggerDocument* bytes = nullptr);
    void RecordTrigger(const Trigger::EncodedTriggerDocument* bytes);
    void RecordObject(std::size_t type, const std::vector<std::byte>* bytes);
    [[nodiscard]] std::uint64_t Revision() const noexcept { return revision_; }
    [[nodiscard]] Result<std::vector<std::byte>> Freeze() const;
    [[nodiscard]] Status Install(std::span<const std::byte> bytes);

private:
    struct State {
        QByteArray first, second, extra;
        QByteArray assets;
        [[nodiscard]] std::size_t Bytes() const noexcept;
        bool operator==(const State&) const = default;
    };
    struct Track {
        QPointer<QUndoStack> stack;
        QMetaObject::Connection connection;
        std::vector<const QUndoCommand*> commands;
        std::vector<std::optional<State>> states;
        std::size_t index = 0;
        bool prefixLost = false;
        bool limitReported = false;
    };

    struct Encoding {
        const Trigger::EncodedTriggerDocument* trigger = nullptr;
        const std::vector<std::byte>* object = nullptr;
    };
    [[nodiscard]] std::optional<State> Capture(std::size_t scope, Encoding bytes) const;
    [[nodiscard]] std::optional<QByteArray> Context(std::size_t scope) const;
    [[nodiscard]] bool MatchesStack(const Track& track) const;
    [[nodiscard]] bool ContextMatches(std::size_t scope, const State& state) const;
    // initial 是已经算好的当前状态（内层为空表示不能记录）；不给时在这里算。
    void Attach(std::size_t scope, QUndoStack* stack, std::optional<std::optional<State>> initial = {});
    void Observe(std::size_t scope, Encoding bytes, bool refresh = false);
    void EnforceBudget(std::size_t keepScope, std::size_t keepIndex);
    void ReportLimit(std::size_t scope);

    EditorProject& project_;
    std::array<Track, 8> tracks_;
    // 世界、地图设置、声音三个地图数据撤销栈各自报告撤销预算。
    std::array<QMetaObject::Connection, 3> mapConnections_;
    std::array<const QUndoCommand*, 3> firstMapCommands_{};
    std::uint64_t revision_ = 0;
    bool installing_ = false;
    bool suspended_ = false;
};

} // namespace War3Map::QtProject
