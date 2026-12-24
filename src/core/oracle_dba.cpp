// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/oracle_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QStringList>
#include <stdexcept>

namespace quesail {
namespace {

constexpr QueryLimits kOracleDbaLimits{200, 4 * 1024 * 1024, 32768, false};

bool hasUnsafeControlChar(const QString &value) {
    for (int i = 0; i < int(value.size()); ++i) {
        const ushort code = value.at(i).unicode();
        if (code < 0x20 || code == 0x7f)
            return true;
    }
    return false;
}

QString validateSimpleIdentifier(const QString &raw, const QString &label, bool allowDots = false) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 不能为空")).arg(label).toStdString());
    }
    if (hasUnsafeControlChar(trimmed) || trimmed.contains(QLatin1Char(';')) ||
        trimmed.contains(QLatin1Char('"')) || trimmed.contains(QLatin1Char('\'')) ||
        trimmed.contains(QStringLiteral("--")) || trimmed.contains(QStringLiteral("/*")) ||
        trimmed.contains(QStringLiteral("*/"))) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 包含非法字符")).arg(label).toStdString());
    }
    static const QRegularExpression kSimpleRx(QStringLiteral("^[A-Za-z][A-Za-z0-9_$#]*$"));
    static const QRegularExpression kDottedRx(
        QStringLiteral("^[A-Za-z][A-Za-z0-9_$#]*(?:\\.[A-Za-z][A-Za-z0-9_$#]*)*$"));
    const QRegularExpression &rx = allowDots ? kDottedRx : kSimpleRx;
    if (!rx.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 格式无效：%2")).arg(label, trimmed).toStdString());
    }
    return trimmed;
}

QString quoteOracleIdentifier(const QString &raw, const QString &label, bool allowDots = false) {
    const QString validated = validateSimpleIdentifier(raw, label, allowDots);
    if (!allowDots) {
        QString escaped = validated;
        escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + escaped + QLatin1Char('"');
    }
    const QStringList parts = validated.split(QLatin1Char('.'), Qt::KeepEmptyParts);
    QStringList quoted;
    for (int i = 0; i < int(parts.size()); ++i) {
        QString part = parts.at(i);
        part.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        quoted.append(QLatin1Char('"') + part + QLatin1Char('"'));
    }
    return quoted.join(QLatin1Char('.'));
}

QString quoteOracleRecycleBinIdentifier(const QString &raw) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        throw std::runtime_error(trText(QStringLiteral("回收站对象名不能为空")).toStdString());
    }
    if (hasUnsafeControlChar(trimmed) || trimmed.contains(QLatin1Char(';')) ||
        trimmed.contains(QLatin1Char('\'')) || trimmed.contains(QLatin1Char('"')) ||
        trimmed.contains(QStringLiteral("--")) || trimmed.contains(QStringLiteral("/*")) ||
        trimmed.contains(QStringLiteral("*/"))) {
        throw std::runtime_error(trText(QStringLiteral("回收站对象名包含非法字符")).toStdString());
    }
    static const QRegularExpression kBinRx(QStringLiteral("^[A-Za-z0-9_$#=/+.-]+$"));
    if (!kBinRx.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("回收站对象名格式无效：%1")).arg(trimmed).toStdString());
    }
    return QLatin1Char('"') + trimmed + QLatin1Char('"');
}

QString quoteOracleLiteral(const QString &raw, const QString &label) {
    if (raw.contains(QChar(0)) || raw.contains(QLatin1Char('\n')) || raw.contains(QLatin1Char('\r'))) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 包含非法控制字符")).arg(label).toStdString());
    }
    QString escaped = raw;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString validatePurgeObjectType(const QString &raw) {
    const QString upper = raw.trimmed().toUpper();
    if (upper.isEmpty() || upper == QLatin1String("TABLE"))
        return QStringLiteral("TABLE");
    if (upper == QLatin1String("INDEX"))
        return QStringLiteral("INDEX");
    if (upper == QLatin1String("TABLESPACE"))
        return QStringLiteral("TABLESPACE");
    throw std::runtime_error(
        trText(QStringLiteral("不支持的回收站清除对象类型：%1")).arg(raw).toStdString());
}

QString validateDataPumpLineValue(const QString &raw, const QString &label) {
    const QString trimmed = raw.trimmed();
    if (hasUnsafeControlChar(trimmed)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 包含非法换行或控制字符")).arg(label).toStdString());
    }
    if (trimmed.contains(QStringLiteral("PASSWORD"), Qt::CaseInsensitive) &&
        trimmed.contains(QLatin1Char('='))) {
        throw std::runtime_error(
            trText(QStringLiteral("%1 禁止包含明文密码参数")).arg(label).toStdString());
    }
    return trimmed;
}

QString shellQuoteSingle(const QString &value) {
    static const QRegularExpression kSafeBare(QStringLiteral("^[A-Za-z0-9_@./:+-]+$"));
    if (kSafeBare.match(value).hasMatch())
        return value;
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString cellText(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return {};
    const QVariant &v = row.at(index);
    if (!v.isValid() || v.isNull())
        return {};
    return v.toString().trimmed();
}

qint64 cellInt64(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return 0;
    const QVariant &v = row.at(index);
    if (!v.isValid() || v.isNull())
        return 0;
    bool ok = false;
    const qint64 n = v.toLongLong(&ok);
    if (ok)
        return n;
    return static_cast<qint64>(v.toDouble());
}

double cellDouble(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return 0.0;
    const QVariant &v = row.at(index);
    if (!v.isValid() || v.isNull())
        return 0.0;
    return v.toDouble();
}

void ensureNotCancelled(const Cancellation &cancel) {
    if (cancel && cancel->load()) {
        throw std::runtime_error(trText(QStringLiteral("操作已取消")).toStdString());
    }
}

QueryResult runBoundedOracleQuery(const ConnectionProfile &profile,
                                  const QString &sql,
                                  const Cancellation &cancel) {
    ensureNotCancelled(cancel);
    auto db = connectDatabase(profile);
    if (!db) {
        throw std::runtime_error(trText(QStringLiteral("无法建立 Oracle 数据库连接")).toStdString());
    }
    const Cancellation token = cancel ? cancel : cancellation();
    ensureNotCancelled(token);
    QueryResult res = db->execute(sql, kOracleDbaLimits, token);
    if (res.cancelled) {
        throw std::runtime_error(trText(QStringLiteral("操作已取消")).toStdString());
    }
    if (!res.error.isEmpty()) {
        throw std::runtime_error(res.error.toStdString());
    }
    return res;
}

} // namespace

// ---------------------------------------------------------------------------
// 1. CDB / PDB Multitenant Management
// ---------------------------------------------------------------------------

QString buildOracleCdbCheckSql() {
    return QStringLiteral("SELECT CDB, NAME, OPEN_MODE FROM V$DATABASE");
}

QString buildOraclePdbsSql() {
    return QStringLiteral(
        "SELECT CON_ID, NAME, OPEN_MODE, RESTRICTED, ROUND(TOTAL_SIZE/1048576), RECOVERY_STATUS "
        "FROM V$PDBS ORDER BY CON_ID");
}

OracleCdbInfo parseOracleCdbCheck(const QueryResult &result) {
    OracleCdbInfo info;
    if (result.rows.isEmpty())
        return info;
    const auto &row = result.rows.at(0);
    const QString cdbFlag = cellText(row, 0).toUpper();
    info.isCdb = (cdbFlag == QLatin1String("YES") || cdbFlag == QLatin1String("Y") ||
                  cdbFlag == QLatin1String("TRUE") || cdbFlag == QLatin1String("1"));
    info.name = cellText(row, 1);
    info.openMode = cellText(row, 2);
    return info;
}

QVector<OraclePdbEntry> parseOraclePdbs(const QueryResult &result) {
    QVector<OraclePdbEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        OraclePdbEntry entry;
        entry.conId = int(cellInt64(row, 0));
        entry.name = cellText(row, 1);
        entry.openMode = cellText(row, 2);
        entry.restricted = cellText(row, 3);
        entry.totalSizeMb = cellInt64(row, 4);
        entry.recoveryStatus = cellText(row, 5);
        if (!entry.name.isEmpty())
            out.append(entry);
    }
    return out;
}

QString buildOracleSetContainerSql(const QString &pdbName) {
    const QString safe = validateSimpleIdentifier(pdbName, trText(QStringLiteral("PDB 名称")));
    return QStringLiteral("ALTER SESSION SET CONTAINER = %1").arg(safe);
}

QString buildOraclePdbActionSql(const QString &pdbName, OraclePdbAction action) {
    const QString safe = validateSimpleIdentifier(pdbName, trText(QStringLiteral("PDB 名称")));
    switch (action) {
    case OraclePdbAction::OpenReadWrite:
        return QStringLiteral("ALTER PLUGGABLE DATABASE %1 OPEN READ WRITE").arg(safe);
    case OraclePdbAction::OpenReadOnly:
        return QStringLiteral("ALTER PLUGGABLE DATABASE %1 OPEN READ ONLY").arg(safe);
    case OraclePdbAction::CloseImmediate:
        return QStringLiteral("ALTER PLUGGABLE DATABASE %1 CLOSE IMMEDIATE").arg(safe);
    case OraclePdbAction::SaveState:
        return QStringLiteral("ALTER PLUGGABLE DATABASE %1 SAVE STATE").arg(safe);
    case OraclePdbAction::DiscardState:
        return QStringLiteral("ALTER PLUGGABLE DATABASE %1 DISCARD STATE").arg(safe);
    }
    throw std::runtime_error(trText(QStringLiteral("未知的 PDB 操作")).toStdString());
}

// ---------------------------------------------------------------------------
// 2. Enterprise Catalog Objects
// ---------------------------------------------------------------------------

QString buildOracleDbLinksSql(const QString &ownerSchema) {
    const QString trimmed = ownerSchema.trimmed();
    if (trimmed.isEmpty()) {
        return QStringLiteral(
            "SELECT OWNER, DB_LINK, USERNAME, HOST, CREATED "
            "FROM ALL_DB_LINKS ORDER BY OWNER, DB_LINK");
    }
    const QString safe = validateSimpleIdentifier(trimmed, trText(QStringLiteral("Schema 名称")));
    return QStringLiteral(
               "SELECT OWNER, DB_LINK, USERNAME, HOST, CREATED "
               "FROM ALL_DB_LINKS WHERE OWNER = %1 ORDER BY DB_LINK")
        .arg(quoteOracleLiteral(safe.toUpper(), trText(QStringLiteral("Schema 名称"))));
}

QVector<OracleDbLinkEntry> parseOracleDbLinks(const QueryResult &result) {
    QVector<OracleDbLinkEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        OracleDbLinkEntry entry;
        entry.owner = cellText(row, 0);
        entry.name = cellText(row, 1);
        entry.username = cellText(row, 2);
        entry.host = cellText(row, 3);
        entry.created = cellText(row, 4);
        if (!entry.name.isEmpty())
            out.append(entry);
    }
    return out;
}

QString buildOracleCreateDbLinkSql(const QString &name,
                                   const QString &username,
                                   const QString &connectString,
                                   bool isPublic) {
    const QString safeName =
        quoteOracleIdentifier(name, trText(QStringLiteral("DB Link 名称")), true);
    const QString safeUser =
        validateSimpleIdentifier(username, trText(QStringLiteral("远端用户名")));
    const QString trimmedConnect = connectString.trimmed();
    if (trimmedConnect.isEmpty()) {
        throw std::runtime_error(trText(QStringLiteral("连接字符串不能为空")).toStdString());
    }
    const QString safeConnect =
        quoteOracleLiteral(trimmedConnect, trText(QStringLiteral("连接字符串")));
    const QString scope = isPublic ? QStringLiteral("PUBLIC ") : QString();
    return QStringLiteral(
               "CREATE %1DATABASE LINK %2 CONNECT TO %3 IDENTIFIED BY \"<PASSWORD>\" USING %4")
        .arg(scope, safeName, safeUser, safeConnect);
}

QString buildOracleDropDbLinkSql(const QString &name, bool isPublic) {
    const QString safeName =
        quoteOracleIdentifier(name, trText(QStringLiteral("DB Link 名称")), true);
    const QString scope = isPublic ? QStringLiteral("PUBLIC ") : QString();
    return QStringLiteral("DROP %1DATABASE LINK %2").arg(scope, safeName);
}

QString buildOracleDirectoriesSql(const QString &ownerSchema) {
    const QString trimmed = ownerSchema.trimmed();
    if (trimmed.isEmpty()) {
        return QStringLiteral(
            "SELECT OWNER, DIRECTORY_NAME, DIRECTORY_PATH "
            "FROM ALL_DIRECTORIES ORDER BY OWNER, DIRECTORY_NAME");
    }
    const QString safe = validateSimpleIdentifier(trimmed, trText(QStringLiteral("Schema 名称")));
    return QStringLiteral(
               "SELECT OWNER, DIRECTORY_NAME, DIRECTORY_PATH "
               "FROM ALL_DIRECTORIES WHERE OWNER = %1 ORDER BY DIRECTORY_NAME")
        .arg(quoteOracleLiteral(safe.toUpper(), trText(QStringLiteral("Schema 名称"))));
}

QVector<OracleDirectoryEntry> parseOracleDirectories(const QueryResult &result) {
    QVector<OracleDirectoryEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        OracleDirectoryEntry entry;
        entry.owner = cellText(row, 0);
        entry.name = cellText(row, 1);
        entry.path = cellText(row, 2);
        if (!entry.name.isEmpty())
            out.append(entry);
    }
    return out;
}

QString buildOracleCreateDirectorySql(const QString &name, const QString &osPath) {
    const QString safeName =
        validateSimpleIdentifier(name, trText(QStringLiteral("Directory 名称")));
    const QString trimmedPath = osPath.trimmed();
    if (trimmedPath.isEmpty()) {
        throw std::runtime_error(trText(QStringLiteral("操作系统路径不能为空")).toStdString());
    }
    const QString safePath =
        quoteOracleLiteral(trimmedPath, trText(QStringLiteral("操作系统路径")));
    return QStringLiteral("CREATE OR REPLACE DIRECTORY %1 AS %2").arg(safeName, safePath);
}

QString buildOracleDropDirectorySql(const QString &name) {
    const QString safeName =
        validateSimpleIdentifier(name, trText(QStringLiteral("Directory 名称")));
    return QStringLiteral("DROP DIRECTORY %1").arg(safeName);
}

QString buildOracleMviewLogsSql(const QString &ownerSchema) {
    const QString trimmed = ownerSchema.trimmed();
    if (trimmed.isEmpty()) {
        return QStringLiteral(
            "SELECT LOG_OWNER, MASTER, LOG_TABLE, ROWIDS, PRIMARY_KEY, FILTER_COLUMNS "
            "FROM ALL_MVIEW_LOGS ORDER BY LOG_OWNER, MASTER");
    }
    const QString safe = validateSimpleIdentifier(trimmed, trText(QStringLiteral("Schema 名称")));
    return QStringLiteral(
               "SELECT LOG_OWNER, MASTER, LOG_TABLE, ROWIDS, PRIMARY_KEY, FILTER_COLUMNS "
               "FROM ALL_MVIEW_LOGS WHERE LOG_OWNER = %1 ORDER BY MASTER")
        .arg(quoteOracleLiteral(safe.toUpper(), trText(QStringLiteral("Schema 名称"))));
}

QVector<OracleMviewLogEntry> parseOracleMviewLogs(const QueryResult &result) {
    QVector<OracleMviewLogEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        OracleMviewLogEntry entry;
        entry.logOwner = cellText(row, 0);
        entry.master = cellText(row, 1);
        entry.logTable = cellText(row, 2);
        entry.rowIds = cellText(row, 3);
        entry.primaryKey = cellText(row, 4);
        entry.filterColumns = cellText(row, 5);
        if (!entry.master.isEmpty() || !entry.logTable.isEmpty())
            out.append(entry);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 3. Recycle Bin Flashback Management
// ---------------------------------------------------------------------------

QString buildOracleRecycleBinSql() {
    return QStringLiteral(
        "SELECT OBJECT_NAME, ORIGINAL_NAME, TYPE, OPERATION, DROPTIME, CAN_UNDROP, SPACE "
        "FROM USER_RECYCLEBIN ORDER BY DROPTIME DESC, ORIGINAL_NAME");
}

QVector<OracleRecycleBinEntry> parseOracleRecycleBin(const QueryResult &result) {
    QVector<OracleRecycleBinEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        OracleRecycleBinEntry entry;
        entry.objectName = cellText(row, 0);
        entry.originalName = cellText(row, 1);
        entry.type = cellText(row, 2);
        entry.operation = cellText(row, 3);
        entry.dropTime = cellText(row, 4);
        entry.canUndrop = cellText(row, 5);
        entry.spaceBlocks = cellInt64(row, 6);
        if (!entry.objectName.isEmpty())
            out.append(entry);
    }
    return out;
}

QString buildOracleFlashbackDropSql(const QString &objectName, const QString &renameTo) {
    const QString safeObject = quoteOracleRecycleBinIdentifier(objectName);
    const QString trimmedRename = renameTo.trimmed();
    if (trimmedRename.isEmpty()) {
        return QStringLiteral("FLASHBACK TABLE %1 TO BEFORE DROP").arg(safeObject);
    }
    const QString safeRename =
        quoteOracleIdentifier(trimmedRename, trText(QStringLiteral("重命名目标表名")));
    return QStringLiteral("FLASHBACK TABLE %1 TO BEFORE DROP RENAME TO %2")
        .arg(safeObject, safeRename);
}

QString buildOraclePurgeObjectSql(const QString &objectName, const QString &objectType) {
    const QString safeType = validatePurgeObjectType(objectType);
    const QString safeObject = quoteOracleRecycleBinIdentifier(objectName);
    return QStringLiteral("PURGE %1 %2").arg(safeType, safeObject);
}

QString buildOraclePurgeRecycleBinSql(bool dbaRecycleBin) {
    return dbaRecycleBin ? QStringLiteral("PURGE DBA_RECYCLEBIN")
                         : QStringLiteral("PURGE RECYCLEBIN");
}

// ---------------------------------------------------------------------------
// 4. Top SQL Diagnostics & Data Pump
// ---------------------------------------------------------------------------

QString buildOracleTopSqlQuery(int limit, const QString &sortBy) {
    const int boundedLimit = limit < 1 ? 1 : (limit > 200 ? 200 : limit);
    const QString key = sortBy.trimmed().toLower();
    QString orderBy = QStringLiteral("ELAPSED_TIME DESC");
    if (key == QLatin1String("cpu") || key == QLatin1String("cpu_time")) {
        orderBy = QStringLiteral("CPU_TIME DESC");
    } else if (key == QLatin1String("buffer_gets") || key == QLatin1String("gets") ||
               key == QLatin1String("logical_reads")) {
        orderBy = QStringLiteral("BUFFER_GETS DESC");
    } else if (key == QLatin1String("disk_reads") || key == QLatin1String("reads") ||
               key == QLatin1String("physical_reads")) {
        orderBy = QStringLiteral("DISK_READS DESC");
    }
    return QStringLiteral(
               "SELECT * FROM ("
               "SELECT SQL_ID, CHILD_NUMBER, EXECUTIONS, "
               "ROUND(ELAPSED_TIME/1000.0, 2) AS ELAPSED_MS, "
               "ROUND(CPU_TIME/1000.0, 2) AS CPU_MS, "
               "BUFFER_GETS, DISK_READS, PARSING_SCHEMA_NAME, "
               "SUBSTR(SQL_TEXT, 1, 1000) AS SQL_TEXT "
               "FROM V$SQL "
               "WHERE EXECUTIONS > 0 "
               "ORDER BY %1"
               ") WHERE ROWNUM <= %2")
        .arg(orderBy)
        .arg(boundedLimit);
}

QVector<OracleTopSqlEntry> parseOracleTopSql(const QueryResult &result) {
    QVector<OracleTopSqlEntry> out;
    out.reserve(int(result.rows.size()));
    for (int i = 0; i < int(result.rows.size()); ++i) {
        const auto &row = result.rows.at(i);
        OracleTopSqlEntry entry;
        entry.sqlId = cellText(row, 0);
        entry.childNumber = int(cellInt64(row, 1));
        entry.executions = cellInt64(row, 2);
        entry.elapsedMs = cellDouble(row, 3);
        entry.cpuMs = cellDouble(row, 4);
        entry.bufferGets = cellInt64(row, 5);
        entry.diskReads = cellInt64(row, 6);
        entry.parsingSchema = cellText(row, 7);
        entry.sqlText = cellText(row, 8);
        if (!entry.sqlId.isEmpty())
            out.append(entry);
    }
    return out;
}

QString buildOracleDisplayCursorSql(const QString &sqlId, int childNumber, const QString &format) {
    const QString trimmedId = sqlId.trimmed();
    static const QRegularExpression kSqlIdRx(QStringLiteral("^[A-Za-z0-9]{1,30}$"));
    if (trimmedId.isEmpty() || !kSqlIdRx.match(trimmedId).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("SQL_ID 格式无效：%1")).arg(trimmedId).toStdString());
    }
    const int safeChild = childNumber < 0 ? 0 : childNumber;
    QString trimmedFormat = format.trimmed();
    if (trimmedFormat.isEmpty())
        trimmedFormat = QStringLiteral("ALLSTATS LAST");
    static const QRegularExpression kFormatRx(QStringLiteral("^[A-Za-z0-9_ +\\-]+$"));
    if (!kFormatRx.match(trimmedFormat).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("DBMS_XPLAN 格式参数无效：%1")).arg(trimmedFormat).toStdString());
    }
    return QStringLiteral(
               "SELECT * FROM TABLE(DBMS_XPLAN.DISPLAY_CURSOR('%1', %2, '%3'))")
        .arg(trimmedId)
        .arg(safeChild)
        .arg(trimmedFormat);
}

QString buildOracleDataPumpParFile(const OracleDataPumpOptions &opt) {
    const QString dir = validateSimpleIdentifier(opt.directory, trText(QStringLiteral("DIRECTORY")));
    const QString dump =
        validateDataPumpLineValue(opt.dumpFile, trText(QStringLiteral("DUMPFILE")));
    if (dump.isEmpty()) {
        throw std::runtime_error(trText(QStringLiteral("DUMPFILE 不能为空")).toStdString());
    }

    QStringList lines;
    lines.append(QStringLiteral("# Oracle Data Pump parameter file generated by Quesail"));
    lines.append(QStringLiteral("# Credentials are intentionally omitted; supply username/prompt interactively."));
    lines.append(QStringLiteral("DIRECTORY=%1").arg(dir));
    lines.append(QStringLiteral("DUMPFILE=%1").arg(dump));

    const QString log = validateDataPumpLineValue(opt.logFile, trText(QStringLiteral("LOGFILE")));
    if (!log.isEmpty())
        lines.append(QStringLiteral("LOGFILE=%1").arg(log));

    const QString schemas =
        validateDataPumpLineValue(opt.schemas, trText(QStringLiteral("SCHEMAS")));
    if (!schemas.isEmpty())
        lines.append(QStringLiteral("SCHEMAS=%1").arg(schemas));

    const QString tables = validateDataPumpLineValue(opt.tables, trText(QStringLiteral("TABLES")));
    if (!tables.isEmpty())
        lines.append(QStringLiteral("TABLES=%1").arg(tables));

    if (opt.isImport) {
        const QString remap =
            validateDataPumpLineValue(opt.remapSchema, trText(QStringLiteral("REMAP_SCHEMA")));
        if (!remap.isEmpty())
            lines.append(QStringLiteral("REMAP_SCHEMA=%1").arg(remap));

        const QString existsAction =
            opt.tableExistsAction.trimmed().toUpper();
        if (!existsAction.isEmpty()) {
            static const QStringList kAllowedActions = QStringList{
                QStringLiteral("SKIP"),
                QStringLiteral("APPEND"),
                QStringLiteral("TRUNCATE"),
                QStringLiteral("REPLACE")
            };
            if (!kAllowedActions.contains(existsAction)) {
                throw std::runtime_error(
                    trText(QStringLiteral("不支持的 TABLE_EXISTS_ACTION：%1"))
                        .arg(existsAction)
                        .toStdString());
            }
            lines.append(QStringLiteral("TABLE_EXISTS_ACTION=%1").arg(existsAction));
        }
    } else if (opt.compressionAll) {
        lines.append(QStringLiteral("COMPRESSION=ALL"));
    }

    const int parallel = opt.parallel < 1 ? 1 : (opt.parallel > 64 ? 64 : opt.parallel);
    lines.append(QStringLiteral("PARALLEL=%1").arg(parallel));

    return lines.join(QLatin1Char('\n')) + QLatin1Char('\n');
}

QString buildOracleDataPumpCommand(const OracleDataPumpOptions &opt, const QString &parFilePath) {
    const QString tool = opt.isImport ? QStringLiteral("impdp") : QStringLiteral("expdp");
    const QString safePar =
        validateDataPumpLineValue(parFilePath, trText(QStringLiteral("参数文件路径")));
    if (safePar.isEmpty()) {
        throw std::runtime_error(trText(QStringLiteral("参数文件路径不能为空")).toStdString());
    }

    QString user = opt.username.trimmed();
    // Strip any accidental "/password" suffix to guarantee credentials are never leaked.
    const int slashIdx = user.indexOf(QLatin1Char('/'));
    if (slashIdx >= 0)
        user = user.left(slashIdx).trimmed();
    if (hasUnsafeControlChar(user)) {
        throw std::runtime_error(trText(QStringLiteral("用户名包含非法字符")).toStdString());
    }
    if (user.isEmpty())
        user = QStringLiteral("<USERNAME>");

    QString service = opt.connectIdentifier.trimmed();
    if (hasUnsafeControlChar(service)) {
        throw std::runtime_error(trText(QStringLiteral("连接标识包含非法字符")).toStdString());
    }

    const QString userIdTarget =
        service.isEmpty() ? user : QStringLiteral("%1@%2").arg(user, service);

    return QStringLiteral("%1 userid=%2 parfile=%3")
        .arg(tool, shellQuoteSingle(userIdTarget), shellQuoteSingle(safePar));
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Fetch Helpers
// ---------------------------------------------------------------------------

OracleCdbInfo fetchOracleCdbInfo(const ConnectionProfile &profile, const Cancellation &cancel) {
    return parseOracleCdbCheck(runBoundedOracleQuery(profile, buildOracleCdbCheckSql(), cancel));
}

QVector<OraclePdbEntry> fetchOraclePdbs(const ConnectionProfile &profile,
                                        const Cancellation &cancel) {
    return parseOraclePdbs(runBoundedOracleQuery(profile, buildOraclePdbsSql(), cancel));
}

QVector<OracleDbLinkEntry> fetchOracleDbLinks(const ConnectionProfile &profile,
                                              const QString &ownerSchema,
                                              const Cancellation &cancel) {
    return parseOracleDbLinks(
        runBoundedOracleQuery(profile, buildOracleDbLinksSql(ownerSchema), cancel));
}

QVector<OracleDirectoryEntry> fetchOracleDirectories(const ConnectionProfile &profile,
                                                     const QString &ownerSchema,
                                                     const Cancellation &cancel) {
    return parseOracleDirectories(
        runBoundedOracleQuery(profile, buildOracleDirectoriesSql(ownerSchema), cancel));
}

QVector<OracleMviewLogEntry> fetchOracleMviewLogs(const ConnectionProfile &profile,
                                                  const QString &ownerSchema,
                                                  const Cancellation &cancel) {
    return parseOracleMviewLogs(
        runBoundedOracleQuery(profile, buildOracleMviewLogsSql(ownerSchema), cancel));
}

QVector<OracleRecycleBinEntry> fetchOracleRecycleBin(const ConnectionProfile &profile,
                                                     const Cancellation &cancel) {
    return parseOracleRecycleBin(
        runBoundedOracleQuery(profile, buildOracleRecycleBinSql(), cancel));
}

QVector<OracleTopSqlEntry> fetchOracleTopSql(const ConnectionProfile &profile,
                                             int limit,
                                             const QString &sortBy,
                                             const Cancellation &cancel) {
    return parseOracleTopSql(
        runBoundedOracleQuery(profile, buildOracleTopSqlQuery(limit, sortBy), cancel));
}

QString fetchOracleDisplayCursor(const ConnectionProfile &profile,
                                 const QString &sqlId,
                                 int childNumber,
                                 const QString &format,
                                 const Cancellation &cancel) {
    const QueryResult res = runBoundedOracleQuery(
        profile, buildOracleDisplayCursorSql(sqlId, childNumber, format), cancel);
    QStringList lines;
    lines.reserve(int(res.rows.size()));
    for (int i = 0; i < int(res.rows.size()); ++i) {
        lines.append(cellText(res.rows.at(i), 0));
    }
    return lines.join(QLatin1Char('\n'));
}

QueryResult executeOracleDbaSql(const ConnectionProfile &profile,
                                const QString &sql,
                                const Cancellation &cancel) {
    return runBoundedOracleQuery(profile, sql, cancel);
}

} // namespace quesail
