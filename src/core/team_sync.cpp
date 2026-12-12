#include "quesail/team_sync.hpp"

#include <QDateTime>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <cstdio>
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
                    *violationReason = QStringLiteral("检测到不允许同步的敏感字段：%1").arg(it.key());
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
        parts << QStringLiteral("用户:%1").arg(c.username);
    if (c.environment != ConnectionEnvironment::Unspecified)
        parts << QStringLiteral("环境:%1").arg(connectionEnvironmentLabel(c.environment));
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
    obj.insert(QStringLiteral("database"), c.database);
    obj.insert(QStringLiteral("driver"), databaseKindKey(c.driver));
    obj.insert(QStringLiteral("environment"), connectionEnvironmentKey(c.environment));
    obj.insert(QStringLiteral("group"), c.group);
    obj.insert(QStringLiteral("host"), c.host);
    obj.insert(QStringLiteral("id"), c.id);
    obj.insert(QStringLiteral("name"), c.name);
    obj.insert(QStringLiteral("port"), c.port);
    obj.insert(QStringLiteral("readOnly"), c.readOnly);
    obj.insert(QStringLiteral("schema"), c.schema);
    obj.insert(QStringLiteral("sshHost"), c.sshHost);
    obj.insert(QStringLiteral("sshPort"), c.sshPort);
    obj.insert(QStringLiteral("sshUser"), c.sshUser);
    obj.insert(QStringLiteral("username"), c.username);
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

} // namespace

bool TeamConnectionSpec::operator==(const TeamConnectionSpec &other) const {
    return std::tie(id, name, group, driver, host, port, database, schema, username,
                    environment, readOnly, sshHost, sshPort, sshUser) ==
           std::tie(other.id, other.name, other.group, other.driver, other.host, other.port,
                    other.database, other.schema, other.username, other.environment, other.readOnly,
                    other.sshHost, other.sshPort, other.sshUser);
}

bool TeamSnippetSpec::operator==(const TeamSnippetSpec &other) const {
    return std::tie(id, name, dialectKey, sql, category) ==
           std::tie(other.id, other.name, other.dialectKey, other.sql, other.category);
}

bool TeamWorkspaceBundle::operator==(const TeamWorkspaceBundle &other) const {
    return std::tie(formatVersion, workspaceName, exportedAtIso, connections, snippets, maskedColumnPatterns) ==
           std::tie(other.formatVersion, other.workspaceName, other.exportedAtIso,
                    other.connections, other.snippets, other.maskedColumnPatterns);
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
            *violationReason = QStringLiteral("团队配置 JSON 格式无效：%1").arg(parseError.errorString());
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
            *error = QStringLiteral("不支持的团队配置版本：%1").arg(version);
        return {};
    }

    TeamWorkspaceBundle bundle;
    bundle.formatVersion = version;
    bundle.workspaceName = root.value(QStringLiteral("workspaceName")).toString();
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
            copy.name = rc.name.isEmpty() ? copy.id : rc.name + QStringLiteral(" (团队)");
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
            copy.name = rs.name.isEmpty() ? copy.id : rs.name + QStringLiteral(" (团队)");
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

} // namespace quesail
