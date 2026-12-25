#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

// 作者随消息给助手的本机文件。正文后面接一段固定写法的清单：交给模型、存进会话记录的都是这一份，
// 显示时只写文件名。助手只读得到作者在这个会话里亲手附上的文件；消息里写着的路径不算。
namespace War3Map::Agent {

inline constexpr qsizetype kMaximumAttachments = 8;
// 一条消息最多多少字，附件清单也算在内。
inline constexpr qsizetype kMaximumPromptChars = 65536;
// 一次交给模型多少字。上限再高，写成 JSON 后就可能超过辅助进程的单条结果上限。
inline constexpr int kAttachmentPageChars = 16000;
inline constexpr int kAttachmentPageMaximum = 30000;
inline constexpr int kAttachmentPageMinimum = 200;

struct PromptParts {
    QString text;
    QStringList files;
};

[[nodiscard]] QString ComposePrompt(const QString& text, const QStringList& files);
[[nodiscard]] PromptParts SplitPrompt(const QString& prompt);
// 会话里显示的样子：正文，再写“附件：剧情.txt、数值.xlsx”。
[[nodiscard]] QString PromptForDisplay(const QString& prompt);
// 助手读得了内容的文件：表格，或者开头一段是文字。
[[nodiscard]] bool ReadableAttachment(const QString& path);

[[nodiscard]] QJsonObject AttachmentToolDefinition();
// transcript 是这个会话的界面记录；别的 Agent 转来的消息里附的不算。读的是磁盘上现在的内容，不是附上那一刻的。
[[nodiscard]] QJsonObject ReadAttachment(const QJsonArray& transcript, const QString& path, int offset, int limit);

} // namespace War3Map::Agent
