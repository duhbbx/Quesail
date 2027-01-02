// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/tabular_import.hpp"

#include "quesail/data_edit.hpp"
#include "quesail/database.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/driver_traits.hpp"
#include "quesail/i18n.hpp"
#include "quesail/olap_external_catalog.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/table_design.hpp"

#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QTextStream>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <stdexcept>

namespace quesail {
namespace {

constexpr int kMaxSampleErrors = 100;

int maxBindParamsForDialect(DatabaseKind kind) {
    if (kind == DatabaseKind::SQLite || usesRemoteSqliteDialect(kind)) return 900;
    if (kind == DatabaseKind::SQLServer) return 2000;
    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng) return 1000;
    return 16000;
}

QString quotedFallbackLiteral(const QVariant &value, DatabaseKind kind) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");
    const int type = value.userType();
    if (type == QMetaType::Bool) {
        return usesPostgresResultValues(kind)
                   ? (value.toBool() ? QStringLiteral("TRUE") : QStringLiteral("FALSE"))
                   : (value.toBool() ? QStringLiteral("1") : QStringLiteral("0"));
    }
    if (type == QMetaType::Int || type == QMetaType::LongLong ||
        type == QMetaType::UInt || type == QMetaType::ULongLong ||
        type == QMetaType::Double) {
        return value.toString();
    }
    QString text = value.toString();
    const bool pgEscape = usesPostgresResultValues(kind) && text.contains(QLatin1Char('\\'));
    if (pgEscape)
        text.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    text.replace(QLatin1Char('\''), QStringLiteral("''"));
    return (pgEscape ? QStringLiteral("E'") : QStringLiteral("'")) + text + QLatin1Char('\'');
}

QString escapeCsvCell(const QString &value) {
    bool needsQuote = false;
    for (int i = 0; i < int(value.size()); ++i) {
        const QChar ch = value.at(i);
        if (ch == QLatin1Char(',') || ch == QLatin1Char('"') ||
            ch == QLatin1Char('\n') || ch == QLatin1Char('\r')) {
            needsQuote = true;
            break;
        }
    }
    if (!needsQuote)
        return value;
    QString escaped = value;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QString escapeBulkCsvField(const QVariant &value, const QString &nullMarker) {
    if (!value.isValid() || value.isNull())
        return nullMarker;
    QString text = value.toString();
    bool needsQuote = (text == nullMarker);
    for (int i = 0; i < int(text.size()); ++i) {
        const QChar ch = text.at(i);
        if (ch == QLatin1Char(',') || ch == QLatin1Char('"') ||
            ch == QLatin1Char('\n') || ch == QLatin1Char('\r') || ch == QLatin1Char('\\')) {
            needsQuote = true;
            break;
        }
    }
    if (!needsQuote)
        return text;
    text.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + text + QLatin1Char('"');
}

class RejectedRowsWriter final {
public:
    RejectedRowsWriter(const QString &path, const QStringList &headers)
        : path_(path.trimmed()), headers_(headers) {}

    void writeRow(qint64 rowNumber, const QVector<QVariant> &rawRow, const QString &error) {
        if (path_.isEmpty())
            return;
        if (!open_) {
            file_.setFileName(path_);
            if (!file_.open(QIODevice::WriteOnly | QIODevice::Truncate))
                return;
            file_.write("\xEF\xBB\xBF");
            QStringList headerCells;
            headerCells.append(QStringLiteral("__row_number__"));
            for (int i = 0; i < int(headers_.size()); ++i)
                headerCells.append(escapeCsvCell(headers_.at(i)));
            headerCells.append(QStringLiteral("__import_error__"));
            file_.write((headerCells.join(QLatin1Char(',')) + QLatin1Char('\n')).toUtf8());
            open_ = true;
        }
        QStringList cells;
        cells.append(QString::number(rowNumber));
        const int width = qMax(int(headers_.size()), int(rawRow.size()));
        for (int i = 0; i < width; ++i)
            cells.append(escapeCsvCell(i < int(rawRow.size()) ? rawRow.at(i).toString() : QString{}));
        cells.append(escapeCsvCell(error));
        file_.write((cells.join(QLatin1Char(',')) + QLatin1Char('\n')).toUtf8());
        wroteAny_ = true;
    }

    QString writtenPath() const { return wroteAny_ ? path_ : QString{}; }

private:
    QString path_;
    QStringList headers_;
    QFile file_;
    bool open_ = false;
    bool wroteAny_ = false;
};

QString truncateSqlForDialect(DatabaseKind kind, const QString &qualifiedTable) {
    if (kind == DatabaseKind::SQLite || usesRemoteSqliteDialect(kind))
        return QStringLiteral("DELETE FROM ") + qualifiedTable;
    return QStringLiteral("TRUNCATE TABLE ") + qualifiedTable;
}

bool isMysqlLoadDataDisabledError(const QString &err) {
    const QString lower = err.toLower();
    return lower.contains(QLatin1String("load data local")) ||
           lower.contains(QLatin1String("local_infile")) ||
           lower.contains(QLatin1String("command is not allowed"));
}

void execChecked(Database &db, const QString &sql, const Cancellation &cancel) {
    const auto res = db.execute(sql, {1, 1024 * 1024, 65536}, cancel);
    if (res.cancelled)
        throw std::runtime_error(quesail::trText(QStringLiteral("导入已停止")).toStdString());
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
}

void runTx(Database &db, TransactionAction action, const Cancellation &cancel) {
    const auto res = db.transaction(action, action == TransactionAction::Rollback ? cancellation() : cancel);
    if (res.cancelled && action != TransactionAction::Rollback)
        throw std::runtime_error(quesail::trText(QStringLiteral("导入已停止")).toStdString());
    if (!res.error.isEmpty())
        throw std::runtime_error(res.error.toStdString());
}

} // namespace

TabularInsertPlan buildTabularInsertPlan(DatabaseKind kind,
                                         const QString &qualifiedTable,
                                         const QStringList &targetColumns,
                                         TabularConflictMode conflictMode,
                                         const QStringList &conflictKeyColumns) {
    TabularInsertPlan plan;
    QStringList quotedCols;
    quotedCols.reserve(targetColumns.size());
    for (int i = 0; i < int(targetColumns.size()); ++i)
        quotedCols.append(quoteIdentifier(targetColumns.at(i), kind));
    const QString colList = quotedCols.join(QStringLiteral(", "));
    const QString standardPrefix = QStringLiteral("INSERT INTO ") + qualifiedTable +
                                   QStringLiteral(" (") + colList + QStringLiteral(") VALUES ");

    if (conflictMode == TabularConflictMode::FailOnConflict) {
        plan.prefix = standardPrefix;
        plan.suffix = QString{};
        plan.nativeConflictSupported = true;
        plan.supportsMultiRow = !(usesOracleSql(kind) || kind == DatabaseKind::Dameng);
        return plan;
    }

    const bool mysqlFamily = isMySqlFamily(kind) || isAnalyticalMySql(kind) ||
                             kind == DatabaseKind::TiDB || kind == DatabaseKind::OceanBase;
    const bool sqliteFamily = (kind == DatabaseKind::SQLite || usesRemoteSqliteDialect(kind));
    const bool pgFamily = sqliteFamily || usesPostgresResultValues(kind) ||
                          usesPostgresCompatibleSql(kind) || isDistributedPostgres(kind) ||
                          kind == DatabaseKind::DuckDb || kind == DatabaseKind::Hologres;
    const bool mssql = (kind == DatabaseKind::SQLServer);
    const bool oracleMerge = usesOracleSql(kind) || kind == DatabaseKind::Dameng;

    if (conflictMode == TabularConflictMode::IgnoreDuplicates) {
        if (mysqlFamily) {
            plan.prefix = QStringLiteral("INSERT IGNORE INTO ") + qualifiedTable +
                          QStringLiteral(" (") + colList + QStringLiteral(") VALUES ");
            plan.supportsMultiRow = true;
            return plan;
        }
        if (sqliteFamily) {
            plan.prefix = QStringLiteral("INSERT OR IGNORE INTO ") + qualifiedTable +
                          QStringLiteral(" (") + colList + QStringLiteral(") VALUES ");
            plan.supportsMultiRow = true;
            return plan;
        }
        if (pgFamily) {
            plan.prefix = standardPrefix;
            plan.suffix = QStringLiteral(" ON CONFLICT DO NOTHING");
            plan.supportsMultiRow = true;
            return plan;
        }
        if ((mssql || oracleMerge) && !conflictKeyColumns.isEmpty()) {
            QStringList onClauses;
            QStringList srcExprs;
            for (int i = 0; i < int(conflictKeyColumns.size()); ++i) {
                const QString qk = quoteIdentifier(conflictKeyColumns.at(i), kind);
                onClauses.append(QStringLiteral("tgt.%1 = src.%1").arg(qk));
            }
            for (int i = 0; i < int(quotedCols.size()); ++i)
                srcExprs.append(QStringLiteral("src.%1").arg(quotedCols.at(i)));
            plan.usesMerge = true;
            if (mssql) {
                plan.prefix = QStringLiteral("MERGE INTO %1 AS tgt USING (VALUES ").arg(qualifiedTable);
                plan.suffix = QStringLiteral(") AS src (%1) ON %2 WHEN NOT MATCHED THEN INSERT (%1) VALUES (%3);")
                                  .arg(colList, onClauses.join(QStringLiteral(" AND ")),
                                       srcExprs.join(QStringLiteral(", ")));
            } else {
                plan.prefix = QStringLiteral("MERGE INTO %1 tgt USING (SELECT ").arg(qualifiedTable);
                plan.suffix = QStringLiteral(" FROM DUAL) src ON (%1) WHEN NOT MATCHED THEN INSERT (%2) VALUES (%3)")
                                  .arg(onClauses.join(QStringLiteral(" AND ")), colList,
                                       srcExprs.join(QStringLiteral(", ")));
            }
            return plan;
        }
        plan.prefix = standardPrefix;
        plan.nativeConflictSupported = false;
        plan.supportsMultiRow = !(usesOracleSql(kind) || kind == DatabaseKind::Dameng);
        plan.notice = QStringLiteral("-- 当前数据库方言暂不支持原生冲突忽略 INSERT，已回退为标准 INSERT INTO");
        return plan;
    }

    // UpsertByPrimaryKey
    if (conflictKeyColumns.isEmpty()) {
        plan.prefix = standardPrefix;
        plan.nativeConflictSupported = false;
        plan.notice = QStringLiteral("-- 未检测到已映射的主键列，无法生成按主键更新 (Upsert) 语句");
        return plan;
    }

    QSet<QString> pkLower;
    QStringList quotedPks;
    for (int i = 0; i < int(conflictKeyColumns.size()); ++i) {
        pkLower.insert(conflictKeyColumns.at(i).toLower());
        quotedPks.append(quoteIdentifier(conflictKeyColumns.at(i), kind));
    }
    QStringList updateCols;
    for (int i = 0; i < int(targetColumns.size()); ++i) {
        if (!pkLower.contains(targetColumns.at(i).toLower()))
            updateCols.append(quoteIdentifier(targetColumns.at(i), kind));
    }

    if (mysqlFamily) {
        const QStringList assignCols = updateCols.isEmpty() ? QStringList{quotedPks.front()} : updateCols;
        QStringList assigns;
        for (int i = 0; i < int(assignCols.size()); ++i)
            assigns.append(QStringLiteral("%1 = VALUES(%1)").arg(assignCols.at(i)));
        plan.prefix = standardPrefix;
        plan.suffix = QStringLiteral(" ON DUPLICATE KEY UPDATE ") + assigns.join(QStringLiteral(", "));
        plan.supportsMultiRow = true;
        return plan;
    }
    if (pgFamily) {
        plan.prefix = standardPrefix;
        if (updateCols.isEmpty()) {
            plan.suffix = QStringLiteral(" ON CONFLICT (%1) DO NOTHING").arg(quotedPks.join(QStringLiteral(", ")));
        } else {
            QStringList assigns;
            for (int i = 0; i < int(updateCols.size()); ++i)
                assigns.append(QStringLiteral("%1 = EXCLUDED.%1").arg(updateCols.at(i)));
            plan.suffix = QStringLiteral(" ON CONFLICT (%1) DO UPDATE SET %2")
                              .arg(quotedPks.join(QStringLiteral(", ")), assigns.join(QStringLiteral(", ")));
        }
        plan.supportsMultiRow = true;
        return plan;
    }
    if (mssql || oracleMerge) {
        QStringList onClauses;
        for (int i = 0; i < int(quotedPks.size()); ++i)
            onClauses.append(QStringLiteral("tgt.%1 = src.%1").arg(quotedPks.at(i)));
        QStringList srcExprs;
        for (int i = 0; i < int(quotedCols.size()); ++i)
            srcExprs.append(QStringLiteral("src.%1").arg(quotedCols.at(i)));
        QString matchedClause;
        if (!updateCols.isEmpty()) {
            QStringList sets;
            for (int i = 0; i < int(updateCols.size()); ++i)
                sets.append(QStringLiteral("tgt.%1 = src.%1").arg(updateCols.at(i)));
            matchedClause = QStringLiteral(" WHEN MATCHED THEN UPDATE SET ") + sets.join(QStringLiteral(", "));
        }
        plan.usesMerge = true;
        if (mssql) {
            plan.prefix = QStringLiteral("MERGE INTO %1 AS tgt USING (VALUES ").arg(qualifiedTable);
            plan.suffix = QStringLiteral(") AS src (%1) ON %2%3 WHEN NOT MATCHED THEN INSERT (%1) VALUES (%4);")
                              .arg(colList, onClauses.join(QStringLiteral(" AND ")),
                                   matchedClause, srcExprs.join(QStringLiteral(", ")));
        } else {
            plan.prefix = QStringLiteral("MERGE INTO %1 tgt USING (SELECT ").arg(qualifiedTable);
            plan.suffix = QStringLiteral(" FROM DUAL) src ON (%1)%2 WHEN NOT MATCHED THEN INSERT (%3) VALUES (%4)")
                              .arg(onClauses.join(QStringLiteral(" AND ")), matchedClause,
                                   colList, srcExprs.join(QStringLiteral(", ")));
        }
        return plan;
    }

    plan.prefix = standardPrefix;
    plan.nativeConflictSupported = false;
    plan.notice = QStringLiteral("-- 当前数据库方言暂不支持按主键更新 (Upsert) INSERT，已回退为标准 INSERT INTO");
    return plan;
}

TabularImportResult executeTabularImport(const TabularImportJob &job,
                                         const Cancellation &cancel,
                                         const TabularProgressCallback &onProgress,
                                         const TabularErrorCallback &onError) {
    TabularImportResult result;
    if (job.sourceFiles.isEmpty()) {
        result.fatalError = quesail::trText(QStringLiteral("未指定源数据文件。"));
        return result;
    }
    if (job.mappings.isEmpty()) {
        result.fatalError = quesail::trText(QStringLiteral("请至少映射一个目标字段。"));
        return result;
    }

    QStringList targetCols;
    QStringList quotedCols;
    targetCols.reserve(job.mappings.size());
    quotedCols.reserve(job.mappings.size());
    for (int i = 0; i < int(job.mappings.size()); ++i) {
        targetCols.append(job.mappings.at(i).targetColumn.name);
        quotedCols.append(quoteIdentifier(job.mappings.at(i).targetColumn.name, job.profile.driver));
    }

    CatalogNode effectiveNode = job.targetNode;
    if (job.writeMode == TabularWriteMode::CreateNewTable && job.newTablePlan.valid) {
        effectiveNode.object = job.newTablePlan.tableName;
        if (effectiveNode.kind.isEmpty() || effectiveNode.kind == QLatin1String("database") ||
            effectiveNode.kind == QLatin1String("schema") || effectiveNode.kind == QLatin1String("tables")) {
            effectiveNode.kind = hasOlapWorkbench(job.profile.driver) && !olapCatalogName(effectiveNode, job.profile).isEmpty()
                                     ? QStringLiteral("externalCatalogTable")
                                     : QStringLiteral("table");
        }
    }

    const QString qualifiedTable = tableQualifiedName(job.profile, effectiveNode);
    const TabularInsertPlan insertPlan = buildTabularInsertPlan(
        job.profile.driver, qualifiedTable, targetCols, job.conflictMode, job.conflictKeyColumns);

    if (job.conflictMode == TabularConflictMode::UpsertByPrimaryKey && !insertPlan.nativeConflictSupported) {
        result.fatalError = job.conflictKeyColumns.isEmpty()
                                ? quesail::trText(QStringLiteral("请确保目标表包含主键且已映射至少一个主键字段。"))
                                : quesail::trText(QStringLiteral("当前数据库方言暂不支持导入向导按主键更新 (Upsert)。"));
        return result;
    }

    QStringList previewHeaders;
    for (int i = 0; i < int(job.mappings.size()); ++i)
        previewHeaders.append(job.mappings.at(i).sourceName.isEmpty()
                                  ? job.mappings.at(i).targetColumn.name
                                  : job.mappings.at(i).sourceName);
    RejectedRowsWriter rejectedWriter(job.rejectedRowsOutputPath, previewHeaders);

    auto recordError = [&](qint64 rowNumber, const QVector<QVariant> &rawRow, const QString &message) {
        ++result.failedRows;
        rejectedWriter.writeRow(rowNumber, rawRow, message);
        if (int(result.sampleErrors.size()) < kMaxSampleErrors) {
            const QString line = quesail::trText(QStringLiteral("第 %1 行：%2")).arg(rowNumber).arg(message);
            result.sampleErrors.append(line);
            if (onError)
                onError(line);
        }
    };

    try {
        ConnectionProfile targetProfile = scopeDatabase(job.profile, effectiveNode);
        targetProfile.advanced.initialSql.clear();
        auto db = connectDatabase(targetProfile);

        // Create target table if requested
        if (job.writeMode == TabularWriteMode::CreateNewTable) {
            if (!job.newTablePlan.valid || job.newTablePlan.createTableSql.trimmed().isEmpty())
                throw std::runtime_error(job.newTablePlan.error.isEmpty()
                                             ? quesail::trText(QStringLiteral("建表 DDL 无效。")).toStdString()
                                             : job.newTablePlan.error.toStdString());
            execChecked(*db, job.newTablePlan.createTableSql, cancel);
            result.createdTableName = job.newTablePlan.tableName;
        } else if (job.writeMode == TabularWriteMode::TruncateAndLoad) {
            execChecked(*db, truncateSqlForDialect(job.profile.driver, qualifiedTable), cancel);
        }

        const bool canTryBulk = job.preferBulkFastPath &&
                                job.conflictMode == TabularConflictMode::FailOnConflict &&
                                job.stopOnError &&
                                job.rejectedRowsOutputPath.trimmed().isEmpty() &&
                                db->queryTrait(DriverTraitId::BulkIngest) != nullptr;

        auto mapRowValues = [&](const QVector<QVariant> &rawRow) -> QVector<QVariant> {
            QVector<QVariant> out;
            out.reserve(job.mappings.size());
            for (int i = 0; i < int(job.mappings.size()); ++i) {
                const auto &m = job.mappings.at(i);
                const QVariant raw = (m.sourceIndex >= 0 && m.sourceIndex < int(rawRow.size()))
                                         ? rawRow.at(m.sourceIndex)
                                         : QVariant{};
                out.append(applyColumnTransform(raw, m.targetColumn.type, m.transform));
            }
            return out;
        };

        // Resolve headers once per file (critical for JSON/JSONL streaming alignment).
        auto resolveKnownHeaders = [&](const QString &filePath) -> QStringList {
            const TabularSourceFormat fmt = detectTabularSourceFormat(filePath, job.source.format);
            if (fmt == TabularSourceFormat::JsonArray || fmt == TabularSourceFormat::JsonLines) {
                QStringList hs;
                for (int i = 0; i < int(job.mappings.size()); ++i) {
                    const QString sn = job.mappings.at(i).sourceName;
                    if (!sn.isEmpty() && !hs.contains(sn))
                        hs.append(sn);
                }
                return hs;
            }
            return {};
        };

        // Tier 1: IBulkIngest native fast path
        if (canTryBulk) {
            auto *bulk = static_cast<IBulkIngest *>(db->queryTrait(DriverTraitId::BulkIngest));
            BulkIngestRequest req;
            req.qualifiedTable = qualifiedTable;
            req.schema = effectiveNode.schema;
            req.table = effectiveNode.object;
            req.columns = targetCols;
            req.quotedColumns = quotedCols;
            req.format = bulk->preferredBulkIngestFormat();
            req.nullMarker = QStringLiteral("\\N");
            req.tableColumnCount = int(targetCols.size());

            bool bulkFailedUnsupported = false;
            qint64 bulkInsertedTotal = 0;
            QString engineLabel;

            if (req.format == BulkIngestFormat::TypedRows) {
                QVector<QVector<QVariant>> buffered;
                bool readDone = false;
                bool readError = false;
                QString readErrMsg;
                int fileIdx = 0;
                QVector<QVector<QVariant>> chunkCache;
                int chunkCursor = 0;

                // Stream all files into chunks on demand
                const bool okAll = [&]() -> bool {
                    QVector<QVector<QVariant>> pendingFileRows;
                    auto pullMore = [&](int maxRows) -> bool {
                        pendingFileRows.clear();
                        if (readDone || readError)
                            return false;
                        while (fileIdx < int(job.sourceFiles.size())) {
                            const QString path = job.sourceFiles.at(fileIdx++).trimmed();
                            if (path.isEmpty()) continue;
                            QString err;
                            const QStringList kh = resolveKnownHeaders(path);
                            streamTabularRows(path, job.source, kh, [&](const QVector<QVariant> &r) {
                                if (cancel && cancel->load()) return false;
                                pendingFileRows.push_back(mapRowValues(r));
                                return true;
                            }, cancel, &err);
                            if (!err.isEmpty()) {
                                readError = true;
                                readErrMsg = err;
                                return false;
                            }
                            if (int(pendingFileRows.size()) >= maxRows)
                                break;
                        }
                        if (fileIdx >= int(job.sourceFiles.size()))
                            readDone = true;
                        return !pendingFileRows.isEmpty();
                    };

                    BulkRowProducer producer = [&](QVector<QVector<QVariant>> &outRows, int maxBatch) -> bool {
                        while (chunkCursor >= int(chunkCache.size())) {
                            chunkCursor = 0;
                            if (!pullMore(maxBatch)) {
                                chunkCache.clear();
                                return false;
                            }
                            chunkCache = std::move(pendingFileRows);
                        }
                        const int take = qMin(maxBatch, int(chunkCache.size()) - chunkCursor);
                        for (int i = 0; i < take; ++i)
                            outRows.push_back(chunkCache.at(chunkCursor + i));
                        chunkCursor += take;
                        return !outRows.isEmpty();
                    };

                    const BulkIngestResult br = bulk->ingestRowBatches(req, producer, cancel);
                    engineLabel = br.engineLabel;
                    if (br.cancelled) {
                        result.cancelled = true;
                        return false;
                    }
                    if (!br.supported || readError) {
                        if (readError)
                            throw std::runtime_error(readErrMsg.toStdString());
                        bulkFailedUnsupported = true;
                        return false;
                    }
                    if (!br.error.isEmpty())
                        throw std::runtime_error(br.error.toStdString());
                    bulkInsertedTotal = br.rowsInserted;
                    return true;
                }();

                if (result.cancelled)
                    return result;
                if (okAll) {
                    result.importedRows = bulkInsertedTotal;
                    result.engineUsed = engineLabel.isEmpty() ? QStringLiteral("IBulkIngest (TypedRows)") : engineLabel;
                    if (onProgress)
                        onProgress({result.importedRows, 0, QString{}, result.engineUsed});
                    return result;
                }
            } else {
                // CSV streaming via COPY / LOAD DATA LOCAL INFILE / JDBC CopyIn
                QVector<QByteArray> csvChunks;
                QByteArray currentChunk;
                constexpr int kChunkBytes = 64 * 1024;
                bool readError = false;
                QString readErrMsg;
                qint64 preparedRows = 0;
                for (int fi = 0; fi < int(job.sourceFiles.size()); ++fi) {
                    const QString path = job.sourceFiles.at(fi).trimmed();
                    if (path.isEmpty()) continue;
                    const QStringList kh = resolveKnownHeaders(path);
                    QString err;
                    const bool ok = streamTabularRows(path, job.source, kh, [&](const QVector<QVariant> &r) {
                        if (cancel && cancel->load()) return false;
                        const QVector<QVariant> mapped = mapRowValues(r);
                        QStringList cols;
                        cols.reserve(mapped.size());
                        for (int c = 0; c < int(mapped.size()); ++c)
                            cols.append(escapeBulkCsvField(mapped.at(c), req.nullMarker));
                        currentChunk.append((cols.join(QLatin1Char(',')) + QLatin1Char('\n')).toUtf8());
                        ++preparedRows;
                        if (int(currentChunk.size()) >= kChunkBytes) {
                            csvChunks.push_back(std::move(currentChunk));
                            currentChunk.clear();
                        }
                        return true;
                    }, cancel, &err);
                    if (!ok && cancel && cancel->load()) {
                        result.cancelled = true;
                        return result;
                    }
                    if (!err.isEmpty()) {
                        readError = true;
                        readErrMsg = err;
                        break;
                    }
                }
                if (!currentChunk.isEmpty())
                    csvChunks.push_back(std::move(currentChunk));
                if (readError)
                    throw std::runtime_error(readErrMsg.toStdString());

                int chunkPos = 0;
                BulkChunkProducer producer = [&]() -> QByteArray {
                    if (chunkPos >= int(csvChunks.size()))
                        return {};
                    return csvChunks.at(chunkPos++);
                };
                const BulkIngestResult br = bulk->ingestCsvStream(req, producer, cancel);
                if (br.cancelled) {
                    result.cancelled = true;
                    return result;
                }
                if (!br.supported || (!br.error.isEmpty() && isMysqlLoadDataDisabledError(br.error))) {
                    bulkFailedUnsupported = true;
                } else if (!br.error.isEmpty()) {
                    throw std::runtime_error(br.error.toStdString());
                } else {
                    result.importedRows = br.rowsInserted > 0 ? br.rowsInserted : preparedRows;
                    result.engineUsed = br.engineLabel.isEmpty() ? QStringLiteral("IBulkIngest (CSV)") : br.engineLabel;
                    if (onProgress)
                        onProgress({result.importedRows, 0, QString{}, result.engineUsed});
                    return result;
                }
            }
            if (!bulkFailedUnsupported)
                return result;
        }

        // Tier 2: Multi-row parameterized batch INSERT / MERGE INTO + Tier 3 bad-row isolation
        const int colCount = qMax(1, int(job.mappings.size()));
        const int maxRowsByBind = qMax(1, maxBindParamsForDialect(job.profile.driver) / colCount);
        const int effectiveBatch = qBound(1, qMin(job.batchSize, maxRowsByBind), 1000);
        const bool useMultiRowSql = insertPlan.supportsMultiRow && effectiveBatch > 1;
        bool useFallbackLiterals = false;

        result.engineUsed = insertPlan.usesMerge
                                ? QStringLiteral("MERGE INTO (Batch %1)").arg(effectiveBatch)
                                : (useMultiRowSql
                                       ? QStringLiteral("Multi-Row Batch INSERT (%1)").arg(effectiveBatch)
                                       : QStringLiteral("Parameterized INSERT"));

        auto bindValueForSql = [&](QVector<QVariant> &args, const QVariant &val, const TableColumn &col) -> QString {
            if (useFallbackLiterals)
                return quotedFallbackLiteral(val, job.profile.driver);
            return bindDataColumn(args, val, job.profile.driver, col);
        };

        std::function<void(const QVector<QVariant> &)> executeSingleRow;
        executeSingleRow = [&](const QVector<QVariant> &rawRow) {
            if (cancel && cancel->load())
                throw std::runtime_error(quesail::trText(QStringLiteral("导入已停止")).toStdString());
            const QVector<QVariant> mapped = mapRowValues(rawRow);
            QVector<QVariant> args;
            args.reserve(colCount);
            QStringList placeholders;
            placeholders.reserve(colCount);
            for (int i = 0; i < int(job.mappings.size()); ++i) {
                QString ph = bindValueForSql(args, mapped.at(i), job.mappings.at(i).targetColumn);
                if (insertPlan.usesMerge && (usesOracleSql(job.profile.driver) || job.profile.driver == DatabaseKind::Dameng))
                    ph += QStringLiteral(" AS ") + quotedCols.at(i);
                placeholders.append(ph);
            }
            const QString sql = insertPlan.usesMerge
                                    ? (insertPlan.prefix +
                                       (job.profile.driver == DatabaseKind::SQLServer
                                            ? (QLatin1Char('(') + placeholders.join(QStringLiteral(", ")) + QLatin1Char(')'))
                                            : placeholders.join(QStringLiteral(", "))) +
                                       insertPlan.suffix)
                                    : (insertPlan.prefix + QLatin1Char('(') +
                                       placeholders.join(QStringLiteral(", ")) + QLatin1Char(')') +
                                       insertPlan.suffix);

            if (useFallbackLiterals) {
                execChecked(*db, sql, cancel);
                return;
            }
            try {
                const auto res = db->executeBound(sql, args, {1, 1024 * 1024, 65536}, cancel);
                if (res.cancelled)
                    throw std::runtime_error(quesail::trText(QStringLiteral("导入已停止")).toStdString());
                if (!res.error.isEmpty())
                    throw std::runtime_error(res.error.toStdString());
            } catch (const std::exception &ex) {
                if (QString::fromUtf8(ex.what()).contains(QStringLiteral("尚未实现参数绑定"))) {
                    useFallbackLiterals = true;
                    executeSingleRow(rawRow);
                    return;
                }
                throw;
            }
        };

        std::function<void(const QVector<QPair<qint64, QVector<QVariant>>> &)> executeMultiRowChunk;
        executeMultiRowChunk = [&](const QVector<QPair<qint64, QVector<QVariant>>> &chunk) {
            if (chunk.isEmpty())
                return;
            if (!useMultiRowSql || chunk.size() == 1) {
                for (int i = 0; i < int(chunk.size()); ++i)
                    executeSingleRow(chunk.at(i).second);
                return;
            }
            QVector<QVariant> args;
            args.reserve(int(chunk.size()) * colCount);
            QStringList tuples;
            tuples.reserve(chunk.size());
            for (int r = 0; r < int(chunk.size()); ++r) {
                const QVector<QVariant> mapped = mapRowValues(chunk.at(r).second);
                QStringList phs;
                phs.reserve(colCount);
                for (int c = 0; c < int(job.mappings.size()); ++c)
                    phs.append(bindValueForSql(args, mapped.at(c), job.mappings.at(c).targetColumn));
                tuples.append(QLatin1Char('(') + phs.join(QStringLiteral(", ")) + QLatin1Char(')'));
            }
            const QString sql = insertPlan.prefix + tuples.join(QStringLiteral(", ")) + insertPlan.suffix;
            if (useFallbackLiterals) {
                execChecked(*db, sql, cancel);
                return;
            }
            try {
                const auto res = db->executeBound(sql, args, {1, 1024 * 1024, 65536}, cancel);
                if (res.cancelled)
                    throw std::runtime_error(quesail::trText(QStringLiteral("导入已停止")).toStdString());
                if (!res.error.isEmpty())
                    throw std::runtime_error(res.error.toStdString());
            } catch (const std::exception &ex) {
                if (QString::fromUtf8(ex.what()).contains(QStringLiteral("尚未实现参数绑定"))) {
                    useFallbackLiterals = true;
                    executeMultiRowChunk(chunk);
                    return;
                }
                throw;
            }
        };

        bool outerTxOpen = false;
        if (job.useTransaction && job.stopOnError) {
            runTx(*db, TransactionAction::Begin, cancel);
            outerTxOpen = true;
        }

        QVector<QPair<qint64, QVector<QVariant>>> batch;
        batch.reserve(effectiveBatch);
        bool stoppedEarly = false;

        auto flushBatch = [&](const QString &fileName) -> bool {
            if (batch.isEmpty())
                return true;
            if (cancel && cancel->load())
                return false;

            if (job.stopOnError) {
                try {
                    executeMultiRowChunk(batch);
                    result.importedRows += int(batch.size());
                    batch.clear();
                    if (onProgress)
                        onProgress({result.importedRows, result.failedRows, fileName,
                                    quesail::trText(QStringLiteral("已导入 %1 行，失败 %2 行")).arg(result.importedRows).arg(result.failedRows)});
                    return true;
                } catch (const std::exception &batchErr) {
                    // Fallback row-by-row to pinpoint exact failing row number
                    Q_UNUSED(batchErr);
                    for (int i = 0; i < int(batch.size()); ++i) {
                        try {
                            executeSingleRow(batch.at(i).second);
                            ++result.importedRows;
                        } catch (const std::exception &rowErr) {
                            const QString msg = QString::fromUtf8(rowErr.what());
                            recordError(batch.at(i).first, batch.at(i).second, msg);
                            result.fatalError = quesail::trText(QStringLiteral("第 %1 行导入失败：%2"))
                                                    .arg(batch.at(i).first)
                                                    .arg(msg);
                            stoppedEarly = true;
                            batch.clear();
                            return false;
                        }
                    }
                    batch.clear();
                    return true;
                }
            }

            // Tier 3: Skip-error mode with transaction rollback & row-by-row bad-row isolation
            bool txOpen = false;
            try {
                if (job.useTransaction) {
                    runTx(*db, TransactionAction::Begin, cancel);
                    txOpen = true;
                }
                executeMultiRowChunk(batch);
                if (txOpen) {
                    runTx(*db, TransactionAction::Commit, cancel);
                    txOpen = false;
                }
                result.importedRows += int(batch.size());
                batch.clear();
                if (onProgress)
                    onProgress({result.importedRows, result.failedRows, fileName,
                                quesail::trText(QStringLiteral("已导入 %1 行，失败 %2 行")).arg(result.importedRows).arg(result.failedRows)});
                return true;
            } catch (const std::exception &) {
                if (txOpen) {
                    try { runTx(*db, TransactionAction::Rollback, cancel); } catch (...) {}
                }
                if (cancel && cancel->load()) {
                    batch.clear();
                    return false;
                }
            }

            for (int i = 0; i < int(batch.size()); ++i) {
                if (cancel && cancel->load()) {
                    batch.clear();
                    return false;
                }
                try {
                    executeSingleRow(batch.at(i).second);
                    ++result.importedRows;
                } catch (const std::exception &rowErr) {
                    recordError(batch.at(i).first, batch.at(i).second, QString::fromUtf8(rowErr.what()));
                }
            }
            batch.clear();
            if (onProgress)
                onProgress({result.importedRows, result.failedRows, fileName,
                            quesail::trText(QStringLiteral("已导入 %1 行，失败 %2 行")).arg(result.importedRows).arg(result.failedRows)});
            return true;
        };

        for (int fi = 0; fi < int(job.sourceFiles.size()); ++fi) {
            if (stoppedEarly || (cancel && cancel->load()))
                break;
            const QString path = job.sourceFiles.at(fi).trimmed();
            if (path.isEmpty())
                continue;
            const QString fileName = QFileInfo(path).fileName();
            const QStringList knownHeaders = resolveKnownHeaders(path);
            qint64 dataRowNo = 0;
            QString streamErr;
            streamTabularRows(path, job.source, knownHeaders, [&](const QVector<QVariant> &rawRow) {
                if (cancel && cancel->load())
                    return false;
                ++dataRowNo;
                batch.append(qMakePair(dataRowNo, rawRow));
                if (int(batch.size()) >= effectiveBatch)
                    return flushBatch(fileName);
                return true;
            }, cancel, &streamErr);
            if (!streamErr.isEmpty() && !stoppedEarly) {
                result.fatalError = streamErr;
                stoppedEarly = true;
                break;
            }
            if (!stoppedEarly && !(cancel && cancel->load()))
                flushBatch(fileName);
        }

        if (outerTxOpen) {
            if (stoppedEarly || (cancel && cancel->load())) {
                try { runTx(*db, TransactionAction::Rollback, cancel); } catch (...) {}
                if (stoppedEarly)
                    result.importedRows = 0;
            } else {
                runTx(*db, TransactionAction::Commit, cancel);
            }
        }
    } catch (const std::exception &ex) {
        if (!(cancel && cancel->load()))
            result.fatalError = QString::fromUtf8(ex.what());
    } catch (...) {
        if (!(cancel && cancel->load()))
            result.fatalError = quesail::trText(QStringLiteral("未知内部异常"));
    }

    result.cancelled = cancel && cancel->load();
    result.rejectedRowsPath = rejectedWriter.writtenPath();
    return result;
}

TabularImportResult executeMultiSheetXlsxImport(const TabularImportJob &baseJob,
                                                const QString &xlsxPath,
                                                const QVector<TabularSheetImportTarget> &targets,
                                                const Cancellation &cancel,
                                                const TabularProgressCallback &onProgress,
                                                const TabularErrorCallback &onError) {
    TabularImportResult aggregate;
    if (targets.isEmpty()) {
        aggregate.fatalError = quesail::trText(QStringLiteral("请至少选择一个工作表。"));
        return aggregate;
    }

    for (int i = 0; i < int(targets.size()); ++i) {
        if (cancel && cancel->load()) {
            aggregate.cancelled = true;
            break;
        }
        const auto &t = targets.at(i);
        TabularSourceOptions opts = baseJob.source;
        opts.format = TabularSourceFormat::Xlsx;
        opts.sheetIndex = t.sheetIndex;

        const TabularPreviewResult preview = loadTabularPreview(xlsxPath, opts, opts.schemaSampleRows, 256);
        if (!preview.error.isEmpty()) {
            aggregate.fatalError = quesail::trText(QStringLiteral("工作表「%1」读取失败：%2"))
                                       .arg(t.sheetName, preview.error);
            break;
        }

        TabularImportJob job = baseJob;
        job.sourceFiles = QStringList{xlsxPath};
        job.source = opts;
        job.writeMode = t.createTable ? TabularWriteMode::CreateNewTable : TabularWriteMode::Append;
        job.targetNode.object = t.targetTableName.trimmed();
        job.newTablePlan = inferTabularNewTablePlan(
            baseJob.profile.driver, baseJob.targetNode, xlsxPath, t.targetTableName,
            preview.headers, preview.rows, baseJob.profile);
        if (!job.newTablePlan.valid) {
            aggregate.fatalError = job.newTablePlan.error;
            break;
        }
        job.mappings.clear();
        for (int c = 0; c < int(job.newTablePlan.columns.size()); ++c) {
            TabularColumnMapping m;
            m.sourceIndex = c;
            m.sourceName = preview.headers.value(c);
            m.targetColumn.name = job.newTablePlan.columns.at(c).name;
            m.targetColumn.type = job.newTablePlan.columns.at(c).sqlType;
            job.mappings.push_back(m);
        }

        const TabularImportResult sheetRes = executeTabularImport(job, cancel, onProgress, onError);
        aggregate.importedRows += sheetRes.importedRows;
        aggregate.failedRows += sheetRes.failedRows;
        aggregate.sampleErrors += sheetRes.sampleErrors;
        aggregate.engineUsed = sheetRes.engineUsed;
        if (!sheetRes.rejectedRowsPath.isEmpty())
            aggregate.rejectedRowsPath = sheetRes.rejectedRowsPath;
        if (sheetRes.cancelled) {
            aggregate.cancelled = true;
            break;
        }
        if (!sheetRes.fatalError.isEmpty()) {
            aggregate.fatalError = quesail::trText(QStringLiteral("工作表「%1」导入失败：%2"))
                                       .arg(t.sheetName, sheetRes.fatalError);
            break;
        }
    }
    return aggregate;
}

} // namespace quesail
