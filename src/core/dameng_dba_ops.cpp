// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/dameng_dba_ops.hpp"

#include "quesail/dameng_dba.hpp"
#include "quesail/i18n.hpp"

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
constexpr int kMaxDatafileMb = 16 * 1024 * 1024;

QString validateIdent(const QString &raw, const QString &label) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (int(trimmed.size()) > 128) {
        throw std::runtime_error(trText(QStringLiteral("%1长度不能超过 128 个字符")).arg(label).toStdString());
    }
    static const QRegularExpression kIdentRx(QStringLiteral("^[A-Za-z_][A-Za-z0-9_$#]*$"));
    if (!kIdentRx.match(trimmed).hasMatch()) {
        throw std::runtime_error(trText(QStringLiteral("%1包含非法字符：%2")).arg(label, trimmed).toStdString());
    }
    return trimmed;
}

QString quoteIdent(const QString &raw, const QString &label) {
    QString ident = validateIdent(raw, label);
    ident.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + ident + QLatin1Char('"');
}

QString validateSafeSingleLine(const QString &raw, const QString &label) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    for (int i = 0; i < int(trimmed.size()); ++i) {
        const ushort ch = trimmed.at(i).unicode();
        if (ch < 0x20 || ch == 0x7f || ch == ';') {
            throw std::runtime_error(trText(QStringLiteral("%1包含不安全字符")).arg(label).toStdString());
        }
    }
    return trimmed;
}

QString quoteStringLiteral(const QString &raw, const QString &label) {
    QString val = validateSafeSingleLine(raw, label);
    val.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + val + QLatin1Char('\'');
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
    if (s == QLatin1String("Y") || s == QLatin1String("YES") || s == QLatin1String("TRUE") ||
        s == QLatin1String("1") || s == QLatin1String("ENABLED")) {
        return true;
    }
    return cellInt64(row, idx) != 0 && s != QLatin1String("N") && s != QLatin1String("NO");
}

} // namespace

// ---------------------------------------------------------------------------
// 1. DM8 SYSJOB Jobs
// ---------------------------------------------------------------------------

QString buildDamengJobsSql(int limit) {
    const int n = std::clamp(limit, kMinRows, kMaxRows);
    return QStringLiteral(
               "SELECT\n"
               "    j.ID AS JOB_ID,\n"
               "    j.NAME AS JOB_NAME,\n"
               "    j.ENABLE AS ENABLED,\n"
               "    COALESCE(j.CREATOR, '') AS CREATOR,\n"
               "    COALESCE(TO_CHAR(h.START_TIME, 'YYYY-MM-DD HH24:MI:SS'), '') AS LAST_RUN_TIME,\n"
               "    COALESCE(h.ERRCODE, 0) AS LAST_ERRCODE,\n"
               "    COALESCE(h.ERRINFO, '') AS LAST_ERROR_MESSAGE,\n"
               "    COALESCE(j.DESCRIBE, '') AS DESCRIPTION\n"
               "FROM SYSJOB.SYSJOBS j\n"
               "LEFT JOIN (\n"
               "    SELECT NAME, START_TIME, ERRCODE, ERRINFO,\n"
               "           ROW_NUMBER() OVER (PARTITION BY NAME ORDER BY EXEC_ID DESC) AS RN\n"
               "    FROM SYSJOB.SYSJOBHISTORIES\n"
               ") h ON h.NAME = j.NAME AND h.RN = 1\n"
               "ORDER BY j.NAME ASC\n"
               "FETCH FIRST %1 ROWS ONLY;")
        .arg(n);
}

QVector<DamengJobEntry> parseDamengJobs(const QueryResult &result) {
    QVector<DamengJobEntry> out;
    const int idCol = findCol(result, QStringList{QStringLiteral("JOB_ID"), QStringLiteral("ID")}, 0);
    const int nameCol = findCol(result, QStringList{QStringLiteral("JOB_NAME"), QStringLiteral("NAME")}, 1);
    const int enabledCol = findCol(result, QStringList{QStringLiteral("ENABLED"), QStringLiteral("ENABLE")}, 2);
    const int creatorCol = findCol(result, QStringList{QStringLiteral("CREATOR")}, 3);
    const int timeCol = findCol(result, QStringList{QStringLiteral("LAST_RUN_TIME"), QStringLiteral("START_TIME")}, 4);
    const int statusCol = findCol(result, QStringList{QStringLiteral("LAST_ERRCODE"), QStringLiteral("LAST_RUN_STATUS"), QStringLiteral("STATUS")}, 5);
    const int errCol = findCol(result, QStringList{QStringLiteral("LAST_ERROR_MESSAGE"), QStringLiteral("ERRINFO")}, 6);
    const int descCol = findCol(result, QStringList{QStringLiteral("DESCRIPTION"), QStringLiteral("DESCRIBE")}, 7);

    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        DamengJobEntry entry;
        entry.jobId = cellInt64(row, idCol);
        entry.name = cellStr(row, nameCol);
        entry.enabled = cellBool(row, enabledCol);
        entry.creator = cellStr(row, creatorCol);
        entry.lastRunTime = cellStr(row, timeCol);
        const QString rawStatus = cellStr(row, statusCol);
        bool ok = false;
        const int code = rawStatus.toInt(&ok);
        if (ok) {
            entry.lastRunStatus = (code == 0) ? QStringLiteral("SUCCEEDED")
                                              : QStringLiteral("FAILED (%1)").arg(code);
        } else {
            entry.lastRunStatus = rawStatus.isEmpty() ? QStringLiteral("UNKNOWN") : rawStatus.toUpper();
        }
        entry.lastErrorMessage = cellStr(row, errCol);
        entry.description = cellStr(row, descCol);
        if (!entry.name.isEmpty() || entry.jobId > 0)
            out.append(entry);
    }
    return out;
}

QString buildDamengRunJobSql(qint64 jobId) {
    if (jobId <= 0) {
        throw std::runtime_error(trText(QStringLiteral("作业 ID 必须为正整数")).toStdString());
    }
    return QStringLiteral("CALL DBMS_JOB.RUN(%1);").arg(jobId);
}

QString buildDamengStartJobSql(const QString &jobName) {
    const QString quoted = quoteStringLiteral(jobName, trText(QStringLiteral("SYSJOB 作业名")));
    return QStringLiteral("CALL SP_START_JOB(%1);").arg(quoted);
}

// ---------------------------------------------------------------------------
// 2. Tablespaces & Datafiles
// ---------------------------------------------------------------------------

QString buildDamengTablespacesSql() {
    return QStringLiteral(
        "SELECT\n"
        "    ts.TABLESPACE_NAME,\n"
        "    df.FILE_NAME,\n"
        "    ROUND(df.BYTES / 1048576.0, 2) AS TOTAL_MB,\n"
        "    ROUND((df.BYTES - COALESCE(df.USER_BYTES, 0)) / 1048576.0, 2) AS USED_MB,\n"
        "    ROUND(COALESCE(df.USER_BYTES, 0) / 1048576.0, 2) AS FREE_MB,\n"
        "    CASE WHEN df.BYTES > 0\n"
        "         THEN ROUND(((df.BYTES - COALESCE(df.USER_BYTES, 0)) * 100.0) / df.BYTES, 2)\n"
        "         ELSE 0 END AS USED_PCT,\n"
        "    COALESCE(df.AUTOEXTENSIBLE, 'NO') AS AUTOEXTENSIBLE,\n"
        "    COALESCE(ts.STATUS, 'ONLINE') AS STATUS\n"
        "FROM DBA_TABLESPACES ts\n"
        "LEFT JOIN DBA_DATA_FILES df ON df.TABLESPACE_NAME = ts.TABLESPACE_NAME\n"
        "ORDER BY USED_PCT DESC, ts.TABLESPACE_NAME ASC\n"
        "FETCH FIRST 200 ROWS ONLY;");
}

QVector<DamengTablespaceUsageEntry> parseDamengTablespaces(const QueryResult &result) {
    QVector<DamengTablespaceUsageEntry> out;
    const int tsCol = findCol(result, QStringList{QStringLiteral("TABLESPACE_NAME"), QStringLiteral("NAME")}, 0);
    const int fileCol = findCol(result, QStringList{QStringLiteral("FILE_NAME"), QStringLiteral("PATH")}, 1);
    const int totalCol = findCol(result, QStringList{QStringLiteral("TOTAL_MB")}, 2);
    const int usedCol = findCol(result, QStringList{QStringLiteral("USED_MB")}, 3);
    const int freeCol = findCol(result, QStringList{QStringLiteral("FREE_MB")}, 4);
    const int pctCol = findCol(result, QStringList{QStringLiteral("USED_PCT"), QStringLiteral("USED_PERCENT")}, 5);
    const int autoCol = findCol(result, QStringList{QStringLiteral("AUTOEXTENSIBLE")}, 6);
    const int statusCol = findCol(result, QStringList{QStringLiteral("STATUS")}, 7);

    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        DamengTablespaceUsageEntry entry;
        entry.tablespaceName = cellStr(row, tsCol);
        entry.fileName = cellStr(row, fileCol);
        entry.totalMb = std::max(0.0, cellDouble(row, totalCol));
        entry.usedMb = std::max(0.0, cellDouble(row, usedCol));
        entry.freeMb = std::max(0.0, cellDouble(row, freeCol));
        entry.usedPercent = std::clamp(cellDouble(row, pctCol), 0.0, 100.0);
        entry.autoExtensible = cellBool(row, autoCol);
        entry.status = cellStr(row, statusCol);
        if (!entry.tablespaceName.isEmpty())
            out.append(entry);
    }
    return out;
}

QString buildDamengAddDatafileSql(const QString &tablespaceName,
                                  const QString &filePath,
                                  int sizeMb,
                                  bool autoExtend,
                                  int nextMb,
                                  int maxSizeMb) {
    const QString ts = quoteIdent(tablespaceName, trText(QStringLiteral("表空间名")));
    const QString path = quoteStringLiteral(filePath, trText(QStringLiteral("数据文件路径")));
    if (sizeMb <= 0 || sizeMb > kMaxDatafileMb) {
        throw std::runtime_error(
            trText(QStringLiteral("数据文件大小必须在 1 MB 到 %1 MB 之间")).arg(kMaxDatafileMb).toStdString());
    }
    QString sql = QStringLiteral("ALTER TABLESPACE %1 ADD DATAFILE %2 SIZE %3")
                      .arg(ts, path)
                      .arg(sizeMb);
    if (autoExtend) {
        if (nextMb <= 0 || nextMb > kMaxDatafileMb) {
            throw std::runtime_error(
                trText(QStringLiteral("自动扩展增量必须在 1 MB 到 %1 MB 之间")).arg(kMaxDatafileMb).toStdString());
        }
        sql += QStringLiteral(" AUTOEXTEND ON NEXT %1").arg(nextMb);
        if (maxSizeMb > 0) {
            if (maxSizeMb < sizeMb || maxSizeMb > kMaxDatafileMb) {
                throw std::runtime_error(
                    trText(QStringLiteral("最大容量必须大于等于初始大小且不超过 %1 MB")).arg(kMaxDatafileMb).toStdString());
            }
            sql += QStringLiteral(" MAXSIZE %1").arg(maxSizeMb);
        } else {
            sql += QStringLiteral(" MAXSIZE UNLIMITED");
        }
    } else {
        sql += QStringLiteral(" AUTOEXTEND OFF");
    }
    sql += QLatin1Char(';');
    return sql;
}

QString buildDamengResizeDatafileSql(const QString &filePath, int newSizeMb) {
    const QString path = quoteStringLiteral(filePath, trText(QStringLiteral("数据文件路径")));
    if (newSizeMb <= 0 || newSizeMb > kMaxDatafileMb) {
        throw std::runtime_error(
            trText(QStringLiteral("目标大小必须在 1 MB 到 %1 MB 之间")).arg(kMaxDatafileMb).toStdString());
    }
    return QStringLiteral("ALTER DATABASE DATAFILE %1 RESIZE %2;").arg(path).arg(newSizeMb);
}

// ---------------------------------------------------------------------------
// 3. Archive Log Management
// ---------------------------------------------------------------------------

QString buildDamengArchiveStatusSql() {
    return QStringLiteral("SELECT ARCH_NAME, ARCH_TYPE, ARCH_DEST, ARCH_STATUS FROM V$ARCH_STATUS;");
}

QString buildDamengArchivedLogsSql(int limit) {
    const int n = std::clamp(limit, kMinRows, kMaxRows);
    return QStringLiteral(
               "SELECT\n"
               "    SEQUENCE# AS SEQ_NO,\n"
               "    NAME AS ARCH_FILE,\n"
               "    DEST_ID AS ARCH_DIR,\n"
               "    TO_CHAR(FIRST_TIME, 'YYYY-MM-DD HH24:MI:SS') AS FIRST_TIME,\n"
               "    TO_CHAR(NEXT_TIME, 'YYYY-MM-DD HH24:MI:SS') AS NEXT_TIME,\n"
               "    ROUND(COALESCE(BLOCKS, 0) * COALESCE(BLOCK_SIZE, 512) / 1048576.0, 2) AS SIZE_MB,\n"
               "    COALESCE(STATUS, 'A') AS STATUS\n"
               "FROM V$ARCHIVED_LOG\n"
               "ORDER BY SEQUENCE# DESC\n"
               "FETCH FIRST %1 ROWS ONLY;")
        .arg(n);
}

QVector<DamengArchiveLogEntry> parseDamengArchivedLogs(const QueryResult &result) {
    QVector<DamengArchiveLogEntry> out;
    const int seqCol = findCol(result, QStringList{QStringLiteral("SEQ_NO"), QStringLiteral("SEQUENCE#"), QStringLiteral("SEQUENCE")}, 0);
    const int fileCol = findCol(result, QStringList{QStringLiteral("ARCH_FILE"), QStringLiteral("NAME")}, 1);
    const int dirCol = findCol(result, QStringList{QStringLiteral("ARCH_DIR"), QStringLiteral("DEST_ID")}, 2);
    const int firstCol = findCol(result, QStringList{QStringLiteral("FIRST_TIME")}, 3);
    const int nextCol = findCol(result, QStringList{QStringLiteral("NEXT_TIME")}, 4);
    const int sizeCol = findCol(result, QStringList{QStringLiteral("SIZE_MB")}, 5);
    const int statusCol = findCol(result, QStringList{QStringLiteral("STATUS")}, 6);

    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        DamengArchiveLogEntry entry;
        entry.sequence = cellInt64(row, seqCol);
        entry.archFile = cellStr(row, fileCol);
        entry.archDir = cellStr(row, dirCol);
        entry.firstTime = cellStr(row, firstCol);
        entry.nextTime = cellStr(row, nextCol);
        entry.sizeMb = std::max(0.0, cellDouble(row, sizeCol));
        entry.status = cellStr(row, statusCol);
        if (!entry.archFile.isEmpty() || entry.sequence > 0)
            out.append(entry);
    }
    return out;
}

QString buildDamengSwitchLogfileSql() {
    return QStringLiteral("ALTER SYSTEM SWITCH LOGFILE;");
}

QString buildDamengDeleteArchiveBeforeSql(const QString &beforeTime) {
    const QString cleaned = validateSafeSingleLine(beforeTime, trText(QStringLiteral("归档清理截止时间")));
    static const QRegularExpression kTimeRx(
        QStringLiteral("^\\d{4}-\\d{2}-\\d{2}[ T]\\d{2}:\\d{2}:\\d{2}$"));
    if (!kTimeRx.match(cleaned).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("截止时间格式必须为 YYYY-MM-DD HH:MM:SS")).toStdString());
    }
    return QStringLiteral("SELECT SF_ARCHIVELOG_DELETE_BEFORE_TIME(TO_DATE('%1', 'YYYY-MM-DD HH24:MI:SS'));")
        .arg(cleaned);
}

// ---------------------------------------------------------------------------
// 4. Bounded live fetch helpers
// ---------------------------------------------------------------------------

QVector<DamengJobEntry> fetchDamengJobs(const ConnectionProfile &profile,
                                        int limit,
                                        const Cancellation &cancel,
                                        QString *errorOut) {
    try {
        const QueryResult res = executeDamengDbaSql(profile, buildDamengJobsSql(limit), cancel);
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
        return parseDamengJobs(res);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
}

QVector<DamengTablespaceUsageEntry> fetchDamengTablespaces(const ConnectionProfile &profile,
                                                           const Cancellation &cancel,
                                                           QString *errorOut) {
    try {
        const QueryResult res = executeDamengDbaSql(profile, buildDamengTablespacesSql(), cancel);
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
        return parseDamengTablespaces(res);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
}

QVector<DamengArchiveLogEntry> fetchDamengArchivedLogs(const ConnectionProfile &profile,
                                                       int limit,
                                                       const Cancellation &cancel,
                                                       QString *errorOut) {
    try {
        const QueryResult res = executeDamengDbaSql(profile, buildDamengArchivedLogsSql(limit), cancel);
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
        return parseDamengArchivedLogs(res);
    } catch (const std::exception &e) {
        if (errorOut)
            *errorOut = QString::fromUtf8(e.what());
        return {};
    }
}

} // namespace quesail
