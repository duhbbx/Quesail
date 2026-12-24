// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/timeseries_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QUrl>
#include <QVariant>

#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMaxIdentifierLen = 128;
constexpr int kMaxPathLen = 256;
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

bool boolCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return false;
    const QString s = v.toString().trimmed().toLower();
    if (s == QLatin1String("true") || s == QLatin1String("1") || s == QLatin1String("yes"))
        return true;
    if (s == QLatin1String("false") || s == QLatin1String("0") || s == QLatin1String("no"))
        return false;
    return v.toBool();
}

QString safeHost(const ConnectionProfile &profile) {
    const QString h = profile.host.trimmed();
    return h.isEmpty() ? QStringLiteral("127.0.0.1") : h;
}

int safePort(const ConnectionProfile &profile) {
    if (profile.port > 0 && profile.port <= 65535)
        return profile.port;
    return TimeSeriesDbaDefaultPort(profile.driver);
}

QString safeUser(const ConnectionProfile &profile, const QString &fallback) {
    const QString u = profile.user.trimmed();
    return u.isEmpty() ? fallback : u;
}

QString safeDb(const ConnectionProfile &profile, const QString &fallback) {
    const QString d = profile.database.trimmed();
    return d.isEmpty() ? fallback : d;
}

QString escapeShellDoubleQuoted(const QString &value) {
    QString out = value;
    out.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    out.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    out.replace(QLatin1Char('$'), QStringLiteral("\\$"));
    out.replace(QLatin1Char('`'), QStringLiteral("\\`"));
    return out;
}

QString escapeShellSingleQuoted(const QString &value) {
    QString out = value;
    out.replace(QLatin1Char('\''), QStringLiteral("'\"'\"'"));
    return out;
}

qint64 durationToMilliseconds(const QString &expr) {
    const QString trimmed = expr.trimmed();
    if (trimmed.compare(QLatin1String("INF"), Qt::CaseInsensitive) == 0)
        return -1;
    static const QRegularExpression re(QStringLiteral(R"re(^([0-9]+)\s*(ms|s|m|h|d)?$)re"),
                                       QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = re.match(trimmed);
    if (!m.hasMatch())
        return 0;
    bool ok = false;
    const qint64 num = m.captured(1).toLongLong(&ok);
    if (!ok || num <= 0)
        return 0;
    const QString unit = m.captured(2).toLower();
    if (unit.isEmpty() || unit == QLatin1String("ms"))
        return num;
    if (unit == QLatin1String("s"))
        return num * 1000LL;
    if (unit == QLatin1String("m"))
        return num * 60LL * 1000LL;
    if (unit == QLatin1String("h"))
        return num * 3600LL * 1000LL;
    if (unit == QLatin1String("d"))
        return num * 86400LL * 1000LL;
    return 0;
}

QString sanitizeQuerySnippet(const QString &query) {
    const QString s = query.trimmed();
    if (s.isEmpty())
        return {};
    if (hasControlChars(s, true)) {
        throw std::runtime_error(
            trText(QStringLiteral("查询语句包含非法控制字符")).toStdString());
    }
    return TimeSeriesDbaRedactSecrets(s.simplified());
}

} // namespace

TimeSeriesDbaEngine TimeSeriesDbaEngineForKind(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::IoTDb: return TimeSeriesDbaEngine::IoTDb;
    case DatabaseKind::InfluxDb: return TimeSeriesDbaEngine::InfluxDb;
    case DatabaseKind::InfluxDb3: return TimeSeriesDbaEngine::InfluxDb3;
    case DatabaseKind::QuestDb: return TimeSeriesDbaEngine::QuestDb;
    case DatabaseKind::CnosDb: return TimeSeriesDbaEngine::CnosDb;
    case DatabaseKind::VictoriaMetrics: return TimeSeriesDbaEngine::VictoriaMetrics;
    default: return TimeSeriesDbaEngine::Unknown;
    }
}

bool TimeSeriesDbaIsSupportedKind(DatabaseKind kind) {
    return TimeSeriesDbaEngineForKind(kind) != TimeSeriesDbaEngine::Unknown;
}

bool TimeSeriesDbaSupportsLiveSql(DatabaseKind kind) {
    switch (TimeSeriesDbaEngineForKind(kind)) {
    case TimeSeriesDbaEngine::IoTDb:
    case TimeSeriesDbaEngine::QuestDb:
    case TimeSeriesDbaEngine::CnosDb:
    case TimeSeriesDbaEngine::InfluxDb3:
        return true;
    case TimeSeriesDbaEngine::InfluxDb:
    case TimeSeriesDbaEngine::VictoriaMetrics:
    case TimeSeriesDbaEngine::Unknown:
        return false;
    }
    return false;
}

QString TimeSeriesDbaEngineDisplayName(DatabaseKind kind) {
    switch (TimeSeriesDbaEngineForKind(kind)) {
    case TimeSeriesDbaEngine::IoTDb: return QStringLiteral("Apache IoTDB");
    case TimeSeriesDbaEngine::InfluxDb: return QStringLiteral("InfluxDB 2.x");
    case TimeSeriesDbaEngine::InfluxDb3: return QStringLiteral("InfluxDB 3.x");
    case TimeSeriesDbaEngine::QuestDb: return QStringLiteral("QuestDB");
    case TimeSeriesDbaEngine::CnosDb: return QStringLiteral("CnosDB");
    case TimeSeriesDbaEngine::VictoriaMetrics: return QStringLiteral("VictoriaMetrics");
    case TimeSeriesDbaEngine::Unknown: break;
    }
    return QStringLiteral("TimeSeries");
}

int TimeSeriesDbaDefaultPort(DatabaseKind kind) {
    switch (TimeSeriesDbaEngineForKind(kind)) {
    case TimeSeriesDbaEngine::IoTDb: return 6667;
    case TimeSeriesDbaEngine::InfluxDb: return 8086;
    case TimeSeriesDbaEngine::InfluxDb3: return 8181;
    case TimeSeriesDbaEngine::QuestDb: return 8812;
    case TimeSeriesDbaEngine::CnosDb: return 8902;
    case TimeSeriesDbaEngine::VictoriaMetrics: return 8428;
    case TimeSeriesDbaEngine::Unknown: break;
    }
    return 8086;
}

QString TimeSeriesDbaDefaultHttpScheme(const ConnectionProfile &profile) {
    return profile.tls ? QStringLiteral("https") : QStringLiteral("http");
}

QString TimeSeriesDbaBaseUrl(const ConnectionProfile &profile) {
    const QString scheme = TimeSeriesDbaDefaultHttpScheme(profile);
    const QString host = safeHost(profile);
    const int port = (profile.driver == DatabaseKind::QuestDb && profile.port == 8812)
                         ? 9000
                         : safePort(profile);
    if (host.contains(QLatin1Char(':')) && !host.startsWith(QLatin1Char('[')))
        return QStringLiteral("%1://[%2]:%3").arg(scheme, host).arg(port);
    return QStringLiteral("%1://%2:%3").arg(scheme, host).arg(port);
}

QString TimeSeriesDbaValidateSingleLine(const QString &value,
                                        const QString &label,
                                        bool required) {
    const QString name = label.isEmpty() ? trText(QStringLiteral("参数")) : label;
    const QString trimmed = value.trimmed();
    if (required && trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(name).toStdString());
    }
    if (hasControlChars(trimmed, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(name).toStdString());
    }
    return trimmed;
}

QString TimeSeriesDbaQuoteSqlIdentifier(const QString &identifier,
                                        DatabaseKind kind,
                                        const QString &label) {
    const QString name = label.isEmpty() ? trText(QStringLiteral("标识符")) : label;
    const QString trimmed = TimeSeriesDbaValidateSingleLine(identifier, name, true);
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
    if (kind == DatabaseKind::IoTDb) {
        QString escaped = trimmed;
        escaped.replace(QLatin1Char('`'), QStringLiteral("``"));
        return QLatin1Char('`') + escaped + QLatin1Char('`');
    }
    QString escaped = trimmed;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString TimeSeriesDbaQuoteIotdbPath(const QString &path, const QString &label) {
    const QString name = label.isEmpty() ? trText(QStringLiteral("IoTDB 路径")) : label;
    const QString trimmed = TimeSeriesDbaValidateSingleLine(path, name, true);
    if (int(trimmed.size()) > kMaxPathLen) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度不能超过 %2 个字符"))
                .arg(name)
                .arg(kMaxPathLen)
                .toStdString());
    }
    static const QRegularExpression re(
        QStringLiteral(R"re(^root(?:\.(?:\*|\*\*|[A-Za-z0-9_`-]+))+$)re"));
    if (!re.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1必须是以 root. 开头的合法路径")).arg(name).toStdString());
    }
    return trimmed;
}

QString TimeSeriesDbaQuoteSqlLiteral(const QString &value, const QString &label) {
    const QString name = label.isEmpty() ? trText(QStringLiteral("字符串参数")) : label;
    if (hasControlChars(value, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(name).toStdString());
    }
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString TimeSeriesDbaValidateDurationExpr(const QString &duration, const QString &label) {
    const QString name = label.isEmpty() ? trText(QStringLiteral("保留策略时长")) : label;
    const QString trimmed = TimeSeriesDbaValidateSingleLine(duration, name, true);
    if (trimmed.compare(QLatin1String("INF"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("INF");
    static const QRegularExpression re(
        QStringLiteral(R"re(^[0-9]+\s*(?:ms|s|m|h|d|w|mo|y|DAYS?|HOURS?|MONTHS?|YEARS?|MINUTES?|SECONDS?)?$)re"),
        QRegularExpression::CaseInsensitiveOption);
    if (!re.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1格式无效（示例：7d、24h、86400000、7 DAYS 或 INF）"))
                .arg(name)
                .toStdString());
    }
    return trimmed;
}

QString TimeSeriesDbaValidatePartitionList(const QString &partitionList) {
    const QString label = trText(QStringLiteral("分区列表"));
    const QString trimmed = TimeSeriesDbaValidateSingleLine(partitionList, label, true);
    const QStringList parts = trimmed.split(QLatin1Char(','), Qt::SkipEmptyParts);
    if (parts.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("分区列表不能为空")).toStdString());
    }
    static const QRegularExpression partRe(
        QStringLiteral(R"re(^[0-9A-Za-z_.:+\-T ]{1,64}$)re"));
    QStringList quoted;
    quoted.reserve(int(parts.size()));
    for (int i = 0; i < int(parts.size()); ++i) {
        const QString item = parts.at(i).trimmed();
        if (item.isEmpty() || !partRe.match(item).hasMatch()) {
            throw std::runtime_error(
                trText(QStringLiteral("分区名称包含非法字符：%1")).arg(item).toStdString());
        }
        quoted.append(QLatin1Char('\'') + item + QLatin1Char('\''));
    }
    return quoted.join(QStringLiteral(", "));
}

QString TimeSeriesDbaValidateQueryId(const QString &queryId) {
    const QString label = trText(QStringLiteral("查询 ID"));
    const QString trimmed = TimeSeriesDbaValidateSingleLine(queryId, label, true);
    static const QRegularExpression re(QStringLiteral(R"re(^[A-Za-z0-9_.:-]{1,128}$)re"));
    if (!re.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("查询 ID 仅允许字母、数字、下划线、点、冒号或连字符")).toStdString());
    }
    return trimmed;
}

QString TimeSeriesDbaRedactSecrets(const QString &text) {
    QString out = text;
    static const QRegularExpression authHeaderRe(
        QStringLiteral(R"re((Authorization\s*:\s*(?:Bearer|Token|Basic)\s+)[^\s"']+)re"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(authHeaderRe, QStringLiteral("\\1<TOKEN>"));

    static const QRegularExpression envPwRe(
        QStringLiteral(R"re(((?:^|[^A-Za-z0-9])(?:PGPASSWORD|INFLUX_TOKEN|IOTDB_PASSWORD|CNOSDB_PASSWORD)\s*=\s*)(?:"[^"]*"|'[^']*'|[^\s]+))re"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(envPwRe, QStringLiteral("\\1<PASSWORD>"));

    static const QRegularExpression longSecretRe(
        QStringLiteral(R"re(((?:^|[^A-Za-z0-9])--(?:password|token|api-token|secret)\s*(?:=|\s+))(?:"[^"]*"|'[^']*'|[^\s]+))re"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(longSecretRe, QStringLiteral("\\1<TOKEN>"));

    // Case-sensitive: -p / -pw are credentials, -P is port.
    static const QRegularExpression shortPwRe(
        QStringLiteral(R"re(((?:^|[^A-Za-z0-9])-(?:pw|p)\s+)(?:"[^"]*"|'[^']*'|[^\s]+))re"));
    out.replace(shortPwRe, QStringLiteral("\\1<PASSWORD>"));
    return out;
}

// ---------------------------------------------------------------------------
// Page 0: Cluster Nodes & Storage Engine
// ---------------------------------------------------------------------------

QString TimeSeriesDbaBuildClusterOverviewSql(DatabaseKind kind) {
    switch (TimeSeriesDbaEngineForKind(kind)) {
    case TimeSeriesDbaEngine::IoTDb:
        return QStringLiteral("SHOW CLUSTER;");
    case TimeSeriesDbaEngine::QuestDb:
        return QStringLiteral(
            "SELECT id, table_name, designatedTimestamp, partitionBy, maxUncommittedRows, "
            "o3MaxLag, walEnabled, directoryName FROM tables() ORDER BY table_name LIMIT 200;");
    case TimeSeriesDbaEngine::CnosDb:
        return QStringLiteral("SHOW DATABASES;");
    case TimeSeriesDbaEngine::InfluxDb3:
        return QStringLiteral("SHOW TABLES LIMIT 200;");
    case TimeSeriesDbaEngine::InfluxDb:
        return trText(QStringLiteral(
            "-- InfluxDB 2.x 通过 HTTP API 提供集群健康与存储概览\n"
            "-- GET /health\n"
            "-- GET /api/v2/orgs\n"
            "-- GET /api/v2/buckets"));
    case TimeSeriesDbaEngine::VictoriaMetrics:
        return trText(QStringLiteral(
            "-- VictoriaMetrics 通过 HTTP API 提供节点与 TSDB 概览\n"
            "-- GET /health\n"
            "-- GET /api/v1/status/tsdb\n"
            "-- GET /metrics"));
    case TimeSeriesDbaEngine::Unknown:
        break;
    }
    return {};
}

QString TimeSeriesDbaBuildRegionsOrStorageSql(DatabaseKind kind) {
    switch (TimeSeriesDbaEngineForKind(kind)) {
    case TimeSeriesDbaEngine::IoTDb:
        return QStringLiteral("SHOW REGIONS;");
    case TimeSeriesDbaEngine::QuestDb:
        return QStringLiteral("SELECT name, suspended, writerTxn, sequencerTxn, errorTag, errorMessage FROM wal_tables() LIMIT 200;");
    case TimeSeriesDbaEngine::CnosDb:
        return QStringLiteral("SHOW TENANTS;");
    case TimeSeriesDbaEngine::InfluxDb3:
        return QStringLiteral("SELECT table_schema, table_name, table_type FROM information_schema.tables LIMIT 200;");
    case TimeSeriesDbaEngine::InfluxDb:
        return trText(QStringLiteral(
            "-- InfluxDB 2.x 存储与 Bucket 列表接口\n"
            "-- GET /api/v2/buckets?limit=100"));
    case TimeSeriesDbaEngine::VictoriaMetrics:
        return trText(QStringLiteral(
            "-- VictoriaMetrics TSDB 统计接口\n"
            "-- GET /api/v1/status/tsdb?topN=20"));
    case TimeSeriesDbaEngine::Unknown:
        break;
    }
    return {};
}

QString TimeSeriesDbaBuildWalTablesSql(DatabaseKind kind) {
    switch (TimeSeriesDbaEngineForKind(kind)) {
    case TimeSeriesDbaEngine::QuestDb:
        return QStringLiteral(
            "SELECT name, suspended, writerTxn, sequencerTxn, errorTag, errorMessage "
            "FROM wal_tables() ORDER BY suspended DESC, name LIMIT 200;");
    case TimeSeriesDbaEngine::IoTDb:
        return QStringLiteral("SHOW REGIONS;");
    case TimeSeriesDbaEngine::CnosDb:
        return QStringLiteral("SHOW TABLES;");
    case TimeSeriesDbaEngine::InfluxDb3:
        return QStringLiteral("SHOW TABLES LIMIT 200;");
    case TimeSeriesDbaEngine::InfluxDb:
        return trText(QStringLiteral("-- InfluxDB 2.x 写入状态通过 GET /metrics 查看 wal/storage 指标"));
    case TimeSeriesDbaEngine::VictoriaMetrics:
        return trText(QStringLiteral("-- VictoriaMetrics 存储合并状态通过 GET /metrics 查看 vm_rows* 与 vm_merges* 指标"));
    case TimeSeriesDbaEngine::Unknown:
        break;
    }
    return {};
}

QVector<TimeSeriesDbaEndpointInfo> TimeSeriesDbaEndpointsForKind(DatabaseKind kind,
                                                                 const QString &orgOrDb) {
    QVector<TimeSeriesDbaEndpointInfo> items;
    const QString dbParam = orgOrDb.trimmed().isEmpty()
                                ? QStringLiteral("<DB>")
                                : QString::fromUtf8(QUrl::toPercentEncoding(orgOrDb.trimmed()));
    switch (TimeSeriesDbaEngineForKind(kind)) {
    case TimeSeriesDbaEngine::IoTDb:
        items.append({trText(QStringLiteral("RPC 查询端点")), QStringLiteral("THRIFT"),
                      QStringLiteral("6667"), trText(QStringLiteral("IoTDB Session / CLI 默认端口"))});
        items.append({trText(QStringLiteral("REST 查询端点")), QStringLiteral("POST"),
                      QStringLiteral("/rest/v2/query"), trText(QStringLiteral("只读 SQL 与元数据查询"))});
        items.append({trText(QStringLiteral("REST 写入端点")), QStringLiteral("POST"),
                      QStringLiteral("/rest/v2/insertTablet"), trText(QStringLiteral("批量写入时间序列数据"))});
        items.append({trText(QStringLiteral("Prometheus 指标")), QStringLiteral("GET"),
                      QStringLiteral("/metrics"), trText(QStringLiteral("节点状态与内存/合并指标"))});
        break;
    case TimeSeriesDbaEngine::InfluxDb:
        items.append({trText(QStringLiteral("健康检查")), QStringLiteral("GET"),
                      QStringLiteral("/health"), trText(QStringLiteral("检查节点可用性与版本"))});
        items.append({trText(QStringLiteral("组织列表")), QStringLiteral("GET"),
                      QStringLiteral("/api/v2/orgs"), trText(QStringLiteral("查看组织与权限边界"))});
        items.append({trText(QStringLiteral("Bucket 与保留策略")), QStringLiteral("GET"),
                      QStringLiteral("/api/v2/buckets"), trText(QStringLiteral("查看保留规则与分片时长"))});
        items.append({trText(QStringLiteral("Flux 查询")), QStringLiteral("POST"),
                      QStringLiteral("/api/v2/query?org=%1").arg(dbParam), trText(QStringLiteral("执行 Flux 诊断查询"))});
        items.append({trText(QStringLiteral("运行指标")), QStringLiteral("GET"),
                      QStringLiteral("/metrics"), trText(QStringLiteral("监控基数与写入吞吐"))});
        break;
    case TimeSeriesDbaEngine::InfluxDb3:
        items.append({trText(QStringLiteral("健康检查")), QStringLiteral("GET"),
                      QStringLiteral("/health"), trText(QStringLiteral("检查 InfluxDB 3 服务状态"))});
        items.append({trText(QStringLiteral("SQL 查询")), QStringLiteral("POST"),
                      QStringLiteral("/api/v3/query_sql"), trText(QStringLiteral("执行 SQL 诊断查询"))});
        items.append({trText(QStringLiteral("Line Protocol 写入")), QStringLiteral("POST"),
                      QStringLiteral("/api/v3/write_lp?db=%1").arg(dbParam), trText(QStringLiteral("写入时序样本"))});
        items.append({trText(QStringLiteral("数据库配置")), QStringLiteral("GET"),
                      QStringLiteral("/api/v3/configure/database"), trText(QStringLiteral("查看数据库与表配置"))});
        items.append({trText(QStringLiteral("运行指标")), QStringLiteral("GET"),
                      QStringLiteral("/metrics"), trText(QStringLiteral("监控 Parquet 缓存与查询耗时"))});
        break;
    case TimeSeriesDbaEngine::QuestDb:
        items.append({trText(QStringLiteral("PGWire 查询端口")), QStringLiteral("TCP"),
                      QStringLiteral("8812"), trText(QStringLiteral("SQL 管理与 psql 接入端口"))});
        items.append({trText(QStringLiteral("REST 执行接口")), QStringLiteral("GET"),
                      QStringLiteral("/exec"), trText(QStringLiteral("执行 JSON 格式 SQL 查询"))});
        items.append({trText(QStringLiteral("CSV 导出接口")), QStringLiteral("GET"),
                      QStringLiteral("/exp"), trText(QStringLiteral("流式导出查询结果为 CSV"))});
        items.append({trText(QStringLiteral("健康检查")), QStringLiteral("GET"),
                      QStringLiteral("/status"), trText(QStringLiteral("检查服务在线状态"))});
        break;
    case TimeSeriesDbaEngine::CnosDb:
        items.append({trText(QStringLiteral("SQL HTTP 接口")), QStringLiteral("POST"),
                      QStringLiteral("/api/v1/sql?db=%1").arg(dbParam), trText(QStringLiteral("执行 CnosDB SQL 查询"))});
        items.append({trText(QStringLiteral("Line Protocol 写入")), QStringLiteral("POST"),
                      QStringLiteral("/api/v1/write?db=%1").arg(dbParam), trText(QStringLiteral("写入时序数据"))});
        items.append({trText(QStringLiteral("健康检查")), QStringLiteral("GET"),
                      QStringLiteral("/api/v1/ping"), trText(QStringLiteral("检查节点响应"))});
        items.append({trText(QStringLiteral("运行指标")), QStringLiteral("GET"),
                      QStringLiteral("/metrics"), trText(QStringLiteral("监控 VNode 与压缩指标"))});
        break;
    case TimeSeriesDbaEngine::VictoriaMetrics:
        items.append({trText(QStringLiteral("健康检查")), QStringLiteral("GET"),
                      QStringLiteral("/health"), trText(QStringLiteral("检查节点存活状态"))});
        items.append({trText(QStringLiteral("TSDB 基数统计")), QStringLiteral("GET"),
                      QStringLiteral("/api/v1/status/tsdb"), trText(QStringLiteral("排查高基数标签与指标"))});
        items.append({trText(QStringLiteral("活跃查询")), QStringLiteral("GET"),
                      QStringLiteral("/api/v1/status/active_queries"), trText(QStringLiteral("查看运行中的 PromQL 查询"))});
        items.append({trText(QStringLiteral("数据导出")), QStringLiteral("GET"),
                      QStringLiteral("/api/v1/export"), trText(QStringLiteral("按 match[] 流式导出时间序列"))});
        items.append({trText(QStringLiteral("强制合并预览")), QStringLiteral("POST"),
                      QStringLiteral("/internal/force_merge"), trText(QStringLiteral("运维维护接口（需管理员权限）"))});
        break;
    case TimeSeriesDbaEngine::Unknown:
        break;
    }
    return items;
}

QVector<TimeSeriesDbaNodeInfo> TimeSeriesDbaParseClusterNodes(DatabaseKind kind,
                                                              const QueryResult &result) {
    QVector<TimeSeriesDbaNodeInfo> nodes;
    const int idIdx = findColumnIndex(result, QStringList{
        QStringLiteral("NodeID"), QStringLiteral("node_id"), QStringLiteral("id"), QStringLiteral("Database")});
    const int roleIdx = findColumnIndex(result, QStringList{
        QStringLiteral("NodeType"), QStringLiteral("role"), QStringLiteral("type"), QStringLiteral("table_name")});
    const int statusIdx = findColumnIndex(result, QStringList{
        QStringLiteral("Status"), QStringLiteral("state"), QStringLiteral("walEnabled")});
    const int addrIdx = findColumnIndex(result, QStringList{
        QStringLiteral("RpcAddress"), QStringLiteral("InternalAddress"),
        QStringLiteral("address"), QStringLiteral("host"), QStringLiteral("directoryName")});
    const int portIdx = findColumnIndex(result, QStringList{
        QStringLiteral("RpcPort"), QStringLiteral("InternalPort"), QStringLiteral("port")});
    const int verIdx = findColumnIndex(result, QStringList{
        QStringLiteral("Version"), QStringLiteral("version"), QStringLiteral("partitionBy")});
    const int dbNameIdx = findColumnIndex(result, QStringList{
        QStringLiteral("Database"), QStringLiteral("DATABASE"), QStringLiteral("table_name"), QStringLiteral("name")});
    const int ttlIdx = findColumnIndex(result, QStringList{
        QStringLiteral("TTL"), QStringLiteral("ttl"), QStringLiteral("designatedTimestamp")});

    nodes.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TimeSeriesDbaNodeInfo info;
        if (kind == DatabaseKind::CnosDb) {
            info.nodeId = stringCell(row, dbNameIdx >= 0 ? dbNameIdx : 0);
            info.role = QStringLiteral("Database");
            info.status = QStringLiteral("OK");
            info.detail = ttlIdx >= 0 ? trText(QStringLiteral("TTL: %1")).arg(stringCell(row, ttlIdx))
                                      : stringCell(row, 1);
        } else {
            info.nodeId = stringCell(row, idIdx >= 0 ? idIdx : 0);
            info.role = stringCell(row, roleIdx >= 0 ? roleIdx : 1);
            info.status = stringCell(row, statusIdx);
            const QString addr = stringCell(row, addrIdx);
            const QString port = stringCell(row, portIdx);
            info.address = (!addr.isEmpty() && !port.isEmpty())
                               ? QStringLiteral("%1:%2").arg(addr, port)
                               : addr;
            info.version = stringCell(row, verIdx);
            info.detail = stringCell(row, ttlIdx);
        }
        nodes.append(info);
    }
    return nodes;
}

QVector<TimeSeriesDbaTableInfo> TimeSeriesDbaParseStorageTables(DatabaseKind kind,
                                                                const QueryResult &result) {
    QVector<TimeSeriesDbaTableInfo> tables;
    const int nameIdx = findColumnIndex(result, QStringList{
        QStringLiteral("table_name"), QStringLiteral("name"), QStringLiteral("Database"), QStringLiteral("RegionId")});
    const int engineIdx = findColumnIndex(result, QStringList{
        QStringLiteral("Type"), QStringLiteral("table_type"), QStringLiteral("storage_engine"), QStringLiteral("SeriesSlotId")});
    const int partIdx = findColumnIndex(result, QStringList{
        QStringLiteral("partitionBy"), QStringLiteral("TimeSlotId"), QStringLiteral("partition")});
    const int walIdx = findColumnIndex(result, QStringList{
        QStringLiteral("walEnabled"), QStringLiteral("wal_enabled")});
    const int tsIdx = findColumnIndex(result, QStringList{
        QStringLiteral("designatedTimestamp"), QStringLiteral("designated_timestamp")});
    const int ttlIdx = findColumnIndex(result, QStringList{
        QStringLiteral("TTL"), QStringLiteral("ttl"), QStringLiteral("retention")});
    const int statusIdx = findColumnIndex(result, QStringList{
        QStringLiteral("Status"), QStringLiteral("directoryName"), QStringLiteral("RpcAddress")});

    tables.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TimeSeriesDbaTableInfo info;
        info.name = stringCell(row, nameIdx >= 0 ? nameIdx : 0);
        info.storageEngine = (engineIdx >= 0) ? stringCell(row, engineIdx)
                                              : TimeSeriesDbaEngineDisplayName(kind);
        info.partitionBy = stringCell(row, partIdx);
        info.walEnabled = walIdx >= 0 ? boolCell(row, walIdx) : false;
        info.designatedTimestamp = stringCell(row, tsIdx);
        info.ttlOrRetention = stringCell(row, ttlIdx);
        info.detail = stringCell(row, statusIdx);
        tables.append(info);
    }
    return tables;
}

// ---------------------------------------------------------------------------
// Page 1: Retention Policy & High Cardinality Diagnostics
// ---------------------------------------------------------------------------

QString TimeSeriesDbaBuildShowTtlSql(DatabaseKind kind, const QString &target) {
    const QString cleanedTarget = target.trimmed();
    switch (TimeSeriesDbaEngineForKind(kind)) {
    case TimeSeriesDbaEngine::IoTDb:
        if (cleanedTarget.isEmpty())
            return QStringLiteral("SHOW ALL TTL;");
        return QStringLiteral("SHOW TTL ON %1;").arg(TimeSeriesDbaQuoteIotdbPath(cleanedTarget));
    case TimeSeriesDbaEngine::QuestDb:
        return QStringLiteral(
            "SELECT id, table_name, partitionBy, maxUncommittedRows, o3MaxLag, walEnabled "
            "FROM tables() ORDER BY table_name LIMIT 200;");
    case TimeSeriesDbaEngine::CnosDb:
        return QStringLiteral("SHOW DATABASES;");
    case TimeSeriesDbaEngine::InfluxDb3:
        return QStringLiteral("SHOW TABLES LIMIT 200;");
    case TimeSeriesDbaEngine::InfluxDb:
        return trText(QStringLiteral(
            "-- InfluxDB 2.x 通过 Bucket API 查看保留策略\n"
            "-- GET /api/v2/buckets"));
    case TimeSeriesDbaEngine::VictoriaMetrics:
        return trText(QStringLiteral(
            "-- VictoriaMetrics 保留期由启动参数 -retentionPeriod 控制\n"
            "-- GET /api/v1/status/tsdb"));
    case TimeSeriesDbaEngine::Unknown:
        break;
    }
    return {};
}

QString TimeSeriesDbaBuildSetTtlSql(DatabaseKind kind,
                                    const QString &target,
                                    const QString &ttlExpr) {
    const QString validatedTtl = TimeSeriesDbaValidateDurationExpr(ttlExpr);
    switch (TimeSeriesDbaEngineForKind(kind)) {
    case TimeSeriesDbaEngine::IoTDb: {
        const QString path = TimeSeriesDbaQuoteIotdbPath(target);
        if (validatedTtl == QLatin1String("INF"))
            return QStringLiteral("UNSET TTL FROM %1;").arg(path);
        const qint64 ms = durationToMilliseconds(validatedTtl);
        if (ms <= 0) {
            throw std::runtime_error(
                trText(QStringLiteral("IoTDB TTL 需为毫秒整数、带单位时长（如 7d、24h）或 INF")).toStdString());
        }
        return QStringLiteral("SET TTL TO %1 %2;").arg(path).arg(ms);
    }
    case TimeSeriesDbaEngine::CnosDb: {
        const QString db = TimeSeriesDbaQuoteSqlIdentifier(
            target, kind, trText(QStringLiteral("数据库名")));
        return QStringLiteral("ALTER DATABASE %1 SET TTL %2;")
            .arg(db, TimeSeriesDbaQuoteSqlLiteral(validatedTtl, trText(QStringLiteral("TTL"))));
    }
    case TimeSeriesDbaEngine::QuestDb: {
        const QString table = TimeSeriesDbaQuoteSqlIdentifier(
            target, kind, trText(QStringLiteral("表名")));
        return QStringLiteral("ALTER TABLE %1 SET TTL %2;").arg(table, validatedTtl.toUpper());
    }
    case TimeSeriesDbaEngine::InfluxDb: {
        const QString bucket = TimeSeriesDbaValidateSingleLine(
            target, trText(QStringLiteral("Bucket 名称")), true);
        return trText(QStringLiteral(
            "# InfluxDB 2.x 保留策略更新示例（请替换 <TOKEN>）\n"
            "influx bucket update --name \"%1\" --retention %2 --token <TOKEN>"))
            .arg(escapeShellDoubleQuoted(bucket), validatedTtl);
    }
    case TimeSeriesDbaEngine::InfluxDb3: {
        const QString db = TimeSeriesDbaValidateSingleLine(
            target, trText(QStringLiteral("数据库名")), true);
        return trText(QStringLiteral(
            "# InfluxDB 3.x 保留策略需通过服务端配置或管理 API 调整\n"
            "-- 目标数据库：%1，建议保留时长：%2"))
            .arg(db, validatedTtl);
    }
    case TimeSeriesDbaEngine::VictoriaMetrics:
        return trText(QStringLiteral(
            "# VictoriaMetrics 保留期为启动参数，不支持 SQL 在线修改\n"
            "# 启动示例：-retentionPeriod=%1"))
            .arg(validatedTtl);
    case TimeSeriesDbaEngine::Unknown:
        break;
    }
    throw std::runtime_error(trText(QStringLiteral("当前引擎不支持 TTL 配置")).toStdString());
}

QString TimeSeriesDbaBuildDropPartitionSql(DatabaseKind kind,
                                           const QString &tableName,
                                           const QString &partitionList) {
    const QString validatedList = TimeSeriesDbaValidatePartitionList(partitionList);
    if (kind == DatabaseKind::QuestDb) {
        const QString table = TimeSeriesDbaQuoteSqlIdentifier(
            tableName, kind, trText(QStringLiteral("表名")));
        return QStringLiteral("ALTER TABLE %1 DROP PARTITION LIST %2;").arg(table, validatedList);
    }
    if (kind == DatabaseKind::IoTDb) {
        const QString path = TimeSeriesDbaQuoteIotdbPath(tableName, trText(QStringLiteral("时间序列路径")));
        return trText(QStringLiteral(
            "-- IoTDB 按时间范围删除数据预览（目标：%1，分区：%2）\n"
            "DELETE FROM %1 WHERE time >= 0 AND time < 0;"))
            .arg(path, validatedList);
    }
    throw std::runtime_error(
        trText(QStringLiteral("DROP PARTITION LIST 仅适用于 QuestDB 或支持分区删除的引擎")).toStdString());
}

QString TimeSeriesDbaBuildCardinalityHints(DatabaseKind kind,
                                           const QString &bucketOrDb,
                                           const QString &measurement) {
    const QString db = bucketOrDb.trimmed().isEmpty() ? QStringLiteral("<DB>") : bucketOrDb.trimmed();
    const QString meas = measurement.trimmed().isEmpty() ? QStringLiteral("<MEASUREMENT>") : measurement.trimmed();
    switch (TimeSeriesDbaEngineForKind(kind)) {
    case TimeSeriesDbaEngine::InfluxDb:
        return trText(QStringLiteral(
            "InfluxDB 2.x 高基数排查建议（Bucket：%1，Measurement：%2）：\n"
            "1. 避免将请求 ID、TraceID、用户 UUID、时间戳放入 Tag。\n"
            "2. 使用 Flux schema.tagValues() 检查单个 Tag 的基数分布。\n"
            "3. 核查 /metrics 中的 storage_tsm_files_disk_bytes 与 influxdb_buckets_series_num。\n"
            "4. 若基数突增，检查 Bucket Retention 与 Shard Group Duration 是否匹配。"))
            .arg(db, meas);
    case TimeSeriesDbaEngine::InfluxDb3:
        return trText(QStringLiteral(
            "InfluxDB 3.x 高基数与分区建议（数据库：%1，表：%2）：\n"
            "1. InfluxDB 3 基于 Parquet 列存，避免过度碎片的表名或过多动态列。\n"
            "2. 对高频过滤维度保留合理 Tag/Primary Key 数量。\n"
            "3. 查询时始终携带明确时间范围条件以触发文件裁剪。"))
            .arg(db, meas);
    case TimeSeriesDbaEngine::IoTDb:
        return trText(QStringLiteral(
            "IoTDB 序列基数与 TTL 建议（路径：%1）：\n"
            "1. 树模型下使用 COUNT TIMESERIES %1.** 排查序列总数膨胀。\n"
            "2. 为历史冷数据配置合理的 SET TTL TO root.xxx <ms> 回收磁盘空间。\n"
            "3. 避免设备 ID 或测量名出现无界随机后缀。"))
            .arg(db.startsWith(QLatin1String("root.")) ? db : QStringLiteral("root.sg"));
    case TimeSeriesDbaEngine::QuestDb:
        return trText(QStringLiteral(
            "QuestDB 分区与基数建议（表：%1）：\n"
            "1. 高频写入表建议使用 PARTITION BY DAY 或 HOUR，避免过多小分区。\n"
            "2. 对低基数枚举列使用 SYMBOL 并控制 SYMBOL CAPACITY。\n"
            "3. 定期检查 tables() 中的 maxUncommittedRows 与 o3MaxLag 避免 O3 写放大。"))
            .arg(meas);
    case TimeSeriesDbaEngine::CnosDb:
        return trText(QStringLiteral(
            "CnosDB TTL 与高基数建议（数据库：%1，表：%2）：\n"
            "1. 通过 SHOW DATABASES 确认各库 TTL 与 VNODE_DURATION。\n"
            "2. 控制 Tag 基数，防止索引与内存表驻留过多 Series。\n"
            "3. 冷数据配合对象存储分层或及时调整 TTL。"))
            .arg(db, meas);
    case TimeSeriesDbaEngine::VictoriaMetrics:
        return trText(QStringLiteral(
            "VictoriaMetrics 高基数排查建议：\n"
            "1. 调用 GET /api/v1/status/tsdb?topN=20 定位 seriesCountByMetricName 与 labelName。\n"
            "2. 检查高基数标签（如 pod_ip、request_id、url）并配置 relabeling 丢弃或归一化。\n"
            "3. 通过 /metrics 关注 vm_cache_entries 与 vm_new_timeseries_created_total。"));
    case TimeSeriesDbaEngine::Unknown:
        break;
    }
    return {};
}

QVector<TimeSeriesDbaTtlPolicy> TimeSeriesDbaParseTtlPolicies(DatabaseKind kind,
                                                              const QueryResult &result) {
    QVector<TimeSeriesDbaTtlPolicy> policies;
    const int targetIdx = findColumnIndex(result, QStringList{
        QStringLiteral("Database"), QStringLiteral("DATABASE"),
        QStringLiteral("table_name"), QStringLiteral("path"), QStringLiteral("storage_group")});
    const int ttlIdx = findColumnIndex(result, QStringList{
        QStringLiteral("TTL"), QStringLiteral("ttl"), QStringLiteral("retention"),
        QStringLiteral("partitionBy"), QStringLiteral("duration")});
    const int statusIdx = findColumnIndex(result, QStringList{
        QStringLiteral("Status"), QStringLiteral("walEnabled"), QStringLiteral("precision")});

    policies.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TimeSeriesDbaTtlPolicy p;
        p.scope = TimeSeriesDbaEngineDisplayName(kind);
        p.target = stringCell(row, targetIdx >= 0 ? targetIdx : 0);
        p.policy = (kind == DatabaseKind::QuestDb) ? QStringLiteral("PARTITION") : QStringLiteral("TTL");
        p.durationExpr = stringCell(row, ttlIdx >= 0 ? ttlIdx : 1);
        p.status = stringCell(row, statusIdx);
        if (p.status.isEmpty())
            p.status = QStringLiteral("ACTIVE");
        policies.append(p);
    }
    return policies;
}

// ---------------------------------------------------------------------------
// Page 2: Flush, Merge, WAL & Compaction Maintenance
// ---------------------------------------------------------------------------

QString TimeSeriesDbaBuildFlushSql(DatabaseKind kind, const QString &target) {
    const QString cleaned = target.trimmed();
    switch (TimeSeriesDbaEngineForKind(kind)) {
    case TimeSeriesDbaEngine::IoTDb:
        if (cleaned.isEmpty())
            return QStringLiteral("FLUSH;");
        return QStringLiteral("FLUSH %1;").arg(TimeSeriesDbaQuoteIotdbPath(cleaned));
    case TimeSeriesDbaEngine::QuestDb:
        return trText(QStringLiteral(
            "-- QuestDB 通过 Checkpoint/WAL 自动刷盘，如需排查阻塞请检查 wal_tables()\n"
            "SELECT name, suspended, writerTxn, sequencerTxn, errorTag, errorMessage FROM wal_tables() LIMIT 200;"));
    case TimeSeriesDbaEngine::CnosDb:
        return trText(QStringLiteral(
            "-- CnosDB 刷盘与表结构状态检查\n"
            "SHOW DATABASES;"));
    case TimeSeriesDbaEngine::InfluxDb:
    case TimeSeriesDbaEngine::InfluxDb3:
    case TimeSeriesDbaEngine::VictoriaMetrics:
        return trText(QStringLiteral("-- 当前引擎不支持 SQL FLUSH 指令，请通过服务端管理接口与指标监控维护"));
    case TimeSeriesDbaEngine::Unknown:
        break;
    }
    return {};
}

QString TimeSeriesDbaBuildMergeSql(DatabaseKind kind, bool fullMerge) {
    switch (TimeSeriesDbaEngineForKind(kind)) {
    case TimeSeriesDbaEngine::IoTDb:
        return fullMerge ? QStringLiteral("FULL MERGE;") : QStringLiteral("MERGE;");
    case TimeSeriesDbaEngine::QuestDb:
        return trText(QStringLiteral(
            "-- QuestDB 合并与分区压实预览（请按目标表名执行）\n"
            "SELECT name, suspended, writerTxn, sequencerTxn FROM wal_tables() LIMIT 200;"));
    case TimeSeriesDbaEngine::CnosDb:
        return trText(QStringLiteral(
            "-- CnosDB 压缩（Compaction）为后台自动任务，以下为数据库状态只读检查\n"
            "SHOW DATABASES;"));
    case TimeSeriesDbaEngine::VictoriaMetrics:
        return trText(QStringLiteral(
            "# VictoriaMetrics 强制合并接口（维护操作，需管理员授权）\n"
            "curl -sS -X POST -H \"Authorization: Bearer <TOKEN>\" \"/internal/force_merge\""));
    case TimeSeriesDbaEngine::InfluxDb:
    case TimeSeriesDbaEngine::InfluxDb3:
        return trText(QStringLiteral("-- InfluxDB 压缩由存储引擎后台自动执行，请关注 /metrics"));
    case TimeSeriesDbaEngine::Unknown:
        break;
    }
    return {};
}

QString TimeSeriesDbaBuildResumeWalSql(DatabaseKind kind,
                                       const QString &tableName,
                                       const QString &fromSeqTxn) {
    if (kind != DatabaseKind::QuestDb) {
        throw std::runtime_error(
            trText(QStringLiteral("RESUME WAL 仅适用于 QuestDB")).toStdString());
    }
    const QString table = TimeSeriesDbaQuoteSqlIdentifier(
        tableName, kind, trText(QStringLiteral("表名")));
    const QString txn = fromSeqTxn.trimmed();
    if (txn.isEmpty())
        return QStringLiteral("ALTER TABLE %1 RESUME WAL;").arg(table);
    bool ok = false;
    const qint64 seq = txn.toLongLong(&ok);
    if (!ok || seq < 0) {
        throw std::runtime_error(
            trText(QStringLiteral("Sequencer TXN 必须为非负整数")).toStdString());
    }
    return QStringLiteral("ALTER TABLE %1 RESUME WAL FROM TXN %2;").arg(table).arg(seq);
}

QString TimeSeriesDbaBuildCompactionPreviewSql(DatabaseKind kind, const QString &target) {
    const QString cleaned = target.trimmed();
    switch (TimeSeriesDbaEngineForKind(kind)) {
    case TimeSeriesDbaEngine::IoTDb:
        return cleaned.isEmpty()
                   ? QStringLiteral("MERGE;")
                   : trText(QStringLiteral("-- 目标路径：%1\nFLUSH %1;\nMERGE;"))
                         .arg(TimeSeriesDbaQuoteIotdbPath(cleaned));
    case TimeSeriesDbaEngine::QuestDb:
        if (cleaned.isEmpty()) {
            return trText(QStringLiteral(
                "-- 请填写目标表名以生成分区压实预览\n"
                "SELECT id, table_name, partitionBy, walEnabled FROM tables() LIMIT 200;"));
        }
        return QStringLiteral("ALTER TABLE %1 SQUASH PARTITIONS;")
            .arg(TimeSeriesDbaQuoteSqlIdentifier(cleaned, kind, trText(QStringLiteral("表名"))));
    case TimeSeriesDbaEngine::CnosDb: {
        const QString db = cleaned.isEmpty()
                               ? QStringLiteral("<DB>")
                               : TimeSeriesDbaQuoteSqlIdentifier(cleaned, kind, trText(QStringLiteral("数据库名")));
        return trText(QStringLiteral(
            "-- CnosDB Compaction 维护预览（目标库：%1）\n"
            "-- 1. 检查数据库保留期与分片\n"
            "SHOW DATABASES;\n"
            "-- 2. 查看表清单确认数据分布\n"
            "SHOW TABLES;"))
            .arg(db);
    }
    case TimeSeriesDbaEngine::VictoriaMetrics:
        return trText(QStringLiteral(
            "# VictoriaMetrics 强制合并预览（高 I/O 操作，请在低峰期执行）\n"
            "curl -sS -X POST -H \"Authorization: Bearer <TOKEN>\" \"/internal/force_merge\""));
    case TimeSeriesDbaEngine::InfluxDb:
    case TimeSeriesDbaEngine::InfluxDb3:
        return trText(QStringLiteral(
            "-- InfluxDB 由后台自动执行 TSM / Parquet 压缩，可通过 /metrics 监控压缩排队与耗时"));
    case TimeSeriesDbaEngine::Unknown:
        break;
    }
    return {};
}

QVector<TimeSeriesDbaWalOrCompactionInfo> TimeSeriesDbaParseWalStatus(DatabaseKind kind,
                                                                     const QueryResult &result) {
    QVector<TimeSeriesDbaWalOrCompactionInfo> items;
    const int nameIdx = findColumnIndex(result, QStringList{
        QStringLiteral("name"), QStringLiteral("table_name"), QStringLiteral("Database"), QStringLiteral("RegionId")});
    const int suspIdx = findColumnIndex(result, QStringList{
        QStringLiteral("suspended"), QStringLiteral("Status"), QStringLiteral("state")});
    const int seqIdx = findColumnIndex(result, QStringList{
        QStringLiteral("sequencerTxn"), QStringLiteral("sequencer_txn")});
    const int writerIdx = findColumnIndex(result, QStringList{
        QStringLiteral("writerTxn"), QStringLiteral("writer_txn")});
    const int tagIdx = findColumnIndex(result, QStringList{
        QStringLiteral("errorTag"), QStringLiteral("error_tag"), QStringLiteral("Type")});
    const int msgIdx = findColumnIndex(result, QStringList{
        QStringLiteral("errorMessage"), QStringLiteral("error_message"), QStringLiteral("RpcAddress")});

    items.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TimeSeriesDbaWalOrCompactionInfo info;
        info.target = stringCell(row, nameIdx >= 0 ? nameIdx : 0);
        if (kind == DatabaseKind::QuestDb && suspIdx >= 0) {
            info.state = boolCell(row, suspIdx)
                             ? QStringLiteral("SUSPENDED")
                             : QStringLiteral("HEALTHY");
        } else {
            info.state = stringCell(row, suspIdx);
            if (info.state.isEmpty())
                info.state = QStringLiteral("OK");
        }
        info.sequencerTxn = intCell(row, seqIdx);
        info.writerTxn = intCell(row, writerIdx);
        info.errorTag = stringCell(row, tagIdx);
        info.errorMessage = stringCell(row, msgIdx);
        items.append(info);
    }
    return items;
}

// ---------------------------------------------------------------------------
// Page 3: Query Diagnostics & Redacted Export Wizard
// ---------------------------------------------------------------------------

QString TimeSeriesDbaBuildActiveQueriesSql(DatabaseKind kind, int limit) {
    const int bounded = clampLimit(limit);
    switch (TimeSeriesDbaEngineForKind(kind)) {
    case TimeSeriesDbaEngine::IoTDb:
        return QStringLiteral("SHOW QUERIES;");
    case TimeSeriesDbaEngine::QuestDb:
        return QStringLiteral(
            "SELECT query_id, username, query_start, state_change, query "
            "FROM query_activity() LIMIT %1;")
            .arg(bounded);
    case TimeSeriesDbaEngine::CnosDb:
        return QStringLiteral("SELECT * FROM information_schema.queries LIMIT %1;").arg(bounded);
    case TimeSeriesDbaEngine::InfluxDb3:
        return QStringLiteral("SELECT * FROM system.queries LIMIT %1;").arg(bounded);
    case TimeSeriesDbaEngine::InfluxDb:
        return trText(QStringLiteral(
            "-- InfluxDB 2.x 通过任务与查询日志 API 排查活跃任务\n"
            "-- GET /api/v2/tasks"));
    case TimeSeriesDbaEngine::VictoriaMetrics:
        return trText(QStringLiteral(
            "-- VictoriaMetrics 活跃查询接口\n"
            "-- GET /api/v1/status/active_queries"));
    case TimeSeriesDbaEngine::Unknown:
        break;
    }
    return {};
}

QString TimeSeriesDbaBuildCancelQuerySql(DatabaseKind kind, const QString &queryId) {
    const QString safeId = TimeSeriesDbaValidateQueryId(queryId);
    switch (TimeSeriesDbaEngineForKind(kind)) {
    case TimeSeriesDbaEngine::IoTDb:
        return QStringLiteral("KILL QUERY '%1';").arg(safeId);
    case TimeSeriesDbaEngine::QuestDb: {
        bool ok = false;
        const qint64 numId = safeId.toLongLong(&ok);
        if (!ok || numId <= 0) {
            throw std::runtime_error(
                trText(QStringLiteral("QuestDB CANCEL QUERY 的查询 ID 必须为正整数")).toStdString());
        }
        return QStringLiteral("CANCEL QUERY %1;").arg(numId);
    }
    case TimeSeriesDbaEngine::CnosDb:
        return QStringLiteral("KILL QUERY '%1';").arg(safeId);
    case TimeSeriesDbaEngine::InfluxDb:
        return trText(QStringLiteral(
            "# InfluxDB 2.x 取消运行中任务示例（请替换 <TOKEN>）\n"
            "curl -sS -X DELETE -H \"Authorization: Token <TOKEN>\" \"/api/v2/tasks/%1/runs\""))
            .arg(safeId);
    case TimeSeriesDbaEngine::InfluxDb3:
        return trText(QStringLiteral(
            "-- InfluxDB 3.x 当前通过服务端查询超时或客户端断开取消查询（Query ID：%1）"))
            .arg(safeId);
    case TimeSeriesDbaEngine::VictoriaMetrics:
        return trText(QStringLiteral(
            "-- VictoriaMetrics 活跃查询可通过客户端超时或 -search.maxQueryDuration 控制（Query ID：%1）"))
            .arg(safeId);
    case TimeSeriesDbaEngine::Unknown:
        break;
    }
    throw std::runtime_error(trText(QStringLiteral("当前引擎不支持取消查询命令")).toStdString());
}

QVector<TimeSeriesDbaActiveQueryInfo> TimeSeriesDbaParseActiveQueries(DatabaseKind kind,
                                                                      const QueryResult &result) {
    Q_UNUSED(kind);
    QVector<TimeSeriesDbaActiveQueryInfo> items;
    const int idIdx = findColumnIndex(result, QStringList{
        QStringLiteral("QueryId"), QStringLiteral("query_id"), QStringLiteral("id")});
    const int userIdx = findColumnIndex(result, QStringList{
        QStringLiteral("User"), QStringLiteral("username"), QStringLiteral("user")});
    const int stateIdx = findColumnIndex(result, QStringList{
        QStringLiteral("State"), QStringLiteral("state"), QStringLiteral("state_change")});
    const int elapsedIdx = findColumnIndex(result, QStringList{
        QStringLiteral("ElapsedTime"), QStringLiteral("elapsed"), QStringLiteral("query_start")});
    const int sqlIdx = findColumnIndex(result, QStringList{
        QStringLiteral("Statement"), QStringLiteral("query"), QStringLiteral("sql")});
    const int addrIdx = findColumnIndex(result, QStringList{
        QStringLiteral("Client"), QStringLiteral("client_addr"), QStringLiteral("address")});

    items.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        TimeSeriesDbaActiveQueryInfo info;
        info.queryId = stringCell(row, idIdx >= 0 ? idIdx : 0);
        info.user = stringCell(row, userIdx);
        info.state = stringCell(row, stateIdx);
        info.elapsed = stringCell(row, elapsedIdx);
        info.sqlOrQuery = TimeSeriesDbaRedactSecrets(stringCell(row, sqlIdx));
        info.clientAddress = stringCell(row, addrIdx);
        items.append(info);
    }
    return items;
}

QString TimeSeriesDbaBuildExportCliTemplate(const ConnectionProfile &profile,
                                            const QString &target,
                                            const QString &query) {
    const QString host = safeHost(profile);
    const int port = safePort(profile);
    const QString db = target.trimmed().isEmpty() ? safeDb(profile, QStringLiteral("default")) : target.trimmed();
    const QString user = safeUser(profile, QStringLiteral("root"));
    const QString baseUrl = TimeSeriesDbaBaseUrl(profile);
    const QString safeQuery = sanitizeQuerySnippet(query);

    switch (TimeSeriesDbaEngineForKind(profile.driver)) {
    case TimeSeriesDbaEngine::IoTDb: {
        const QString q = safeQuery.isEmpty() ? QStringLiteral("SHOW CLUSTER;") : safeQuery;
        return QStringLiteral(
            "start-cli.sh -h \"%1\" -p %2 -u \"%3\" -pw <PASSWORD> -e \"%4\"")
            .arg(escapeShellDoubleQuoted(host))
            .arg(port)
            .arg(escapeShellDoubleQuoted(user), escapeShellDoubleQuoted(q));
    }
    case TimeSeriesDbaEngine::InfluxDb: {
        const QString q = safeQuery.isEmpty()
                              ? QStringLiteral("from(bucket: \"%1\") |> range(start: -1h) |> limit(n: 50)").arg(db)
                              : safeQuery;
        const QString org = profile.cnosTenant.trimmed().isEmpty() ? db : profile.cnosTenant.trimmed();
        return QStringLiteral(
            "influx query --host \"%1\" --org \"%2\" --token <TOKEN> '%3'")
            .arg(escapeShellDoubleQuoted(baseUrl),
                 escapeShellDoubleQuoted(org),
                 escapeShellSingleQuoted(q));
    }
    case TimeSeriesDbaEngine::InfluxDb3: {
        const QString q = safeQuery.isEmpty() ? QStringLiteral("SHOW TABLES LIMIT 50;") : safeQuery;
        return QStringLiteral(
            "influxdb3 query --host \"%1\" --database \"%2\" --token <TOKEN> \"%3\"")
            .arg(escapeShellDoubleQuoted(baseUrl),
                 escapeShellDoubleQuoted(db),
                 escapeShellDoubleQuoted(q));
    }
    case TimeSeriesDbaEngine::QuestDb: {
        const QString q = safeQuery.isEmpty() ? QStringLiteral("SELECT * FROM tables() LIMIT 50") : safeQuery;
        return QStringLiteral(
            "PGPASSWORD=<PASSWORD> psql -h \"%1\" -p %2 -U \"%3\" -d \"%4\" "
            "-c \"\\copy (%5) TO STDOUT WITH CSV HEADER\"")
            .arg(escapeShellDoubleQuoted(host))
            .arg(port)
            .arg(escapeShellDoubleQuoted(safeUser(profile, QStringLiteral("admin"))),
                 escapeShellDoubleQuoted(safeDb(profile, QStringLiteral("qdb"))),
                 escapeShellDoubleQuoted(q));
    }
    case TimeSeriesDbaEngine::CnosDb: {
        const QString tenant = profile.cnosTenant.trimmed().isEmpty()
                                   ? QStringLiteral("cnosdb")
                                   : profile.cnosTenant.trimmed();
        const QString q = safeQuery.isEmpty() ? QStringLiteral("SHOW DATABASES;") : safeQuery;
        return QStringLiteral(
            "cnosdb-cli -h \"%1\" -P %2 -u \"%3\" -p <PASSWORD> --tenant \"%4\" --database \"%5\" -q \"%6\"")
            .arg(escapeShellDoubleQuoted(host))
            .arg(port)
            .arg(escapeShellDoubleQuoted(user),
                 escapeShellDoubleQuoted(tenant),
                 escapeShellDoubleQuoted(db),
                 escapeShellDoubleQuoted(q));
    }
    case TimeSeriesDbaEngine::VictoriaMetrics: {
        const QString matcher = safeQuery.isEmpty() ? QStringLiteral("up") : safeQuery;
        return QStringLiteral(
            "curl -sS -H \"Authorization: Bearer <TOKEN>\" "
            "\"%1/api/v1/export\" --data-urlencode \"match[]=%2\"")
            .arg(escapeShellDoubleQuoted(baseUrl), escapeShellDoubleQuoted(matcher));
    }
    case TimeSeriesDbaEngine::Unknown:
        break;
    }
    return {};
}

QString TimeSeriesDbaBuildCurlDiagnosticsTemplate(const ConnectionProfile &profile,
                                                   const QString &endpointPath,
                                                   const QString &query) {
    const QString baseUrl = TimeSeriesDbaBaseUrl(profile);
    const QString safeQuery = sanitizeQuerySnippet(query);
    QString path = endpointPath.trimmed();
    if (path.isEmpty()) {
        switch (TimeSeriesDbaEngineForKind(profile.driver)) {
        case TimeSeriesDbaEngine::IoTDb: path = QStringLiteral("/rest/v2/query"); break;
        case TimeSeriesDbaEngine::InfluxDb: path = QStringLiteral("/api/v2/buckets"); break;
        case TimeSeriesDbaEngine::InfluxDb3: path = QStringLiteral("/api/v3/query_sql"); break;
        case TimeSeriesDbaEngine::QuestDb: path = QStringLiteral("/exec"); break;
        case TimeSeriesDbaEngine::CnosDb: path = QStringLiteral("/api/v1/sql"); break;
        case TimeSeriesDbaEngine::VictoriaMetrics: path = QStringLiteral("/api/v1/status/tsdb"); break;
        case TimeSeriesDbaEngine::Unknown: path = QStringLiteral("/health"); break;
        }
    }
    if (!path.startsWith(QLatin1Char('/')))
        path.prepend(QLatin1Char('/'));
    if (hasControlChars(path, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("诊断端点路径包含非法控制字符")).toStdString());
    }

    const QString authHeader = (profile.driver == DatabaseKind::InfluxDb)
                                   ? QStringLiteral("Authorization: Token <TOKEN>")
                                   : QStringLiteral("Authorization: Bearer <TOKEN>");

    if (profile.driver == DatabaseKind::QuestDb) {
        const QString q = safeQuery.isEmpty() ? QStringLiteral("SELECT table_name FROM tables() LIMIT 20") : safeQuery;
        return QStringLiteral(
            "curl -sS -G \"%1%2\" --data-urlencode \"query=%3\"")
            .arg(escapeShellDoubleQuoted(baseUrl),
                 escapeShellDoubleQuoted(path),
                 escapeShellDoubleQuoted(q));
    }
    if (profile.driver == DatabaseKind::InfluxDb3 || profile.driver == DatabaseKind::IoTDb) {
        const QString q = safeQuery.isEmpty() ? QStringLiteral("SHOW TABLES") : safeQuery;
        QString jsonEscaped = q;
        jsonEscaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
        jsonEscaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
        return QStringLiteral(
            "curl -sS -X POST -H \"%1\" -H \"Content-Type: application/json\" "
            "\"%2%3\" -d '{\"sql\":\"%4\"}'")
            .arg(authHeader,
                 escapeShellDoubleQuoted(baseUrl),
                 escapeShellDoubleQuoted(path),
                 escapeShellSingleQuoted(jsonEscaped));
    }
    return QStringLiteral(
        "curl -sS -H \"%1\" \"%2%3\"")
        .arg(authHeader, escapeShellDoubleQuoted(baseUrl), escapeShellDoubleQuoted(path));
}

// ---------------------------------------------------------------------------
// Bounded Live Query Execution
// ---------------------------------------------------------------------------

QueryResult TimeSeriesDbaExecuteSql(const ConnectionProfile &profile,
                                    const QString &sql,
                                    const Cancellation &cancel,
                                    QueryLimits limits) {
    QueryResult res;
    if (cancel && cancel->load()) {
        res.cancelled = true;
        return res;
    }
    if (!TimeSeriesDbaSupportsLiveSql(profile.driver)) {
        res.error = trText(QStringLiteral("%1 当前仅支持 HTTP API 与 CLI 模板预览"))
                        .arg(TimeSeriesDbaEngineDisplayName(profile.driver));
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
                            .arg(TimeSeriesDbaEngineDisplayName(profile.driver));
            return res;
        }
        return db->execute(sql, limits, cancel);
    } catch (const std::exception &e) {
        res.error = TimeSeriesDbaRedactSecrets(QString::fromUtf8(e.what()));
    } catch (...) {
        res.error = trText(QStringLiteral("执行时序数据库查询时发生未知异常"));
    }
    return res;
}

} // namespace quesail
