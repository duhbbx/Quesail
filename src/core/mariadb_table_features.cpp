// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/mariadb_table_features.hpp"

#include "quesail/i18n.hpp"
#include "quesail/mariadb_ops.hpp"

#include <QtGlobal>
#include <stdexcept>

namespace quesail {
namespace {

QString qualifyTbl(const QString &schema, const QString &tableName) {
    const QString t = tableName.trimmed();
    if (t.isEmpty())
        throw std::invalid_argument(quesail::trText(QStringLiteral("请指定 MariaDB 表名")).toStdString());
    const QString s = schema.trimmed();
    return s.isEmpty() ? mariaDbQuoteIdent(t) : (mariaDbQuoteIdent(s) + QLatin1Char('.') + mariaDbQuoteIdent(t));
}

QString normalizeDistance(const QString &metric) {
    const QString m = metric.trimmed().toLower();
    if (m == QLatin1String("euclidean") || m == QLatin1String("l2"))
        return QStringLiteral("euclidean");
    return QStringLiteral("cosine");
}

bool containsUnsafeShellChars(const QString &value) {
    for (int i = 0; i < int(value.size()); ++i) {
        const ushort ch = value.at(i).unicode();
        if (ch == 0 || ch == '\n' || ch == '\r' || ch == ';' || ch == '|' ||
            ch == '&' || ch == '`' || ch == '$')
            return true;
    }
    return false;
}

QString shellQuoteSingle(const QString &arg) {
    if (containsUnsafeShellChars(arg))
        throw std::invalid_argument(quesail::trText(QStringLiteral("参数包含不安全字符，已拒绝生成命令")).toStdString());
    QString escaped = arg;
    escaped.replace(QLatin1Char('\''), QStringLiteral("'\"'\"'"));
    return QLatin1Char('\'') + escaped + QLatin1Char('\'');
}

} // namespace

QString buildMariaDbSystemTimePartitionClause(const QString &mode,
                                              int intervalValue,
                                              const QString &intervalUnit,
                                              int partitionCount) {
    const QString m = mode.trimmed().toUpper();
    if (m == QLatin1String("LIMIT")) {
        const int rows = qMax(1, intervalValue);
        QString out = QStringLiteral("PARTITION BY SYSTEM_TIME LIMIT %1").arg(rows);
        if (partitionCount > 0)
            out += QStringLiteral(" PARTITIONS %1").arg(qMin(partitionCount, 1024));
        return out;
    }
    const QString unit = intervalUnit.trimmed().toUpper();
    const QString safeUnit = (unit == QLatin1String("HOUR") || unit == QLatin1String("DAY") ||
                              unit == QLatin1String("WEEK") || unit == QLatin1String("MONTH") ||
                              unit == QLatin1String("YEAR"))
        ? unit
        : QStringLiteral("MONTH");
    const int val = qMax(1, intervalValue);
    QString out = QStringLiteral("PARTITION BY SYSTEM_TIME INTERVAL %1 %2").arg(val).arg(safeUnit);
    if (partitionCount > 0)
        out += QStringLiteral(" PARTITIONS %1").arg(qMin(partitionCount, 1024));
    return out;
}

QString buildMariaDbSystemVersioningTableDdl(const QString &schema,
                                             const QString &tableName,
                                             const QString &columnsDdl,
                                             const QString &rowStartCol,
                                             const QString &rowEndCol,
                                             const QString &partitionClause) {
    const QString qTable = qualifyTbl(schema, tableName);
    const QString cols = columnsDdl.trimmed();
    const QString rs = rowStartCol.trimmed().isEmpty() ? QStringLiteral("row_start") : rowStartCol.trimmed();
    const QString re = rowEndCol.trimmed().isEmpty() ? QStringLiteral("row_end") : rowEndCol.trimmed();
    QString body = cols;
    if (!body.isEmpty() && !body.endsWith(QLatin1Char(',')))
        body += QStringLiteral(",\n  ");
    body += QStringLiteral("%1 TIMESTAMP(6) GENERATED ALWAYS AS ROW START INVISIBLE,\n  "
                           "%2 TIMESTAMP(6) GENERATED ALWAYS AS ROW END INVISIBLE,\n  "
                           "PERIOD FOR SYSTEM_TIME(%1, %2)")
                .arg(mariaDbQuoteIdent(rs), mariaDbQuoteIdent(re));
    QString ddl = QStringLiteral("CREATE TABLE %1 (\n  %2\n) ENGINE=InnoDB WITH SYSTEM VERSIONING")
                      .arg(qTable, body);
    const QString part = partitionClause.trimmed();
    if (!part.isEmpty())
        ddl += QLatin1Char('\n') + part;
    ddl += QLatin1Char(';');
    return ddl;
}

QString buildMariaDbApplicationPeriodDdl(const QString &schema,
                                         const QString &tableName,
                                         const QString &periodName,
                                         const QString &startCol,
                                         const QString &endCol,
                                         const QStringList &pkCols,
                                         bool withoutOverlaps) {
    const QString qTable = qualifyTbl(schema, tableName);
    const QString pName = periodName.trimmed().isEmpty() ? QStringLiteral("valid_time") : periodName.trimmed();
    const QString sCol = startCol.trimmed().isEmpty() ? QStringLiteral("valid_from") : startCol.trimmed();
    const QString eCol = endCol.trimmed().isEmpty() ? QStringLiteral("valid_to") : endCol.trimmed();
    QStringList pkParts;
    for (const QString &col : pkCols) {
        if (!col.trimmed().isEmpty())
            pkParts << mariaDbQuoteIdent(col);
    }
    if (pkParts.isEmpty())
        pkParts << mariaDbQuoteIdent(QStringLiteral("id"));
    QString pkDef = pkParts.join(QStringLiteral(", "));
    if (withoutOverlaps)
        pkDef += QStringLiteral(", %1 WITHOUT OVERLAPS").arg(mariaDbQuoteIdent(pName));
    return QStringLiteral(
               "ALTER TABLE %1\n"
               "  ADD COLUMN %2 DATE NOT NULL,\n"
               "  ADD COLUMN %3 DATE NOT NULL,\n"
               "  ADD PERIOD FOR %4(%2, %3),\n"
               "  ADD PRIMARY KEY (%5);")
        .arg(qTable, mariaDbQuoteIdent(sCol), mariaDbQuoteIdent(eCol), mariaDbQuoteIdent(pName), pkDef);
}

QString buildMariaDbForPortionOfSql(const QString &schema,
                                    const QString &tableName,
                                    const QString &periodName,
                                    const QString &fromVal,
                                    const QString &toVal,
                                    bool isDelete,
                                    const QString &setClause,
                                    const QString &whereClause) {
    const QString qTable = qualifyTbl(schema, tableName);
    const QString pName = mariaDbQuoteIdent(periodName.trimmed().isEmpty() ? QStringLiteral("valid_time") : periodName.trimmed());
    const QString f = mariaDbEscapeStringLiteral(fromVal.trimmed());
    const QString t = mariaDbEscapeStringLiteral(toVal.trimmed());
    if (f.isEmpty() || t.isEmpty())
        throw std::invalid_argument(quesail::trText(QStringLiteral("FOR PORTION OF 需要填写起止值")).toStdString());
    const QString w = whereClause.trimmed().isEmpty() ? QString() : (QStringLiteral(" WHERE ") + whereClause.trimmed());
    if (isDelete) {
        return QStringLiteral("DELETE FROM %1 FOR PORTION OF %2 FROM '%3' TO '%4'%5;")
            .arg(qTable, pName, f, t, w);
    }
    const QString s = setClause.trimmed().isEmpty() ? QStringLiteral("col = 'value'") : setClause.trimmed();
    return QStringLiteral("UPDATE %1 FOR PORTION OF %2 FROM '%3' TO '%4' SET %5%6;")
        .arg(qTable, pName, f, t, s, w);
}

QString buildMariaDbVectorColumnAndIndexSql(const QString &schema,
                                            const QString &tableName,
                                            const QString &colName,
                                            int dimensions,
                                            const QString &indexName,
                                            const QString &distanceMetric,
                                            int mParam) {
    const QString qTable = qualifyTbl(schema, tableName);
    const QString col = colName.trimmed().isEmpty() ? QStringLiteral("embedding") : colName.trimmed();
    const int dim = qBound(1, dimensions, 65535);
    const int m = qBound(3, mParam, 200);
    const QString dist = normalizeDistance(distanceMetric);
    const QString idx = indexName.trimmed().isEmpty() ? (QStringLiteral("idx_") + col + QStringLiteral("_vec")) : indexName.trimmed();
    return QStringLiteral(
               "ALTER TABLE %1\n"
               "  ADD COLUMN %2 VECTOR(%3) NOT NULL,\n"
               "  ADD VECTOR INDEX %4(%2) M=%5 DISTANCE=%6;")
        .arg(qTable, mariaDbQuoteIdent(col))
        .arg(dim)
        .arg(mariaDbQuoteIdent(idx))
        .arg(m)
        .arg(dist);
}

QString buildMariaDbVectorSearchSql(const QString &schema,
                                    const QString &tableName,
                                    const QString &colName,
                                    const QString &queryVectorText,
                                    const QString &distanceMetric,
                                    int limit) {
    const QString qTable = qualifyTbl(schema, tableName);
    const QString col = mariaDbQuoteIdent(colName.trimmed().isEmpty() ? QStringLiteral("embedding") : colName.trimmed());
    const QString vec = mariaDbEscapeStringLiteral(queryVectorText.trimmed().isEmpty() ? QStringLiteral("[0.1, 0.2, 0.3]") : queryVectorText.trimmed());
    const QString dist = normalizeDistance(distanceMetric);
    const QString fn = (dist == QLatin1String("euclidean"))
        ? QStringLiteral("VEC_DISTANCE_EUCLIDEAN")
        : QStringLiteral("VEC_DISTANCE_COSINE");
    const int topN = qBound(1, limit, 10000);
    return QStringLiteral(
               "SELECT *, %1(%2, VEC_FromText('%3')) AS distance\n"
               "FROM %4\n"
               "ORDER BY distance ASC\n"
               "LIMIT %5;")
        .arg(fn, col, vec, qTable)
        .arg(topN);
}

QString buildMariaDbTableStorageOptionsSql(const QString &schema,
                                           const QString &tableName,
                                           bool encrypted,
                                           int encryptionKeyId,
                                           bool pageCompressed,
                                           int compressionLevel) {
    const QString qTable = qualifyTbl(schema, tableName);
    QStringList opts;
    opts << (encrypted ? QStringLiteral("ENCRYPTED=YES") : QStringLiteral("ENCRYPTED=NO"));
    if (encrypted && encryptionKeyId > 0)
        opts << QStringLiteral("ENCRYPTION_KEY_ID=%1").arg(encryptionKeyId);
    opts << (pageCompressed ? QStringLiteral("PAGE_COMPRESSED=1") : QStringLiteral("PAGE_COMPRESSED=0"));
    if (pageCompressed)
        opts << QStringLiteral("PAGE_COMPRESSION_LEVEL=%1").arg(qBound(1, compressionLevel, 9));
    return QStringLiteral("ALTER TABLE %1 %2;").arg(qTable, opts.join(QLatin1Char(' ')));
}

QString buildMariaDbColumnAttributesDdl(const QString &colName,
                                        const QString &colType,
                                        bool invisible,
                                        bool compressed,
                                        const QString &sequenceDefaultName) {
    const QString name = colName.trimmed();
    if (name.isEmpty())
        throw std::invalid_argument(quesail::trText(QStringLiteral("字段名不能为空")).toStdString());
    const QString type = colType.trimmed().isEmpty() ? QStringLiteral("VARCHAR(255)") : colType.trimmed();
    QString out = QStringLiteral("%1 %2").arg(mariaDbQuoteIdent(name), type);
    const QString seq = sequenceDefaultName.trimmed();
    if (!seq.isEmpty())
        out += QStringLiteral(" DEFAULT (NEXT VALUE FOR %1)").arg(mariaDbQuoteIdent(seq));
    if (compressed)
        out += QStringLiteral(" /*!100301 COMPRESSED*/");
    if (invisible)
        out += QStringLiteral(" INVISIBLE");
    return out;
}

QString buildMariaDbSpecialEngineTableSql(MariaDbSpecialEngine kind,
                                          const QString &schema,
                                          const QString &tableName,
                                          const QString &param1,
                                          const QString &param2) {
    const QString qTable = qualifyTbl(schema, tableName);
    const QString p1 = mariaDbEscapeStringLiteral(param1.trimmed());
    const QString p2 = mariaDbEscapeStringLiteral(param2.trimmed());
    switch (kind) {
    case MariaDbSpecialEngine::S3:
        return QStringLiteral(
                   "CREATE TABLE %1 (\n"
                   "  `id` BIGINT NOT NULL,\n"
                   "  `payload` JSON,\n"
                   "  `created_at` DATETIME\n"
                   ") ENGINE=S3 PAGE_CHECKSUM=1 COMPRESSION_ALGORITHM=ZLIB%2;")
            .arg(qTable, p1.isEmpty() ? QString() : QStringLiteral(" COMMENT='%1'").arg(p1));
    case MariaDbSpecialEngine::ConnectCsv:
        return QStringLiteral(
                   "CREATE TABLE %1 (\n"
                   "  `id` INT NOT NULL,\n"
                   "  `name` VARCHAR(128) NOT NULL\n"
                   ") ENGINE=CONNECT TABLE_TYPE=CSV FILE_NAME='%2' HEADER=1;")
            .arg(qTable, p1.isEmpty() ? QStringLiteral("/var/lib/mysql/data.csv") : p1);
    case MariaDbSpecialEngine::ConnectJson:
        return QStringLiteral(
                   "CREATE TABLE %1 (\n"
                   "  `id` INT NOT NULL,\n"
                   "  `doc` VARCHAR(1024)\n"
                   ") ENGINE=CONNECT TABLE_TYPE=JSON FILE_NAME='%2';")
            .arg(qTable, p1.isEmpty() ? QStringLiteral("/var/lib/mysql/data.json") : p1);
    case MariaDbSpecialEngine::Spider:
        return QStringLiteral(
                   "CREATE TABLE %1 (\n"
                   "  `id` BIGINT NOT NULL PRIMARY KEY,\n"
                   "  `tenant_id` INT NOT NULL,\n"
                   "  `payload` TEXT\n"
                   ") ENGINE=SPIDER COMMENT='wrapper \"mysql\", table \"%2\"'\n"
                   "PARTITION BY HASH (`tenant_id`) (\n"
                   "  PARTITION pt1 COMMENT='srv \"%3\"'\n"
                   ");")
            .arg(qTable,
                 p2.isEmpty() ? tableName.trimmed() : p2,
                 p1.isEmpty() ? QStringLiteral("backend_1") : p1);
    }
    return {};
}

QString buildMariaDbFlashbackCommand(const QStringList &binlogPaths,
                                     const QString &database,
                                     const QString &tableName,
                                     const QString &startDatetime,
                                     const QString &stopDatetime,
                                     const QString &outputPath) {
    QStringList args;
    args << QStringLiteral("mariadb-binlog") << QStringLiteral("--flashback");
    const QString db = database.trimmed();
    if (!db.isEmpty())
        args << QStringLiteral("--database=%1").arg(shellQuoteSingle(db));
    const QString tbl = tableName.trimmed();
    if (!tbl.isEmpty())
        args << QStringLiteral("--table=%1").arg(shellQuoteSingle(tbl));
    if (!startDatetime.trimmed().isEmpty())
        args << QStringLiteral("--start-datetime=%1").arg(shellQuoteSingle(startDatetime.trimmed()));
    if (!stopDatetime.trimmed().isEmpty())
        args << QStringLiteral("--stop-datetime=%1").arg(shellQuoteSingle(stopDatetime.trimmed()));
    int fileCount = 0;
    for (const QString &raw : binlogPaths) {
        const QString p = raw.trimmed();
        if (!p.isEmpty()) {
            args << shellQuoteSingle(p);
            ++fileCount;
        }
    }
    if (fileCount == 0)
        throw std::invalid_argument(quesail::trText(QStringLiteral("请至少指定一个 binlog 文件路径")).toStdString());
    if (!outputPath.trimmed().isEmpty())
        args << QStringLiteral(">") << shellQuoteSingle(outputPath.trimmed());
    return args.join(QLatin1Char(' '));
}

QString buildMariaDbMdlLocksQuerySql() {
    return QStringLiteral(
        "SELECT CAST(m.THREAD_ID AS CHAR) AS blocked_session_id, "
        "CAST(COALESCE(h.THREAD_ID, 0) AS CHAR) AS blocking_session_id, "
        "CONCAT(COALESCE(m.TABLE_SCHEMA, ''), '.', COALESCE(m.TABLE_NAME, ''), ' [', COALESCE(m.LOCK_MODE, ''), ']') AS wait_resource, "
        "COALESCE(m.LOCK_TYPE, 'MDL') AS wait_type, "
        "0 AS wait_ms, "
        "COALESCE(p.INFO, '') AS blocked_sql, "
        "COALESCE(hp.INFO, '') AS blocking_sql "
        "FROM information_schema.METADATA_LOCK_INFO m "
        "LEFT JOIN information_schema.METADATA_LOCK_INFO h "
        "  ON h.TABLE_SCHEMA = m.TABLE_SCHEMA AND h.TABLE_NAME = m.TABLE_NAME "
        " AND h.THREAD_ID <> m.THREAD_ID AND h.LOCK_STATUS = 'GRANTED' "
        "LEFT JOIN information_schema.PROCESSLIST p ON p.ID = m.THREAD_ID "
        "LEFT JOIN information_schema.PROCESSLIST hp ON hp.ID = h.THREAD_ID "
        "WHERE m.LOCK_STATUS = 'PENDING' "
        "LIMIT 500");
}

} // namespace quesail
