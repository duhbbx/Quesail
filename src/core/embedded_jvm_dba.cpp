// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/embedded_jvm_dba.hpp"

#include "quesail/database.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>
#include <QStringList>
#include <QVariant>

#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMinRowsLimit = 1;
constexpr int kMaxRowsLimit = 500;
constexpr int kMaxIdentifierLen = 128;
constexpr int kMaxPathLen = 1024;
constexpr int kDefaultMaxBytes = 4 * 1024 * 1024;
constexpr int kDefaultMaxCellBytes = 32768;

int clampLimit(int value, int minVal = kMinRowsLimit, int maxVal = kMaxRowsLimit) {
    return std::max(minVal, std::min(value, maxVal));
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

void ensureSupportedEngine(DatabaseKind kind) {
    if (!EmbeddedJvmDbaIsSupported(kind)) {
        throw std::runtime_error(
            trText(QStringLiteral("不支持的嵌入式 JVM SQL 数据库类型：%1"))
                .arg(databaseKindName(kind))
                .toStdString());
    }
}

void ensureSafeSingleLine(const QString &value, const QString &label, bool required, int maxLen = kMaxPathLen) {
    const QString trimmed = value.trimmed();
    if (required && trimmed.isEmpty()) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能为空")).arg(label).toStdString());
    }
    if (containsControlChars(value, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(label).toStdString());
    }
    if (int(trimmed.size()) > maxLen) {
        throw std::runtime_error(
            trText(QStringLiteral("%1长度超过上限（%2 字符）")).arg(label).arg(maxLen).toStdString());
    }
}

QString validatePath(const QString &path, const QString &label) {
    const QString trimmed = path.trimmed();
    ensureSafeSingleLine(trimmed, label, true, kMaxPathLen);
    if (trimmed.contains(QLatin1Char(';'))) {
        throw std::runtime_error(
            trText(QStringLiteral("%1不能包含分号")).arg(label).toStdString());
    }
    return trimmed;
}

QString validateCliToken(const QString &value, const QString &label) {
    ensureSafeSingleLine(value, label, false, kMaxPathLen);
    QString escaped = value.trimmed();
    escaped.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    escaped.replace(QLatin1Char('"'), QStringLiteral("\\\""));
    return escaped;
}

int findColumnIndex(const QStringList &columns, const QStringList &candidates) {
    for (int ci = 0; ci < int(candidates.size()); ++ci) {
        const QString &cand = candidates.at(ci);
        for (int i = 0; i < int(columns.size()); ++i) {
            if (columns.at(i).compare(cand, Qt::CaseInsensitive) == 0)
                return i;
        }
    }
    return -1;
}

QString cellText(const QVector<QVariant> &row, int index) {
    if (index < 0 || index >= int(row.size()))
        return {};
    const QVariant v = row.at(index);
    if (!v.isValid() || v.isNull())
        return {};
    return v.toString();
}

QString firstNonEmptyCell(const QVector<QVariant> &row,
                          const QStringList &columns,
                          const QStringList &candidates) {
    const int idx = findColumnIndex(columns, candidates);
    return idx >= 0 ? cellText(row, idx) : QString{};
}

QString fetchFirstWord(const QString &sqlLimitPrefix, int limit) {
    const int bounded = clampLimit(limit);
    return sqlLimitPrefix.arg(bounded);
}

bool isCancelled(const Cancellation &cancel) {
    return cancel && cancel->load();
}

QString formatRedactedUrl(const QString &rawUrl) {
    return EmbeddedJvmDbaRedactSecrets(rawUrl);
}

} // namespace

// ---------------------------------------------------------------------------
// Engine Metadata & Validation Helpers
// ---------------------------------------------------------------------------

bool EmbeddedJvmDbaIsSupported(DatabaseKind kind) {
    return isH2Family(kind) || kind == DatabaseKind::HsqlDb || kind == DatabaseKind::Derby;
}

struct EmbeddedJvmMeta {
    DatabaseKind kind;
    const char *key;
    const char *displayName;
};

constexpr EmbeddedJvmMeta kEmbeddedJvmMeta[] = {
    {DatabaseKind::H2, "h2", "H2"},
    {DatabaseKind::H2Legacy, "h2_legacy", "H2 (Legacy 1.x)"},
    {DatabaseKind::HsqlDb, "hsqldb", "HSQLDB"},
    {DatabaseKind::Derby, "derby", "Apache Derby"},
};

QString EmbeddedJvmDbaEngineKey(DatabaseKind kind) {
    for (int i = 0; i < int(sizeof(kEmbeddedJvmMeta) / sizeof(kEmbeddedJvmMeta[0])); ++i) {
        if (kEmbeddedJvmMeta[i].kind == kind)
            return QString::fromLatin1(kEmbeddedJvmMeta[i].key);
    }
    return QStringLiteral("unsupported");
}

QString EmbeddedJvmDbaEngineDisplayName(DatabaseKind kind) {
    for (int i = 0; i < int(sizeof(kEmbeddedJvmMeta) / sizeof(kEmbeddedJvmMeta[0])); ++i) {
        if (kEmbeddedJvmMeta[i].kind == kind)
            return QString::fromLatin1(kEmbeddedJvmMeta[i].displayName);
    }
    return databaseKindName(kind);
}

QString EmbeddedJvmDbaDefaultJdbcUrl(const ConnectionProfile &profile) {
    if (!profile.jdbcConnectionUrl.trimmed().isEmpty()) {
        return formatRedactedUrl(profile.jdbcConnectionUrl.trimmed());
    }
    const QString host = profile.host.trimmed().isEmpty() ? QStringLiteral("localhost") : profile.host.trimmed();
    const QString db = profile.database.trimmed().isEmpty() ? QStringLiteral("test") : profile.database.trimmed();
    if (isH2Family(profile.driver)) {
        if (profile.h2File) {
            return QStringLiteral("jdbc:h2:file:%1").arg(db);
        }
        const int port = profile.port > 0 ? profile.port : 9092;
        return QStringLiteral("jdbc:h2:tcp://%1:%2/%3").arg(host).arg(port).arg(db);
    }
    if (profile.driver == DatabaseKind::HsqlDb) {
        const int port = profile.port > 0 ? profile.port : 9001;
        return QStringLiteral("jdbc:hsqldb:hsql://%1:%2/%3").arg(host).arg(port).arg(db);
    }
    if (profile.driver == DatabaseKind::Derby) {
        const int port = profile.port > 0 ? profile.port : 1527;
        return QStringLiteral("jdbc:derby://%1:%2/%3").arg(host).arg(port).arg(db);
    }
    return {};
}

QString EmbeddedJvmDbaQuoteIdentifier(const QString &identifier, const QString &label) {
    const QString fieldLabel = label.isEmpty() ? trText(QStringLiteral("标识符")) : label;
    const QString trimmed = identifier.trimmed();
    ensureSafeSingleLine(trimmed, fieldLabel, true, kMaxIdentifierLen);
    QString escaped = trimmed;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString EmbeddedJvmDbaQuoteLiteral(const QString &value, const QString &label) {
    const QString fieldLabel = label.isEmpty() ? trText(QStringLiteral("字符串参数")) : label;
    if (containsControlChars(value, false)) {
        throw std::runtime_error(
            trText(QStringLiteral("%1包含非法控制字符")).arg(fieldLabel).toStdString());
    }
    QString escaped = value;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

QString EmbeddedJvmDbaRedactSecrets(const QString &text) {
    if (text.isEmpty())
        return text;
    QString out = text;

    // Key-value password parameters in URLs or inlineRc strings (password=..., pwd=..., pass=...)
    static const QRegularExpression kvRegex(
        R"re(((?:^|[^A-Za-z0-9])(?:password|passwd|pwd|pass)\s*[:=]\s*)(?:"[^"]*"|'[^']*'|[^;&,\s]+))re",
        QRegularExpression::CaseInsensitiveOption);
    out.replace(kvRegex, QStringLiteral("\\1<PASSWORD>"));

    // CLI flags --password <val>, -password <val>, -p <val> (case-sensitive -P)
    static const QRegularExpression flagRegex(
        R"re(((?:^|[^A-Za-z0-9])(?i:--password|-password|--passwd|--pwd)(?:\s+|=))(?:"[^"]*"|'[^']*'|[^\s]+))re");
    out.replace(flagRegex, QStringLiteral("\\1<PASSWORD>"));

    static const QRegularExpression shortFlagRegex(
        R"re(((?:^|[^A-Za-z0-9])-P\s+)(?:"[^"]*"|'[^']*'|[^\s]+))re");
    out.replace(shortFlagRegex, QStringLiteral("\\1<PASSWORD>"));

    return out;
}

// ---------------------------------------------------------------------------
// 1. Storage Engine Settings & Compaction
// ---------------------------------------------------------------------------

QString EmbeddedJvmDbaBuildSettingsSql(DatabaseKind kind, int limit) {
    ensureSupportedEngine(kind);
    const int bounded = clampLimit(limit);
    if (isH2Family(kind)) {
        return QStringLiteral(
                   "SELECT SETTING_NAME, SETTING_VALUE FROM INFORMATION_SCHEMA.SETTINGS "
                   "ORDER BY SETTING_NAME LIMIT %1;")
            .arg(bounded);
    }
    if (kind == DatabaseKind::HsqlDb) {
        return QStringLiteral(
                   "SELECT PROPERTY_NAME, PROPERTY_VALUE FROM INFORMATION_SCHEMA.SYSTEM_PROPERTIES "
                   "ORDER BY PROPERTY_NAME LIMIT %1;")
            .arg(bounded);
    }
    // Derby
    return QStringLiteral(
               "SELECT * FROM SYSCS_DIAG.DATABASE_PROPERTIES FETCH FIRST %1 ROWS ONLY;")
        .arg(bounded);
}

QVector<EmbeddedJvmDbaSettingEntry> EmbeddedJvmDbaParseSettings(const QueryResult &result) {
    QVector<EmbeddedJvmDbaSettingEntry> out;
    const QStringList nameCols = QStringList{
        QStringLiteral("SETTING_NAME"),
        QStringLiteral("NAME"),
        QStringLiteral("PROPERTY_NAME"),
        QStringLiteral("KEY")
    };
    const QStringList valCols = QStringList{
        QStringLiteral("SETTING_VALUE"),
        QStringLiteral("VALUE"),
        QStringLiteral("PROPERTY_VALUE"),
        QStringLiteral("SETTING")
    };
    out.reserve(int(result.rows.size()));
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        EmbeddedJvmDbaSettingEntry entry;
        entry.name = firstNonEmptyCell(row, result.columns, nameCols);
        entry.value = firstNonEmptyCell(row, result.columns, valCols);
        if (entry.name.isEmpty() && int(row.size()) >= 1)
            entry.name = cellText(row, 0);
        if (entry.value.isEmpty() && int(row.size()) >= 2)
            entry.value = cellText(row, 1);
        out.append(entry);
    }
    return out;
}

QString EmbeddedJvmDbaBuildCompactSql(DatabaseKind kind,
                                      const QString &action,
                                      const QString &schema,
                                      const QString &table,
                                      bool purge) {
    ensureSupportedEngine(kind);
    const QString act = action.trimmed().toLower();
    if (isH2Family(kind)) {
        if (act == QLatin1String("shutdown_compact"))
            return QStringLiteral("SHUTDOWN COMPACT;");
        if (act == QLatin1String("shutdown_defrag"))
            return QStringLiteral("SHUTDOWN DEFRAG;");
        if (act == QLatin1String("checkpoint_sync"))
            return QStringLiteral("CHECKPOINT SYNC;");
        if (act == QLatin1String("checkpoint"))
            return QStringLiteral("CHECKPOINT;");
        throw std::runtime_error(
            trText(QStringLiteral("不支持的 H2 压缩操作：%1")).arg(action).toStdString());
    }
    if (kind == DatabaseKind::HsqlDb) {
        if (act == QLatin1String("checkpoint_defrag"))
            return QStringLiteral("CHECKPOINT DEFRAG;");
        if (act == QLatin1String("checkpoint"))
            return QStringLiteral("CHECKPOINT;");
        if (act == QLatin1String("shutdown_compact"))
            return QStringLiteral("SHUTDOWN COMPACT;");
        throw std::runtime_error(
            trText(QStringLiteral("不支持的 HSQLDB 压缩操作：%1")).arg(action).toStdString());
    }
    // Derby
    if (act == QLatin1String("checkpoint")) {
        return QStringLiteral("CALL SYSCS_UTIL.SYSCS_CHECKPOINT_DATABASE();");
    }
    if (act == QLatin1String("compress_table") || act == QLatin1String("inplace_compress")) {
        const QString effectiveSchema = schema.trimmed().isEmpty() ? QStringLiteral("APP") : schema.trimmed();
        ensureSafeSingleLine(effectiveSchema, trText(QStringLiteral("Schema 名称")), true, kMaxIdentifierLen);
        ensureSafeSingleLine(table, trText(QStringLiteral("表名")), true, kMaxIdentifierLen);
        const QString qSchema = EmbeddedJvmDbaQuoteLiteral(effectiveSchema, trText(QStringLiteral("Schema 名称")));
        const QString qTable = EmbeddedJvmDbaQuoteLiteral(table.trimmed(), trText(QStringLiteral("表名")));
        if (act == QLatin1String("inplace_compress")) {
            const int flag = purge ? 1 : 0;
            return QStringLiteral("CALL SYSCS_UTIL.SYSCS_INPLACE_COMPRESS_TABLE(%1, %2, %3, %3, %3);")
                .arg(qSchema, qTable)
                .arg(flag);
        }
        return QStringLiteral("CALL SYSCS_UTIL.SYSCS_COMPRESS_TABLE(%1, %2, %3);")
            .arg(qSchema, qTable)
            .arg(purge ? 1 : 0);
    }
    throw std::runtime_error(
        trText(QStringLiteral("不支持的 Derby 压缩操作：%1")).arg(action).toStdString());
}

// ---------------------------------------------------------------------------
// 2. Sessions, Locks & Transactions Diagnostics
// ---------------------------------------------------------------------------

QString EmbeddedJvmDbaBuildSessionsSql(DatabaseKind kind, int limit) {
    ensureSupportedEngine(kind);
    const int bounded = clampLimit(limit);
    if (isH2Family(kind)) {
        return QStringLiteral("SELECT * FROM INFORMATION_SCHEMA.SESSIONS LIMIT %1;").arg(bounded);
    }
    if (kind == DatabaseKind::HsqlDb) {
        return QStringLiteral("SELECT * FROM INFORMATION_SCHEMA.SYSTEM_SESSIONS LIMIT %1;").arg(bounded);
    }
    return fetchFirstWord(
        QStringLiteral("SELECT * FROM SYSCS_DIAG.TRANSACTION_TABLE FETCH FIRST %1 ROWS ONLY;"), bounded);
}

QVector<EmbeddedJvmDbaSessionEntry> EmbeddedJvmDbaParseSessions(DatabaseKind kind,
                                                                const QueryResult &result) {
    ensureSupportedEngine(kind);
    QVector<EmbeddedJvmDbaSessionEntry> out;
    out.reserve(int(result.rows.size()));
    const QStringList idCols = QStringList{
        QStringLiteral("SESSION_ID"), QStringLiteral("ID"), QStringLiteral("XID")
    };
    const QStringList userCols = QStringList{
        QStringLiteral("USER_NAME"), QStringLiteral("USER"), QStringLiteral("USERNAME")
    };
    const QStringList startCols = QStringList{
        QStringLiteral("SESSION_START"), QStringLiteral("CONNECTED"), QStringLiteral("FIRST_INSTANT")
    };
    const QStringList sqlCols = QStringList{
        QStringLiteral("CURRENT_COMMAND_SQL"), QStringLiteral("SQL_STATEMENT"),
        QStringLiteral("STATEMENT"), QStringLiteral("SQL_TEXT")
    };
    const QStringList stateCols = QStringList{
        QStringLiteral("SESSION_STATE"), QStringLiteral("STATE"),
        QStringLiteral("AUTOCOMMIT"), QStringLiteral("STATUS")
    };
    const QStringList clientCols = QStringList{
        QStringLiteral("CLIENT_INFO"), QStringLiteral("CLIENT_ADDRESS"),
        QStringLiteral("ISOLATION_LEVEL"), QStringLiteral("TYPE")
    };
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        EmbeddedJvmDbaSessionEntry e;
        e.sessionId = firstNonEmptyCell(row, result.columns, idCols);
        e.userName = firstNonEmptyCell(row, result.columns, userCols);
        e.startedAt = firstNonEmptyCell(row, result.columns, startCols);
        e.currentSql = firstNonEmptyCell(row, result.columns, sqlCols);
        e.state = firstNonEmptyCell(row, result.columns, stateCols);
        e.clientInfo = firstNonEmptyCell(row, result.columns, clientCols);
        out.append(e);
    }
    return out;
}

QString EmbeddedJvmDbaBuildLocksSql(DatabaseKind kind, int limit) {
    ensureSupportedEngine(kind);
    const int bounded = clampLimit(limit);
    if (isH2Family(kind)) {
        return QStringLiteral("SELECT * FROM INFORMATION_SCHEMA.LOCKS LIMIT %1;").arg(bounded);
    }
    if (kind == DatabaseKind::HsqlDb) {
        return trText(QStringLiteral("-- HSQLDB 通过 SYSTEM_SESSIONS 查看会话与等待锁状态\n")) +
               QStringLiteral("SELECT * FROM INFORMATION_SCHEMA.SYSTEM_SESSIONS LIMIT %1;").arg(bounded);
    }
    return QStringLiteral("SELECT * FROM SYSCS_DIAG.LOCK_TABLE FETCH FIRST %1 ROWS ONLY;").arg(bounded);
}

QVector<EmbeddedJvmDbaLockEntry> EmbeddedJvmDbaParseLocks(DatabaseKind kind,
                                                          const QueryResult &result) {
    ensureSupportedEngine(kind);
    QVector<EmbeddedJvmDbaLockEntry> out;
    out.reserve(int(result.rows.size()));
    const QStringList sidCols = QStringList{
        QStringLiteral("SESSION_ID"), QStringLiteral("XID"), QStringLiteral("ID")
    };
    const QStringList resCols = QStringList{
        QStringLiteral("TABLE_NAME"), QStringLiteral("TABLENAME"),
        QStringLiteral("OBJECT_NAME"), QStringLiteral("TABLE_SCHEMA")
    };
    const QStringList typeCols = QStringList{
        QStringLiteral("LOCK_TYPE"), QStringLiteral("TYPE")
    };
    const QStringList modeCols = QStringList{
        QStringLiteral("MODE"), QStringLiteral("LOCK_MODE"), QStringLiteral("LOCKNAME")
    };
    const QStringList stateCols = QStringList{
        QStringLiteral("STATE"), QStringLiteral("LOCK_STATE"), QStringLiteral("SESSION_STATE")
    };
    const QStringList txCols = QStringList{
        QStringLiteral("TRANSACTION_ID"), QStringLiteral("XID"), QStringLiteral("GLOBAL_XID")
    };
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        EmbeddedJvmDbaLockEntry e;
        e.sessionId = firstNonEmptyCell(row, result.columns, sidCols);
        e.tableOrResource = firstNonEmptyCell(row, result.columns, resCols);
        e.lockType = firstNonEmptyCell(row, result.columns, typeCols);
        e.lockMode = firstNonEmptyCell(row, result.columns, modeCols);
        e.state = firstNonEmptyCell(row, result.columns, stateCols);
        e.transactionId = firstNonEmptyCell(row, result.columns, txCols);
        out.append(e);
    }
    return out;
}

QString EmbeddedJvmDbaBuildTransactionsSql(DatabaseKind kind, int limit) {
    ensureSupportedEngine(kind);
    const int bounded = clampLimit(limit);
    if (isH2Family(kind)) {
        return QStringLiteral("SELECT * FROM INFORMATION_SCHEMA.SESSIONS LIMIT %1;").arg(bounded);
    }
    if (kind == DatabaseKind::HsqlDb) {
        return QStringLiteral("SELECT * FROM INFORMATION_SCHEMA.SYSTEM_SESSIONS LIMIT %1;").arg(bounded);
    }
    return QStringLiteral("SELECT * FROM SYSCS_DIAG.TRANSACTION_TABLE FETCH FIRST %1 ROWS ONLY;").arg(bounded);
}

QVector<EmbeddedJvmDbaTransactionEntry> EmbeddedJvmDbaParseTransactions(DatabaseKind kind,
                                                                        const QueryResult &result) {
    ensureSupportedEngine(kind);
    QVector<EmbeddedJvmDbaTransactionEntry> out;
    out.reserve(int(result.rows.size()));
    const QStringList xidCols = QStringList{
        QStringLiteral("XID"), QStringLiteral("TRANSACTION_ID"),
        QStringLiteral("SESSION_ID"), QStringLiteral("ID")
    };
    const QStringList gxidCols = QStringList{
        QStringLiteral("GLOBAL_XID"), QStringLiteral("STATEMENT_ID")
    };
    const QStringList userCols = QStringList{
        QStringLiteral("USERNAME"), QStringLiteral("USER_NAME"), QStringLiteral("USER")
    };
    const QStringList typeCols = QStringList{
        QStringLiteral("TYPE"), QStringLiteral("ISOLATION_LEVEL")
    };
    const QStringList statusCols = QStringList{
        QStringLiteral("STATUS"), QStringLiteral("STATE"),
        QStringLiteral("SESSION_STATE"), QStringLiteral("CONTAINS_UNCOMMITTED")
    };
    const QStringList firstCols = QStringList{
        QStringLiteral("FIRST_INSTANT"), QStringLiteral("SESSION_START"), QStringLiteral("CONNECTED")
    };
    const QStringList sqlCols = QStringList{
        QStringLiteral("SQL_TEXT"), QStringLiteral("CURRENT_COMMAND_SQL"),
        QStringLiteral("STATEMENT"), QStringLiteral("SQL_STATEMENT")
    };
    for (int r = 0; r < int(result.rows.size()); ++r) {
        const auto &row = result.rows.at(r);
        EmbeddedJvmDbaTransactionEntry e;
        e.xid = firstNonEmptyCell(row, result.columns, xidCols);
        e.globalXid = firstNonEmptyCell(row, result.columns, gxidCols);
        e.userName = firstNonEmptyCell(row, result.columns, userCols);
        e.type = firstNonEmptyCell(row, result.columns, typeCols);
        e.status = firstNonEmptyCell(row, result.columns, statusCols);
        e.firstInstant = firstNonEmptyCell(row, result.columns, firstCols);
        e.sqlText = firstNonEmptyCell(row, result.columns, sqlCols);
        out.append(e);
    }
    return out;
}

// ---------------------------------------------------------------------------
// 3. Online Backup & Script Import/Export
// ---------------------------------------------------------------------------

QString EmbeddedJvmDbaBuildBackupSql(DatabaseKind kind,
                                     const QString &targetPath,
                                     bool blocking) {
    ensureSupportedEngine(kind);
    const QString path = validatePath(targetPath, trText(QStringLiteral("备份路径")));
    const QString qPath = EmbeddedJvmDbaQuoteLiteral(path, trText(QStringLiteral("备份路径")));
    if (isH2Family(kind)) {
        return QStringLiteral("BACKUP TO %1;").arg(qPath);
    }
    if (kind == DatabaseKind::HsqlDb) {
        const QString mode = blocking ? QStringLiteral("BLOCKING") : QStringLiteral("NOT BLOCKING");
        return QStringLiteral("BACKUP DATABASE TO %1 %2;").arg(qPath, mode);
    }
    return QStringLiteral("CALL SYSCS_UTIL.SYSCS_BACKUP_DATABASE(%1);").arg(qPath);
}

QString EmbeddedJvmDbaBuildExportScriptSql(DatabaseKind kind,
                                           const QString &targetPath,
                                           bool includeData,
                                           bool compressionGzip,
                                           const QString &schema,
                                           const QString &table) {
    ensureSupportedEngine(kind);
    const QString path = validatePath(targetPath, trText(QStringLiteral("导出脚本路径")));
    const QString qPath = EmbeddedJvmDbaQuoteLiteral(path, trText(QStringLiteral("导出脚本路径")));
    if (isH2Family(kind)) {
        QStringList parts = QStringList{QStringLiteral("SCRIPT")};
        if (!includeData)
            parts.append(QStringLiteral("NODATA"));
        parts.append(QStringLiteral("TO"));
        parts.append(qPath);
        if (compressionGzip)
            parts.append(QStringLiteral("COMPRESSION GZIP"));
        return parts.join(QLatin1Char(' ')) + QLatin1Char(';');
    }
    if (kind == DatabaseKind::HsqlDb) {
        return QStringLiteral("SCRIPT %1;").arg(qPath);
    }
    // Derby uses SYSCS_EXPORT_TABLE for structured export
    const QString effectiveSchema = schema.trimmed().isEmpty() ? QStringLiteral("APP") : schema.trimmed();
    ensureSafeSingleLine(effectiveSchema, trText(QStringLiteral("Schema 名称")), true, kMaxIdentifierLen);
    ensureSafeSingleLine(table, trText(QStringLiteral("表名")), true, kMaxIdentifierLen);
    const QString qSchema = EmbeddedJvmDbaQuoteLiteral(effectiveSchema, trText(QStringLiteral("Schema 名称")));
    const QString qTable = EmbeddedJvmDbaQuoteLiteral(table.trimmed(), trText(QStringLiteral("表名")));
    return QStringLiteral("CALL SYSCS_UTIL.SYSCS_EXPORT_TABLE(%1, %2, %3, NULL, NULL, 'UTF-8');")
        .arg(qSchema, qTable, qPath);
}

QString EmbeddedJvmDbaBuildRunScriptSql(DatabaseKind kind,
                                        const QString &sourcePath,
                                        bool compressionGzip) {
    ensureSupportedEngine(kind);
    const QString path = validatePath(sourcePath, trText(QStringLiteral("导入脚本路径")));
    const QString qPath = EmbeddedJvmDbaQuoteLiteral(path, trText(QStringLiteral("导入脚本路径")));
    if (isH2Family(kind)) {
        QString sql = QStringLiteral("RUNSCRIPT FROM %1").arg(qPath);
        if (compressionGzip)
            sql.append(QStringLiteral(" COMPRESSION GZIP"));
        return sql + QLatin1Char(';');
    }
    if (kind == DatabaseKind::HsqlDb) {
        return trText(QStringLiteral("-- HSQLDB 请使用 SqlTool 执行脚本：\\i %1")).arg(path);
    }
    return trText(QStringLiteral("-- Apache Derby 请使用 ij 工具执行脚本：RUN %1;")).arg(qPath);
}

// ---------------------------------------------------------------------------
// 4. Index Statistics, Trace Levels & Redacted JDBC CLI Templates
// ---------------------------------------------------------------------------

QString EmbeddedJvmDbaBuildAnalyzeSql(DatabaseKind kind,
                                      const QString &schema,
                                      const QString &table,
                                      int sampleSize) {
    ensureSupportedEngine(kind);
    if (sampleSize < 0) {
        throw std::runtime_error(
            trText(QStringLiteral("采样行数不能为负数")).toStdString());
    }
    if (isH2Family(kind)) {
        if (sampleSize > 0) {
            return QStringLiteral("ANALYZE SAMPLE_SIZE %1;").arg(sampleSize);
        }
        return QStringLiteral("ANALYZE;");
    }
    if (kind == DatabaseKind::HsqlDb) {
        return trText(QStringLiteral("-- HSQLDB 查询表与索引统计信息\n")) +
               QStringLiteral("SELECT * FROM INFORMATION_SCHEMA.SYSTEM_TABLESTATS;");
    }
    // Derby
    const QString effectiveSchema = schema.trimmed().isEmpty() ? QStringLiteral("APP") : schema.trimmed();
    ensureSafeSingleLine(effectiveSchema, trText(QStringLiteral("Schema 名称")), true, kMaxIdentifierLen);
    ensureSafeSingleLine(table, trText(QStringLiteral("表名")), true, kMaxIdentifierLen);
    const QString qSchema = EmbeddedJvmDbaQuoteLiteral(effectiveSchema, trText(QStringLiteral("Schema 名称")));
    const QString qTable = EmbeddedJvmDbaQuoteLiteral(table.trimmed(), trText(QStringLiteral("表名")));
    return QStringLiteral("CALL SYSCS_UTIL.SYSCS_UPDATE_STATISTICS(%1, %2, NULL);").arg(qSchema, qTable);
}

QString EmbeddedJvmDbaBuildTraceLevelSql(DatabaseKind kind,
                                         const QString &target,
                                         int level) {
    ensureSupportedEngine(kind);
    const QString t = target.trimmed().toLower();
    if (isH2Family(kind)) {
        if (level < 0 || level > 4) {
            throw std::runtime_error(
                trText(QStringLiteral("H2 跟踪级别必须在 0 到 4 之间")).toStdString());
        }
        if (t == QLatin1String("file") || t.isEmpty()) {
            return QStringLiteral("SET TRACE_LEVEL_FILE %1;").arg(level);
        }
        if (t == QLatin1String("system_out")) {
            return QStringLiteral("SET TRACE_LEVEL_SYSTEM_OUT %1;").arg(level);
        }
        throw std::runtime_error(
            trText(QStringLiteral("不支持的 H2 日志目标：%1")).arg(target).toStdString());
    }
    if (kind == DatabaseKind::HsqlDb) {
        if (t == QLatin1String("sql")) {
            if (level < 0 || level > 3) {
                throw std::runtime_error(
                    trText(QStringLiteral("HSQLDB SQL 日志级别必须在 0 到 3 之间")).toStdString());
            }
            return QStringLiteral("SET DATABASE EVENT LOG SQL LEVEL %1;").arg(level);
        }
        if (t == QLatin1String("event") || t.isEmpty()) {
            if (level < 0 || level > 4) {
                throw std::runtime_error(
                    trText(QStringLiteral("HSQLDB 事件日志级别必须在 0 到 4 之间")).toStdString());
            }
            return QStringLiteral("SET DATABASE EVENT LOG LEVEL %1;").arg(level);
        }
        throw std::runtime_error(
            trText(QStringLiteral("不支持的 HSQLDB 日志目标：%1")).arg(target).toStdString());
    }
    // Derby properties
    if (level < 0 || level > 1) {
        throw std::runtime_error(
            trText(QStringLiteral("Derby 诊断开关取值必须为 0 或 1")).toStdString());
    }
    const QString propVal = (level > 0) ? QStringLiteral("true") : QStringLiteral("false");
    QString propKey;
    if (t == QLatin1String("log_statement") || t.isEmpty()) {
        propKey = QStringLiteral("derby.language.logStatementText");
    } else if (t == QLatin1String("deadlock_trace")) {
        propKey = QStringLiteral("derby.locks.deadlockTrace");
    } else if (t == QLatin1String("infolog_append")) {
        propKey = QStringLiteral("derby.infolog.append");
    } else {
        throw std::runtime_error(
            trText(QStringLiteral("不支持的 Derby 诊断属性：%1")).arg(target).toStdString());
    }
    return QStringLiteral("CALL SYSCS_UTIL.SYSCS_SET_DATABASE_PROPERTY('%1', '%2');")
        .arg(propKey, propVal);
}

QString EmbeddedJvmDbaBuildCliCommand(const ConnectionProfile &profile,
                                      const QString &toolName,
                                      const QString &scriptPath) {
    ensureSupportedEngine(profile.driver);
    const QString url = validateCliToken(EmbeddedJvmDbaDefaultJdbcUrl(profile),
                                         trText(QStringLiteral("JDBC 连接地址")));
    const QString user = validateCliToken(profile.user.trimmed().isEmpty() ? QStringLiteral("sa") : profile.user.trimmed(),
                                          trText(QStringLiteral("用户名")));
    const QString jar = profile.jdbcDriverJar.trimmed().isEmpty()
                            ? (isH2Family(profile.driver)
                                   ? QStringLiteral("h2.jar")
                                   : (profile.driver == DatabaseKind::HsqlDb
                                          ? QStringLiteral("sqltool.jar:hsqldb.jar")
                                          : QStringLiteral("derbytools.jar:derby.jar")))
                            : validateCliToken(profile.jdbcDriverJar.trimmed(), trText(QStringLiteral("JDBC 驱动 JAR")));
    const QString script = scriptPath.trimmed().isEmpty()
                               ? QString{}
                               : validateCliToken(scriptPath.trimmed(), trText(QStringLiteral("脚本路径")));
    const QString tool = toolName.trimmed().toLower();

    QString cmd;
    if (isH2Family(profile.driver) || tool == QLatin1String("h2_shell")) {
        cmd = QStringLiteral("java -cp \"%1\" org.h2.tools.Shell -url \"%2\" -user \"%3\" -password \"<PASSWORD>\"")
                  .arg(jar, url, user);
        if (!script.isEmpty()) {
            cmd.append(QStringLiteral(" -script \"%1\"").arg(script));
        }
        return EmbeddedJvmDbaRedactSecrets(cmd);
    }
    if (profile.driver == DatabaseKind::HsqlDb || tool == QLatin1String("sqltool")) {
        cmd = QStringLiteral("java -cp \"%1\" org.hsqldb.cmdline.SqlTool --inlineRc=\"url=%2,user=%3,password=<PASSWORD>\"")
                  .arg(jar, url, user);
        if (!script.isEmpty()) {
            cmd.append(QStringLiteral(" \"%1\"").arg(script));
        }
        return EmbeddedJvmDbaRedactSecrets(cmd);
    }
    // Apache Derby ij
    cmd = QStringLiteral("java -cp \"%1\" org.apache.derby.tools.ij\n"
                         "-- CONNECT '%2;user=%3;password=<PASSWORD>';")
              .arg(jar, url, user);
    if (!script.isEmpty()) {
        cmd.append(QStringLiteral("\n-- RUN '%1';").arg(script));
    }
    return EmbeddedJvmDbaRedactSecrets(cmd);
}

// ---------------------------------------------------------------------------
// 5. Bounded Live Execution Helper
// ---------------------------------------------------------------------------

QueryResult EmbeddedJvmDbaExecuteSql(const ConnectionProfile &profile,
                                     const QString &sql,
                                     const Cancellation &cancel,
                                     QueryLimits limits) {
    if (isCancelled(cancel)) {
        QueryResult cancelled;
        cancelled.cancelled = true;
        return cancelled;
    }
    if (!EmbeddedJvmDbaIsSupported(profile.driver)) {
        QueryResult err;
        err.error = trText(QStringLiteral("不支持的嵌入式 JVM SQL 数据库类型：%1"))
                        .arg(databaseKindName(profile.driver));
        return err;
    }
    const QueryLimits boundedLimits{
        clampLimit(limits.maxRows, 1, 500),
        std::min<qint64>(std::max<qint64>(limits.maxBytes, 65536), kDefaultMaxBytes),
        std::min(std::max(limits.maxCellBytes, 256), kDefaultMaxCellBytes)
    };
    try {
        auto db = connectDatabase(profile);
        if (!db) {
            QueryResult err;
            err.error = trText(QStringLiteral("无法创建嵌入式 JVM 数据库会话"));
            return err;
        }
        return db->execute(sql, boundedLimits, cancel);
    } catch (const std::exception &e) {
        QueryResult err;
        err.error = QString::fromUtf8(e.what());
        return err;
    } catch (...) {
        QueryResult err;
        err.error = trText(QStringLiteral("执行嵌入式 JVM DBA 命令时发生未知错误"));
        return err;
    }
}

} // namespace quesail
