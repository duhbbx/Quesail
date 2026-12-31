// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/cn_pg_dba.hpp"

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

constexpr int kDefaultDbaMaxRows = 200;
constexpr qint64 kDefaultDbaMaxBytes = 4 * 1024 * 1024;
constexpr int kDefaultDbaMaxCellBytes = 32768;

QueryLimits defaultDbaLimits() {
    return QueryLimits{kDefaultDbaMaxRows, kDefaultDbaMaxBytes, kDefaultDbaMaxCellBytes};
}

bool containsControlChars(const QString &text, bool allowNewlines) {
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

void ensureValidSingleLine(const QString &value, const QString &label, bool required = true) {
    if (required && value.trimmed().isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (containsControlChars(value, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
}

void ensureValidPort(int port) {
    if (port < 1 || port > 65535) {
        throw std::runtime_error(
            trText(QStringLiteral("端口必须在 1 到 65535 之间")).toStdString());
    }
}

void ensureValidPid(qint64 pid) {
    if (pid <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("会话 PID 必须大于 0")).toStdString());
    }
}

QString shellQuote(const QString &raw) {
    if (raw.isEmpty())
        return QStringLiteral("''");
    bool safe = true;
    for (int i = 0; i < int(raw.size()); ++i) {
        const QChar ch = raw.at(i);
        const bool ok = ch.isLetterOrNumber() || ch == QLatin1Char('_') ||
                        ch == QLatin1Char('-') || ch == QLatin1Char('.') ||
                        ch == QLatin1Char('/') || ch == QLatin1Char(':');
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

QString formatFlag(CnPgDumpFormat format) {
    switch (format) {
    case CnPgDumpFormat::Custom:
        return QStringLiteral("c");
    case CnPgDumpFormat::Plain:
        return QStringLiteral("p");
    case CnPgDumpFormat::Directory:
        return QStringLiteral("d");
    }
    return QStringLiteral("c");
}

QString passwordEnvHintLine(DatabaseKind kind) {
    if (isKingbaseEngine(kind)) {
        return trText(QStringLiteral("# 提示：请通过 -W 交互输入密码，或提前设置 KBPASSWORD=<PASSWORD> / PGPASSWORD=<PASSWORD> 环境变量"));
    }
    return trText(QStringLiteral("# 提示：请通过 -W 交互输入密码，或提前设置 PGPASSWORD=<PASSWORD> 环境变量"));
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
    return v.toString();
}

qint64 int64Cell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return 0;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok)
        return n;
    return static_cast<qint64>(v.toDouble());
}

double doubleCell(const QVector<QVariant> &row, int index) {
    const QVariant v = cellAt(row, index);
    if (!v.isValid() || v.isNull())
        return 0.0;
    bool ok = false;
    const double d = v.toDouble(&ok);
    if (ok && std::isfinite(d))
        return d;
    return 0.0;
}

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

QueryResult runBoundedQuery(const ConnectionProfile &profile,
                            const QString &sql,
                            const Cancellation &cancel,
                            QueryLimits limits,
                            QString *errorOut) {
    if (isCancelled(cancel)) {
        QueryResult cancelled;
        cancelled.cancelled = true;
        if (errorOut)
            *errorOut = trText(QStringLiteral("操作已取消"));
        return cancelled;
    }
    try {
        auto db = connectDatabase(profile);
        if (!db) {
            QueryResult err;
            err.error = trText(QStringLiteral("无法创建数据库会话"));
            if (errorOut)
                *errorOut = err.error;
            return err;
        }
        QueryResult res = db->execute(sql, limits, cancel);
        if (res.cancelled && errorOut && res.error.isEmpty()) {
            *errorOut = trText(QStringLiteral("操作已取消"));
        } else if (!res.error.isEmpty() && errorOut) {
            *errorOut = res.error;
        }
        return res;
    } catch (const std::exception &e) {
        QueryResult err;
        err.error = QString::fromUtf8(e.what());
        if (errorOut)
            *errorOut = err.error;
        return err;
    } catch (...) {
        QueryResult err;
        err.error = trText(QStringLiteral("执行 DBA 命令时发生未知错误"));
        if (errorOut)
            *errorOut = err.error;
        return err;
    }
}

void evaluateParamHealth(CnPgParamEntry &entry, DatabaseKind kind) {
    const QString name = entry.name.trimmed().toLower();
    const QString val = entry.setting.trimmed().toLower();

    entry.healthLevel = QStringLiteral("ok");
    entry.healthHint = trText(QStringLiteral("正常"));

    if (name == QLatin1String("wal_level")) {
        if (val == QLatin1String("minimal")) {
            entry.healthLevel = QStringLiteral("warning");
            entry.healthHint = trText(QStringLiteral("minimal 模式不支持主备流复制与时间点恢复，建议设为 replica 或 logical"));
        } else {
            entry.healthHint = trText(QStringLiteral("支持归档与流复制"));
        }
    } else if (name == QLatin1String("archive_mode")) {
        if (val == QLatin1String("off")) {
            entry.healthLevel = QStringLiteral("warning");
            entry.healthHint = trText(QStringLiteral("未开启 WAL 归档，生产环境建议结合 PITR 策略开启"));
        } else {
            entry.healthHint = trText(QStringLiteral("已开启归档"));
        }
    } else if (name == QLatin1String("enable_wdr_snapshot")) {
        if (val == QLatin1String("off")) {
            entry.healthLevel = QStringLiteral("warning");
            entry.healthHint = trText(QStringLiteral("WDR 快照未开启，无法自动采集性能报告"));
        } else {
            entry.healthHint = trText(QStringLiteral("WDR 自动快照已开启"));
        }
    } else if (name == QLatin1String("log_min_duration_statement")) {
        bool ok = false;
        const qint64 ms = entry.setting.trimmed().toLongLong(&ok);
        if (ok && ms < 0) {
            entry.healthLevel = QStringLiteral("info");
            entry.healthHint = trText(QStringLiteral("慢 SQL 日志已关闭（-1），排查时可临时设为 1000 ms"));
        } else if (ok && ms == 0) {
            entry.healthLevel = QStringLiteral("warning");
            entry.healthHint = trText(QStringLiteral("设为 0 将记录全部 SQL，可能带来较高 IO 压力"));
        } else {
            entry.healthHint = trText(QStringLiteral("已启用慢 SQL 阈值记录"));
        }
    } else if (name == QLatin1String("max_connections")) {
        bool ok = false;
        const qint64 conn = entry.setting.trimmed().toLongLong(&ok);
        if (ok && conn >= 2000) {
            entry.healthLevel = QStringLiteral("warning");
            entry.healthHint = trText(QStringLiteral("连接数上限较高，建议搭配连接池控制并发开销"));
        } else if (ok && conn > 0 && conn < 50) {
            entry.healthLevel = QStringLiteral("info");
            entry.healthHint = trText(QStringLiteral("连接数上限偏小，请确认是否满足业务并发"));
        }
    } else if (name == QLatin1String("ora_input_emptystr_isnull")) {
        entry.healthLevel = QStringLiteral("info");
        if (val == QLatin1String("on") || val == QLatin1String("1") || val == QLatin1String("true")) {
            entry.healthHint = trText(QStringLiteral("Oracle 空串语义已开启（'' 视作 NULL）"));
        } else {
            entry.healthHint = trText(QStringLiteral("PostgreSQL 空串语义（'' 与 NULL 区分）"));
        }
    } else if (name == QLatin1String("case_insensitive")) {
        entry.healthLevel = QStringLiteral("info");
        if (val == QLatin1String("on") || val == QLatin1String("1") || val == QLatin1String("true")) {
            entry.healthHint = trText(QStringLiteral("大小写不敏感模式已启用"));
        } else {
            entry.healthHint = trText(QStringLiteral("大小写敏感模式"));
        }
    } else if (name == QLatin1String("database_mode") || name == QLatin1String("sql_compatibility")) {
        entry.healthLevel = QStringLiteral("info");
        if (isKingbaseEngine(kind)) {
            entry.healthHint = trText(QStringLiteral("当前人大金仓数据库兼容模式：%1")).arg(entry.setting);
        } else if (entry.setting.trimmed().compare(QLatin1String("M"), Qt::CaseInsensitive) == 0) {
            entry.healthHint = trText(QStringLiteral("当前处于 GaussDB M 兼容模式（MySQL 兼容语法与元数据）：%1")).arg(entry.setting);
        } else {
            entry.healthHint = trText(QStringLiteral("当前兼容模式（A=Oracle, B=MySQL, C=TD, PG=PostgreSQL, M=MySQL(GaussDB)）：%1")).arg(entry.setting);
        }
    } else if (name == QLatin1String("m_format_behavior_compat_options")) {
        entry.healthLevel = QStringLiteral("info");
        entry.healthHint = trText(QStringLiteral("GaussDB M 兼容模式行为选项：%1")).arg(entry.setting);
    } else if (name == QLatin1String("sql_mode")) {
        entry.healthLevel = QStringLiteral("info");
        entry.healthHint = trText(QStringLiteral("当前 MySQL 兼容 SQL 模式：%1")).arg(entry.setting);
    } else if (name == QLatin1String("shared_buffers")) {
        entry.healthLevel = QStringLiteral("info");
        entry.healthHint = trText(QStringLiteral("建议设置为物理内存的 25% 左右（需结合实际负载调整）"));
    } else if (name == QLatin1String("work_mem")) {
        entry.healthLevel = QStringLiteral("info");
        entry.healthHint = trText(QStringLiteral("每个排序/哈希节点内存上限，过高易在并发时触发 OOM"));
    }
}

} // namespace

// ---------------------------------------------------------------------------
// 0. Engine Classification Helpers
// ---------------------------------------------------------------------------

bool isCnPgEngine(DatabaseKind kind) {
    return isKingbaseEngine(kind) || isGaussFamilyEngine(kind);
}

bool isKingbaseEngine(DatabaseKind kind) {
    return kind == DatabaseKind::Kingbase;
}

bool isGaussFamilyEngine(DatabaseKind kind) {
    return kind == DatabaseKind::OpenGauss ||
           kind == DatabaseKind::GaussDb ||
           kind == DatabaseKind::MogDb;
}

QString cnPgEngineDisplayName(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::Kingbase:
        return QStringLiteral("KingbaseES");
    case DatabaseKind::OpenGauss:
        return QStringLiteral("openGauss");
    case DatabaseKind::GaussDb:
        return QStringLiteral("GaussDB");
    case DatabaseKind::MogDb:
        return QStringLiteral("MogDB");
    default:
        return trText(QStringLiteral("国产 PG 兼容库"));
    }
}

QString cnPgCatalogPrefix(DatabaseKind kind) {
    return isKingbaseEngine(kind) ? QStringLiteral("sys_") : QStringLiteral("pg_");
}

QString cnPgDumpBinaryName(DatabaseKind kind) {
    return isKingbaseEngine(kind) ? QStringLiteral("sys_dump") : QStringLiteral("gs_dump");
}

QString cnPgRestoreBinaryName(DatabaseKind kind) {
    return isKingbaseEngine(kind) ? QStringLiteral("sys_restore") : QStringLiteral("gs_restore");
}

QString cnPgCliClientBinaryName(DatabaseKind kind) {
    return isKingbaseEngine(kind) ? QStringLiteral("ksql") : QStringLiteral("gsql");
}

// ---------------------------------------------------------------------------
// 1. Compatibility Mode & GUC Parameter Health Check
// ---------------------------------------------------------------------------

QString buildCnPgShowCompatibilitySql(DatabaseKind kind) {
    if (isKingbaseEngine(kind)) {
        return QStringLiteral("SHOW database_mode;");
    }
    return QStringLiteral("SHOW sql_compatibility;");
}

QString buildCnPgVersionAndModeSql(DatabaseKind kind) {
    if (isKingbaseEngine(kind)) {
        return QStringLiteral(
            "SELECT version() AS version, "
            "current_database() AS current_database, "
            "COALESCE((SELECT setting FROM sys_settings WHERE name = 'database_mode' LIMIT 1), '') AS compatibility_mode, "
            "pg_encoding_to_char(d.encoding) AS encoding, "
            "'SHOW database_mode' AS mode_source "
            "FROM sys_database d "
            "WHERE d.datname = current_database() "
            "LIMIT 1;");
    }
    return QStringLiteral(
        "SELECT version() AS version, "
        "current_database() AS current_database, "
        "COALESCE(d.datcompatibility::text, (SELECT setting FROM pg_settings WHERE name = 'sql_compatibility' LIMIT 1), '') AS compatibility_mode, "
        "pg_encoding_to_char(d.encoding) AS encoding, "
        "'pg_database.datcompatibility / SHOW sql_compatibility' AS mode_source "
        "FROM pg_database d "
        "WHERE d.datname = current_database() "
        "LIMIT 1;");
}

QString buildCnPgKeyParamsSql(DatabaseKind kind) {
    if (isKingbaseEngine(kind)) {
        return QStringLiteral(
            "SELECT name, setting, COALESCE(unit, '') AS unit, category, source, short_desc "
            "FROM sys_settings "
            "WHERE name IN ("
            "'shared_buffers', 'work_mem', 'maintenance_work_mem', 'effective_cache_size', "
            "'max_connections', 'wal_level', 'archive_mode', 'max_wal_size', "
            "'log_min_duration_statement', 'statement_timeout', "
            "'database_mode', 'case_insensitive', 'ora_input_emptystr_isnull', 'sql_mode', 'nls_date_format'"
            ") "
            "ORDER BY category, name "
            "LIMIT 100;");
    }
    const QString mModeParams = kind == DatabaseKind::GaussDb
        ? QStringLiteral(", 'm_format_behavior_compat_options', 'sql_mode'")
        : QString{};
    return QStringLiteral(
        "SELECT name, setting, COALESCE(unit, '') AS unit, category, source, short_desc "
        "FROM pg_settings "
        "WHERE name IN ("
        "'shared_buffers', 'work_mem', 'maintenance_work_mem', 'effective_cache_size', "
        "'max_connections', 'wal_level', 'archive_mode', 'max_wal_size', "
        "'log_min_duration_statement', 'statement_timeout', "
        "'sql_compatibility', 'enable_wdr_snapshot', 'wdr_snapshot_interval', "
        "'behavior_compat_options', 'enable_thread_pool', 'dolphin.sql_mode'") +
        mModeParams +
        QStringLiteral(") "
        "ORDER BY category, name "
        "LIMIT 100;");
}

CnPgCompatibilityInfo parseCnPgCompatibility(const QueryResult &result) {
    CnPgCompatibilityInfo info;
    if (result.rows.isEmpty())
        return info;
    const int verIdx = findColumnIndex(result, QStringList{QStringLiteral("version")});
    const int dbIdx = findColumnIndex(result, QStringList{QStringLiteral("current_database"), QStringLiteral("datname")});
    const int modeIdx = findColumnIndex(result, QStringList{QStringLiteral("compatibility_mode"), QStringLiteral("database_mode"), QStringLiteral("sql_compatibility"), QStringLiteral("datcompatibility")});
    const int encIdx = findColumnIndex(result, QStringList{QStringLiteral("encoding")});
    const int srcIdx = findColumnIndex(result, QStringList{QStringLiteral("mode_source")});

    const auto &row = result.rows.at(0);
    info.version = stringCell(row, verIdx);
    info.currentDatabase = stringCell(row, dbIdx);
    info.compatibilityMode = stringCell(row, modeIdx);
    info.encoding = stringCell(row, encIdx);
    info.modeSource = stringCell(row, srcIdx);
    if (info.compatibilityMode.trimmed().compare(QLatin1String("M"), Qt::CaseInsensitive) == 0) {
        info.compatibilityMode = QStringLiteral("M");
        const QString mNote = trText(QStringLiteral("GaussDB M 模式（MySQL 兼容）"));
        info.modeSource = info.modeSource.trimmed().isEmpty()
                              ? mNote
                              : info.modeSource + QStringLiteral(" · ") + mNote;
    }
    return info;
}

QVector<CnPgParamEntry> parseCnPgParams(const QueryResult &result, DatabaseKind kind) {
    QVector<CnPgParamEntry> entries;
    const int nameIdx = findColumnIndex(result, QStringList{QStringLiteral("name")});
    const int settingIdx = findColumnIndex(result, QStringList{QStringLiteral("setting")});
    const int unitIdx = findColumnIndex(result, QStringList{QStringLiteral("unit")});
    const int catIdx = findColumnIndex(result, QStringList{QStringLiteral("category")});
    const int srcIdx = findColumnIndex(result, QStringList{QStringLiteral("source")});
    const int descIdx = findColumnIndex(result, QStringList{QStringLiteral("short_desc")});

    entries.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        CnPgParamEntry entry;
        entry.name = stringCell(row, nameIdx);
        entry.setting = stringCell(row, settingIdx);
        entry.unit = stringCell(row, unitIdx);
        entry.category = stringCell(row, catIdx);
        entry.source = stringCell(row, srcIdx);
        entry.shortDesc = stringCell(row, descIdx);
        evaluateParamHealth(entry, kind);
        entries.append(entry);
    }
    return entries;
}

// ---------------------------------------------------------------------------
// 2. WDR Snapshots & Slow / Top SQL Diagnostics
// ---------------------------------------------------------------------------

QString cnPgTopSqlFallbackNote(DatabaseKind kind) {
    if (isKingbaseEngine(kind)) {
        return trText(QStringLiteral("KingbaseES 使用 sys_stat_statements 采集 Top SQL；若视图不存在，请在 shared_preload_libraries 中加载 sys_stat_statements 并执行 CREATE EXTENSION sys_stat_statements;（WDR 快照为 openGauss/GaussDB/MogDB 专属特性）"));
    }
    return trText(QStringLiteral("openGauss / GaussDB / MogDB 使用 DBE_PERF.statement 与 snapshot.snapshot；查看或创建快照需要 enable_wdr_snapshot = on 且账号具备 sysadmin / monitoradmin 权限（或 snapshot 模式授权）"));
}

bool isCnPgWdrPermissionError(const QString &error) {
    const QString lower = error.toLower();
    if (lower.contains(QLatin1String("permission denied")) &&
        (lower.contains(QLatin1String("snapshot")) || lower.contains(QLatin1String("create_wdr_snapshot")))) {
        return true;
    }
    return error.contains(QStringLiteral("无权访问 snapshot 模式"));
}

QString buildCnPgWdrGrantGuidanceSql(const QString &username) {
    const QString trimmed = username.trimmed();
    QString ident;
    if (trimmed.isEmpty()) {
        ident = QStringLiteral("<username>");
    } else {
        static const QRegularExpression kSimpleIdent(QStringLiteral("^[a-z_][a-z0-9_]*$"));
        if (kSimpleIdent.match(trimmed).hasMatch()) {
            ident = trimmed;
        } else {
            QString escaped = trimmed;
            escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
            ident = QLatin1Char('"') + escaped + QLatin1Char('"');
        }
    }
    return QStringLiteral(
               "-- Option 1 (recommended): grant monitoradmin role\n"
               "ALTER USER %1 MONADMIN;\n"
               "-- Option 2 (read-only WDR list in postgres database)\n"
               "GRANT USAGE ON SCHEMA snapshot TO %1;\n"
               "GRANT SELECT ON snapshot.snapshot TO %1;")
        .arg(ident);
}

QString formatCnPgWdrErrorMessage(const QString &rawError) {
    const QString lower = rawError.toLower();
    if (lower.contains(QLatin1String("permission denied")) && lower.contains(QLatin1String("snapshot"))) {
        return trText(QStringLiteral("当前账号无权访问 snapshot 模式（需 sysadmin / monitoradmin 角色，或由管理员执行 GRANT USAGE ON SCHEMA snapshot 与 GRANT SELECT ON snapshot.snapshot）。原始错误：%1")).arg(rawError);
    }
    if (lower.contains(QLatin1String("snapshot")) &&
        (lower.contains(QLatin1String("does not exist")) || lower.contains(QLatin1String("enable_wdr_snapshot")))) {
        return trText(QStringLiteral("当前实例未启用 WDR 快照或缺少 snapshot 视图（请检查 enable_wdr_snapshot = on）。原始错误：%1")).arg(rawError);
    }
    return rawError;
}

QString buildCnPgWdrSnapshotListSql(DatabaseKind kind, int limit) {
    const int clamped = std::max(1, std::min(limit, 200));
    if (isKingbaseEngine(kind)) {
        return trText(QStringLiteral("-- KingbaseES 不支持 openGauss 的 snapshot.snapshot WDR 视图，请改用 sys_stat_statements 或 KWR 性能报告\n")) +
               QStringLiteral("SELECT 0::bigint AS snapshot_id, ''::text AS start_time, ''::text AS end_time, 'UNSUPPORTED' AS status WHERE 1 = 0;");
    }
    return QStringLiteral(
        "SELECT snapshot_id, "
        "start_ts::text AS start_time, "
        "end_ts::text AS end_time, "
        "'OK' AS status "
        "FROM snapshot.snapshot "
        "ORDER BY snapshot_id DESC "
        "LIMIT %1;").arg(clamped);
}

QString buildCnPgCreateWdrSnapshotSql(DatabaseKind kind) {
    if (isKingbaseEngine(kind)) {
        throw std::runtime_error(
            trText(QStringLiteral("KingbaseES 不支持 create_wdr_snapshot()，请使用 sys_stat_statements 或 KWR 诊断")).toStdString());
    }
    return QStringLiteral("SELECT create_wdr_snapshot();");
}

QString buildCnPgTopSql(DatabaseKind kind, int limit, const QString &sortBy) {
    const int clamped = std::max(1, std::min(limit, 200));
    const QString key = sortBy.trimmed().toLower();
    QString orderCol = QStringLiteral("total_time_ms");
    if (key == QLatin1String("avg_time")) {
        orderCol = QStringLiteral("avg_time_ms");
    } else if (key == QLatin1String("calls")) {
        orderCol = QStringLiteral("calls");
    } else if (key == QLatin1String("rows")) {
        orderCol = QStringLiteral("rows");
    }

    if (isKingbaseEngine(kind)) {
        return QStringLiteral(
            "SELECT s.queryid::text AS unique_sql_id, "
            "s.calls AS calls, "
            "round((s.total_time)::numeric, 2) AS total_time_ms, "
            "round((s.mean_time)::numeric, 2) AS avg_time_ms, "
            "s.rows AS rows, "
            "COALESCE(r.rolname, '') AS user_name, "
            "COALESCE(d.datname, '') AS db_name, "
            "s.query AS query_text "
            "FROM sys_stat_statements s "
            "LEFT JOIN sys_roles r ON r.oid = s.userid "
            "LEFT JOIN sys_database d ON d.oid = s.dbid "
            "ORDER BY %1 DESC "
            "LIMIT %2;").arg(orderCol).arg(clamped);
    }

    return QStringLiteral(
        "SELECT unique_sql_id::text AS unique_sql_id, "
        "n_calls AS calls, "
        "round((total_elapse_time / 1000.0)::numeric, 2) AS total_time_ms, "
        "round((CASE WHEN n_calls > 0 THEN (total_elapse_time / 1000.0) / n_calls ELSE 0 END)::numeric, 2) AS avg_time_ms, "
        "n_returned_rows AS rows, "
        "COALESCE(user_name, '') AS user_name, "
        "COALESCE(db_name, '') AS db_name, "
        "query AS query_text "
        "FROM DBE_PERF.statement "
        "ORDER BY %1 DESC "
        "LIMIT %2;").arg(orderCol).arg(clamped);
}

QVector<CnPgWdrSnapshot> parseCnPgWdrSnapshots(const QueryResult &result) {
    QVector<CnPgWdrSnapshot> rows;
    const int idIdx = findColumnIndex(result, QStringList{QStringLiteral("snapshot_id")});
    const int startIdx = findColumnIndex(result, QStringList{QStringLiteral("start_time"), QStringLiteral("start_ts")});
    const int endIdx = findColumnIndex(result, QStringList{QStringLiteral("end_time"), QStringLiteral("end_ts")});
    const int statusIdx = findColumnIndex(result, QStringList{QStringLiteral("status")});

    rows.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        CnPgWdrSnapshot snap;
        snap.snapshotId = int64Cell(row, idIdx);
        snap.startTime = stringCell(row, startIdx);
        snap.endTime = stringCell(row, endIdx);
        snap.status = stringCell(row, statusIdx);
        rows.append(snap);
    }
    return rows;
}

QVector<CnPgTopSqlEntry> parseCnPgTopSqlRows(const QueryResult &result) {
    QVector<CnPgTopSqlEntry> entries;
    const int idIdx = findColumnIndex(result, QStringList{QStringLiteral("unique_sql_id"), QStringLiteral("queryid")});
    const int callsIdx = findColumnIndex(result, QStringList{QStringLiteral("calls"), QStringLiteral("n_calls")});
    const int totalIdx = findColumnIndex(result, QStringList{QStringLiteral("total_time_ms"), QStringLiteral("total_time")});
    const int avgIdx = findColumnIndex(result, QStringList{QStringLiteral("avg_time_ms"), QStringLiteral("mean_time")});
    const int rowsIdx = findColumnIndex(result, QStringList{QStringLiteral("rows"), QStringLiteral("n_returned_rows")});
    const int userIdx = findColumnIndex(result, QStringList{QStringLiteral("user_name"), QStringLiteral("rolname")});
    const int dbIdx = findColumnIndex(result, QStringList{QStringLiteral("db_name"), QStringLiteral("datname")});
    const int queryIdx = findColumnIndex(result, QStringList{QStringLiteral("query_text"), QStringLiteral("query")});

    entries.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        CnPgTopSqlEntry entry;
        entry.uniqueSqlId = stringCell(row, idIdx);
        entry.calls = int64Cell(row, callsIdx);
        entry.totalTimeMs = doubleCell(row, totalIdx);
        entry.avgTimeMs = doubleCell(row, avgIdx);
        entry.rows = int64Cell(row, rowsIdx);
        entry.userName = stringCell(row, userIdx);
        entry.dbName = stringCell(row, dbIdx);
        entry.queryText = stringCell(row, queryIdx);
        entries.append(entry);
    }
    return entries;
}

// ---------------------------------------------------------------------------
// 3. Streaming Replication & Lock Wait Chain / Session Control
// ---------------------------------------------------------------------------

QString buildCnPgReplicationStatusSql(DatabaseKind kind) {
    if (isKingbaseEngine(kind)) {
        return QStringLiteral(
            "SELECT pid, "
            "COALESCE(application_name, '') AS application_name, "
            "COALESCE(host(client_addr), '') AS client_addr, "
            "COALESCE(state, '') AS state, "
            "COALESCE(sync_state, '') AS sync_state, "
            "COALESCE(replay_lag::text, '') AS replay_lag, "
            "COALESCE(write_lag::text, '') AS write_lag, "
            "COALESCE(flush_lag::text, '') AS flush_lag, "
            "COALESCE(sent_lsn::text, '') AS sent_lsn, "
            "COALESCE(replay_lsn::text, '') AS replay_lsn "
            "FROM sys_stat_replication "
            "ORDER BY pid "
            "LIMIT 100;");
    }
    return QStringLiteral(
        "SELECT pid, "
        "COALESCE(application_name, '') AS application_name, "
        "COALESCE(host(client_addr), '') AS client_addr, "
        "COALESCE(state, '') AS state, "
        "COALESCE(sync_state, '') AS sync_state, "
        "COALESCE(pg_size_pretty(pg_xlog_location_diff(sender_sent_location, receiver_replay_location)), '') AS replay_lag, "
        "COALESCE(pg_size_pretty(pg_xlog_location_diff(sender_sent_location, receiver_write_location)), '') AS write_lag, "
        "COALESCE(pg_size_pretty(pg_xlog_location_diff(sender_sent_location, receiver_flush_location)), '') AS flush_lag, "
        "COALESCE(sender_sent_location::text, '') AS sent_lsn, "
        "COALESCE(receiver_replay_location::text, '') AS replay_lsn "
        "FROM pg_stat_replication "
        "ORDER BY pid "
        "LIMIT 100;");
}

QString buildCnPgLockWaitChainSql(DatabaseKind kind) {
    if (isKingbaseEngine(kind)) {
        return QStringLiteral(
            "SELECT bl.pid AS blocked_pid, "
            "COALESCE(ba.usename, '') AS blocked_user, "
            "COALESCE(ba.query, '') AS blocked_query, "
            "kl.pid AS blocking_pid, "
            "COALESCE(ka.usename, '') AS blocking_user, "
            "COALESCE(ka.query, '') AS blocking_query, "
            "COALESCE(ba.wait_event_type || ':' || ba.wait_event, '') AS wait_event, "
            "COALESCE(bl.mode, '') AS lock_mode, "
            "COALESCE(c.relname, bl.locktype, '') AS relation_name "
            "FROM sys_locks bl "
            "JOIN sys_stat_activity ba ON ba.pid = bl.pid "
            "JOIN sys_locks kl ON kl.locktype = bl.locktype "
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
            "JOIN sys_stat_activity ka ON ka.pid = kl.pid "
            "LEFT JOIN sys_class c ON c.oid = bl.relation "
            "WHERE NOT bl.granted AND kl.granted "
            "ORDER BY blocked_pid, blocking_pid "
            "LIMIT 200;");
    }
    return QStringLiteral(
        "SELECT bl.pid AS blocked_pid, "
        "COALESCE(ba.usename, '') AS blocked_user, "
        "COALESCE(ba.query, '') AS blocked_query, "
        "kl.pid AS blocking_pid, "
        "COALESCE(ka.usename, '') AS blocking_user, "
        "COALESCE(ka.query, '') AS blocking_query, "
        "COALESCE(ba.state, '') AS wait_event, "
        "COALESCE(bl.mode, '') AS lock_mode, "
        "COALESCE(c.relname, bl.locktype, '') AS relation_name "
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
        "LEFT JOIN pg_class c ON c.oid = bl.relation "
        "WHERE NOT bl.granted AND kl.granted "
        "ORDER BY blocked_pid, blocking_pid "
        "LIMIT 200;");
}

QString buildCnPgCancelBackendSql(DatabaseKind kind, qint64 pid) {
    Q_UNUSED(kind);
    ensureValidPid(pid);
    return QStringLiteral("SELECT pg_cancel_backend(%1);").arg(pid);
}

QString buildCnPgTerminateBackendSql(DatabaseKind kind, qint64 pid) {
    Q_UNUSED(kind);
    ensureValidPid(pid);
    return QStringLiteral("SELECT pg_terminate_backend(%1);").arg(pid);
}

QVector<CnPgReplicationEntry> parseCnPgReplicationRows(const QueryResult &result) {
    QVector<CnPgReplicationEntry> entries;
    const int pidIdx = findColumnIndex(result, QStringList{QStringLiteral("pid")});
    const int appIdx = findColumnIndex(result, QStringList{QStringLiteral("application_name")});
    const int addrIdx = findColumnIndex(result, QStringList{QStringLiteral("client_addr")});
    const int stateIdx = findColumnIndex(result, QStringList{QStringLiteral("state")});
    const int syncIdx = findColumnIndex(result, QStringList{QStringLiteral("sync_state")});
    const int rLagIdx = findColumnIndex(result, QStringList{QStringLiteral("replay_lag")});
    const int wLagIdx = findColumnIndex(result, QStringList{QStringLiteral("write_lag")});
    const int fLagIdx = findColumnIndex(result, QStringList{QStringLiteral("flush_lag")});
    const int sentIdx = findColumnIndex(result, QStringList{QStringLiteral("sent_lsn"), QStringLiteral("sender_sent_location")});
    const int repIdx = findColumnIndex(result, QStringList{QStringLiteral("replay_lsn"), QStringLiteral("receiver_replay_location")});

    entries.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        CnPgReplicationEntry entry;
        entry.pid = int64Cell(row, pidIdx);
        entry.applicationName = stringCell(row, appIdx);
        entry.clientAddr = stringCell(row, addrIdx);
        entry.state = stringCell(row, stateIdx);
        entry.syncState = stringCell(row, syncIdx);
        entry.replayLag = stringCell(row, rLagIdx);
        entry.writeLag = stringCell(row, wLagIdx);
        entry.flushLag = stringCell(row, fLagIdx);
        entry.sentLsn = stringCell(row, sentIdx);
        entry.replayLsn = stringCell(row, repIdx);
        entries.append(entry);
    }
    return entries;
}

QVector<CnPgLockWaitEntry> parseCnPgLockWaitRows(const QueryResult &result) {
    QVector<CnPgLockWaitEntry> entries;
    const int bdPidIdx = findColumnIndex(result, QStringList{QStringLiteral("blocked_pid")});
    const int bdUserIdx = findColumnIndex(result, QStringList{QStringLiteral("blocked_user")});
    const int bdQueryIdx = findColumnIndex(result, QStringList{QStringLiteral("blocked_query")});
    const int bgPidIdx = findColumnIndex(result, QStringList{QStringLiteral("blocking_pid")});
    const int bgUserIdx = findColumnIndex(result, QStringList{QStringLiteral("blocking_user")});
    const int bgQueryIdx = findColumnIndex(result, QStringList{QStringLiteral("blocking_query")});
    const int waitIdx = findColumnIndex(result, QStringList{QStringLiteral("wait_event")});
    const int modeIdx = findColumnIndex(result, QStringList{QStringLiteral("lock_mode")});
    const int relIdx = findColumnIndex(result, QStringList{QStringLiteral("relation_name")});

    entries.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        CnPgLockWaitEntry entry;
        entry.blockedPid = int64Cell(row, bdPidIdx);
        entry.blockedUser = stringCell(row, bdUserIdx);
        entry.blockedQuery = stringCell(row, bdQueryIdx);
        entry.blockingPid = int64Cell(row, bgPidIdx);
        entry.blockingUser = stringCell(row, bgUserIdx);
        entry.blockingQuery = stringCell(row, bgQueryIdx);
        entry.waitEvent = stringCell(row, waitIdx);
        entry.lockMode = stringCell(row, modeIdx);
        entry.relationName = stringCell(row, relIdx);
        entries.append(entry);
    }
    return entries;
}

// ---------------------------------------------------------------------------
// 4. Tablespace Usage & Redacted Logical Backup CLI Wizard
// ---------------------------------------------------------------------------

QString buildCnPgTablespacesSql(DatabaseKind kind) {
    if (isKingbaseEngine(kind)) {
        return QStringLiteral(
            "SELECT t.spcname AS name, "
            "COALESCE(sys_get_userbyid(t.spcowner), '') AS owner, "
            "COALESCE(sys_tablespace_location(t.oid), '') AS location, "
            "sys_tablespace_size(t.oid) AS size_bytes, "
            "pg_size_pretty(sys_tablespace_size(t.oid)) AS size_pretty "
            "FROM sys_tablespace t "
            "ORDER BY size_bytes DESC "
            "LIMIT 200;");
    }
    return QStringLiteral(
        "SELECT t.spcname AS name, "
        "COALESCE(pg_get_userbyid(t.spcowner), '') AS owner, "
        "COALESCE(pg_tablespace_location(t.oid), '') AS location, "
        "pg_tablespace_size(t.oid) AS size_bytes, "
        "pg_size_pretty(pg_tablespace_size(t.oid)) AS size_pretty "
        "FROM pg_tablespace t "
        "ORDER BY size_bytes DESC "
        "LIMIT 200;");
}

QVector<CnPgTablespaceInfo> parseCnPgTablespaces(const QueryResult &result) {
    QVector<CnPgTablespaceInfo> entries;
    const int nameIdx = findColumnIndex(result, QStringList{QStringLiteral("name"), QStringLiteral("spcname")});
    const int ownerIdx = findColumnIndex(result, QStringList{QStringLiteral("owner"), QStringLiteral("spcowner")});
    const int locIdx = findColumnIndex(result, QStringList{QStringLiteral("location"), QStringLiteral("spclocation")});
    const int bytesIdx = findColumnIndex(result, QStringList{QStringLiteral("size_bytes")});
    const int prettyIdx = findColumnIndex(result, QStringList{QStringLiteral("size_pretty")});

    entries.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        CnPgTablespaceInfo info;
        info.name = stringCell(row, nameIdx);
        info.owner = stringCell(row, ownerIdx);
        info.location = stringCell(row, locIdx);
        info.sizeBytes = int64Cell(row, bytesIdx);
        info.sizePretty = stringCell(row, prettyIdx);
        entries.append(info);
    }
    return entries;
}

QString buildCnPgDumpCommand(const CnPgDumpOptions &opt) {
    ensureValidSingleLine(opt.host, trText(QStringLiteral("主机地址")), true);
    ensureValidPort(opt.port);
    ensureValidSingleLine(opt.user, trText(QStringLiteral("用户名")), true);
    ensureValidSingleLine(opt.database, trText(QStringLiteral("数据库名称")), true);
    ensureValidSingleLine(opt.outputPath, trText(QStringLiteral("输出路径")), true);
    ensureValidSingleLine(opt.schema, trText(QStringLiteral("架构名称")), false);
    if (opt.schemaOnly && opt.dataOnly) {
        throw std::runtime_error(
            trText(QStringLiteral("不能同时勾选仅结构与仅数据")).toStdString());
    }
    if (opt.jobs < 1 || opt.jobs > 64) {
        throw std::runtime_error(
            trText(QStringLiteral("并发数必须在 1 到 64 之间")).toStdString());
    }

    QStringList args;
    args.append(cnPgDumpBinaryName(opt.kind));
    args.append(QStringLiteral("-h"));
    args.append(shellQuote(opt.host.trimmed()));
    args.append(QStringLiteral("-p"));
    args.append(QString::number(opt.port));
    args.append(QStringLiteral("-U"));
    args.append(shellQuote(opt.user.trimmed()));
    args.append(QStringLiteral("-W"));
    args.append(QStringLiteral("-F"));
    args.append(formatFlag(opt.format));
    if (!opt.schema.trimmed().isEmpty()) {
        args.append(QStringLiteral("-n"));
        args.append(shellQuote(opt.schema.trimmed()));
    }
    if (opt.schemaOnly)
        args.append(QStringLiteral("-s"));
    if (opt.dataOnly)
        args.append(QStringLiteral("-a"));
    if (opt.clean)
        args.append(QStringLiteral("-c"));
    if (opt.format == CnPgDumpFormat::Directory && opt.jobs > 1) {
        args.append(QStringLiteral("-j"));
        args.append(QString::number(opt.jobs));
    }
    args.append(QStringLiteral("-f"));
    args.append(shellQuote(opt.outputPath.trimmed()));
    args.append(shellQuote(opt.database.trimmed()));

    return passwordEnvHintLine(opt.kind) + QLatin1Char('\n') + args.join(QLatin1Char(' '));
}

QString buildCnPgRestoreCommand(const CnPgRestoreOptions &opt) {
    ensureValidSingleLine(opt.host, trText(QStringLiteral("主机地址")), true);
    ensureValidPort(opt.port);
    ensureValidSingleLine(opt.user, trText(QStringLiteral("用户名")), true);
    ensureValidSingleLine(opt.database, trText(QStringLiteral("目标数据库名称")), true);
    ensureValidSingleLine(opt.inputPath, trText(QStringLiteral("输入备份路径")), true);
    ensureValidSingleLine(opt.schema, trText(QStringLiteral("架构名称")), false);
    if (opt.jobs < 1 || opt.jobs > 64) {
        throw std::runtime_error(
            trText(QStringLiteral("并发数必须在 1 到 64 之间")).toStdString());
    }

    QStringList args;
    if (opt.format == CnPgDumpFormat::Plain) {
        args.append(cnPgCliClientBinaryName(opt.kind));
        args.append(QStringLiteral("-h"));
        args.append(shellQuote(opt.host.trimmed()));
        args.append(QStringLiteral("-p"));
        args.append(QString::number(opt.port));
        args.append(QStringLiteral("-U"));
        args.append(shellQuote(opt.user.trimmed()));
        args.append(QStringLiteral("-W"));
        args.append(QStringLiteral("-d"));
        args.append(shellQuote(opt.database.trimmed()));
        args.append(QStringLiteral("-f"));
        args.append(shellQuote(opt.inputPath.trimmed()));
    } else {
        args.append(cnPgRestoreBinaryName(opt.kind));
        args.append(QStringLiteral("-h"));
        args.append(shellQuote(opt.host.trimmed()));
        args.append(QStringLiteral("-p"));
        args.append(QString::number(opt.port));
        args.append(QStringLiteral("-U"));
        args.append(shellQuote(opt.user.trimmed()));
        args.append(QStringLiteral("-W"));
        args.append(QStringLiteral("-d"));
        args.append(shellQuote(opt.database.trimmed()));
        if (!opt.schema.trimmed().isEmpty()) {
            args.append(QStringLiteral("-n"));
            args.append(shellQuote(opt.schema.trimmed()));
        }
        if (opt.clean)
            args.append(QStringLiteral("-c"));
        if (opt.createDb)
            args.append(QStringLiteral("-C"));
        if (opt.jobs > 1) {
            args.append(QStringLiteral("-j"));
            args.append(QString::number(opt.jobs));
        }
        args.append(shellQuote(opt.inputPath.trimmed()));
    }

    return passwordEnvHintLine(opt.kind) + QLatin1Char('\n') + args.join(QLatin1Char(' '));
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Helpers
// ---------------------------------------------------------------------------

CnPgCompatibilityInfo fetchCnPgCompatibility(const ConnectionProfile &profile,
                                             const Cancellation &cancel,
                                             QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile, buildCnPgVersionAndModeSql(profile.driver), cancel, QueryLimits{5, 256 * 1024, 16384}, errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseCnPgCompatibility(res);
}

QVector<CnPgParamEntry> fetchCnPgKeyParams(const ConnectionProfile &profile,
                                           const Cancellation &cancel,
                                           QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile, buildCnPgKeyParamsSql(profile.driver), cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseCnPgParams(res, profile.driver);
}

QVector<CnPgWdrSnapshot> fetchCnPgWdrSnapshots(const ConnectionProfile &profile,
                                               int limit,
                                               const Cancellation &cancel,
                                               QString *errorOut) {
    if (isKingbaseEngine(profile.driver)) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("KingbaseES 不支持 openGauss WDR 快照视图"));
        return {};
    }
    const QueryResult res = runBoundedQuery(
        profile, buildCnPgWdrSnapshotListSql(profile.driver, limit), cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty()) {
        if (errorOut && !res.error.isEmpty())
            *errorOut = formatCnPgWdrErrorMessage(res.error);
        return {};
    }
    return parseCnPgWdrSnapshots(res);
}

QVector<CnPgTopSqlEntry> fetchCnPgTopSql(const ConnectionProfile &profile,
                                         int limit,
                                         const QString &sortBy,
                                         const Cancellation &cancel,
                                         QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile, buildCnPgTopSql(profile.driver, limit, sortBy), cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseCnPgTopSqlRows(res);
}

QVector<CnPgReplicationEntry> fetchCnPgReplication(const ConnectionProfile &profile,
                                                   const Cancellation &cancel,
                                                   QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile, buildCnPgReplicationStatusSql(profile.driver), cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseCnPgReplicationRows(res);
}

QVector<CnPgLockWaitEntry> fetchCnPgLockWaits(const ConnectionProfile &profile,
                                              const Cancellation &cancel,
                                              QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile, buildCnPgLockWaitChainSql(profile.driver), cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseCnPgLockWaitRows(res);
}

QVector<CnPgTablespaceInfo> fetchCnPgTablespaces(const ConnectionProfile &profile,
                                                 const Cancellation &cancel,
                                                 QString *errorOut) {
    const QueryResult res = runBoundedQuery(
        profile, buildCnPgTablespacesSql(profile.driver), cancel, defaultDbaLimits(), errorOut);
    if (res.cancelled || !res.error.isEmpty())
        return {};
    return parseCnPgTablespaces(res);
}

QueryResult executeCnPgDbaSql(const ConnectionProfile &profile,
                              const QString &sql,
                              const Cancellation &cancel,
                              QueryLimits limits) {
    return runBoundedQuery(profile, sql, cancel, limits, nullptr);
}

} // namespace quesail
