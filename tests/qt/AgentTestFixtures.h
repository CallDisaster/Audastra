#pragma once

// Agent 控制器与多 Agent hub 测试共用的原创回环夹具：只监听本机，不访问外部站点、不使用作者凭据。

#include "AgentTypes.h"

#include <QByteArray>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QObject>
#include <QSignalSpy>
#include <QString>
#include <QTcpServer>
#include <QTcpSocket>

#include <functional>
#include <memory>

namespace AgentTestFixtures {

inline QByteArray Chunk(const QJsonArray& choices) {
    return QByteArray("data: ") + QJsonDocument(QJsonObject{{QStringLiteral("id"), QStringLiteral("fixture-stream")},
        {QStringLiteral("object"), QStringLiteral("chat.completion.chunk")}, {QStringLiteral("created"), 1},
        {QStringLiteral("model"), QStringLiteral("fixture")}, {QStringLiteral("choices"), choices}}).toJson(QJsonDocument::Compact) + "\n\n";
}

inline QByteArray TextResponse(const QString& text) {
    const QJsonObject first{{QStringLiteral("index"), 0},
        {QStringLiteral("delta"), QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), text}}},
        {QStringLiteral("finish_reason"), QJsonValue{QJsonValue::Null}}};
    const QJsonObject final{{QStringLiteral("index"), 0}, {QStringLiteral("delta"), QJsonObject{}}, {QStringLiteral("finish_reason"), QStringLiteral("stop")}};
    return Chunk({first}) + Chunk({final}) + "data: [DONE]\n\n";
}

// 只发出一段正文、不结束：配合保持连接，模拟仍在流式输出的运行。
inline QByteArray PartialTextResponse(const QString& text) {
    return Chunk({QJsonObject{{QStringLiteral("index"), 0},
        {QStringLiteral("delta"), QJsonObject{{QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("content"), text}}},
        {QStringLiteral("finish_reason"), QJsonValue{QJsonValue::Null}}}});
}

inline QByteArray ToolCallResponse(const QString& name, const QString& id, const QJsonObject& arguments) {
    const QJsonObject call{{QStringLiteral("index"), 0}, {QStringLiteral("id"), id}, {QStringLiteral("type"), QStringLiteral("function")},
        {QStringLiteral("function"), QJsonObject{{QStringLiteral("name"), name},
            {QStringLiteral("arguments"), QString::fromUtf8(QJsonDocument(arguments).toJson(QJsonDocument::Compact))}}}};
    const QJsonObject first{{QStringLiteral("index"), 0}, {QStringLiteral("delta"), QJsonObject{
        {QStringLiteral("role"), QStringLiteral("assistant")}, {QStringLiteral("tool_calls"), QJsonArray{call}}}},
        {QStringLiteral("finish_reason"), QJsonValue{QJsonValue::Null}}};
    const QJsonObject final{{QStringLiteral("index"), 0}, {QStringLiteral("delta"), QJsonObject{}}, {QStringLiteral("finish_reason"), QStringLiteral("tool_calls")}};
    return Chunk({first}) + Chunk({final}) + "data: [DONE]\n\n";
}

inline QByteArray ToolResponse(const QString& name, const QString& id) { return ToolCallResponse(name, id, QJsonObject{}); }

inline QJsonObject Tool(const QString& name) {
    return {{QStringLiteral("name"), name}, {QStringLiteral("description"), QStringLiteral("原创测试工具")},
        {QStringLiteral("inputSchema"), QJsonObject{{QStringLiteral("type"), QStringLiteral("object")},
            {QStringLiteral("properties"), QJsonObject{}}, {QStringLiteral("additionalProperties"), false}}}};
}

class SseFixture final : public QObject {
public:
    SseFixture() {
        connect(&server, &QTcpServer::newConnection, this, [this] {
            while (server.hasPendingConnections()) {
                auto* socket = server.nextPendingConnection();
                auto buffer = std::make_shared<QByteArray>();
                auto handled = std::make_shared<bool>(false);
                connect(socket, &QTcpSocket::disconnected, socket, &QObject::deleteLater);
                connect(socket, &QTcpSocket::readyRead, socket, [this, socket, buffer, handled] {
                    buffer->append(socket->readAll());
                    if (*handled) return;
                    const auto boundary = buffer->indexOf("\r\n\r\n");
                    if (boundary < 0) return;
                    const auto header = buffer->left(boundary);
                    qint64 length = -1;
                    for (auto line : header.split('\n')) {
                        line = line.trimmed();
                        if (line.toLower().startsWith("content-length:")) length = line.mid(15).trimmed().toLongLong();
                    }
                    if (length < 0 || buffer->size() - boundary - 4 < length) return;
                    *handled = true; headers.push_back(header);
                    const auto body = QJsonDocument::fromJson(buffer->mid(boundary + 4, length)).object();
                    bodies.push_back(body);
                    const auto index = bodies.size();
                    const auto bytes = respond ? respond(body, index) : TextResponse(QStringLiteral("已完成"));
                    socket->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nConnection: close\r\n\r\n");
                    socket->write(bytes);
                    // respond 可能顺带改 holdOpen；keepOpen 给出时按请求逐个决定。
                    const bool keep = keepOpen ? keepOpen(body, index) : holdOpen;
                    if (!keep) socket->disconnectFromHost();
                });
            }
        });
    }
    bool Start() { return server.listen(QHostAddress::LocalHost); }
    QString Url() const { return QStringLiteral("http://127.0.0.1:%1/v1").arg(server.serverPort()); }
    // 是否收到过正文含 needle 的请求。
    bool Received(const QString& needle) const {
        const auto bytes = needle.toUtf8();
        for (const auto& body : bodies) if (QJsonDocument(body).toJson(QJsonDocument::Compact).contains(bytes)) return true;
        return false;
    }
    QTcpServer server;
    QList<QJsonObject> bodies;
    QList<QByteArray> headers;
    std::function<QByteArray(const QJsonObject&, qsizetype)> respond;
    std::function<bool(const QJsonObject&, qsizetype)> keepOpen;
    bool holdOpen = false;
};

inline War3Map::Agent::AgentSettings Settings(const QString& url) {
    War3Map::Agent::AgentSettings settings;
    settings.aiEnabled = true; settings.allowEdits = true; settings.allowSave = true;
    War3Map::Agent::ProviderSettings provider;
    provider.id = QStringLiteral("fixture-provider"); provider.name = QStringLiteral("独立回环测试");
    provider.baseUrl = url; provider.credentialRef = QStringLiteral("fixture-credential");
    War3Map::Agent::ModelSettings model; model.id = QStringLiteral("fixture"); provider.models = {model}; settings.providers = {provider};
    return settings;
}

inline bool HasEvent(const QSignalSpy& events, const QString& type) {
    for (const auto& arguments : events) if (arguments.front().toJsonObject().value(QStringLiteral("type")).toString() == type) return true;
    return false;
}

inline QJsonObject LastEvent(const QSignalSpy& events, const QString& type) {
    for (auto iterator = events.crbegin(); iterator != events.crend(); ++iterator) {
        const auto event = iterator->front().toJsonObject();
        if (event.value(QStringLiteral("type")).toString() == type) return event;
    }
    return {};
}

} // namespace AgentTestFixtures
