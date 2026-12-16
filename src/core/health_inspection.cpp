#include "quesail/health_inspection.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QDateTime>
#include <QElapsedTimer>

#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kInspectionMaxRows = 200;
constexpr qint64 kInspectionMaxBytes = 4 * 1024 * 1024;
constexpr int kInspectionMaxCellBytes = 8 * 1024;

QueryLimits inspectionQueryLimits() {
    QueryLimits limits;
    limits.maxRows = kInspectionMaxRows;
    limits.maxBytes = kInspectionMaxBytes;
    limits.maxCellBytes = kInspectionMaxCellBytes;
    return limits;
}

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

QueryResult runReadOnlyCheckQuery(Database &db,
                                  const QString &sql,
                                  const Cancellation &cancel,
                                  QVector<InspectionFinding> &findings,
                                  const QString &partialCheckName,
                                  bool *cancelledOut) {
    if (sql.isEmpty())
        return {};
    if (isCancelled(cancel)) {
        if (cancelledOut)
            *cancelledOut = true;
        return {};
    }
    try {
        const QueryResult res = db.execute(sql, inspectionQueryLimits(), cancel);
        if (res.cancelled || isCancelled(cancel)) {
            if (cancelledOut)
                *cancelledOut = true;
            return {};
        }
        if (!res.error.isEmpty()) {
            InspectionFinding info;
            info.category = InspectionCategory::Configuration;
            info.severity = InspectionSeverity::Info;
            info.title = quesail::trText(QStringLiteral("%1 未完整采集")).arg(partialCheckName);
            info.detail = quesail::trText(QStringLiteral("服务端未返回该巡检指标（可能受限于权限或版本）: %1"))
                              .arg(res.error.left(240));
            info.recommendation = quesail::trText(QStringLiteral("如需完整巡检该指标，请确认账号具备只读元数据查询权限。"));
            info.metricValue = quesail::trText(QStringLiteral("已跳过"));
            findings.append(std::move(info));
            return {};
        }
        return res;
    } catch (const std::exception &ex) {
        if (isCancelled(cancel)) {
            if (cancelledOut)
                *cancelledOut = true;
            return {};
        }
        InspectionFinding info;
        info.category = InspectionCategory::Configuration;
        info.severity = InspectionSeverity::Info;
        info.title = quesail::trText(QStringLiteral("%1 未完整采集")).arg(partialCheckName);
        info.detail = quesail::trText(QStringLiteral("读取巡检指标时出现非致命异常: %1"))
                          .arg(QString::fromUtf8(ex.what()).left(240));
        info.recommendation = quesail::trText(QStringLiteral("已自动降级为部分巡检结果，其余检查项不受影响。"));
        info.metricValue = quesail::trText(QStringLiteral("已跳过"));
        findings.append(std::move(info));
        return {};
    }
}

QString firstCellText(const QueryResult &res, int row = 0, int col = 0) {
    if (row < 0 || row >= res.rows.size())
        return {};
    const auto &r = res.rows.at(row);
    if (col < 0 || col >= r.size())
        return {};
    if (!r.at(col).isValid() || r.at(col).isNull())
        return {};
    return r.at(col).toString().trimmed();
}

qint64 firstCellInt64(const QueryResult &res, qint64 fallback = 0, int row = 0, int col = 0) {
    if (row < 0 || row >= res.rows.size())
        return fallback;
    const auto &r = res.rows.at(row);
    if (col < 0 || col >= r.size())
        return fallback;
    bool ok = false;
    const qint64 v = r.at(col).toLongLong(&ok);
    if (ok)
        return v;
    const double d = r.at(col).toDouble(&ok);
    return ok ? qRound64(d) : fallback;
}

void finalizeReportScoreAndSummary(HealthInspectionReport &report) {
    if (report.cancelled) {
        report.score = 0;
        report.summary = quesail::trText(QStringLiteral("健康巡检已取消"));
        return;
    }
    if (!report.error.isEmpty() && report.findings.isEmpty()) {
        report.score = 0;
        report.summary = quesail::trText(QStringLiteral("健康巡检失败: %1")).arg(report.error);
        return;
    }

    int score = 100;
    int passCount = 0;
    int infoCount = 0;
    int warnCount = 0;
    int critCount = 0;

    for (const auto &f : report.findings) {
        switch (f.severity) {
        case InspectionSeverity::Pass:
            ++passCount;
            break;
        case InspectionSeverity::Info:
            ++infoCount;
            break;
        case InspectionSeverity::Warning:
            ++warnCount;
            score -= 8;
            break;
        case InspectionSeverity::Critical:
            ++critCount;
            score -= 20;
            break;
        }
    }

    report.score = qBound(0, score, 100);
    report.summary = quesail::trText(QStringLiteral("健康评分 %1/100 · 严重 %2 · 警告 %3 · 提示 %4 · 通过 %5"))
                         .arg(report.score)
                         .arg(critCount)
                         .arg(warnCount)
                         .arg(infoCount)
                         .arg(passCount);
}

void inspectSqliteDialect(Database &db,
                          const Cancellation &cancel,
                          HealthInspectionReport &report) {
    const QueryResult journalRes = runReadOnlyCheckQuery(
        db, QStringLiteral("PRAGMA journal_mode;"), cancel, report.findings,
        quesail::trText(QStringLiteral("SQLite 日志模式")), &report.cancelled);
    if (report.cancelled)
        return;

    if (!journalRes.rows.isEmpty()) {
        const QString mode = firstCellText(journalRes).toUpper();
        InspectionFinding f;
        f.category = InspectionCategory::Configuration;
        f.metricValue = mode.isEmpty() ? QStringLiteral("UNKNOWN") : mode;
        if (mode == QLatin1String("WAL")) {
            f.severity = InspectionSeverity::Pass;
            f.title = quesail::trText(QStringLiteral("SQLite 日志模式为 WAL"));
            f.detail = quesail::trText(QStringLiteral("WAL 模式支持读写并发，适合桌面端高频分析与事务写入。"));
            f.recommendation = quesail::trText(QStringLiteral("保持当前配置。"));
        } else {
            f.severity = InspectionSeverity::Info;
            f.title = quesail::trText(QStringLiteral("SQLite 未使用 WAL 日志模式"));
            f.detail = quesail::trText(QStringLiteral("当前 journal_mode 为 %1，并发读写时容易出现锁等待。")).arg(f.metricValue);
            f.recommendation = quesail::trText(QStringLiteral("如存在多连接读写需求，可评估开启 PRAGMA journal_mode=WAL;。"));
        }
        report.findings.append(std::move(f));
    }

    const QueryResult fkRes = runReadOnlyCheckQuery(
        db, QStringLiteral("PRAGMA foreign_keys;"), cancel, report.findings,
        quesail::trText(QStringLiteral("SQLite 外键约束开关")), &report.cancelled);
    if (report.cancelled)
        return;

    if (!fkRes.rows.isEmpty()) {
        const qint64 fkEnabled = firstCellInt64(fkRes, 0);
        InspectionFinding f;
        f.category = InspectionCategory::SecurityCompliance;
        f.metricValue = fkEnabled ? QStringLiteral("ON") : QStringLiteral("OFF");
        if (fkEnabled) {
            f.severity = InspectionSeverity::Pass;
            f.title = quesail::trText(QStringLiteral("SQLite 外键约束已开启"));
            f.detail = quesail::trText(QStringLiteral("当前会话已启用参照完整性检查。"));
            f.recommendation = quesail::trText(QStringLiteral("保持开启。"));
        } else {
            f.severity = InspectionSeverity::Warning;
            f.title = quesail::trText(QStringLiteral("SQLite 外键约束未启用"));
            f.detail = quesail::trText(QStringLiteral("PRAGMA foreign_keys 为 0，删改主表记录时不会自动校验外键约束。"));
            f.recommendation = quesail::trText(QStringLiteral("建议在连接初始化 SQL 中启用 PRAGMA foreign_keys = ON;。"));
        }
        report.findings.append(std::move(f));
    }

    const QueryResult pageCountRes = runReadOnlyCheckQuery(
        db, QStringLiteral("PRAGMA page_count;"), cancel, report.findings,
        quesail::trText(QStringLiteral("SQLite 页总数")), &report.cancelled);
    if (report.cancelled)
        return;

    const QueryResult freeCountRes = runReadOnlyCheckQuery(
        db, QStringLiteral("PRAGMA freelist_count;"), cancel, report.findings,
        quesail::trText(QStringLiteral("SQLite 空闲页数")), &report.cancelled);
    if (report.cancelled)
        return;

    const QueryResult pageSizeRes = runReadOnlyCheckQuery(
        db, QStringLiteral("PRAGMA page_size;"), cancel, report.findings,
        quesail::trText(QStringLiteral("SQLite 页大小")), &report.cancelled);
    if (report.cancelled)
        return;

    if (!pageCountRes.rows.isEmpty() && !freeCountRes.rows.isEmpty()) {
        const qint64 totalPages = qMax<qint64>(0, firstCellInt64(pageCountRes, 0));
        const qint64 freePages = qMax<qint64>(0, firstCellInt64(freeCountRes, 0));
        const qint64 pageSize = qMax<qint64>(512, firstCellInt64(pageSizeRes, 4096));
        const double fragPct = totalPages > 0 ? (static_cast<double>(freePages) * 100.0 / static_cast<double>(totalPages)) : 0.0;
        const double totalMb = static_cast<double>(totalPages * pageSize) / (1024.0 * 1024.0);

        InspectionFinding f;
        f.category = InspectionCategory::StorageAndBloat;
        f.metricValue = quesail::trText(QStringLiteral("%1 MB (%2% 空闲页)"))
                            .arg(QString::number(totalMb, 'f', 2))
                            .arg(QString::number(fragPct, 'f', 1));
        if (fragPct >= 25.0 && freePages >= 64) {
            f.severity = InspectionSeverity::Warning;
            f.title = quesail::trText(QStringLiteral("SQLite 存储碎片率偏高"));
            f.detail = quesail::trText(QStringLiteral("共 %1 页，其中 %2 页处于 freelist 空闲状态（占比 %3%）。"))
                           .arg(totalPages)
                           .arg(freePages)
                           .arg(QString::number(fragPct, 'f', 1));
            f.recommendation = quesail::trText(QStringLiteral("可在低峰期备份后执行 VACUUM 整理碎片并回收磁盘空间。"));
        } else {
            f.severity = InspectionSeverity::Pass;
            f.title = quesail::trText(QStringLiteral("SQLite 存储空间与碎片率健康"));
            f.detail = quesail::trText(QStringLiteral("当前库大小约 %1 MB，空闲页占比 %2%。"))
                           .arg(QString::number(totalMb, 'f', 2))
                           .arg(QString::number(fragPct, 'f', 1));
            f.recommendation = quesail::trText(QStringLiteral("无需立即执行 VACUUM。"));
        }
        report.findings.append(std::move(f));
    }

    const QueryResult quickCheckRes = runReadOnlyCheckQuery(
        db, QStringLiteral("PRAGMA quick_check(1);"), cancel, report.findings,
        quesail::trText(QStringLiteral("SQLite 完整性快速校验")), &report.cancelled);
    if (report.cancelled)
        return;

    if (!quickCheckRes.rows.isEmpty()) {
        const QString status = firstCellText(quickCheckRes);
        InspectionFinding f;
        f.category = InspectionCategory::StorageAndBloat;
        f.metricValue = status;
        if (status.compare(QLatin1String("ok"), Qt::CaseInsensitive) == 0) {
            f.severity = InspectionSeverity::Pass;
            f.title = quesail::trText(QStringLiteral("SQLite B-Tree 结构完整性校验通过"));
            f.detail = quesail::trText(QStringLiteral("PRAGMA quick_check(1) 返回 ok。"));
            f.recommendation = quesail::trText(QStringLiteral("保持定期备份。"));
        } else {
            f.severity = InspectionSeverity::Critical;
            f.title = quesail::trText(QStringLiteral("SQLite 完整性校验异常"));
            f.detail = quesail::trText(QStringLiteral("PRAGMA quick_check(1) 返回异常: %1")).arg(status);
            f.recommendation = quesail::trText(QStringLiteral("立即对数据库文件进行只读备份，并使用 sqlite3 .recover 抢救数据。"));
        }
        report.findings.append(std::move(f));
    }
}

void inspectPostgresDialect(Database &db,
                            const Cancellation &cancel,
                            HealthInspectionReport &report) {
    const QueryResult bloatRes = runReadOnlyCheckQuery(
        db,
        QStringLiteral(
            "SELECT schemaname || '.' || relname AS tbl, n_dead_tup, n_live_tup "
            "FROM pg_stat_user_tables "
            "WHERE n_dead_tup > 10000 "
            "ORDER BY n_dead_tup DESC LIMIT 5"),
        cancel, report.findings, quesail::trText(QStringLiteral("PostgreSQL 死元组膨胀检查")), &report.cancelled);
    if (report.cancelled)
        return;

    if (!bloatRes.columns.isEmpty()) {
        InspectionFinding f;
        f.category = InspectionCategory::StorageAndBloat;
        if (bloatRes.rows.isEmpty()) {
            f.severity = InspectionSeverity::Pass;
            f.title = quesail::trText(QStringLiteral("表膨胀与死元组数量正常"));
            f.detail = quesail::trText(QStringLiteral("未发现死元组超过 10,000 行的用户表。"));
            f.recommendation = quesail::trText(QStringLiteral("保持 autovacuum 正常运行。"));
            f.metricValue = QStringLiteral("0");
        } else {
            const QString topTable = firstCellText(bloatRes, 0, 0);
            const qint64 deadTup = firstCellInt64(bloatRes, 0, 0, 1);
            f.severity = deadTup >= 200000 ? InspectionSeverity::Critical : InspectionSeverity::Warning;
            f.title = quesail::trText(QStringLiteral("存在死元组积压的膨胀表"));
            f.detail = quesail::trText(QStringLiteral("最高表 %1 存在 %2 个死元组（共发现 %3 张待关注表）。"))
                           .arg(topTable)
                           .arg(deadTup)
                           .arg(bloatRes.rows.size());
            f.recommendation = quesail::trText(QStringLiteral("建议检查 autovacuum 阈值并在业务低峰期执行 VACUUM ANALYZE。"));
            f.metricValue = QStringLiteral("%1 dead").arg(deadTup);
        }
        report.findings.append(std::move(f));
    }

    const QueryResult connRes = runReadOnlyCheckQuery(
        db,
        QStringLiteral(
            "SELECT (SELECT COUNT(*) FROM pg_stat_activity) AS cur_conns, "
            "CAST(current_setting('max_connections') AS INTEGER) AS max_conns"),
        cancel, report.findings, quesail::trText(QStringLiteral("PostgreSQL 连接数上限检查")), &report.cancelled);
    if (report.cancelled)
        return;

    if (!connRes.rows.isEmpty()) {
        const qint64 cur = firstCellInt64(connRes, 0, 0, 0);
        const qint64 maxC = qMax<qint64>(1, firstCellInt64(connRes, 100, 0, 1));
        const double pct = static_cast<double>(cur) * 100.0 / static_cast<double>(maxC);
        InspectionFinding f;
        f.category = InspectionCategory::Configuration;
        f.metricValue = QStringLiteral("%1 / %2 (%3%)").arg(cur).arg(maxC).arg(QString::number(pct, 'f', 1));
        if (pct >= 85.0) {
            f.severity = InspectionSeverity::Critical;
            f.title = quesail::trText(QStringLiteral("PostgreSQL 连接池接近上限"));
            f.detail = quesail::trText(QStringLiteral("当前活跃/空闲连接已占 max_connections 的 %1%。")).arg(QString::number(pct, 'f', 1));
            f.recommendation = quesail::trText(QStringLiteral("排查连接泄漏并评估引入 PgBouncer 或调大连接上限。"));
        } else if (pct >= 65.0) {
            f.severity = InspectionSeverity::Warning;
            f.title = quesail::trText(QStringLiteral("PostgreSQL 连接使用率偏高"));
            f.detail = quesail::trText(QStringLiteral("当前连接使用率 %1%。")).arg(QString::number(pct, 'f', 1));
            f.recommendation = quesail::trText(QStringLiteral("关注应用端连接池上限配置。"));
        } else {
            f.severity = InspectionSeverity::Pass;
            f.title = quesail::trText(QStringLiteral("PostgreSQL 连接使用率健康"));
            f.detail = quesail::trText(QStringLiteral("当前连接占 max_connections 的 %1%。")).arg(QString::number(pct, 'f', 1));
            f.recommendation = quesail::trText(QStringLiteral("保持监控。"));
        }
        report.findings.append(std::move(f));
    }
}

void inspectMysqlDialect(Database &db,
                         const Cancellation &cancel,
                         HealthInspectionReport &report) {
    const QueryResult varsRes = runReadOnlyCheckQuery(
        db,
        QStringLiteral(
            "SHOW VARIABLES WHERE Variable_name IN "
            "('max_connections', 'slow_query_log', 'long_query_time', 'require_secure_transport')"),
        cancel, report.findings, quesail::trText(QStringLiteral("MySQL 核心参数检查")), &report.cancelled);
    if (report.cancelled)
        return;

    if (!varsRes.rows.isEmpty()) {
        QString slowLog;
        QString requireTls;
        for (const auto &row : varsRes.rows) {
            if (row.size() < 2)
                continue;
            const QString key = row.at(0).toString().trimmed();
            const QString val = row.at(1).toString().trimmed();
            if (key.compare(QLatin1String("slow_query_log"), Qt::CaseInsensitive) == 0)
                slowLog = val;
            else if (key.compare(QLatin1String("require_secure_transport"), Qt::CaseInsensitive) == 0)
                requireTls = val;
        }
        if (!slowLog.isEmpty()) {
            const bool enabled = (slowLog.compare(QLatin1String("ON"), Qt::CaseInsensitive) == 0 ||
                                  slowLog == QLatin1String("1"));
            InspectionFinding f;
            f.category = InspectionCategory::Performance;
            f.severity = enabled ? InspectionSeverity::Pass : InspectionSeverity::Warning;
            f.metricValue = slowLog;
            f.title = enabled
                ? quesail::trText(QStringLiteral("MySQL 慢查询日志已开启"))
                : quesail::trText(QStringLiteral("MySQL 慢查询日志未开启"));
            f.detail = enabled
                ? quesail::trText(QStringLiteral("slow_query_log = %1，便于追踪慢 SQL 性能退化。")).arg(slowLog)
                : quesail::trText(QStringLiteral("slow_query_log 处于关闭状态，线上慢 SQL 难以溯源。"));
            f.recommendation = enabled
                ? quesail::trText(QStringLiteral("定期归档并分析慢查询日志。"))
                : quesail::trText(QStringLiteral("建议评估开启 slow_query_log 并设置合理的 long_query_time。"));
            report.findings.append(std::move(f));
        }
        if (!requireTls.isEmpty()) {
            const bool secure = (requireTls.compare(QLatin1String("ON"), Qt::CaseInsensitive) == 0 ||
                                 requireTls == QLatin1String("1"));
            InspectionFinding f;
            f.category = InspectionCategory::SecurityCompliance;
            f.severity = secure ? InspectionSeverity::Pass : InspectionSeverity::Info;
            f.metricValue = requireTls;
            f.title = quesail::trText(QStringLiteral("MySQL 服务端强制 TLS 参数状态"));
            f.detail = quesail::trText(QStringLiteral("服务端 require_secure_transport = %1。")).arg(requireTls);
            f.recommendation = secure
                ? quesail::trText(QStringLiteral("符合传输安全基线。"))
                : quesail::trText(QStringLiteral("生产环境建议在服务端开启 require_secure_transport=ON。"));
            report.findings.append(std::move(f));
        }
    }

    const QueryResult fragRes = runReadOnlyCheckQuery(
        db,
        QStringLiteral(
            "SELECT CONCAT(TABLE_SCHEMA, '.', TABLE_NAME) AS tbl, "
            "ROUND(DATA_FREE / 1048576, 2) AS free_mb "
            "FROM information_schema.TABLES "
            "WHERE TABLE_SCHEMA NOT IN ('mysql','information_schema','performance_schema','sys') "
            "AND DATA_FREE > 104857600 "
            "ORDER BY DATA_FREE DESC LIMIT 5"),
        cancel, report.findings, quesail::trText(QStringLiteral("MySQL 表碎片空间检查")), &report.cancelled);
    if (report.cancelled)
        return;

    if (!fragRes.columns.isEmpty()) {
        InspectionFinding f;
        f.category = InspectionCategory::StorageAndBloat;
        if (fragRes.rows.isEmpty()) {
            f.severity = InspectionSeverity::Pass;
            f.title = quesail::trText(QStringLiteral("MySQL 表空间碎片正常"));
            f.detail = quesail::trText(QStringLiteral("未发现 DATA_FREE 超过 100 MB 的业务表。"));
            f.recommendation = quesail::trText(QStringLiteral("保持定期巡检。"));
            f.metricValue = QStringLiteral("0");
        } else {
            f.severity = InspectionSeverity::Warning;
            f.title = quesail::trText(QStringLiteral("存在较大碎片空间的 InnoDB 表"));
            f.detail = quesail::trText(QStringLiteral("表 %1 的空闲碎片空间达 %2 MB（共 %3 张表超 100 MB）。"))
                           .arg(firstCellText(fragRes, 0, 0), firstCellText(fragRes, 0, 1))
                           .arg(fragRes.rows.size());
            f.recommendation = quesail::trText(QStringLiteral("可在低峰期使用 pt-online-schema-change 或 OPTIMIZE TABLE 回收碎片。"));
            f.metricValue = QStringLiteral("%1 MB").arg(firstCellText(fragRes, 0, 1));
        }
        report.findings.append(std::move(f));
    }
}

void inspectSqlServerDialect(Database &db,
                             const Cancellation &cancel,
                             HealthInspectionReport &report) {
    const QueryResult dbInfo = runReadOnlyCheckQuery(
        db,
        QStringLiteral(
            "SELECT TOP 5 name, state_desc, recovery_model_desc, log_reuse_wait_desc "
            "FROM sys.databases WHERE database_id = DB_ID()"),
        cancel, report.findings, quesail::trText(QStringLiteral("SQL Server 库状态与日志等待检查")), &report.cancelled);
    if (report.cancelled)
        return;

    if (!dbInfo.rows.isEmpty()) {
        const QString recoveryModel = firstCellText(dbInfo, 0, 2);
        const QString logWait = firstCellText(dbInfo, 0, 3);
        InspectionFinding f;
        f.category = InspectionCategory::Configuration;
        f.metricValue = QStringLiteral("%1 / %2").arg(recoveryModel, logWait);
        if (logWait.compare(QLatin1String("NOTHING"), Qt::CaseInsensitive) == 0 ||
            logWait.compare(QLatin1String("LOG_BACKUP"), Qt::CaseInsensitive) == 0) {
            f.severity = InspectionSeverity::Pass;
            f.title = quesail::trText(QStringLiteral("SQL Server 恢复模式与日志状态正常"));
        } else {
            f.severity = InspectionSeverity::Warning;
            f.title = quesail::trText(QStringLiteral("SQL Server 事务日志存在等待原因"));
        }
        f.detail = quesail::trText(QStringLiteral("恢复模式: %1，日志重用等待: %2。")).arg(recoveryModel, logWait);
        f.recommendation = quesail::trText(QStringLiteral("FULL 模式下请确保定期执行事务日志备份，避免 LDF 膨胀。"));
        report.findings.append(std::move(f));
    }
}

void inspectOracleOrDamengDialect(Database &db,
                                  const Cancellation &cancel,
                                  HealthInspectionReport &report) {
    const QueryResult paramRes = runReadOnlyCheckQuery(
        db,
        QStringLiteral(
            "SELECT name, value FROM v$parameter WHERE name IN ('open_cursors', 'processes', 'undo_retention')"),
        cancel, report.findings, quesail::trText(QStringLiteral("Oracle/达梦 核心参数检查")), &report.cancelled);
    if (report.cancelled)
        return;

    if (!paramRes.rows.isEmpty()) {
        InspectionFinding f;
        f.category = InspectionCategory::Configuration;
        f.severity = InspectionSeverity::Pass;
        f.title = quesail::trText(QStringLiteral("已采集核心实例参数"));
        QStringList pairs;
        for (const auto &r : paramRes.rows) {
            if (r.size() >= 2)
                pairs.append(QStringLiteral("%1=%2").arg(r.at(0).toString().trimmed(), r.at(1).toString().trimmed()));
        }
        f.metricValue = QString::number(pairs.size());
        f.detail = pairs.join(QStringLiteral("; "));
        f.recommendation = quesail::trText(QStringLiteral("结合业务并发峰值核对 processes 与 undo_retention 设置。"));
        report.findings.append(std::move(f));
    }
}

QString severityTagText(InspectionSeverity sev) {
    switch (sev) {
    case InspectionSeverity::Pass: return QStringLiteral("[PASS]");
    case InspectionSeverity::Info: return QStringLiteral("[INFO]");
    case InspectionSeverity::Warning: return QStringLiteral("[WARN]");
    case InspectionSeverity::Critical: return QStringLiteral("[CRIT]");
    }
    return QStringLiteral("[INFO]");
}

QString severityHtmlBadgeClass(InspectionSeverity sev) {
    switch (sev) {
    case InspectionSeverity::Pass: return QStringLiteral("badge-pass");
    case InspectionSeverity::Info: return QStringLiteral("badge-info");
    case InspectionSeverity::Warning: return QStringLiteral("badge-warn");
    case InspectionSeverity::Critical: return QStringLiteral("badge-crit");
    }
    return QStringLiteral("badge-info");
}

} // namespace

QString inspectionCategoryLabel(InspectionCategory category) {
    switch (category) {
    case InspectionCategory::Configuration:
        return quesail::trText(QStringLiteral("参数配置"));
    case InspectionCategory::Performance:
        return quesail::trText(QStringLiteral("性能指标"));
    case InspectionCategory::LocksAndSessions:
        return quesail::trText(QStringLiteral("锁与会话"));
    case InspectionCategory::StorageAndBloat:
        return quesail::trText(QStringLiteral("存储与膨胀"));
    case InspectionCategory::SecurityCompliance:
        return quesail::trText(QStringLiteral("安全合规"));
    }
    return {};
}

QString inspectionSeverityLabel(InspectionSeverity severity) {
    switch (severity) {
    case InspectionSeverity::Pass:
        return quesail::trText(QStringLiteral("通过"));
    case InspectionSeverity::Info:
        return quesail::trText(QStringLiteral("提示"));
    case InspectionSeverity::Warning:
        return quesail::trText(QStringLiteral("警告"));
    case InspectionSeverity::Critical:
        return quesail::trText(QStringLiteral("严重"));
    }
    return {};
}

HealthInspectionReport evaluateOfflineHealthChecks(const ConnectionProfile &profile,
                                                   const DbMonitorSnapshot &snapshot,
                                                   qint64 pingMs) {
    HealthInspectionReport report;
    report.connectionId = profile.id;
    report.connectionName = profile.name.isEmpty() ? profile.database : profile.name;
    report.driver = profile.driver;
    report.capturedAtUtcIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    report.cancelled = snapshot.cancelled;

    // 1. Security & compliance checks (never touch/expose passwords).
    if (!isFileDatabase(profile.driver)) {
        InspectionFinding tlsFinding;
        tlsFinding.category = InspectionCategory::SecurityCompliance;
        tlsFinding.metricValue = profile.tls ? QStringLiteral("TLS ON") : QStringLiteral("TLS OFF");
        if (profile.tls) {
            tlsFinding.severity = InspectionSeverity::Pass;
            tlsFinding.title = quesail::trText(QStringLiteral("传输加密 (TLS) 已启用"));
            tlsFinding.detail = quesail::trText(QStringLiteral("连接配置已开启 TLS 加密传输。"));
            tlsFinding.recommendation = quesail::trText(QStringLiteral("建议同时校验证书有效性。"));
        } else if (profile.environment == ConnectionEnvironment::Production) {
            tlsFinding.severity = InspectionSeverity::Critical;
            tlsFinding.title = quesail::trText(QStringLiteral("生产连接未开启 TLS 传输加密"));
            tlsFinding.detail = quesail::trText(QStringLiteral("生产环境明文链路存在凭证与业务数据泄露风险。"));
            tlsFinding.recommendation = quesail::trText(QStringLiteral("请立即开启连接 TLS 加密并配置可信 CA 证书。"));
        } else {
            tlsFinding.severity = InspectionSeverity::Warning;
            tlsFinding.title = quesail::trText(QStringLiteral("网络连接未开启 TLS 加密"));
            tlsFinding.detail = quesail::trText(QStringLiteral("当前连接未启用 TLS，跨网段传输存在窃听风险。"));
            tlsFinding.recommendation = quesail::trText(QStringLiteral("建议在服务端及客户端连接配置中启用 TLS。"));
        }
        report.findings.append(std::move(tlsFinding));
    }

    if (profile.environment == ConnectionEnvironment::Production && !profile.readOnly) {
        InspectionFinding roFinding;
        roFinding.category = InspectionCategory::SecurityCompliance;
        roFinding.severity = InspectionSeverity::Info;
        roFinding.title = quesail::trText(QStringLiteral("生产连接未启用客户端只读保护"));
        roFinding.detail = quesail::trText(QStringLiteral("当前生产连接允许写入操作，建议结合 SQL 防呆策略使用。"));
        roFinding.recommendation = quesail::trText(QStringLiteral("如仅用于排查巡检，建议在连接属性中勾选只读模式。"));
        roFinding.metricValue = QStringLiteral("RW");
        report.findings.append(std::move(roFinding));
    }

    // 2. Connectivity latency
    if (pingMs >= 0) {
        InspectionFinding pingFinding;
        pingFinding.category = InspectionCategory::Performance;
        pingFinding.metricValue = QStringLiteral("%1 ms").arg(pingMs);
        if (pingMs >= 500) {
            pingFinding.severity = InspectionSeverity::Warning;
            pingFinding.title = quesail::trText(QStringLiteral("连接握手耗时偏高"));
            pingFinding.detail = quesail::trText(QStringLiteral("建连探活耗时 %1 ms，可能存在网络抖动或服务端负载过高。")).arg(pingMs);
            pingFinding.recommendation = quesail::trText(QStringLiteral("检查客户端到数据库的网络 RTT 与实例 CPU 负载。"));
        } else if (pingMs >= 150) {
            pingFinding.severity = InspectionSeverity::Info;
            pingFinding.title = quesail::trText(QStringLiteral("连接握手耗时略高"));
            pingFinding.detail = quesail::trText(QStringLiteral("建连探活耗时 %1 ms。")).arg(pingMs);
            pingFinding.recommendation = quesail::trText(QStringLiteral("如跨地域访问，建议关注查询往返延迟。"));
        } else {
            pingFinding.severity = InspectionSeverity::Pass;
            pingFinding.title = quesail::trText(QStringLiteral("连接响应延迟健康"));
            pingFinding.detail = quesail::trText(QStringLiteral("建连探活耗时 %1 ms。")).arg(pingMs);
            pingFinding.recommendation = quesail::trText(QStringLiteral("保持监控。"));
        }
        report.findings.append(std::move(pingFinding));
    }

    // 3. Buffer cache hit ratio
    if (snapshot.metrics.bufferHitRatio >= 0.0) {
        const double hit = snapshot.metrics.bufferHitRatio;
        InspectionFinding hitFinding;
        hitFinding.category = InspectionCategory::Performance;
        hitFinding.metricValue = QStringLiteral("%1%").arg(QString::number(hit, 'f', 2));
        if (hit < 90.0) {
            hitFinding.severity = InspectionSeverity::Critical;
            hitFinding.title = quesail::trText(QStringLiteral("缓冲池缓存命中率过低"));
            hitFinding.detail = quesail::trText(QStringLiteral("当前缓冲命中率仅 %1%，存在大量物理磁盘读。"))
                                    .arg(QString::number(hit, 'f', 2));
            hitFinding.recommendation = quesail::trText(QStringLiteral("建议检查全表扫描 SQL 并适当调大 Buffer Pool / Shared Buffers 内存。"));
        } else if (hit < 98.0) {
            hitFinding.severity = InspectionSeverity::Warning;
            hitFinding.title = quesail::trText(QStringLiteral("缓冲池命中率低于 98%"));
            hitFinding.detail = quesail::trText(QStringLiteral("当前缓冲命中率为 %1%。")).arg(QString::number(hit, 'f', 2));
            hitFinding.recommendation = quesail::trText(QStringLiteral("排查近期大表扫描或内存竞争情况。"));
        } else {
            hitFinding.severity = InspectionSeverity::Pass;
            hitFinding.title = quesail::trText(QStringLiteral("缓冲池缓存命中率健康"));
            hitFinding.detail = quesail::trText(QStringLiteral("当前缓冲命中率为 %1%。")).arg(QString::number(hit, 'f', 2));
            hitFinding.recommendation = quesail::trText(QStringLiteral("保持观察。"));
        }
        report.findings.append(std::move(hitFinding));
    }

    // 4. Slow queries
    if (!snapshot.slowQueries.isEmpty()) {
        double worstMs = 0.0;
        for (const auto &sq : snapshot.slowQueries)
            worstMs = qMax(worstMs, sq.maxTimeMs);

        InspectionFinding slowFinding;
        slowFinding.category = InspectionCategory::Performance;
        slowFinding.metricValue = quesail::trText(QStringLiteral("%1 条 (max %2 ms)"))
                                      .arg(snapshot.slowQueries.size())
                                      .arg(QString::number(worstMs, 'f', 1));
        if (worstMs >= 5000.0) {
            slowFinding.severity = InspectionSeverity::Critical;
            slowFinding.title = quesail::trText(QStringLiteral("存在高耗时慢查询 (>5s)"));
            slowFinding.detail = quesail::trText(QStringLiteral("采样到 %1 条慢 SQL 摘要，最大单次耗时 %2 ms。"))
                                     .arg(snapshot.slowQueries.size())
                                     .arg(QString::number(worstMs, 'f', 1));
            slowFinding.recommendation = quesail::trText(QStringLiteral("优先对最大耗时 SQL 执行 EXPLAIN 检查索引命中与回表开销。"));
        } else if (worstMs >= 1000.0) {
            slowFinding.severity = InspectionSeverity::Warning;
            slowFinding.title = quesail::trText(QStringLiteral("检测到慢查询 (>1s)"));
            slowFinding.detail = quesail::trText(QStringLiteral("采样到 %1 条慢 SQL 摘要，最大单次耗时 %2 ms。"))
                                     .arg(snapshot.slowQueries.size())
                                     .arg(QString::number(worstMs, 'f', 1));
            slowFinding.recommendation = quesail::trText(QStringLiteral("建议优化高频或高耗时查询的索引与过滤条件。"));
        } else {
            slowFinding.severity = InspectionSeverity::Pass;
            slowFinding.title = quesail::trText(QStringLiteral("慢查询耗时处于可控范围"));
            slowFinding.detail = quesail::trText(QStringLiteral("采样慢查询最大耗时 %1 ms。")).arg(QString::number(worstMs, 'f', 1));
            slowFinding.recommendation = quesail::trText(QStringLiteral("继续保持。"));
        }
        report.findings.append(std::move(slowFinding));
    }

    // 5. Locks & blocked sessions
    const qint64 blocked = qMax<qint64>(snapshot.metrics.blockedSessions, snapshot.locks.size());
    {
        InspectionFinding lockFinding;
        lockFinding.category = InspectionCategory::LocksAndSessions;
        lockFinding.metricValue = QString::number(blocked);
        if (blocked >= 5) {
            lockFinding.severity = InspectionSeverity::Critical;
            lockFinding.title = quesail::trText(QStringLiteral("存在严重锁阻塞雪崩风险"));
            lockFinding.detail = quesail::trText(QStringLiteral("当前检测到 %1 个阻塞会话/锁等待边。")).arg(blocked);
            lockFinding.recommendation = quesail::trText(QStringLiteral("立即进入实例监控检查锁等待树根源会话并评估终止长事务。"));
        } else if (blocked > 0) {
            lockFinding.severity = InspectionSeverity::Warning;
            lockFinding.title = quesail::trText(QStringLiteral("存在活跃锁等待阻塞"));
            lockFinding.detail = quesail::trText(QStringLiteral("当前检测到 %1 个阻塞会话/锁等待。")).arg(blocked);
            lockFinding.recommendation = quesail::trText(QStringLiteral("核对阻塞源会话 SQL，避免长事务持续持锁。"));
        } else {
            lockFinding.severity = InspectionSeverity::Pass;
            lockFinding.title = quesail::trText(QStringLiteral("无锁阻塞会话"));
            lockFinding.detail = quesail::trText(QStringLiteral("当前未检测到阻塞锁等待链。"));
            lockFinding.recommendation = quesail::trText(QStringLiteral("状态健康。"));
        }
        report.findings.append(std::move(lockFinding));
    }

    // 6. Idle-in-transaction & long active sessions
    const IdleInTransactionSummary idleTxn = detectIdleInTransactionSessions(snapshot.sessions, 60000);
    if (idleTxn.totalIdleInTxn > 0) {
        InspectionFinding idleFinding;
        idleFinding.category = InspectionCategory::LocksAndSessions;
        idleFinding.metricValue = quesail::trText(QStringLiteral("%1 个 (max %2 s)"))
                                      .arg(idleTxn.totalIdleInTxn)
                                      .arg(idleTxn.maxIdleMs / 1000);
        idleFinding.severity = idleTxn.exceedsThreshold ? InspectionSeverity::Warning : InspectionSeverity::Info;
        idleFinding.title = idleTxn.exceedsThreshold
            ? quesail::trText(QStringLiteral("存在长时间未提交事务 (Idle in Transaction)"))
            : quesail::trText(QStringLiteral("存在空闲事务会话"));
        idleFinding.detail = quesail::trText(QStringLiteral("发现 %1 个处于事务中空闲的会话，最长持续 %2 秒。"))
                                 .arg(idleTxn.totalIdleInTxn)
                                 .arg(idleTxn.maxIdleMs / 1000);
        idleFinding.recommendation = quesail::trText(QStringLiteral("排查应用代码未及时 COMMIT/ROLLBACK 的事务路径，并设置事务空闲超时。"));
        report.findings.append(std::move(idleFinding));
    }

    // 7. Partial metric collection warnings from snapshot
    for (const QString &w : snapshot.warnings) {
        InspectionFinding wf;
        wf.category = InspectionCategory::Configuration;
        wf.severity = InspectionSeverity::Info;
        wf.title = quesail::trText(QStringLiteral("部分监控视图受限或不可用"));
        wf.detail = w.left(240);
        wf.recommendation = quesail::trText(QStringLiteral("检查当前连接账号的系统视图查询权限或服务端统计插件状态。"));
        wf.metricValue = quesail::trText(QStringLiteral("部分采集"));
        report.findings.append(std::move(wf));
    }

    finalizeReportScoreAndSummary(report);
    return report;
}

HealthInspectionReport runDatabaseHealthInspection(const ConnectionProfile &profile,
                                                   const Cancellation &cancel) {
    HealthInspectionReport report;
    report.connectionId = profile.id;
    report.connectionName = profile.name.isEmpty() ? profile.database : profile.name;
    report.driver = profile.driver;
    report.capturedAtUtcIso = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

    if (isCancelled(cancel)) {
        report.cancelled = true;
        finalizeReportScoreAndSummary(report);
        return report;
    }

    qint64 pingMs = -1;
    std::unique_ptr<Database> db;
    try {
        QElapsedTimer timer;
        timer.start();
        db = connectDatabase(profile);
        pingMs = timer.elapsed();
    } catch (const std::exception &ex) {
        report.error = QString::fromUtf8(ex.what());
        InspectionFinding errFinding;
        errFinding.category = InspectionCategory::SecurityCompliance;
        errFinding.severity = InspectionSeverity::Critical;
        errFinding.title = quesail::trText(QStringLiteral("数据库连接失败"));
        errFinding.detail = report.error.left(280);
        errFinding.recommendation = quesail::trText(QStringLiteral("请检查网络连通性、端口配置与凭证信息后重试。"));
        errFinding.metricValue = quesail::trText(QStringLiteral("连接失败"));
        report.findings.append(std::move(errFinding));
        finalizeReportScoreAndSummary(report);
        return report;
    }

    if (isCancelled(cancel)) {
        report.cancelled = true;
        finalizeReportScoreAndSummary(report);
        return report;
    }

    // Collect monitor snapshot (gracefully degrades on restricted permissions or unsupported engines).
    DbMonitorSnapshot monitorSnapshot;
    if (supportsDbMonitor(profile.driver))
        monitorSnapshot = collectDbMonitorSnapshot(profile, cancel);

    if (monitorSnapshot.cancelled || isCancelled(cancel)) {
        report.cancelled = true;
        finalizeReportScoreAndSummary(report);
        return report;
    }

    report = evaluateOfflineHealthChecks(profile, monitorSnapshot, pingMs);

    // Dialect-specific read-only deep checks.
    if (profile.driver == DatabaseKind::SQLite || usesRemoteSqliteDialect(profile.driver)) {
        inspectSqliteDialect(*db, cancel, report);
    } else if (usesPostgresCompatibleSql(profile.driver) || profile.driver == DatabaseKind::CustomPostgres) {
        inspectPostgresDialect(*db, cancel, report);
    } else if (isMySqlFamily(profile.driver)) {
        inspectMysqlDialect(*db, cancel, report);
    } else if (profile.driver == DatabaseKind::SQLServer) {
        inspectSqlServerDialect(*db, cancel, report);
    } else if (usesOracleSql(profile.driver) || profile.driver == DatabaseKind::Dameng) {
        inspectOracleOrDamengDialect(*db, cancel, report);
    }

    finalizeReportScoreAndSummary(report);
    return report;
}

QString formatHealthInspectionMarkdown(const HealthInspectionReport &report) {
    QStringList lines;
    lines.append(QStringLiteral("# ") + quesail::trText(QStringLiteral("数据库健康巡检报告")));
    lines.append(QString());
    lines.append(QStringLiteral("- **%1**: %2")
                     .arg(quesail::trText(QStringLiteral("连接名称")),
                          report.connectionName.isEmpty() ? QStringLiteral("-") : report.connectionName));
    lines.append(QStringLiteral("- **%1**: %2")
                     .arg(quesail::trText(QStringLiteral("数据库引擎")), databaseKindName(report.driver)));
    lines.append(QStringLiteral("- **%1**: %2")
                     .arg(quesail::trText(QStringLiteral("巡检时间 (UTC)")), report.capturedAtUtcIso));
    lines.append(QStringLiteral("- **%1**: %2 / 100")
                     .arg(quesail::trText(QStringLiteral("健康评分")))
                     .arg(report.score));
    lines.append(QStringLiteral("- **%1**: %2")
                     .arg(quesail::trText(QStringLiteral("结论摘要")), report.summary));

    if (!report.error.isEmpty()) {
        lines.append(QStringLiteral("- **%1**: %2")
                         .arg(quesail::trText(QStringLiteral("错误信息")), report.error));
    }

    lines.append(QString());
    lines.append(QStringLiteral("## ") + quesail::trText(QStringLiteral("巡检明细")));
    lines.append(QString());
    lines.append(QStringLiteral("| %1 | %2 | %3 | %4 | %5 | %6 |")
                     .arg(quesail::trText(QStringLiteral("级别")),
                          quesail::trText(QStringLiteral("分类")),
                          quesail::trText(QStringLiteral("检查项")),
                          quesail::trText(QStringLiteral("指标值")),
                          quesail::trText(QStringLiteral("详情")),
                          quesail::trText(QStringLiteral("建议"))));
    lines.append(QStringLiteral("| --- | --- | --- | --- | --- | --- |"));

    auto cleanMdCell = [](QString s) {
        s.replace(QLatin1Char('\r'), QLatin1Char(' '));
        s.replace(QLatin1Char('\n'), QLatin1Char(' '));
        s.replace(QLatin1Char('|'), QStringLiteral("\\|"));
        return s.trimmed();
    };

    for (const auto &f : report.findings) {
        lines.append(QStringLiteral("| %1 | %2 | %3 | %4 | %5 | %6 |")
                         .arg(cleanMdCell(inspectionSeverityLabel(f.severity)),
                              cleanMdCell(inspectionCategoryLabel(f.category)),
                              cleanMdCell(f.title),
                              cleanMdCell(f.metricValue),
                              cleanMdCell(f.detail),
                              cleanMdCell(f.recommendation)));
    }

    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString formatHealthInspectionHtml(const HealthInspectionReport &report) {
    const QString docTitle = quesail::trText(QStringLiteral("数据库健康巡检报告"));
    const QString connLabel = quesail::trText(QStringLiteral("连接名称"));
    const QString engineLabel = quesail::trText(QStringLiteral("数据库引擎"));
    const QString timeLabel = quesail::trText(QStringLiteral("巡检时间 (UTC)"));
    const QString scoreLabel = quesail::trText(QStringLiteral("健康评分"));
    const QString summaryLabel = quesail::trText(QStringLiteral("结论摘要"));
    const QString colSev = quesail::trText(QStringLiteral("级别"));
    const QString colCat = quesail::trText(QStringLiteral("分类"));
    const QString colTitle = quesail::trText(QStringLiteral("检查项"));
    const QString colMetric = quesail::trText(QStringLiteral("指标值"));
    const QString colDetail = quesail::trText(QStringLiteral("详情"));
    const QString colRec = quesail::trText(QStringLiteral("建议"));

    QString html;
    html += QStringLiteral(
        "<!DOCTYPE html>\n"
        "<html lang=\"zh-CN\">\n"
        "<head>\n"
        "<meta charset=\"utf-8\">\n"
        "<title>") + docTitle.toHtmlEscaped() + QStringLiteral("</title>\n"
        "<style>\n"
        "body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',sans-serif;margin:24px;color:#1f2937;background:#f8fafc;}\n"
        ".card{background:#ffffff;border:1px solid #e2e8f0;border-radius:10px;padding:18px 20px;margin-bottom:16px;}\n"
        "h1{margin:0 0 12px 0;font-size:20px;}\n"
        ".meta{display:grid;grid-template-columns:repeat(auto-fit,minmax(220px,1fr));gap:8px 16px;font-size:13px;}\n"
        ".score{font-size:24px;font-weight:700;color:#0f766e;}\n"
        "table{width:100%;border-collapse:collapse;background:#ffffff;border:1px solid #e2e8f0;border-radius:10px;overflow:hidden;font-size:13px;}\n"
        "th,td{padding:10px 12px;border-bottom:1px solid #e2e8f0;text-align:left;vertical-align:top;}\n"
        "th{background:#f1f5f9;font-weight:600;}\n"
        ".badge{display:inline-block;padding:2px 8px;border-radius:999px;font-size:11px;font-weight:600;}\n"
        ".badge-pass{background:#dcfce7;color:#166534;}\n"
        ".badge-info{background:#e0f2fe;color:#075985;}\n"
        ".badge-warn{background:#fef3c7;color:#92400e;}\n"
        ".badge-crit{background:#fee2e2;color:#991b1b;}\n"
        "</style>\n"
        "</head>\n"
        "<body>\n"
        "<div class=\"card\">\n"
        "<h1>") + docTitle.toHtmlEscaped() + QStringLiteral("</h1>\n"
        "<div class=\"meta\">\n"
        "<div><strong>") + connLabel.toHtmlEscaped() + QStringLiteral(":</strong> ") +
            (report.connectionName.isEmpty() ? QStringLiteral("-") : report.connectionName).toHtmlEscaped() + QStringLiteral("</div>\n"
        "<div><strong>") + engineLabel.toHtmlEscaped() + QStringLiteral(":</strong> ") +
            databaseKindName(report.driver).toHtmlEscaped() + QStringLiteral("</div>\n"
        "<div><strong>") + timeLabel.toHtmlEscaped() + QStringLiteral(":</strong> ") +
            report.capturedAtUtcIso.toHtmlEscaped() + QStringLiteral("</div>\n"
        "<div><strong>") + scoreLabel.toHtmlEscaped() + QStringLiteral(":</strong> <span class=\"score\">") +
            QString::number(report.score) + QStringLiteral(" / 100</span></div>\n"
        "</div>\n"
        "<p><strong>") + summaryLabel.toHtmlEscaped() + QStringLiteral(":</strong> ") +
            report.summary.toHtmlEscaped() + QStringLiteral("</p>\n");

    if (!report.error.isEmpty()) {
        html += QStringLiteral("<p class=\"badge badge-crit\">") + report.error.toHtmlEscaped() + QStringLiteral("</p>\n");
    }

    html += QStringLiteral(
        "</div>\n"
        "<table>\n"
        "<thead><tr><th>") + colSev.toHtmlEscaped() + QStringLiteral("</th><th>") +
            colCat.toHtmlEscaped() + QStringLiteral("</th><th>") +
            colTitle.toHtmlEscaped() + QStringLiteral("</th><th>") +
            colMetric.toHtmlEscaped() + QStringLiteral("</th><th>") +
            colDetail.toHtmlEscaped() + QStringLiteral("</th><th>") +
            colRec.toHtmlEscaped() + QStringLiteral("</th></tr></thead>\n"
        "<tbody>\n");

    for (const auto &f : report.findings) {
        html += QStringLiteral("<tr><td><span class=\"badge ") + severityHtmlBadgeClass(f.severity) +
                QStringLiteral("\">") + inspectionSeverityLabel(f.severity).toHtmlEscaped() +
                QStringLiteral("</span></td><td>") + inspectionCategoryLabel(f.category).toHtmlEscaped() +
                QStringLiteral("</td><td>") + f.title.toHtmlEscaped() +
                QStringLiteral("</td><td>") + f.metricValue.toHtmlEscaped() +
                QStringLiteral("</td><td>") + f.detail.toHtmlEscaped() +
                QStringLiteral("</td><td>") + f.recommendation.toHtmlEscaped() +
                QStringLiteral("</td></tr>\n");
    }

    html += QStringLiteral("</tbody>\n</table>\n</body>\n</html>\n");
    return html;
}

QString buildHealthInspectionAiPrompt(const HealthInspectionReport &report) {
    QStringList lines;
    lines.append(quesail::trText(QStringLiteral("请作为资深数据库运维与性能调优专家，基于以下自动健康巡检结果进行根因分析，并给出按优先级排序的只读排查 SQL 与低风险修复建议（注意不要假设或请求明文密码）：")));
    lines.append(QString());
    lines.append(quesail::trText(QStringLiteral("连接名称: %1"))
                     .arg(report.connectionName.isEmpty() ? QStringLiteral("-") : report.connectionName));
    lines.append(quesail::trText(QStringLiteral("数据库引擎: %1")).arg(databaseKindName(report.driver)));
    lines.append(quesail::trText(QStringLiteral("巡检时间 (UTC): %1")).arg(report.capturedAtUtcIso));
    lines.append(quesail::trText(QStringLiteral("健康评分: %1/100")).arg(report.score));
    lines.append(quesail::trText(QStringLiteral("巡检摘要: %1")).arg(report.summary));
    if (!report.error.isEmpty())
        lines.append(quesail::trText(QStringLiteral("异常信息: %1")).arg(report.error));

    lines.append(QString());
    lines.append(quesail::trText(QStringLiteral("巡检发现项:")));
    for (const auto &f : report.findings) {
        lines.append(QStringLiteral("- %1 [%2] %3 | %4=%5 | %6 | %7")
                         .arg(severityTagText(f.severity),
                              inspectionCategoryLabel(f.category),
                              f.title,
                              quesail::trText(QStringLiteral("指标")),
                              f.metricValue,
                              f.detail,
                              f.recommendation));
    }
    return lines.join(QLatin1Char('\n'));
}

} // namespace quesail
