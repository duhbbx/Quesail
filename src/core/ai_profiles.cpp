#include "quesail/ai_profiles.hpp"
#include "quesail/i18n.hpp"
#include "quesail/local_store.hpp"
#include "quesail/secret_store.hpp"
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QSettings>
#include <QUrl>
#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <tuple>

namespace quesail {
namespace {
constexpr auto catalogKey = "ai-model-catalog-v2";
constexpr auto appearanceKey = "ai-assistant-preferences-v1";

QString providerKey(AiProviderKind provider) {
    switch (provider) {
    case AiProviderKind::Codex: return "codex";
    case AiProviderKind::ClaudeCode: return "claude";
    default: return "api";
    }
}

AiProviderKind providerFromKey(const QString &key) {
    if (key == "codex") return AiProviderKind::Codex;
    if (key == "claude") return AiProviderKind::ClaudeCode;
    return AiProviderKind::Api;
}

QString densityKey(AiChatDensity density) {
    switch (density) {
    case AiChatDensity::Dense: return "dense";
    case AiChatDensity::Medium: return "medium";
    case AiChatDensity::Relaxed: return "relaxed";
    default: return "compact";
    }
}

QString secretId(const AiProfile &profile) {
    // A credential is bound to the provider and destination. Editing a profile's
    // address cannot forward its old key or custom headers to the new service.
    return profile.id + ':' + aiApiKey(profile.api) + ':' + profile.endpoint;
}
}

bool AiAssistantPreferences::operator==(const AiAssistantPreferences &other) const {
    return std::tie(fontFamily, fontSize, density, startInAgent, restoreLastTurn, sendResultPreview, sendCurrentSql, draftTarget,
                    useCustomSkillDirectory, skillDirectory, autoSkills, maxRetries, globalPrompt, templates,
                    sqlStatementLimit, sqlByteLimit) ==
           std::tie(other.fontFamily, other.fontSize, other.density, other.startInAgent, other.restoreLastTurn, other.sendResultPreview, other.sendCurrentSql,
                    other.draftTarget, other.useCustomSkillDirectory, other.skillDirectory, other.autoSkills,
                    other.maxRetries, other.globalPrompt, other.templates, other.sqlStatementLimit, other.sqlByteLimit);
}

AiAssistantPreferences loadAiAssistantPreferences(const QString &workspace) {
    AiAssistantPreferences result;
    if (!QFileInfo(workspace).isFile())
        return result;
    const LocalStore store(workspace);
    const auto data = QJsonDocument::fromJson(store.document(appearanceKey).value_or(QByteArray{})).object();
    result.sqlStatementLimit = std::clamp(data.value("sqlStatementLimit").toInt(defaultAiSqlStatements),
                                           1, maxAiSqlStatements);
    result.sqlByteLimit = std::clamp(data.value("sqlByteLimit").toInt(defaultAiSqlBytes), 1, maxAiSqlBytes);
    const auto size = data.value("fontSize").toInt();
    result.fontFamily = data.value("fontFamily").toString().left(128);
    result.fontSize = size >= 10 && size <= 24 ? size : 0;
    const auto density = data.value("density").toString();
    for (const auto mode : {AiChatDensity::Dense, AiChatDensity::Medium, AiChatDensity::Relaxed})
        if (density == densityKey(mode))
            result.density = mode;
    result.startInAgent = data.value("startInAgent").toBool();
    result.restoreLastTurn = data.value("restoreLastTurn").toBool(true);
    result.sendResultPreview = data.value("sendResultPreview").toBool();
    result.sendCurrentSql = data.value("sendCurrentSql").toBool();
    result.draftTarget = data.value("draftTarget").toString() == "matching-editor" ?
        AiDraftTarget::MatchingEditor : AiDraftTarget::NewQuery;
    result.skillDirectory = data.contains("skillDirectory") ? data.value("skillDirectory").toString() :
        QString::fromUtf8(store.document("ai-skill-directory").value_or(QByteArray{}));
    result.useCustomSkillDirectory = data.value("useCustomSkillDirectory").toBool(!result.skillDirectory.isEmpty());
    if (data.value("maxRetries").isDouble())
        result.maxRetries = std::clamp(data.value("maxRetries").toInt(), 0, aiMaxRequestRetries);

    const auto prompts = data.contains("globalPrompt") ? data :
        QJsonDocument::fromJson(store.document("ai-prompts-v2").value_or(QByteArray{})).object();
    result.globalPrompt = prompts.value("globalPrompt").toString(prompts.value("global").toString()).left(8000);
    result.autoSkills = prompts.value("autoSkills").toBool();
    const auto templates = prompts.value("templates").toObject();
    for (auto it = templates.begin(); it != templates.end() && result.templates.size() < 30; ++it) {
        if (!it.key().trimmed().isEmpty() && it.key().size() <= 80 && it.value().isString())
            result.templates.insert(it.key(), it.value().toString().left(5000));
    }
    return result;
}

void saveAiAssistantPreferences(const QString &workspace, const AiAssistantPreferences &preferences) {
    LocalStore(workspace).putDocument(appearanceKey, QJsonDocument(QJsonObject{
        {"fontFamily", preferences.fontFamily}, {"fontSize", preferences.fontSize},
        {"density", densityKey(preferences.density)},
        {"startInAgent", preferences.startInAgent}, {"restoreLastTurn", preferences.restoreLastTurn},
        {"sendResultPreview", preferences.sendResultPreview},
        {"sendCurrentSql", preferences.sendCurrentSql},
        {"draftTarget", preferences.draftTarget == AiDraftTarget::MatchingEditor ? "matching-editor" : "new-query"},
        {"useCustomSkillDirectory", preferences.useCustomSkillDirectory}, {"skillDirectory", preferences.skillDirectory},
        {"autoSkills", preferences.autoSkills},
        {"maxRetries", preferences.maxRetries ? QJsonValue(*preferences.maxRetries) : QJsonValue(QJsonValue::Null)},
        {"sqlStatementLimit", std::clamp(preferences.sqlStatementLimit, 1, maxAiSqlStatements)},
        {"sqlByteLimit", std::clamp(preferences.sqlByteLimit, 1, maxAiSqlBytes)},
        {"globalPrompt", preferences.globalPrompt}, {"templates", preferences.templates}}).toJson(QJsonDocument::Compact));
}

AiProfileCatalog loadAiProfiles(const QString &workspace) {
    AiProfileCatalog catalog;
    std::optional<QByteArray> saved;
    if (QFileInfo(workspace).isFile())
        saved = LocalStore(workspace).document(catalogKey);
    if (!saved) {
        QSettings old;
        if (!old.value("ai/endpoint").toString().isEmpty()) {
            AiProfile profile;
            profile.id = "legacy";
            profile.name = QStringLiteral("原有模型配置");
            profile.endpoint = old.value("ai/endpoint").toString();
            profile.model = old.value("ai/model").toString();
            catalog.entries.append(profile);
            catalog.current = profile.id;
        }
        return catalog;
    }
    const auto document = QJsonDocument::fromJson(*saved);
    if (!document.isObject())
        throw std::runtime_error("AI 模型配置无法读取");
    catalog.current = document.object().value("current").toString();
    for (const auto &item : document.object().value("profiles").toArray()) {
        const auto row = item.toObject();
        AiProfile profile;
        profile.id = row.value("id").toString();
        profile.name = row.value("name").toString();
        profile.endpoint = row.value("endpoint").toString();
        profile.model = row.value("model").toString();
        profile.executable = row.value("executable").toString();
        profile.reasoning = row.value("reasoning").toString();
        profile.proxy = row.value("proxy").toString();
        profile.api = aiApiFromKey(row.value("api").toString());
        profile.provider = providerFromKey(row.value("provider").toString());
        profile.providerPreset = row.value("providerPreset").toString();
        profile.rounds = std::clamp(row.value("rounds").toInt(8), 1, aiMaxToolRounds);
        profile.maxRetries = std::clamp(row.value("maxRetries").toInt(2), 0, aiMaxRequestRetries);
        profile.contextTokens = std::clamp(row.value("contextTokens").toInt(), 0, aiMaxContextTokens);
        const auto savedOutput = row.value("outputTokens").toInt();
        profile.outputTokens = savedOutput <= 0 ? 0 : std::clamp(savedOutput, aiMinOutputTokens, aiMaxOutputTokens);
        profile.discoveredContextTokens = std::clamp(row.value("discoveredContextTokens").toInt(), 0, aiMaxContextTokens);
        profile.sendApiKey = row.value("sendApiKey").toBool(true);
        if (row.value("temperature").isDouble()) {
            const double raw = row.value("temperature").toDouble();
            if (std::isfinite(raw))
                profile.temperature = std::round(std::clamp(raw, aiMinTemperature, aiMaxTemperature) * 100.0) / 100.0;
        }
        if (!profile.id.isEmpty() && !profile.name.isEmpty())
            catalog.entries.append(std::move(profile));
        if (catalog.entries.size() == 40)
            break;
    }
    return catalog;
}

void saveAiProfiles(const QString &workspace, const AiProfileCatalog &catalog) {
    QJsonArray entries;
    for (const auto &profile : catalog.entries)
        entries.append(QJsonObject{{"id", profile.id}, {"name", profile.name}, {"endpoint", profile.endpoint},
            {"model", profile.model}, {"executable", profile.executable}, {"api", aiApiKey(profile.api)},
            {"provider", providerKey(profile.provider)}, {"providerPreset", profile.providerPreset},
            {"rounds", profile.rounds}, {"maxRetries", profile.maxRetries},
            {"reasoning", profile.reasoning}, {"proxy", profile.proxy}, {"contextTokens", profile.contextTokens},
            {"outputTokens", profile.outputTokens}, {"sendApiKey", profile.sendApiKey},
            {"discoveredContextTokens", profile.discoveredContextTokens},
            {"temperature", profile.temperature ? QJsonValue(*profile.temperature) : QJsonValue(QJsonValue::Null)}});
    LocalStore(workspace).putDocument(catalogKey, QJsonDocument(
        QJsonObject{{"current", catalog.current}, {"profiles", entries}}).toJson(QJsonDocument::Compact));
}

const AiProfile *activeAiProfile(const AiProfileCatalog &catalog) {
    const auto selected = std::find_if(catalog.entries.cbegin(), catalog.entries.cend(),
        [&catalog](const auto &profile) { return profile.id == catalog.current; });
    return selected == catalog.entries.cend() ?
        (catalog.entries.isEmpty() ? nullptr : &catalog.entries.front()) : &*selected;
}

AiProfileSecrets loadAiProfileSecrets(const QString &workspace, const AiProfile &profile) {
    AiProfileSecrets secrets;
    if (!QFileInfo(workspace).isFile())
        return secrets;
    const auto doc = QJsonDocument::fromJson(readWorkspaceSecret(workspace, secretId(profile))).object();
    secrets.key = doc.value("key").toString().toUtf8();
    const auto headers = doc.value("headers").toObject();
    for (auto it = headers.begin(); it != headers.end(); ++it)
        secrets.headers.insert(it.key().toLatin1(), it.value().toString().toUtf8());
    return secrets;
}

void saveAiProfileSecrets(const QString &workspace, const AiProfile &profile, const AiProfileSecrets &secrets) {
    QJsonObject headers;
    for (auto it = secrets.headers.cbegin(); it != secrets.headers.cend(); ++it)
        headers.insert(QString::fromLatin1(it.key()), QString::fromUtf8(it.value()));
    const auto content = secrets.key.isEmpty() && headers.isEmpty() ? QByteArray{} :
        QJsonDocument(QJsonObject{{"key", QString::fromUtf8(secrets.key)}, {"headers", headers}}).toJson(QJsonDocument::Compact);
    writeWorkspaceSecret(workspace, secretId(profile), content);
}

int aiContextBudget(const AiProfile &profile) {
    return profile.contextTokens > 0 ? profile.contextTokens : profile.discoveredContextTokens;
}

AiModelRequest aiModelRequest(const AiProfile &profile, const AiProfileSecrets &secrets) {
    AiModelRequest request{profile.api, aiCompletionEndpoint(profile.endpoint, profile.api), profile.model,
                           profile.sendApiKey ? secrets.key : QByteArray{}, secrets.headers, profile.reasoning,
                           profile.proxy, profile.maxRetries, aiContextBudget(profile), profile.outputTokens};
    request.temperature = profile.temperature;
    return request;
}

AiCliKind aiCliKind(AiProviderKind provider) {
    return provider == AiProviderKind::ClaudeCode ? AiCliKind::ClaudeCode : AiCliKind::Codex;
}

AiModelListParseResult parseAiModelListResponse(const QByteArray &responseBody, int httpStatusCode) {
    AiModelListParseResult res;
    const QString text = QString::fromUtf8(responseBody).trimmed();
    if (text.isEmpty()) {
        res.error = quesail::trText(QStringLiteral("模型接口返回空响应（HTTP %1）。")).arg(httpStatusCode);
        return res;
    }

    const QString headLower = text.left(256).toLower();
    if (headLower.startsWith(QLatin1String("<!doctype")) ||
        headLower.startsWith(QLatin1String("<html")) ||
        headLower.startsWith(QLatin1String("<head")) ||
        headLower.startsWith(QLatin1String("<?xml"))) {
        res.receivedHtmlInsteadOfJson = true;
        static const QRegularExpression titleRe(
            QStringLiteral("<title>\\s*([^<]+?)\\s*</title>"),
            QRegularExpression::CaseInsensitiveOption);
        const auto m = titleRe.match(text.left(8192));
        const QString pageTitle = m.hasMatch() ? m.captured(1).simplified() : QString{};
        res.error = pageTitle.isEmpty()
            ? quesail::trText(QStringLiteral("接口返回了 HTML 页面而非 JSON 模型列表（HTTP %1），请核对 Base URL 或网关认证设置。")).arg(httpStatusCode)
            : quesail::trText(QStringLiteral("接口返回了 HTML 页面（%1，HTTP %2），请核对 Base URL 或网关认证设置。")).arg(pageTitle).arg(httpStatusCode);
        return res;
    }

    QJsonParseError parseErr;
    const QJsonDocument doc = QJsonDocument::fromJson(text.toUtf8(), &parseErr);
    if (parseErr.error != QJsonParseError::NoError || (!doc.isObject() && !doc.isArray())) {
        res.error = quesail::trText(QStringLiteral("解析模型列表 JSON 失败：%1")).arg(parseErr.errorString());
        return res;
    }

    QSet<QString> seen;
    auto collectId = [&](const QString &raw) {
        const QString id = raw.trimmed();
        if (!id.isEmpty() && !seen.contains(id)) {
            seen.insert(id);
            res.modelIds.append(id);
        }
    };

    if (doc.isArray()) {
        for (const QJsonValue &v : doc.array()) {
            if (v.isString())
                collectId(v.toString());
            else if (v.isObject()) {
                const QJsonObject o = v.toObject();
                collectId(o.value(QStringLiteral("id")).toString(o.value(QStringLiteral("name")).toString()));
            }
        }
    } else {
        const QJsonObject root = doc.object();
        const QJsonArray arr = root.contains(QStringLiteral("data"))
            ? root.value(QStringLiteral("data")).toArray()
            : root.value(QStringLiteral("models")).toArray();
        for (const QJsonValue &v : arr) {
            if (v.isString()) {
                collectId(v.toString());
            } else if (v.isObject()) {
                const QJsonObject o = v.toObject();
                QString id = o.value(QStringLiteral("id")).toString();
                if (id.isEmpty())
                    id = o.value(QStringLiteral("name")).toString();
                collectId(id);
            }
        }
    }

    std::sort(res.modelIds.begin(), res.modelIds.end(), [](const QString &a, const QString &b) {
        return QString::compare(a, b, Qt::CaseInsensitive) < 0;
    });
    res.ok = !res.modelIds.isEmpty();
    if (!res.ok)
        res.error = QStringLiteral("响应 JSON 中未包含可用模型标识。");
    return res;
}

QJsonArray serializeAiHistoryEntries(const QVector<AiHistoryEntry> &entries, int maxEntries) {
    const int cap = qBound(1, maxEntries, 2000);
    QJsonArray arr;
    for (const auto &e : entries) {
        if (arr.size() >= cap)
            break;
        if (e.prompt.trimmed().isEmpty())
            continue;
        QJsonObject obj;
        obj.insert(QStringLiteral("id"), e.id.trimmed());
        obj.insert(QStringLiteral("timestampUtc"), e.timestampUtc.trimmed());
        obj.insert(QStringLiteral("connectionName"), e.connectionName.trimmed());
        obj.insert(QStringLiteral("database"), e.database.trimmed());
        obj.insert(QStringLiteral("prompt"), e.prompt.left(4000));
        obj.insert(QStringLiteral("sqlSnippet"), e.sqlSnippet.left(4000));
        arr.append(obj);
    }
    return arr;
}

QVector<AiHistoryEntry> parseAiHistoryEntries(const QJsonArray &array, int maxEntries) {
    const int cap = qBound(1, maxEntries, 2000);
    QVector<AiHistoryEntry> out;
    for (const QJsonValue &val : array) {
        if (out.size() >= cap)
            break;
        if (!val.isObject())
            continue;
        const QJsonObject obj = val.toObject();
        AiHistoryEntry e;
        e.id = obj.value(QStringLiteral("id")).toString().trimmed();
        e.timestampUtc = obj.value(QStringLiteral("timestampUtc")).toString().trimmed();
        e.connectionName = obj.value(QStringLiteral("connectionName")).toString().trimmed();
        e.database = obj.value(QStringLiteral("database")).toString().trimmed();
        e.prompt = obj.value(QStringLiteral("prompt")).toString().left(4000);
        e.sqlSnippet = obj.value(QStringLiteral("sqlSnippet")).toString().left(4000);
        if (!e.prompt.trimmed().isEmpty())
            out.append(std::move(e));
    }
    return out;
}

QVector<AiHistoryEntry> searchAiHistoryEntries(const QVector<AiHistoryEntry> &entries,
                                               const QString &keyword,
                                               const QString &connectionFilter) {
    const QString needle = keyword.trimmed();
    const QString conn = connectionFilter.trimmed();
    QVector<AiHistoryEntry> out;
    for (const auto &e : entries) {
        if (!conn.isEmpty() && e.connectionName.compare(conn, Qt::CaseInsensitive) != 0)
            continue;
        if (needle.isEmpty() ||
            e.prompt.contains(needle, Qt::CaseInsensitive) ||
            e.sqlSnippet.contains(needle, Qt::CaseInsensitive) ||
            e.database.contains(needle, Qt::CaseInsensitive) ||
            e.connectionName.contains(needle, Qt::CaseInsensitive)) {
            out.append(e);
        }
    }
    return out;
}

AiEndpointValidation validateCustomAiEndpoint(const QString &rawEndpoint,
                                              bool legacyCompletionsMode,
                                              const QString &customCaPemPath) {
    AiEndpointValidation res;
    const QString trimmed = rawEndpoint.trimmed();
    if (trimmed.isEmpty() || trimmed.contains(QChar::Null)) {
        res.error = QStringLiteral("AI 服务端点 URL 不能为空。");
        return res;
    }

    QUrl url(trimmed, QUrl::StrictMode);
    if (!url.isValid() || url.host().trimmed().isEmpty()) {
        res.error = QStringLiteral("AI 服务端点 URL 格式无效。");
        return res;
    }

    const QString scheme = url.scheme().toLower();
    if (scheme != QLatin1String("http") && scheme != QLatin1String("https")) {
        res.error = QStringLiteral("AI 服务端点仅支持 HTTP 或 HTTPS 协议。");
        return res;
    }

    const QString hostLower = url.host().trimmed().toLower();
    res.isLoopback = (hostLower == QLatin1String("localhost") ||
                      hostLower == QLatin1String("127.0.0.1") ||
                      hostLower == QLatin1String("::1"));
    res.usesHttps = (scheme == QLatin1String("https"));

    if (!res.usesHttps && !res.isLoopback) {
        res.warning = QStringLiteral("远程 AI 端点未启用 HTTPS，建议使用 TLS 加密以保护密钥与上下文安全。");
    }

    QString path = url.path();
    while (path.endsWith(QLatin1Char('/')) && path.size() > 1)
        path.chop(1);
    if (legacyCompletionsMode) {
        if (path.isEmpty() || path == QLatin1String("/"))
            path = QStringLiteral("/v1/completions");
        else if (path == QLatin1String("/v1"))
            path = QStringLiteral("/v1/completions");
    }
    url.setPath(path);

    const QString ca = customCaPemPath.trimmed();
    if (!ca.isEmpty()) {
        if (ca.contains(QChar::Null) || ca.contains(QLatin1String("..")) ||
            ca.contains(QLatin1Char('\n')) || ca.contains(QLatin1Char('\r'))) {
            res.error = QStringLiteral("自定义 CA 证书路径包含非法字符。");
            return res;
        }
        const QString caLower = ca.toLower();
        if (!caLower.endsWith(QLatin1String(".pem")) &&
            !caLower.endsWith(QLatin1String(".crt")) &&
            !caLower.endsWith(QLatin1String(".cer"))) {
            res.error = QStringLiteral("自定义 CA 证书文件必须为 .pem / .crt / .cer 格式。");
            return res;
        }
        res.allowCustomCaBundle = true;
    }

    res.valid = true;
    res.normalizedEndpoint = url.toString();
    return res;
}

AiProxyConfigValidation validateAiAssistantProxyUrl(const QString &rawProxyUrl) {
    AiProxyConfigValidation out;
    const QString trimmed = rawProxyUrl.trimmed();
    if (trimmed.isEmpty() || trimmed.contains(QChar::Null)) {
        out.error = QStringLiteral("AI 代理 URL 不能为空。");
        return out;
    }

    const QUrl url(trimmed, QUrl::StrictMode);
    if (!url.isValid() || url.host().trimmed().isEmpty()) {
        out.error = QStringLiteral("AI 代理 URL 格式无效。");
        return out;
    }

    const QString scheme = url.scheme().toLower();
    if (scheme != QLatin1String("http") && scheme != QLatin1String("https") &&
        scheme != QLatin1String("socks5") && scheme != QLatin1String("socks5h")) {
        out.error = QStringLiteral("AI 代理仅支持 http / https / socks5 / socks5h 协议。");
        return out;
    }

    int port = url.port(-1);
    if (port < 0) {
        if (scheme == QLatin1String("https")) port = 443;
        else if (scheme.startsWith(QLatin1String("socks5"))) port = 1080;
        else port = 80;
    }
    if (port < 1 || port > 65535) {
        out.error = QStringLiteral("AI 代理端口号必须在 1 到 65535 之间。");
        return out;
    }

    out.valid = true;
    out.scheme = scheme;
    out.host = url.host().trimmed();
    out.port = port;
    out.hasAuth = !url.userName().isEmpty() || !url.password().isEmpty();
    // Strip userinfo so proxy credentials are never leaked to UI or logs
    out.sanitizedDisplayUrl = QStringLiteral("%1://%2:%3").arg(out.scheme, out.host).arg(out.port);
    return out;
}
}
