#include "AgentSettingsStore.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QUrl>

#include <cmath>
#include <utility>

namespace War3Map::Agent {
namespace {

constexpr qint64 kMaximumSettingsBytes = 2 * 1024 * 1024;
constexpr qint64 kMaximumTokens = 999999999999999;

bool Fail(QString* error, const QString& message) {
    if (error != nullptr) *error = message;
    return false;
}

bool ReadBool(const QJsonObject& object, const QString& name, bool fallback, bool& result) {
    const auto value = object.value(name);
    if (value.isUndefined()) { result = fallback; return true; }
    if (!value.isBool()) return false;
    result = value.toBool();
    return true;
}

bool ReadTokens(const QJsonObject& object, const QString& name, qint64& result) {
    const auto value = object.value(name);
    if (value.isUndefined()) { result = 0; return true; }
    if (!value.isDouble()) return false;
    const double number = value.toDouble();
    if (!std::isfinite(number) || number < 0 || number > static_cast<double>(kMaximumTokens)
        || std::floor(number) != number) return false;
    result = value.toInteger();
    return true;
}

bool ReadText(const QJsonObject& object, const QString& name, QString& result) {
    const auto value = object.value(name);
    if (!value.isUndefined() && !value.isString()) return false;
    result = value.toString();
    return result.size() <= 16384;
}

bool ContainsSecretField(const QJsonObject& object) {
    for (const auto& key : object.keys()) {
        const auto lower = key.toLower();
        if (lower == QStringLiteral("api_key") || lower == QStringLiteral("apikey")
            || lower == QStringLiteral("secret") || lower == QStringLiteral("password")
            || lower == QStringLiteral("authorization") || lower == QStringLiteral("token")) return true;
    }
    return false;
}

bool IsValidPermissionTier(const QString& tier) {
    return tier == QStringLiteral("read") || tier == QStringLiteral("edit")
        || tier == QStringLiteral("save") || tier == QStringLiteral("full");
}

bool ReadThinkingList(const QJsonObject& object, const QString& name, QStringList& result) {
    result.clear();
    const auto value = object.value(name);
    if (value.isUndefined()) return true;
    if (!value.isArray()) return false;
    QStringList raw;
    for (const auto& item : value.toArray()) {
        if (!item.isString() || item.toString().size() > 64) return false;
        const QString normalized = NormalizeThinkingLevelToken(item.toString());
        if (normalized.isEmpty()) return false;
        raw.push_back(normalized);
    }
    result = NormalizeThinkingLevels(raw);
    return true;
}

QJsonArray ToJsonArray(const QStringList& list) {
    QJsonArray out;
    for (const auto& item : list) out.append(item);
    return out;
}

QJsonObject EncodeModel(const ModelSettings& model) {
    QJsonObject obj{{QStringLiteral("id"), model.id}, {QStringLiteral("name"), model.name},
        {QStringLiteral("enabled"), model.enabled}, {QStringLiteral("context_override"), model.contextOverride},
        {QStringLiteral("provider_context"), model.providerContext}, {QStringLiteral("catalog_context"), model.catalogContext},
        {QStringLiteral("max_output_tokens"), model.maxOutputTokens}, {QStringLiteral("tools_supported"), model.toolsSupported},
        {QStringLiteral("images_supported"), model.imagesSupported}};
    if (!model.providerThinkingLevels.isEmpty()) {
        obj.insert(QStringLiteral("provider_thinking_levels"), ToJsonArray(NormalizeThinkingLevels(model.providerThinkingLevels)));
    }
    if (model.thinkingLevelsCustomized) {
        obj.insert(QStringLiteral("thinking_levels_customized"), true);
        obj.insert(QStringLiteral("custom_thinking_levels"), ToJsonArray(NormalizeThinkingLevels(model.customThinkingLevels)));
    }
    const QString selected = NormalizeThinkingLevelToken(model.selectedThinkingLevel);
    if (!selected.isEmpty()) {
        obj.insert(QStringLiteral("selected_thinking_level"), selected);
    }
    return obj;
}

bool DecodeModel(const QJsonObject& object, ModelSettings& model) {
    if (ContainsSecretField(object)
        || !ReadText(object, QStringLiteral("id"), model.id)
        || !ReadText(object, QStringLiteral("name"), model.name)
        || !ReadBool(object, QStringLiteral("enabled"), true, model.enabled)
        || !ReadBool(object, QStringLiteral("tools_supported"), true, model.toolsSupported)
        || !ReadBool(object, QStringLiteral("images_supported"), false, model.imagesSupported)
        || !ReadTokens(object, QStringLiteral("context_override"), model.contextOverride)
        || !ReadTokens(object, QStringLiteral("provider_context"), model.providerContext)
        || !ReadTokens(object, QStringLiteral("catalog_context"), model.catalogContext)
        || !ReadTokens(object, QStringLiteral("max_output_tokens"), model.maxOutputTokens)
        || !ReadThinkingList(object, QStringLiteral("provider_thinking_levels"), model.providerThinkingLevels)
        || !ReadThinkingList(object, QStringLiteral("custom_thinking_levels"), model.customThinkingLevels)
        || !ReadBool(object, QStringLiteral("thinking_levels_customized"), false, model.thinkingLevelsCustomized)) {
        return false;
    }
    QString rawSelected;
    if (!ReadText(object, QStringLiteral("selected_thinking_level"), rawSelected)) return false;
    if (!rawSelected.trimmed().isEmpty()) {
        model.selectedThinkingLevel = NormalizeThinkingLevelToken(rawSelected);
        if (model.selectedThinkingLevel.isEmpty() && rawSelected.trimmed().compare(QStringLiteral("default"), Qt::CaseInsensitive) != 0) {
            return false;
        }
    }
    return true;
}

constexpr qsizetype kMaximumMcpValueChars = 4096;
constexpr qsizetype kMaximumMcpEnvNameChars = 256;

QJsonObject EncodeExternalMcp(const ExternalMcpServerSettings& server) {
    QJsonArray args;
    for (const auto& arg : server.args) args.append(arg);
    QJsonObject env;
    for (const auto& pair : server.env) env.insert(pair.first, pair.second);
    QJsonObject object{{QStringLiteral("id"), server.id},
        {QStringLiteral("name"), server.name},
        {QStringLiteral("enabled"), server.enabled},
        {QStringLiteral("transport"), server.transport},
        {QStringLiteral("command"), server.command},
        {QStringLiteral("args"), args},
        {QStringLiteral("cwd"), server.cwd},
        {QStringLiteral("env"), env},
        {QStringLiteral("url"), server.url},
        {QStringLiteral("credential_ref"), server.credentialRef},
        {QStringLiteral("minimum_permission"), server.minimumPermission}};
    if (!server.credentialEnv.isEmpty()) object.insert(QStringLiteral("credential_env"), server.credentialEnv);
    if (server.authorizationRaw) object.insert(QStringLiteral("authorization_raw"), true);
    if (!server.extraSecrets.isEmpty()) {
        QJsonArray extras;
        for (const auto& extra : server.extraSecrets)
            extras.append(QJsonObject{{QStringLiteral("id"), extra.id}, {QStringLiteral("name"), extra.name},
                {QStringLiteral("credential_ref"), extra.credentialRef}});
        object.insert(QStringLiteral("extra_credentials"), extras);
    }
    return object;
}

// 结构解码；内容规则（长度、明文密钥、地址）由 ValidateExternalMcp 统一判断。
bool DecodeExternalMcp(const QJsonObject& object, ExternalMcpServerSettings& server) {
    if (ContainsSecretField(object)) return false;
    if (!ReadText(object, QStringLiteral("id"), server.id)
        || !ReadText(object, QStringLiteral("name"), server.name)
        || !ReadBool(object, QStringLiteral("enabled"), true, server.enabled)
        || !ReadText(object, QStringLiteral("command"), server.command)
        || !ReadText(object, QStringLiteral("cwd"), server.cwd)
        || !ReadText(object, QStringLiteral("url"), server.url)
        || !ReadText(object, QStringLiteral("credential_ref"), server.credentialRef)
        || !ReadText(object, QStringLiteral("credential_env"), server.credentialEnv)
        || !ReadBool(object, QStringLiteral("authorization_raw"), false, server.authorizationRaw)) return false;
    if (object.contains(QStringLiteral("transport")) && !ReadText(object, QStringLiteral("transport"), server.transport)) return false;
    if (object.contains(QStringLiteral("minimum_permission"))
        && !ReadText(object, QStringLiteral("minimum_permission"), server.minimumPermission)) return false;
    const auto argsValue = object.value(QStringLiteral("args"));
    if (!argsValue.isUndefined()) {
        if (!argsValue.isArray() || argsValue.toArray().size() > 128) return false;
        for (const auto& item : argsValue.toArray()) {
            if (!item.isString()) return false;
            server.args.push_back(item.toString());
        }
    }
    const auto envValue = object.value(QStringLiteral("env"));
    if (!envValue.isUndefined()) {
        if (!envValue.isObject() || envValue.toObject().size() > 64) return false;
        const auto envObj = envValue.toObject();
        for (auto it = envObj.constBegin(); it != envObj.constEnd(); ++it) {
            if (!it.value().isString()) return false;
            server.env.push_back({it.key(), it.value().toString()});
        }
    }
    const auto extrasValue = object.value(QStringLiteral("extra_credentials"));
    if (!extrasValue.isUndefined()) {
        if (!extrasValue.isArray() || extrasValue.toArray().size() > kMaximumExternalMcpSecrets) return false;
        for (const auto& item : extrasValue.toArray()) {
            if (!item.isObject() || ContainsSecretField(item.toObject())) return false;
            ExternalMcpSecret extra;
            if (!ReadText(item.toObject(), QStringLiteral("id"), extra.id) || !ReadText(item.toObject(), QStringLiteral("name"), extra.name)
                || !ReadText(item.toObject(), QStringLiteral("credential_ref"), extra.credentialRef)) return false;
            server.extraSecrets.push_back(std::move(extra));
        }
    }
    return true;
}

bool IsLoopbackHost(const QString& host) {
    return host.compare(QStringLiteral("localhost"), Qt::CaseInsensitive) == 0 || QHostAddress(host).isLoopback();
}


// 单个外部 MCP 条目的全部内容规则；保存前校验与读取时的逐条校验共用，二者限制一致。
bool ValidateExternalMcp(const ExternalMcpServerSettings& server, QString* error) {
    if (server.id.isEmpty() || server.id.size() > 256)
        return Fail(error, QStringLiteral("外部 MCP 服务器 ID 为空或过长。"));
    if (server.name.trimmed().isEmpty() || server.name.size() > 256)
        return Fail(error, QStringLiteral("外部 MCP 服务器名称应为 1–256 个字符。"));
    if (!IsValidPermissionTier(server.minimumPermission))
        return Fail(error, QStringLiteral("外部 MCP 最低权限档位无效。"));
    if (server.args.size() > 128 || server.env.size() > 64 || server.credentialRef.size() > 16384)
        return Fail(error, QStringLiteral("外部 MCP 参数或环境变量数量超出限制。"));
    for (const auto& arg : server.args) {
        if (arg.size() > kMaximumMcpValueChars)
            return Fail(error, QStringLiteral("外部 MCP“%1”的单个启动参数超过 4096 个字符。").arg(server.name));
    }
    if (ExternalMcpArgsCarrySecret(server.args))
        return Fail(error, QStringLiteral("外部 MCP“%1”的启动参数疑似包含明文密钥，请改为填入鉴权密钥并设置密钥变量名。").arg(server.name));
    QSet<QString> envNames;
    for (const auto& pair : server.env) {
        if (pair.first.isEmpty() || pair.first.size() > kMaximumMcpEnvNameChars || pair.first.contains(QLatin1Char('='))
            || pair.second.size() > kMaximumMcpValueChars)
            return Fail(error, QStringLiteral("外部 MCP“%1”的环境变量名为空、过长，或取值超过 4096 个字符。").arg(server.name));
        if (ExternalMcpEnvCarriesSecret(pair.first, pair.second))
            return Fail(error, QStringLiteral("外部 MCP 环境变量不能直接存放明文密钥，请使用鉴权密钥栏保存。"));
        const QString folded = pair.first.toUpper();
        if (envNames.contains(folded))
            return Fail(error, QStringLiteral("外部 MCP“%1”的环境变量重复。").arg(server.name));
        envNames.insert(folded);
    }
    if (!server.credentialEnv.isEmpty()) {
        if (!ExternalMcpEnvironmentName(server.credentialEnv))
            return Fail(error, QStringLiteral("外部 MCP 密钥变量名只能包含字母、数字和下划线，且不以数字开头。"));
        if (envNames.contains(server.credentialEnv.toUpper()))
            return Fail(error, QStringLiteral("外部 MCP 密钥变量名与普通环境变量重名。"));
    }
    if (server.extraSecrets.size() > kMaximumExternalMcpSecrets)
        return Fail(error, QStringLiteral("外部 MCP“%1”的其他密钥超过 %2 个。").arg(server.name).arg(kMaximumExternalMcpSecrets));
    const bool http = server.transport == QStringLiteral("http");
    QSet<QString> secretIds, secretNames;
    if (!http) {
        secretNames = envNames;
        secretNames.insert((server.credentialEnv.isEmpty() ? QString::fromLatin1(kDefaultExternalMcpCredentialEnv) : server.credentialEnv).toUpper());
    }
    for (const auto& extra : server.extraSecrets) {
        if (extra.id.isEmpty() || extra.id.size() > 256 || extra.credentialRef.size() > 16384 || secretIds.contains(extra.id))
            return Fail(error, QStringLiteral("外部 MCP“%1”的其他密钥标识无效。").arg(server.name));
        secretIds.insert(extra.id);
        if (http ? !ExternalMcpHeaderName(extra.name) : !ExternalMcpEnvironmentName(extra.name))
            return Fail(error, (http ? QStringLiteral("外部 MCP“%1”的请求头名“%2”无效，或是连接自己要用的请求头。")
                : QStringLiteral("外部 MCP“%1”的密钥变量名“%2”只能包含字母、数字和下划线，且不以数字开头。"))
                .arg(server.name, extra.name.left(64)));
        if (secretNames.contains(extra.name.toUpper()))
            return Fail(error, QStringLiteral("外部 MCP“%1”的“%2”重复。").arg(server.name, extra.name));
        secretNames.insert(extra.name.toUpper());
    }
    if (server.transport == QStringLiteral("stdio")) {
        if (server.command.trimmed().isEmpty() || server.command.size() > kMaximumMcpValueChars || server.cwd.size() > kMaximumMcpValueChars)
            return Fail(error, QStringLiteral("stdio MCP 服务器必须填写启动命令，命令与工作目录不超过 4096 个字符。"));
    } else if (server.transport == QStringLiteral("http")) {
        const QUrl url(server.url);
        if (server.url.isEmpty() || server.url.size() > kMaximumMcpValueChars || !url.isValid() || url.host().isEmpty()
            || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment()
            || (url.scheme() != QStringLiteral("https") && (url.scheme() != QStringLiteral("http") || !IsLoopbackHost(url.host()))))
            return Fail(error, QStringLiteral("HTTP MCP 地址须为 HTTPS 或本机回环 HTTP，且不能包含用户名、查询参数或片段。"));
    } else {
        return Fail(error, QStringLiteral("外部 MCP 传输方式仅支持 stdio 或 http。"));
    }
    return true;
}

} // namespace

AgentSettingsStore::AgentSettingsStore(QString filePath)
    : filePath_(filePath.isEmpty()
        ? QDir(QStandardPaths::writableLocation(QStandardPaths::AppConfigLocation))
            .filePath(QStringLiteral("agent/settings.json")) : std::move(filePath)) {}

QString AgentSettingsStore::FilePath() const { return filePath_; }

bool AgentSettingsStore::Validate(const AgentSettings& settings, QString* error) {
    if (error != nullptr) error->clear();
    if (settings.mcpPort == 0) return Fail(error, QStringLiteral("MCP 端口必须在 1–65535 之间。"));
    if (settings.maxAutoSteps < 8 || settings.maxAutoSteps > 512)
        return Fail(error, QStringLiteral("单次自动运行步数上限须在 8–512 之间。"));
    if (settings.providers.size() > 128) return Fail(error, QStringLiteral("提供商设置数量超过读取预算。"));
    QSet<QString> providerIds;
    for (const auto& provider : settings.providers) {
        if (provider.id.isEmpty() || provider.id.size() > 16384 || providerIds.contains(provider.id))
            return Fail(error, QStringLiteral("提供商身份为空或重复。"));
        providerIds.insert(provider.id);
        if (provider.name.size() > 16384 || provider.credentialRef.size() > 16384 || provider.website.size() > 16384)
            return Fail(error, QStringLiteral("提供商文本超过长度预算。"));
        if (provider.protocol != QStringLiteral("openai-chat") && provider.protocol != QStringLiteral("openai-responses")
            && provider.protocol != QStringLiteral("anthropic") && provider.protocol != QStringLiteral("gemini"))
            return Fail(error, QStringLiteral("不支持所选 API 协议。"));
        if (!provider.baseUrl.isEmpty()) {
            const QUrl url(provider.baseUrl);
            if (provider.baseUrl.size() > 16384 || !url.isValid() || url.host().isEmpty()
                || (url.scheme() != QStringLiteral("https") && (url.scheme() != QStringLiteral("http")
                    || (url.host().compare(QStringLiteral("localhost"), Qt::CaseInsensitive) != 0 && !QHostAddress(url.host()).isLoopback())))
                || !url.userInfo().isEmpty() || url.hasQuery() || url.hasFragment())
                return Fail(error, QStringLiteral("API 地址须为 HTTP(S) 基础地址，不能包含用户名、密钥参数或片段。"));
        }
        if (!provider.website.isEmpty()) {
            const QUrl url(provider.website);
            if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty()
                || (url.scheme() != QStringLiteral("https") && url.scheme() != QStringLiteral("http")))
                return Fail(error, QStringLiteral("提供商网站须为有效的 HTTP(S) 地址。"));
        }
        if (provider.models.size() > 10000) return Fail(error, QStringLiteral("模型设置数量超过读取预算。"));
        QSet<QString> modelIds;
        for (const auto& model : provider.models) {
            if (model.id.isEmpty() || model.id.size() > 16384 || model.name.size() > 16384 || modelIds.contains(model.id))
                return Fail(error, QStringLiteral("同一提供商的模型 ID 为空、重复或过长。"));
            modelIds.insert(model.id);
            for (const qint64 count : {model.contextOverride, model.providerContext, model.catalogContext, model.maxOutputTokens}) {
                if (count < 0 || count > kMaximumTokens)
                    return Fail(error, QStringLiteral("模型 token 数须为非负整数，不能超过 15 位。"));
            }
            for (const auto* list : {&model.providerThinkingLevels, &model.customThinkingLevels}) {
                if (list->size() > 16) return Fail(error, QStringLiteral("思考强度档位数量超出范围。"));
                for (const auto& lv : *list) {
                    if (!IsValidThinkingLevel(NormalizeThinkingLevelToken(lv)))
                        return Fail(error, QStringLiteral("模型思考强度包含无效档位。"));
                }
            }
            if (!model.selectedThinkingLevel.trimmed().isEmpty()
                && model.selectedThinkingLevel.trimmed().compare(QStringLiteral("default"), Qt::CaseInsensitive) != 0
                && !IsValidThinkingLevel(NormalizeThinkingLevelToken(model.selectedThinkingLevel))) {
                return Fail(error, QStringLiteral("所选模型思考强度档位无效。"));
            }
        }
    }
    if (settings.externalMcpServers.size() + settings.rejectedExternalMcpServers.size() > 64)
        return Fail(error, QStringLiteral("外部 MCP 服务器数量超过 64 个预算。"));
    QSet<QString> mcpIds;
    for (const auto& server : settings.externalMcpServers) {
        if (mcpIds.contains(server.id)) return Fail(error, QStringLiteral("外部 MCP 服务器 ID 重复。"));
        mcpIds.insert(server.id);
        if (!ValidateExternalMcp(server, error)) return false;
    }
    QSet<QString> tools;
    for (const auto& tool : settings.disabledTools) {
        if (tool.isEmpty() || tool.size() > 16384 || tools.contains(tool))
            return Fail(error, QStringLiteral("工具开关中存在空名称、重复名称或过长名称。"));
        tools.insert(tool);
    }
    return true;
}

AgentSettings AgentSettingsStore::Load(QString* error, QString* warning) const {
    if (error != nullptr) error->clear();
    if (warning != nullptr) warning->clear();
    AgentSettings settings;
    if (!QFileInfo::exists(filePath_)) return settings;
    QFile file(filePath_);
    if (!file.open(QIODevice::ReadOnly) || file.size() > kMaximumSettingsBytes) {
        Fail(error, QStringLiteral("无法读取 AI 设置，或设置文件超过 2 MiB；原文件保留。"));
        return {};
    }
    QJsonParseError parseError;
    const auto document = QJsonDocument::fromJson(file.readAll(), &parseError);
    if (parseError.error != QJsonParseError::NoError || !document.isObject()) {
        Fail(error, QStringLiteral("AI 设置 JSON 损坏；原文件保留。"));
        return {};
    }
    const auto object = document.object();
    if (ContainsSecretField(object) || object.value(QStringLiteral("version")).toInt(-1) != 1) {
        Fail(error, QStringLiteral("AI 设置版本不支持，或包含明文凭据字段；不会导入密钥。"));
        return {};
    }
    if (!ReadBool(object, QStringLiteral("ai_enabled"), false, settings.aiEnabled)
        || !ReadBool(object, QStringLiteral("reduced_motion"), false, settings.reducedMotion)
        || !ReadBool(object, QStringLiteral("follow_changes"), false, settings.followChanges)
        || !ReadBool(object, QStringLiteral("allow_edits"), false, settings.allowEdits)
        || !ReadBool(object, QStringLiteral("allow_save"), false, settings.allowSave)
        || !ReadBool(object, QStringLiteral("allow_commands"), false, settings.allowCommands)
        || !ReadBool(object, QStringLiteral("mcp_enabled"), false, settings.mcpEnabled)) {
        Fail(error, QStringLiteral("AI 设置中的开关类型无效。")); return {};
    }
    const auto portValue = object.value(QStringLiteral("mcp_port"));
    if (!portValue.isUndefined()) {
        const double port = portValue.toDouble(-1);
        if (!portValue.isDouble() || port < 1 || port > 65535 || std::floor(port) != port) {
            Fail(error, QStringLiteral("MCP 端口必须为 1–65535 的整数。")); return {};
        }
        settings.mcpPort = static_cast<quint16>(port);
    }
    const auto stepsValue = object.value(QStringLiteral("max_auto_steps"));
    if (!stepsValue.isUndefined()) {
        const double steps = stepsValue.toDouble(-1);
        if (!stepsValue.isDouble() || steps < 8 || steps > 512 || std::floor(steps) != steps) {
            Fail(error, QStringLiteral("自动步数上限必须为 8–512 的整数。")); return {};
        }
        settings.maxAutoSteps = static_cast<int>(steps);
    }
    const auto providersValue = object.value(QStringLiteral("providers"));
    if (!providersValue.isUndefined() && !providersValue.isArray()) {
        Fail(error, QStringLiteral("提供商设置必须为列表。")); return {};
    }
    for (const auto& providerValue : providersValue.toArray()) {
        if (!providerValue.isObject()) { Fail(error, QStringLiteral("提供商设置条目无效。")); return {}; }
        const auto encoded = providerValue.toObject();
        ProviderSettings provider;
        if (ContainsSecretField(encoded) || !ReadText(encoded, QStringLiteral("id"), provider.id)
            || !ReadText(encoded, QStringLiteral("name"), provider.name)
            || !ReadText(encoded, QStringLiteral("website"), provider.website)
            || !ReadText(encoded, QStringLiteral("base_url"), provider.baseUrl)
            || !ReadText(encoded, QStringLiteral("credential_ref"), provider.credentialRef)
            || !ReadBool(encoded, QStringLiteral("enabled"), true, provider.enabled)) {
            Fail(error, QStringLiteral("提供商字段无效，或包含明文凭据字段。")); return {};
        }
        if (encoded.contains(QStringLiteral("protocol")) && !ReadText(encoded, QStringLiteral("protocol"), provider.protocol)) {
            Fail(error, QStringLiteral("提供商协议字段无效。")); return {};
        }
        const auto modelsValue = encoded.value(QStringLiteral("models"));
        if (!modelsValue.isUndefined() && !modelsValue.isArray()) {
            Fail(error, QStringLiteral("模型设置必须为列表。")); return {};
        }
        for (const auto& modelValue : modelsValue.toArray()) {
            ModelSettings model;
            if (!modelValue.isObject() || !DecodeModel(modelValue.toObject(), model)) {
                Fail(error, QStringLiteral("模型字段或 token 数无效。")); return {};
            }
            provider.models.push_back(std::move(model));
        }
        settings.providers.push_back(std::move(provider));
    }
    const auto externalMcpValue = object.value(QStringLiteral("external_mcp_servers"));
    if (!externalMcpValue.isUndefined() && !externalMcpValue.isArray()) {
        Fail(error, QStringLiteral("外部 MCP 服务器设置必须为列表。")); return {};
    }
    // 外部 MCP 列表逐条校验：不符合规则（字段无效、明文密钥、地址带查询等）的条目不启动并给出警告，
    // 不让单个条目使整份 AI 设置读取失败；条目原样留着，保存时写回，由作者改好或移除。
    QStringList skippedMcp;
    QSet<QString> loadedMcpIds;
    if (externalMcpValue.toArray().size() > 64) {
        Fail(error, QStringLiteral("外部 MCP 服务器数量超过 64 个预算。")); return {};
    }
    for (const auto& serverValue : externalMcpValue.toArray()) {
        ExternalMcpServerSettings server;
        QString serverError;
        if (!serverValue.isObject() || !DecodeExternalMcp(serverValue.toObject(), server)) {
            serverError = QStringLiteral("字段无效或包含明文密钥字段");
        } else if (loadedMcpIds.contains(server.id)) {
            serverError = QStringLiteral("ID 重复");
        } else if (ValidateExternalMcp(server, &serverError)) {
            loadedMcpIds.insert(server.id);
            settings.externalMcpServers.push_back(std::move(server));
            continue;
        }
        const QString label = server.name.trimmed().isEmpty() ? QStringLiteral("未命名") : server.name.trimmed().left(64);
        skippedMcp.push_back(QStringLiteral("%1：%2").arg(label, serverError));
        settings.rejectedExternalMcpServers.push_back({label, serverError, serverValue});
    }
    if (!skippedMcp.isEmpty() && warning != nullptr) {
        *warning = QStringLiteral("%1 个外部 MCP 服务器不符合规则，没有启动（%2）；条目仍保留在设置里。")
            .arg(QString::number(skippedMcp.size()), skippedMcp.join(QStringLiteral("；")));
    }
    const auto disabled = object.value(QStringLiteral("disabled_tools"));
    if (!disabled.isUndefined() && !disabled.isArray()) {
        Fail(error, QStringLiteral("工具开关必须为列表。")); return {};
    }
    for (const auto& tool : disabled.toArray()) {
        if (!tool.isString()) { Fail(error, QStringLiteral("工具名称必须为文本。")); return {}; }
        settings.disabledTools.push_back(tool.toString());
    }
    if (!Validate(settings, error)) return {};
    return settings;
}

bool AgentSettingsStore::Save(const AgentSettings& settings, QString* error) const {
    if (!Validate(settings, error)) return false;
    QJsonArray providers;
    for (const auto& provider : settings.providers) {
        QJsonArray models;
        for (const auto& model : provider.models) models.append(EncodeModel(model));
        providers.append(QJsonObject{{QStringLiteral("id"), provider.id}, {QStringLiteral("name"), provider.name},
            {QStringLiteral("website"), provider.website}, {QStringLiteral("base_url"), provider.baseUrl},
            {QStringLiteral("protocol"), provider.protocol}, {QStringLiteral("credential_ref"), provider.credentialRef},
            {QStringLiteral("enabled"), provider.enabled}, {QStringLiteral("models"), models}});
    }
    QJsonArray externalServers;
    for (const auto& server : settings.externalMcpServers) externalServers.append(EncodeExternalMcp(server));
    for (const auto& rejected : settings.rejectedExternalMcpServers) externalServers.append(rejected.source);
    QJsonArray disabled;
    for (const auto& tool : settings.disabledTools) disabled.append(tool);
    QJsonObject root{{QStringLiteral("version"), 1},
        {QStringLiteral("ai_enabled"), settings.aiEnabled}, {QStringLiteral("reduced_motion"), settings.reducedMotion},
        {QStringLiteral("follow_changes"), settings.followChanges},
        {QStringLiteral("providers"), providers}, {QStringLiteral("allow_edits"), settings.allowEdits},
        {QStringLiteral("allow_save"), settings.allowSave}, {QStringLiteral("allow_commands"), settings.allowCommands},
        {QStringLiteral("mcp_enabled"), settings.mcpEnabled}, {QStringLiteral("mcp_port"), settings.mcpPort},
        {QStringLiteral("max_auto_steps"), settings.maxAutoSteps},
        {QStringLiteral("external_mcp_servers"), externalServers},
        {QStringLiteral("disabled_tools"), disabled}};
    const auto bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
    if (bytes.size() > kMaximumSettingsBytes) return Fail(error, QStringLiteral("设置超过 2 MiB，未写入。"));
    if (!QDir().mkpath(QFileInfo(filePath_).absolutePath()))
        return Fail(error, QStringLiteral("无法创建 AI 设置目录。"));
    QSaveFile file(filePath_);
    file.setDirectWriteFallback(false);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        return Fail(error, QStringLiteral("无法原子写入 AI 设置；上一份设置保留。"));
    return true;
}

} // namespace War3Map::Agent
