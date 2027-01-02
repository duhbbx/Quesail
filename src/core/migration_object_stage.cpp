// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/migration_object_stage.hpp"

#include "migration_engine_internal.hpp"
#include "quesail/driver_traits.hpp"
#include "quesail/i18n.hpp"

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>

namespace quesail {
namespace {

QByteArray escapeCsvCell(const QVariant &v) {
    if (!v.isValid() || v.isNull())
        return QByteArrayLiteral("\\N");
    const QByteArray raw = (v.userType() == QMetaType::QByteArray)
                               ? v.toByteArray().toHex()
                               : v.toString().toUtf8();
    bool quote = false;
    for (int i = 0; i < int(raw.size()); ++i) {
        const char ch = raw.at(i);
        if (ch == ',' || ch == '"' || ch == '\n' || ch == '\r') {
            quote = true;
            break;
        }
    }
    if (!quote)
        return raw;
    QByteArray out;
    out.reserve(int(raw.size()) + 4);
    out.append('"');
    for (int i = 0; i < int(raw.size()); ++i) {
        if (raw.at(i) == '"') out.append("\"\"", 2);
        else out.append(raw.at(i));
    }
    out.append('"');
    return out;
}

} // namespace

QString buildObjectStageUri(const ObjectStorageStageOptions &opts,
                            const QString &taskId,
                            const QString &tableName,
                            const QString &chunkId) {
    const QString fmt = opts.format.trimmed().isEmpty() ? QStringLiteral("csv") : opts.format.trimmed().toLower();
    const QString ext = (fmt == QLatin1String("jsonl")) ? QStringLiteral(".jsonl")
                                                        : (fmt == QLatin1String("parquet") ? QStringLiteral(".parquet")
                                                                                           : QStringLiteral(".csv"));
    QString cleanChunk = chunkId;
    for (int i = 0; i < int(cleanChunk.size()); ++i) {
        const QChar c = cleanChunk.at(i);
        if (!c.isLetterOrNumber() && c != QLatin1Char('_') && c != QLatin1Char('-'))
            cleanChunk[i] = QLatin1Char('_');
    }
    const QString rel = QStringLiteral("%1/%2/%3/%4%5")
                            .arg(opts.prefix.trimmed().isEmpty() ? QStringLiteral("quesail-migration") : opts.prefix.trimmed(),
                                 taskId, tableName, cleanChunk, ext);
    if (!opts.bucket.trimmed().isEmpty()) {
        const QString scheme = opts.endpoint.contains(QLatin1String("aliyuncs.com"), Qt::CaseInsensitive)
                                   ? QStringLiteral("oss://")
                                   : QStringLiteral("s3://");
        return scheme + opts.bucket.trimmed() + QLatin1Char('/') + rel;
    }
    const QString baseDir = opts.localStagingDir.trimmed().isEmpty() ? QDir::tempPath() : opts.localStagingDir.trimmed();
    return QStringLiteral("file://") + QDir(baseDir).filePath(rel);
}

StagedObjectFile writeShardStagingFile(Database &srcDb,
                                       const ConnectionProfile &source,
                                       const CatalogNode &srcTableNode,
                                       const MigrationShard &shard,
                                       const QStringList &srcQuotedCols,
                                       const QString &outputDir,
                                       const QString &format,
                                       const Cancellation &cancel) {
    StagedObjectFile out;
    out.chunkId = shard.chunkId;
    out.format = format.trimmed().isEmpty() ? QStringLiteral("csv") : format.trimmed().toLower();
    QDir().mkpath(outputDir);
    const QString ext = (out.format == QLatin1String("jsonl")) ? QStringLiteral(".jsonl") : QStringLiteral(".csv");
    QString safeId = shard.chunkId;
    for (int i = 0; i < int(safeId.size()); ++i) {
        const QChar c = safeId.at(i);
        if (!c.isLetterOrNumber() && c != QLatin1Char('_') && c != QLatin1Char('-'))
            safeId[i] = QLatin1Char('_');
    }
    out.localPath = QDir(outputDir).filePath(safeId + ext);
    out.remoteUri = QStringLiteral("file://") + out.localPath;

    QFile file(out.localPath);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return out;

    const QString qualified = tableQualifiedName(source, srcTableNode);
    QString sql = QStringLiteral("SELECT %1 FROM %2").arg(srcQuotedCols.join(QStringLiteral(", ")), qualified);
    if (!shard.predicateSql.trimmed().isEmpty())
        sql += QStringLiteral(" WHERE ") + shard.predicateSql;

    auto writeRows = [&](const QVector<QVector<QVariant>> &rows) -> bool {
        if (cancel && cancel->load())
            return false;
        QByteArray buf;
        for (int r = 0; r < int(rows.size()); ++r) {
            const auto &row = rows.at(r);
            if (out.format == QLatin1String("jsonl")) {
                QJsonObject o;
                for (int c = 0; c < int(row.size()) && c < int(srcQuotedCols.size()); ++c)
                    o.insert(srcQuotedCols.at(c), QJsonValue::fromVariant(row.at(c)));
                buf.append(QJsonDocument(o).toJson(QJsonDocument::Compact));
                buf.append('\n');
            } else {
                for (int c = 0; c < int(row.size()); ++c) {
                    if (c > 0) buf.append(',');
                    buf.append(escapeCsvCell(row.at(c)));
                }
                buf.append('\n');
            }
            ++out.rowCount;
        }
        const qint64 w = file.write(buf);
        out.byteSize += qMax<qint64>(0, w);
        return true;
    };

    if (srcDb.hasTrait(DriverTraitId::StreamReader)) {
        const StreamReadResult sr = srcDb.asTrait<IStreamReader>()->streamQuery(sql, 4096, writeRows, cancel);
        if (sr.supported) {
            file.flush();
            return out;
        }
    }
    qint64 offset = 0;
    constexpr int kPage = 2000;
    while (!(cancel && cancel->load())) {
        QStringList preds;
        if (!shard.predicateSql.trimmed().isEmpty())
            preds.append(shard.predicateSql);
        const QString pSql = migration_detail::buildFilteredPagedSelectSql(
            source, srcTableNode, srcQuotedCols, {}, preds, offset, kPage);
        const QueryResult qr = srcDb.execute(pSql, {kPage + 1, 32 * 1024 * 1024, 1048576}, cancel);
        if (!qr.error.isEmpty() || qr.rows.isEmpty())
            break;
        writeRows(qr.rows);
        offset += int(qr.rows.size());
        if (int(qr.rows.size()) < kPage)
            break;
    }
    file.flush();
    return out;
}

ObjectStageLoadPlan buildObjectStageLoadSql(DatabaseKind targetKind,
                                            const QString &qualifiedTargetTable,
                                            const QStringList &quotedColumns,
                                            const QString &stageUri,
                                            const ObjectStorageStageOptions &opts) {
    ObjectStageLoadPlan plan;
    const QString cols = quotedColumns.join(QStringLiteral(", "));
    const QString fmt = opts.format.trimmed().toLower() == QLatin1String("parquet")
                            ? QStringLiteral("PARQUET")
                            : (opts.format.trimmed().toLower() == QLatin1String("jsonl")
                                   ? QStringLiteral("JSON")
                                   : QStringLiteral("CSV"));
    const QString escapedUri = QString(stageUri).replace(QLatin1Char('\''), QStringLiteral("''"));

    if (targetKind == DatabaseKind::DuckDb) {
        plan.nativeSupported = true;
        plan.engineLabel = QStringLiteral("DuckDB COPY FROM");
        plan.loadSql = QStringLiteral("COPY %1 (%2) FROM '%3' (FORMAT %4);")
                           .arg(qualifiedTargetTable, cols, escapedUri, fmt);
        return plan;
    }
    if (migration_detail::isPostgresFamily(targetKind)) {
        plan.nativeSupported = true;
        plan.engineLabel = QStringLiteral("PostgreSQL COPY FROM");
        plan.loadSql = QStringLiteral("COPY %1 (%2) FROM '%3' WITH (FORMAT csv, NULL '\\N');")
                           .arg(qualifiedTargetTable, cols, escapedUri);
        plan.notes = QStringLiteral("远端 S3/OSS 对象可通过 aws_s3 / pg_read_file 扩展直接拉取。");
        return plan;
    }
    if (targetKind == DatabaseKind::ClickHouse) {
        plan.nativeSupported = true;
        plan.engineLabel = QStringLiteral("ClickHouse S3/File Table Function");
        const QString chFmt = (fmt == QLatin1String("PARQUET")) ? QStringLiteral("Parquet") : QStringLiteral("CSV");
        plan.loadSql = stageUri.startsWith(QLatin1String("s3://"), Qt::CaseInsensitive)
                           ? QStringLiteral("INSERT INTO %1 (%2) SELECT * FROM s3('%3', '%4');")
                                 .arg(qualifiedTargetTable, cols, escapedUri, chFmt)
                           : QStringLiteral("INSERT INTO %1 (%2) SELECT * FROM file('%3', '%4');")
                                 .arg(qualifiedTargetTable, cols, escapedUri, chFmt);
        return plan;
    }
    if (targetKind == DatabaseKind::Doris || targetKind == DatabaseKind::StarRocks) {
        plan.nativeSupported = true;
        plan.engineLabel = QStringLiteral("Doris/StarRocks Broker S3 Load");
        plan.loadSql = QStringLiteral(
            "LOAD LABEL mig_stage (%1) DATA INFILE(\"%2\") INTO TABLE %3 "
            "FORMAT AS \"%4\" (\"column_separator\"=\",\");")
                           .arg(cols, escapedUri, qualifiedTargetTable, fmt.toLower());
        return plan;
    }
    if (targetKind == DatabaseKind::Snowflake) {
        plan.nativeSupported = true;
        plan.engineLabel = QStringLiteral("Snowflake COPY INTO");
        plan.loadSql = QStringLiteral("COPY INTO %1 (%2) FROM '%3' FILE_FORMAT = (TYPE = %4);")
                           .arg(qualifiedTargetTable, cols, escapedUri, fmt);
        return plan;
    }
    if (isMySqlFamily(targetKind)) {
        plan.nativeSupported = true;
        plan.engineLabel = QStringLiteral("MySQL LOAD DATA LOCAL INFILE");
        plan.loadSql = QStringLiteral(
            "LOAD DATA LOCAL INFILE '%1' INTO TABLE %2 FIELDS TERMINATED BY ',' "
            "OPTIONALLY ENCLOSED BY '\"' LINES TERMINATED BY '\\n' (%3);")
                           .arg(escapedUri, qualifiedTargetTable, cols);
        return plan;
    }
    plan.nativeSupported = false;
    plan.engineLabel = QStringLiteral("Universal Staged Fallback");
    plan.notes = QStringLiteral("目标库不支持原生对象存储直拉，将由 Worker 流式读取中转文件并经四级写阶梯导入。");
    return plan;
}

} // namespace quesail
