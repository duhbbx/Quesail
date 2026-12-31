// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cn_pg_ext_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QStringList>
#include <QVariant>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kDefaultMaxRows = 200;
constexpr qint64 kDefaultMaxBytes = 4 * 1024 * 1024;
constexpr int kDefaultMaxCellBytes = 32768;

QueryLimits defaultLimits() { return QueryLimits{kDefaultMaxRows, kDefaultMaxBytes, kDefaultMaxCellBytes}; }
int clampLimit(int limit, int minVal = 1, int maxVal = 500) { return std::max(minVal, std::min(limit, maxVal)); }

bool containsControlChars(const QString &text, bool allowNewlines) {
    for (int i = 0; i < int(text.size()); ++i) {
        const ushort ch = text.at(i).unicode();
        if (ch == 0) return true;
        if (ch < 0x20 || ch == 0x7f) {
            if (allowNewlines && (ch == '\n' || ch == '\r' || ch == '\t')) continue;
            return true;
        }
    }
    return false;
}

void ensureValidSingleLine(const QString &value, const QString &label, bool required = true) {
    if (required && value.trimmed().isEmpty())
        throw std::runtime_error(trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    if (containsControlChars(value, false))
        throw std::runtime_error(trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
}

void ensureValidPort(int port) {
    if (port < 1 || port > 65535)
        throw std::runtime_error(trText(QStringLiteral("端口必须在 1 到 65535 之间")).toStdString());
}

void ensureValidPid(qint64 pid) {
    if (pid <= 0)
        throw std::runtime_error(trText(QStringLiteral("会话 PID 必须大于 0")).toStdString());
}

QString qualifiedTableName(const QString &schemaName, const QString &tableName) {
    ensureValidSingleLine(tableName, trText(QStringLiteral("表名")));
    const QString quotedTable = CnPgExtDbaQuoteIdent(tableName.trimmed(), trText(QStringLiteral("表名")));
    if (schemaName.trimmed().isEmpty()) return quotedTable;
    return CnPgExtDbaQuoteIdent(schemaName.trimmed(), trText(QStringLiteral("模式名"))) + QLatin1Char('.') + quotedTable;
}

QString formatDumpFlag(CnPgExtDbaDumpFormat format) {
    switch (format) {
    case CnPgExtDbaDumpFormat::Custom: return QStringLiteral("c");
    case CnPgExtDbaDumpFormat::Plain: return QStringLiteral("p");
    case CnPgExtDbaDumpFormat::Directory: return QStringLiteral("d");
    case CnPgExtDbaDumpFormat::Tar: return QStringLiteral("t");
    }
    return QStringLiteral("c");
}

QString backupEnvHint(DatabaseKind kind, CnPgExtDbaBackupTool tool) {
    if (tool == CnPgExtDbaBackupTool::GsDump || kind == DatabaseKind::Vastbase)
        return trText(QStringLiteral("# 提示：请通过 -W 交互输入密码，或提前设置 PGPASSWORD=<PASSWORD> / GS_PASSWORD=<PASSWORD> 环境变量"));
    if (tool == CnPgExtDbaBackupTool::GpBackup || kind == DatabaseKind::Cloudberry)
        return trText(QStringLiteral("# 提示：gpbackup 建议使用 PGPASSWORD=<PASSWORD> 或 .pgpass 文件认证，勿在命令行传递明文密码"));
    return trText(QStringLiteral("# 提示：请通过 -W 交互输入密码，或提前设置 PGPASSWORD=<PASSWORD> 环境变量"));
}

int colIdx(const QueryResult &res, const char *c1, const char *c2 = nullptr, const char *c3 = nullptr) {
    const char *cands[3] = {c1, c2, c3};
    for (const char *c : cands) {
        if (!c) continue;
        const QLatin1String cand(c);
        for (int i = 0; i < int(res.columns.size()); ++i) {
            if (res.columns.at(i).trimmed().compare(cand, Qt::CaseInsensitive) == 0)
                return i;
        }
    }
    return -1;
}

QVariant cellAt(const QVector<QVariant> &row, int index) {
    return (index < 0 || index >= int(row.size())) ? QVariant{} : row.at(index);
}

QString strCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    return (!v.isValid() || v.isNull()) ? QString{} : v.toString();
}

qint64 i64Cell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull()) return 0;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    return ok ? n : static_cast<qint64>(v.toDouble());
}

double dblCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull()) return 0.0;
    bool ok = false;
    const double d = v.toDouble(&ok);
    return (ok && std::isfinite(d)) ? d : 0.0;
}

bool boolCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull()) return false;
    const QString s = v.toString().trimmed().toLower();
    if (s == QLatin1String("t") || s == QLatin1String("true") || s == QLatin1String("1")) return true;
    return v.toBool();
}

QueryResult runBoundedQuery(const ConnectionProfile &profile, const QString &sql,
                            const Cancellation &cancel, QueryLimits limits, QString *errorOut) {
    if (cancel && cancel->load()) {
        QueryResult cancelled;
        cancelled.cancelled = true;
        if (errorOut) *errorOut = trText(QStringLiteral("操作已取消"));
        return cancelled;
    }
    try {
        auto db = connectDatabase(profile);
        if (!db) {
            QueryResult err;
            err.error = trText(QStringLiteral("无法创建数据库会话"));
            if (errorOut) *errorOut = err.error;
            return err;
        }
        QueryResult res = db->execute(sql, limits, cancel);
        if (res.cancelled && errorOut && res.error.isEmpty())
            *errorOut = trText(QStringLiteral("操作已取消"));
        else if (!res.error.isEmpty() && errorOut)
            *errorOut = res.error;
        return res;
    } catch (const std::exception &e) {
        QueryResult err;
        err.error = CnPgExtDbaRedactText(QString::fromUtf8(e.what()));
        if (errorOut) *errorOut = err.error;
        return err;
    } catch (...) {
        QueryResult err;
        err.error = trText(QStringLiteral("执行 DBA 命令时发生未知错误"));
        if (errorOut) *errorOut = err.error;
        return err;
    }
}

void evaluateParamHealth(CnPgExtDbaParamEntry &entry, DatabaseKind kind) {
    const QString name = entry.name.trimmed().toLower();
    const QString val = entry.setting.trimmed().toLower();
    entry.healthLevel = QStringLiteral("ok");
    entry.healthHint = trText(QStringLiteral("配置正常"));
    if (name == QLatin1String("ivorysql.compatible_mode")) {
        entry.healthLevel = QStringLiteral("info");
        entry.healthHint = (val == QLatin1String("oracle"))
                               ? trText(QStringLiteral("当前处于 Oracle 兼容模式"))
                               : trText(QStringLiteral("当前处于 PostgreSQL 模式"));
    } else if (name == QLatin1String("sql_compatibility") || name == QLatin1String("compatible_mode")) {
        entry.healthLevel = QStringLiteral("info");
        entry.healthHint = trText(QStringLiteral("兼容模式：%1")).arg(entry.setting);
    } else if (name == QLatin1String("max_connections") && entry.setting.toLongLong() > 2000) {
        entry.healthLevel = QStringLiteral("warning");
        entry.healthHint = trText(QStringLiteral("连接数上限偏高，建议配合连接池控制内存开销"));
    } else if (name == QLatin1String("wal_level") && val == QLatin1String("minimal") && kind != DatabaseKind::Doltgres) {
        entry.healthLevel = QStringLiteral("warning");
        entry.healthHint = trText(QStringLiteral("minimal 级别不支持流复制与时间点恢复，建议设置为 replica"));
    } else if (name == QLatin1String("autovacuum") && (val == QLatin1String("off") || val == QLatin1String("false"))) {
        entry.healthLevel = QStringLiteral("warning");
        entry.healthHint = trText(QStringLiteral("已关闭自动清理，易引起表膨胀和事务 ID 回卷风险"));
    } else if (name == QLatin1String("fsync") && (val == QLatin1String("off") || val == QLatin1String("false"))) {
        entry.healthLevel = QStringLiteral("warning");
        entry.healthHint = trText(QStringLiteral("关闭 fsync 存在崩溃数据丢失风险，仅限临时测试环境"));
    } else if (name == QLatin1String("synchronous_commit") && val == QLatin1String("off")) {
        entry.healthLevel = QStringLiteral("info");
        entry.healthHint = trText(QStringLiteral("异步提交可提升吞吐，但故障时可能丢失最近少量事务"));
    } else if (name == QLatin1String("shared_buffers")) {
        entry.healthLevel = QStringLiteral("info");
        entry.healthHint = trText(QStringLiteral("建议按物理内存的 20%~25% 配置并结合监控微调"));
    }
}

QString formatSkewRecommendation(double ratio) {
    if (ratio >= 3.0) return trText(QStringLiteral("严重倾斜，建议重新评估分布键"));
    if (ratio >= 1.5) return trText(QStringLiteral("轻度倾斜，建议关注热点分片"));
    return trText(QStringLiteral("分布均衡"));
}

} // namespace

// 0. Engine Classification, Capabilities, Quoting & Redaction Helpers
namespace {

struct CnPgExtEngineSpec {
    DatabaseKind kind;
    const char *displayName;
    const char *family;
    bool hasCompatMode;
    bool hasTopologyView;
    bool hasReplicationSlots;
    bool hasPreparedXacts;
    bool hasDistributionSkew;
    bool hasWalSendersFunc;
    bool hasDoltVersionControl;
    bool isOpenGaussBased;
    const char *overviewSql;
    const char *compatModeSql;
};

constexpr CnPgExtEngineSpec kCnPgExtEngineSpecs[] = {
    {
        DatabaseKind::HighGo, "HighGo", "standalone-ha",
        true, false, true, true, false, false, false, false,
        "SELECT version() AS server_version, current_database() AS current_db, pg_encoding_to_char(encoding) AS encoding, "
        "COALESCE(current_setting('compatible_mode', true), current_setting('highgo.compatible_mode', true), 'pg') AS compatibility_mode, "
        "'compatible_mode / highgo.compatible_mode' AS mode_source, "
        "CASE WHEN pg_is_in_recovery() THEN 'standby' ELSE 'primary' END AS ha_role, "
        "(SELECT count(*)::text || ' extensions' FROM pg_extension) AS extension_summary FROM pg_database WHERE datname = current_database();",
        "SELECT name, setting, short_desc FROM pg_settings WHERE name IN ('compatible_mode', 'highgo.compatible_mode', 'server_version') ORDER BY name;",
    },
    {
        DatabaseKind::Vastbase, "Vastbase", "gauss-compat",
        true, false, true, true, false, true, false, true,
        "SELECT version() AS server_version, current_database() AS current_db, pg_encoding_to_char(encoding) AS encoding, "
        "COALESCE(datcompatibility::text, (SELECT setting FROM pg_settings WHERE name = 'sql_compatibility' LIMIT 1), 'A') AS compatibility_mode, "
        "'pg_database.datcompatibility / sql_compatibility' AS mode_source, "
        "CASE WHEN pg_is_in_recovery() THEN 'standby' ELSE 'primary' END AS ha_role, "
        "(SELECT count(*)::text || ' extensions' FROM pg_extension) AS extension_summary FROM pg_database WHERE datname = current_database();",
        "SHOW sql_compatibility;",
    },
    {
        DatabaseKind::UxDb, "UXDB", "standalone-ha",
        true, false, true, true, false, false, false, false,
        "SELECT version() AS server_version, current_database() AS current_db, pg_encoding_to_char(encoding) AS encoding, "
        "COALESCE(current_setting('compatible_mode', true), 'pg') AS compatibility_mode, 'pg_settings / pg_extension' AS mode_source, "
        "CASE WHEN pg_is_in_recovery() THEN 'standby' ELSE 'primary' END AS ha_role, "
        "(SELECT count(*)::text || ' extensions' FROM pg_extension) AS extension_summary FROM pg_database WHERE datname = current_database();",
        "SELECT name, setting, short_desc FROM pg_settings WHERE name IN ('compatible_mode', 'search_path', 'server_version', 'max_connections') ORDER BY name;",
    },
    {
        DatabaseKind::IvorySql, "IvorySQL", "standalone-ha",
        true, false, true, true, false, false, false, false,
        "SELECT version() AS server_version, current_database() AS current_db, pg_encoding_to_char(encoding) AS encoding, "
        "COALESCE(current_setting('ivorysql.compatible_mode', true), 'pg') AS compatibility_mode, 'ivorysql.compatible_mode' AS mode_source, "
        "CASE WHEN pg_is_in_recovery() THEN 'standby' ELSE 'primary' END AS ha_role, "
        "(SELECT count(*)::text || ' extensions' FROM pg_extension) AS extension_summary FROM pg_database WHERE datname = current_database();",
        "SHOW ivorysql.compatible_mode;",
    },
    {
        DatabaseKind::Cloudberry, "Cloudberry", "mpp-distributed",
        false, true, true, true, true, false, false, false,
        "SELECT version() AS server_version, current_database() AS current_db, pg_encoding_to_char(encoding) AS encoding, "
        "'MPP (Greenplum/Cloudberry)' AS compatibility_mode, 'gp_segment_configuration' AS mode_source, 'coordinator' AS ha_role, "
        "(SELECT count(*)::text || ' segments' FROM gp_segment_configuration) AS extension_summary FROM pg_database WHERE datname = current_database();",
        "SELECT name, setting, short_desc FROM pg_settings WHERE name IN ('optimizer', 'gp_resource_manager', 'server_version') ORDER BY name;",
    },
    {
        DatabaseKind::OpenTenBase, "OpenTenBase", "mpp-distributed",
        false, true, true, true, true, false, false, false,
        "SELECT version() AS server_version, current_database() AS current_db, pg_encoding_to_char(encoding) AS encoding, "
        "'PGXC (OpenTenBase)' AS compatibility_mode, 'pgxc_node' AS mode_source, "
        "COALESCE((SELECT setting FROM pg_settings WHERE name = 'pgxc_node_name' LIMIT 1), 'coordinator') AS ha_role, "
        "(SELECT count(*)::text || ' nodes' FROM pgxc_node) AS extension_summary FROM pg_database WHERE datname = current_database();",
        "SELECT name, setting, short_desc FROM pg_settings WHERE name IN ('pgxc_node_name', 'enable_distribute_transaction', 'server_version') ORDER BY name;",
    },
    {
        DatabaseKind::Doltgres, "Doltgres", "version-control",
        false, true, false, false, false, false, true, false,
        "SELECT version() AS server_version, current_database() AS current_db, 'UTF8' AS encoding, "
        "COALESCE(active_branch(), 'main') AS compatibility_mode, 'active_branch() / dolt_status' AS mode_source, 'versioned' AS ha_role, "
        "(SELECT count(*)::text || ' dirty tables' FROM dolt_status) AS extension_summary;",
        "SELECT active_branch() AS active_branch, (SELECT count(*) FROM dolt_status) AS dirty_tables;",
    },
};

const CnPgExtEngineSpec *findCnPgExtEngineSpec(DatabaseKind kind) {
    for (const auto &spec : kCnPgExtEngineSpecs) {
        if (spec.kind == kind)
            return &spec;
    }
    return nullptr;
}

} // namespace

bool isCnPgExtDbaEngine(DatabaseKind kind) {
    return findCnPgExtEngineSpec(kind) != nullptr;
}

QString CnPgExtDbaEngineDisplayName(DatabaseKind kind) {
    const auto *spec = findCnPgExtEngineSpec(kind);
    return spec ? QString::fromLatin1(spec->displayName) : QStringLiteral("PostgreSQL");
}

QString CnPgExtDbaEngineFamily(DatabaseKind kind) {
    const auto *spec = findCnPgExtEngineSpec(kind);
    return spec ? QString::fromLatin1(spec->family) : QStringLiteral("standalone-ha");
}

QString CnPgExtDbaDumpBinaryName(DatabaseKind kind) {
    if (kind == DatabaseKind::Vastbase) return QStringLiteral("gs_dump");
    if (kind == DatabaseKind::Cloudberry) return QStringLiteral("gpbackup");
    return QStringLiteral("pg_dump");
}

QString CnPgExtDbaBaseBackupBinaryName(DatabaseKind kind) {
    return (kind == DatabaseKind::Vastbase) ? QStringLiteral("gs_basebackup") : QStringLiteral("pg_basebackup");
}

QString CnPgExtDbaRestoreBinaryName(DatabaseKind kind) {
    if (kind == DatabaseKind::Vastbase) return QStringLiteral("gs_restore");
    if (kind == DatabaseKind::Cloudberry) return QStringLiteral("gprestore");
    return QStringLiteral("pg_restore");
}

QString CnPgExtDbaCliClientBinaryName(DatabaseKind kind) {
    return (kind == DatabaseKind::Vastbase) ? QStringLiteral("vsql") : QStringLiteral("psql");
}

CnPgExtDbaEngineCaps CnPgExtDbaCapabilities(DatabaseKind kind) {
    CnPgExtDbaEngineCaps caps;
    if (const auto *spec = findCnPgExtEngineSpec(kind)) {
        caps.hasCompatMode = spec->hasCompatMode;
        caps.hasTopologyView = spec->hasTopologyView;
        caps.hasReplicationSlots = spec->hasReplicationSlots;
        caps.hasPreparedXacts = spec->hasPreparedXacts;
        caps.hasDistributionSkew = spec->hasDistributionSkew;
        caps.hasWalSendersFunc = spec->hasWalSendersFunc;
        caps.hasDoltVersionControl = spec->hasDoltVersionControl;
        caps.isOpenGaussBased = spec->isOpenGaussBased;
    }
    return caps;
}

QString CnPgExtDbaQuoteIdent(const QString &identifier, const QString &label) {
    ensureValidSingleLine(identifier, label.isEmpty() ? trText(QStringLiteral("标识符")) : label, true);
    QString escaped = identifier.trimmed();
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString CnPgExtDbaQuoteLiteral(const QString &value) {
    if (containsControlChars(value, true))
        throw std::runtime_error(trText(QStringLiteral("字符串参数包含非法控制字符")).toStdString());
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString CnPgExtDbaShellQuote(const QString &raw) {
    if (raw.isEmpty()) return QStringLiteral("''");
    for (int i = 0; i < int(raw.size()); ++i) {
        const QChar ch = raw.at(i);
        const bool ok = ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('-') ||
                        ch == QLatin1Char('.') || ch == QLatin1Char('/') || ch == QLatin1Char(':');
        if (!ok) {
            QString escaped = raw;
            escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
            return QLatin1Char('\'') + escaped + QLatin1Char('\'');
        }
    }
    return raw;
}

QString CnPgExtDbaRedactText(const QString &text) {
    if (text.isEmpty()) return text;
    QString out = text;
    static const QRegularExpression kUriRe(QStringLiteral(
        R"re(([A-Za-z][A-Za-z0-9+.-]*://[^/\s:@]+:)(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)([^@\s]+)(@))re"));
    out.replace(kUriRe, QStringLiteral("\\1<PASSWORD>\\3"));

    static const QRegularExpression kEnvSecretRe(QStringLiteral(
        R"re(\b(PGPASSWORD|VBPASSWORD|GS_PASSWORD|GSPASSWORD|GPBACKUP_PASSWORD|KBPASSWORD|DB_PASSWORD|PASSWORD|password|secret|token|api_key)\s*=\s*(?:'(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)[^']*'|"(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)[^"]*"|(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)[^\s;'"&]+))re"));
    out.replace(kEnvSecretRe, QStringLiteral("\\1=<PASSWORD>"));

    static const QRegularExpression kLongPassEqRe(QStringLiteral(
        R"re((--password=)(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)[^\s'"]+)re"));
    out.replace(kLongPassEqRe, QStringLiteral("\\1<PASSWORD>"));

    static const QRegularExpression kLongPassArgRe(QStringLiteral(
        R"re((--password\s+)(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)[^\s'"]+)re"));
    out.replace(kLongPassArgRe, QStringLiteral("\\1<PASSWORD>"));

    static const QRegularExpression kTokenFlagRe(QStringLiteral(
        R"re((--(?:token|secret|api-key)[=\s]+)(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)[^\s'"]+)re"));
    out.replace(kTokenFlagRe, QStringLiteral("\\1<REDACTED>"));
    return out;
}

// 1. Cluster Nodes, Replication & Compatibility Mode
QString CnPgExtDbaCompatFallbackNote(DatabaseKind kind) {
    if (kind == DatabaseKind::HighGo)
        return trText(QStringLiteral("瀚高 HighGo：支持查看 pg_stat_replication 主备流复制、兼容模式参数及 HA 只读角色。"));
    if (kind == DatabaseKind::Vastbase)
        return trText(QStringLiteral("海量 Vastbase（openGauss 内核）：使用 pg_stat_get_wal_senders() 查看复制通道，并支持 Oracle/MySQL 兼容模式检查。"));
    if (kind == DatabaseKind::UxDb)
        return trText(QStringLiteral("优炫 UXDB：支持版本、主备状态、扩展清单与兼容参数诊断。"));
    if (kind == DatabaseKind::IvorySql)
        return trText(QStringLiteral("IvorySQL：支持查看 ivorysql.compatible_mode（Oracle/PG 双兼容模式）及流复制槽。"));
    if (kind == DatabaseKind::Cloudberry)
        return trText(QStringLiteral("Apache Cloudberry（MPP）：通过 gp_segment_configuration 巡检 Coordinator 与 Segment 节点状态及分布倾斜。"));
    if (kind == DatabaseKind::OpenTenBase)
        return trText(QStringLiteral("OpenTenBase（PGXC 分布式）：通过 pgxc_node 巡检 CN/DN/GTM 拓扑节点与分布键倾斜。"));
    if (kind == DatabaseKind::Doltgres)
        return trText(QStringLiteral("Doltgres（版本控制 PG）：通过 dolt_branches / dolt_status / dolt_log 管理分支与提交，不支持传统流复制槽。"));
    return trText(QStringLiteral("通用 PostgreSQL 兼容诊断视图。"));
}

QString CnPgExtDbaBuildOverviewSql(DatabaseKind kind) {
    if (const auto *spec = findCnPgExtEngineSpec(kind))
        return QString::fromUtf8(spec->overviewSql);
    return QStringLiteral(
        "SELECT version() AS server_version, current_database() AS current_db, pg_encoding_to_char(encoding) AS encoding, "
        "COALESCE(current_setting('compatible_mode', true), 'pg') AS compatibility_mode, 'pg_settings / pg_extension' AS mode_source, "
        "CASE WHEN pg_is_in_recovery() THEN 'standby' ELSE 'primary' END AS ha_role, "
        "(SELECT count(*)::text || ' extensions' FROM pg_extension) AS extension_summary FROM pg_database WHERE datname = current_database();");
}

QString CnPgExtDbaBuildCompatModeSql(DatabaseKind kind) {
    if (const auto *spec = findCnPgExtEngineSpec(kind))
        return QString::fromUtf8(spec->compatModeSql);
    return QStringLiteral("SELECT current_setting('server_version') AS server_version;");
}

QString CnPgExtDbaBuildClusterNodesSql(DatabaseKind kind, int limit) {
    const int n = clampLimit(limit, 1, 500);
    struct ClusterNodesTemplate {
        DatabaseKind kind;
        const char *sql;
    };
    static constexpr ClusterNodesTemplate kTemplates[] = {
        {DatabaseKind::Cloudberry,
         "SELECT dbid::text AS node_id, CASE role WHEN 'p' THEN 'primary' WHEN 'm' THEN 'mirror' ELSE role::text END AS role, "
         "content::text AS content, CASE status WHEN 'u' THEN 'up' WHEN 'd' THEN 'down' ELSE status::text END AS status, "
         "preferred_role::text AS preferred_role, mode::text AS mode, hostname, port, address, 'segment' AS details "
         "FROM gp_segment_configuration ORDER BY content, role LIMIT %1;"},
        {DatabaseKind::OpenTenBase,
         "SELECT node_id::text AS node_id, CASE node_type WHEN 'C' THEN 'CN' WHEN 'D' THEN 'DN' WHEN 'G' THEN 'GTM' ELSE node_type::text END AS role, "
         "node_name AS content, CASE WHEN nodeis_primary THEN 'primary' ELSE 'active' END AS status, "
         "CASE WHEN nodeis_preferred THEN 'preferred' ELSE 'normal' END AS preferred_role, node_cluster_name AS mode, "
         "node_host AS hostname, node_port AS port, node_host || ':' || node_port::text AS address, node_name AS details "
         "FROM pgxc_node ORDER BY node_type, node_name LIMIT %1;"},
        {DatabaseKind::Doltgres,
         "SELECT hash AS node_id, 'branch' AS role, name AS content, CASE WHEN name = active_branch() THEN 'active' ELSE 'branch' END AS status, "
         "latest_committer AS preferred_role, latest_commit_date::text AS mode, '' AS hostname, 0 AS port, "
         "latest_committer_email AS address, latest_commit_message AS details FROM dolt_branches ORDER BY name LIMIT %1;"},
        {DatabaseKind::Vastbase,
         "SELECT pid::text AS node_id, 'standby' AS role, COALESCE(application_name, '') AS content, COALESCE(state, '') AS status, "
         "COALESCE(sync_state, '') AS preferred_role, 'wal_sender' AS mode, COALESCE(client_addr::text, '') AS hostname, "
         "COALESCE(client_port, 0) AS port, COALESCE(client_addr::text, '') AS address, COALESCE(sync_state, '') AS details "
         "FROM pg_stat_get_wal_senders() LIMIT %1;"},
    };
    for (const auto &entry : kTemplates) {
        if (entry.kind == kind)
            return QString::fromUtf8(entry.sql).arg(n);
    }
    return QStringLiteral(
        "SELECT pid::text AS node_id, 'standby' AS role, COALESCE(application_name, '') AS content, COALESCE(state, '') AS status, "
        "COALESCE(sync_state, '') AS preferred_role, 'streaming' AS mode, COALESCE(client_addr::text, '') AS hostname, "
        "COALESCE(client_port, 0) AS port, COALESCE(client_addr::text, '') AS address, COALESCE(replay_lsn::text, '') AS details "
        "FROM pg_stat_replication ORDER BY pid LIMIT %1;").arg(n);
}

QString CnPgExtDbaBuildReplicationSql(DatabaseKind kind, int limit) {
    const int n = clampLimit(limit, 1, 500);
    if (kind == DatabaseKind::Doltgres)
        return QStringLiteral("SELECT 0 AS pid, '' AS application_name, '' AS client_addr, 'UNSUPPORTED' AS state, 'N/A' AS sync_state, '' AS write_lag, '' AS flush_lag, '' AS replay_lag, '' AS sent_lsn, '' AS replay_lsn, 'dolt_branches' AS source_view LIMIT 0;");
    if (kind == DatabaseKind::Vastbase)
        return QStringLiteral(
            "SELECT pid, COALESCE(application_name, '') AS application_name, COALESCE(client_addr::text, '') AS client_addr, "
            "COALESCE(state, '') AS state, COALESCE(sync_state, '') AS sync_state, '' AS write_lag, '' AS flush_lag, '' AS replay_lag, "
            "COALESCE(sender_sent_location::text, '') AS sent_lsn, COALESCE(receiver_replay_location::text, '') AS replay_lsn, "
            "'pg_stat_get_wal_senders' AS source_view FROM pg_stat_get_wal_senders() LIMIT %1;").arg(n);
    return QStringLiteral(
        "SELECT pid, COALESCE(application_name, '') AS application_name, COALESCE(client_addr::text, '') AS client_addr, "
        "COALESCE(state, '') AS state, COALESCE(sync_state, '') AS sync_state, COALESCE(write_lag::text, '') AS write_lag, "
        "COALESCE(flush_lag::text, '') AS flush_lag, COALESCE(replay_lag::text, '') AS replay_lag, "
        "COALESCE(sent_lsn::text, '') AS sent_lsn, COALESCE(replay_lsn::text, '') AS replay_lsn, "
        "'pg_stat_replication' AS source_view FROM pg_stat_replication ORDER BY pid LIMIT %1;").arg(n);
}

QString CnPgExtDbaBuildReplicationSlotsSql(DatabaseKind kind, int limit) {
    const int n = clampLimit(limit, 1, 500);
    if (kind == DatabaseKind::Doltgres)
        return QStringLiteral("SELECT '' AS slot_name, 'UNSUPPORTED' AS slot_type, '' AS database, false AS active, 0 AS active_pid, '' AS restart_lsn, '' AS confirmed_flush_lsn LIMIT 0;");
    return QStringLiteral(
        "SELECT slot_name, slot_type, COALESCE(database, '') AS database, active, COALESCE(active_pid, 0) AS active_pid, "
        "COALESCE(restart_lsn::text, '') AS restart_lsn, COALESCE(confirmed_flush_lsn::text, '') AS confirmed_flush_lsn "
        "FROM pg_replication_slots ORDER BY slot_name LIMIT %1;").arg(n);
}

QString CnPgExtDbaBuildExtensionsSql(DatabaseKind kind, int limit) {
    const int n = clampLimit(limit, 1, 500);
    if (kind == DatabaseKind::Doltgres)
        return QStringLiteral("SELECT 'dolt' AS extname, version() AS extversion, 'dolt' AS schema_name LIMIT %1;").arg(n);
    return QStringLiteral("SELECT e.extname, e.extversion, n.nspname AS schema_name FROM pg_extension e LEFT JOIN pg_namespace n ON n.oid = e.extnamespace ORDER BY e.extname LIMIT %1;").arg(n);
}

QString CnPgExtDbaBuildDoltStatusSql(int limit) {
    return QStringLiteral("SELECT table_name, staged, status FROM dolt_status ORDER BY table_name LIMIT %1;").arg(clampLimit(limit, 1, 500));
}

QString CnPgExtDbaBuildDoltLogSql(int limit) {
    return QStringLiteral("SELECT commit_hash, committer, email, date::text AS commit_date, message FROM dolt_log ORDER BY date DESC LIMIT %1;").arg(clampLimit(limit, 1, 200));
}

CnPgExtDbaOverviewInfo CnPgExtDbaParseOverview(const QueryResult &result, DatabaseKind kind) {
    CnPgExtDbaOverviewInfo info;
    info.engineName = CnPgExtDbaEngineDisplayName(kind);
    info.note = CnPgExtDbaCompatFallbackNote(kind);
    if (result.rows.isEmpty()) return info;
    const auto &row = result.rows.at(0);
    info.version = strCell(row, colIdx(result, "server_version", "version"));
    info.currentDatabase = strCell(row, colIdx(result, "current_db", "current_database"));
    info.encoding = strCell(row, colIdx(result, "encoding"));
    info.compatibilityMode = strCell(row, colIdx(result, "compatibility_mode", "active_branch"));
    info.modeSource = strCell(row, colIdx(result, "mode_source"));
    info.haRole = strCell(row, colIdx(result, "ha_role"));
    info.extensionSummary = strCell(row, colIdx(result, "extension_summary"));
    return info;
}

QVector<CnPgExtDbaClusterNode> CnPgExtDbaParseClusterNodes(const QueryResult &result, DatabaseKind kind) {
    Q_UNUSED(kind);
    QVector<CnPgExtDbaClusterNode> nodes;
    const int idC = colIdx(result, "node_id", "dbid", "hash"), roleC = colIdx(result, "role", "node_type");
    const int cntC = colIdx(result, "content", "node_name", "name"), stC = colIdx(result, "status");
    const int prefC = colIdx(result, "preferred_role", "latest_committer"), modeC = colIdx(result, "mode", "node_cluster_name");
    const int hostC = colIdx(result, "hostname", "node_host"), portC = colIdx(result, "port", "node_port");
    const int addrC = colIdx(result, "address"), detC = colIdx(result, "details", "latest_commit_message");
    nodes.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &r = result.rows.at(i);
        nodes.append(CnPgExtDbaClusterNode{strCell(r, idC), strCell(r, roleC), strCell(r, cntC), strCell(r, stC),
                                           strCell(r, prefC), strCell(r, modeC), strCell(r, hostC), int(i64Cell(r, portC)),
                                           strCell(r, addrC), strCell(r, detC)});
    }
    return nodes;
}

QVector<CnPgExtDbaReplicationEntry> CnPgExtDbaParseReplication(const QueryResult &result) {
    QVector<CnPgExtDbaReplicationEntry> items;
    const int pidC = colIdx(result, "pid"), appC = colIdx(result, "application_name"), addrC = colIdx(result, "client_addr");
    const int stC = colIdx(result, "state"), syncC = colIdx(result, "sync_state"), wC = colIdx(result, "write_lag");
    const int fC = colIdx(result, "flush_lag"), rlC = colIdx(result, "replay_lag"), sL = colIdx(result, "sent_lsn");
    const int rL = colIdx(result, "replay_lsn"), srcC = colIdx(result, "source_view");
    items.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &r = result.rows.at(i);
        items.append(CnPgExtDbaReplicationEntry{i64Cell(r, pidC), strCell(r, appC), strCell(r, addrC), strCell(r, stC),
                                                strCell(r, syncC), strCell(r, wC), strCell(r, fC), strCell(r, rlC),
                                                strCell(r, sL), strCell(r, rL), strCell(r, srcC)});
    }
    return items;
}

QVector<CnPgExtDbaReplicationSlot> CnPgExtDbaParseReplicationSlots(const QueryResult &result) {
    QVector<CnPgExtDbaReplicationSlot> items;
    const int nC = colIdx(result, "slot_name"), tC = colIdx(result, "slot_type"), dbC = colIdx(result, "database");
    const int aC = colIdx(result, "active"), pC = colIdx(result, "active_pid"), rC = colIdx(result, "restart_lsn");
    const int cC = colIdx(result, "confirmed_flush_lsn");
    items.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &r = result.rows.at(i);
        items.append(CnPgExtDbaReplicationSlot{strCell(r, nC), strCell(r, tC), strCell(r, dbC),
                                               boolCell(r, aC), i64Cell(r, pC), strCell(r, rC), strCell(r, cC)});
    }
    return items;
}

QVector<CnPgExtDbaDoltLogEntry> CnPgExtDbaParseDoltLog(const QueryResult &result) {
    QVector<CnPgExtDbaDoltLogEntry> items;
    const int hC = colIdx(result, "commit_hash"), aC = colIdx(result, "committer"), eC = colIdx(result, "email");
    const int dC = colIdx(result, "commit_date", "date"), mC = colIdx(result, "message");
    items.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &r = result.rows.at(i);
        items.append(CnPgExtDbaDoltLogEntry{strCell(r, hC), strCell(r, aC), strCell(r, eC), strCell(r, dC), strCell(r, mC)});
    }
    return items;
}

// 2. Tablespaces, Distribution Skew, Bloat & Doltgres Branches
QString CnPgExtDbaBuildTablespacesSql(DatabaseKind kind, int limit) {
    Q_UNUSED(kind);
    return QStringLiteral(
        "SELECT spcname AS name, pg_get_userbyid(spcowner) AS owner, COALESCE(pg_tablespace_location(oid), '') AS location, "
        "pg_tablespace_size(oid) AS size_bytes, pg_size_pretty(pg_tablespace_size(oid)) AS size_pretty "
        "FROM pg_tablespace ORDER BY size_bytes DESC LIMIT %1;").arg(clampLimit(limit, 1, 500));
}

QString CnPgExtDbaBuildDatabaseSizesSql(DatabaseKind kind, int limit) {
    Q_UNUSED(kind);
    return QStringLiteral(
        "SELECT datname AS name, pg_get_userbyid(datdba) AS owner, pg_encoding_to_char(encoding) AS encoding, "
        "pg_database_size(oid) AS size_bytes, pg_size_pretty(pg_database_size(oid)) AS size_pretty "
        "FROM pg_database WHERE datallowconn ORDER BY size_bytes DESC LIMIT %1;").arg(clampLimit(limit, 1, 500));
}

QString CnPgExtDbaBuildDistributionSkewSql(DatabaseKind kind, const QString &schemaName,
                                           const QString &tableName, int limit) {
    const int n = clampLimit(limit, 1, 500);
    const bool hasTable = !tableName.trimmed().isEmpty();
    if (kind == DatabaseKind::Cloudberry || kind == DatabaseKind::OpenTenBase) {
        if (hasTable) {
            const QString col = (kind == DatabaseKind::Cloudberry) ? QStringLiteral("gp_segment_id") : QStringLiteral("xc_node_id");
            const QString fq = qualifiedTableName(schemaName, tableName);
            const QString sLit = CnPgExtDbaQuoteLiteral(schemaName.trimmed().isEmpty() ? QStringLiteral("public") : schemaName.trimmed());
            const QString tLit = CnPgExtDbaQuoteLiteral(tableName.trimmed());
            return QStringLiteral(
                "WITH seg AS (SELECT %1, count(*)::bigint AS cnt FROM %2 GROUP BY %1) "
                "SELECT %3 AS schema_name, %4 AS table_name, count(*)::int AS node_count, COALESCE(max(cnt), 0) AS max_rows, "
                "COALESCE(min(cnt), 0) AS min_rows, COALESCE(round(avg(cnt), 2), 0) AS avg_rows, "
                "CASE WHEN COALESCE(avg(cnt), 0) > 0 THEN round((max(cnt)::numeric / avg(cnt)::numeric), 2) ELSE 0 END AS skew_ratio FROM seg;")
                .arg(col, fq, sLit, tLit);
        }
        if (kind == DatabaseKind::Cloudberry)
            return QStringLiteral("SELECT skcnamespace AS schema_name, skcrelname AS table_name, 0 AS node_count, 0 AS max_rows, 0 AS min_rows, 0 AS avg_rows, round(skccoeff::numeric, 2) AS skew_ratio FROM gp_toolkit.gp_skew_coefficients ORDER BY skccoeff DESC LIMIT %1;").arg(n);
        return QStringLiteral("SELECT n.nspname AS schema_name, c.relname AS table_name, 0 AS node_count, 0 AS max_rows, 0 AS min_rows, 0 AS avg_rows, CASE WHEN pc.pclocatortype IN ('H','R') THEN 1.0 ELSE 0.0 END AS skew_ratio FROM pgxc_class pc JOIN pg_class c ON c.oid = pc.pcrelid JOIN pg_namespace n ON n.oid = c.relnamespace ORDER BY n.nspname, c.relname LIMIT %1;").arg(n);
    }
    return QStringLiteral("SELECT '' AS schema_name, '' AS table_name, 0 AS node_count, 0 AS max_rows, 0 AS min_rows, 0 AS avg_rows, 0.0 AS skew_ratio LIMIT 0;");
}

QString CnPgExtDbaBuildBloatCheckSql(DatabaseKind kind, qint64 minDeadTuples, const QString &schemaFilter, int limit) {
    Q_UNUSED(kind);
    QString where = QStringLiteral("WHERE n_dead_tup >= %1").arg(std::max<qint64>(0, minDeadTuples));
    if (!schemaFilter.trimmed().isEmpty())
        where += QStringLiteral(" AND schemaname = %1").arg(CnPgExtDbaQuoteLiteral(schemaFilter.trimmed()));
    return QStringLiteral(
        "SELECT schemaname AS schema_name, relname AS table_name, n_live_tup AS live_tuples, n_dead_tup AS dead_tuples, "
        "CASE WHEN (n_live_tup + n_dead_tup) > 0 THEN round(100.0 * n_dead_tup / (n_live_tup + n_dead_tup), 2) ELSE 0 END AS dead_ratio_pct, "
        "pg_total_relation_size(relid) AS total_size_bytes, COALESCE(last_vacuum::text, last_autovacuum::text, '') AS last_vacuum, "
        "COALESCE(last_analyze::text, last_autoanalyze::text, '') AS last_analyze FROM pg_stat_user_tables %1 ORDER BY n_dead_tup DESC LIMIT %2;")
        .arg(where).arg(clampLimit(limit, 1, 500));
}

QString CnPgExtDbaBuildDoltBranchSql(CnPgExtDbaDoltAction action, const QString &branchName,
                                     const QString &fromRef, const QString &message) {
    switch (action) {
    case CnPgExtDbaDoltAction::BranchCreate:
        ensureValidSingleLine(branchName, trText(QStringLiteral("分支名")));
        if (fromRef.trimmed().isEmpty())
            return QStringLiteral("SELECT dolt_branch(%1);").arg(CnPgExtDbaQuoteLiteral(branchName.trimmed()));
        ensureValidSingleLine(fromRef, trText(QStringLiteral("基准分支或提交")));
        return QStringLiteral("SELECT dolt_branch(%1, %2);").arg(CnPgExtDbaQuoteLiteral(branchName.trimmed()), CnPgExtDbaQuoteLiteral(fromRef.trimmed()));
    case CnPgExtDbaDoltAction::BranchCheckout:
        ensureValidSingleLine(branchName, trText(QStringLiteral("分支名")));
        return QStringLiteral("SELECT dolt_checkout(%1);").arg(CnPgExtDbaQuoteLiteral(branchName.trimmed()));
    case CnPgExtDbaDoltAction::BranchMerge:
        ensureValidSingleLine(branchName, trText(QStringLiteral("待合并分支名")));
        return QStringLiteral("SELECT dolt_merge(%1);").arg(CnPgExtDbaQuoteLiteral(branchName.trimmed()));
    case CnPgExtDbaDoltAction::BranchDelete:
        ensureValidSingleLine(branchName, trText(QStringLiteral("待删除分支名")));
        return QStringLiteral("SELECT dolt_branch('-D', %1);").arg(CnPgExtDbaQuoteLiteral(branchName.trimmed()));
    case CnPgExtDbaDoltAction::DiffSummary: {
        const QString lhs = fromRef.trimmed().isEmpty() ? QStringLiteral("main") : fromRef.trimmed();
        ensureValidSingleLine(lhs, trText(QStringLiteral("对比源分支")));
        ensureValidSingleLine(branchName, trText(QStringLiteral("对比目标分支")));
        return QStringLiteral("SELECT * FROM dolt_diff_summary(%1, %2);").arg(CnPgExtDbaQuoteLiteral(lhs), CnPgExtDbaQuoteLiteral(branchName.trimmed()));
    }
    case CnPgExtDbaDoltAction::CommitAll: {
        const QString msg = message.trimmed().isEmpty() ? QStringLiteral("chore: snapshot commit") : message.trimmed();
        ensureValidSingleLine(msg, trText(QStringLiteral("提交说明")));
        return QStringLiteral("CALL dolt_commit('-Am', %1);").arg(CnPgExtDbaQuoteLiteral(msg));
    }
    }
    return {};
}

QVector<CnPgExtDbaTablespaceInfo> CnPgExtDbaParseTablespaces(const QueryResult &result) {
    QVector<CnPgExtDbaTablespaceInfo> items;
    const int nC = colIdx(result, "name", "spcname"), oC = colIdx(result, "owner"), lC = colIdx(result, "location");
    const int sC = colIdx(result, "size_bytes"), pC = colIdx(result, "size_pretty");
    items.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &r = result.rows.at(i);
        items.append(CnPgExtDbaTablespaceInfo{strCell(r, nC), strCell(r, oC), strCell(r, lC), i64Cell(r, sC), strCell(r, pC)});
    }
    return items;
}

QVector<CnPgExtDbaDatabaseSizeInfo> CnPgExtDbaParseDatabaseSizes(const QueryResult &result) {
    QVector<CnPgExtDbaDatabaseSizeInfo> items;
    const int nC = colIdx(result, "name", "datname"), oC = colIdx(result, "owner"), eC = colIdx(result, "encoding");
    const int sC = colIdx(result, "size_bytes"), pC = colIdx(result, "size_pretty");
    items.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &r = result.rows.at(i);
        items.append(CnPgExtDbaDatabaseSizeInfo{strCell(r, nC), strCell(r, oC), strCell(r, eC), i64Cell(r, sC), strCell(r, pC)});
    }
    return items;
}

QVector<CnPgExtDbaSkewInfo> CnPgExtDbaParseSkewRows(const QueryResult &result) {
    QVector<CnPgExtDbaSkewInfo> items;
    const int sC = colIdx(result, "schema_name"), tC = colIdx(result, "table_name"), nC = colIdx(result, "node_count");
    const int mxC = colIdx(result, "max_rows"), mnC = colIdx(result, "min_rows"), aC = colIdx(result, "avg_rows"), rC = colIdx(result, "skew_ratio");
    items.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &r = result.rows.at(i);
        const double ratio = dblCell(r, rC);
        items.append(CnPgExtDbaSkewInfo{strCell(r, sC), strCell(r, tC), int(i64Cell(r, nC)), i64Cell(r, mxC),
                                        i64Cell(r, mnC), dblCell(r, aC), ratio, formatSkewRecommendation(ratio)});
    }
    return items;
}

QVector<CnPgExtDbaBloatEntry> CnPgExtDbaParseBloatRows(const QueryResult &result) {
    QVector<CnPgExtDbaBloatEntry> items;
    const int sC = colIdx(result, "schema_name", "schemaname"), tC = colIdx(result, "table_name", "relname");
    const int lC = colIdx(result, "live_tuples", "n_live_tup"), dC = colIdx(result, "dead_tuples", "n_dead_tup");
    const int pC = colIdx(result, "dead_ratio_pct"), szC = colIdx(result, "total_size_bytes");
    const int vC = colIdx(result, "last_vacuum"), aC = colIdx(result, "last_analyze");
    items.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &r = result.rows.at(i);
        const double pct = dblCell(r, pC);
        const QString act = (pct >= 30.0) ? trText(QStringLiteral("建议 VACUUM FULL 或 pg_repack"))
                          : (pct >= 10.0) ? trText(QStringLiteral("建议 VACUUM (ANALYZE, VERBOSE)"))
                                          : trText(QStringLiteral("状态健康"));
        items.append(CnPgExtDbaBloatEntry{strCell(r, sC), strCell(r, tC), i64Cell(r, lC), i64Cell(r, dC),
                                          pct, i64Cell(r, szC), strCell(r, vC), strCell(r, aC), act});
    }
    return items;
}

// 3. Sessions, Lock Waits, Prepared Transactions & Safe Backend Control
QString CnPgExtDbaBuildSessionsSql(DatabaseKind kind, bool activeOnly, int limit) {
    const QString filter = activeOnly ? QStringLiteral("WHERE state IS NOT NULL AND state <> 'idle' ") : QString();
    if (usesGaussCatalog(kind)) {
        return QStringLiteral(
            "SELECT pid, COALESCE(usename, '') AS usename, COALESCE(datname, '') AS datname, COALESCE(application_name, '') AS application_name, "
            "COALESCE(client_addr::text, '') AS client_addr, COALESCE(state, '') AS state, "
            "CASE WHEN waiting THEN 'Lock' ELSE '' END AS wait_event_type, "
            "CASE WHEN waiting THEN 'waiting' ELSE '' END AS wait_event, "
            "COALESCE(round((extract(epoch FROM (clock_timestamp() - query_start)) * 1000)::numeric, 2), 0) AS duration_ms, "
            "COALESCE(query, '') AS query FROM pg_stat_activity %1ORDER BY duration_ms DESC LIMIT %2;")
            .arg(filter).arg(clampLimit(limit, 1, 500));
    }
    return QStringLiteral(
        "SELECT pid, COALESCE(usename, '') AS usename, COALESCE(datname, '') AS datname, COALESCE(application_name, '') AS application_name, "
        "COALESCE(client_addr::text, '') AS client_addr, COALESCE(state, '') AS state, COALESCE(wait_event_type, '') AS wait_event_type, "
        "COALESCE(wait_event, '') AS wait_event, COALESCE(round((extract(epoch FROM (clock_timestamp() - query_start)) * 1000)::numeric, 2), 0) AS duration_ms, "
        "COALESCE(query, '') AS query FROM pg_stat_activity %1ORDER BY duration_ms DESC LIMIT %2;")
        .arg(filter).arg(clampLimit(limit, 1, 500));
}

QString CnPgExtDbaBuildLockWaitsSql(DatabaseKind kind, int limit) {
    const int n = clampLimit(limit, 1, 500);
    if (kind == DatabaseKind::Vastbase)
        return QStringLiteral(
            "SELECT bl.pid AS blocked_pid, COALESCE(ba.usename, '') AS blocked_user, kl.pid::text AS blocking_pids, "
            "CASE WHEN ba.waiting THEN 'Lock' ELSE COALESCE(bl.locktype, 'Lock') END AS wait_event_type, COALESCE(bl.mode, '') AS wait_event, "
            "COALESCE(round((extract(epoch FROM (clock_timestamp() - ba.query_start)) * 1000)::numeric, 2), 0) AS duration_ms, "
            "COALESCE(ba.query, '') AS blocked_query, COALESCE(ka.query, '') AS blocking_query "
            "FROM pg_locks bl JOIN pg_stat_activity ba ON ba.pid = bl.pid "
            "JOIN pg_locks kl ON kl.locktype = bl.locktype AND kl.database IS NOT DISTINCT FROM bl.database "
            "  AND kl.relation IS NOT DISTINCT FROM bl.relation AND kl.pid <> bl.pid AND kl.granted "
            "JOIN pg_stat_activity ka ON ka.pid = kl.pid WHERE NOT bl.granted ORDER BY duration_ms DESC LIMIT %1;").arg(n);
    return QStringLiteral(
        "SELECT a.pid AS blocked_pid, COALESCE(a.usename, '') AS blocked_user, array_to_string(pg_blocking_pids(a.pid), ',') AS blocking_pids, "
        "COALESCE(a.wait_event_type, '') AS wait_event_type, COALESCE(a.wait_event, '') AS wait_event, "
        "COALESCE(round((extract(epoch FROM (clock_timestamp() - a.query_start)) * 1000)::numeric, 2), 0) AS duration_ms, "
        "COALESCE(a.query, '') AS blocked_query, '' AS blocking_query FROM pg_stat_activity a "
        "WHERE cardinality(pg_blocking_pids(a.pid)) > 0 ORDER BY duration_ms DESC LIMIT %1;").arg(n);
}

QString CnPgExtDbaBuildPreparedXactsSql(DatabaseKind kind, int limit) {
    const int n = clampLimit(limit, 1, 500);
    if (kind == DatabaseKind::Doltgres)
        return QStringLiteral("SELECT '' AS transaction_id, 'UNSUPPORTED' AS gid, '' AS prepared_at, '' AS owner, '' AS database LIMIT 0;");
    return QStringLiteral("SELECT transaction::text AS transaction_id, gid, prepared::text AS prepared_at, owner, database FROM pg_prepared_xacts ORDER BY prepared LIMIT %1;").arg(n);
}

QString CnPgExtDbaBuildCancelBackendSql(qint64 pid) {
    ensureValidPid(pid);
    return QStringLiteral("SELECT pg_cancel_backend(%1);").arg(pid);
}

QString CnPgExtDbaBuildTerminateBackendSql(qint64 pid) {
    ensureValidPid(pid);
    return QStringLiteral("SELECT pg_terminate_backend(%1);").arg(pid);
}

QVector<CnPgExtDbaSessionEntry> CnPgExtDbaParseSessions(const QueryResult &result) {
    QVector<CnPgExtDbaSessionEntry> items;
    const int pC = colIdx(result, "pid"), uC = colIdx(result, "usename", "user_name"), dC = colIdx(result, "datname", "database");
    const int aC = colIdx(result, "application_name"), addrC = colIdx(result, "client_addr"), stC = colIdx(result, "state");
    const int wtC = colIdx(result, "wait_event_type"), wC = colIdx(result, "wait_event"), durC = colIdx(result, "duration_ms"), qC = colIdx(result, "query");
    items.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &r = result.rows.at(i);
        items.append(CnPgExtDbaSessionEntry{i64Cell(r, pC), strCell(r, uC), strCell(r, dC), strCell(r, aC), strCell(r, addrC),
                                            strCell(r, stC), strCell(r, wtC), strCell(r, wC), dblCell(r, durC),
                                            CnPgExtDbaRedactText(strCell(r, qC))});
    }
    return items;
}

QVector<CnPgExtDbaLockWaitEntry> CnPgExtDbaParseLockWaits(const QueryResult &result) {
    QVector<CnPgExtDbaLockWaitEntry> items;
    const int bpC = colIdx(result, "blocked_pid"), buC = colIdx(result, "blocked_user"), kpC = colIdx(result, "blocking_pids", "blocking_pid");
    const int wtC = colIdx(result, "wait_event_type"), wC = colIdx(result, "wait_event"), durC = colIdx(result, "duration_ms");
    const int bqC = colIdx(result, "blocked_query"), kqC = colIdx(result, "blocking_query");
    items.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &r = result.rows.at(i);
        items.append(CnPgExtDbaLockWaitEntry{i64Cell(r, bpC), strCell(r, buC), strCell(r, kpC), strCell(r, wtC), strCell(r, wC),
                                             dblCell(r, durC), CnPgExtDbaRedactText(strCell(r, bqC)), CnPgExtDbaRedactText(strCell(r, kqC))});
    }
    return items;
}

QVector<CnPgExtDbaPreparedXactEntry> CnPgExtDbaParsePreparedXacts(const QueryResult &result) {
    QVector<CnPgExtDbaPreparedXactEntry> items;
    const int tC = colIdx(result, "transaction_id", "transaction"), gC = colIdx(result, "gid");
    const int pC = colIdx(result, "prepared_at", "prepared"), oC = colIdx(result, "owner"), dC = colIdx(result, "database");
    items.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &r = result.rows.at(i);
        items.append(CnPgExtDbaPreparedXactEntry{strCell(r, tC), strCell(r, gC), strCell(r, pC), strCell(r, oC), strCell(r, dC)});
    }
    return items;
}

// 4. Maintenance, Parameters & Redacted Backup CLI Wizard
QString CnPgExtDbaBuildMaintenanceSql(DatabaseKind kind, CnPgExtDbaMaintenanceAction action,
                                      const QString &schemaName, const QString &tableName, const QString &commitMessage) {
    switch (action) {
    case CnPgExtDbaMaintenanceAction::VacuumAnalyzeVerbose:
        return tableName.trimmed().isEmpty() ? QStringLiteral("VACUUM (ANALYZE, VERBOSE);")
                                             : QStringLiteral("VACUUM (ANALYZE, VERBOSE) %1;").arg(qualifiedTableName(schemaName, tableName));
    case CnPgExtDbaMaintenanceAction::VacuumFull:
        return tableName.trimmed().isEmpty() ? QStringLiteral("VACUUM (FULL, ANALYZE);")
                                             : QStringLiteral("VACUUM (FULL, ANALYZE) %1;").arg(qualifiedTableName(schemaName, tableName));
    case CnPgExtDbaMaintenanceAction::Analyze:
        return tableName.trimmed().isEmpty() ? QStringLiteral("ANALYZE;")
                                             : QStringLiteral("ANALYZE %1;").arg(qualifiedTableName(schemaName, tableName));
    case CnPgExtDbaMaintenanceAction::ReindexTable:
        return QStringLiteral("REINDEX TABLE %1;").arg(qualifiedTableName(schemaName, tableName));
    case CnPgExtDbaMaintenanceAction::ReindexDatabase:
        return tableName.trimmed().isEmpty() ? QStringLiteral("REINDEX DATABASE CURRENT_DATABASE();")
                                             : QStringLiteral("REINDEX DATABASE %1;").arg(CnPgExtDbaQuoteIdent(tableName.trimmed(), trText(QStringLiteral("数据库名"))));
    case CnPgExtDbaMaintenanceAction::Checkpoint:
        return QStringLiteral("CHECKPOINT;");
    case CnPgExtDbaMaintenanceAction::ResetStatStatements:
        return QStringLiteral("SELECT pg_stat_statements_reset();");
    case CnPgExtDbaMaintenanceAction::DoltCommit:
        if (kind != DatabaseKind::Doltgres)
            throw std::runtime_error(trText(QStringLiteral("仅 Doltgres 支持 CALL dolt_commit(...) 版本提交")).toStdString());
        return CnPgExtDbaBuildDoltBranchSql(CnPgExtDbaDoltAction::CommitAll, {}, {}, commitMessage);
    }
    return {};
}

QString CnPgExtDbaBuildKeyParamsSql(DatabaseKind kind, int limit) {
    QStringList names = QStringList{
        QStringLiteral("'max_connections'"), QStringLiteral("'shared_buffers'"), QStringLiteral("'work_mem'"),
        QStringLiteral("'maintenance_work_mem'"), QStringLiteral("'wal_level'"), QStringLiteral("'max_wal_senders'"),
        QStringLiteral("'synchronous_commit'"), QStringLiteral("'autovacuum'"), QStringLiteral("'fsync'"),
        QStringLiteral("'statement_timeout'"), QStringLiteral("'lock_timeout'")
    };
    if (kind == DatabaseKind::IvorySql) names.append(QStringLiteral("'ivorysql.compatible_mode'"));
    else if (kind == DatabaseKind::Vastbase) { names.append(QStringLiteral("'sql_compatibility'")); names.append(QStringLiteral("'enable_thread_pool'")); }
    else if (kind == DatabaseKind::HighGo || kind == DatabaseKind::UxDb) names.append(QStringLiteral("'compatible_mode'"));
    else if (kind == DatabaseKind::Cloudberry) { names.append(QStringLiteral("'optimizer'")); names.append(QStringLiteral("'gp_resource_manager'")); }
    else if (kind == DatabaseKind::OpenTenBase) { names.append(QStringLiteral("'pgxc_node_name'")); names.append(QStringLiteral("'enable_distribute_transaction'")); }
    return QStringLiteral("SELECT name, setting, COALESCE(unit, '') AS unit, COALESCE(source, '') AS source, COALESCE(category, '') AS category FROM pg_settings WHERE name IN (%1) ORDER BY category, name LIMIT %2;")
        .arg(names.join(QStringLiteral(", "))).arg(clampLimit(limit, 1, 300));
}

QVector<CnPgExtDbaParamEntry> CnPgExtDbaParseParams(const QueryResult &result, DatabaseKind kind) {
    QVector<CnPgExtDbaParamEntry> items;
    const int nC = colIdx(result, "name"), sC = colIdx(result, "setting"), uC = colIdx(result, "unit");
    const int srcC = colIdx(result, "source"), cC = colIdx(result, "category");
    items.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &r = result.rows.at(i);
        CnPgExtDbaParamEntry p{strCell(r, nC), strCell(r, sC), strCell(r, uC), strCell(r, srcC), strCell(r, cC), {}, {}};
        evaluateParamHealth(p, kind);
        items.append(p);
    }
    return items;
}

QString CnPgExtDbaBuildBackupCommand(const CnPgExtDbaBackupOptions &opt) {
    ensureValidSingleLine(opt.host, trText(QStringLiteral("主机地址")));
    ensureValidPort(opt.port);
    ensureValidSingleLine(opt.user, trText(QStringLiteral("用户名")));
    ensureValidSingleLine(opt.database, trText(QStringLiteral("数据库名")));
    ensureValidSingleLine(opt.outputPath, trText(QStringLiteral("备份路径")));

    CnPgExtDbaBackupTool tool = opt.tool;
    if (tool == CnPgExtDbaBackupTool::Auto)
        tool = (opt.kind == DatabaseKind::Vastbase) ? CnPgExtDbaBackupTool::GsDump
             : (opt.kind == DatabaseKind::Cloudberry) ? CnPgExtDbaBackupTool::GpBackup
                                                      : CnPgExtDbaBackupTool::PgDump;

    QStringList parts;
    if (tool == CnPgExtDbaBackupTool::PgBaseBackup) {
        const QString wal = opt.walMethod.trimmed().isEmpty() ? QStringLiteral("stream") : opt.walMethod.trimmed();
        parts = QStringList{CnPgExtDbaBaseBackupBinaryName(opt.kind), QStringLiteral("-h"), CnPgExtDbaShellQuote(opt.host.trimmed()),
                            QStringLiteral("-p"), QString::number(opt.port), QStringLiteral("-U"), CnPgExtDbaShellQuote(opt.user.trimmed()),
                            QStringLiteral("-D"), CnPgExtDbaShellQuote(opt.outputPath.trimmed()), QStringLiteral("-X"), CnPgExtDbaShellQuote(wal),
                            QStringLiteral("-P"), QStringLiteral("-W")};
        if (opt.format == CnPgExtDbaDumpFormat::Tar) { parts.append(QStringLiteral("-Ft")); parts.append(QStringLiteral("-z")); }
        else parts.append(QStringLiteral("-Fp"));
    } else if (tool == CnPgExtDbaBackupTool::GpBackup) {
        parts = QStringList{QStringLiteral("gpbackup"), QStringLiteral("--dbname"), CnPgExtDbaShellQuote(opt.database.trimmed()),
                            QStringLiteral("--backup-dir"), CnPgExtDbaShellQuote(opt.outputPath.trimmed())};
        if (!opt.schema.trimmed().isEmpty()) {
            ensureValidSingleLine(opt.schema, trText(QStringLiteral("模式名")));
            parts.append(QStringLiteral("--include-schema")); parts.append(CnPgExtDbaShellQuote(opt.schema.trimmed()));
        }
        if (opt.schemaOnly) parts.append(QStringLiteral("--metadata-only"));
        if (opt.dataOnly) parts.append(QStringLiteral("--data-only"));
        if (opt.jobs > 1) { parts.append(QStringLiteral("--jobs")); parts.append(QString::number(clampLimit(opt.jobs, 1, 64))); }
        if (opt.compressLevel > 0) { parts.append(QStringLiteral("--compression-level")); parts.append(QString::number(std::min(opt.compressLevel, 9))); }
    } else {
        const QString bin = (tool == CnPgExtDbaBackupTool::GsDump) ? QStringLiteral("gs_dump") : QStringLiteral("pg_dump");
        parts = QStringList{bin, QStringLiteral("-h"), CnPgExtDbaShellQuote(opt.host.trimmed()), QStringLiteral("-p"), QString::number(opt.port),
                            QStringLiteral("-U"), CnPgExtDbaShellQuote(opt.user.trimmed()), QStringLiteral("-d"), CnPgExtDbaShellQuote(opt.database.trimmed()),
                            QStringLiteral("-F"), formatDumpFlag(opt.format), QStringLiteral("-f"), CnPgExtDbaShellQuote(opt.outputPath.trimmed()), QStringLiteral("-W")};
        if (!opt.schema.trimmed().isEmpty()) {
            ensureValidSingleLine(opt.schema, trText(QStringLiteral("模式名")));
            parts.append(QStringLiteral("-n")); parts.append(CnPgExtDbaShellQuote(opt.schema.trimmed()));
        }
        if (opt.schemaOnly) parts.append(QStringLiteral("-s"));
        if (opt.dataOnly) parts.append(QStringLiteral("-a"));
        if (opt.clean) parts.append(QStringLiteral("-c"));
        if (opt.format == CnPgExtDbaDumpFormat::Directory && opt.jobs > 1) {
            parts.append(QStringLiteral("-j")); parts.append(QString::number(clampLimit(opt.jobs, 1, 64)));
        }
    }
    return CnPgExtDbaRedactText(backupEnvHint(opt.kind, tool) + QLatin1Char('\n') + parts.join(QLatin1Char(' ')));
}

// 5. Bounded Live Query Helpers (Run Off GUI Thread)
CnPgExtDbaOverviewInfo CnPgExtDbaFetchOverview(const ConnectionProfile &profile, const Cancellation &cancel, QString *errorOut) {
    return CnPgExtDbaParseOverview(runBoundedQuery(profile, CnPgExtDbaBuildOverviewSql(profile.driver), cancel, defaultLimits(), errorOut), profile.driver);
}
QVector<CnPgExtDbaClusterNode> CnPgExtDbaFetchClusterNodes(const ConnectionProfile &profile, int limit, const Cancellation &cancel, QString *errorOut) {
    return CnPgExtDbaParseClusterNodes(runBoundedQuery(profile, CnPgExtDbaBuildClusterNodesSql(profile.driver, limit), cancel, defaultLimits(), errorOut), profile.driver);
}
QVector<CnPgExtDbaReplicationEntry> CnPgExtDbaFetchReplication(const ConnectionProfile &profile, int limit, const Cancellation &cancel, QString *errorOut) {
    return CnPgExtDbaParseReplication(runBoundedQuery(profile, CnPgExtDbaBuildReplicationSql(profile.driver, limit), cancel, defaultLimits(), errorOut));
}
QVector<CnPgExtDbaReplicationSlot> CnPgExtDbaFetchReplicationSlots(const ConnectionProfile &profile, int limit, const Cancellation &cancel, QString *errorOut) {
    return CnPgExtDbaParseReplicationSlots(runBoundedQuery(profile, CnPgExtDbaBuildReplicationSlotsSql(profile.driver, limit), cancel, defaultLimits(), errorOut));
}
QVector<CnPgExtDbaDoltLogEntry> CnPgExtDbaFetchDoltLog(const ConnectionProfile &profile, int limit, const Cancellation &cancel, QString *errorOut) {
    return CnPgExtDbaParseDoltLog(runBoundedQuery(profile, CnPgExtDbaBuildDoltLogSql(limit), cancel, defaultLimits(), errorOut));
}
QVector<CnPgExtDbaTablespaceInfo> CnPgExtDbaFetchTablespaces(const ConnectionProfile &profile, int limit, const Cancellation &cancel, QString *errorOut) {
    return CnPgExtDbaParseTablespaces(runBoundedQuery(profile, CnPgExtDbaBuildTablespacesSql(profile.driver, limit), cancel, defaultLimits(), errorOut));
}
QVector<CnPgExtDbaDatabaseSizeInfo> CnPgExtDbaFetchDatabaseSizes(const ConnectionProfile &profile, int limit, const Cancellation &cancel, QString *errorOut) {
    return CnPgExtDbaParseDatabaseSizes(runBoundedQuery(profile, CnPgExtDbaBuildDatabaseSizesSql(profile.driver, limit), cancel, defaultLimits(), errorOut));
}
QVector<CnPgExtDbaSkewInfo> CnPgExtDbaFetchSkew(const ConnectionProfile &profile, const QString &schemaName, const QString &tableName, int limit, const Cancellation &cancel, QString *errorOut) {
    return CnPgExtDbaParseSkewRows(runBoundedQuery(profile, CnPgExtDbaBuildDistributionSkewSql(profile.driver, schemaName, tableName, limit), cancel, defaultLimits(), errorOut));
}
QVector<CnPgExtDbaBloatEntry> CnPgExtDbaFetchBloat(const ConnectionProfile &profile, qint64 minDeadTuples, const QString &schemaFilter, int limit, const Cancellation &cancel, QString *errorOut) {
    return CnPgExtDbaParseBloatRows(runBoundedQuery(profile, CnPgExtDbaBuildBloatCheckSql(profile.driver, minDeadTuples, schemaFilter, limit), cancel, defaultLimits(), errorOut));
}
QVector<CnPgExtDbaSessionEntry> CnPgExtDbaFetchSessions(const ConnectionProfile &profile, bool activeOnly, int limit, const Cancellation &cancel, QString *errorOut) {
    return CnPgExtDbaParseSessions(runBoundedQuery(profile, CnPgExtDbaBuildSessionsSql(profile.driver, activeOnly, limit), cancel, defaultLimits(), errorOut));
}
QVector<CnPgExtDbaLockWaitEntry> CnPgExtDbaFetchLockWaits(const ConnectionProfile &profile, int limit, const Cancellation &cancel, QString *errorOut) {
    return CnPgExtDbaParseLockWaits(runBoundedQuery(profile, CnPgExtDbaBuildLockWaitsSql(profile.driver, limit), cancel, defaultLimits(), errorOut));
}
QVector<CnPgExtDbaPreparedXactEntry> CnPgExtDbaFetchPreparedXacts(const ConnectionProfile &profile, int limit, const Cancellation &cancel, QString *errorOut) {
    return CnPgExtDbaParsePreparedXacts(runBoundedQuery(profile, CnPgExtDbaBuildPreparedXactsSql(profile.driver, limit), cancel, defaultLimits(), errorOut));
}
QVector<CnPgExtDbaParamEntry> CnPgExtDbaFetchKeyParams(const ConnectionProfile &profile, int limit, const Cancellation &cancel, QString *errorOut) {
    return CnPgExtDbaParseParams(runBoundedQuery(profile, CnPgExtDbaBuildKeyParamsSql(profile.driver, limit), cancel, defaultLimits(), errorOut), profile.driver);
}
QueryResult CnPgExtDbaExecuteSql(const ConnectionProfile &profile, const QString &sql, const Cancellation &cancel, QueryLimits limits) {
    return runBoundedQuery(profile, sql, cancel, limits, nullptr);
}

} // namespace quesail
