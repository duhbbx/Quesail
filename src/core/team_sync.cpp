#include "quesail/team_sync.hpp"
#include "quesail/i18n.hpp"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QEventLoop>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QMessageAuthenticationCode>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QSet>
#ifndef QT_NO_SSL
#include <QSslConfiguration>
#include <QSslSocket>
#endif
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <memory>
#include <tuple>

namespace quesail {
namespace {

QString normalizeKeyToken(const QString &key) {
    QString out;
    out.reserve(key.size());
    for (const QChar ch : key) {
        if (ch == QLatin1Char('_') || ch == QLatin1Char('-') || ch == QLatin1Char(' '))
            continue;
        out.append(ch.toLower());
    }
    return out;
}

bool isForbiddenSecretKey(const QString &key) {
    static const QSet<QString> kForbidden = {
        QStringLiteral("password"),
        QStringLiteral("passwd"),
        QStringLiteral("pwd"),
        QStringLiteral("passphrase"),
        QStringLiteral("privatekey"),
        QStringLiteral("sshkey"),
        QStringLiteral("sshprivatekey"),
        QStringLiteral("secret"),
        QStringLiteral("clientsecret"),
        QStringLiteral("accesstoken"),
        QStringLiteral("refreshtoken"),
        QStringLiteral("apikey"),
        QStringLiteral("authtoken"),
        QStringLiteral("token"),
        QStringLiteral("credential"),
        QStringLiteral("credentials"),
        QStringLiteral("keystorepassword"),
        QStringLiteral("proxypassword"),
        QStringLiteral("connectionproxypassword"),
        QStringLiteral("sentinelpassword"),
    };
    return kForbidden.contains(normalizeKeyToken(key));
}

bool containsPrivateKeyMaterial(const QString &text) {
    if (!text.contains(QStringLiteral("-----BEGIN "), Qt::CaseInsensitive))
        return false;
    return text.contains(QStringLiteral("PRIVATE KEY-----"), Qt::CaseInsensitive);
}

bool scanJsonValueForSecrets(const QJsonValue &val, QString *violationReason) {
    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
            if (isForbiddenSecretKey(it.key())) {
                if (violationReason)
                    *violationReason = quesail::trText(QStringLiteral("检测到不允许同步的敏感字段：%1")).arg(it.key());
                return false;
            }
            if (!scanJsonValueForSecrets(it.value(), violationReason))
                return false;
        }
        return true;
    }
    if (val.isArray()) {
        const QJsonArray arr = val.toArray();
        for (const QJsonValue &item : arr) {
            if (!scanJsonValueForSecrets(item, violationReason))
                return false;
        }
        return true;
    }
    if (val.isString()) {
        const QString text = val.toString();
        if (containsPrivateKeyMaterial(text)) {
            if (violationReason)
                *violationReason = QStringLiteral("检测到私钥文本内容，已拒绝导入或导出");
            return false;
        }
    }
    return true;
}

QByteArray escapeJsonString(const QString &s) {
    QByteArray out;
    out.reserve(s.size() + 8);
    out.append('"');
    const QByteArray utf8 = s.toUtf8();
    for (int i = 0; i < utf8.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(utf8.at(i));
        switch (c) {
        case '"':
            out.append("\\\"");
            break;
        case '\\':
            out.append("\\\\");
            break;
        case '\b':
            out.append("\\b");
            break;
        case '\f':
            out.append("\\f");
            break;
        case '\n':
            out.append("\\n");
            break;
        case '\r':
            out.append("\\r");
            break;
        case '\t':
            out.append("\\t");
            break;
        default:
            if (c < 0x20) {
                char buf[7];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(c));
                out.append(buf);
            } else {
                out.append(static_cast<char>(c));
            }
            break;
        }
    }
    out.append('"');
    return out;
}

void writeCanonicalJson(const QJsonValue &val, QByteArray &out, int indentLevel) {
    const QByteArray indent(indentLevel * 2, ' ');
    const QByteArray childIndent((indentLevel + 1) * 2, ' ');

    if (val.isNull() || val.isUndefined()) {
        out.append("null");
        return;
    }
    if (val.isBool()) {
        out.append(val.toBool() ? "true" : "false");
        return;
    }
    if (val.isDouble()) {
        const double d = val.toDouble();
        double intPart = 0.0;
        if (std::isfinite(d) && std::modf(d, &intPart) == 0.0 &&
            d >= -9007199254740992.0 && d <= 9007199254740992.0) {
            out.append(QByteArray::number(static_cast<qint64>(intPart)));
        } else {
            out.append(QByteArray::number(d, 'g', 15));
        }
        return;
    }
    if (val.isString()) {
        out.append(escapeJsonString(val.toString()));
        return;
    }
    if (val.isArray()) {
        const QJsonArray arr = val.toArray();
        if (arr.isEmpty()) {
            out.append("[]");
            return;
        }
        out.append("[\n");
        for (int i = 0; i < arr.size(); ++i) {
            out.append(childIndent);
            writeCanonicalJson(arr.at(i), out, indentLevel + 1);
            if (i + 1 < arr.size())
                out.append(',');
            out.append('\n');
        }
        out.append(indent);
        out.append(']');
        return;
    }
    if (val.isObject()) {
        const QJsonObject obj = val.toObject();
        QStringList keys = obj.keys();
        keys.sort(Qt::CaseSensitive);
        if (keys.isEmpty()) {
            out.append("{}");
            return;
        }
        out.append("{\n");
        for (int i = 0; i < keys.size(); ++i) {
            const QString &k = keys.at(i);
            out.append(childIndent);
            out.append(escapeJsonString(k));
            out.append(": ");
            writeCanonicalJson(obj.value(k), out, indentLevel + 1);
            if (i + 1 < keys.size())
                out.append(',');
            out.append('\n');
        }
        out.append(indent);
        out.append('}');
        return;
    }
}

QString connectionCanonicalKey(const TeamConnectionSpec &c) {
    if (!c.id.trimmed().isEmpty())
        return c.id.trimmed();
    return QStringLiteral("%1|%2|%3|%4")
        .arg(c.name, databaseKindKey(c.driver), c.host, c.database);
}

QString snippetCanonicalKey(const TeamSnippetSpec &s) {
    if (!s.id.trimmed().isEmpty())
        return s.id.trimmed();
    return QStringLiteral("%1|%2|%3").arg(s.category, s.dialectKey, s.name);
}

QString summarizeConnection(const TeamConnectionSpec &c) {
    QString endpoint = c.host;
    if (!endpoint.isEmpty() && c.port > 0)
        endpoint += QStringLiteral(":%1").arg(c.port);
    if (!c.database.isEmpty())
        endpoint += (endpoint.isEmpty() ? QString() : QStringLiteral("/")) + c.database;
    QStringList parts;
    parts << databaseKindName(c.driver);
    if (!endpoint.isEmpty())
        parts << endpoint;
    if (!c.username.isEmpty())
        parts << quesail::trText(QStringLiteral("用户:%1")).arg(c.username);
    if (c.environment != ConnectionEnvironment::Unspecified)
        parts << quesail::trText(QStringLiteral("环境:%1")).arg(connectionEnvironmentLabel(c.environment));
    if (c.readOnly)
        parts << QStringLiteral("只读");
    if (!c.sshHost.isEmpty())
        parts << QStringLiteral("SSH:%1:%2").arg(c.sshHost).arg(c.sshPort);
    return parts.join(QStringLiteral(" · "));
}

QString summarizeSnippet(const TeamSnippetSpec &s) {
    QString sqlPreview = s.sql.simplified();
    if (sqlPreview.size() > 60)
        sqlPreview = sqlPreview.left(60) + QStringLiteral("...");
    QStringList parts;
    if (!s.dialectKey.isEmpty())
        parts << s.dialectKey;
    if (!s.category.isEmpty())
        parts << s.category;
    if (!sqlPreview.isEmpty())
        parts << sqlPreview;
    return parts.join(QStringLiteral(" · "));
}

QString makeUniqueCopyId(const QString &baseId, const QSet<QString> &usedIds) {
    const QString stem = baseId.isEmpty() ? QStringLiteral("item") : baseId;
    QString candidate = stem + QStringLiteral("-team");
    int seq = 2;
    while (usedIds.contains(candidate)) {
        candidate = stem + QStringLiteral("-team-%1").arg(seq++);
    }
    return candidate;
}

QJsonObject connectionToJson(const TeamConnectionSpec &c) {
    QJsonObject obj;
    obj.insert(QStringLiteral("database"), c.database); obj.insert(QStringLiteral("driver"), databaseKindKey(c.driver));
    obj.insert(QStringLiteral("environment"), connectionEnvironmentKey(c.environment)); obj.insert(QStringLiteral("group"), c.group);
    obj.insert(QStringLiteral("host"), c.host); obj.insert(QStringLiteral("id"), c.id);
    obj.insert(QStringLiteral("name"), c.name); obj.insert(QStringLiteral("port"), c.port);
    obj.insert(QStringLiteral("readOnly"), c.readOnly); obj.insert(QStringLiteral("schema"), c.schema);
    obj.insert(QStringLiteral("sshHost"), c.sshHost); obj.insert(QStringLiteral("sshPort"), c.sshPort);
    obj.insert(QStringLiteral("sshUser"), c.sshUser); obj.insert(QStringLiteral("username"), c.username);
    serializeTeamConnectionScopeFields(c, obj);
    return obj;
}

TeamConnectionSpec connectionFromJson(const QJsonObject &obj) {
    TeamConnectionSpec c;
    c.id = obj.value(QStringLiteral("id")).toString();
    c.name = obj.value(QStringLiteral("name")).toString();
    c.group = obj.value(QStringLiteral("group")).toString();
    c.driver = databaseKindFromKey(obj.value(QStringLiteral("driver")).toString());
    if (c.driver == DatabaseKind::Unknown)
        c.driver = DatabaseKind::PostgreSQL;
    c.host = obj.value(QStringLiteral("host")).toString();
    c.port = obj.value(QStringLiteral("port")).toInt(0);
    c.database = obj.value(QStringLiteral("database")).toString();
    c.schema = obj.value(QStringLiteral("schema")).toString();
    c.username = obj.value(QStringLiteral("username")).toString();
    c.environment = connectionEnvironmentFromKey(obj.value(QStringLiteral("environment")).toString());
    c.readOnly = obj.value(QStringLiteral("readOnly")).toBool(false);
    c.sshHost = obj.value(QStringLiteral("sshHost")).toString();
    c.sshPort = obj.value(QStringLiteral("sshPort")).toInt(22);
    c.sshUser = obj.value(QStringLiteral("sshUser")).toString();
    deserializeTeamConnectionScopeFields(obj, c);
    return c;
}

QJsonObject snippetToJson(const TeamSnippetSpec &s) {
    QJsonObject obj;
    obj.insert(QStringLiteral("category"), s.category);
    obj.insert(QStringLiteral("dialectKey"), s.dialectKey);
    obj.insert(QStringLiteral("id"), s.id);
    obj.insert(QStringLiteral("name"), s.name);
    obj.insert(QStringLiteral("sql"), s.sql);
    return obj;
}

TeamSnippetSpec snippetFromJson(const QJsonObject &obj) {
    TeamSnippetSpec s;
    s.id = obj.value(QStringLiteral("id")).toString();
    s.name = obj.value(QStringLiteral("name")).toString();
    s.dialectKey = obj.value(QStringLiteral("dialectKey")).toString();
    s.sql = obj.value(QStringLiteral("sql")).toString();
    s.category = obj.value(QStringLiteral("category")).toString();
    return s;
}

void sortBundleDeterministically(TeamWorkspaceBundle &bundle) {
    std::sort(bundle.connections.begin(), bundle.connections.end(),
              [](const TeamConnectionSpec &a, const TeamConnectionSpec &b) {
                  const QString ka = connectionCanonicalKey(a);
                  const QString kb = connectionCanonicalKey(b);
                  if (ka != kb)
                      return ka < kb;
                  return std::tie(a.name, a.host, a.database) < std::tie(b.name, b.host, b.database);
              });
    std::sort(bundle.snippets.begin(), bundle.snippets.end(),
              [](const TeamSnippetSpec &a, const TeamSnippetSpec &b) {
                  const QString ka = snippetCanonicalKey(a);
                  const QString kb = snippetCanonicalKey(b);
                  if (ka != kb)
                      return ka < kb;
                  return std::tie(a.name, a.category) < std::tie(b.name, b.category);
              });
    bundle.maskedColumnPatterns.removeDuplicates();
    bundle.maskedColumnPatterns.sort(Qt::CaseSensitive);
}

constexpr qint64 kMaxRemoteBundleBytes = 8LL * 1024LL * 1024LL;

void scrubQString(QString &value) noexcept {
    try {
        if (!value.isEmpty()) {
            static_assert(sizeof(QChar) == sizeof(char16_t), "Unexpected QChar size");
            volatile auto *vdata = reinterpret_cast<volatile char16_t *>(value.data());
            const int len = value.size();
            for (int i = 0; i < len; ++i)
                vdata[i] = 0;
        }
    } catch (...) {
    }
    value.clear();
}

bool setError(QString *error, const QString &message) {
    if (error)
        *error = message;
    return false;
}

bool isLoopbackHost(const QString &host) {
    const QString lower = host.trimmed().toLower();
    return lower == QLatin1String("localhost") ||
           lower == QLatin1String("127.0.0.1") ||
           lower == QLatin1String("::1") ||
           lower == QLatin1String("[::1]");
}

bool hasForbiddenPathSegment(const QString &pathOrKey) {
    if (pathOrKey.contains(QLatin1Char('\r')) ||
        pathOrKey.contains(QLatin1Char('\n')) ||
        pathOrKey.contains(QLatin1Char('\0')) ||
        pathOrKey.contains(QLatin1Char('\\')))
        return true;
    const QStringList parts = pathOrKey.split(QLatin1Char('/'), Qt::SkipEmptyParts);
    for (const QString &part : parts) {
        if (part == QLatin1String(".."))
            return true;
    }
    return false;
}

bool parseAndValidateRemoteUrl(const QString &endpointUrl, QUrl &outUrl, QString *error) {
    const QString trimmed = endpointUrl.trimmed();
    if (trimmed.isEmpty())
        return setError(error, QStringLiteral("请填写远程同步 Endpoint URL"));

    const QUrl url(trimmed, QUrl::StrictMode);
    if (!url.isValid() || url.scheme().isEmpty() || url.host().trimmed().isEmpty())
        return setError(error, QStringLiteral("远程同步 Endpoint URL 格式无效"));

    if (!url.userName().isEmpty() || !url.password().isEmpty())
        return setError(error, QStringLiteral("请勿在 URL 中嵌入用户名或密码，请使用凭据输入框"));

    const QString scheme = url.scheme().toLower();
    if (scheme == QLatin1String("https")) {
        outUrl = url;
        return true;
    }
    if (scheme == QLatin1String("http")) {
        if (!isLoopbackHost(url.host()))
            return setError(error, QStringLiteral("非本地回环地址必须使用 HTTPS 协议"));
        outUrl = url;
        return true;
    }
    return setError(error, QStringLiteral("远程同步仅支持 HTTPS 协议（本地回环地址允许 HTTP）"));
}

QByteArray awsUriEncode(const QString &text) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    const QByteArray utf8 = text.toUtf8();
    QByteArray out;
    out.reserve(utf8.size());
    for (int i = 0; i < utf8.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(utf8.at(i));
        const bool unreserved =
            (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            out.append(static_cast<char>(c));
        } else {
            out.append('%');
            out.append(kHex[(c >> 4) & 0x0F]);
            out.append(kHex[c & 0x0F]);
        }
    }
    return out;
}

QByteArray formatHostHeader(const QUrl &url) {
    QString host = url.host().toLower();
    if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
        host = QLatin1Char('[') + host + QLatin1Char(']');
    const int port = url.port();
    const QString scheme = url.scheme().toLower();
    if (port > 0 &&
        !((scheme == QLatin1String("https") && port == 443) ||
          (scheme == QLatin1String("http") && port == 80))) {
        return host.toUtf8() + ':' + QByteArray::number(port);
    }
    return host.toUtf8();
}

void applyTlsOption(QNetworkRequest &request, const QUrl &url, bool verifyTls) {
#ifndef QT_NO_SSL
    if (!verifyTls && url.scheme().compare(QLatin1String("https"), Qt::CaseInsensitive) == 0) {
        QSslConfiguration ssl = request.sslConfiguration();
        ssl.setPeerVerifyMode(QSslSocket::VerifyNone);
        request.setSslConfiguration(ssl);
    }
#else
    Q_UNUSED(request);
    Q_UNUSED(url);
    Q_UNUSED(verifyTls);
#endif
}

TeamSyncRemoteResult executeRemoteHttp(const QNetworkRequest &request,
                                       const QByteArray &method,
                                       const QByteArray &body,
                                       bool verifyTls,
                                       const Cancellation &cancel,
                                       int timeoutMs) {
    TeamSyncRemoteResult result;
    if (cancel && cancel->load()) {
        result.error = QStringLiteral("远程同步操作已取消");
        return result;
    }
    if (!QCoreApplication::instance()) {
        result.error = QStringLiteral("缺少 Qt 事件循环上下文，无法执行远程网络同步");
        return result;
    }

    QNetworkAccessManager manager;
    std::unique_ptr<QNetworkReply> reply;
    const bool isPut = (method == "PUT");
    const bool isGet = (method == "GET");
    if (isPut) {
        reply.reset(manager.put(request, body));
    } else if (isGet) {
        reply.reset(manager.get(request));
    } else {
        result.error = quesail::trText(QStringLiteral("不支持的 HTTP 方法：%1")).arg(QString::fromLatin1(method));
        return result;
    }
    if (!reply) {
        result.error = QStringLiteral("创建远程同步网络请求失败");
        return result;
    }

#ifndef QT_NO_SSL
    if (!verifyTls) {
        QObject::connect(reply.get(), &QNetworkReply::sslErrors, reply.get(),
                         [replyPtr = reply.get()](const QList<QSslError> &) { replyPtr->ignoreSslErrors(); });
    }
#else
    Q_UNUSED(verifyTls);
#endif

    QEventLoop loop;
    QTimer timeoutTimer;
    timeoutTimer.setSingleShot(true);
    QTimer cancelTimer;
    cancelTimer.setInterval(50);

    bool timedOut = false;
    bool cancelled = false;
    bool sizeExceeded = false;
    QByteArray responsePayload;

    auto drainReply = [&]() {
        if (!reply || sizeExceeded)
            return;
        const QVariant lenAttr = reply->header(QNetworkRequest::ContentLengthHeader);
        if (lenAttr.isValid() && lenAttr.toLongLong() > kMaxRemoteBundleBytes) {
            sizeExceeded = true;
            reply->abort();
            return;
        }
        while (reply->bytesAvailable() > 0) {
            const qint64 remaining = kMaxRemoteBundleBytes - responsePayload.size();
            if (remaining <= 0) {
                sizeExceeded = true;
                reply->abort();
                break;
            }
            const QByteArray chunk = reply->read(qMin<qint64>(reply->bytesAvailable(), remaining + 1));
            responsePayload.append(chunk);
            if (responsePayload.size() > kMaxRemoteBundleBytes) {
                sizeExceeded = true;
                responsePayload.truncate(static_cast<int>(kMaxRemoteBundleBytes));
                reply->abort();
                break;
            }
        }
    };

    QObject::connect(reply.get(), &QNetworkReply::readyRead, &loop, drainReply);
    QObject::connect(reply.get(), &QNetworkReply::finished, &loop, [&]() {
        drainReply();
        loop.quit();
    });
    QObject::connect(&timeoutTimer, &QTimer::timeout, &loop, [&]() {
        timedOut = true;
        reply->abort();
        loop.quit();
    });
    QObject::connect(&cancelTimer, &QTimer::timeout, &loop, [&]() {
        if (cancel && cancel->load()) {
            cancelled = true;
            reply->abort();
            loop.quit();
        }
    });

    const int boundedTimeout = std::clamp(timeoutMs, 100, 300000);
    if (!reply->isFinished()) {
        timeoutTimer.start(boundedTimeout);
        if (cancel)
            cancelTimer.start();
        loop.exec();
    }
    timeoutTimer.stop();
    cancelTimer.stop();
    drainReply();

    const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    const QNetworkReply::NetworkError netErr = reply->error();
    const QString netErrString = reply->errorString();
    reply.reset();

    result.httpStatus = httpStatus;
    if (cancelled || (cancel && cancel->load())) {
        result.error = QStringLiteral("远程同步操作已取消");
        return result;
    }
    if (timedOut) {
        result.error = quesail::trText(QStringLiteral("远程同步请求超时（%1 ms）")).arg(boundedTimeout);
        return result;
    }
    if (sizeExceeded) {
        result.error = QStringLiteral("远程配置响应超过 8 MiB 上限");
        return result;
    }
    if (httpStatus >= 200 && httpStatus <= 299 && netErr == QNetworkReply::NoError) {
        result.ok = true;
        result.payload = std::move(responsePayload);
        return result;
    }
    if (httpStatus > 0) {
        result.error = quesail::trText(QStringLiteral("远程同步失败（HTTP %1）：%2")).arg(httpStatus).arg(netErrString);
    } else {
        result.error = quesail::trText(QStringLiteral("远程同步网络错误：%1")).arg(netErrString);
    }
    return result;
}

} // namespace

bool TeamConnectionSpec::operator==(const TeamConnectionSpec &other) const {
    return std::tie(id, name, group, driver, host, port, database, schema, username, environment, readOnly, sshHost, sshPort, sshUser, scope, projectName) ==
           std::tie(other.id, other.name, other.group, other.driver, other.host, other.port, other.database, other.schema, other.username, other.environment, other.readOnly, other.sshHost, other.sshPort, other.sshUser, other.scope, other.projectName);
}

bool TeamSnippetSpec::operator==(const TeamSnippetSpec &other) const {
    return std::tie(id, name, dialectKey, sql, category) ==
           std::tie(other.id, other.name, other.dialectKey, other.sql, other.category);
}

bool TeamWorkspaceBundle::operator==(const TeamWorkspaceBundle &other) const {
    return std::tie(formatVersion, workspaceName, projectName, exportedAtIso, connections, snippets, maskedColumnPatterns) ==
           std::tie(other.formatVersion, other.workspaceName, other.projectName, other.exportedAtIso, other.connections, other.snippets, other.maskedColumnPatterns);
}

TeamConnectionSpec toTeamConnectionSpec(const ConnectionProfile &profile) {
    TeamConnectionSpec spec;
    spec.id = profile.id;
    spec.name = profile.name;
    spec.group = profile.groupId;
    spec.driver = profile.driver;
    spec.host = profile.host;
    spec.port = profile.port;
    spec.database = profile.database;
    spec.schema = profile.sparkJdbcSchema;
    spec.username = profile.user;
    spec.environment = profile.environment;
    spec.readOnly = profile.readOnly;
    if (profile.ssh.enabled || !profile.ssh.host.trimmed().isEmpty()) {
        spec.sshHost = profile.ssh.host;
        spec.sshPort = profile.ssh.port > 0 ? profile.ssh.port : 22;
        spec.sshUser = profile.ssh.user;
    }
    return spec;
}

ConnectionProfile toLocalConnectionProfile(const TeamConnectionSpec &spec) {
    ConnectionProfile profile;
    profile.id = spec.id;
    profile.name = spec.name;
    profile.groupId = spec.group;
    profile.driver = spec.driver;
    profile.host = spec.host;
    profile.port = spec.port;
    profile.database = spec.database;
    profile.sparkJdbcSchema = spec.schema;
    profile.user = spec.username;
    profile.environment = spec.environment;
    profile.readOnly = spec.readOnly;
    profile.credentialSource = CredentialSource::Prompt;
    profile.savePassword = false;
    profile.proxy.savePassword = false;
    profile.proxy.password.clear();
    profile.secretsLoaded = false;
    profile.password.clear();

    if (!spec.sshHost.trimmed().isEmpty()) {
        profile.ssh.enabled = true;
        profile.ssh.host = spec.sshHost;
        profile.ssh.port = spec.sshPort > 0 ? spec.sshPort : 22;
        profile.ssh.user = spec.sshUser;
        profile.ssh.authentication = SshAuthentication::Password;
        profile.ssh.savePassword = false;
        profile.ssh.savePassphrase = false;
    }
    return profile;
}

bool verifyBundleContainsNoSecrets(const QByteArray &jsonBytes, QString *violationReason) {
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes, &parseError);
    if (parseError.error != QJsonParseError::NoError) {
        if (violationReason)
            *violationReason = quesail::trText(QStringLiteral("团队配置 JSON 格式无效：%1")).arg(parseError.errorString());
        return false;
    }
    if (!doc.isObject()) {
        if (violationReason)
            *violationReason = QStringLiteral("团队配置根节点必须是 JSON 对象");
        return false;
    }
    return scanJsonValueForSecrets(QJsonValue(doc.object()), violationReason);
}

QByteArray exportTeamBundleJson(const TeamWorkspaceBundle &bundle) {
    TeamWorkspaceBundle normalized = bundle;
    if (normalized.formatVersion <= 0)
        normalized.formatVersion = 1;
    sortBundleDeterministically(normalized);

    QJsonArray connArr;
    for (const TeamConnectionSpec &c : normalized.connections)
        connArr.append(connectionToJson(c));

    QJsonArray snipArr;
    for (const TeamSnippetSpec &s : normalized.snippets)
        snipArr.append(snippetToJson(s));

    QJsonArray patternArr;
    for (const QString &pat : normalized.maskedColumnPatterns) {
        const QString trimmed = pat.trimmed();
        if (!trimmed.isEmpty())
            patternArr.append(trimmed);
    }

    QJsonObject root;
    root.insert(QStringLiteral("connections"), connArr);
    root.insert(QStringLiteral("exportedAtIso"), normalized.exportedAtIso);
    root.insert(QStringLiteral("formatVersion"), normalized.formatVersion);
    root.insert(QStringLiteral("maskedColumnPatterns"), patternArr);
    root.insert(QStringLiteral("snippets"), snipArr);
    root.insert(QStringLiteral("workspaceName"), normalized.workspaceName);
    if (!normalized.projectName.isEmpty()) root.insert(QStringLiteral("projectName"), normalized.projectName);

    QByteArray out;
    writeCanonicalJson(QJsonValue(root), out, 0);
    out.append('\n');
    return out;
}

TeamWorkspaceBundle importTeamBundleJson(const QByteArray &jsonBytes, QString *error) {
    QString violation;
    if (!verifyBundleContainsNoSecrets(jsonBytes, &violation)) {
        if (error)
            *error = violation;
        return {};
    }

    const QJsonObject root = QJsonDocument::fromJson(jsonBytes).object();
    const int version = root.value(QStringLiteral("formatVersion")).toInt(1);
    if (version != 1) {
        if (error)
            *error = quesail::trText(QStringLiteral("不支持的团队配置版本：%1")).arg(version);
        return {};
    }

    TeamWorkspaceBundle bundle;
    bundle.formatVersion = version;
    bundle.workspaceName = root.value(QStringLiteral("workspaceName")).toString();
    bundle.projectName = root.value(QStringLiteral("projectName")).toString();
    bundle.exportedAtIso = root.value(QStringLiteral("exportedAtIso")).toString();

    const QJsonArray connArr = root.value(QStringLiteral("connections")).toArray();
    bundle.connections.reserve(connArr.size());
    for (const QJsonValue &val : connArr) {
        if (val.isObject())
            bundle.connections.append(connectionFromJson(val.toObject()));
    }

    const QJsonArray snipArr = root.value(QStringLiteral("snippets")).toArray();
    bundle.snippets.reserve(snipArr.size());
    for (const QJsonValue &val : snipArr) {
        if (val.isObject())
            bundle.snippets.append(snippetFromJson(val.toObject()));
    }

    const QJsonArray patternArr = root.value(QStringLiteral("maskedColumnPatterns")).toArray();
    for (const QJsonValue &val : patternArr) {
        const QString pat = val.toString().trimmed();
        if (!pat.isEmpty())
            bundle.maskedColumnPatterns.append(pat);
    }

    sortBundleDeterministically(bundle);
    return bundle;
}

QVector<TeamDiffItem> diffTeamBundles(const TeamWorkspaceBundle &local, const TeamWorkspaceBundle &remote) {
    QVector<TeamDiffItem> diffs;

    // 1. Connections
    QHash<QString, TeamConnectionSpec> localConns;
    QHash<QString, TeamConnectionSpec> remoteConns;
    QSet<QString> connKeys;
    for (const auto &c : local.connections) {
        const QString k = connectionCanonicalKey(c);
        localConns.insert(k, c);
        connKeys.insert(k);
    }
    for (const auto &c : remote.connections) {
        const QString k = connectionCanonicalKey(c);
        remoteConns.insert(k, c);
        connKeys.insert(k);
    }
    for (const QString &k : connKeys) {
        const bool inLocal = localConns.contains(k);
        const bool inRemote = remoteConns.contains(k);
        TeamDiffItem item;
        item.category = QStringLiteral("connection");
        item.key = k;
        if (inLocal && !inRemote) {
            const auto &c = localConns.value(k);
            item.label = c.name.isEmpty() ? k : c.name;
            item.kind = TeamDiffKind::OnlyLocal;
            item.localSummary = summarizeConnection(c);
        } else if (!inLocal && inRemote) {
            const auto &c = remoteConns.value(k);
            item.label = c.name.isEmpty() ? k : c.name;
            item.kind = TeamDiffKind::OnlyRemote;
            item.remoteSummary = summarizeConnection(c);
        } else {
            const auto &lc = localConns.value(k);
            const auto &rc = remoteConns.value(k);
            item.label = !rc.name.isEmpty() ? rc.name : (!lc.name.isEmpty() ? lc.name : k);
            item.localSummary = summarizeConnection(lc);
            item.remoteSummary = summarizeConnection(rc);
            item.kind = (lc == rc) ? TeamDiffKind::Identical : TeamDiffKind::Modified;
        }
        diffs.append(std::move(item));
    }

    // 2. Snippets
    QHash<QString, TeamSnippetSpec> localSnips;
    QHash<QString, TeamSnippetSpec> remoteSnips;
    QSet<QString> snipKeys;
    for (const auto &s : local.snippets) {
        const QString k = snippetCanonicalKey(s);
        localSnips.insert(k, s);
        snipKeys.insert(k);
    }
    for (const auto &s : remote.snippets) {
        const QString k = snippetCanonicalKey(s);
        remoteSnips.insert(k, s);
        snipKeys.insert(k);
    }
    for (const QString &k : snipKeys) {
        const bool inLocal = localSnips.contains(k);
        const bool inRemote = remoteSnips.contains(k);
        TeamDiffItem item;
        item.category = QStringLiteral("snippet");
        item.key = k;
        if (inLocal && !inRemote) {
            const auto &s = localSnips.value(k);
            item.label = s.name.isEmpty() ? k : s.name;
            item.kind = TeamDiffKind::OnlyLocal;
            item.localSummary = summarizeSnippet(s);
        } else if (!inLocal && inRemote) {
            const auto &s = remoteSnips.value(k);
            item.label = s.name.isEmpty() ? k : s.name;
            item.kind = TeamDiffKind::OnlyRemote;
            item.remoteSummary = summarizeSnippet(s);
        } else {
            const auto &ls = localSnips.value(k);
            const auto &rs = remoteSnips.value(k);
            item.label = !rs.name.isEmpty() ? rs.name : (!ls.name.isEmpty() ? ls.name : k);
            item.localSummary = summarizeSnippet(ls);
            item.remoteSummary = summarizeSnippet(rs);
            item.kind = (ls == rs) ? TeamDiffKind::Identical : TeamDiffKind::Modified;
        }
        diffs.append(std::move(item));
    }

    // 3. Masked column patterns
    QSet<QString> localPats;
    QSet<QString> remotePats;
    QSet<QString> allPats;
    for (const QString &p : local.maskedColumnPatterns) {
        const QString trimmed = p.trimmed();
        if (!trimmed.isEmpty()) {
            localPats.insert(trimmed);
            allPats.insert(trimmed);
        }
    }
    for (const QString &p : remote.maskedColumnPatterns) {
        const QString trimmed = p.trimmed();
        if (!trimmed.isEmpty()) {
            remotePats.insert(trimmed);
            allPats.insert(trimmed);
        }
    }
    for (const QString &pat : allPats) {
        const bool inLocal = localPats.contains(pat);
        const bool inRemote = remotePats.contains(pat);
        TeamDiffItem item;
        item.category = QStringLiteral("maskedColumnPattern");
        item.key = pat;
        item.label = pat;
        if (inLocal && inRemote) {
            item.kind = TeamDiffKind::Identical;
            item.localSummary = pat;
            item.remoteSummary = pat;
        } else if (inLocal) {
            item.kind = TeamDiffKind::OnlyLocal;
            item.localSummary = pat;
        } else {
            item.kind = TeamDiffKind::OnlyRemote;
            item.remoteSummary = pat;
        }
        diffs.append(std::move(item));
    }

    std::sort(diffs.begin(), diffs.end(), [](const TeamDiffItem &a, const TeamDiffItem &b) {
        if (a.category != b.category)
            return a.category < b.category;
        return a.key < b.key;
    });
    return diffs;
}

TeamWorkspaceBundle mergeTeamBundles(const TeamWorkspaceBundle &local,
                                     const TeamWorkspaceBundle &remote,
                                     TeamMergeStrategy strategy) {
    TeamWorkspaceBundle merged;
    merged.formatVersion = 1;
    merged.workspaceName = (strategy == TeamMergeStrategy::UseRemote && !remote.workspaceName.trimmed().isEmpty())
                               ? remote.workspaceName
                               : (!local.workspaceName.trimmed().isEmpty() ? local.workspaceName : remote.workspaceName);
    merged.exportedAtIso = !remote.exportedAtIso.trimmed().isEmpty()
                               ? remote.exportedAtIso
                               : (!local.exportedAtIso.trimmed().isEmpty()
                                      ? local.exportedAtIso
                                      : QDateTime::currentDateTimeUtc().toString(Qt::ISODate));

    // Connections
    QHash<QString, TeamConnectionSpec> localConns;
    QSet<QString> usedConnIds;
    for (const auto &c : local.connections) {
        const QString k = connectionCanonicalKey(c);
        localConns.insert(k, c);
        usedConnIds.insert(k);
    }
    for (const auto &c : remote.connections)
        usedConnIds.insert(connectionCanonicalKey(c));

    QHash<QString, TeamConnectionSpec> mergedConns = localConns;
    QVector<TeamConnectionSpec> extraConns;

    for (const auto &rc : remote.connections) {
        const QString k = connectionCanonicalKey(rc);
        if (!mergedConns.contains(k)) {
            mergedConns.insert(k, rc);
            continue;
        }
        const TeamConnectionSpec &lc = mergedConns.value(k);
        if (lc == rc)
            continue;
        switch (strategy) {
        case TeamMergeStrategy::KeepLocal:
            break;
        case TeamMergeStrategy::UseRemote:
            mergedConns.insert(k, rc);
            break;
        case TeamMergeStrategy::KeepBoth: {
            TeamConnectionSpec copy = rc;
            copy.id = makeUniqueCopyId(rc.id.isEmpty() ? k : rc.id, usedConnIds);
            usedConnIds.insert(copy.id);
            copy.name = rc.name.isEmpty() ? copy.id : quesail::trText(QStringLiteral("%1 (团队)")).arg(rc.name);
            extraConns.append(std::move(copy));
            break;
        }
        }
    }

    merged.connections.reserve(mergedConns.size() + extraConns.size());
    for (auto it = mergedConns.constBegin(); it != mergedConns.constEnd(); ++it)
        merged.connections.append(it.value());
    for (auto &c : extraConns)
        merged.connections.append(std::move(c));

    // Snippets
    QHash<QString, TeamSnippetSpec> localSnips;
    QSet<QString> usedSnipIds;
    for (const auto &s : local.snippets) {
        const QString k = snippetCanonicalKey(s);
        localSnips.insert(k, s);
        usedSnipIds.insert(k);
    }
    for (const auto &s : remote.snippets)
        usedSnipIds.insert(snippetCanonicalKey(s));

    QHash<QString, TeamSnippetSpec> mergedSnips = localSnips;
    QVector<TeamSnippetSpec> extraSnips;

    for (const auto &rs : remote.snippets) {
        const QString k = snippetCanonicalKey(rs);
        if (!mergedSnips.contains(k)) {
            mergedSnips.insert(k, rs);
            continue;
        }
        const TeamSnippetSpec &ls = mergedSnips.value(k);
        if (ls == rs)
            continue;
        switch (strategy) {
        case TeamMergeStrategy::KeepLocal:
            break;
        case TeamMergeStrategy::UseRemote:
            mergedSnips.insert(k, rs);
            break;
        case TeamMergeStrategy::KeepBoth: {
            TeamSnippetSpec copy = rs;
            copy.id = makeUniqueCopyId(rs.id.isEmpty() ? k : rs.id, usedSnipIds);
            usedSnipIds.insert(copy.id);
            copy.name = rs.name.isEmpty() ? copy.id : quesail::trText(QStringLiteral("%1 (团队)")).arg(rs.name);
            extraSnips.append(std::move(copy));
            break;
        }
        }
    }

    merged.snippets.reserve(mergedSnips.size() + extraSnips.size());
    for (auto it = mergedSnips.constBegin(); it != mergedSnips.constEnd(); ++it)
        merged.snippets.append(it.value());
    for (auto &s : extraSnips)
        merged.snippets.append(std::move(s));

    // Masked column patterns (union)
    for (const QString &p : local.maskedColumnPatterns) {
        const QString trimmed = p.trimmed();
        if (!trimmed.isEmpty())
            merged.maskedColumnPatterns.append(trimmed);
    }
    for (const QString &p : remote.maskedColumnPatterns) {
        const QString trimmed = p.trimmed();
        if (!trimmed.isEmpty())
            merged.maskedColumnPatterns.append(trimmed);
    }

    sortBundleDeterministically(merged);
    return merged;
}

TeamSyncCredentials::~TeamSyncCredentials() {
    scrub();
}

void TeamSyncCredentials::scrub() noexcept {
    scrubQString(passwordOrAccessKey);
    scrubQString(secretAccessKey);
    scrubQString(sessionToken);
}

bool validateTeamSyncRemoteConfig(const TeamSyncRemoteConfig &cfg, QString *error) {
    if (error)
        error->clear();
    if (cfg.backend == TeamSyncBackend::LocalFile)
        return setError(error, QStringLiteral("当前为本地文件同步模式，无需远程存储配置"));

    QUrl url;
    if (!parseAndValidateRemoteUrl(cfg.endpointUrl, url, error))
        return false;

    const QString objectKey = cfg.objectKey.trimmed();
    if (hasForbiddenPathSegment(objectKey))
        return setError(error, QStringLiteral("Object Key 包含非法路径片段或控制字符"));

    if (cfg.backend == TeamSyncBackend::WebDav) {
        if (url.path().trimmed().isEmpty() && objectKey.isEmpty())
            return setError(error, QStringLiteral("WebDAV 需要指定目标文件路径或 Object Key"));
        return true;
    }

    if (cfg.backend == TeamSyncBackend::S3Compatible) {
        const QString bucket = cfg.bucket.trimmed();
        if (bucket.isEmpty())
            return setError(error, QStringLiteral("S3 兼容存储必须填写 Bucket 名称"));
        if (bucket.contains(QLatin1Char('/')) || bucket.contains(QLatin1Char('\\')) ||
            bucket.contains(QLatin1Char('?')) || bucket.contains(QLatin1Char('#')) ||
            bucket.contains(QLatin1Char(' ')) || bucket == QLatin1String("..") ||
            bucket == QLatin1String(".")) {
            return setError(error, QStringLiteral("Bucket 名称包含非法字符"));
        }
        if (objectKey.isEmpty())
            return setError(error, QStringLiteral("S3 兼容存储必须填写 Object Key"));
        if (cfg.region.trimmed().isEmpty())
            return setError(error, QStringLiteral("S3 兼容存储必须填写 Region"));
        return true;
    }

    return setError(error, QStringLiteral("未知的团队同步后端类型"));
}

QNetworkRequest buildWebDavSyncRequest(const TeamSyncRemoteConfig &cfg,
                                       const TeamSyncCredentials &creds,
                                       QString *error) {
    if (error)
        error->clear();
    if (cfg.backend != TeamSyncBackend::WebDav) {
        setError(error, QStringLiteral("请求构建后端与 WebDAV 不匹配"));
        return {};
    }

    QUrl url;
    if (!parseAndValidateRemoteUrl(cfg.endpointUrl, url, error))
        return {};

    const QString objectKey = cfg.objectKey.trimmed();
    if (hasForbiddenPathSegment(objectKey)) {
        setError(error, QStringLiteral("Object Key 包含非法路径片段或控制字符"));
        return {};
    }

    if (!objectKey.isEmpty()) {
        QStringList segments = url.path().split(QLatin1Char('/'), Qt::SkipEmptyParts);
        segments.append(objectKey.split(QLatin1Char('/'), Qt::SkipEmptyParts));
        url.setPath(QLatin1Char('/') + segments.join(QLatin1Char('/')));
    } else if (url.path().isEmpty()) {
        url.setPath(QStringLiteral("/"));
    }

    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json; charset=utf-8"));
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Quesail"));
    request.setRawHeader("Accept", "application/json");

    const QString user = cfg.username.trimmed();
    if (!user.isEmpty() || !creds.passwordOrAccessKey.isEmpty()) {
        const QByteArray raw = user.toUtf8() + ':' + creds.passwordOrAccessKey.toUtf8();
        request.setRawHeader("Authorization", "Basic " + raw.toBase64());
    }

    applyTlsOption(request, url, cfg.verifyTls);
    return request;
}

QNetworkRequest buildS3SyncRequest(const TeamSyncRemoteConfig &cfg,
                                   const TeamSyncCredentials &creds,
                                   const QByteArray &method,
                                   const QByteArray &payloadHashHex,
                                   const QDateTime &utcNow,
                                   QString *error) {
    if (error)
        error->clear();
    if (cfg.backend != TeamSyncBackend::S3Compatible) {
        setError(error, QStringLiteral("请求构建后端与 S3 兼容存储不匹配"));
        return {};
    }

    QUrl endpoint;
    if (!parseAndValidateRemoteUrl(cfg.endpointUrl, endpoint, error))
        return {};

    const QByteArray upperMethod = method.trimmed().toUpper();
    if (upperMethod.isEmpty()) {
        setError(error, QStringLiteral("HTTP 方法不能为空"));
        return {};
    }

    const QString accessKey = creds.passwordOrAccessKey.trimmed();
    if (accessKey.isEmpty() || creds.secretAccessKey.isEmpty()) {
        setError(error, QStringLiteral("S3 兼容存储需要填写 Access Key 和 Secret Key"));
        return {};
    }

    const QString bucket = cfg.bucket.trimmed();
    if (!bucket.isEmpty() &&
        (bucket.contains(QLatin1Char('/')) || bucket.contains(QLatin1Char('\\')) ||
         bucket.contains(QLatin1Char('?')) || bucket.contains(QLatin1Char('#')))) {
        setError(error, QStringLiteral("Bucket 名称包含非法字符"));
        return {};
    }

    const QString objectKey = cfg.objectKey.trimmed();
    if (objectKey.isEmpty()) {
        setError(error, QStringLiteral("S3 兼容存储必须填写 Object Key"));
        return {};
    }
    if (hasForbiddenPathSegment(objectKey)) {
        setError(error, QStringLiteral("Object Key 包含非法路径片段或控制字符"));
        return {};
    }

    QString region = cfg.region.trimmed();
    if (region.isEmpty())
        region = QStringLiteral("us-east-1");

    QStringList rawSegments = endpoint.path().split(QLatin1Char('/'), Qt::SkipEmptyParts);
    if (!bucket.isEmpty())
        rawSegments.append(bucket);
    rawSegments.append(objectKey.split(QLatin1Char('/'), Qt::SkipEmptyParts));

    QByteArray canonicalUri("/");
    for (int i = 0; i < rawSegments.size(); ++i) {
        if (i > 0)
            canonicalUri.append('/');
        canonicalUri.append(awsUriEncode(rawSegments.at(i)));
    }

    QByteArray canonicalQuery;
    if (endpoint.hasQuery()) {
        const QUrlQuery query(endpoint);
        QList<QPair<QByteArray, QByteArray>> pairs;
        const auto items = query.queryItems(QUrl::FullyDecoded);
        pairs.reserve(items.size());
        for (const auto &item : items)
            pairs.append({awsUriEncode(item.first), awsUriEncode(item.second)});
        std::sort(pairs.begin(), pairs.end(), [](const auto &a, const auto &b) {
            if (a.first != b.first)
                return a.first < b.first;
            return a.second < b.second;
        });
        for (int i = 0; i < pairs.size(); ++i) {
            if (i > 0)
                canonicalQuery.append('&');
            canonicalQuery.append(pairs.at(i).first);
            canonicalQuery.append('=');
            canonicalQuery.append(pairs.at(i).second);
        }
    }

    QUrl targetUrl = endpoint;
    targetUrl.setPath(QString::fromLatin1(canonicalUri), QUrl::StrictMode);

    const QDateTime ts = utcNow.isValid() ? utcNow.toUTC() : QDateTime::currentDateTimeUtc();
    const QByteArray amzDate = ts.toString(QStringLiteral("yyyyMMdd'T'HHmmss'Z'")).toLatin1();
    const QByteArray dateStamp = ts.toString(QStringLiteral("yyyyMMdd")).toLatin1();

    QByteArray payloadSha = payloadHashHex.trimmed().toLower();
    if (payloadSha.isEmpty())
        payloadSha = QByteArrayLiteral("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");

    const QByteArray hostHeader = formatHostHeader(endpoint);
    QByteArray canonicalHeaders;
    canonicalHeaders.append("host:" + hostHeader + '\n');
    canonicalHeaders.append("x-amz-content-sha256:" + payloadSha + '\n');
    canonicalHeaders.append("x-amz-date:" + amzDate + '\n');
    QByteArray signedHeaders("host;x-amz-content-sha256;x-amz-date");

    const QByteArray token = creds.sessionToken.trimmed().toUtf8();
    if (!token.isEmpty()) {
        canonicalHeaders.append("x-amz-security-token:" + token + '\n');
        signedHeaders.append(";x-amz-security-token");
    }

    const QByteArray canonicalRequest =
        upperMethod + '\n' +
        canonicalUri + '\n' +
        canonicalQuery + '\n' +
        canonicalHeaders + '\n' +
        signedHeaders + '\n' +
        payloadSha;

    const QByteArray regionUtf8 = region.toUtf8();
    const QByteArray credentialScope = dateStamp + "/" + regionUtf8 + "/s3/aws4_request";
    const QByteArray canonicalRequestHash =
        QCryptographicHash::hash(canonicalRequest, QCryptographicHash::Sha256).toHex();

    const QByteArray stringToSign =
        "AWS4-HMAC-SHA256\n" +
        amzDate + '\n' +
        credentialScope + '\n' +
        canonicalRequestHash;

    const QByteArray kSecret = "AWS4" + creds.secretAccessKey.toUtf8();
    const QByteArray kDate = QMessageAuthenticationCode::hash(dateStamp, kSecret, QCryptographicHash::Sha256);
    const QByteArray kRegion = QMessageAuthenticationCode::hash(regionUtf8, kDate, QCryptographicHash::Sha256);
    const QByteArray kService = QMessageAuthenticationCode::hash("s3", kRegion, QCryptographicHash::Sha256);
    const QByteArray kSigning = QMessageAuthenticationCode::hash("aws4_request", kService, QCryptographicHash::Sha256);
    const QByteArray signature = QMessageAuthenticationCode::hash(stringToSign, kSigning, QCryptographicHash::Sha256).toHex();

    const QByteArray authHeader =
        "AWS4-HMAC-SHA256 Credential=" + accessKey.toUtf8() + "/" + credentialScope +
        ", SignedHeaders=" + signedHeaders +
        ", Signature=" + signature;

    QNetworkRequest request(targetUrl);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("Quesail"));
    if (upperMethod == "PUT" || upperMethod == "POST")
        request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json; charset=utf-8"));
    request.setRawHeader("Host", hostHeader);
    request.setRawHeader("x-amz-content-sha256", payloadSha);
    request.setRawHeader("x-amz-date", amzDate);
    if (!token.isEmpty())
        request.setRawHeader("x-amz-security-token", token);
    request.setRawHeader("Authorization", authHeader);

    applyTlsOption(request, targetUrl, cfg.verifyTls);
    return request;
}

TeamSyncRemoteResult pushTeamBundleRemote(const TeamSyncRemoteConfig &cfg,
                                          const TeamSyncCredentials &creds,
                                          const TeamWorkspaceBundle &bundle,
                                          const Cancellation &cancel,
                                          int timeoutMs) {
    TeamSyncRemoteResult result;
    if (cancel && cancel->load()) {
        result.error = QStringLiteral("远程推送操作已取消");
        return result;
    }

    QString err;
    if (!validateTeamSyncRemoteConfig(cfg, &err)) {
        result.error = err;
        return result;
    }

    const QByteArray jsonBytes = exportTeamBundleJson(bundle);
    if (jsonBytes.size() > kMaxRemoteBundleBytes) {
        result.error = QStringLiteral("团队配置包超过 8 MiB 远程上传上限");
        return result;
    }

    QString violation;
    if (!verifyBundleContainsNoSecrets(jsonBytes, &violation)) {
        result.error = violation;
        return result;
    }

    QNetworkRequest request;
    if (cfg.backend == TeamSyncBackend::WebDav) {
        request = buildWebDavSyncRequest(cfg, creds, &err);
    } else if (cfg.backend == TeamSyncBackend::S3Compatible) {
        const QByteArray payloadHash =
            QCryptographicHash::hash(jsonBytes, QCryptographicHash::Sha256).toHex();
        request = buildS3SyncRequest(cfg, creds, QByteArrayLiteral("PUT"),
                                     payloadHash, QDateTime::currentDateTimeUtc(), &err);
    } else {
        err = QStringLiteral("不支持的远程同步后端");
    }

    if (!err.isEmpty()) {
        result.error = err;
        return result;
    }

    return executeRemoteHttp(request, QByteArrayLiteral("PUT"), jsonBytes,
                             cfg.verifyTls, cancel, timeoutMs);
}

TeamSyncRemoteResult pullTeamBundleRemote(const TeamSyncRemoteConfig &cfg,
                                          const TeamSyncCredentials &creds,
                                          const Cancellation &cancel,
                                          int timeoutMs) {
    TeamSyncRemoteResult result;
    if (cancel && cancel->load()) {
        result.error = QStringLiteral("远程拉取操作已取消");
        return result;
    }

    QString err;
    if (!validateTeamSyncRemoteConfig(cfg, &err)) {
        result.error = err;
        return result;
    }

    QNetworkRequest request;
    if (cfg.backend == TeamSyncBackend::WebDav) {
        request = buildWebDavSyncRequest(cfg, creds, &err);
    } else if (cfg.backend == TeamSyncBackend::S3Compatible) {
        static const QByteArray kEmptySha256 =
            QByteArrayLiteral("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
        request = buildS3SyncRequest(cfg, creds, QByteArrayLiteral("GET"),
                                     kEmptySha256, QDateTime::currentDateTimeUtc(), &err);
    } else {
        err = QStringLiteral("不支持的远程同步后端");
    }

    if (!err.isEmpty()) {
        result.error = err;
        return result;
    }

    return executeRemoteHttp(request, QByteArrayLiteral("GET"), QByteArray(),
                             cfg.verifyTls, cancel, timeoutMs);
}

QString formatTeamDiffSummaryMarkdown(const QVector<TeamDiffItem> &diffs) {
    int onlyLocal = 0;
    int onlyRemote = 0;
    int modified = 0;
    int identical = 0;
    QVector<const TeamDiffItem *> changed;
    for (const auto &d : diffs) {
        switch (d.kind) {
        case TeamDiffKind::OnlyLocal:
            ++onlyLocal;
            changed.push_back(&d);
            break;
        case TeamDiffKind::OnlyRemote:
            ++onlyRemote;
            changed.push_back(&d);
            break;
        case TeamDiffKind::Modified:
            ++modified;
            changed.push_back(&d);
            break;
        case TeamDiffKind::Identical:
            ++identical;
            break;
        }
    }

    auto escCell = [](QString s) {
        s.replace(QLatin1Char('|'), QStringLiteral("\\|"));
        s.replace(QStringLiteral("\r\n"), QStringLiteral(" "));
        s.replace(QLatin1Char('\r'), QLatin1Char(' '));
        s.replace(QLatin1Char('\n'), QLatin1Char(' '));
        return s.trimmed();
    };

    QStringList lines;
    lines << QStringLiteral("# 团队工作区同步差异预览");
    lines << QString();
    lines << quesail::trText(QStringLiteral("- **汇总**：一致 %1 项 · 仅本地 %2 项 · 仅远端 %3 项 · 冲突变更 %4 项"))
                 .arg(identical)
                 .arg(onlyLocal)
                 .arg(onlyRemote)
                 .arg(modified);
    lines << QString();
    if (changed.isEmpty()) {
        lines << QStringLiteral("本地与远端工作区完全一致。");
        return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
    }

    lines << QStringLiteral("| 类别 | 名称 | 状态 | 本地 | 远端 |");
    lines << QStringLiteral("| --- | --- | --- | --- | --- |");
    for (const TeamDiffItem *d : changed) {
        const QString status = d->kind == TeamDiffKind::OnlyLocal
            ? QStringLiteral("仅本地")
            : (d->kind == TeamDiffKind::OnlyRemote ? QStringLiteral("仅远端") : QStringLiteral("已修改"));
        const QString title = d->label.trimmed().isEmpty() ? d->key : d->label;
        lines << QStringLiteral("| %1 | %2 | %3 | %4 | %5 |")
                     .arg(escCell(d->category), escCell(title), status,
                          escCell(d->localSummary), escCell(d->remoteSummary));
    }
    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

namespace {
QString sanitizeBackupSegment(const QString &raw, const QString &fallback) {
    QString clean = raw.trimmed();
    static const QRegularExpression badCharsRe(QStringLiteral("[^A-Za-z0-9._-]+"));
    clean.replace(badCharsRe, QStringLiteral("_"));
    clean.replace(QStringLiteral(".."), QStringLiteral("_"));
    while (clean.startsWith(QLatin1Char('.')) || clean.startsWith(QLatin1Char('_')))
        clean.remove(0, 1);
    while (clean.endsWith(QLatin1Char('.')))
        clean.chop(1);
    return clean.isEmpty() ? fallback : clean;
}
} // namespace

QString buildRemoteBackupObjectKey(const QString &prefix,
                                   const QString &connectionName,
                                   const QString &databaseName,
                                   const QString &extension,
                                   const QDateTime &utcTimestamp) {
    QStringList prefixSegments;
    const QString normalizedPrefix = QString(prefix).replace(QLatin1Char('\\'), QLatin1Char('/'));
    for (const QString &seg : normalizedPrefix.split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        if (seg == QLatin1String(".") || seg == QLatin1String(".."))
            continue;
        prefixSegments << sanitizeBackupSegment(seg, QStringLiteral("backups"));
    }

    const QString connSeg = sanitizeBackupSegment(connectionName, QStringLiteral("connection"));
    const QString dbSeg = sanitizeBackupSegment(databaseName, QStringLiteral("database"));
    QString extSeg = extension.trimmed();
    while (extSeg.startsWith(QLatin1Char('.')))
        extSeg.remove(0, 1);
    if (extSeg.isEmpty())
        extSeg = QStringLiteral("sql.gz");

    const QDateTime ts = utcTimestamp.isValid() ? utcTimestamp.toUTC() : QDateTime::currentDateTimeUtc();
    const QString stamp = ts.toString(QStringLiteral("yyyyMMdd'T'HHmmss'Z'"));
    const QString leaf = QStringLiteral("%1_%2.%3").arg(dbSeg, stamp, extSeg);

    QStringList fullSegments = prefixSegments;
    fullSegments << connSeg << leaf;
    return fullSegments.join(QLatin1Char('/'));
}

QStringList selectExpiredBackupKeys(const QVector<QPair<QString, qint64>> &keyAndUtcMs,
                                    const BackupRetentionPolicy &policy,
                                    qint64 nowUtcMs) {
    if (keyAndUtcMs.isEmpty())
        return {};
    QVector<QPair<QString, qint64>> sorted = keyAndUtcMs;
    std::sort(sorted.begin(), sorted.end(), [](const auto &a, const auto &b) {
        return a.second == b.second ? a.first < b.first : a.second > b.second;
    });

    const qint64 cutoffMs = policy.maxAgeDays > 0
        ? nowUtcMs - qint64(policy.maxAgeDays) * 86400000LL
        : std::numeric_limits<qint64>::min();

    QStringList expired;
    for (int i = 0; i < sorted.size(); ++i) {
        const bool overCount = policy.maxKeepCount > 0 && i >= policy.maxKeepCount;
        const bool tooOld = policy.maxAgeDays > 0 && sorted.at(i).second < cutoffMs;
        if (overCount || tooOld)
            expired.append(sorted.at(i).first);
    }
    std::sort(expired.begin(), expired.end());
    return expired;
}

} // namespace quesail
