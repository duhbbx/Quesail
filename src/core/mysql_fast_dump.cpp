// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/mysql_fast_dump.hpp"

#include "quesail/dump_executor.hpp"
#include "quesail/i18n.hpp"
#include "quesail/ssh_tunnel.hpp"

#include <QDir>
#include <QFileInfo>
#include <QIODevice>
#include <QRegularExpression>
#include <QSaveFile>
#include <QVector>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace quesail {
namespace {

constexpr int kMaxCollectorRows = 100000;
constexpr int kMaxCollectorCellBytes = 1048576; // 1 MiB, matches Collector limit.

QByteArray escapeMysqlStringBytes(const QByteArray& raw) {
    QByteArray out;
    out.reserve(int(raw.size()) + 16);
    out.append('\'');
    const char* data = raw.constData();
    const int len = int(raw.size());
    for (int i = 0; i < len; ++i) {
        const unsigned char c = static_cast<unsigned char>(data[i]);
        switch (c) {
        case '\\':
            out.append("\\\\", 2);
            break;
        case '\'':
            out.append("\\'", 2);
            break;
        case '\0':
            out.append("\\0", 2);
            break;
        case '\r':
            out.append("\\r", 2);
            break;
        case '\n':
            out.append("\\n", 2);
            break;
        case 0x1A:
            out.append("\\Z", 2);
            break;
        default:
            out.append(static_cast<char>(c));
            break;
        }
    }
    out.append('\'');
    return out;
}

QString escapeMysqlStringSql(const QString& text) {
    QString out;
    out.reserve(int(text.size()) + 8);
    for (const QChar ch : text) {
        if (ch == QLatin1Char('\\'))
            out += QStringLiteral("\\\\");
        else if (ch == QLatin1Char('\''))
            out += QStringLiteral("''");
        else
            out += ch;
    }
    return out;
}

QString normalizeBaseDataType(const QString& rawType) {
    QString t = rawType.trimmed().toLower();
    const int paren = t.indexOf(QLatin1Char('('));
    if (paren >= 0)
        t = t.left(paren).trimmed();
    // Strip trailing modifiers like "unsigned", "zerofill".
    if (t.endsWith(QLatin1String(" zerofill")))
        t = t.left(int(t.size()) - 9).trimmed();
    if (t.endsWith(QLatin1String(" unsigned")))
        t = t.left(int(t.size()) - 9).trimmed();
    if (t.endsWith(QLatin1String(" signed")))
        t = t.left(int(t.size()) - 7).trimmed();
    return t;
}

QByteArray formatBitLiteralBytes(const QByteArray& bytes) {
    if (bytes.isEmpty())
        return QByteArrayLiteral("b'0'");
    QByteArray bits;
    bits.reserve(int(bytes.size()) * 8 + 3);
    bool started = false;
    for (int i = 0; i < int(bytes.size()); ++i) {
        const unsigned char b = static_cast<unsigned char>(bytes.at(i));
        for (int bit = 7; bit >= 0; --bit) {
            const bool one = ((b >> bit) & 1u) != 0;
            if (one)
                started = true;
            if (started)
                bits.append(one ? '1' : '0');
        }
    }
    if (bits.isEmpty())
        bits.append('0');
    return QByteArrayLiteral("b'") + bits + '\'';
}

bool wildcardMatchCaseInsensitive(const QString& text, const QString& pattern) {
    const int tLen = int(text.size());
    const int pLen = int(pattern.size());
    int ti = 0;
    int pi = 0;
    int starIdx = -1;
    int matchIdx = 0;
    while (ti < tLen) {
        if (pi < pLen && (pattern.at(pi) == QLatin1Char('?') ||
                          pattern.at(pi).toLower() == text.at(ti).toLower())) {
            ++ti;
            ++pi;
        } else if (pi < pLen && pattern.at(pi) == QLatin1Char('*')) {
            starIdx = pi;
            matchIdx = ti;
            ++pi;
        } else if (starIdx >= 0) {
            pi = starIdx + 1;
            ++matchIdx;
            ti = matchIdx;
        } else {
            return false;
        }
    }
    while (pi < pLen && pattern.at(pi) == QLatin1Char('*'))
        ++pi;
    return pi == pLen;
}

bool matchesTableFilter(const QString& dbName,
                        const QString& tableName,
                        const QStringList& includePatterns,
                        const QStringList& excludePatterns) {
    const QString qualified = dbName.isEmpty() ? tableName : (dbName + QLatin1Char('.') + tableName);
    auto matchesAny = [&](const QStringList& patterns) {
        for (const QString& raw : patterns) {
            const QString pat = raw.trimmed();
            if (pat.isEmpty())
                continue;
            if (pat.contains(QLatin1Char('.'))) {
                if (wildcardMatchCaseInsensitive(qualified, pat))
                    return true;
            } else if (wildcardMatchCaseInsensitive(tableName, pat)) {
                return true;
            }
        }
        return false;
    };
    if (!includePatterns.isEmpty() && !matchesAny(includePatterns))
        return false;
    if (!excludePatterns.isEmpty() && matchesAny(excludePatterns))
        return false;
    return true;
}

QString lookupTableWhereClause(const QString& dbName,
                               const QString& tableName,
                               const MysqlFastDumpOptions& options) {
    const QString qualified = dbName.isEmpty() ? tableName : (dbName + QLatin1Char('.') + tableName);
    auto exactQualified = options.tableWhereClauses.constFind(qualified);
    if (exactQualified != options.tableWhereClauses.constEnd() && !exactQualified.value().trimmed().isEmpty())
        return exactQualified.value().trimmed();
    auto exactTable = options.tableWhereClauses.constFind(tableName);
    if (exactTable != options.tableWhereClauses.constEnd() && !exactTable.value().trimmed().isEmpty())
        return exactTable.value().trimmed();
    for (auto it = options.tableWhereClauses.constBegin(); it != options.tableWhereClauses.constEnd(); ++it) {
        const QString key = it.key().trimmed();
        const QString val = it.value().trimmed();
        if (val.isEmpty())
            continue;
        if (key.compare(qualified, Qt::CaseInsensitive) == 0 ||
            key.compare(tableName, Qt::CaseInsensitive) == 0) {
            return val;
        }
    }
    return options.globalWhereClause.trimmed();
}

QStringList lookupTablePartitions(const QString& dbName,
                                  const QString& tableName,
                                  const MysqlFastDumpOptions& options) {
    if (options.tablePartitions.isEmpty())
        return {};
    const QString qualified = dbName.isEmpty() ? tableName : (dbName + QLatin1Char('.') + tableName);
    auto exactQualified = options.tablePartitions.constFind(qualified);
    if (exactQualified != options.tablePartitions.constEnd() && !exactQualified.value().isEmpty())
        return exactQualified.value();
    auto exactTable = options.tablePartitions.constFind(tableName);
    if (exactTable != options.tablePartitions.constEnd() && !exactTable.value().isEmpty())
        return exactTable.value();
    for (auto it = options.tablePartitions.constBegin(); it != options.tablePartitions.constEnd(); ++it) {
        const QString key = it.key().trimmed();
        if (!it.value().isEmpty() &&
            (key.compare(qualified, Qt::CaseInsensitive) == 0 ||
             key.compare(tableName, Qt::CaseInsensitive) == 0)) {
            return it.value();
        }
    }
    return {};
}

int columnIndexByName(const QueryResult& res, const QString& name, int fallback) {
    for (int i = 0; i < int(res.columns.size()); ++i) {
        if (res.columns.at(i).compare(name, Qt::CaseInsensitive) == 0)
            return i;
    }
    return fallback;
}

void writeAll(QIODevice& output, const QByteArray& bytes) {
    if (bytes.isEmpty())
        return;
    const qint64 written = output.write(bytes);
    if (written != bytes.size()) {
        throw std::runtime_error(
            quesail::trText(QStringLiteral("写入转储输出失败：%1")).arg(output.errorString()).toStdString());
    }
}

void ensureSemicolonNewline(QByteArray& sql) {
    while (!sql.isEmpty() && (sql.endsWith('\n') || sql.endsWith('\r') || sql.endsWith(' ') || sql.endsWith('\t')))
        sql.chop(1);
    if (sql.isEmpty())
        return;
    if (!sql.endsWith(';'))
        sql.append(';');
    sql.append('\n');
}

QByteArray applyOptionalOmitQualifier(const QByteArray& rawStmt,
                                      const QString& databaseName,
                                      bool omitSchemaQualifier) {
    if (!omitSchemaQualifier || databaseName.isEmpty() || rawStmt.isEmpty())
        return rawStmt;
    return rewriteDumpStatementOmitQualifier(rawStmt, sql::Dialect::MySQL, databaseName);
}

bool isCancelled(const TaskContext& task) {
    return task.cancel && task.cancel->load();
}

void throwIfCancelled(const TaskContext& task) {
    if (isCancelled(task))
        throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止")).toStdString());
}

void checkQueryError(const QueryResult& res, const TaskContext& task, const QString& context) {
    if (res.cancelled || isCancelled(task))
        throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止")).toStdString());
    if (!res.error.isEmpty()) {
        throw std::runtime_error(
            quesail::trText(QStringLiteral("%1：%2")).arg(context, res.error).toStdString());
    }
}

struct ColumnMeta {
    QString name;
    QString dataType;
    bool isGenerated = false;
    bool isPrimaryKey = false;
};

struct RoutineMeta {
    QString name;
    QString type; // PROCEDURE or FUNCTION
};

struct TriggerMeta {
    QString name;
    QString tableName;
};

void initWorkerSession(Database& db, bool wantSnapshot, bool* tzUtcOk, const TaskContext& task) {
    const QueryLimits smallLimits{8, 4096, 4096};
    try {
        (void)db.execute(QStringLiteral("SET SESSION sql_quote_show_create = 1"), smallLimits, task.cancel);
    } catch (const std::exception&) {
        // Optional on some MySQL-compatible proxies.
    }
    bool tzOk = false;
    try {
        const auto r = db.execute(QStringLiteral("SET SESSION time_zone = '+00:00'"), smallLimits, task.cancel);
        tzOk = r.error.isEmpty() && !r.cancelled;
    } catch (const std::exception&) {
        tzOk = false;
    }
    if (tzUtcOk)
        *tzUtcOk = tzOk;
    if (wantSnapshot) {
        try {
            (void)db.execute(QStringLiteral("SET SESSION TRANSACTION ISOLATION LEVEL REPEATABLE READ"),
                             smallLimits, task.cancel);
        } catch (const std::exception&) {
            // Best-effort; some engines (e.g. TiDB) may ignore or reject.
        }
        try {
            const auto snap = db.execute(
                QStringLiteral("START TRANSACTION WITH CONSISTENT SNAPSHOT"), smallLimits, task.cancel);
            if (!snap.error.isEmpty()) {
                (void)db.execute(QStringLiteral("START TRANSACTION"), smallLimits, task.cancel);
            }
        } catch (const std::exception&) {
            try {
                (void)db.execute(QStringLiteral("START TRANSACTION"), smallLimits, task.cancel);
            } catch (const std::exception&) {
                // Continue without explicit transaction if unsupported.
            }
        }
    }
}

void rollbackBestEffort(Database& db) {
    try {
        auto dummy = cancellation();
        (void)db.execute(QStringLiteral("ROLLBACK"), QueryLimits{4, 1024, 1024}, dummy);
    } catch (const std::exception&) {
        // Ignore rollback failure on closing session.
    }
}

QByteArray buildHeaderBytes(bool setUtcTimeZone) {
    QByteArray header;
    header += "-- Quesail Native MySQL Dump\n";
    header += "/*!40101 SET @OLD_CHARACTER_SET_CLIENT=@@CHARACTER_SET_CLIENT */;\n";
    header += "/*!40101 SET @OLD_CHARACTER_SET_RESULTS=@@CHARACTER_SET_RESULTS */;\n";
    header += "/*!40101 SET @OLD_COLLATION_CONNECTION=@@COLLATION_CONNECTION */;\n";
    header += "/*!50503 SET NAMES utf8mb4 */;\n";
    if (setUtcTimeZone) {
        header += "/*!40103 SET @OLD_TIME_ZONE=@@TIME_ZONE */;\n";
        header += "/*!40103 SET TIME_ZONE='+00:00' */;\n";
    }
    header += "/*!40014 SET @OLD_UNIQUE_CHECKS=@@UNIQUE_CHECKS, UNIQUE_CHECKS=0 */;\n";
    header += "/*!40014 SET @OLD_FOREIGN_KEY_CHECKS=@@FOREIGN_KEY_CHECKS, FOREIGN_KEY_CHECKS=0 */;\n";
    header += "/*!40101 SET @OLD_SQL_MODE=@@SQL_MODE, SQL_MODE='NO_AUTO_VALUE_ON_ZERO' */;\n";
    header += "/*!40111 SET @OLD_SQL_NOTES=@@SQL_NOTES, SQL_NOTES=0 */;\n\n";
    return header;
}

QByteArray buildFooterBytes(bool setUtcTimeZone) {
    QByteArray footer;
    footer += "\n";
    if (setUtcTimeZone)
        footer += "/*!40103 SET TIME_ZONE=@OLD_TIME_ZONE */;\n";
    footer += "/*!40101 SET SQL_MODE=@OLD_SQL_MODE */;\n";
    footer += "/*!40014 SET FOREIGN_KEY_CHECKS=@OLD_FOREIGN_KEY_CHECKS */;\n";
    footer += "/*!40014 SET UNIQUE_CHECKS=@OLD_UNIQUE_CHECKS */;\n";
    footer += "/*!40101 SET CHARACTER_SET_CLIENT=@OLD_CHARACTER_SET_CLIENT */;\n";
    footer += "/*!40101 SET CHARACTER_SET_RESULTS=@OLD_CHARACTER_SET_RESULTS */;\n";
    footer += "/*!40101 SET COLLATION_CONNECTION=@OLD_COLLATION_CONNECTION */;\n";
    footer += "/*!40111 SET SQL_NOTES=@OLD_SQL_NOTES */;\n";
    return footer;
}

bool isBinaryFieldResultType(const QString& resultType) {
    const QString upper = resultType.trimmed().toUpper();
    return upper.startsWith(QLatin1String("BINARY")) ||
           upper.startsWith(QLatin1String("VARBINARY")) ||
           upper.contains(QLatin1String("BLOB")) ||
           upper.startsWith(QLatin1String("BIT")) ||
           upper.startsWith(QLatin1String("GEOMETRY")) ||
           upper.startsWith(QLatin1String("VECTOR"));
}

QByteArray exportTableData(Database& db,
                           const QString& databaseName,
                           const QString& tableName,
                           const QVector<ColumnMeta>& allColumns,
                           const MysqlFastDumpOptions& options,
                           const TaskContext& task) {
    const QString qDb = mysqlQuoteIdentifier(databaseName);
    const QString qTable = mysqlQuoteIdentifier(tableName);
    const QString whereClause = lookupTableWhereClause(databaseName, tableName, options);

    QVector<ColumnMeta> exportCols;
    QVector<int> pkPositions;
    for (int i = 0; i < int(allColumns.size()); ++i) {
        const auto& c = allColumns.at(i);
        if (c.isGenerated)
            continue;
        if (c.isPrimaryKey)
            pkPositions.append(int(exportCols.size()));
        exportCols.append(c);
    }

    const int pageRows = std::clamp(options.dataPageRows, 1, 50000);
    const int maxRowsPerInsert = std::clamp(options.maxRowsPerInsert, 1, 10000);
    const int maxBytesPerInsert = std::clamp(options.maxBytesPerInsert, 1024, 16 * 1024 * 1024);
    const qint64 pageMaxBytes = std::max<qint64>(1024 * 1024, options.dataPageMaxBytes);
    const QueryLimits pageLimits{std::min(pageRows + 1, kMaxCollectorRows), pageMaxBytes, kMaxCollectorCellBytes};

    const bool hasExplicitCols = !exportCols.isEmpty();
    QString selectList;
    QByteArray insertColList;
    if (hasExplicitCols) {
        QStringList quotedCols;
        quotedCols.reserve(int(exportCols.size()));
        for (const auto& c : exportCols)
            quotedCols << mysqlQuoteIdentifier(c.name);
        selectList = quotedCols.join(QStringLiteral(", "));
        insertColList = QByteArrayLiteral(" (") + selectList.toUtf8() + ')';
    } else {
        selectList = QStringLiteral("*");
    }

    bool useKeyset = false;
    int pkColIdx = -1;
    QString pkColQuoted;
    QString pkColType;
    if (hasExplicitCols && pkPositions.size() == 1) {
        const int pos = pkPositions.at(0);
        const auto& pkCol = exportCols.at(pos);
        if (isMysqlIntegerDataType(pkCol.dataType)) {
            useKeyset = true;
            pkColIdx = pos;
            pkColQuoted = mysqlQuoteIdentifier(pkCol.name);
            pkColType = pkCol.dataType;
        }
    }

    QByteArray out;
    QByteArray insertPrefix;
    if (hasExplicitCols) {
        insertPrefix = QByteArrayLiteral("INSERT INTO ") + qTable.toUtf8() +
                       insertColList + QByteArrayLiteral(" VALUES\n");
    }

    QByteArray currentBatch;
    int batchRows = 0;
    auto flushBatch = [&] {
        if (batchRows > 0 && !currentBatch.isEmpty()) {
            out.append(currentBatch);
            out.append(";\n");
            currentBatch.clear();
            batchRows = 0;
        }
    };

    bool hasLastPk = false;
    QString lastPkLiteral;
    qint64 offset = 0;

    for (;;) {
        throwIfCancelled(task);
        QString sql;
        QStringList whereParts;
        if (!whereClause.isEmpty())
            whereParts << (QLatin1Char('(') + whereClause + QLatin1Char(')'));
        if (useKeyset && hasLastPk)
            whereParts << (pkColQuoted + QStringLiteral(" > ") + lastPkLiteral);
        QString partitionClause;
        const QStringList selectedParts = lookupTablePartitions(databaseName, tableName, options);
        if (!selectedParts.isEmpty()) {
            QStringList quotedParts;
            for (const QString& p : selectedParts) {
                const QString trimmed = p.trimmed();
                if (!trimmed.isEmpty())
                    quotedParts << mysqlQuoteIdentifier(trimmed);
            }
            if (!quotedParts.isEmpty())
                partitionClause = QStringLiteral(" PARTITION (%1)").arg(quotedParts.join(QStringLiteral(", ")));
        }
        sql = QStringLiteral("SELECT %1 FROM %2.%3%4").arg(selectList, qDb, qTable, partitionClause);
        if (!whereParts.isEmpty())
            sql += QStringLiteral(" WHERE ") + whereParts.join(QStringLiteral(" AND "));
        if (useKeyset) {
            sql += QStringLiteral(" ORDER BY %1 ASC LIMIT %2").arg(pkColQuoted).arg(pageRows);
        } else {
            sql += QStringLiteral(" LIMIT %1 OFFSET %2").arg(pageRows).arg(offset);
        }

        const QueryResult res = db.execute(sql, pageLimits, task.cancel);
        checkQueryError(res, task,
                        quesail::trText(QStringLiteral("读取表 %1 数据失败")).arg(tableName));
        if (res.cellTruncated) {
            throw std::runtime_error(
                quesail::trText(QStringLiteral("表 %1 中存在超过单列上限的大字段，无法安全完整转储"))
                    .arg(tableName)
                    .toStdString());
        }
        if (res.rows.isEmpty())
            break;

        if (insertPrefix.isEmpty()) {
            QStringList discovered;
            discovered.reserve(int(res.columns.size()));
            for (const QString& col : res.columns)
                discovered << mysqlQuoteIdentifier(col);
            if (!discovered.isEmpty()) {
                insertPrefix = QByteArrayLiteral("INSERT INTO ") + qTable.toUtf8() +
                               QByteArrayLiteral(" (") +
                               discovered.join(QStringLiteral(", ")).toUtf8() +
                               QByteArrayLiteral(") VALUES\n");
            } else {
                insertPrefix = QByteArrayLiteral("INSERT INTO ") + qTable.toUtf8() +
                               QByteArrayLiteral(" VALUES\n");
            }
        }

        const int rowCount = int(res.rows.size());
        const int colCount = hasExplicitCols ? int(exportCols.size()) : int(res.columns.size());
        for (int r = 0; r < rowCount; ++r) {
            if ((r & 63) == 0)
                throwIfCancelled(task);
            const auto& row = res.rows.at(r);
            QByteArray tuple;
            tuple.reserve(colCount * 16 + 8);
            tuple.append('(');
            const int n = std::min<int>(colCount, int(row.size()));
            for (int c = 0; c < n; ++c) {
                if (c > 0)
                    tuple.append(',');
                const QString colType = hasExplicitCols
                    ? exportCols.at(c).dataType
                    : res.columnTypes.value(c);
                const bool isBin = isBinaryFieldResultType(res.columnTypes.value(c));
                tuple.append(formatMysqlSqlLiteral(row.at(c), colType, isBin));
            }
            tuple.append(')');

            if (batchRows > 0 &&
                (batchRows >= maxRowsPerInsert ||
                 int(currentBatch.size()) + 2 + int(tuple.size()) > maxBytesPerInsert)) {
                flushBatch();
            }
            if (batchRows == 0) {
                currentBatch = insertPrefix;
            } else {
                currentBatch.append(",\n");
            }
            currentBatch.append(tuple);
            ++batchRows;
        }

        if (useKeyset && pkColIdx >= 0) {
            const auto& lastRow = res.rows.at(rowCount - 1);
            if (pkColIdx >= int(lastRow.size()) || !lastRow.at(pkColIdx).isValid() || lastRow.at(pkColIdx).isNull()) {
                // Unexpected NULL PK value; cannot safely continue keyset pagination.
                break;
            }
            const QByteArray lit = formatMysqlSqlLiteral(lastRow.at(pkColIdx), pkColType, false);
            if (lit.isEmpty() || lit == "NULL" || lit.startsWith('\'')) {
                useKeyset = false;
                offset += rowCount;
            } else {
                hasLastPk = true;
                lastPkLiteral = QString::fromUtf8(lit);
            }
        } else {
            offset += rowCount;
        }

        if (!res.truncated && rowCount < pageRows)
            break;
    }

    flushBatch();
    return out;
}

QByteArray wrapRoutineOrTriggerBlock(const QByteArray& dropStmt, QByteArray ddl) {
    ensureSemicolonNewline(ddl);
    // Strip trailing ";\n" so DELIMITER ;; cleanly closes the statement.
    if (ddl.endsWith(";\n"))
        ddl.chop(2);
    while (!ddl.isEmpty() && (ddl.endsWith(' ') || ddl.endsWith('\t') || ddl.endsWith('\r') || ddl.endsWith('\n')))
        ddl.chop(1);
    if (ddl.isEmpty())
        return {};
    QByteArray out;
    if (!dropStmt.isEmpty())
        out += dropStmt;
    out += "DELIMITER ;;\n";
    out += ddl;
    out += " ;;\n";
    out += "DELIMITER ;\n\n";
    return out;
}

} // namespace

bool usesFastMysqlDump(DatabaseKind kind) {
    return isMySqlFamily(kind) && kind != DatabaseKind::Dolt && kind != DatabaseKind::OceanBase;
}

bool isLoopbackHost(const QString& host) {
    const QString h = host.trimmed().toLower();
    return h.isEmpty() ||
           h == QLatin1String("localhost") ||
           h == QLatin1String("127.0.0.1") ||
           h == QLatin1String("::1") ||
           h == QLatin1String("0:0:0:0:0:0:0:1");
}

QString mysqlQuoteIdentifier(const QString& ident) {
    QString out;
    out.reserve(int(ident.size()) + 4);
    out.append(QLatin1Char('`'));
    for (const QChar ch : ident) {
        if (ch == QLatin1Char('`'))
            out.append(QStringLiteral("``"));
        else
            out.append(ch);
    }
    out.append(QLatin1Char('`'));
    return out;
}

bool isMysqlNumericDataType(const QString& dataType) {
    const QString t = normalizeBaseDataType(dataType);
    return t == QLatin1String("tinyint") ||
           t == QLatin1String("smallint") ||
           t == QLatin1String("mediumint") ||
           t == QLatin1String("int") ||
           t == QLatin1String("integer") ||
           t == QLatin1String("bigint") ||
           t == QLatin1String("decimal") ||
           t == QLatin1String("dec") ||
           t == QLatin1String("numeric") ||
           t == QLatin1String("fixed") ||
           t == QLatin1String("float") ||
           t == QLatin1String("double") ||
           t == QLatin1String("double precision") ||
           t == QLatin1String("real") ||
           t == QLatin1String("year");
}

bool isMysqlIntegerDataType(const QString& dataType) {
    const QString t = normalizeBaseDataType(dataType);
    return t == QLatin1String("tinyint") ||
           t == QLatin1String("smallint") ||
           t == QLatin1String("mediumint") ||
           t == QLatin1String("int") ||
           t == QLatin1String("integer") ||
           t == QLatin1String("bigint");
}

bool isMysqlBinaryDataType(const QString& dataType) {
    const QString t = normalizeBaseDataType(dataType);
    return t == QLatin1String("binary") ||
           t == QLatin1String("varbinary") ||
           t == QLatin1String("tinyblob") ||
           t == QLatin1String("blob") ||
           t == QLatin1String("mediumblob") ||
           t == QLatin1String("longblob") ||
           t == QLatin1String("vector");
}

bool isMysqlBitDataType(const QString& dataType) {
    return normalizeBaseDataType(dataType) == QLatin1String("bit");
}

bool isMysqlGeometryDataType(const QString& dataType) {
    const QString t = normalizeBaseDataType(dataType);
    return t == QLatin1String("geometry") ||
           t == QLatin1String("point") ||
           t == QLatin1String("linestring") ||
           t == QLatin1String("polygon") ||
           t == QLatin1String("multipoint") ||
           t == QLatin1String("multilinestring") ||
           t == QLatin1String("multipolygon") ||
           t == QLatin1String("geometrycollection");
}

bool isMysqlGeneratedColumnExtra(const QString& extra) {
    return extra.contains(QStringLiteral("GENERATED"), Qt::CaseInsensitive) ||
           extra.contains(QStringLiteral("ROW START"), Qt::CaseInsensitive) ||
           extra.contains(QStringLiteral("ROW END"), Qt::CaseInsensitive) ||
           extra.contains(QStringLiteral("SYSTEM_TIME"), Qt::CaseInsensitive);
}

QByteArray stripMysqlCreateTablePartitionClause(const QByteArray& createTableSql) {
    if (createTableSql.isEmpty())
        return createTableSql;
    const QString text = QString::fromUtf8(createTableSql);
    static const QRegularExpression kCondPartRe(
        QStringLiteral(R"(\s*/\*!\d+\s+PARTITION\s+BY\b[\s\S]*?\*/)"),
        QRegularExpression::CaseInsensitiveOption);
    QString stripped = text;
    if (kCondPartRe.match(stripped).hasMatch()) {
        stripped.replace(kCondPartRe, QString());
        return stripped.toUtf8();
    }
    static const QRegularExpression kBarePartRe(
        QStringLiteral(R"(\s+PARTITION\s+BY\b[\s\S]*?(?=;\s*$|$))"),
        QRegularExpression::CaseInsensitiveOption);
    if (kBarePartRe.match(stripped).hasMatch()) {
        stripped.replace(kBarePartRe, QString());
        return stripped.toUtf8();
    }
    return createTableSql;
}

QByteArray formatMysqlSqlLiteral(const QVariant& value,
                                 const QString& columnDataType,
                                 bool isBinaryType) {
    if (!value.isValid() || value.isNull())
        return QByteArrayLiteral("NULL");

    if (isMysqlBitDataType(columnDataType)) {
        if (value.userType() == QMetaType::QByteArray)
            return formatBitLiteralBytes(value.toByteArray());
        const QString text = value.toString().trimmed();
        bool ok = false;
        const qulonglong num = text.toULongLong(&ok);
        if (ok) {
            if (num == 0)
                return QByteArrayLiteral("b'0'");
            QByteArray bits;
            qulonglong v = num;
            while (v > 0) {
                bits.prepend((v & 1ULL) ? '1' : '0');
                v >>= 1;
            }
            return QByteArrayLiteral("b'") + bits + '\'';
        }
        return formatBitLiteralBytes(text.toUtf8());
    }

    if (value.userType() == QMetaType::QByteArray ||
        isBinaryType ||
        isMysqlBinaryDataType(columnDataType) ||
        isMysqlGeometryDataType(columnDataType)) {
        const QByteArray bytes = (value.userType() == QMetaType::QByteArray)
            ? value.toByteArray()
            : value.toString().toUtf8();
        if (bytes.isEmpty())
            return QByteArrayLiteral("''");
        return QByteArrayLiteral("0x") + bytes.toHex();
    }

    const QString text = value.toString();
    if (isMysqlNumericDataType(columnDataType)) {
        static const QRegularExpression kStrictNumber(
            QStringLiteral("^-?[0-9]+(?:\\.[0-9]+)?(?:[eE][+-]?[0-9]+)?$"));
        if (kStrictNumber.match(text).hasMatch())
            return text.toUtf8();
    }

    return escapeMysqlStringBytes(text.toUtf8());
}

void writeMysqlFastDumpSql(Database& metadataDb,
                           const QString& databaseName,
                           QIODevice& output,
                           const TaskContext& task,
                           const MysqlFastDumpOptions& options) {
    if (databaseName.trimmed().isEmpty()) {
        throw std::runtime_error(
            quesail::trText(QStringLiteral("未指定要转储的 MySQL 数据库名称")).toStdString());
    }
    throwIfCancelled(task);

    const QString escapedDb = escapeMysqlStringSql(databaseName);
    const QueryLimits metaLimits{kMaxCollectorRows, 64LL * 1024 * 1024, kMaxCollectorCellBytes};

    // 1. Batched TABLES query (1 RTT).
    const QueryResult tablesRes = metadataDb.execute(
        QStringLiteral("SELECT TABLE_NAME, TABLE_TYPE FROM information_schema.TABLES "
                       "WHERE TABLE_SCHEMA = '%1' ORDER BY TABLE_NAME")
            .arg(escapedDb),
        metaLimits, task.cancel);
    checkQueryError(tablesRes, task,
                    quesail::trText(QStringLiteral("读取数据库 %1 对象列表失败")).arg(databaseName));

    QStringList baseTables;
    QStringList views;
    QStringList sequences;
    for (const auto& row : tablesRes.rows) {
        const QString name = row.value(0).toString();
        const QString type = row.value(1).toString().trimmed().toUpper();
        if (name.isEmpty())
            continue;
        if (!matchesTableFilter(databaseName, name, options.includeTablePatterns, options.excludeTablePatterns))
            continue;
        if (type == QLatin1String("VIEW"))
            views << name;
        else if (type == QLatin1String("SEQUENCE"))
            sequences << name;
        else
            baseTables << name;
    }

    // 2. Batched COLUMNS query (1 RTT when needed for data export or multi-view stub tables).
    QMap<QString, QVector<ColumnMeta>> tableColumns;
    QMap<QString, QStringList> viewColumns;
    const bool needColumns = (options.includeData && !baseTables.isEmpty()) ||
                             (options.includeViews && views.size() > 1);
    if (needColumns) {
        throwIfCancelled(task);
        const QueryResult colsRes = metadataDb.execute(
            QStringLiteral("SELECT TABLE_NAME, COLUMN_NAME, DATA_TYPE, EXTRA, COLUMN_KEY, ORDINAL_POSITION "
                           "FROM information_schema.COLUMNS WHERE TABLE_SCHEMA = '%1' "
                           "ORDER BY TABLE_NAME, ORDINAL_POSITION")
                .arg(escapedDb),
            metaLimits, task.cancel);
        checkQueryError(colsRes, task,
                        quesail::trText(QStringLiteral("读取数据库 %1 字段元数据失败")).arg(databaseName));
        for (const auto& row : colsRes.rows) {
            const QString tName = row.value(0).toString();
            const QString cName = row.value(1).toString();
            const QString dType = row.value(2).toString();
            const QString extra = row.value(3).toString();
            const QString cKey = row.value(4).toString().trimmed().toUpper();
            if (tName.isEmpty() || cName.isEmpty())
                continue;
            ColumnMeta meta;
            meta.name = cName;
            meta.dataType = dType;
            meta.isGenerated = isMysqlGeneratedColumnExtra(extra);
            meta.isPrimaryKey = (cKey == QLatin1String("PRI"));
            tableColumns[tName].append(meta);
            viewColumns[tName].append(cName);
        }
    }

    // 3. Batched TRIGGERS query (1 RTT when enabled).
    QVector<TriggerMeta> triggers;
    if (options.includeTriggers) {
        throwIfCancelled(task);
        const QueryResult trgRes = metadataDb.execute(
            QStringLiteral("SELECT TRIGGER_NAME, EVENT_OBJECT_TABLE FROM information_schema.TRIGGERS "
                           "WHERE TRIGGER_SCHEMA = '%1' ORDER BY EVENT_OBJECT_TABLE, TRIGGER_NAME")
                .arg(escapedDb),
            metaLimits, task.cancel);
        if (!trgRes.cancelled && trgRes.error.isEmpty()) {
            for (const auto& row : trgRes.rows) {
                const QString name = row.value(0).toString();
                const QString tbl = row.value(1).toString();
                if (name.isEmpty())
                    continue;
                if (!matchesTableFilter(databaseName, tbl, options.includeTablePatterns, options.excludeTablePatterns))
                    continue;
                TriggerMeta m;
                m.name = name;
                m.tableName = tbl;
                triggers.append(m);
            }
        }
    }

    // 4. Batched ROUTINES query (1 RTT when enabled; degrade gracefully on restricted privileges).
    QVector<RoutineMeta> routines;
    if (options.includeRoutines) {
        throwIfCancelled(task);
        try {
            const QueryResult rtnRes = metadataDb.execute(
                QStringLiteral("SELECT ROUTINE_NAME, ROUTINE_TYPE FROM information_schema.ROUTINES "
                               "WHERE ROUTINE_SCHEMA = '%1' ORDER BY ROUTINE_TYPE, ROUTINE_NAME")
                    .arg(escapedDb),
                metaLimits, task.cancel);
            if (!rtnRes.cancelled && rtnRes.error.isEmpty()) {
                for (const auto& row : rtnRes.rows) {
                    const QString name = row.value(0).toString();
                    const QString type = row.value(1).toString().trimmed().toUpper();
                    if (name.isEmpty())
                        continue;
                    if (type != QLatin1String("PROCEDURE") && type != QLatin1String("FUNCTION") &&
                        type != QLatin1String("PACKAGE") && type != QLatin1String("PACKAGE BODY"))
                        continue;
                    RoutineMeta m;
                    m.name = name;
                    m.type = type;
                    routines.append(m);
                }
                auto routineOrderRank = [](const QString& t) -> int {
                    if (t == QLatin1String("PACKAGE")) return 0;
                    if (t == QLatin1String("PACKAGE BODY")) return 1;
                    if (t == QLatin1String("FUNCTION")) return 2;
                    return 3;
                };
                std::stable_sort(routines.begin(), routines.end(),
                                 [&](const RoutineMeta& a, const RoutineMeta& b) {
                                     const int ra = routineOrderRank(a.type);
                                     const int rb = routineOrderRank(b.type);
                                     if (ra != rb)
                                         return ra < rb;
                                     return a.name.compare(b.name, Qt::CaseInsensitive) < 0;
                                 });
            }
        } catch (const std::exception&) {
            // Gracefully omit routines when server restricts information_schema.ROUTINES.
        }
    }

    // 5. Batched EVENTS query (1 RTT when enabled; TiDB/restricted replicas may not support).
    QStringList events;
    if (options.includeEvents) {
        throwIfCancelled(task);
        try {
            const QueryResult evRes = metadataDb.execute(
                QStringLiteral("SELECT EVENT_NAME FROM information_schema.EVENTS "
                               "WHERE EVENT_SCHEMA = '%1' ORDER BY EVENT_NAME")
                    .arg(escapedDb),
                metaLimits, task.cancel);
            if (!evRes.cancelled && evRes.error.isEmpty()) {
                for (const auto& row : evRes.rows) {
                    const QString name = row.value(0).toString();
                    if (!name.isEmpty())
                        events << name;
                }
            }
        } catch (const std::exception&) {
            // Gracefully omit events when unsupported.
        }
    }

    const int tableCount = int(baseTables.size());
    const int sequenceCount = (options.includeStructure || options.includeData) ? int(sequences.size()) : 0;
    const int viewCount = options.includeViews ? int(views.size()) : 0;
    const int routineCount = options.includeRoutines ? int(routines.size()) : 0;
    const int triggerCount = options.includeTriggers ? int(triggers.size()) : 0;
    const int eventCount = options.includeEvents ? int(events.size()) : 0;
    const int totalObjects = tableCount + sequenceCount + viewCount + routineCount + triggerCount + eventCount;

    std::atomic<int> doneObjects{0};
    std::mutex progressMu;
    auto reportObj = [&](const QString& phase) {
        const int done = doneObjects.fetch_add(1) + 1;
        if (options.onProgress) {
            std::lock_guard<std::mutex> lock(progressMu);
            options.onProgress(done, totalObjects, phase);
        }
    };

    // 6. Export tables (parallelized across bounded worker pool, reusing metadataDb as worker 0).
    QVector<QByteArray> ddlSlots(tableCount);
    QVector<QByteArray> dataSlots(tableCount);
    std::atomic<bool> allTzUtcOk{true};

    bool metaTzOk = false;
    initWorkerSession(metadataDb, tableCount > 0 && options.includeData, &metaTzOk, task);
    if (!metaTzOk)
        allTzUtcOk.store(false);

    if (tableCount > 0 && (options.includeStructure || options.includeData)) {
        const int maxWorkers = std::clamp(options.parallelism, 1, 8);
        const int workerCount = options.connectionFactory
            ? std::min<int>(maxWorkers, tableCount)
            : 1;

        std::atomic<int> cursor{0};
        std::atomic<bool> failed{false};
        std::mutex errMu;
        QString firstError;
        std::atomic<bool> firstCancelled{false};

        auto recordFailure = [&](const std::exception& ex) {
            const bool cancelled = isCancelled(task);
            if (cancelled)
                firstCancelled.store(true);
            failed.store(true);
            std::lock_guard<std::mutex> lock(errMu);
            if (firstError.isEmpty())
                firstError = QString::fromUtf8(ex.what());
        };

        const QString qDb = mysqlQuoteIdentifier(databaseName);
        auto exportOneTable = [&](Database& db, int idx) {
            const QString& tableName = baseTables.at(idx);
            throwIfCancelled(task);

            if (options.includeStructure) {
                const QString qTable = mysqlQuoteIdentifier(tableName);
                const QueryResult ddlRes = db.execute(
                    QStringLiteral("SHOW CREATE TABLE %1.%2").arg(qDb, qTable),
                    QueryLimits{8, 16 * 1024 * 1024, kMaxCollectorCellBytes},
                    task.cancel);
                checkQueryError(ddlRes, task,
                                quesail::trText(QStringLiteral("读取表 %1 结构失败")).arg(tableName));
                if (!ddlRes.rows.isEmpty()) {
                    const int colIdx = columnIndexByName(ddlRes, QStringLiteral("Create Table"), 1);
                    QByteArray ddl = ddlRes.rows.at(0).value(colIdx).toString().toUtf8();
                    if (!options.includePartitions)
                        ddl = stripMysqlCreateTablePartitionClause(ddl);
                    ensureSemicolonNewline(ddl);
                    ddl = applyOptionalOmitQualifier(ddl, databaseName, options.omitSchemaQualifier);
                    QByteArray block;
                    block += QByteArrayLiteral("-- Table structure for table ") + qTable.toUtf8() + '\n';
                    if (options.addDropStatements)
                        block += QByteArrayLiteral("DROP TABLE IF EXISTS ") + qTable.toUtf8() + ";\n";
                    block += ddl;
                    block += '\n';
                    ddlSlots[idx] = std::move(block);
                }
            }

            if (options.includeData) {
                const QByteArray dataBytes = exportTableData(
                    db, databaseName, tableName, tableColumns.value(tableName), options, task);
                if (!dataBytes.isEmpty()) {
                    const QString qTable = mysqlQuoteIdentifier(tableName);
                    QByteArray block;
                    block += QByteArrayLiteral("-- Dumping data for table ") + qTable.toUtf8() + '\n';
                    block += dataBytes;
                    block += '\n';
                    dataSlots[idx] = std::move(block);
                }
            }

            reportObj(quesail::trText(QStringLiteral("正在导出表 %1")).arg(tableName));
        };

        auto workerLoop = [&](Database& db) {
            for (;;) {
                if (failed.load() || isCancelled(task))
                    break;
                const int idx = cursor.fetch_add(1);
                if (idx >= tableCount)
                    break;
                try {
                    exportOneTable(db, idx);
                } catch (const std::exception& ex) {
                    recordFailure(ex);
                    break;
                }
            }
        };

        if (workerCount <= 1) {
            workerLoop(metadataDb);
        } else {
            std::vector<std::thread> workers;
            workers.reserve(std::size_t(workerCount - 1));
            for (int w = 1; w < workerCount; ++w) {
                workers.emplace_back([&] {
                    try {
                        auto workerDb = options.connectionFactory();
                        if (!workerDb)
                            throw std::runtime_error(
                                quesail::trText(QStringLiteral("无法创建 MySQL 并行导出连接")).toStdString());
                        bool tzOk = false;
                        initWorkerSession(*workerDb, options.includeData, &tzOk, task);
                        if (!tzOk)
                            allTzUtcOk.store(false);
                        workerLoop(*workerDb);
                        if (options.includeData)
                            rollbackBestEffort(*workerDb);
                    } catch (const std::exception& ex) {
                        recordFailure(ex);
                    }
                });
            }
            workerLoop(metadataDb);
            for (auto& th : workers)
                th.join();
        }

        if (options.includeData)
            rollbackBestEffort(metadataDb);

        if (firstCancelled.load() || isCancelled(task))
            throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止")).toStdString());
        if (failed.load())
            throw std::runtime_error(firstError.toStdString());
    }

    // 6b. MariaDB Sequences (exported before views/routines so dependencies resolve).
    QByteArray sequencesSection;
    if (sequenceCount > 0) {
        const QString qSeqDb = mysqlQuoteIdentifier(databaseName);
        const QueryLimits seqLimits{16, 16 * 1024 * 1024, kMaxCollectorCellBytes};
        for (const QString& seq : sequences) {
            throwIfCancelled(task);
            const QString qSeq = mysqlQuoteIdentifier(seq);
            if (options.includeStructure) {
                const QueryResult sRes = metadataDb.execute(
                    QStringLiteral("SHOW CREATE SEQUENCE %1.%2").arg(qSeqDb, qSeq), seqLimits, task.cancel);
                if (sRes.cancelled || isCancelled(task))
                    throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止")).toStdString());
                if (sRes.error.isEmpty() && !sRes.rows.isEmpty()) {
                    int colIdx = columnIndexByName(sRes, QStringLiteral("Create Table"), -1);
                    if (colIdx < 0)
                        colIdx = columnIndexByName(sRes, QStringLiteral("Create Sequence"), 1);
                    QByteArray stmt = sRes.rows.at(0).value(colIdx).toString().toUtf8();
                    ensureSemicolonNewline(stmt);
                    stmt = applyOptionalOmitQualifier(stmt, databaseName, options.omitSchemaQualifier);
                    sequencesSection += QByteArrayLiteral("-- Sequence structure for ") + qSeq.toUtf8() + '\n';
                    if (options.addDropStatements)
                        sequencesSection += QByteArrayLiteral("DROP SEQUENCE IF EXISTS ") + qSeq.toUtf8() + ";\n";
                    sequencesSection += stmt;
                    sequencesSection += '\n';
                }
            }
            if (options.includeData) {
                try {
                    const QueryResult valRes = metadataDb.execute(
                        QStringLiteral("SELECT next_not_cached_value FROM %1.%2").arg(qSeqDb, qSeq),
                        QueryLimits{4, 65536, 65536}, task.cancel);
                    if (!valRes.cancelled && valRes.error.isEmpty() && !valRes.rows.isEmpty() &&
                        !valRes.rows.at(0).value(0).isNull()) {
                        const QByteArray nextVal = valRes.rows.at(0).value(0).toString().trimmed().toUtf8();
                        bool ok = false;
                        (void)valRes.rows.at(0).value(0).toString().trimmed().toLongLong(&ok);
                        if (ok && !nextVal.isEmpty()) {
                            sequencesSection += QByteArrayLiteral("-- Sequence state for ") + qSeq.toUtf8() + '\n';
                            sequencesSection += QByteArrayLiteral("SELECT SETVAL(") + qSeq.toUtf8() +
                                                QByteArrayLiteral(", ") + nextVal + QByteArrayLiteral(", 0);\n\n");
                        }
                    }
                } catch (const std::exception&) {
                    // Best-effort: skip sequence state if unreadable.
                }
            }
            reportObj(quesail::trText(QStringLiteral("正在导出序列 %1")).arg(seq));
        }
    }

    const QString qDb = mysqlQuoteIdentifier(databaseName);
    const QueryLimits ddlLimits{16, 16 * 1024 * 1024, kMaxCollectorCellBytes};

    // 7. Views (only when present).
    QByteArray viewsSection;
    if (options.includeViews && !views.isEmpty()) {
        if (views.size() > 1) {
            viewsSection += "-- Temporary view structure stubs\n";
            for (const QString& v : views) {
                const QString qView = mysqlQuoteIdentifier(v);
                viewsSection += QByteArrayLiteral("/*!50001 DROP VIEW IF EXISTS ") + qView.toUtf8() + " */;\n";
                const QStringList cols = viewColumns.value(v);
                if (!cols.isEmpty()) {
                    viewsSection += QByteArrayLiteral("/*!50001 CREATE TABLE ") + qView.toUtf8() + " (\n";
                    for (int i = 0; i < int(cols.size()); ++i) {
                        if (i > 0)
                            viewsSection += ",\n";
                        viewsSection += QByteArrayLiteral("  ") + mysqlQuoteIdentifier(cols.at(i)).toUtf8() +
                                        QByteArrayLiteral(" tinyint NOT NULL");
                    }
                    viewsSection += "\n) ENGINE=MyISAM */;\n";
                }
            }
            viewsSection += '\n';
        }

        for (const QString& v : views) {
            throwIfCancelled(task);
            const QString qView = mysqlQuoteIdentifier(v);
            const QueryResult vRes = metadataDb.execute(
                QStringLiteral("SHOW CREATE VIEW %1.%2").arg(qDb, qView), ddlLimits, task.cancel);
            checkQueryError(vRes, task,
                            quesail::trText(QStringLiteral("读取视图 %1 定义失败")).arg(v));
            if (!vRes.rows.isEmpty()) {
                const int colIdx = columnIndexByName(vRes, QStringLiteral("Create View"), 1);
                QByteArray stmt = vRes.rows.at(0).value(colIdx).toString().toUtf8();
                ensureSemicolonNewline(stmt);
                stmt = applyOptionalOmitQualifier(stmt, databaseName, options.omitSchemaQualifier);
                viewsSection += QByteArrayLiteral("-- Final view structure for view ") + qView.toUtf8() + '\n';
                if (views.size() > 1)
                    viewsSection += QByteArrayLiteral("/*!50001 DROP TABLE IF EXISTS ") + qView.toUtf8() + " */;\n";
                else if (options.addDropStatements)
                    viewsSection += QByteArrayLiteral("DROP VIEW IF EXISTS ") + qView.toUtf8() + ";\n";
                viewsSection += stmt;
                viewsSection += '\n';
            }
            reportObj(quesail::trText(QStringLiteral("正在导出视图 %1")).arg(v));
        }
    }

    // 8. Routines (only when present).
    QByteArray routinesSection;
    if (options.includeRoutines && !routines.isEmpty()) {
        for (const auto& rt : routines) {
            throwIfCancelled(task);
            const QString qName = mysqlQuoteIdentifier(rt.name);
            const QueryResult rRes = metadataDb.execute(
                QStringLiteral("SHOW CREATE %1 %2.%3").arg(rt.type, qDb, qName), ddlLimits, task.cancel);
            if (rRes.cancelled || isCancelled(task))
                throw std::runtime_error(quesail::trText(QStringLiteral("操作已停止")).toStdString());
            const QString expectedCol = (rt.type == QLatin1String("FUNCTION"))
                ? QStringLiteral("Create Function")
                : (rt.type == QLatin1String("PACKAGE"))
                    ? QStringLiteral("Create Package")
                    : (rt.type == QLatin1String("PACKAGE BODY"))
                        ? QStringLiteral("Create Package Body")
                        : QStringLiteral("Create Procedure");
            const int colIdx = columnIndexByName(rRes, expectedCol, 2);
            const QVariant bodyVar = !rRes.rows.isEmpty() ? rRes.rows.at(0).value(colIdx) : QVariant{};
            if (!rRes.error.isEmpty() || !bodyVar.isValid() || bodyVar.isNull() || bodyVar.toString().trimmed().isEmpty()) {
                routinesSection += QByteArrayLiteral("-- Skipped ") + rt.type.toUtf8() + ' ' + qName.toUtf8() +
                                   QByteArrayLiteral(" (insufficient privileges)\n");
            } else {
                const bool isPackage = (rt.type == QLatin1String("PACKAGE") || rt.type == QLatin1String("PACKAGE BODY"));
                const int sqlModeCol = columnIndexByName(rRes, QStringLiteral("sql_mode"), -1);
                const QString sqlModeStr = (sqlModeCol >= 0 && !rRes.rows.isEmpty())
                    ? rRes.rows.at(0).value(sqlModeCol).toString()
                    : QString();
                const bool needsOracleMode = isPackage &&
                    sqlModeStr.contains(QStringLiteral("ORACLE"), Qt::CaseInsensitive);
                QByteArray stmt = bodyVar.toString().toUtf8();
                stmt = applyOptionalOmitQualifier(stmt, databaseName, options.omitSchemaQualifier);
                QByteArray dropStmt;
                if (options.addDropStatements)
                    dropStmt = QByteArrayLiteral("DROP ") + rt.type.toUtf8() +
                               QByteArrayLiteral(" IF EXISTS ") + qName.toUtf8() + ";\n";
                routinesSection += QByteArrayLiteral("-- Routine ") + rt.type.toUtf8() + ' ' + qName.toUtf8() + '\n';
                if (needsOracleMode) {
                    routinesSection += "SET @OLD_SQL_MODE_PKG=@@SQL_MODE;\n"
                                       "SET SQL_MODE=CONCAT_WS(',', @@SQL_MODE, 'ORACLE');\n";
                }
                routinesSection += wrapRoutineOrTriggerBlock(dropStmt, std::move(stmt));
                if (needsOracleMode)
                    routinesSection += "SET SQL_MODE=@OLD_SQL_MODE_PKG;\n";
            }
            reportObj(quesail::trText(QStringLiteral("正在导出例程 %1")).arg(rt.name));
        }
    }

    // 9. Triggers (only when present).
    QByteArray triggersSection;
    if (options.includeTriggers && !triggers.isEmpty()) {
        for (const auto& trg : triggers) {
            throwIfCancelled(task);
            const QString qName = mysqlQuoteIdentifier(trg.name);
            const QueryResult tRes = metadataDb.execute(
                QStringLiteral("SHOW CREATE TRIGGER %1.%2").arg(qDb, qName), ddlLimits, task.cancel);
            checkQueryError(tRes, task,
                            quesail::trText(QStringLiteral("读取触发器 %1 定义失败")).arg(trg.name));
            if (!tRes.rows.isEmpty()) {
                const int colIdx = columnIndexByName(tRes, QStringLiteral("SQL Original Statement"), 2);
                QByteArray stmt = tRes.rows.at(0).value(colIdx).toString().toUtf8();
                stmt = applyOptionalOmitQualifier(stmt, databaseName, options.omitSchemaQualifier);
                QByteArray dropStmt;
                if (options.addDropStatements)
                    dropStmt = QByteArrayLiteral("DROP TRIGGER IF EXISTS ") + qName.toUtf8() + ";\n";
                triggersSection += QByteArrayLiteral("-- Trigger ") + qName.toUtf8() + '\n';
                triggersSection += wrapRoutineOrTriggerBlock(dropStmt, std::move(stmt));
            }
            reportObj(quesail::trText(QStringLiteral("正在导出触发器 %1")).arg(trg.name));
        }
    }

    // 10. Events (only when present).
    QByteArray eventsSection;
    if (options.includeEvents && !events.isEmpty()) {
        for (const QString& ev : events) {
            throwIfCancelled(task);
            const QString qName = mysqlQuoteIdentifier(ev);
            const QueryResult eRes = metadataDb.execute(
                QStringLiteral("SHOW CREATE EVENT %1.%2").arg(qDb, qName), ddlLimits, task.cancel);
            checkQueryError(eRes, task,
                            quesail::trText(QStringLiteral("读取事件 %1 定义失败")).arg(ev));
            if (!eRes.rows.isEmpty()) {
                const int colIdx = columnIndexByName(eRes, QStringLiteral("Create Event"), 3);
                QByteArray stmt = eRes.rows.at(0).value(colIdx).toString().toUtf8();
                stmt = applyOptionalOmitQualifier(stmt, databaseName, options.omitSchemaQualifier);
                QByteArray dropStmt;
                if (options.addDropStatements)
                    dropStmt = QByteArrayLiteral("DROP EVENT IF EXISTS ") + qName.toUtf8() + ";\n";
                eventsSection += QByteArrayLiteral("-- Event ") + qName.toUtf8() + '\n';
                eventsSection += wrapRoutineOrTriggerBlock(dropStmt, std::move(stmt));
            }
            reportObj(quesail::trText(QStringLiteral("正在导出事件 %1")).arg(ev));
        }
    }

    // 11. Assemble deterministic SQL stream.
    const bool writeUtcHeader = allTzUtcOk.load();
    writeAll(output, buildHeaderBytes(writeUtcHeader));

    if (options.cycleFreeOrder) {
        for (int i = 0; i < tableCount; ++i)
            writeAll(output, ddlSlots.at(i));
        for (int i = 0; i < tableCount; ++i)
            writeAll(output, dataSlots.at(i));
    } else {
        for (int i = 0; i < tableCount; ++i) {
            writeAll(output, ddlSlots.at(i));
            writeAll(output, dataSlots.at(i));
        }
    }

    writeAll(output, sequencesSection);
    writeAll(output, viewsSection);
    writeAll(output, routinesSection);
    writeAll(output, triggersSection);
    writeAll(output, eventsSection);
    writeAll(output, buildFooterBytes(writeUtcHeader));
}

void writeMysqlFastDumpSql(const ConnectionProfile& profile,
                           const QString& databaseName,
                           QIODevice& output,
                           const TaskContext& task,
                           const MysqlFastDumpOptions& options) {
    ConnectionProfile workerProfile = profile;
    if (!databaseName.trimmed().isEmpty())
        workerProfile.database = databaseName;
    workerProfile.advanced.initialSql.clear();

    // Open ONE shared SSH tunnel so all parallel worker connections reuse it
    // without spawning redundant SSH handshakes.
    std::unique_ptr<SshTunnel> sharedTunnel;
    if (workerProfile.ssh.enabled) {
        sharedTunnel = openSshTunnel(workerProfile);
        workerProfile.ssh.enabled = false;
        workerProfile.transportHost = QStringLiteral("127.0.0.1");
        workerProfile.transportPort = sharedTunnel->port();
    }

    const bool wantAdaptiveCompress =
        workerProfile.advanced.socketFile.isEmpty() &&
        (!isLoopbackHost(workerProfile.host) || profile.ssh.enabled) &&
        !workerProfile.advanced.compression &&
        (usesStandardMySqlDialect(workerProfile.driver) ||
         workerProfile.driver == DatabaseKind::MariaDB ||
         workerProfile.driver == DatabaseKind::PolarDbMySql ||
         workerProfile.driver == DatabaseKind::GreatSql);

    std::unique_ptr<Database> metadataDb;
    if (wantAdaptiveCompress) {
        workerProfile.advanced.compression = true;
        try {
            metadataDb = connectDatabase(workerProfile);
        } catch (const std::exception&) {
            workerProfile.advanced.compression = false;
            metadataDb = connectDatabase(workerProfile);
        }
    } else {
        metadataDb = connectDatabase(workerProfile);
    }

    MysqlFastDumpOptions effectiveOpts = options;
    if (!effectiveOpts.connectionFactory) {
        effectiveOpts.connectionFactory = [workerProfile]() {
            return connectDatabase(workerProfile);
        };
    }

    writeMysqlFastDumpSql(*metadataDb, workerProfile.database, output, task, effectiveOpts);
}

QString exportMysqlFastDumpSql(const ConnectionProfile& profile,
                               const QString& databaseName,
                               const QString& destination,
                               const TaskContext& task,
                               const MysqlFastDumpOptions& options,
                               bool overwrite) {
    const QFileInfo info(destination);
    if (info.exists() && !overwrite) {
        return quesail::trText(QStringLiteral("目标文件已存在：%1")).arg(info.absoluteFilePath());
    }
    const QDir dir = info.dir();
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
        return quesail::trText(QStringLiteral("无法创建目标目录：%1")).arg(dir.absolutePath());
    }
    QSaveFile file(info.absoluteFilePath());
    if (!file.open(QIODevice::WriteOnly))
        return file.errorString();
    try {
        writeMysqlFastDumpSql(profile, databaseName, file, task, options);
    } catch (const std::exception& ex) {
        file.cancelWriting();
        return QString::fromUtf8(ex.what());
    }
    if (isCancelled(task)) {
        file.cancelWriting();
        return quesail::trText(QStringLiteral("操作已停止"));
    }
    if (!file.commit())
        return file.errorString();
    const QFileInfo check(info.absoluteFilePath());
    if (!check.exists() || !check.isFile() || check.size() == 0)
        return quesail::trText(QStringLiteral("备份文件为空或无法写入"));
    return {};
}

} // namespace quesail
