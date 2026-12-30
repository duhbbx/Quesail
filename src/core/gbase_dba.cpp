// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/gbase_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QVariant>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMaxIdentifierLen = 128;
constexpr int kMaxSqlLimit = 500;
constexpr int kDefaultDbaMaxRows = 200;
constexpr qint64 kDefaultDbaMaxBytes = 4 * 1024 * 1024;
constexpr int kDefaultDbaMaxCellBytes = 32768;

bool hasControlChars(const QString &text, bool allowNewlines = false) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch == 0)
            return true;
        if (ch < 0x20 || ch == 0x7f) {
            if (allowNewlines && (ch == '\n' || ch == '\r' || ch == '\t'))
                continue;
            return true;
        }
    }
    return false;
}

int clampLimit(int limit) {
    return std::max(1, std::min(limit, kMaxSqlLimit));
}

int findColumnIndex(const QueryResult &result, const QStringList &candidates) {
    for (int c = 0; c < int(candidates.size()); ++c) {
        const QString &candidate = candidates.at(c);
        for (int i = 0; i < int(result.columns.size()); ++i) {
            if (result.columns.at(i).trimmed().compare(candidate, Qt::CaseInsensitive) == 0)
                return i;
        }
    }
    return -1;
}

QVariant cellAt(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return {};
    return row.at(index);
}

QString stringCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return {};
    return v.toString().trimmed();
}

qint64 intCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return 0;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    return ok ? n : 0;
}

double doubleCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return 0.0;
    bool ok = false;
    const double d = v.toDouble(&ok);
    return (ok && std::isfinite(d)) ? d : 0.0;
}

QString formatBytes(qint64 bytes) {
    if (bytes < 0)
        return QStringLiteral("-");
    const double b = static_cast<double>(bytes);
    if (bytes < 1024LL)
        return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024LL * 1024LL)
        return QStringLiteral("%1 KB").arg(QString::number(b / 1024.0, 'f', 1));
    if (bytes < 1024LL * 1024LL * 1024LL)
        return QStringLiteral("%1 MB").arg(QString::number(b / (1024.0 * 1024.0), 'f', 1));
    return QStringLiteral("%1 GB").arg(QString::number(b / (1024.0 * 1024.0 * 1024.0), 'f', 2));
}

QString shellQuote(const QString &raw) {
    if (raw.isEmpty())
        return QStringLiteral("''");
    bool safe = true;
    for (int i = 0; i < int(raw.size()); ++i) {
        const QChar ch = raw.at(i);
        const bool ok = ch.isLetterOrNumber() || ch == QLatin1Char('_') ||
                        ch == QLatin1Char('-') || ch == QLatin1Char('.') ||
                        ch == QLatin1Char('/') || ch == QLatin1Char(':') ||
                        ch == QLatin1Char('@');
        if (!ok) {
            safe = false;
            break;
        }
    }
    if (safe)
        return raw;
    QString escaped = raw;
    escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString safeHost(const ConnectionProfile &profile) {
    const QString h = profile.host.trimmed();
    return h.isEmpty() ? QStringLiteral("127.0.0.1") : h;
}

int safePort(const ConnectionProfile &profile) {
    if (profile.port > 0 && profile.port <= 65535)
        return profile.port;
    return GbaseDbaDefaultPort(profile.driver);
}

QString safeUser(const ConnectionProfile &profile) {
    const QString u = profile.user.trimmed();
    return u.isEmpty() ? GbaseDbaDefaultUser(profile.driver) : u;
}

QString safeDb(const ConnectionProfile &profile, const QString &fallback) {
    const QString d = profile.database.trimmed();
    return d.isEmpty() ? fallback : d;
}

QString firstNonEmpty(const QVector<QVariant> &row,
                      const QueryResult &result,
                      const QStringList &candidates) {
    const int idx = findColumnIndex(result, candidates);
    return (idx >= 0) ? stringCell(row, idx) : QString{};
}

qint64 firstInt(const QVector<QVariant> &row,
                const QueryResult &result,
                const QStringList &candidates) {
    const int idx = findColumnIndex(result, candidates);
    return (idx >= 0) ? intCell(row, idx) : 0;
}

double firstDouble(const QVector<QVariant> &row,
                   const QueryResult &result,
                   const QStringList &candidates) {
    const int idx = findColumnIndex(result, candidates);
    return (idx >= 0) ? doubleCell(row, idx) : 0.0;
}

} // namespace

// ---------------------------------------------------------------------------
// Engine Helpers
// ---------------------------------------------------------------------------

GbaseDbaEngine GbaseDbaEngineForKind(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::GBase8a:
        return GbaseDbaEngine::GBase8a;
    case DatabaseKind::GBase8s:
        return GbaseDbaEngine::GBase8s;
    case DatabaseKind::GBase8c:
        return GbaseDbaEngine::GBase8c;
    default:
        return GbaseDbaEngine::Unknown;
    }
}

bool GbaseDbaIsSupportedKind(DatabaseKind kind) {
    return GbaseDbaEngineForKind(kind) != GbaseDbaEngine::Unknown;
}

QString GbaseDbaEngineDisplayName(DatabaseKind kind) {
    switch (GbaseDbaEngineForKind(kind)) {
    case GbaseDbaEngine::GBase8a:
        return QStringLiteral("GBase 8a");
    case GbaseDbaEngine::GBase8s:
        return QStringLiteral("GBase 8s");
    case GbaseDbaEngine::GBase8c:
        return QStringLiteral("GBase 8c");
    case GbaseDbaEngine::Unknown:
        break;
    }
    return QStringLiteral("GBase");
}

int GbaseDbaDefaultPort(DatabaseKind kind) {
    switch (GbaseDbaEngineForKind(kind)) {
    case GbaseDbaEngine::GBase8a:
        return 5258;
    case GbaseDbaEngine::GBase8s:
        return 9088;
    case GbaseDbaEngine::GBase8c:
        return 5432;
    case GbaseDbaEngine::Unknown:
        break;
    }
    return 5258;
}

QString GbaseDbaDefaultUser(DatabaseKind kind) {
    switch (GbaseDbaEngineForKind(kind)) {
    case GbaseDbaEngine::GBase8a:
        return QStringLiteral("gbase");
    case GbaseDbaEngine::GBase8s:
        return QStringLiteral("gbasedbt");
    case GbaseDbaEngine::GBase8c:
        return QStringLiteral("gbase");
    case GbaseDbaEngine::Unknown:
        break;
    }
    return QStringLiteral("gbase");
}

// ---------------------------------------------------------------------------
// Validation, Quoting & Secret Redaction
// ---------------------------------------------------------------------------

QString GbaseDbaValidateSingleLine(const QString &value,
                                   const QString &label,
                                   bool required) {
    const QString name = label.isEmpty() ? trText(QStringLiteral("参数")) : label;
    const QString trimmed = value.trimmed();
    if (required && trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(name).toStdString());
    }
    if (hasControlChars(value, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(name).toStdString());
    }
    return trimmed;
}

int GbaseDbaValidatePort(int port) {
    if (port < 1 || port > 65535) {
        throw std::runtime_error(
            trText(QStringLiteral("端口必须在 1 到 65535 之间")).toStdString());
    }
    return port;
}

QString GbaseDbaQuoteIdentifier(const QString &identifier,
                                DatabaseKind kind,
                                const QString &label) {
    const QString name = label.isEmpty() ? trText(QStringLiteral("标识符")) : label;
    const QString trimmed = GbaseDbaValidateSingleLine(identifier, name, true);
    if (int(trimmed.size()) > kMaxIdentifierLen) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度不能超过 %2 个字符"))
                .arg(name)
                .arg(kMaxIdentifierLen)
                .toStdString());
    }
    if (trimmed.contains(QLatin1Char(';'))) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能包含分号")).arg(name).toStdString());
    }
    if (GbaseDbaEngineForKind(kind) == GbaseDbaEngine::GBase8a) {
        QString escaped = trimmed;
        escaped.replace(QLatin1Char('`'), QStringLiteral("``"));
        return QLatin1Char('`') + escaped + QLatin1Char('`');
    }
    QString escaped = trimmed;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString GbaseDbaQuoteQualifiedTable(const QString &schema,
                                    const QString &table,
                                    DatabaseKind kind) {
    const QString tbl = GbaseDbaQuoteIdentifier(
        table, kind, trText(QStringLiteral("表名")));
    const QString trimmedSchema = schema.trimmed();
    if (trimmedSchema.isEmpty())
        return tbl;
    const QString sch = GbaseDbaQuoteIdentifier(
        trimmedSchema, kind, trText(QStringLiteral("库 / Schema 名")));
    return sch + QLatin1Char('.') + tbl;
}

QString GbaseDbaQuoteSqlLiteral(const QString &value, const QString &label) {
    const QString name = label.isEmpty() ? trText(QStringLiteral("字符串参数")) : label;
    if (hasControlChars(value, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(name).toStdString());
    }
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString GbaseDbaValidateSessionId(const QString &sessionId) {
    const QString label = trText(QStringLiteral("会话 ID"));
    const QString trimmed = GbaseDbaValidateSingleLine(sessionId, label, true);
    static const QRegularExpression re(QStringLiteral(R"re(^[0-9]{1,20}$)re"));
    if (!re.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("会话 ID 必须为正整数")).toStdString());
    }
    bool ok = false;
    const qint64 id = trimmed.toLongLong(&ok);
    if (!ok || id <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("会话 ID 必须大于 0")).toStdString());
    }
    return QString::number(id);
}

QString GbaseDbaRedactSecrets(const QString &text) {
    QString out = text;

    // Authorization headers
    static const QRegularExpression kAuthHeaderRe(
        QStringLiteral(R"re((Authorization\s*:\s*(?:Bearer|Token|Basic)\s+)(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)[^\s"']+)re"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(kAuthHeaderRe, QStringLiteral("\\1<TOKEN>"));

    // Environment variable credentials
    static const QRegularExpression kEnvPwRe(
        QStringLiteral(R"re(((?:^|[^A-Za-z0-9_])(?:GBASE_PASSWORD|GSPASSWORD|ONPASSWORD|PGPASSWORD|DBPASSWORD|MYSQL_PWD|PASSWORD|PASSWD)\s*=\s*)(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)(?:"[^"]*"|'[^']*'|[^\s]+))re"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(kEnvPwRe, QStringLiteral("\\1<PASSWORD>"));

    // Long secret flags (--password, --passwd, --token, --api-key, --secret)
    static const QRegularExpression kLongSecretRe(
        QStringLiteral(R"re(((?:^|[^A-Za-z0-9-])--(?:password|passwd|token|api-key|secret)(?:=|\s+))(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)(?:"[^"]*"|'[^']*'|[^\s]+))re"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(kLongSecretRe, QStringLiteral("\\1<PASSWORD>"));

    // Case-sensitive lowercase -p / -pw password flags (never match -P port!).
    static const QRegularExpression kLowerPFlagRe(
        QStringLiteral(R"re(((^|[^A-Za-z0-9-])-p(?:w)?(?:\s+|=))(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)(?:"[^"]*"|'[^']*'|[^\s]+))re"));
    out.replace(kLowerPFlagRe, QStringLiteral("\\1<PASSWORD>"));

    // Attached -p<secret> only when lowercase -p and not -pw or a placeholder
    static const QRegularExpression kLowerPAttachedRe(
        QStringLiteral(R"re(((^|[^A-Za-z0-9-])-p)(?!w(?:\s|$|=))(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)(?=[A-Za-z0-9_!@#$%^&*+=.-])[^\s"']+)re"));
    out.replace(kLowerPAttachedRe, QStringLiteral("\\1<PASSWORD>"));

    // Case-sensitive -P used by some tools is explicitly NOT redacted when numeric port.
    // Guarded separately without CaseInsensitiveOption so port numbers remain intact.
    static const QRegularExpression kUpperPFlagRe(
        QStringLiteral(R"re(((^|[^A-Za-z0-9-])-P\s+)(?![0-9]{1,5}(?:\s|$))(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)(?:"[^"]*"|'[^']*'|[^\s]+))re"));
    out.replace(kUpperPFlagRe, QStringLiteral("\\1<REDACTED>"));

    // URI embedded password scheme://user:pass@host
    static const QRegularExpression kUriPwRe(
        QStringLiteral(R"re(([A-Za-z][A-Za-z0-9+.-]*://[^/\s:@]+:)(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)[^/\s@]+@)re"));
    out.replace(kUriPwRe, QStringLiteral("\\1<PASSWORD>@"));

    return out;
}

// ---------------------------------------------------------------------------
// Page 0: Cluster Nodes, Shards & Coordinator Topology
// ---------------------------------------------------------------------------

QString GbaseDbaBuildClusterNodesSql(DatabaseKind kind) {
    switch (GbaseDbaEngineForKind(kind)) {
    case GbaseDbaEngine::GBase8a:
        return QStringLiteral("SHOW NODES;");
    case GbaseDbaEngine::GBase8s:
        return QStringLiteral(
            "SELECT FIRST 200 chknum, dbsnum, fname, pagesize, chksize, nfree, "
            "is_offline, is_recovering FROM sysmaster:syschunks ORDER BY dbsnum, chknum;");
    case GbaseDbaEngine::GBase8c:
        return QStringLiteral(
            "SELECT node_name, node_type, node_port, node_host, "
            "node_is_primary, node_is_central, node_id "
            "FROM pgxc_node ORDER BY node_type, node_name LIMIT 200;");
    case GbaseDbaEngine::Unknown:
        break;
    }
    return {};
}

QString GbaseDbaBuildClusterStatusSql(DatabaseKind kind) {
    switch (GbaseDbaEngineForKind(kind)) {
    case GbaseDbaEngine::GBase8a:
        return QStringLiteral("SHOW CLUSTER STATUS;");
    case GbaseDbaEngine::GBase8s:
        return trText(QStringLiteral(
            "-- GBase 8s 检查点与实例状态（可配合 CLI: onstat - 查看完整状态）\n")) +
            QStringLiteral(
                "SELECT FIRST 50 * FROM sysmaster:syschecks ORDER BY chkpt_id DESC;");
    case GbaseDbaEngine::GBase8c:
        return QStringLiteral(
            "SELECT pid, application_name, client_addr, state, sync_state, "
            "sender_sent_location, receiver_replay_location "
            "FROM pg_stat_replication ORDER BY application_name LIMIT 100;");
    case GbaseDbaEngine::Unknown:
        break;
    }
    return {};
}

QString GbaseDbaBuildClusterTopologySql(DatabaseKind kind, int limit) {
    const int n = clampLimit(limit);
    switch (GbaseDbaEngineForKind(kind)) {
    case GbaseDbaEngine::GBase8a:
        return QStringLiteral(
                   "SELECT TABLE_SCHEMA, TABLE_NAME, VC_NAME, TABLE_DISTRIBUTE_TYPE, "
                   "DISTRIBUTE_COLUMN, TABLE_ROWS, DATA_LENGTH "
                   "FROM information_schema.CLUSTER_TABLES "
                   "ORDER BY TABLE_SCHEMA, TABLE_NAME LIMIT %1;")
            .arg(n);
    case GbaseDbaEngine::GBase8s:
        return QStringLiteral(
                   "SELECT FIRST %1 name, dbsnum, owner, pagesize, is_temp, is_blobspace, is_sbspace "
                   "FROM sysmaster:sysdbspaces ORDER BY dbsnum;")
            .arg(n);
    case GbaseDbaEngine::GBase8c:
        return QStringLiteral(
                   "SELECT n.node_name, n.node_type, n.node_host, n.node_port, "
                   "CASE WHEN n.node_is_primary THEN 'PRIMARY' ELSE 'STANDBY' END AS role, "
                   "r.state AS repl_state, r.sync_state "
                   "FROM pgxc_node n "
                   "LEFT JOIN pg_stat_replication r ON r.application_name = n.node_name "
                   "ORDER BY n.node_type, n.node_name LIMIT %1;")
            .arg(n);
    case GbaseDbaEngine::Unknown:
        break;
    }
    return {};
}

QString GbaseDbaBuildClusterCliPreview(DatabaseKind kind, const ConnectionProfile &profile) {
    const QString host = shellQuote(safeHost(profile));
    const int port = safePort(profile);
    const QString user = shellQuote(safeUser(profile));
    switch (GbaseDbaEngineForKind(kind)) {
    case GbaseDbaEngine::GBase8a:
        return trText(QStringLiteral("# GBase 8a 集群状态与节点拓扑检查（密码请交互输入或通过环境变量提供）\n")) +
               QStringLiteral("gcadmin showcluster\n") +
               QStringLiteral("gccli -h %1 -P %2 -u %3 -p <PASSWORD> -e \"SHOW NODES; SHOW CLUSTER STATUS;\"")
                   .arg(host)
                   .arg(port)
                   .arg(user);
    case GbaseDbaEngine::GBase8s:
        return trText(QStringLiteral("# GBase 8s 实例与 Chunk 状态检查（请在实例宿主或管理节点执行）\n")) +
               QStringLiteral("onstat -\n") +
               QStringLiteral("onstat -d\n") +
               QStringLiteral("onstat -g sql\n") +
               trText(QStringLiteral("# SQL 连接目标: %1:%2 (user=%3)")).arg(host).arg(port).arg(user);
    case GbaseDbaEngine::GBase8c:
        return trText(QStringLiteral("# GBase 8c CN/DN 拓扑与复制健康检查（请通过 -W 交互输入密码）\n")) +
               QStringLiteral("gs_om -t status --detail\n") +
               QStringLiteral("gsql -h %1 -p %2 -U %3 -W -d %4 -c \"SELECT node_name, node_type, node_host, node_port FROM pgxc_node;\"")
                   .arg(host)
                   .arg(port)
                   .arg(user, shellQuote(safeDb(profile, QStringLiteral("postgres"))));
    case GbaseDbaEngine::Unknown:
        break;
    }
    return {};
}

QVector<GbaseDbaNodeInfo> GbaseDbaParseClusterNodes(DatabaseKind kind,
                                                    const QueryResult &result) {
    QVector<GbaseDbaNodeInfo> out;
    out.reserve(int(result.rows.size()));
    const GbaseDbaEngine engine = GbaseDbaEngineForKind(kind);
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        GbaseDbaNodeInfo info;
        if (engine == GbaseDbaEngine::GBase8a) {
            info.nodeId = firstNonEmpty(row, result, QStringList{QStringLiteral("node_id"), QStringLiteral("id"), QStringLiteral("nodeid")});
            info.nodeName = firstNonEmpty(row, result, QStringList{QStringLiteral("node_name"), QStringLiteral("name"), QStringLiteral("host")});
            info.role = firstNonEmpty(row, result, QStringList{QStringLiteral("node_type"), QStringLiteral("role"), QStringLiteral("type")});
            info.status = firstNonEmpty(row, result, QStringList{QStringLiteral("status"), QStringLiteral("state"), QStringLiteral("data_state")});
            info.host = firstNonEmpty(row, result, QStringList{QStringLiteral("ip"), QStringLiteral("host"), QStringLiteral("node_ip")});
            info.port = firstNonEmpty(row, result, QStringList{QStringLiteral("port"), QStringLiteral("node_port")});
            info.detail = firstNonEmpty(row, result, QStringList{QStringLiteral("vc_name"), QStringLiteral("rack"), QStringLiteral("info")});
            if (info.nodeId.isEmpty())
                info.nodeId = QString::number(i + 1);
            if (info.nodeName.isEmpty())
                info.nodeName = info.host;
        } else if (engine == GbaseDbaEngine::GBase8s) {
            const qint64 chknum = firstInt(row, result, QStringList{QStringLiteral("chknum")});
            const qint64 dbsnum = firstInt(row, result, QStringList{QStringLiteral("dbsnum")});
            const qint64 offline = firstInt(row, result, QStringList{QStringLiteral("is_offline")});
            const qint64 recovering = firstInt(row, result, QStringList{QStringLiteral("is_recovering")});
            const qint64 pageSize = firstInt(row, result, QStringList{QStringLiteral("pagesize")});
            const qint64 chksize = firstInt(row, result, QStringList{QStringLiteral("chksize")});
            const qint64 nfree = firstInt(row, result, QStringList{QStringLiteral("nfree")});
            info.nodeId = QString::number(chknum);
            info.nodeName = QStringLiteral("chunk_%1 (dbs:%2)").arg(chknum).arg(dbsnum);
            info.role = QStringLiteral("CHUNK");
            if (offline != 0)
                info.status = QStringLiteral("OFFLINE");
            else if (recovering != 0)
                info.status = QStringLiteral("RECOVERING");
            else
                info.status = QStringLiteral("ONLINE");
            info.host = firstNonEmpty(row, result, QStringList{QStringLiteral("fname"), QStringLiteral("path")});
            info.port = QStringLiteral("-");
            info.detail = QStringLiteral("pages=%1 free=%2 pageSize=%3").arg(chksize).arg(nfree).arg(pageSize);
        } else {
            info.nodeId = firstNonEmpty(row, result, QStringList{QStringLiteral("node_id"), QStringLiteral("oid")});
            info.nodeName = firstNonEmpty(row, result, QStringList{QStringLiteral("node_name"), QStringLiteral("application_name")});
            info.role = firstNonEmpty(row, result, QStringList{QStringLiteral("node_type"), QStringLiteral("role")});
            const QString primary = firstNonEmpty(row, result, QStringList{QStringLiteral("node_is_primary")});
            const QString replState = firstNonEmpty(row, result, QStringList{QStringLiteral("repl_state"), QStringLiteral("state")});
            if (!replState.isEmpty())
                info.status = replState;
            else if (primary.compare(QLatin1String("t"), Qt::CaseInsensitive) == 0 ||
                     primary.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0)
                info.status = QStringLiteral("PRIMARY");
            else
                info.status = QStringLiteral("ACTIVE");
            info.host = firstNonEmpty(row, result, QStringList{QStringLiteral("node_host"), QStringLiteral("client_addr")});
            info.port = firstNonEmpty(row, result, QStringList{QStringLiteral("node_port")});
            info.detail = firstNonEmpty(row, result, QStringList{QStringLiteral("sync_state"), QStringLiteral("node_is_central")});
            if (info.nodeId.isEmpty())
                info.nodeId = QString::number(i + 1);
        }
        if (info.nodeName.isEmpty() && !row.isEmpty())
            info.nodeName = stringCell(row, 0);
        out.append(info);
    }
    return out;
}

QVector<GbaseDbaClusterTableInfo> GbaseDbaParseClusterTables(DatabaseKind kind,
                                                             const QueryResult &result) {
    QVector<GbaseDbaClusterTableInfo> out;
    out.reserve(int(result.rows.size()));
    const GbaseDbaEngine engine = GbaseDbaEngineForKind(kind);
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        GbaseDbaClusterTableInfo info;
        if (engine == GbaseDbaEngine::GBase8a) {
            info.schema = firstNonEmpty(row, result, QStringList{QStringLiteral("TABLE_SCHEMA"), QStringLiteral("schema_name")});
            info.tableName = firstNonEmpty(row, result, QStringList{QStringLiteral("TABLE_NAME"), QStringLiteral("table_name")});
            info.nodeGroup = firstNonEmpty(row, result, QStringList{QStringLiteral("VC_NAME"), QStringLiteral("node_group")});
            info.distribution = firstNonEmpty(row, result, QStringList{QStringLiteral("TABLE_DISTRIBUTE_TYPE"), QStringLiteral("distribution")});
            info.hashColumn = firstNonEmpty(row, result, QStringList{QStringLiteral("DISTRIBUTE_COLUMN"), QStringLiteral("hash_col")});
            const qint64 dataLen = firstInt(row, result, QStringList{QStringLiteral("DATA_LENGTH"), QStringLiteral("size_bytes")});
            info.sizePretty = dataLen > 0 ? formatBytes(dataLen) : QStringLiteral("-");
            const qint64 rows = firstInt(row, result, QStringList{QStringLiteral("TABLE_ROWS"), QStringLiteral("row_count")});
            info.detail = QStringLiteral("rows=%1").arg(rows);
        } else if (engine == GbaseDbaEngine::GBase8s) {
            info.schema = firstNonEmpty(row, result, QStringList{QStringLiteral("owner"), QStringLiteral("dbsnum")});
            info.tableName = firstNonEmpty(row, result, QStringList{QStringLiteral("name"), QStringLiteral("tabname")});
            info.nodeGroup = firstNonEmpty(row, result, QStringList{QStringLiteral("dbsnum")});
            const qint64 isTemp = firstInt(row, result, QStringList{QStringLiteral("is_temp")});
            info.distribution = isTemp ? QStringLiteral("TEMP") : QStringLiteral("DBSPACE");
            info.hashColumn = QStringLiteral("-");
            const qint64 pageSize = firstInt(row, result, QStringList{QStringLiteral("pagesize")});
            info.sizePretty = pageSize > 0 ? formatBytes(pageSize) : QStringLiteral("-");
            info.detail = firstNonEmpty(row, result, QStringList{QStringLiteral("is_blobspace"), QStringLiteral("is_sbspace")});
        } else {
            info.schema = firstNonEmpty(row, result, QStringList{QStringLiteral("node_type"), QStringLiteral("schemaname")});
            info.tableName = firstNonEmpty(row, result, QStringList{QStringLiteral("node_name"), QStringLiteral("relname")});
            info.nodeGroup = firstNonEmpty(row, result, QStringList{QStringLiteral("node_host"), QStringLiteral("pgroup")});
            info.distribution = firstNonEmpty(row, result, QStringList{QStringLiteral("role"), QStringLiteral("pclocatortype")});
            info.hashColumn = firstNonEmpty(row, result, QStringList{QStringLiteral("sync_state"), QStringLiteral("pcattnum")});
            info.sizePretty = firstNonEmpty(row, result, QStringList{QStringLiteral("node_port")});
            info.detail = firstNonEmpty(row, result, QStringList{QStringLiteral("repl_state"), QStringLiteral("state")});
        }
        out.append(info);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Page 1: Storage Spaces, Chunks & Distribution Key Diagnostics
// ---------------------------------------------------------------------------

QString GbaseDbaBuildStorageSql(DatabaseKind kind, int limit) {
    const int n = clampLimit(limit);
    switch (GbaseDbaEngineForKind(kind)) {
    case GbaseDbaEngine::GBase8a:
        return QStringLiteral(
                   "SELECT TABLE_SCHEMA, TABLE_NAME, ENGINE, TABLE_ROWS, "
                   "DATA_LENGTH, INDEX_LENGTH, DATA_FREE "
                   "FROM information_schema.TABLES "
                   "WHERE TABLE_SCHEMA NOT IN ('information_schema','performance_schema','gbase','gclusterdb') "
                   "ORDER BY (DATA_LENGTH + INDEX_LENGTH) DESC LIMIT %1;")
            .arg(n);
    case GbaseDbaEngine::GBase8s:
        return QStringLiteral(
                   "SELECT FIRST %1 d.name AS dbspace_name, d.owner, c.chknum, c.fname, "
                   "c.pagesize, (c.chksize * c.pagesize) AS size_bytes, "
                   "(c.nfree * c.pagesize) AS free_bytes, "
                   "CASE WHEN c.is_offline = 1 THEN 'OFFLINE' "
                   "WHEN c.is_recovering = 1 THEN 'RECOVERING' ELSE 'ONLINE' END AS status "
                   "FROM sysmaster:sysdbspaces d "
                   "JOIN sysmaster:syschunks c ON d.dbsnum = c.dbsnum "
                   "ORDER BY d.dbsnum, c.chknum;")
            .arg(n);
    case GbaseDbaEngine::GBase8c:
        return QStringLiteral(
                   "SELECT spcname AS name, pg_get_userbyid(spcowner) AS owner, "
                   "pg_tablespace_location(oid) AS location, "
                   "pg_tablespace_size(oid) AS size_bytes, "
                   "pg_size_pretty(pg_tablespace_size(oid)) AS size_pretty "
                   "FROM pg_tablespace ORDER BY size_bytes DESC LIMIT %1;")
            .arg(n);
    case GbaseDbaEngine::Unknown:
        break;
    }
    return {};
}

QString GbaseDbaBuildChunkOrTablespaceSql(DatabaseKind kind, int limit) {
    const int n = clampLimit(limit);
    switch (GbaseDbaEngineForKind(kind)) {
    case GbaseDbaEngine::GBase8a:
        return QStringLiteral(
                   "SELECT TABLE_SCHEMA, TABLE_NAME, TABLE_DISTRIBUTE_TYPE, "
                   "DISTRIBUTE_COLUMN, DATA_LENGTH, TABLE_ROWS "
                   "FROM information_schema.CLUSTER_TABLES "
                   "ORDER BY DATA_LENGTH DESC LIMIT %1;")
            .arg(n);
    case GbaseDbaEngine::GBase8s:
        return QStringLiteral(
                   "SELECT FIRST %1 chknum, dbsnum, fname, pagesize, chksize, nfree, "
                   "is_offline, is_recovering FROM sysmaster:syschunks ORDER BY dbsnum, chknum;")
            .arg(n);
    case GbaseDbaEngine::GBase8c:
        return QStringLiteral(
                   "SELECT spcname, pg_get_userbyid(spcowner) AS owner, "
                   "pg_tablespace_location(oid) AS location, "
                   "pg_tablespace_size(oid) AS size_bytes "
                   "FROM pg_tablespace ORDER BY size_bytes DESC LIMIT %1;")
            .arg(n);
    case GbaseDbaEngine::Unknown:
        break;
    }
    return {};
}

QString GbaseDbaBuildSkewCheckSql(DatabaseKind kind,
                                  const QString &schema,
                                  const QString &table,
                                  int limit) {
    const int n = clampLimit(limit);
    const QString sch = schema.trimmed();
    const QString tbl = table.trimmed();
    switch (GbaseDbaEngineForKind(kind)) {
    case GbaseDbaEngine::GBase8a: {
        QString where;
        if (!sch.isEmpty() && !tbl.isEmpty()) {
            where = QStringLiteral("WHERE TABLE_SCHEMA = %1 AND TABLE_NAME = %2 ")
                        .arg(GbaseDbaQuoteSqlLiteral(sch, trText(QStringLiteral("库名"))),
                             GbaseDbaQuoteSqlLiteral(tbl, trText(QStringLiteral("表名"))));
        } else if (!sch.isEmpty()) {
            where = QStringLiteral("WHERE TABLE_SCHEMA = %1 ")
                        .arg(GbaseDbaQuoteSqlLiteral(sch, trText(QStringLiteral("库名"))));
        } else if (!tbl.isEmpty()) {
            where = QStringLiteral("WHERE TABLE_NAME = %1 ")
                        .arg(GbaseDbaQuoteSqlLiteral(tbl, trText(QStringLiteral("表名"))));
        }
        return QStringLiteral(
                   "SELECT TABLE_SCHEMA, TABLE_NAME, TABLE_DISTRIBUTE_TYPE, "
                   "DISTRIBUTE_COLUMN, TABLE_ROWS, DATA_LENGTH "
                   "FROM information_schema.CLUSTER_TABLES %1"
                   "ORDER BY DATA_LENGTH DESC LIMIT %2;")
            .arg(where)
            .arg(n);
    }
    case GbaseDbaEngine::GBase8s: {
        QString where;
        if (!tbl.isEmpty()) {
            where = QStringLiteral("AND t.tabname = %1 ")
                        .arg(GbaseDbaQuoteSqlLiteral(tbl, trText(QStringLiteral("表名"))));
        }
        return QStringLiteral(
                   "SELECT FIRST %1 t.dbsname, t.tabname, p.nrows, "
                   "(p.npused * p.pagesize) AS size_bytes, p.nextns AS extents "
                   "FROM sysmaster:systabnames t "
                   "JOIN sysmaster:sysptnhdr p ON t.partnum = p.partnum "
                   "WHERE t.dbsname NOT IN ('sysmaster','sysutils','sysadmin') %2"
                   "ORDER BY size_bytes DESC;")
            .arg(n)
            .arg(where);
    }
    case GbaseDbaEngine::GBase8c: {
        if (!tbl.isEmpty()) {
            const QString qualified = GbaseDbaQuoteQualifiedTable(sch, tbl, kind);
            return QStringLiteral(
                       "SELECT * FROM pgxc_get_table_skewness(%1) "
                       "ORDER BY dnname LIMIT %2;")
                .arg(GbaseDbaQuoteSqlLiteral(qualified, trText(QStringLiteral("目标表"))))
                .arg(n);
        }
        QString filter;
        if (!sch.isEmpty()) {
            filter = QStringLiteral("AND ns.nspname = %1 ")
                         .arg(GbaseDbaQuoteSqlLiteral(sch, trText(QStringLiteral("Schema"))));
        }
        return QStringLiteral(
                   "SELECT ns.nspname AS schemaname, c.relname AS tablename, "
                   "xc.pclocatortype AS dist_type, a.attname AS dist_key, "
                   "pg_relation_size(c.oid) AS size_bytes "
                   "FROM pgxc_class xc "
                   "JOIN pg_class c ON c.oid = xc.pcrelid "
                   "JOIN pg_namespace ns ON ns.oid = c.relnamespace "
                   "LEFT JOIN pg_attribute a ON a.attrelid = c.oid AND a.attnum = ANY(xc.pcattnum) "
                   "WHERE ns.nspname NOT IN ('pg_catalog','information_schema') %1"
                   "ORDER BY size_bytes DESC LIMIT %2;")
            .arg(filter)
            .arg(n);
    }
    case GbaseDbaEngine::Unknown:
        break;
    }
    return {};
}

QString GbaseDbaBuildOnspacesPreview(const ConnectionProfile &profile,
                                     const QString &dbspaceName,
                                     const QString &chunkPath,
                                     int sizeMb,
                                     int offsetKb) {
    Q_UNUSED(profile);
    const QString dbs = GbaseDbaValidateSingleLine(
        dbspaceName, trText(QStringLiteral("DBSpace 名称")), true);
    const QString path = GbaseDbaValidateSingleLine(
        chunkPath, trText(QStringLiteral("Chunk 路径")), true);
    if (sizeMb <= 0 || sizeMb > 1024 * 1024) {
        throw std::runtime_error(
            trText(QStringLiteral("Chunk 大小（MB）必须在 1 到 1048576 之间")).toStdString());
    }
    if (offsetKb < 0) {
        throw std::runtime_error(
            trText(QStringLiteral("偏移量（KB）不能为负数")).toStdString());
    }
    const int sizeKb = (sizeMb > 2097151) ? 2097151 : (sizeMb * 1024);
    return trText(QStringLiteral("# GBase 8s 添加 Chunk / 创建 DBSpace 预览（请先确认文件权限为 660 gbasedbt:gbasedbt）\n")) +
           QStringLiteral("onspaces -c -d %1 -p %2 -o %3 -s %4\n")
               .arg(shellQuote(dbs), shellQuote(path))
               .arg(offsetKb)
               .arg(sizeKb) +
           trText(QStringLiteral("# 如需向已有 DBSpace 追加 Chunk：\n")) +
           QStringLiteral("onspaces -a %1 -p %2 -o %3 -s %4")
               .arg(shellQuote(dbs), shellQuote(path))
               .arg(offsetKb)
               .arg(sizeKb);
}

QVector<GbaseDbaStorageInfo> GbaseDbaParseStorage(DatabaseKind kind,
                                                  const QueryResult &result) {
    QVector<GbaseDbaStorageInfo> out;
    out.reserve(int(result.rows.size()));
    const GbaseDbaEngine engine = GbaseDbaEngineForKind(kind);
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        GbaseDbaStorageInfo info;
        if (engine == GbaseDbaEngine::GBase8a) {
            const QString schema = firstNonEmpty(row, result, QStringList{QStringLiteral("TABLE_SCHEMA")});
            const QString table = firstNonEmpty(row, result, QStringList{QStringLiteral("TABLE_NAME")});
            info.name = schema.isEmpty() ? table : (schema + QLatin1Char('.') + table);
            info.kind = firstNonEmpty(row, result, QStringList{QStringLiteral("ENGINE"), QStringLiteral("TABLE_DISTRIBUTE_TYPE")});
            info.owner = schema;
            info.pathOrTarget = firstNonEmpty(row, result, QStringList{QStringLiteral("DISTRIBUTE_COLUMN")});
            const qint64 dataLen = firstInt(row, result, QStringList{QStringLiteral("DATA_LENGTH")});
            const qint64 idxLen = firstInt(row, result, QStringList{QStringLiteral("INDEX_LENGTH")});
            info.sizeBytes = dataLen + idxLen;
            info.freeBytes = firstInt(row, result, QStringList{QStringLiteral("DATA_FREE")});
            info.sizePretty = formatBytes(info.sizeBytes);
            info.status = QStringLiteral("ONLINE");
            const qint64 rows = firstInt(row, result, QStringList{QStringLiteral("TABLE_ROWS")});
            info.detail = QStringLiteral("rows=%1 free=%2").arg(rows).arg(formatBytes(info.freeBytes));
        } else if (engine == GbaseDbaEngine::GBase8s) {
            info.name = firstNonEmpty(row, result, QStringList{QStringLiteral("dbspace_name"), QStringLiteral("name")});
            const qint64 chknum = firstInt(row, result, QStringList{QStringLiteral("chknum")});
            info.kind = QStringLiteral("CHUNK #%1").arg(chknum);
            info.owner = firstNonEmpty(row, result, QStringList{QStringLiteral("owner")});
            info.pathOrTarget = firstNonEmpty(row, result, QStringList{QStringLiteral("fname")});
            info.sizeBytes = firstInt(row, result, QStringList{QStringLiteral("size_bytes")});
            info.freeBytes = firstInt(row, result, QStringList{QStringLiteral("free_bytes")});
            if (info.sizeBytes == 0) {
                const qint64 ps = firstInt(row, result, QStringList{QStringLiteral("pagesize")});
                info.sizeBytes = firstInt(row, result, QStringList{QStringLiteral("chksize")}) * ps;
                info.freeBytes = firstInt(row, result, QStringList{QStringLiteral("nfree")}) * ps;
            }
            info.sizePretty = formatBytes(info.sizeBytes);
            info.status = firstNonEmpty(row, result, QStringList{QStringLiteral("status")});
            if (info.status.isEmpty())
                info.status = QStringLiteral("ONLINE");
            info.detail = QStringLiteral("free=%1").arg(formatBytes(info.freeBytes));
        } else {
            info.name = firstNonEmpty(row, result, QStringList{QStringLiteral("name"), QStringLiteral("spcname")});
            info.kind = QStringLiteral("TABLESPACE");
            info.owner = firstNonEmpty(row, result, QStringList{QStringLiteral("owner")});
            info.pathOrTarget = firstNonEmpty(row, result, QStringList{QStringLiteral("location")});
            info.sizeBytes = firstInt(row, result, QStringList{QStringLiteral("size_bytes")});
            info.freeBytes = 0;
            info.sizePretty = firstNonEmpty(row, result, QStringList{QStringLiteral("size_pretty")});
            if (info.sizePretty.isEmpty())
                info.sizePretty = formatBytes(info.sizeBytes);
            info.status = QStringLiteral("ONLINE");
            info.detail = info.pathOrTarget.isEmpty() ? QStringLiteral("pg_default") : info.pathOrTarget;
        }
        out.append(info);
    }
    return out;
}

QVector<GbaseDbaSkewInfo> GbaseDbaParseSkew(DatabaseKind kind,
                                            const QueryResult &result) {
    QVector<GbaseDbaSkewInfo> out;
    out.reserve(int(result.rows.size()));
    const GbaseDbaEngine engine = GbaseDbaEngineForKind(kind);
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        GbaseDbaSkewInfo info;
        if (engine == GbaseDbaEngine::GBase8a) {
            info.schema = firstNonEmpty(row, result, QStringList{QStringLiteral("TABLE_SCHEMA")});
            info.tableName = firstNonEmpty(row, result, QStringList{QStringLiteral("TABLE_NAME")});
            info.nodeName = firstNonEmpty(row, result, QStringList{QStringLiteral("VC_NAME")});
            info.rowCount = firstInt(row, result, QStringList{QStringLiteral("TABLE_ROWS")});
            info.sizeBytes = firstInt(row, result, QStringList{QStringLiteral("DATA_LENGTH")});
            info.distributionKey = firstNonEmpty(row, result, QStringList{QStringLiteral("DISTRIBUTE_COLUMN")});
            const QString distType = firstNonEmpty(row, result, QStringList{QStringLiteral("TABLE_DISTRIBUTE_TYPE")});
            info.skewRatio = distType.isEmpty() ? QStringLiteral("-") : distType;
            info.status = info.distributionKey.isEmpty()
                              ? QStringLiteral("CHECK")
                              : QStringLiteral("OK");
        } else if (engine == GbaseDbaEngine::GBase8s) {
            info.schema = firstNonEmpty(row, result, QStringList{QStringLiteral("dbsname")});
            info.tableName = firstNonEmpty(row, result, QStringList{QStringLiteral("tabname")});
            info.nodeName = QStringLiteral("-");
            info.rowCount = firstInt(row, result, QStringList{QStringLiteral("nrows")});
            info.sizeBytes = firstInt(row, result, QStringList{QStringLiteral("size_bytes")});
            const qint64 extents = firstInt(row, result, QStringList{QStringLiteral("extents")});
            info.skewRatio = QStringLiteral("extents=%1").arg(extents);
            info.distributionKey = QStringLiteral("-");
            info.status = (extents > 50) ? QStringLiteral("WARNING") : QStringLiteral("OK");
        } else {
            info.schema = firstNonEmpty(row, result, QStringList{QStringLiteral("schemaname")});
            info.tableName = firstNonEmpty(row, result, QStringList{QStringLiteral("tablename")});
            info.nodeName = firstNonEmpty(row, result, QStringList{QStringLiteral("dnname")});
            info.rowCount = firstInt(row, result, QStringList{QStringLiteral("num"), QStringLiteral("row_count")});
            info.sizeBytes = firstInt(row, result, QStringList{QStringLiteral("size_bytes")});
            info.skewRatio = firstNonEmpty(row, result, QStringList{QStringLiteral("ratio"), QStringLiteral("dist_type")});
            info.distributionKey = firstNonEmpty(row, result, QStringList{QStringLiteral("dist_key")});
            info.status = info.skewRatio.isEmpty() ? QStringLiteral("OK") : QStringLiteral("INFO");
        }
        out.append(info);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Page 2: Sessions, Lock Waits, Slow SQL & Termination
// ---------------------------------------------------------------------------

QString GbaseDbaBuildSessionsSql(DatabaseKind kind, int limit) {
    const int n = clampLimit(limit);
    switch (GbaseDbaEngineForKind(kind)) {
    case GbaseDbaEngine::GBase8a:
        return QStringLiteral("SHOW FULL PROCESSLIST;");
    case GbaseDbaEngine::GBase8s:
        return QStringLiteral(
                   "SELECT FIRST %1 sid, username, hostname, tty, pid, "
                   "connected, is_wlatch, is_wlock, is_wbuff, is_wckpt "
                   "FROM sysmaster:syssessions ORDER BY sid;")
            .arg(n);
    case GbaseDbaEngine::GBase8c:
        return QStringLiteral(
                   "SELECT pid, usename, datname, client_addr, state, "
                   "CASE WHEN waiting THEN 'Lock' ELSE '' END AS wait_event_type, "
                   "CASE WHEN waiting THEN 'waiting' ELSE '' END AS wait_event, "
                   "query_start, query "
                   "FROM pg_stat_activity "
                   "WHERE state <> 'idle' "
                   "ORDER BY query_start ASC LIMIT %1;")
            .arg(n);
    case GbaseDbaEngine::Unknown:
        break;
    }
    return {};
}

QString GbaseDbaBuildLockWaitsSql(DatabaseKind kind, int limit) {
    const int n = clampLimit(limit);
    switch (GbaseDbaEngineForKind(kind)) {
    case GbaseDbaEngine::GBase8a:
        return QStringLiteral(
                   "SELECT id, user, host, db, command, time, state, info "
                   "FROM information_schema.PROCESSLIST "
                   "WHERE LOWER(state) LIKE '%lock%' OR LOWER(state) LIKE '%wait%' "
                   "ORDER BY time DESC LIMIT %1;")
            .arg(n);
    case GbaseDbaEngine::GBase8s:
        return QStringLiteral(
                   "SELECT FIRST %1 l.dbsname, l.tabname, l.type AS lock_mode, "
                   "l.owner AS blocking_sid, s_blk.username AS blocking_user, "
                   "l.waiter AS blocked_sid, s_wait.username AS blocked_user "
                   "FROM sysmaster:syslocks l "
                   "LEFT JOIN sysmaster:syssessions s_blk ON s_blk.sid = l.owner "
                   "LEFT JOIN sysmaster:syssessions s_wait ON s_wait.sid = l.waiter "
                   "WHERE l.waiter IS NOT NULL AND l.waiter > 0 "
                   "ORDER BY l.dbsname, l.tabname;")
            .arg(n);
    case GbaseDbaEngine::GBase8c:
        return QStringLiteral(
                   "SELECT bl.pid AS blocked_pid, ba.usename AS blocked_user, ba.query AS blocked_query, "
                   "kl.pid AS blocking_pid, ka.usename AS blocking_user, ka.query AS blocking_query, "
                   "bl.locktype AS lock_object, bl.mode AS lock_mode, "
                   "CASE WHEN ba.waiting THEN 'Lock' ELSE COALESCE(ba.state, '') END AS wait_event "
                   "FROM pg_locks bl "
                   "JOIN pg_stat_activity ba ON ba.pid = bl.pid "
                   "JOIN pg_locks kl ON kl.locktype = bl.locktype "
                   "AND kl.database IS NOT DISTINCT FROM bl.database "
                   "AND kl.relation IS NOT DISTINCT FROM bl.relation "
                   "AND kl.page IS NOT DISTINCT FROM bl.page "
                   "AND kl.tuple IS NOT DISTINCT FROM bl.tuple "
                   "AND kl.virtualxid IS NOT DISTINCT FROM bl.virtualxid "
                   "AND kl.transactionid IS NOT DISTINCT FROM bl.transactionid "
                   "AND kl.classid IS NOT DISTINCT FROM bl.classid "
                   "AND kl.objid IS NOT DISTINCT FROM bl.objid "
                   "AND kl.objsubid IS NOT DISTINCT FROM bl.objsubid "
                   "AND kl.pid <> bl.pid "
                   "JOIN pg_stat_activity ka ON ka.pid = kl.pid "
                   "WHERE NOT bl.granted LIMIT %1;")
            .arg(n);
    case GbaseDbaEngine::Unknown:
        break;
    }
    return {};
}

QString GbaseDbaBuildSlowSql(DatabaseKind kind, int limit, int minSeconds) {
    const int n = clampLimit(limit);
    const int secs = std::max(0, std::min(minSeconds, 86400));
    switch (GbaseDbaEngineForKind(kind)) {
    case GbaseDbaEngine::GBase8a:
        return QStringLiteral(
                   "SELECT id, user, db, time, state, info "
                   "FROM information_schema.PROCESSLIST "
                   "WHERE command <> 'Sleep' AND time >= %1 "
                   "ORDER BY time DESC LIMIT %2;")
            .arg(secs)
            .arg(n);
    case GbaseDbaEngine::GBase8s:
        return QStringLiteral(
                   "SELECT FIRST %1 sql_id, sql_uid, sql_database, sql_executions, "
                   "sql_totaltime, sql_avgtime, sql_numrows, sql_statement "
                   "FROM sysmaster:syssqltrace "
                   "WHERE sql_totaltime >= %2 "
                   "ORDER BY sql_totaltime DESC;")
            .arg(n)
            .arg(secs);
    case GbaseDbaEngine::GBase8c:
        return QStringLiteral(
                   "SELECT pid AS query_id, usename, datname, 1 AS calls, "
                   "EXTRACT(EPOCH FROM (now() - query_start)) * 1000 AS total_time_ms, "
                   "EXTRACT(EPOCH FROM (now() - query_start)) * 1000 AS avg_time_ms, "
                   "0 AS rows, query "
                   "FROM pg_stat_activity "
                   "WHERE state <> 'idle' "
                   "AND EXTRACT(EPOCH FROM (now() - query_start)) >= %1 "
                   "ORDER BY total_time_ms DESC LIMIT %2;")
            .arg(secs)
            .arg(n);
    case GbaseDbaEngine::Unknown:
        break;
    }
    return {};
}

QString GbaseDbaBuildTerminateSessionSql(DatabaseKind kind,
                                         const QString &sessionId,
                                         bool cancelOnly) {
    const QString sid = GbaseDbaValidateSessionId(sessionId);
    switch (GbaseDbaEngineForKind(kind)) {
    case GbaseDbaEngine::GBase8a:
        return cancelOnly
                   ? QStringLiteral("KILL QUERY %1;").arg(sid)
                   : QStringLiteral("KILL %1;").arg(sid);
    case GbaseDbaEngine::GBase8s:
        return trText(QStringLiteral("-- 等价 CLI: onmode -z %1\n")).arg(sid) +
               QStringLiteral("EXECUTE FUNCTION sysadmin:task('onmode', 'z', '%1');").arg(sid);
    case GbaseDbaEngine::GBase8c:
        return cancelOnly
                   ? QStringLiteral("SELECT pg_cancel_backend(%1);").arg(sid)
                   : QStringLiteral("SELECT pg_terminate_backend(%1);").arg(sid);
    case GbaseDbaEngine::Unknown:
        break;
    }
    return {};
}

QVector<GbaseDbaSessionInfo> GbaseDbaParseSessions(DatabaseKind kind,
                                                   const QueryResult &result) {
    QVector<GbaseDbaSessionInfo> out;
    out.reserve(int(result.rows.size()));
    const GbaseDbaEngine engine = GbaseDbaEngineForKind(kind);
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        GbaseDbaSessionInfo info;
        if (engine == GbaseDbaEngine::GBase8a) {
            info.sessionId = firstNonEmpty(row, result, QStringList{QStringLiteral("Id")});
            info.user = firstNonEmpty(row, result, QStringList{QStringLiteral("User")});
            info.database = firstNonEmpty(row, result, QStringList{QStringLiteral("db")});
            info.clientAddr = firstNonEmpty(row, result, QStringList{QStringLiteral("Host")});
            info.state = firstNonEmpty(row, result, QStringList{QStringLiteral("Command")});
            info.waitEvent = firstNonEmpty(row, result, QStringList{QStringLiteral("State")});
            const QString secs = firstNonEmpty(row, result, QStringList{QStringLiteral("Time")});
            info.elapsed = secs.isEmpty() ? QStringLiteral("-") : (secs + QStringLiteral(" s"));
            info.sqlText = firstNonEmpty(row, result, QStringList{QStringLiteral("Info")});
        } else if (engine == GbaseDbaEngine::GBase8s) {
            info.sessionId = firstNonEmpty(row, result, QStringList{QStringLiteral("sid")});
            info.user = firstNonEmpty(row, result, QStringList{QStringLiteral("username")});
            info.database = firstNonEmpty(row, result, QStringList{QStringLiteral("tty")});
            info.clientAddr = firstNonEmpty(row, result, QStringList{QStringLiteral("hostname")});
            const qint64 wlock = firstInt(row, result, QStringList{QStringLiteral("is_wlock")});
            const qint64 wlatch = firstInt(row, result, QStringList{QStringLiteral("is_wlatch")});
            const qint64 wbuff = firstInt(row, result, QStringList{QStringLiteral("is_wbuff")});
            info.state = (wlock || wlatch || wbuff) ? QStringLiteral("WAITING") : QStringLiteral("ACTIVE");
            QStringList waits;
            if (wlock) waits.append(QStringLiteral("LOCK"));
            if (wlatch) waits.append(QStringLiteral("LATCH"));
            if (wbuff) waits.append(QStringLiteral("BUFFER"));
            info.waitEvent = waits.isEmpty() ? QStringLiteral("-") : waits.join(QLatin1Char(','));
            info.elapsed = firstNonEmpty(row, result, QStringList{QStringLiteral("connected")});
            info.sqlText = QStringLiteral("pid=%1").arg(firstNonEmpty(row, result, QStringList{QStringLiteral("pid")}));
        } else {
            info.sessionId = firstNonEmpty(row, result, QStringList{QStringLiteral("pid")});
            info.user = firstNonEmpty(row, result, QStringList{QStringLiteral("usename")});
            info.database = firstNonEmpty(row, result, QStringList{QStringLiteral("datname")});
            info.clientAddr = firstNonEmpty(row, result, QStringList{QStringLiteral("client_addr")});
            info.state = firstNonEmpty(row, result, QStringList{QStringLiteral("state")});
            const QString wet = firstNonEmpty(row, result, QStringList{QStringLiteral("wait_event_type")});
            const QString we = firstNonEmpty(row, result, QStringList{QStringLiteral("wait_event")});
            info.waitEvent = wet.isEmpty() ? we : (wet + QLatin1Char(':') + we);
            info.elapsed = firstNonEmpty(row, result, QStringList{QStringLiteral("query_start")});
            info.sqlText = firstNonEmpty(row, result, QStringList{QStringLiteral("query")});
        }
        out.append(info);
    }
    return out;
}

QVector<GbaseDbaLockWaitInfo> GbaseDbaParseLockWaits(DatabaseKind kind,
                                                     const QueryResult &result) {
    QVector<GbaseDbaLockWaitInfo> out;
    out.reserve(int(result.rows.size()));
    const GbaseDbaEngine engine = GbaseDbaEngineForKind(kind);
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        GbaseDbaLockWaitInfo info;
        if (engine == GbaseDbaEngine::GBase8a) {
            info.blockedId = firstNonEmpty(row, result, QStringList{QStringLiteral("id")});
            info.blockedUser = firstNonEmpty(row, result, QStringList{QStringLiteral("user")});
            info.blockedSql = firstNonEmpty(row, result, QStringList{QStringLiteral("info")});
            info.blockingId = QStringLiteral("-");
            info.blockingUser = QStringLiteral("-");
            info.blockingSql = QStringLiteral("-");
            info.lockObject = firstNonEmpty(row, result, QStringList{QStringLiteral("db")});
            info.lockMode = firstNonEmpty(row, result, QStringList{QStringLiteral("state")});
            info.waitInfo = firstNonEmpty(row, result, QStringList{QStringLiteral("time")});
        } else if (engine == GbaseDbaEngine::GBase8s) {
            info.blockedId = firstNonEmpty(row, result, QStringList{QStringLiteral("blocked_sid"), QStringLiteral("waiter")});
            info.blockedUser = firstNonEmpty(row, result, QStringList{QStringLiteral("blocked_user")});
            info.blockingId = firstNonEmpty(row, result, QStringList{QStringLiteral("blocking_sid"), QStringLiteral("owner")});
            info.blockingUser = firstNonEmpty(row, result, QStringList{QStringLiteral("blocking_user")});
            const QString dbs = firstNonEmpty(row, result, QStringList{QStringLiteral("dbsname")});
            const QString tab = firstNonEmpty(row, result, QStringList{QStringLiteral("tabname")});
            info.lockObject = dbs.isEmpty() ? tab : (dbs + QLatin1Char('.') + tab);
            info.lockMode = firstNonEmpty(row, result, QStringList{QStringLiteral("lock_mode"), QStringLiteral("type")});
            info.waitInfo = QStringLiteral("LOCK_WAIT");
        } else {
            info.blockedId = firstNonEmpty(row, result, QStringList{QStringLiteral("blocked_pid")});
            info.blockedUser = firstNonEmpty(row, result, QStringList{QStringLiteral("blocked_user")});
            info.blockedSql = firstNonEmpty(row, result, QStringList{QStringLiteral("blocked_query")});
            info.blockingId = firstNonEmpty(row, result, QStringList{QStringLiteral("blocking_pid")});
            info.blockingUser = firstNonEmpty(row, result, QStringList{QStringLiteral("blocking_user")});
            info.blockingSql = firstNonEmpty(row, result, QStringList{QStringLiteral("blocking_query")});
            info.lockObject = firstNonEmpty(row, result, QStringList{QStringLiteral("lock_object"), QStringLiteral("locktype")});
            info.lockMode = firstNonEmpty(row, result, QStringList{QStringLiteral("lock_mode"), QStringLiteral("mode")});
            info.waitInfo = firstNonEmpty(row, result, QStringList{QStringLiteral("wait_event")});
        }
        out.append(info);
    }
    return out;
}

QVector<GbaseDbaSlowSqlInfo> GbaseDbaParseSlowSql(DatabaseKind kind,
                                                  const QueryResult &result) {
    QVector<GbaseDbaSlowSqlInfo> out;
    out.reserve(int(result.rows.size()));
    const GbaseDbaEngine engine = GbaseDbaEngineForKind(kind);
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        GbaseDbaSlowSqlInfo info;
        if (engine == GbaseDbaEngine::GBase8a) {
            info.queryId = firstNonEmpty(row, result, QStringList{QStringLiteral("id")});
            info.user = firstNonEmpty(row, result, QStringList{QStringLiteral("user")});
            info.database = firstNonEmpty(row, result, QStringList{QStringLiteral("db")});
            info.calls = 1;
            const double sec = firstDouble(row, result, QStringList{QStringLiteral("time")});
            info.totalTimeMs = sec * 1000.0;
            info.avgTimeMs = info.totalTimeMs;
            info.sqlText = firstNonEmpty(row, result, QStringList{QStringLiteral("info")});
        } else if (engine == GbaseDbaEngine::GBase8s) {
            info.queryId = firstNonEmpty(row, result, QStringList{QStringLiteral("sql_id")});
            info.user = firstNonEmpty(row, result, QStringList{QStringLiteral("sql_uid")});
            info.database = firstNonEmpty(row, result, QStringList{QStringLiteral("sql_database")});
            info.calls = firstInt(row, result, QStringList{QStringLiteral("sql_executions")});
            info.totalTimeMs = firstDouble(row, result, QStringList{QStringLiteral("sql_totaltime")}) * 1000.0;
            info.avgTimeMs = firstDouble(row, result, QStringList{QStringLiteral("sql_avgtime")}) * 1000.0;
            info.rows = firstInt(row, result, QStringList{QStringLiteral("sql_numrows")});
            info.sqlText = firstNonEmpty(row, result, QStringList{QStringLiteral("sql_statement")});
        } else {
            info.queryId = firstNonEmpty(row, result, QStringList{QStringLiteral("query_id"), QStringLiteral("pid")});
            info.user = firstNonEmpty(row, result, QStringList{QStringLiteral("usename")});
            info.database = firstNonEmpty(row, result, QStringList{QStringLiteral("datname")});
            info.calls = firstInt(row, result, QStringList{QStringLiteral("calls")});
            info.totalTimeMs = firstDouble(row, result, QStringList{QStringLiteral("total_time_ms")});
            info.avgTimeMs = firstDouble(row, result, QStringList{QStringLiteral("avg_time_ms")});
            info.rows = firstInt(row, result, QStringList{QStringLiteral("rows")});
            info.sqlText = firstNonEmpty(row, result, QStringList{QStringLiteral("query")});
        }
        out.append(info);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Page 3: Maintenance & Redacted Backup Wizard
// ---------------------------------------------------------------------------

QString GbaseDbaBuildMaintenanceSql(DatabaseKind kind,
                                    const QString &schema,
                                    const QString &table,
                                    const QString &action) {
    const QString act = action.trimmed().toLower();
    const GbaseDbaEngine engine = GbaseDbaEngineForKind(kind);

    if (act == QLatin1String("checkpoint")) {
        if (engine == GbaseDbaEngine::GBase8s) {
            return trText(QStringLiteral("-- 等价 CLI: onmode -c\n")) +
                   QStringLiteral("EXECUTE FUNCTION sysadmin:task('onmode', 'c');");
        }
        if (engine == GbaseDbaEngine::GBase8c)
            return QStringLiteral("CHECKPOINT;");
        return QStringLiteral("FLUSH TABLES;");
    }

    const QString tbl = GbaseDbaQuoteQualifiedTable(schema, table, kind);
    if (engine == GbaseDbaEngine::GBase8a) {
        if (act == QLatin1String("analyze") || act == QLatin1String("update_stats"))
            return QStringLiteral("ANALYZE TABLE %1;").arg(tbl);
        return QStringLiteral("OPTIMIZE TABLE %1;").arg(tbl);
    }
    if (engine == GbaseDbaEngine::GBase8s) {
        if (act == QLatin1String("analyze") || act == QLatin1String("update_stats"))
            return QStringLiteral("UPDATE STATISTICS HIGH FOR TABLE %1;").arg(tbl);
        return QStringLiteral("UPDATE STATISTICS MEDIUM FOR TABLE %1;").arg(tbl);
    }
    if (act == QLatin1String("vacuum"))
        return QStringLiteral("VACUUM %1;").arg(tbl);
    if (act == QLatin1String("analyze") || act == QLatin1String("update_stats"))
        return QStringLiteral("ANALYZE %1;").arg(tbl);
    return QStringLiteral("VACUUM ANALYZE %1;").arg(tbl);
}

QString GbaseDbaBuildMaintenanceCliPreview(DatabaseKind kind,
                                           const ConnectionProfile &profile,
                                           const QString &action) {
    const QString act = action.trimmed().toLower();
    const QString host = shellQuote(safeHost(profile));
    const int port = safePort(profile);
    const QString user = shellQuote(safeUser(profile));
    switch (GbaseDbaEngineForKind(kind)) {
    case GbaseDbaEngine::GBase8a:
        return trText(QStringLiteral("# GBase 8a 维护命令预览（密码已脱敏）\n")) +
               QStringLiteral("gccli -h %1 -P %2 -u %3 -p <PASSWORD> -e \"SHOW PROCESSLIST;\"")
                   .arg(host)
                   .arg(port)
                   .arg(user);
    case GbaseDbaEngine::GBase8s:
        if (act == QLatin1String("checkpoint")) {
            return trText(QStringLiteral("# GBase 8s 强制触发检查点\n")) +
                   QStringLiteral("onmode -c");
        }
        return trText(QStringLiteral("# GBase 8s 实例运维命令\n")) +
               QStringLiteral("onstat -\nonmode -c");
    case GbaseDbaEngine::GBase8c:
        return trText(QStringLiteral("# GBase 8c 集群状态与维护命令\n")) +
               QStringLiteral("gs_om -t status --detail\n") +
               QStringLiteral("gsql -h %1 -p %2 -U %3 -W -d %4 -c \"VACUUM ANALYZE;\"")
                   .arg(host)
                   .arg(port)
                   .arg(user, shellQuote(safeDb(profile, QStringLiteral("postgres"))));
    case GbaseDbaEngine::Unknown:
        break;
    }
    return {};
}

QString GbaseDbaBuildBackupCommand(const GbaseDbaBackupOptions &options) {
    const GbaseDbaEngine engine = GbaseDbaEngineForKind(options.kind);
    const QString host = options.host.trimmed().isEmpty()
                             ? QStringLiteral("127.0.0.1")
                             : GbaseDbaValidateSingleLine(options.host, trText(QStringLiteral("主机")));
    const int port = (options.port > 0)
                         ? GbaseDbaValidatePort(options.port)
                         : GbaseDbaDefaultPort(options.kind);
    const QString user = options.user.trimmed().isEmpty()
                             ? GbaseDbaDefaultUser(options.kind)
                             : GbaseDbaValidateSingleLine(options.user, trText(QStringLiteral("用户")));
    const QString db = options.database.trimmed().isEmpty()
                           ? QStringLiteral("test")
                           : GbaseDbaValidateSingleLine(options.database, trText(QStringLiteral("数据库")));
    const QString outPath = options.outputPath.trimmed().isEmpty()
                                ? QStringLiteral("/backup/gbase_backup")
                                : GbaseDbaValidateSingleLine(options.outputPath, trText(QStringLiteral("输出路径")));
    const int level = (options.level == 1) ? 1 : 0;
    const int jobs = std::max(1, std::min(options.parallel, 32));
    const QString tool = options.tool.trimmed().toLower();

    if (engine == GbaseDbaEngine::GBase8a) {
        if (tool == QLatin1String("gccli")) {
            QStringList args;
            args.append(QStringLiteral("gccli"));
            args.append(QStringLiteral("-h"));
            args.append(shellQuote(host));
            args.append(QStringLiteral("-P"));
            args.append(QString::number(port));
            args.append(QStringLiteral("-u"));
            args.append(shellQuote(user));
            args.append(QStringLiteral("-p"));
            args.append(QStringLiteral("<PASSWORD>"));
            args.append(QStringLiteral("-D"));
            args.append(shellQuote(db));
            if (!options.table.trimmed().isEmpty()) {
                const QString tbl = GbaseDbaValidateSingleLine(
                    options.table, trText(QStringLiteral("表名")));
                args.append(QStringLiteral("-e"));
                args.append(shellQuote(QStringLiteral("SELECT * FROM %1 INTO OUTFILE '%2';")
                                           .arg(tbl, outPath)));
            }
            return trText(QStringLiteral("# 提示：请勿在命令行明文传入密码，可交互输入或设置环境变量\n")) +
                   GbaseDbaRedactSecrets(args.join(QLatin1Char(' ')));
        }
        const QString bset = options.backupSet.trimmed().isEmpty()
                                 ? QStringLiteral("daily_bak")
                                 : GbaseDbaValidateSingleLine(
                                       options.backupSet, trText(QStringLiteral("备份集名称")));
        QString cmd = QStringLiteral("gcrcman -h %1 -u %2 -p <PASSWORD>\n").arg(shellQuote(host), shellQuote(user));
        cmd += QStringLiteral("BACKUP DATABASE %1 TO %2").arg(db, shellQuote(outPath));
        if (!bset.isEmpty())
            cmd += QStringLiteral(" COMMENT '%1'").arg(bset);
        cmd += QLatin1Char(';');
        return trText(QStringLiteral("# GBase 8a gcrcman 物理备份命令（密码已脱敏）\n")) +
               GbaseDbaRedactSecrets(cmd);
    }

    if (engine == GbaseDbaEngine::GBase8s) {
        if (tool == QLatin1String("onbar")) {
            return trText(QStringLiteral("# GBase 8s onbar %1 级备份预览（请先确认存储管理器已配置）\n")).arg(level) +
                   QStringLiteral("onbar -b -L %1").arg(level);
        }
        const QString suffix = options.compress ? QStringLiteral(" | gzip > %1.gz").arg(shellQuote(outPath))
                                                : QStringLiteral(" > %1").arg(shellQuote(outPath));
        return trText(QStringLiteral("# GBase 8s ontape %1 级备份预览\n")).arg(level) +
               QStringLiteral("ontape -s -L %1 -t STDIO%2").arg(level).arg(suffix);
    }

    if (tool == QLatin1String("gs_basebackup")) {
        QStringList args;
        args.append(QStringLiteral("gs_basebackup"));
        args.append(QStringLiteral("-D"));
        args.append(shellQuote(outPath));
        args.append(QStringLiteral("-h"));
        args.append(shellQuote(host));
        args.append(QStringLiteral("-p"));
        args.append(QString::number(port));
        args.append(QStringLiteral("-U"));
        args.append(shellQuote(user));
        args.append(QStringLiteral("-W"));
        args.append(QStringLiteral("-Ft"));
        if (options.compress)
            args.append(QStringLiteral("-z"));
        args.append(QStringLiteral("-P"));
        return trText(QStringLiteral("# 提示：请通过 -W 交互输入密码，或提前设置 PGPASSWORD=<PASSWORD>\n")) +
               args.join(QLatin1Char(' '));
    }

    QStringList args;
    args.append(QStringLiteral("gs_dump"));
    args.append(QStringLiteral("-h"));
    args.append(shellQuote(host));
    args.append(QStringLiteral("-p"));
    args.append(QString::number(port));
    args.append(QStringLiteral("-U"));
    args.append(shellQuote(user));
    args.append(QStringLiteral("-W"));
    args.append(QStringLiteral("-F"));
    args.append(QStringLiteral("c"));
    if (!options.schema.trimmed().isEmpty()) {
        args.append(QStringLiteral("-n"));
        args.append(shellQuote(GbaseDbaValidateSingleLine(
            options.schema, trText(QStringLiteral("Schema")))));
    }
    if (!options.table.trimmed().isEmpty()) {
        args.append(QStringLiteral("-t"));
        args.append(shellQuote(GbaseDbaValidateSingleLine(
            options.table, trText(QStringLiteral("表名")))));
    }
    if (options.schemaOnly)
        args.append(QStringLiteral("-s"));
    else if (options.dataOnly)
        args.append(QStringLiteral("-a"));
    if (jobs > 1) {
        args.append(QStringLiteral("-j"));
        args.append(QString::number(jobs));
    }
    args.append(QStringLiteral("-f"));
    args.append(shellQuote(outPath));
    args.append(shellQuote(db));
    return trText(QStringLiteral("# 提示：请通过 -W 交互输入密码，或提前设置 PGPASSWORD=<PASSWORD>\n")) +
           args.join(QLatin1Char(' '));
}

// ---------------------------------------------------------------------------
// Bounded Live Query Execution
// ---------------------------------------------------------------------------

QueryResult GbaseDbaExecuteSql(const ConnectionProfile &profile,
                               const QString &sql,
                               const Cancellation &cancel,
                               QueryLimits limits) {
    QueryResult res;
    if (cancel && cancel->load()) {
        res.cancelled = true;
        return res;
    }
    if (!GbaseDbaIsSupportedKind(profile.driver)) {
        res.error = trText(QStringLiteral("当前连接类型不属于 GBase 家族"));
        return res;
    }
    if (limits.maxRows <= 0 || limits.maxRows > kMaxSqlLimit)
        limits.maxRows = kDefaultDbaMaxRows;
    if (limits.maxBytes <= 0 || limits.maxBytes > kDefaultDbaMaxBytes)
        limits.maxBytes = kDefaultDbaMaxBytes;
    if (limits.maxCellBytes <= 0 || limits.maxCellBytes > kDefaultDbaMaxCellBytes)
        limits.maxCellBytes = kDefaultDbaMaxCellBytes;

    try {
        auto db = connectDatabase(profile);
        if (!db) {
            res.error = trText(QStringLiteral("无法创建 %1 数据库连接"))
                            .arg(GbaseDbaEngineDisplayName(profile.driver));
            return res;
        }
        return db->execute(sql, limits, cancel);
    } catch (const std::exception &e) {
        res.error = GbaseDbaRedactSecrets(QString::fromUtf8(e.what()));
    } catch (...) {
        res.error = trText(QStringLiteral("执行 GBase 查询时发生未知异常"));
    }
    return res;
}

} // namespace quesail
