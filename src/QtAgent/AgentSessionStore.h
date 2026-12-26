#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QList>
#include <QString>

#include <functional>
#include <optional>

class QDateTime;
class QFileInfo;

namespace War3Map::Agent {

// 会话身份只绑定地图；messages 为发给模型的平衡表层，transcriptLog 为只增不减的完整用户/工具/压缩历史。
struct AgentSession {
    QString id;
    QString mapIdentity;
    QString title;
    QString createdAt;
    QString updatedAt;
    QString providerId;
    QString modelId;
    QJsonArray messages;
    QString migratedFrom;
    QJsonArray transcriptLog;
    QJsonObject lastUsage;
    QJsonObject usageTotals; // 本会话所有请求的用量累计
};

// 会话列表里的一行。
struct AgentSessionHeading {
    QString id;
    QString title;
    QString updatedAt;
    QString providerId;
    QString modelId;
};

// 把一次请求的用量加进会话累计：次数、输入总量、缓存命中、缓存写入、输出。
[[nodiscard]] QJsonObject AddedUsage(QJsonObject totals, const QJsonObject& usage);

// 界面会话列表里的一行。
[[nodiscard]] QJsonObject ConversationRow(const AgentSessionHeading& heading);

[[nodiscard]] bool IsCompleteAgentTranscript(const QJsonArray& messages);
[[nodiscard]] bool IsHiddenAgentMessage(const QJsonObject& message);
[[nodiscard]] QString AgentMessageText(const QJsonObject& message);

// 有界原子存储；旧版单文件按身份只读复制，保留作者原历史。
class AgentSessionStore final {
public:
    explicit AgentSessionStore(QString directory);
    [[nodiscard]] static QString MapHash(const QString& mapIdentity);
    [[nodiscard]] static QString LegacyBinding(const QString& map, const QString& provider, const QString& model);
    [[nodiscard]] QString SessionPath(const QString& mapIdentity, const QString& id) const;
    [[nodiscard]] QList<AgentSession> List(const QString& mapIdentity, QString* error = nullptr,
        QString* warning = nullptr) const;
    // 和 List 列出的相同，只有标题这些。文件没变过的不再打开：每轮做完都要刷新列表，一张图的会话加起来可以有几十兆。
    [[nodiscard]] QList<AgentSessionHeading> Headings(const QString& mapIdentity, QString* error = nullptr,
        QString* warning = nullptr) const;
    [[nodiscard]] std::optional<AgentSession> Read(const QString& mapIdentity, const QString& id,
        QString* error = nullptr) const;
    [[nodiscard]] std::optional<AgentSession> Create(const QString& mapIdentity, QString* error = nullptr) const;
    // writtenLog 返回实际写出的 transcript_log（超预算时为裁剪后的版本），调用方据此替换内存副本。
    [[nodiscard]] bool Save(const AgentSession& session, QString* error = nullptr, QJsonArray* writtenLog = nullptr) const;
    [[nodiscard]] bool Rename(const QString& mapIdentity, const QString& id, const QString& title,
        QString* error = nullptr) const;
    [[nodiscard]] bool Archive(const QString& mapIdentity, const QString& id, QString* error = nullptr) const;
    // 放进系统回收站。从旧版文件迁移来的，原文件一起放进去，免得下次打开地图又迁移一份。磁盘没有回收站时不删。
    [[nodiscard]] bool Recycle(const QString& mapIdentity, const QString& id, QString* error = nullptr) const;
    // 每一轮的任务记录写在哪。完整的对话会话里都有，它只在出了问题时用来查；会话放进回收站时直接删掉。
    [[nodiscard]] QString RunRecordPath(const QString& id, const QString& run) const;
    // 放了三十天的任务记录清掉，返回清了几份。
    int RemoveOldRunRecords(const QDateTime& now) const;
    [[nodiscard]] bool MigrateLegacy(const QString& mapIdentity, QString* error = nullptr,
        const QString& legacyMapIdentity = {}) const;

private:
    // 从最近存过的读起，在预算内逐个交给 read；读不出来的计入跳过。
    void Walk(const QString& mapIdentity, QString* error, QString* warning,
        const std::function<bool(const QFileInfo& file, QString* error)>& read) const;
    QString directory_;
};

} // namespace War3Map::Agent
