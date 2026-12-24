// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/oracle_dba_ops.hpp"

#include "quesail/i18n.hpp"
#include "quesail/oracle_dba.hpp"

#include <QRegularExpression>
#include <QStringList>
#include <QVariant>

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMinRows = 1;
constexpr int kMaxRows = 500;
constexpr int kMaxDatafileMb = 32 * 1024 * 1024;

bool hasControlChars(const QString &value) {
    for (int i = 0; i < int(value.size()); ++i) {
        const ushort ch = value.at(i).unicode();
        if (ch < 0x20 || ch == 0x7f)
            return true;
    }
    return false;
}

QString validateIdent(const QString &raw, const QString &label) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (hasControlChars(trimmed) || trimmed.contains(QLatin1Char(';')) ||
        trimmed.contains(QLatin1Char('"')) || trimmed.contains(QLatin1Char('\'')) ||
        trimmed.contains(QStringLiteral("--")) || trimmed.contains(QStringLiteral("/*")) ||
        trimmed.contains(QStringLiteral("*/"))) {
        throw std::runtime_error(trText(QStringLiteral("%1包含非法字符")).arg(label).toStdString());
    }
    static const QRegularExpression kIdentRx(QStringLiteral("^[A-Za-z][A-Za-z0-9_$#]*$"));
    if (!kIdentRx.match(trimmed).hasMatch()) {
        throw std::runtime_error(trText(QStringLiteral("%1格式无效：%2")).arg(label, trimmed).toStdString());
    }
    return trimmed;
}

QString quoteIdent(const QString &raw, const QString &label) {
    QString ident = validateIdent(raw, label);
    ident.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + ident + QLatin1Char('"');
}

QString quoteLiteral(const QString &raw, const QString &label) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (hasControlChars(trimmed) || trimmed.contains(QLatin1Char(';'))) {
        throw std::runtime_error(trText(QStringLiteral("%1包含非法字符")).arg(label).toStdString());
    }
    QString escaped = trimmed;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString validateRmanText(const QString &raw, const QString &label, bool allowEmpty) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        if (allowEmpty)
            return {};
        throw std::runtime_error(trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (hasControlChars(trimmed) || trimmed.contains(QLatin1Char(';')) ||
        trimmed.contains(QLatin1Char('\'')) || trimmed.contains(QLatin1Char('"'))) {
        throw std::runtime_error(trText(QStringLiteral("%1包含非法字符")).arg(label).toStdString());
    }
    if (trimmed.contains(QStringLiteral("PASSWORD"), Qt::CaseInsensitive) ||
        trimmed.contains(QStringLiteral("IDENTIFIED"), Qt::CaseInsensitive) ||
        trimmed.contains(QStringLiteral("TARGET "), Qt::CaseInsensitive)) {
        throw std::runtime_error(trText(QStringLiteral("%1禁止包含凭据或连接口令")).arg(label).toStdString());
    }
    return trimmed;
}

int findCol(const QueryResult &result, const QStringList &candidates, int fallback = -1) {
    for (int i = 0; i < int(candidates.size()); ++i) {
        const QString &cand = candidates.at(i);
        for (int c = 0; c < int(result.columns.size()); ++c) {
            if (result.columns.at(c).trimmed().compare(cand, Qt::CaseInsensitive) == 0)
                return c;
        }
    }
    return fallback;
}

QString cellStr(const QVector<QVariant> &row, int idx) {
    if (idx < 0 || idx >= int(row.size()))
        return {};
    const QVariant &v = row.at(idx);
    if (!v.isValid() || v.isNull())
        return {};
    return v.toString().trimmed();
}

qint64 cellInt64(const QVector<QVariant> &row, int idx) {
    if (idx < 0 || idx >= int(row.size()))
        return 0;
    const QVariant &v = row.at(idx);
    if (!v.isValid() || v.isNull())
        return 0;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    return ok ? n : static_cast<qint64>(v.toDouble());
}

double cellDouble(const QVector<QVariant> &row, int idx) {
    if (idx < 0 || idx >= int(row.size()))
        return 0.0;
    const QVariant &v = row.at(idx);
    if (!v.isValid() || v.isNull())
        return 0.0;
    bool ok = false;
    const double d = v.toDouble(&ok);
    return (ok && std::isfinite(d)) ? d : 0.0;
}

bool cellBool(const QVector<QVariant> &row, int idx) {
    const QString s = cellStr(row, idx).toUpper();
    return s == QLatin1String("YES") || s == QLatin1String("Y") ||
           s == QLatin1String("TRUE") || s == QLatin1String("1");
}

} // namespace

// ---------------------------------------------------------------------------
// 1. Tablespaces & Datafiles
// ---------------------------------------------------------------------------

QString buildOracleTablespacesSql() {
    return QStringLiteral(
        "SELECT\n"
        "    ts.TABLESPACE_NAME,\n"
        "    df.FILE_NAME,\n"
        "    ROUND(df.BYTES / 1048576, 2) AS TOTAL_MB,\n"
        "    ROUND((df.BYTES - COALESCE(fs.FREE_BYTES, 0)) / 1048576, 2) AS USED_MB,\n"
        "    ROUND(COALESCE(fs.FREE_BYTES, 0) / 1048576, 2) AS FREE_MB,\n"
        "    CASE WHEN df.BYTES > 0\n"
        "         THEN ROUND(((df.BYTES - COALESCE(fs.FREE_BYTES, 0)) * 100) / df.BYTES, 2)\n"
        "         ELSE 0 END AS USED_PCT,\n"
        "    COALESCE(df.AUTOEXTENSIBLE, 'NO') AS AUTOEXTENSIBLE,\n"
        "    COALESCE(ts.CONTENTS, 'PERMANENT') AS CONTENTS,\n"
        "    COALESCE(ts.STATUS, 'ONLINE') AS STATUS\n"
        "FROM DBA_TABLESPACES ts\n"
        "LEFT JOIN DBA_DATA_FILES df ON df.TABLESPACE_NAME = ts.TABLESPACE_NAME\n"
        "LEFT JOIN (\n"
        "    SELECT FILE_ID, SUM(BYTES) AS FREE_BYTES\n"
        "    FROM DBA_FREE_SPACE\n"
        "    GROUP BY FILE_ID\n"
        ") fs ON fs.FILE_ID = df.FILE_ID\n"
        "ORDER BY USED_PCT DESC, ts.TABLESPACE_NAME ASC\n"
        "FETCH FIRST 200 ROWS ONLY");
}

QVector<OracleTablespaceUsageEntry> parseOracleTablespaces(const QueryResult &result) {
    QVector<OracleTablespaceUsageEntry> out;
    const int tsCol = findCol(result, QStringList{QStringLiteral("TABLESPACE_NAME")}, 0);
    const int fileCol = findCol(result, QStringList{QStringLiteral("FILE_NAME")}, 1);
    const int totalCol = findCol(result, QStringList{QStringLiteral("TOTAL_MB")}, 2);
    const int usedCol = findCol(result, QStringList{QStringLiteral("USED_MB")}, 3);
    const int freeCol = findCol(result, QStringList{QStringLiteral("FREE_MB")}, 4);
    const int pctCol = findCol(result, QStringList{QStringLiteral("USED_PCT"), QStringLiteral("USED_PERCENT")}, 5);
    const int autoCol = findCol(result, QStringList{QStringLiteral("AUTOEXTENSIBLE")}, 6);
    const int contentsCol = findCol(result, QStringList{QStringLiteral("CONTENTS")}, 7);
    const int statusCol = findCol(result, QStringList{QStringLiteral("STATUS")}, 8);

    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        OracleTablespaceUsageEntry entry;
        entry.tablespaceName = cellStr(row, tsCol);
        entry.fileName = cellStr(row, fileCol);
        entry.totalMb = std::max(0.0, cellDouble(row, totalCol));
        entry.usedMb = std::max(0.0, cellDouble(row, usedCol));
        entry.freeMb = std::max(0.0, cellDouble(row, freeCol));
        entry.usedPercent = std::clamp(cellDouble(row, pctCol), 0.0, 100.0);
        entry.autoExtensible = cellBool(row, autoCol);
        entry.contents = cellStr(row, contentsCol);
        entry.status = cellStr(row, statusCol);
        if (!entry.tablespaceName.isEmpty())
            out.append(entry);
    }
    return out;
}

QString buildOracleAddDatafileSql(const QString &tablespaceName,
                                  const QString &filePath,
                                  int sizeMb,
                                  bool autoExtend,
                                  int nextMb,
                                  int maxSizeMb) {
    const QString ts = quoteIdent(tablespaceName, trText(QStringLiteral("表空间名")));
    const QString path = quoteLiteral(filePath, trText(QStringLiteral("数据文件路径")));
    if (sizeMb <= 0 || sizeMb > kMaxDatafileMb) {
        throw std::runtime_error(
            trText(QStringLiteral("数据文件大小必须在 1 MB 到 %1 MB 之间")).arg(kMaxDatafileMb).toStdString());
    }
    QString sql = QStringLiteral("ALTER TABLESPACE %1 ADD DATAFILE %2 SIZE %3M")
                      .arg(ts, path)
                      .arg(sizeMb);
    if (autoExtend) {
        if (nextMb <= 0 || nextMb > kMaxDatafileMb) {
            throw std::runtime_error(
                trText(QStringLiteral("自动扩展增量必须在 1 MB 到 %1 MB 之间")).arg(kMaxDatafileMb).toStdString());
        }
        sql += QStringLiteral(" AUTOEXTEND ON NEXT %1M").arg(nextMb);
        if (maxSizeMb > 0) {
            if (maxSizeMb < sizeMb || maxSizeMb > kMaxDatafileMb) {
                throw std::runtime_error(
                    trText(QStringLiteral("最大容量必须大于等于初始大小且不超过 %1 MB")).arg(kMaxDatafileMb).toStdString());
            }
            sql += QStringLiteral(" MAXSIZE %1M").arg(maxSizeMb);
        } else {
            sql += QStringLiteral(" MAXSIZE UNLIMITED");
        }
    } else {
        sql += QStringLiteral(" AUTOEXTEND OFF");
    }
    return sql;
}

QString buildOracleResizeDatafileSql(const QString &filePath, int newSizeMb) {
    const QString path = quoteLiteral(filePath, trText(QStringLiteral("数据文件路径")));
    if (newSizeMb <= 0 || newSizeMb > kMaxDatafileMb) {
        throw std::runtime_error(
            trText(QStringLiteral("目标大小必须在 1 MB 到 %1 MB 之间")).arg(kMaxDatafileMb).toStdString());
    }
    return QStringLiteral("ALTER DATABASE DATAFILE %1 RESIZE %2M").arg(path).arg(newSizeMb);
}

// ---------------------------------------------------------------------------
// 2. Scheduler Jobs (DBA_SCHEDULER_JOBS)
// ---------------------------------------------------------------------------

QString buildOracleSchedulerJobsSql(const QString &ownerSchema, int limit) {
    const int n = std::clamp(limit, kMinRows, kMaxRows);
    QString whereClause;
    if (!ownerSchema.trimmed().isEmpty()) {
        const QString owner = quoteLiteral(ownerSchema.toUpper(), trText(QStringLiteral("Owner")));
        whereClause = QStringLiteral("WHERE OWNER = %1\n").arg(owner);
    }
    return QStringLiteral(
               "SELECT\n"
               "    OWNER,\n"
               "    JOB_NAME,\n"
               "    COALESCE(JOB_TYPE, '') AS JOB_TYPE,\n"
               "    COALESCE(STATE, '') AS STATE,\n"
               "    COALESCE(ENABLED, 'FALSE') AS ENABLED,\n"
               "    COALESCE(TO_CHAR(LAST_START_DATE, 'YYYY-MM-DD HH24:MI:SS'), '') AS LAST_START_DATE,\n"
               "    COALESCE(TO_CHAR(NEXT_RUN_DATE, 'YYYY-MM-DD HH24:MI:SS'), '') AS NEXT_RUN_DATE,\n"
               "    COALESCE(RUN_COUNT, 0) AS RUN_COUNT,\n"
               "    COALESCE(FAILURE_COUNT, 0) AS FAILURE_COUNT\n"
               "FROM DBA_SCHEDULER_JOBS\n"
               "%1"
               "ORDER BY OWNER ASC, JOB_NAME ASC\n"
               "FETCH FIRST %2 ROWS ONLY")
        .arg(whereClause)
        .arg(n);
}

QVector<OracleSchedulerJobEntry> parseOracleSchedulerJobs(const QueryResult &result) {
    QVector<OracleSchedulerJobEntry> out;
    const int ownerCol = findCol(result, QStringList{QStringLiteral("OWNER")}, 0);
    const int nameCol = findCol(result, QStringList{QStringLiteral("JOB_NAME")}, 1);
    const int typeCol = findCol(result, QStringList{QStringLiteral("JOB_TYPE")}, 2);
    const int stateCol = findCol(result, QStringList{QStringLiteral("STATE")}, 3);
    const int enabledCol = findCol(result, QStringList{QStringLiteral("ENABLED")}, 4);
    const int lastCol = findCol(result, QStringList{QStringLiteral("LAST_START_DATE")}, 5);
    const int nextCol = findCol(result, QStringList{QStringLiteral("NEXT_RUN_DATE")}, 6);
    const int runCol = findCol(result, QStringList{QStringLiteral("RUN_COUNT")}, 7);
    const int failCol = findCol(result, QStringList{QStringLiteral("FAILURE_COUNT")}, 8);

    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        OracleSchedulerJobEntry entry;
        entry.owner = cellStr(row, ownerCol);
        entry.jobName = cellStr(row, nameCol);
        entry.jobType = cellStr(row, typeCol);
        entry.state = cellStr(row, stateCol);
        entry.enabled = cellBool(row, enabledCol);
        entry.lastStartDate = cellStr(row, lastCol);
        entry.nextRunDate = cellStr(row, nextCol);
        entry.runCount = std::max<qint64>(0, cellInt64(row, runCol));
        entry.failureCount = std::max<qint64>(0, cellInt64(row, failCol));
        if (!entry.jobName.isEmpty())
            out.append(entry);
    }
    return out;
}

QString buildOracleSchedulerJobActionSql(const QString &owner,
                                         const QString &jobName,
                                         OracleSchedulerJobAction action) {
    const QString safeJob = validateIdent(jobName, trText(QStringLiteral("调度作业名")));
    QString fullName = safeJob;
    if (!owner.trimmed().isEmpty()) {
        const QString safeOwner = validateIdent(owner, trText(QStringLiteral("作业 Owner")));
        fullName = safeOwner + QLatin1Char('.') + safeJob;
    }
    QString proc;
    switch (action) {
    case OracleSchedulerJobAction::Run:
        proc = QStringLiteral("RUN_JOB");
        break;
    case OracleSchedulerJobAction::Enable:
        proc = QStringLiteral("ENABLE");
        break;
    case OracleSchedulerJobAction::Disable:
        proc = QStringLiteral("DISABLE");
        break;
    }
    return QStringLiteral("BEGIN DBMS_SCHEDULER.%1(name => '%2'); END;").arg(proc, fullName);
}

// ---------------------------------------------------------------------------
// 3. AWR / ASH Wait Events
// ---------------------------------------------------------------------------

QString buildOracleSystemWaitEventsSql(int limit) {
    const int n = std::clamp(limit, kMinRows, kMaxRows);
    return QStringLiteral(
               "SELECT\n"
               "    EVENT AS EVENT_NAME,\n"
               "    COALESCE(WAIT_CLASS, '') AS WAIT_CLASS,\n"
               "    COALESCE(TOTAL_WAITS, 0) AS TOTAL_WAITS,\n"
               "    ROUND(COALESCE(TIME_WAITED_MICRO, 0) / 1000.0, 2) AS TIME_WAITED_MS,\n"
               "    ROUND(COALESCE(AVERAGE_WAIT, 0) * 10.0, 2) AS AVG_WAIT_MS\n"
               "FROM V$SYSTEM_EVENT\n"
               "WHERE WAIT_CLASS <> 'Idle'\n"
               "ORDER BY TIME_WAITED_MICRO DESC\n"
               "FETCH FIRST %1 ROWS ONLY")
        .arg(n);
}

QString buildOracleAshWaitSummarySql(int minutesBack, int limit) {
    const int mins = std::clamp(minutesBack, 1, 1440);
    const int n = std::clamp(limit, kMinRows, kMaxRows);
    return QStringLiteral(
               "SELECT\n"
               "    COALESCE(EVENT, 'ON CPU') AS EVENT_NAME,\n"
               "    COALESCE(WAIT_CLASS, 'CPU') AS WAIT_CLASS,\n"
               "    COUNT(*) AS TOTAL_WAITS,\n"
               "    COUNT(*) * 1000 AS TIME_WAITED_MS,\n"
               "    1000 AS AVG_WAIT_MS\n"
               "FROM V$ACTIVE_SESSION_HISTORY\n"
               "WHERE SAMPLE_TIME >= SYSDATE - (%1 / 1440)\n"
               "GROUP BY COALESCE(EVENT, 'ON CPU'), COALESCE(WAIT_CLASS, 'CPU')\n"
               "ORDER BY TOTAL_WAITS DESC\n"
               "FETCH FIRST %2 ROWS ONLY")
        .arg(mins)
        .arg(n);
}

QVector<OracleWaitEventEntry> parseOracleWaitEvents(const QueryResult &result,
                                                    const QString &source) {
    QVector<OracleWaitEventEntry> out;
    const int nameCol = findCol(result, QStringList{QStringLiteral("EVENT_NAME"), QStringLiteral("EVENT")}, 0);
    const int classCol = findCol(result, QStringList{QStringLiteral("WAIT_CLASS")}, 1);
    const int waitsCol = findCol(result, QStringList{QStringLiteral("TOTAL_WAITS"), QStringLiteral("SAMPLES")}, 2);
    const int timeCol = findCol(result, QStringList{QStringLiteral("TIME_WAITED_MS")}, 3);
    const int avgCol = findCol(result, QStringList{QStringLiteral("AVG_WAIT_MS")}, 4);

    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        OracleWaitEventEntry entry;
        entry.eventName = cellStr(row, nameCol);
        entry.waitClass = cellStr(row, classCol);
        entry.totalWaits = std::max<qint64>(0, cellInt64(row, waitsCol));
        entry.timeWaitedMs = std::max(0.0, cellDouble(row, timeCol));
        entry.avgWaitMs = std::max(0.0, cellDouble(row, avgCol));
        entry.source = source;
        if (!entry.eventName.isEmpty())
            out.append(entry);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 4. RMAN Backup Wizard (credential-free script generator)
// ---------------------------------------------------------------------------

QString buildOracleRmanBackupScript(const OracleRmanBackupOptions &opt) {
    const int channels = std::clamp(opt.channels, 1, 16);
    const int retention = std::clamp(opt.retentionRecoveryWindowDays, 1, 3650);
    const QString format = validateRmanText(opt.formatPattern, trText(QStringLiteral("RMAN 备份路径模板")), true);
    const QString tag = validateRmanText(opt.tag, trText(QStringLiteral("RMAN 备份标签")), true);

    QStringList lines;
    lines.append(trText(QStringLiteral("# 使用 OS 认证或 Oracle Wallet 连接 RMAN，禁止在脚本中写入明文密码")));
    lines.append(QStringLiteral("# rman target /"));
    lines.append(QStringLiteral("CONFIGURE RETENTION POLICY TO RECOVERY WINDOW OF %1 DAYS;").arg(retention));
    if (opt.includeControlFile) {
        lines.append(QStringLiteral("CONFIGURE CONTROLFILE AUTOBACKUP ON;"));
    }
    lines.append(QStringLiteral("RUN {"));
    for (int i = 1; i <= channels; ++i) {
        lines.append(QStringLiteral("    ALLOCATE CHANNEL ch%1 DEVICE TYPE DISK;").arg(i));
    }

    QString backupCmd;
    if (opt.validateOnly) {
        backupCmd = QStringLiteral("    BACKUP VALIDATE");
    } else if (opt.compressedBackupset) {
        backupCmd = QStringLiteral("    BACKUP AS COMPRESSED BACKUPSET");
    } else {
        backupCmd = QStringLiteral("    BACKUP");
    }

    switch (opt.level) {
    case OracleRmanBackupLevel::Full:
        backupCmd += QStringLiteral(" DATABASE");
        break;
    case OracleRmanBackupLevel::IncrementalLevel0:
        backupCmd += QStringLiteral(" INCREMENTAL LEVEL 0 DATABASE");
        break;
    case OracleRmanBackupLevel::IncrementalLevel1:
        backupCmd += QStringLiteral(" INCREMENTAL LEVEL 1 DATABASE");
        break;
    }

    if (!format.isEmpty()) {
        backupCmd += QStringLiteral(" FORMAT '%1'").arg(format);
    }
    if (!tag.isEmpty()) {
        backupCmd += QStringLiteral(" TAG '%1'").arg(tag);
    }
    if (opt.includeArchiveLog) {
        backupCmd += QStringLiteral(" PLUS ARCHIVELOG");
        if (opt.deleteInputArchiveLog && !opt.validateOnly) {
            backupCmd += QStringLiteral(" DELETE INPUT");
        }
    }
    backupCmd += QLatin1Char(';');
    lines.append(backupCmd);

    if (!opt.validateOnly) {
        lines.append(QStringLiteral("    DELETE NOPROMPT OBSOLETE;"));
    }
    for (int i = 1; i <= channels; ++i) {
        lines.append(QStringLiteral("    RELEASE CHANNEL ch%1;").arg(i));
    }
    lines.append(QStringLiteral("}"));
    return lines.join(QLatin1Char('\n'));
}

// ---------------------------------------------------------------------------
// 5. Bounded live fetch helpers
// ---------------------------------------------------------------------------

QVector<OracleTablespaceUsageEntry> fetchOracleTablespaces(const ConnectionProfile &profile,
                                                           const Cancellation &cancel,
                                                           QString *errorOut) {
    try {
        const QueryResult res = executeOracleDbaSql(profile, buildOracleTablespacesSql(), cancel);
        if (res.cancelled) {
            if (errorOut)
                *errorOut = trText(QStringLiteral("操作已取消"));
            return {};
        }
        if (!res.error.isEmpty()) {
            if (errorOut)
                *errorOut = res.error;
            return {};
        }
        return parseOracleTablespaces(res);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
}

QVector<OracleSchedulerJobEntry> fetchOracleSchedulerJobs(const ConnectionProfile &profile,
                                                          const QString &ownerSchema,
                                                          int limit,
                                                          const Cancellation &cancel,
                                                          QString *errorOut) {
    try {
        const QueryResult res = executeOracleDbaSql(
            profile, buildOracleSchedulerJobsSql(ownerSchema, limit), cancel);
        if (res.cancelled) {
            if (errorOut)
                *errorOut = trText(QStringLiteral("操作已取消"));
            return {};
        }
        if (!res.error.isEmpty()) {
            if (errorOut)
                *errorOut = res.error;
            return {};
        }
        return parseOracleSchedulerJobs(res);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
}

QVector<OracleWaitEventEntry> fetchOracleSystemWaitEvents(const ConnectionProfile &profile,
                                                          int limit,
                                                          const Cancellation &cancel,
                                                          QString *errorOut) {
    try {
        const QueryResult res = executeOracleDbaSql(
            profile, buildOracleSystemWaitEventsSql(limit), cancel);
        if (res.cancelled) {
            if (errorOut)
                *errorOut = trText(QStringLiteral("操作已取消"));
            return {};
        }
        if (!res.error.isEmpty()) {
            if (errorOut)
                *errorOut = res.error;
            return {};
        }
        return parseOracleWaitEvents(res, QStringLiteral("SYSTEM_EVENT"));
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
}

QVector<OracleWaitEventEntry> fetchOracleAshWaitSummary(const ConnectionProfile &profile,
                                                        int minutesBack,
                                                        int limit,
                                                        const Cancellation &cancel,
                                                        QString *errorOut) {
    try {
        const QueryResult res = executeOracleDbaSql(
            profile, buildOracleAshWaitSummarySql(minutesBack, limit), cancel);
        if (res.cancelled) {
            if (errorOut)
                *errorOut = trText(QStringLiteral("操作已取消"));
            return {};
        }
        if (!res.error.isEmpty()) {
            if (errorOut)
                *errorOut = res.error;
            return {};
        }
        return parseOracleWaitEvents(res, QStringLiteral("ASH"));
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
}

} // namespace quesail
