// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/yashan_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QVariant>

#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kDefaultYashanDbaMaxRows = 200;
constexpr qint64 kDefaultYashanDbaMaxBytes = 4 * 1024 * 1024;
constexpr int kDefaultYashanDbaMaxCellBytes = 32768;
constexpr int kMaxYashanIdentifierBytes = 64;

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

void ensureSingleLineField(const QString &value, const QString &label, bool required) {
    if (required && value.trimmed().isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (containsControlChars(value, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
}

void ensureTimestampField(const QString &value, const QString &label) {
    ensureSingleLineField(value, label, true);
    static const QRegularExpression kIsoTimeRe(
        QStringLiteral("^\\d{4}-\\d{2}-\\d{2}[ T]\\d{2}:\\d{2}:\\d{2}$"));
    if (!kIsoTimeRe.match(value.trimmed()).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1格式无效，请使用 YYYY-MM-DD HH:MM:SS")).arg(label).toStdString());
    }
}

int clampLimit(int value, int minVal, int maxVal) {
    return std::max(minVal, std::min(value, maxVal));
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

QString quoteShellArg(const QString &raw) {
    static const QRegularExpression kSafeArgRe(QStringLiteral("^[A-Za-z0-9_./:@%+=,-]+$"));
    if (kSafeArgRe.match(raw).hasMatch())
        return raw;
    QString escaped = raw;
    escaped.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

QString buildAutoExtendClause(bool autoExtend,
                              const QString &nextSizeSpec,
                              const QString &maxSizeSpec) {
    if (!autoExtend)
        return QStringLiteral(" AUTOEXTEND OFF");
    QString clause = QStringLiteral(" AUTOEXTEND ON");
    const QString nextTrimmed = nextSizeSpec.trimmed();
    if (!nextTrimmed.isEmpty()) {
        QString normalizedNext;
        if (!YashanDbaValidateSizeSpec(nextTrimmed, &normalizedNext)) {
            throw std::runtime_error(
                trText(QStringLiteral("扩展步长格式无效（示例：64M、1G）")).toStdString());
        }
        clause += QStringLiteral(" NEXT ") + normalizedNext;
    }
    const QString maxTrimmed = maxSizeSpec.trimmed().toUpper();
    if (!maxTrimmed.isEmpty()) {
        if (maxTrimmed == QLatin1String("UNLIMITED")) {
            clause += QStringLiteral(" MAXSIZE UNLIMITED");
        } else {
            QString normalizedMax;
            if (!YashanDbaValidateSizeSpec(maxTrimmed, &normalizedMax)) {
                throw std::runtime_error(
                    trText(QStringLiteral("最大容量格式无效（示例：32G 或 UNLIMITED）")).toStdString());
            }
            clause += QStringLiteral(" MAXSIZE ") + normalizedMax;
        }
    }
    return clause;
}

} // namespace

// ---------------------------------------------------------------------------
// Capability, Identifier, Literal & CLI Redaction Helpers
// ---------------------------------------------------------------------------

bool YashanDbaSupports(DatabaseKind kind) {
    return kind == DatabaseKind::YashanDb;
}

QString YashanDbaQuoteIdentifier(const QString &identifier, const QString &label) {
    const QString fieldLabel = label.isEmpty() ? trText(QStringLiteral("标识符")) : label;
    ensureSingleLineField(identifier, fieldLabel, true);
    QString trimmed = identifier.trimmed();
    if (int(trimmed.toUtf8().size()) > kMaxYashanIdentifierBytes) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度超过 %2 字节限制"))
                .arg(fieldLabel)
                .arg(kMaxYashanIdentifierBytes)
                .toStdString());
    }
    trimmed.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + trimmed + QLatin1Char('"');
}

QString YashanDbaQuoteLiteral(const QString &value, const QString &label, bool allowNewlines) {
    const QString fieldLabel = label.isEmpty() ? trText(QStringLiteral("字符串参数")) : label;
    if (containsControlChars(value, allowNewlines)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(fieldLabel).toStdString());
    }
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

bool YashanDbaValidateSizeSpec(const QString &spec, QString *normalizedOut) {
    const QString trimmed = spec.trimmed().toUpper();
    if (trimmed.isEmpty())
        return false;
    static const QRegularExpression kSizeRe(QStringLiteral("^([1-9]\\d*)([KMGT]?)$"));
    const auto match = kSizeRe.match(trimmed);
    if (!match.hasMatch())
        return false;
    if (normalizedOut) {
        const QString unit = match.captured(2).isEmpty() ? QStringLiteral("M") : match.captured(2);
        *normalizedOut = match.captured(1) + unit;
    }
    return true;
}

QString YashanDbaRedactCliSecrets(const QString &command) {
    QString out = command;
    // Redact yasrman user/password@host:port inline credentials (skip placeholders).
    static const QRegularExpression kYasrmanCredRe(
        R"re(\b(yasrman\s+[A-Za-z0-9_.$"-]+)/(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)(?:'[^']*'|"[^"]*"|[^\s@]+)(@))re");
    out.replace(kYasrmanCredRe, QStringLiteral("\\1/<PASSWORD>\\2"));

    // Case-sensitive lowercase -p flag redaction; include '-' in negated class
    // so --password= / --port are untouched, and skip already-redacted placeholders.
    static const QRegularExpression kShortPwdRe(
        R"re((^|[^A-Za-z0-9-])-p(\s+)(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)(?:'[^']*'|"[^"]*"|\S+))re");
    out.replace(kShortPwdRe, QStringLiteral("\\1-p\\2<PASSWORD>"));

    static const QRegularExpression kCompactShortPwdRe(
        R"re((^|[^A-Za-z0-9-])-p(?!\s)(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)(?!'<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>')(?:'[^']*'|"[^"]*"|\S+))re");
    out.replace(kCompactShortPwdRe, QStringLiteral("\\1-p'<PASSWORD>'"));

    // Redact --password=value / --password value (skip already-redacted placeholders).
    static const QRegularExpression kLongPwdRe(
        R"re((^|[^A-Za-z0-9])--password(=|\s+)(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)(?!'<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>')(?:'[^']*'|"[^"]*"|\S+))re");
    out.replace(kLongPwdRe, QStringLiteral("\\1--password\\2'<PASSWORD>'"));

    // Redact KEY=VALUE password pairs (PASSWORD=, PWD=).
    static const QRegularExpression kKeyValuePwdRe(
        R"re(\b(PASSWORD|PWD)(=)(?!<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>)(?!'<(?:API_KEY|PASSWORD|REDACTED|TOKEN)>')(?:'[^']*'|"[^"]*"|\S+))re",
        QRegularExpression::CaseInsensitiveOption);
    out.replace(kKeyValuePwdRe, QStringLiteral("\\1\\2'<PASSWORD>'"));

    // Guard against accidentally altering uppercase -P port flag (intentionally unused for redaction).
    static const QRegularExpression kUpperPFlagRe(R"re((^|[^A-Za-z0-9-])-P\s*\d+)re");
    Q_UNUSED(kUpperPFlagRe);
    return out;
}

// ---------------------------------------------------------------------------
// 1. Instance, Primary/Standby & YAC Cluster
// ---------------------------------------------------------------------------

QString YashanDbaBuildInstanceStatusSql() {
    return QStringLiteral(
        "SELECT INSTANCE_NAME, HOST_NAME, VERSION, STARTUP_TIME, STATUS, DATABASE_STATUS, INSTANCE_ROLE, ARCHIVER\n"
        "FROM V$INSTANCE;");
}

QString YashanDbaBuildDatabaseStatusSql() {
    return QStringLiteral(
        "SELECT NAME, DBID, OPEN_MODE, DATABASE_ROLE, PROTECTION_MODE, PROTECTION_LEVEL, SWITCHOVER_STATUS, LOG_MODE, CREATED\n"
        "FROM V$DATABASE;");
}

QString YashanDbaBuildArchiveDestSql() {
    return QStringLiteral(
        "SELECT DEST_ID, DEST_NAME, STATUS, TARGET, DESTINATION, APPLIED_SEQ#, SYNC_STATUS, ERROR\n"
        "FROM V$ARCHIVE_DEST\n"
        "ORDER BY DEST_ID;");
}

QString YashanDbaBuildYacMembersSql() {
    return QStringLiteral(
        "SELECT INST_ID, INSTANCE_NAME, HOST_NAME, INSTANCE_ROLE, STATUS, VOTING_STATUS, STARTUP_TIME\n"
        "FROM GV$INSTANCE\n"
        "ORDER BY INST_ID;");
}

QString YashanDbaBuildYacClusterViewSql() {
    return QStringLiteral(
        "SELECT INST_ID, INSTANCE_NAME, HOST_NAME, NODE_ROLE, STATUS, VOTING_STATUS, JOIN_TIME\n"
        "FROM V$YAC_MEMBER\n"
        "ORDER BY INST_ID;");
}

QString YashanDbaBuildRoleCheckSql() {
    return QStringLiteral(
        "SELECT NAME, DATABASE_ROLE, OPEN_MODE, PROTECTION_MODE, SWITCHOVER_STATUS, LOG_MODE\n"
        "FROM V$DATABASE;");
}

QString YashanDbaBuildSwitchoverPreviewSql(bool toPrimary, bool verifyOnly) {
    const QString target = toPrimary ? QStringLiteral("PRIMARY") : QStringLiteral("STANDBY");
    if (verifyOnly) {
        return QStringLiteral("ALTER DATABASE SWITCHOVER TO %1 VERIFY;").arg(target);
    }
    return trText(QStringLiteral(
        "-- 请先执行 VERIFY 预检并确认备库归档日志已追平（RPO=0）\n"
        "ALTER DATABASE SWITCHOVER TO %1;")).arg(target);
}

QVector<YashanDbaInstanceInfo> YashanDbaParseInstanceInfo(const QueryResult &result) {
    QVector<YashanDbaInstanceInfo> out;
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("INSTANCE_NAME"), QStringLiteral("NAME")});
    const int iHost = findColumnIndex(result, QStringList{QStringLiteral("HOST_NAME"), QStringLiteral("HOST")});
    const int iVer = findColumnIndex(result, QStringList{QStringLiteral("VERSION")});
    const int iStart = findColumnIndex(result, QStringList{QStringLiteral("STARTUP_TIME")});
    const int iStatus = findColumnIndex(result, QStringList{QStringLiteral("STATUS")});
    const int iDbStatus = findColumnIndex(result, QStringList{QStringLiteral("DATABASE_STATUS")});
    const int iRole = findColumnIndex(result, QStringList{QStringLiteral("INSTANCE_ROLE"), QStringLiteral("ROLE")});
    const int iArch = findColumnIndex(result, QStringList{QStringLiteral("ARCHIVER")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        YashanDbaInstanceInfo info;
        info.instanceName = stringCell(row, iName);
        info.hostName = stringCell(row, iHost);
        info.version = stringCell(row, iVer);
        info.startupTime = stringCell(row, iStart);
        info.status = stringCell(row, iStatus);
        info.databaseStatus = stringCell(row, iDbStatus);
        info.instanceRole = stringCell(row, iRole);
        info.archiver = stringCell(row, iArch);
        out.append(info);
    }
    return out;
}

QVector<YashanDbaDatabaseInfo> YashanDbaParseDatabaseInfo(const QueryResult &result) {
    QVector<YashanDbaDatabaseInfo> out;
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("NAME"), QStringLiteral("DATABASE_NAME")});
    const int iDbid = findColumnIndex(result, QStringList{QStringLiteral("DBID")});
    const int iOpen = findColumnIndex(result, QStringList{QStringLiteral("OPEN_MODE")});
    const int iRole = findColumnIndex(result, QStringList{QStringLiteral("DATABASE_ROLE"), QStringLiteral("ROLE")});
    const int iProtMode = findColumnIndex(result, QStringList{QStringLiteral("PROTECTION_MODE")});
    const int iProtLevel = findColumnIndex(result, QStringList{QStringLiteral("PROTECTION_LEVEL")});
    const int iSwitch = findColumnIndex(result, QStringList{QStringLiteral("SWITCHOVER_STATUS")});
    const int iLogMode = findColumnIndex(result, QStringList{QStringLiteral("LOG_MODE")});
    const int iCreated = findColumnIndex(result, QStringList{QStringLiteral("CREATED")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        YashanDbaDatabaseInfo info;
        info.name = stringCell(row, iName);
        info.dbid = stringCell(row, iDbid);
        info.openMode = stringCell(row, iOpen);
        info.databaseRole = stringCell(row, iRole);
        info.protectionMode = stringCell(row, iProtMode);
        info.protectionLevel = stringCell(row, iProtLevel);
        info.switchoverStatus = stringCell(row, iSwitch);
        info.logMode = stringCell(row, iLogMode);
        info.created = stringCell(row, iCreated);
        out.append(info);
    }
    return out;
}

QVector<YashanDbaArchiveDestInfo> YashanDbaParseArchiveDests(const QueryResult &result) {
    QVector<YashanDbaArchiveDestInfo> out;
    const int iId = findColumnIndex(result, QStringList{QStringLiteral("DEST_ID"), QStringLiteral("ID")});
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("DEST_NAME")});
    const int iStatus = findColumnIndex(result, QStringList{QStringLiteral("STATUS")});
    const int iTarget = findColumnIndex(result, QStringList{QStringLiteral("TARGET")});
    const int iDest = findColumnIndex(result, QStringList{QStringLiteral("DESTINATION")});
    const int iSeq = findColumnIndex(result, QStringList{QStringLiteral("APPLIED_SEQ#"), QStringLiteral("APPLIED_SEQ")});
    const int iSync = findColumnIndex(result, QStringList{QStringLiteral("SYNC_STATUS")});
    const int iErr = findColumnIndex(result, QStringList{QStringLiteral("ERROR")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        YashanDbaArchiveDestInfo info;
        info.destId = int64Cell(row, iId);
        info.destName = stringCell(row, iName);
        info.status = stringCell(row, iStatus);
        info.target = stringCell(row, iTarget);
        info.destination = stringCell(row, iDest);
        info.appliedSeq = int64Cell(row, iSeq);
        info.syncStatus = stringCell(row, iSync);
        info.error = stringCell(row, iErr);
        out.append(info);
    }
    return out;
}

QVector<YashanDbaYacNodeInfo> YashanDbaParseYacNodes(const QueryResult &result) {
    QVector<YashanDbaYacNodeInfo> out;
    const int iId = findColumnIndex(result, QStringList{QStringLiteral("INST_ID"), QStringLiteral("NODE_ID")});
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("INSTANCE_NAME"), QStringLiteral("NAME")});
    const int iHost = findColumnIndex(result, QStringList{QStringLiteral("HOST_NAME"), QStringLiteral("HOST")});
    const int iRole = findColumnIndex(result, QStringList{QStringLiteral("NODE_ROLE"), QStringLiteral("INSTANCE_ROLE"), QStringLiteral("ROLE")});
    const int iStatus = findColumnIndex(result, QStringList{QStringLiteral("STATUS")});
    const int iVote = findColumnIndex(result, QStringList{QStringLiteral("VOTING_STATUS")});
    const int iJoin = findColumnIndex(result, QStringList{QStringLiteral("JOIN_TIME"), QStringLiteral("STARTUP_TIME")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        YashanDbaYacNodeInfo info;
        info.instId = int64Cell(row, iId);
        info.instanceName = stringCell(row, iName);
        info.hostName = stringCell(row, iHost);
        info.nodeRole = stringCell(row, iRole);
        info.status = stringCell(row, iStatus);
        info.votingStatus = stringCell(row, iVote);
        info.joinTime = stringCell(row, iJoin);
        out.append(info);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 2. Tablespaces, Datafiles & Archive Log Management
// ---------------------------------------------------------------------------

QString YashanDbaBuildTablespacesSql() {
    return QStringLiteral(
        "SELECT TABLESPACE_NAME, CONTENTS, STATUS, BLOCK_SIZE, TOTAL_BYTES, USER_BYTES, "
        "(TOTAL_BYTES - USER_BYTES) AS FREE_BYTES, AUTOEXTEND, EXTENT_MANAGEMENT\n"
        "FROM DBA_TABLESPACES\n"
        "ORDER BY TABLESPACE_NAME;");
}

QString YashanDbaBuildDatafilesSql(const QString &tablespace) {
    const QString ts = tablespace.trimmed();
    QString sql = QStringLiteral(
        "SELECT FILE_ID, TABLESPACE_NAME, FILE_NAME, STATUS, BYTES, MAXBYTES, AUTOEXTENSIBLE, INCREMENT_BY\n"
        "FROM DBA_DATA_FILES");
    if (!ts.isEmpty()) {
        sql += QStringLiteral("\nWHERE TABLESPACE_NAME = %1")
                   .arg(YashanDbaQuoteLiteral(ts, trText(QStringLiteral("表空间名称"))));
    }
    sql += QStringLiteral("\nORDER BY TABLESPACE_NAME, FILE_ID;");
    return sql;
}

QString YashanDbaBuildArchivedLogsSql(int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    return QStringLiteral(
        "SELECT SEQUENCE#, THREAD#, DEST_ID, NAME, FIRST_TIME, NEXT_TIME, APPLIED, DELETED, BLOCKS, BLOCK_SIZE\n"
        "FROM V$ARCHIVED_LOG\n"
        "ORDER BY SEQUENCE# DESC\n"
        "FETCH FIRST %1 ROWS ONLY;").arg(bounded);
}

QString YashanDbaBuildCreateTablespaceSql(const YashanDbaCreateTablespaceOptions &options) {
    const QString quotedName = YashanDbaQuoteIdentifier(options.name, trText(QStringLiteral("表空间名称")));
    ensureSingleLineField(options.datafilePath, trText(QStringLiteral("数据文件路径")), true);
    QString normalizedSize;
    if (!YashanDbaValidateSizeSpec(options.sizeSpec, &normalizedSize)) {
        throw std::runtime_error(
            trText(QStringLiteral("表空间初始大小格式无效（示例：256M、2G）")).toStdString());
    }

    const QString keyword = options.temporary ? QStringLiteral("TEMPORARY TABLESPACE")
                                              : QStringLiteral("TABLESPACE");
    const QString fileKeyword = options.temporary ? QStringLiteral("TEMPFILE")
                                                  : QStringLiteral("DATAFILE");
    QString sql = QStringLiteral("CREATE %1 %2 %3 %4 SIZE %5")
                      .arg(keyword,
                           quotedName,
                           fileKeyword,
                           YashanDbaQuoteLiteral(options.datafilePath.trimmed(), trText(QStringLiteral("数据文件路径"))),
                           normalizedSize);
    sql += buildAutoExtendClause(options.autoExtend, options.nextSizeSpec, options.maxSizeSpec);

    const QString extentMgmt = options.extentManagement.trimmed().toUpper();
    if (!extentMgmt.isEmpty()) {
        if (extentMgmt != QLatin1String("LOCAL") && extentMgmt != QLatin1String("DICTIONARY")) {
            throw std::runtime_error(
                trText(QStringLiteral("EXTENT MANAGEMENT 仅支持 LOCAL 或 DICTIONARY")).toStdString());
        }
        sql += QStringLiteral(" EXTENT MANAGEMENT ") + extentMgmt;
        if (extentMgmt == QLatin1String("LOCAL")) {
            const QString uniform = options.uniformSizeSpec.trimmed();
            if (!uniform.isEmpty()) {
                QString normalizedUniform;
                if (!YashanDbaValidateSizeSpec(uniform, &normalizedUniform)) {
                    throw std::runtime_error(
                        trText(QStringLiteral("UNIFORM SIZE 格式无效（示例：1M、8M）")).toStdString());
                }
                sql += QStringLiteral(" UNIFORM SIZE ") + normalizedUniform;
            }
        }
    }
    sql += QLatin1Char(';');
    return sql;
}

QString YashanDbaBuildAddDatafileSql(const YashanDbaAddDatafileOptions &options) {
    const QString quotedName = YashanDbaQuoteIdentifier(options.tablespaceName, trText(QStringLiteral("表空间名称")));
    ensureSingleLineField(options.datafilePath, trText(QStringLiteral("数据文件路径")), true);
    QString normalizedSize;
    if (!YashanDbaValidateSizeSpec(options.sizeSpec, &normalizedSize)) {
        throw std::runtime_error(
            trText(QStringLiteral("数据文件初始大小格式无效（示例：256M、2G）")).toStdString());
    }
    QString sql = QStringLiteral("ALTER TABLESPACE %1 ADD DATAFILE %2 SIZE %3")
                      .arg(quotedName,
                           YashanDbaQuoteLiteral(options.datafilePath.trimmed(), trText(QStringLiteral("数据文件路径"))),
                           normalizedSize);
    sql += buildAutoExtendClause(options.autoExtend, options.nextSizeSpec, options.maxSizeSpec);
    sql += QLatin1Char(';');
    return sql;
}

QString YashanDbaBuildResizeDatafileSql(const YashanDbaResizeDatafileOptions &options) {
    ensureSingleLineField(options.datafilePath, trText(QStringLiteral("数据文件路径")), true);
    QString normalizedSize;
    if (!YashanDbaValidateSizeSpec(options.newSizeSpec, &normalizedSize)) {
        throw std::runtime_error(
            trText(QStringLiteral("目标大小格式无效（示例：1G、4G）")).toStdString());
    }
    return QStringLiteral("ALTER DATABASE DATAFILE %1 RESIZE %2;")
        .arg(YashanDbaQuoteLiteral(options.datafilePath.trimmed(), trText(QStringLiteral("数据文件路径"))),
             normalizedSize);
}

QString YashanDbaBuildSwitchLogfileSql() {
    return QStringLiteral("ALTER SYSTEM SWITCH LOGFILE;");
}

QString YashanDbaBuildCheckpointSql() {
    return QStringLiteral("ALTER SYSTEM CHECKPOINT;");
}

QString YashanDbaBuildPurgeArchivelogSql(const QString &beforeTime) {
    ensureTimestampField(beforeTime, trText(QStringLiteral("归档清理截止时间")));
    return QStringLiteral("DELETE ARCHIVELOG UNTIL TIME %1;")
        .arg(YashanDbaQuoteLiteral(beforeTime.trimmed(), trText(QStringLiteral("归档清理截止时间"))));
}

QVector<YashanDbaTablespaceInfo> YashanDbaParseTablespaces(const QueryResult &result) {
    QVector<YashanDbaTablespaceInfo> out;
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("TABLESPACE_NAME"), QStringLiteral("NAME")});
    const int iContents = findColumnIndex(result, QStringList{QStringLiteral("CONTENTS")});
    const int iStatus = findColumnIndex(result, QStringList{QStringLiteral("STATUS")});
    const int iBlock = findColumnIndex(result, QStringList{QStringLiteral("BLOCK_SIZE")});
    const int iTotal = findColumnIndex(result, QStringList{QStringLiteral("TOTAL_BYTES"), QStringLiteral("BYTES")});
    const int iUsed = findColumnIndex(result, QStringList{QStringLiteral("USER_BYTES"), QStringLiteral("USED_BYTES")});
    const int iFree = findColumnIndex(result, QStringList{QStringLiteral("FREE_BYTES")});
    const int iAuto = findColumnIndex(result, QStringList{QStringLiteral("AUTOEXTEND"), QStringLiteral("AUTOEXTENSIBLE")});
    const int iExtent = findColumnIndex(result, QStringList{QStringLiteral("EXTENT_MANAGEMENT")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        YashanDbaTablespaceInfo info;
        info.name = stringCell(row, iName);
        info.contents = stringCell(row, iContents);
        info.status = stringCell(row, iStatus);
        info.blockSize = int64Cell(row, iBlock);
        info.totalBytes = int64Cell(row, iTotal);
        info.usedBytes = int64Cell(row, iUsed);
        info.freeBytes = (iFree >= 0) ? int64Cell(row, iFree) : std::max<qint64>(0, info.totalBytes - info.usedBytes);
        info.autoExtend = stringCell(row, iAuto);
        info.extentManagement = stringCell(row, iExtent);
        out.append(info);
    }
    return out;
}

QVector<YashanDbaDatafileInfo> YashanDbaParseDatafiles(const QueryResult &result) {
    QVector<YashanDbaDatafileInfo> out;
    const int iId = findColumnIndex(result, QStringList{QStringLiteral("FILE_ID"), QStringLiteral("ID")});
    const int iTs = findColumnIndex(result, QStringList{QStringLiteral("TABLESPACE_NAME")});
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("FILE_NAME"), QStringLiteral("NAME")});
    const int iStatus = findColumnIndex(result, QStringList{QStringLiteral("STATUS")});
    const int iBytes = findColumnIndex(result, QStringList{QStringLiteral("BYTES"), QStringLiteral("SIZE")});
    const int iMax = findColumnIndex(result, QStringList{QStringLiteral("MAXBYTES"), QStringLiteral("MAX_SIZE")});
    const int iAuto = findColumnIndex(result, QStringList{QStringLiteral("AUTOEXTENSIBLE"), QStringLiteral("AUTOEXTEND")});
    const int iInc = findColumnIndex(result, QStringList{QStringLiteral("INCREMENT_BY")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        YashanDbaDatafileInfo info;
        info.fileId = int64Cell(row, iId);
        info.tablespaceName = stringCell(row, iTs);
        info.fileName = stringCell(row, iName);
        info.status = stringCell(row, iStatus);
        info.bytes = int64Cell(row, iBytes);
        info.maxBytes = int64Cell(row, iMax);
        info.autoExtensible = stringCell(row, iAuto);
        info.incrementBy = int64Cell(row, iInc);
        out.append(info);
    }
    return out;
}

QVector<YashanDbaArchivedLogInfo> YashanDbaParseArchivedLogs(const QueryResult &result) {
    QVector<YashanDbaArchivedLogInfo> out;
    const int iSeq = findColumnIndex(result, QStringList{QStringLiteral("SEQUENCE#"), QStringLiteral("SEQUENCE")});
    const int iThread = findColumnIndex(result, QStringList{QStringLiteral("THREAD#"), QStringLiteral("THREAD_ID")});
    const int iDest = findColumnIndex(result, QStringList{QStringLiteral("DEST_ID")});
    const int iName = findColumnIndex(result, QStringList{QStringLiteral("NAME"), QStringLiteral("FILE_NAME")});
    const int iFirst = findColumnIndex(result, QStringList{QStringLiteral("FIRST_TIME")});
    const int iNext = findColumnIndex(result, QStringList{QStringLiteral("NEXT_TIME")});
    const int iApplied = findColumnIndex(result, QStringList{QStringLiteral("APPLIED")});
    const int iDeleted = findColumnIndex(result, QStringList{QStringLiteral("DELETED")});
    const int iBlocks = findColumnIndex(result, QStringList{QStringLiteral("BLOCKS")});
    const int iBlockSize = findColumnIndex(result, QStringList{QStringLiteral("BLOCK_SIZE")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        YashanDbaArchivedLogInfo info;
        info.sequence = int64Cell(row, iSeq);
        info.threadId = int64Cell(row, iThread);
        info.destId = int64Cell(row, iDest);
        info.name = stringCell(row, iName);
        info.firstTime = stringCell(row, iFirst);
        info.nextTime = stringCell(row, iNext);
        info.applied = stringCell(row, iApplied);
        info.deleted = stringCell(row, iDeleted);
        info.blocks = int64Cell(row, iBlocks);
        info.blockSize = int64Cell(row, iBlockSize);
        out.append(info);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 3. Session Lock Waits, Slow SQL & Safe Kill
// ---------------------------------------------------------------------------

QString YashanDbaBuildSessionsSql(bool activeOnly, int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    QString sql = QStringLiteral(
        "SELECT SID, SERIAL#, USERNAME, STATUS, MACHINE, PROGRAM, SQL_ID, EVENT, "
        "BLOCKING_SESSION, SECONDS_IN_WAIT, LOGON_TIME\n"
        "FROM V$SESSION");
    if (activeOnly)
        sql += QStringLiteral("\nWHERE STATUS = 'ACTIVE' AND USERNAME IS NOT NULL");
    sql += QStringLiteral("\nORDER BY SECONDS_IN_WAIT DESC, SID\nFETCH FIRST %1 ROWS ONLY;").arg(bounded);
    return sql;
}

QString YashanDbaBuildLockWaitsSql(int limit) {
    const int bounded = clampLimit(limit, 1, 500);
    return QStringLiteral(
        "SELECT w.SID AS WAITING_SID, w.SERIAL# AS WAITING_SERIAL, w.USERNAME AS WAITING_USER,\n"
        "       b.SID AS BLOCKING_SID, b.SERIAL# AS BLOCKING_SERIAL, b.USERNAME AS BLOCKING_USER,\n"
        "       l.TYPE AS LOCK_TYPE, l.LMODE AS LOCK_MODE, l.REQUEST AS REQUEST_MODE,\n"
        "       w.ROW_WAIT_OBJ# AS OBJECT_NAME, w.SECONDS_IN_WAIT AS WAIT_SECONDS,\n"
        "       s.SQL_TEXT\n"
        "FROM V$LOCK l\n"
        "JOIN V$SESSION w ON w.SID = l.SID\n"
        "LEFT JOIN V$SESSION b ON b.SID = w.BLOCKING_SESSION\n"
        "LEFT JOIN V$SQLAREA s ON s.SQL_ID = w.SQL_ID\n"
        "WHERE l.REQUEST > 0 OR w.BLOCKING_SESSION IS NOT NULL\n"
        "ORDER BY w.SECONDS_IN_WAIT DESC\n"
        "FETCH FIRST %1 ROWS ONLY;").arg(bounded);
}

QString YashanDbaBuildSlowSqlAreaSql(qint64 minElapsedMs, int limit) {
    const qint64 boundedMs = std::max<qint64>(0, minElapsedMs);
    const int bounded = clampLimit(limit, 1, 500);
    return QStringLiteral(
        "SELECT SQL_ID, PARSING_SCHEMA_NAME, EXECUTIONS, "
        "ROUND(ELAPSED_TIME / 1000, 2) AS ELAPSED_MS, "
        "ROUND(CPU_TIME / 1000, 2) AS CPU_MS, "
        "BUFFER_GETS, DISK_READS, ROWS_PROCESSED, LAST_ACTIVE_TIME, SQL_TEXT\n"
        "FROM V$SQLAREA\n"
        "WHERE ELAPSED_TIME >= %1\n"
        "ORDER BY ELAPSED_TIME DESC\n"
        "FETCH FIRST %2 ROWS ONLY;").arg(boundedMs * 1000).arg(bounded);
}

QString YashanDbaBuildSqlDetailSql(const QString &sqlId) {
    ensureSingleLineField(sqlId, QStringLiteral("SQL_ID"), true);
    static const QRegularExpression kSqlIdRe(QStringLiteral("^[A-Za-z0-9_-]{1,64}$"));
    const QString trimmed = sqlId.trimmed();
    if (!kSqlIdRe.match(trimmed).hasMatch()) {
        throw std::runtime_error(
            trText(QStringLiteral("SQL_ID 仅允许字母、数字、下划线或连字符")).toStdString());
    }
    return QStringLiteral(
        "SELECT SQL_ID, CHILD_NUMBER, PLAN_HASH_VALUE, EXECUTIONS, ELAPSED_TIME, CPU_TIME, SQL_TEXT\n"
        "FROM V$SQL\n"
        "WHERE SQL_ID = %1\n"
        "FETCH FIRST 50 ROWS ONLY;")
        .arg(YashanDbaQuoteLiteral(trimmed, QStringLiteral("SQL_ID")));
}

QString YashanDbaBuildKillSessionSql(qint64 sid, qint64 serial, bool immediate) {
    if (sid <= 0) {
        throw std::runtime_error(
            trText(QStringLiteral("会话 SID 必须为正整数")).toStdString());
    }
    if (serial < 0) {
        throw std::runtime_error(
            trText(QStringLiteral("会话 SERIAL# 不能为负数")).toStdString());
    }
    return QStringLiteral("ALTER SYSTEM KILL SESSION '%1,%2'%3;")
        .arg(sid)
        .arg(serial)
        .arg(immediate ? QStringLiteral(" IMMEDIATE") : QString{});
}

QVector<YashanDbaSessionInfo> YashanDbaParseSessions(const QueryResult &result) {
    QVector<YashanDbaSessionInfo> out;
    const int iSid = findColumnIndex(result, QStringList{QStringLiteral("SID")});
    const int iSerial = findColumnIndex(result, QStringList{QStringLiteral("SERIAL#"), QStringLiteral("SERIAL")});
    const int iUser = findColumnIndex(result, QStringList{QStringLiteral("USERNAME"), QStringLiteral("USER")});
    const int iStatus = findColumnIndex(result, QStringList{QStringLiteral("STATUS")});
    const int iMachine = findColumnIndex(result, QStringList{QStringLiteral("MACHINE")});
    const int iProgram = findColumnIndex(result, QStringList{QStringLiteral("PROGRAM")});
    const int iSqlId = findColumnIndex(result, QStringList{QStringLiteral("SQL_ID")});
    const int iEvent = findColumnIndex(result, QStringList{QStringLiteral("EVENT")});
    const int iBlock = findColumnIndex(result, QStringList{QStringLiteral("BLOCKING_SESSION")});
    const int iWait = findColumnIndex(result, QStringList{QStringLiteral("SECONDS_IN_WAIT")});
    const int iLogon = findColumnIndex(result, QStringList{QStringLiteral("LOGON_TIME")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        YashanDbaSessionInfo info;
        info.sid = int64Cell(row, iSid);
        info.serial = int64Cell(row, iSerial);
        info.username = stringCell(row, iUser);
        info.status = stringCell(row, iStatus);
        info.machine = stringCell(row, iMachine);
        info.program = stringCell(row, iProgram);
        info.sqlId = stringCell(row, iSqlId);
        info.event = stringCell(row, iEvent);
        info.blockingSession = int64Cell(row, iBlock);
        info.secondsInWait = int64Cell(row, iWait);
        info.logonTime = stringCell(row, iLogon);
        out.append(info);
    }
    return out;
}

QVector<YashanDbaLockWaitInfo> YashanDbaParseLockWaits(const QueryResult &result) {
    QVector<YashanDbaLockWaitInfo> out;
    const int iWSid = findColumnIndex(result, QStringList{QStringLiteral("WAITING_SID"), QStringLiteral("SID")});
    const int iWSer = findColumnIndex(result, QStringList{QStringLiteral("WAITING_SERIAL"), QStringLiteral("SERIAL#")});
    const int iWUser = findColumnIndex(result, QStringList{QStringLiteral("WAITING_USER"), QStringLiteral("USERNAME")});
    const int iBSid = findColumnIndex(result, QStringList{QStringLiteral("BLOCKING_SID"), QStringLiteral("BLOCKING_SESSION")});
    const int iBSer = findColumnIndex(result, QStringList{QStringLiteral("BLOCKING_SERIAL")});
    const int iBUser = findColumnIndex(result, QStringList{QStringLiteral("BLOCKING_USER")});
    const int iType = findColumnIndex(result, QStringList{QStringLiteral("LOCK_TYPE"), QStringLiteral("TYPE")});
    const int iMode = findColumnIndex(result, QStringList{QStringLiteral("LOCK_MODE"), QStringLiteral("LMODE")});
    const int iReq = findColumnIndex(result, QStringList{QStringLiteral("REQUEST_MODE"), QStringLiteral("REQUEST")});
    const int iObj = findColumnIndex(result, QStringList{QStringLiteral("OBJECT_NAME"), QStringLiteral("ROW_WAIT_OBJ#")});
    const int iWait = findColumnIndex(result, QStringList{QStringLiteral("WAIT_SECONDS"), QStringLiteral("SECONDS_IN_WAIT")});
    const int iSql = findColumnIndex(result, QStringList{QStringLiteral("SQL_TEXT")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        YashanDbaLockWaitInfo info;
        info.waitingSid = int64Cell(row, iWSid);
        info.waitingSerial = int64Cell(row, iWSer);
        info.waitingUser = stringCell(row, iWUser);
        info.blockingSid = int64Cell(row, iBSid);
        info.blockingSerial = int64Cell(row, iBSer);
        info.blockingUser = stringCell(row, iBUser);
        info.lockType = stringCell(row, iType);
        info.lockMode = stringCell(row, iMode);
        info.requestMode = stringCell(row, iReq);
        info.objectName = stringCell(row, iObj);
        info.waitSeconds = int64Cell(row, iWait);
        info.sqlText = stringCell(row, iSql);
        out.append(info);
    }
    return out;
}

QVector<YashanDbaSlowSqlInfo> YashanDbaParseSlowSql(const QueryResult &result) {
    QVector<YashanDbaSlowSqlInfo> out;
    const int iSqlId = findColumnIndex(result, QStringList{QStringLiteral("SQL_ID")});
    const int iSchema = findColumnIndex(result, QStringList{QStringLiteral("PARSING_SCHEMA_NAME"), QStringLiteral("USERNAME")});
    const int iExec = findColumnIndex(result, QStringList{QStringLiteral("EXECUTIONS")});
    const int iElapsed = findColumnIndex(result, QStringList{QStringLiteral("ELAPSED_MS"), QStringLiteral("ELAPSED_TIME")});
    const int iCpu = findColumnIndex(result, QStringList{QStringLiteral("CPU_MS"), QStringLiteral("CPU_TIME")});
    const int iBuf = findColumnIndex(result, QStringList{QStringLiteral("BUFFER_GETS")});
    const int iDisk = findColumnIndex(result, QStringList{QStringLiteral("DISK_READS")});
    const int iRows = findColumnIndex(result, QStringList{QStringLiteral("ROWS_PROCESSED")});
    const int iActive = findColumnIndex(result, QStringList{QStringLiteral("LAST_ACTIVE_TIME")});
    const int iSql = findColumnIndex(result, QStringList{QStringLiteral("SQL_TEXT")});

    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        YashanDbaSlowSqlInfo info;
        info.sqlId = stringCell(row, iSqlId);
        info.parsingSchema = stringCell(row, iSchema);
        info.executions = int64Cell(row, iExec);
        info.elapsedMs = int64Cell(row, iElapsed);
        info.cpuMs = int64Cell(row, iCpu);
        info.bufferGets = int64Cell(row, iBuf);
        info.diskReads = int64Cell(row, iDisk);
        info.rowsProcessed = int64Cell(row, iRows);
        info.lastActiveTime = stringCell(row, iActive);
        info.sqlText = stringCell(row, iSql);
        out.append(info);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 4. Hot Backup, Recovery & yasrman Wizard
// ---------------------------------------------------------------------------

QString YashanDbaYasrmanActionLabel(YashanDbaYasrmanAction action) {
    switch (action) {
    case YashanDbaYasrmanAction::FullBackup:
        return trText(QStringLiteral("全量热备份"));
    case YashanDbaYasrmanAction::IncrementalBackup:
        return trText(QStringLiteral("增量热备份"));
    case YashanDbaYasrmanAction::ArchivelogBackup:
        return trText(QStringLiteral("归档日志备份"));
    case YashanDbaYasrmanAction::ValidateBackup:
        return trText(QStringLiteral("校验备份集"));
    case YashanDbaYasrmanAction::RestoreDatabase:
        return trText(QStringLiteral("恢复数据库 (RESTORE)"));
    case YashanDbaYasrmanAction::RecoverDatabase:
        return trText(QStringLiteral("介质恢复 (RECOVER)"));
    case YashanDbaYasrmanAction::PurgeArchivelog:
        return trText(QStringLiteral("清理过期归档"));
    }
    return trText(QStringLiteral("全量热备份"));
}

QString YashanDbaBuildYasrmanCommand(const YashanDbaYasrmanOptions &options) {
    const QString host = options.host.trimmed().isEmpty() ? QStringLiteral("127.0.0.1") : options.host.trimmed();
    ensureSingleLineField(host, trText(QStringLiteral("主机地址")), true);
    if (options.port <= 0 || options.port > 65535) {
        throw std::runtime_error(
            trText(QStringLiteral("端口号必须在 1 到 65535 之间")).toStdString());
    }
    const QString user = options.user.trimmed().isEmpty() ? QStringLiteral("sys") : options.user.trimmed();
    ensureSingleLineField(user, trText(QStringLiteral("用户名")), true);

    const QString catalog = options.catalogPath.trimmed();
    if (!catalog.isEmpty())
        ensureSingleLineField(catalog, trText(QStringLiteral("Catalog 目录")), true);
    const QString backupPath = options.backupPath.trimmed();
    ensureSingleLineField(backupPath, trText(QStringLiteral("备份集目录")), true);

    QString targetCmd;
    const QString tag = options.tag.trimmed();
    if (!tag.isEmpty())
        ensureSingleLineField(tag, trText(QStringLiteral("备份标签")), true);

    const QString compression = options.compression.trimmed().toUpper();
    if (!compression.isEmpty() &&
        compression != QLatin1String("LZ4") &&
        compression != QLatin1String("ZSTD") &&
        compression != QLatin1String("GZIP")) {
        throw std::runtime_error(
            trText(QStringLiteral("压缩算法仅支持 LZ4、ZSTD 或 GZIP")).toStdString());
    }

    const int parallel = clampLimit(options.parallel, 1, 32);
    const int retentionDays = clampLimit(options.retentionDays, 1, 3650);

    switch (options.action) {
    case YashanDbaYasrmanAction::FullBackup:
        targetCmd = QStringLiteral("BACKUP DATABASE FULL FORMAT %1 PARALLELISM %2")
                        .arg(YashanDbaQuoteLiteral(backupPath), QString::number(parallel));
        if (!compression.isEmpty())
            targetCmd += QStringLiteral(" COMPRESSION ALGORITHM %1").arg(compression);
        if (!tag.isEmpty())
            targetCmd += QStringLiteral(" TAG %1").arg(YashanDbaQuoteLiteral(tag));
        targetCmd += QLatin1Char(';');
        break;
    case YashanDbaYasrmanAction::IncrementalBackup: {
        const int level = (options.incrementalLevel <= 0) ? 0 : 1;
        targetCmd = QStringLiteral("BACKUP DATABASE INCREMENTAL LEVEL %1 FORMAT %2 PARALLELISM %3")
                        .arg(level)
                        .arg(YashanDbaQuoteLiteral(backupPath))
                        .arg(parallel);
        if (!compression.isEmpty())
            targetCmd += QStringLiteral(" COMPRESSION ALGORITHM %1").arg(compression);
        if (!tag.isEmpty())
            targetCmd += QStringLiteral(" TAG %1").arg(YashanDbaQuoteLiteral(tag));
        targetCmd += QLatin1Char(';');
        break;
    }
    case YashanDbaYasrmanAction::ArchivelogBackup:
        targetCmd = QStringLiteral("BACKUP ARCHIVELOG ALL FORMAT %1 PARALLELISM %2")
                        .arg(YashanDbaQuoteLiteral(backupPath), QString::number(parallel));
        if (options.deleteInputArchivelog)
            targetCmd += QStringLiteral(" DELETE INPUT");
        if (!tag.isEmpty())
            targetCmd += QStringLiteral(" TAG %1").arg(YashanDbaQuoteLiteral(tag));
        targetCmd += QLatin1Char(';');
        break;
    case YashanDbaYasrmanAction::ValidateBackup:
        targetCmd = QStringLiteral("VALIDATE BACKUPSET %1;")
                        .arg(YashanDbaQuoteLiteral(backupPath));
        break;
    case YashanDbaYasrmanAction::RestoreDatabase:
        targetCmd = QStringLiteral("RESTORE DATABASE FROM %1 PARALLELISM %2;")
                        .arg(YashanDbaQuoteLiteral(backupPath), QString::number(parallel));
        break;
    case YashanDbaYasrmanAction::RecoverDatabase: {
        QString untilClause;
        if (!options.untilTime.trimmed().isEmpty()) {
            ensureTimestampField(options.untilTime, trText(QStringLiteral("恢复截止时间")));
            untilClause = QStringLiteral(" UNTIL TIME %1")
                              .arg(YashanDbaQuoteLiteral(options.untilTime.trimmed()));
        }
        targetCmd = QStringLiteral("RECOVER DATABASE FROM %1%2;")
                        .arg(YashanDbaQuoteLiteral(backupPath), untilClause);
        break;
    }
    case YashanDbaYasrmanAction::PurgeArchivelog:
        targetCmd = QStringLiteral("DELETE ARCHIVELOG COMPLETED BEFORE 'SYSDATE - %1';")
                        .arg(retentionDays);
        break;
    }

    QStringList args;
    args.append(QStringLiteral("yasrman"));
    if (options.includePasswordPlaceholder) {
        args.append(QStringLiteral("%1/<PASSWORD>@%2:%3").arg(user, host).arg(options.port));
    } else {
        args.append(QStringLiteral("%1@%2:%3").arg(user, host).arg(options.port));
    }
    args.append(QStringLiteral("-c"));
    args.append(quoteShellArg(targetCmd));
    if (!catalog.isEmpty()) {
        args.append(QStringLiteral("-D"));
        args.append(quoteShellArg(catalog));
    }
    return YashanDbaRedactCliSecrets(args.join(QLatin1Char(' ')));
}

QVector<YashanDbaRpoCheckItem> YashanDbaEvaluateRpoChecklist(
    const YashanDbaDatabaseInfo &dbInfo,
    const QVector<YashanDbaArchiveDestInfo> &dests,
    const QVector<YashanDbaArchivedLogInfo> &logs,
    int retentionDays) {
    QVector<YashanDbaRpoCheckItem> items;

    // 1. Archive log mode
    const bool archOn = dbInfo.logMode.trimmed().compare(QStringLiteral("ARCHIVELOG"), Qt::CaseInsensitive) == 0;
    YashanDbaRpoCheckItem logModeItem;
    logModeItem.category = trText(QStringLiteral("归档策略"));
    logModeItem.checkName = trText(QStringLiteral("数据库归档模式"));
    if (archOn) {
        logModeItem.status = QStringLiteral("PASS");
        logModeItem.detail = trText(QStringLiteral("已开启 ARCHIVELOG，支持热备份与时间点恢复"));
    } else if (dbInfo.logMode.trimmed().isEmpty()) {
        logModeItem.status = QStringLiteral("WARN");
        logModeItem.detail = trText(QStringLiteral("未采集到 LOG_MODE，请先在实例页刷新数据库状态"));
    } else {
        logModeItem.status = QStringLiteral("FAIL");
        logModeItem.detail = trText(QStringLiteral("当前模式为 %1，无法进行在线热备与 PITR")).arg(dbInfo.logMode);
    }
    items.append(logModeItem);

    // 2. Standby archive destinations
    int validDests = 0;
    int errorDests = 0;
    for (int i = 0; i < int(dests.size()); ++i) {
        const auto &d = dests.at(i);
        if (!d.error.trimmed().isEmpty())
            ++errorDests;
        else if (d.status.trimmed().compare(QStringLiteral("VALID"), Qt::CaseInsensitive) == 0)
            ++validDests;
    }
    YashanDbaRpoCheckItem destItem;
    destItem.category = trText(QStringLiteral("主备同步"));
    destItem.checkName = trText(QStringLiteral("归档目标健康度"));
    if (errorDests > 0) {
        destItem.status = QStringLiteral("FAIL");
        destItem.detail = trText(QStringLiteral("存在 %1 个异常归档目标，请检查网络与备库磁盘")).arg(errorDests);
    } else if (validDests > 0) {
        destItem.status = QStringLiteral("PASS");
        destItem.detail = trText(QStringLiteral("%1 个归档目标状态 VALID")).arg(validDests);
    } else {
        destItem.status = QStringLiteral("WARN");
        destItem.detail = trText(QStringLiteral("未检测到 VALID 归档目标（单机部署或未加载 V$ARCHIVE_DEST）"));
    }
    items.append(destItem);

    // 3. Protection mode & switchover readiness
    const QString prot = dbInfo.protectionMode.trimmed().toUpper();
    YashanDbaRpoCheckItem protItem;
    protItem.category = trText(QStringLiteral("RPO 保护"));
    protItem.checkName = trText(QStringLiteral("数据保护级别"));
    if (prot.contains(QLatin1String("MAXIMUM PROTECTION")) ||
        prot.contains(QLatin1String("MAXIMUM AVAILABILITY"))) {
        protItem.status = QStringLiteral("PASS");
        protItem.detail = trText(QStringLiteral("保护模式：%1（目标 RPO≈0）")).arg(dbInfo.protectionMode);
    } else if (prot.isEmpty()) {
        protItem.status = QStringLiteral("WARN");
        protItem.detail = trText(QStringLiteral("未采集保护模式，建议确认主备同步模式"));
    } else {
        protItem.status = QStringLiteral("WARN");
        protItem.detail = trText(QStringLiteral("当前模式：%1，主库故障时可能存在异步日志延迟")).arg(dbInfo.protectionMode);
    }
    items.append(protItem);

    // 4. Archive log count / retention window
    int activeLogs = 0;
    for (int i = 0; i < int(logs.size()); ++i) {
        if (logs.at(i).deleted.trimmed().compare(QStringLiteral("YES"), Qt::CaseInsensitive) != 0)
            ++activeLogs;
    }
    YashanDbaRpoCheckItem retItem;
    retItem.category = trText(QStringLiteral("保留窗口"));
    retItem.checkName = trText(QStringLiteral("归档日志保留周期"));
    if (retentionDays >= 7 && activeLogs > 0) {
        retItem.status = QStringLiteral("PASS");
        retItem.detail = trText(QStringLiteral("保留策略 %1 天，当前可见未清理归档 %2 份"))
                             .arg(retentionDays)
                             .arg(activeLogs);
    } else if (retentionDays < 7) {
        retItem.status = QStringLiteral("WARN");
        retItem.detail = trText(QStringLiteral("保留周期仅 %1 天，生产环境建议至少保留 7 天"))
                             .arg(retentionDays);
    } else {
        retItem.status = QStringLiteral("WARN");
        retItem.detail = trText(QStringLiteral("保留周期 %1 天，但尚未采集到 V$ARCHIVED_LOG 记录"))
                             .arg(retentionDays);
    }
    items.append(retItem);

    return items;
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Query Execution
// ---------------------------------------------------------------------------

QueryResult YashanDbaExecuteSql(const ConnectionProfile &profile,
                                const QString &sql,
                                const Cancellation &cancel,
                                QueryLimits limits) {
    if (limits.maxRows <= 0)
        limits.maxRows = kDefaultYashanDbaMaxRows;
    if (limits.maxBytes <= 0)
        limits.maxBytes = kDefaultYashanDbaMaxBytes;
    if (limits.maxCellBytes <= 0)
        limits.maxCellBytes = kDefaultYashanDbaMaxCellBytes;

    if (isCancelled(cancel)) {
        QueryResult cancelled;
        cancelled.cancelled = true;
        return cancelled;
    }
    try {
        auto db = connectDatabase(profile);
        if (!db) {
            QueryResult err;
            err.error = trText(QStringLiteral("无法创建 YashanDB 数据库会话"));
            return err;
        }
        return db->execute(sql, limits, cancel);
    } catch (const std::exception &e) {
        QueryResult err;
        err.error = QString::fromUtf8(e.what());
        return err;
    } catch (...) {
        QueryResult err;
        err.error = trText(QStringLiteral("执行 YashanDB DBA 命令时发生未知错误"));
        return err;
    }
}

} // namespace quesail
