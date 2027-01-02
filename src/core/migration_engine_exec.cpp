#include "migration_engine_internal.hpp"
#include "quesail/migration_pipeline.hpp"
namespace quesail {
namespace migration_detail {

void executeBoundOrLiteral(Database &dstDb, const QString &boundSql, const QVector<QVariant> &args,
                           const QString &literalSql, const Cancellation &cancel) {
    if (cancel && cancel->load())
        throw std::runtime_error("迁移已取消");
    try {
        const QueryResult res = args.isEmpty()
                                    ? dstDb.execute(boundSql, {1, 65536, 4096}, cancel)
                                    : dstDb.executeBound(boundSql, args, {1, 65536, 4096}, cancel);
        if (res.cancelled || (cancel && cancel->load()))
            throw std::runtime_error("迁移已取消");
        if (!res.error.isEmpty())
            throw std::runtime_error(res.error.toStdString());
        return;
    } catch (const std::exception &e) {
        const QString msg = QString::fromUtf8(e.what());
        if (!msg.contains(QStringLiteral("未实现参数绑定")))
            throw;
    }

    const QueryResult fallback = dstDb.execute(literalSql, {1, 65536, 4096}, cancel);
    if (fallback.cancelled || (cancel && cancel->load()))
        throw std::runtime_error("迁移已取消");
    if (!fallback.error.isEmpty())
        throw std::runtime_error(fallback.error.toStdString());
}

QStringList buildOrderByColumns(const TableDefinition &def, DatabaseKind kind) {
    QVector<TableColumn> pkCols;
    for (const auto &col : def.columns) {
        if (col.primaryKey > 0)
            pkCols.push_back(col);
    }
    std::stable_sort(pkCols.begin(), pkCols.end(), [](const TableColumn &a, const TableColumn &b) {
        return a.primaryKey < b.primaryKey;
    });

    QStringList order;
    if (!pkCols.isEmpty()) {
        for (const auto &pk : pkCols)
            order.append(quoteIdentifier(pk.name, kind));
        return order;
    }
    if (isSqliteFamily(kind) && !def.withoutRowid) {
        order.append(QStringLiteral("_rowid_"));
        return order;
    }
    for (const auto &col : def.columns) {
        const QString upper = col.type.trimmed().toUpper();
        if (upper.contains(QStringLiteral("BLOB")) || upper.contains(QStringLiteral("CLOB")) ||
            upper.contains(QStringLiteral("BYTEA")) || upper.contains(QStringLiteral("IMAGE")) ||
            upper.contains(QStringLiteral("JSON")) || upper.contains(QStringLiteral("TEXT"))) {
            continue;
        }
        order.append(quoteIdentifier(col.name, kind));
        if (order.size() >= 4)
            break;
    }
    if (order.isEmpty() && kind == K::SQLServer)
        order.append(QStringLiteral("(SELECT NULL)"));
    return order;
}

QString buildKeysetPredicate(const QStringList &quotedPkCols, const QVariantList &lastValues, DatabaseKind driver) {
    if (quotedPkCols.isEmpty() || lastValues.size() != quotedPkCols.size())
        return {};
    if (quotedPkCols.size() == 1) {
        return QStringLiteral("%1 > %2").arg(quotedPkCols.first(), formatSqlLiteralValue(lastValues.first(), driver));
    }
    QStringList disjuncts;
    for (int i = 0; i < quotedPkCols.size(); ++i) {
        QStringList conjuncts;
        for (int j = 0; j < i; ++j) {
            conjuncts.append(QStringLiteral("%1 = %2").arg(quotedPkCols[j], formatSqlLiteralValue(lastValues[j], driver)));
        }
        conjuncts.append(QStringLiteral("%1 > %2").arg(quotedPkCols[i], formatSqlLiteralValue(lastValues[i], driver)));
        disjuncts.append(QStringLiteral("(") + conjuncts.join(QStringLiteral(" AND ")) + QStringLiteral(")"));
    }
    return QStringLiteral("(") + disjuncts.join(QStringLiteral(" OR ")) + QStringLiteral(")");
}

QString buildFilteredPagedSelectSql(const ConnectionProfile &source, const CatalogNode &node,
                                    const QStringList &quotedColumns, const QStringList &orderColumns,
                                    const QStringList &wherePredicates, qint64 offset, int limit) {
    const QString qualified = tableQualifiedName(source, node);
    QString sql = QStringLiteral("SELECT ") + quotedColumns.join(QStringLiteral(", ")) +
                  QStringLiteral(" FROM ") + qualified;
    if (!wherePredicates.isEmpty())
        sql += QStringLiteral(" WHERE ") + wherePredicates.join(QStringLiteral(" AND "));
    if (!orderColumns.isEmpty())
        sql += QStringLiteral(" ORDER BY ") + orderColumns.join(QStringLiteral(", "));

    const K k = source.driver;
    if (k == K::SQLServer || k == K::Db2 || k == K::Derby || k == K::HsqlDb || k == K::YashanDb) {
        if (k == K::SQLServer && orderColumns.isEmpty())
            sql += QStringLiteral(" ORDER BY (SELECT NULL)");
        sql += QStringLiteral(" OFFSET %1 ROWS FETCH NEXT %2 ROWS ONLY").arg(offset).arg(limit);
    } else if (isOracleFamily(k) || k == K::Dameng) {
        if (offset > 0) {
            sql = QStringLiteral("SELECT * FROM (SELECT q.*, ROWNUM AS QUESAIL_RN__ FROM (%1) q WHERE ROWNUM <= %2) "
                                 "WHERE QUESAIL_RN__ > %3 ORDER BY QUESAIL_RN__")
                      .arg(sql)
                      .arg(offset + limit)
                      .arg(offset);
        } else {
            sql = QStringLiteral("SELECT * FROM (%1) WHERE ROWNUM <= %2").arg(sql).arg(limit);
        }
    } else if (k == K::Firebird) {
        sql += QStringLiteral(" ROWS %1 TO %2").arg(offset + 1).arg(offset + limit);
    } else {
        sql += QStringLiteral(" LIMIT %1").arg(limit);
        if (offset > 0)
            sql += QStringLiteral(" OFFSET %1").arg(offset);
    }
    return sql;
}

void writeBatchRowsWithPolicy(Database &dstDb, const ConnectionProfile &target, const TableDefinition &targetDef,
                              const QVector<TableColumn> &transferCols, const QStringList &dstQuotedCols,
                              const QVector<int> &pkColIndices, const QVector<QVector<QVariant>> &rows,
                              DataConflictPolicy dataConflict, bool transactionPerChunk,
                              QString &lastExecutedSql, const Cancellation &cancel) {
    if (rows.isEmpty())
        return;

    const QString qualified = tableQualifiedName(target, targetDef.node);
    const QString colList = dstQuotedCols.join(QStringLiteral(", "));
    const K k = target.driver;
    const bool doUpsert = (dataConflict == DataConflictPolicy::UpsertByPrimaryKey && !pkColIndices.isEmpty());

    QStringList pkQuoted;
    QSet<int> pkIndexSet;
    for (int idx : pkColIndices) {
        pkQuoted.append(dstQuotedCols[idx]);
        pkIndexSet.insert(idx);
    }

    QStringList nonPkUpdatesPg;
    QStringList nonPkUpdatesMysql;
    for (int c = 0; c < transferCols.size(); ++c) {
        if (pkIndexSet.contains(c))
            continue;
        const QString qc = dstQuotedCols[c];
        nonPkUpdatesPg.append(QStringLiteral("%1 = EXCLUDED.%1").arg(qc));
        nonPkUpdatesMysql.append(QStringLiteral("%1 = VALUES(%1)").arg(qc));
    }

    bool useTransaction = false;
    if (transactionPerChunk && !isAnalyticalMySql(k)) {
        try {
            const auto tx = dstDb.transaction(TransactionAction::Begin, cancel);
            if (tx.cancelled || (cancel && cancel->load()))
                throw std::runtime_error("迁移已取消");
            if (tx.error.isEmpty())
                useTransaction = true;
        } catch (const std::exception &) {
            useTransaction = false;
        }
    }

    bool identityInsertOn = false;
    const bool hasIdentity = std::any_of(transferCols.cbegin(), transferCols.cend(),
                                         [](const TableColumn &c) { return c.autoIncrement; }) ||
                             std::any_of(targetDef.columns.cbegin(), targetDef.columns.cend(),
                                         [](const TableColumn &c) { return c.autoIncrement; });
    auto cleanupIdentityInsert = [&]() {
        if (identityInsertOn) {
            try {
                dstDb.executeDefinition(QStringLiteral("SET IDENTITY_INSERT ") + qualified + QStringLiteral(" OFF"),
                                        {}, cancellation());
            } catch (...) {
            }
            identityInsertOn = false;
        }
    };

    auto enableIdentityInsert = [&](bool requireSuccess) {
        const QString sql = QStringLiteral("SET IDENTITY_INSERT ") + qualified + QStringLiteral(" ON");
        try {
            const auto result = dstDb.executeDefinition(sql, {}, cancel);
            if (result.cancelled || (cancel && cancel->load()))
                throw std::runtime_error("迁移已取消");
            if (!result.error.isEmpty())
                throw std::runtime_error(result.error.toStdString());
            identityInsertOn = true;
        } catch (const std::exception &e) {
            if (requireSuccess || (cancel && cancel->load()))
                throw std::runtime_error(QStringLiteral("%1：%2").arg(sql, QString::fromUtf8(e.what())).toStdString());
        }
    };

    try {
        if ((k == K::SQLServer || k == K::Dameng) && hasIdentity)
            enableIdentityInsert(k == K::Dameng);

        auto executeWithIdentityRetry = [&](const QString &boundSql,
                                            const QVector<QVariant> &args,
                                            const QString &literalSql) {
            try {
                executeBoundOrLiteral(dstDb, boundSql, args, literalSql, cancel);
            } catch (const std::exception &ex) {
                const QString msg = QString::fromUtf8(ex.what());
                if ((k == K::SQLServer || k == K::Dameng) && !identityInsertOn &&
                    msg.contains(QStringLiteral("IDENTITY_INSERT"), Qt::CaseInsensitive)) {
                    enableIdentityInsert(true);
                    if (identityInsertOn) {
                        executeBoundOrLiteral(dstDb, boundSql, args, literalSql, cancel);
                        return;
                    }
                }
                throw;
            }
        };

        const bool useSingleStmtUpsert = !doUpsert || supportsOnConflictUpsert(k) || isMySqlFamily(k);
        if (useSingleStmtUpsert && supportsMultiRowInsert(k)) {
            const int colsPerRow = qMax(1, transferCols.size());
            const int maxRowsPerStmt = qBound(1, 900 / colsPerRow, 200);
            for (int start = 0; start < rows.size(); start += maxRowsPerStmt) {
                if (cancel && cancel->load())
                    throw std::runtime_error("迁移已取消");
                const int end = qMin(rows.size(), start + maxRowsPerStmt);
                QVector<QVariant> args;
                args.reserve((end - start) * colsPerRow);
                QStringList tuplePlaceholders;
                QStringList tupleLiterals;
                tuplePlaceholders.reserve(end - start);
                tupleLiterals.reserve(end - start);

                for (int r = start; r < end; ++r) {
                    const auto &row = rows[r];
                    QStringList rowPh;
                    QStringList rowLit;
                    rowPh.reserve(colsPerRow);
                    rowLit.reserve(colsPerRow);
                    for (int c = 0; c < transferCols.size(); ++c) {
                        const QVariant rawVal = (c < row.size()) ? row[c] : QVariant{};
                        const QVariant normVal = normalizeValueForTarget(rawVal, transferCols[c], k);
                        rowPh.append(bindDataColumn(args, normVal, k, transferCols[c]));
                        rowLit.append(formatSqlLiteralValue(normVal, k));
                    }
                    tuplePlaceholders.append(QStringLiteral("(") + rowPh.join(QStringLiteral(", ")) + QStringLiteral(")"));
                    tupleLiterals.append(QStringLiteral("(") + rowLit.join(QStringLiteral(", ")) + QStringLiteral(")"));
                }

                QString suffix;
                if (doUpsert) {
                    if (supportsOnConflictUpsert(k)) {
                        suffix = QStringLiteral(" ON CONFLICT (%1) %2")
                                     .arg(pkQuoted.join(QStringLiteral(", ")),
                                          nonPkUpdatesPg.isEmpty()
                                              ? QStringLiteral("DO NOTHING")
                                              : QStringLiteral("DO UPDATE SET ") + nonPkUpdatesPg.join(QStringLiteral(", ")));
                    } else if (isMySqlFamily(k)) {
                        const QString updateClause = nonPkUpdatesMysql.isEmpty()
                                                         ? QStringLiteral("%1 = VALUES(%1)").arg(pkQuoted.first())
                                                         : nonPkUpdatesMysql.join(QStringLiteral(", "));
                        suffix = QStringLiteral(" ON DUPLICATE KEY UPDATE ") + updateClause;
                    }
                }

                const QString boundSql = QStringLiteral("INSERT INTO %1 (%2) VALUES %3%4")
                                             .arg(qualified, colList, tuplePlaceholders.join(QStringLiteral(", ")), suffix);
                const QString literalSql = QStringLiteral("INSERT INTO %1 (%2) VALUES %3%4")
                                               .arg(qualified, colList, tupleLiterals.join(QStringLiteral(", ")), suffix);
                lastExecutedSql = literalSql.left(2048);
                executeWithIdentityRetry(boundSql, args, literalSql);
            }
        } else {
            for (const auto &row : rows) {
                if (cancel && cancel->load())
                    throw std::runtime_error("迁移已取消");
                if (doUpsert && !supportsOnConflictUpsert(k) && !isMySqlFamily(k)) {
                    // Fallback DELETE by PK + INSERT inside the chunk transaction.
                    QStringList pkConds;
                    QVector<QVariant> delArgs;
                    QStringList delLitConds;
                    for (int idx : pkColIndices) {
                        const QVariant rawVal = (idx < row.size()) ? row[idx] : QVariant{};
                        const QVariant normVal = normalizeValueForTarget(rawVal, transferCols[idx], k);
                        pkConds.append(dstQuotedCols[idx] + QStringLiteral(" = ") +
                                       bindDataColumn(delArgs, normVal, k, transferCols[idx]));
                        delLitConds.append(dstQuotedCols[idx] + QStringLiteral(" = ") +
                                           formatSqlLiteralValue(normVal, k));
                    }
                    const QString delBound = QStringLiteral("DELETE FROM %1 WHERE %2")
                                                 .arg(qualified, pkConds.join(QStringLiteral(" AND ")));
                    const QString delLit = QStringLiteral("DELETE FROM %1 WHERE %2")
                                               .arg(qualified, delLitConds.join(QStringLiteral(" AND ")));
                    lastExecutedSql = delLit.left(2048);
                    executeBoundOrLiteral(dstDb, delBound, delArgs, delLit, cancel);
                }

                QVector<QVariant> args;
                args.reserve(transferCols.size());
                QStringList rowPh;
                QStringList rowLit;
                rowPh.reserve(transferCols.size());
                rowLit.reserve(transferCols.size());
                for (int c = 0; c < transferCols.size(); ++c) {
                    const QVariant rawVal = (c < row.size()) ? row[c] : QVariant{};
                    const QVariant normVal = normalizeValueForTarget(rawVal, transferCols[c], k);
                    rowPh.append(bindDataColumn(args, normVal, k, transferCols[c]));
                    rowLit.append(formatSqlLiteralValue(normVal, k));
                }
                const QString boundSql = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)")
                                             .arg(qualified, colList, rowPh.join(QStringLiteral(", ")));
                const QString literalSql = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)")
                                               .arg(qualified, colList, rowLit.join(QStringLiteral(", ")));
                lastExecutedSql = literalSql.left(2048);
                executeWithIdentityRetry(boundSql, args, literalSql);
            }
        }

        cleanupIdentityInsert();
        if (useTransaction) {
            const auto commitRes = dstDb.transaction(TransactionAction::Commit, cancel);
            if (commitRes.cancelled || (cancel && cancel->load()))
                throw std::runtime_error("迁移已取消");
            if (!commitRes.error.isEmpty())
                throw std::runtime_error(commitRes.error.toStdString());
            useTransaction = false;
        }
    } catch (...) {
        cleanupIdentityInsert();
        if (useTransaction) {
            try {
                dstDb.transaction(TransactionAction::Rollback, cancellation());
            } catch (...) {
            }
        }
        throw;
    }
}

qint64 estimateRowPayloadBytes(const QVector<QVector<QVariant>> &rows) {
    qint64 total = 0;
    for (const auto &row : rows) {
        for (const auto &cell : row) {
            if (cell.userType() == QMetaType::QByteArray)
                total += cell.toByteArray().size();
            else if (cell.userType() == QMetaType::QString)
                total += cell.toString().toUtf8().size();
            else
                total += 8;
        }
    }
    return total;
}

QString sanitizeCheckpointTaskId(const QString &taskId) {
    QString clean = taskId.trimmed();
    clean.replace(QRegularExpression(QStringLiteral("[^A-Za-z0-9_\\-]")), QStringLiteral("_"));
    if (clean.isEmpty())
        clean = QStringLiteral("default");
    return clean;
}

QString checkpointFilePath(const QString &checkpointDir, const QString &taskId) {
    return QDir(checkpointDir).filePath(sanitizeCheckpointTaskId(taskId) + QStringLiteral(".json"));
}

QJsonValue variantToCheckpointJson(const QVariant &v) {
    if (!v.isValid() || v.isNull())
        return QJsonValue::Null;
    if (v.userType() == QMetaType::Bool)
        return QJsonValue(v.toBool());
    if (v.userType() == QMetaType::Int || v.userType() == QMetaType::LongLong ||
        v.userType() == QMetaType::UInt || v.userType() == QMetaType::ULongLong) {
        return QJsonValue(v.toLongLong());
    }
    if (v.userType() == QMetaType::Double)
        return QJsonValue(v.toDouble());
    return QJsonValue(v.toString());
}

QVariant checkpointJsonToVariant(const QJsonValue &val) {
    if (val.isNull() || val.isUndefined())
        return {};
    if (val.isBool())
        return val.toBool();
    if (val.isDouble()) {
        const double d = val.toDouble();
        if (std::isfinite(d) && std::floor(d) == d &&
            d >= static_cast<double>(std::numeric_limits<qint64>::min()) &&
            d <= static_cast<double>(std::numeric_limits<qint64>::max())) {
            const qint64 asLong = val.toVariant().toLongLong();
            if (static_cast<double>(asLong) == d)
                return asLong;
        }
        return d;
    }
    return val.toString();
}


qint64 measureSchemaStorageBytes(const ConnectionProfile &profile, const QString &schemaName, const Cancellation &cancel) {
    try {
        const K k = profile.driver;
        if (isSqliteFamily(k)) {
            if (!profile.database.trimmed().isEmpty() && profile.database != QLatin1String(":memory:")) {
                const QFileInfo fi(profile.database);
                if (fi.exists() && fi.size() > 0)
                    return fi.size();
            }
            auto db = connectDatabase(profile);
            const QueryResult pc = db->execute(QStringLiteral("PRAGMA page_count"), {2, 4096, 64}, cancel);
            const QueryResult ps = db->execute(QStringLiteral("PRAGMA page_size"), {2, 4096, 64}, cancel);
            if (pc.error.isEmpty() && !pc.rows.isEmpty() && ps.error.isEmpty() && !ps.rows.isEmpty())
                return qMax<qint64>(0, pc.rows.front().value(0).toLongLong() * ps.rows.front().value(0).toLongLong());
            return 0;
        }
        if (k == K::DuckDb) {
            if (!profile.database.trimmed().isEmpty() && profile.database != QLatin1String(":memory:")) {
                const QFileInfo fi(profile.database);
                if (fi.exists() && fi.size() > 0)
                    return fi.size();
            }
            return 0;
        }

        const QString effSchema = effectiveSchemaName(profile, schemaName);
        if (effSchema.trimmed().isEmpty())
            return 0;
        const ConnectionProfile scoped = scopedProfileForSchema(profile, effSchema);
        auto db = connectDatabase(scoped);
        const QString lit = sqlStringLiteral(effSchema, k);

        auto runScalar = [&](const QString &sql) -> qint64 {
            const QueryResult qr = db->execute(sql, {2, 4096, 64}, cancel);
            if (qr.error.isEmpty() && !qr.rows.isEmpty())
                return qMax<qint64>(0, qr.rows.front().value(0).toLongLong());
            return -1;
        };

        if (isMySqlFamily(k)) {
            const qint64 val = runScalar(
                QStringLiteral("SELECT COALESCE(SUM(COALESCE(data_length,0)+COALESCE(index_length,0)),0) "
                               "FROM information_schema.tables WHERE table_schema = %1")
                    .arg(lit));
            return qMax<qint64>(0, val);
        }
        if (isPostgresFamily(k)) {
            const qint64 val = runScalar(
                QStringLiteral("SELECT COALESCE(SUM(pg_total_relation_size(c.oid)),0) "
                               "FROM pg_catalog.pg_class c "
                               "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                               "WHERE n.nspname = %1 AND c.relkind IN ('r','p','m')")
                    .arg(lit));
            return qMax<qint64>(0, val);
        }
        if (k == K::Dameng) {
            qint64 val = runScalar(
                QStringLiteral("SELECT COALESCE(SUM(TABLE_USED_SPACE(OWNER, TABLE_NAME)) * PAGE(), 0) "
                               "FROM ALL_TABLES WHERE UPPER(OWNER) = UPPER(%1)")
                    .arg(lit));
            if (val <= 0) {
                val = runScalar(
                    QStringLiteral("SELECT COALESCE(SUM(BYTES), 0) FROM DBA_SEGMENTS WHERE UPPER(OWNER) = UPPER(%1)")
                        .arg(lit));
            }
            if (val <= 0)
                val = runScalar(QStringLiteral("SELECT COALESCE(SUM(BYTES), 0) FROM USER_SEGMENTS"));
            return qMax<qint64>(0, val);
        }
        if (isOracleFamily(k)) {
            qint64 val = runScalar(
                QStringLiteral("SELECT COALESCE(SUM(BYTES), 0) FROM DBA_SEGMENTS WHERE UPPER(OWNER) = UPPER(%1)")
                    .arg(lit));
            if (val <= 0)
                val = runScalar(QStringLiteral("SELECT COALESCE(SUM(BYTES), 0) FROM USER_SEGMENTS"));
            return qMax<qint64>(0, val);
        }
        if (k == K::SQLServer) {
            const qint64 val = runScalar(
                QStringLiteral("SELECT COALESCE(SUM(a.total_pages) * 8192, 0) "
                               "FROM sys.tables t "
                               "JOIN sys.schemas s ON s.schema_id = t.schema_id "
                               "JOIN sys.indexes i ON i.object_id = t.object_id "
                               "JOIN sys.partitions p ON p.object_id = i.object_id AND p.index_id = i.index_id "
                               "JOIN sys.allocation_units a ON a.container_id = p.partition_id "
                               "WHERE s.name = %1")
                    .arg(lit));
            return qMax<qint64>(0, val);
        }
    } catch (const std::exception &) {
    }
    return 0;
}

MigrationTaskReport runMigrationTaskInternal(const ConnectionProfile &source, const ConnectionProfile &target,
                                             MigrationTaskPlan &plan, const MigrationExecutionOptions &options,
                                             const QSet<QString> *filterKeys,
                                             const QHash<QString, int> *prevRetryCounts,
                                             const QSet<QString> *skipSchemaKeys,
                                             MigrationCheckpoint *checkpoint,
                                             const Cancellation &cancel,
                                             const std::shared_ptr<std::atomic_bool> &pauseFlag,
                                             const MigrationProgressCallback &progress) {
    MigrationTaskReport report;
    if (plan.taskId.trimmed().isEmpty())
        plan.taskId = QUuid::createUuid().toString(QUuid::WithoutBraces);
    report.taskId = plan.taskId;
    report.sourceName = source.name.trimmed().isEmpty() ? source.database : source.name;
    report.targetName = target.name.trimmed().isEmpty() ? target.database : target.name;
    report.sourceDriver = source.driver;
    report.targetDriver = target.driver;
    report.sourceVersion = source.serverVersion.trimmed();
    report.targetVersion = target.serverVersion.trimmed();
    report.startedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

    const QString selModeStr = plan.selectionMode == ObjectSelectionMode::AllLive
                                   ? QStringLiteral("全库实时")
                                   : (plan.selectionMode == ObjectSelectionMode::Snapshot ? QStringLiteral("规划快照") : QStringLiteral("自定义对象"));
    const QString objPolStr = plan.objectConflict == ObjectConflictPolicy::Overwrite
                                  ? QStringLiteral("覆盖")
                                  : (plan.objectConflict == ObjectConflictPolicy::Skip ? QStringLiteral("跳过") : QStringLiteral("重命名"));
    const QString dataPolStr = plan.dataConflict == DataConflictPolicy::TruncateAndInsert
                                   ? QStringLiteral("清空重写")
                                   : (plan.dataConflict == DataConflictPolicy::Append ? QStringLiteral("追加") : QStringLiteral("主键冲突更新"));
    report.modeSummary = quesail::trText(QStringLiteral("%1 · 对象:%2 · 数据:%3")).arg(selModeStr, objPolStr, dataPolStr);

    QElapsedTimer totalTimer;
    totalTimer.start();

    auto isCancelled = [&]() { return cancel && cancel->load(); };
    auto isPaused = [&]() { return pauseFlag && pauseFlag->load(); };

    if (isCancelled()) {
        report.cancelled = true;
        report.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        return report;
    }
    if (target.readOnly) {
        MigrationErrorRecord err;
        err.objectKey = QStringLiteral("task:target");
        err.objectName = report.targetName;
        err.phase = MigrationPhase::SchemaCreate;
        err.category = MigrationErrorCategory::Permission;
        err.rawMessage = QStringLiteral("目标连接处于只读模式，无法执行迁移");
        err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        err.suggestedAction = suggestedActionForError(err.category, err.rawMessage);
        report.errors.push_back(std::move(err));
        report.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        report.elapsedMs = totalTimer.elapsed();
        return report;
    }

    // Always respect the caller's execution options for identifier case and matching sensitivity.
    const bool effectiveCaseSensitive = options.caseSensitiveMatching, emulateSeq = options.emulateSequencesWithTable;
    const auto casePolicy = options.identifierCasePolicy;
    if (casePolicy != plan.identifierCasePolicy || effectiveCaseSensitive != plan.caseSensitiveMatching || emulateSeq != plan.emulateSequencesWithTable ||
        source.driver != target.driver || target.driver == K::Dameng || target.driver == K::Db2 || isOracleFamily(target.driver) || isPostgresFamily(target.driver)) {
        plan.emulateSequencesWithTable = emulateSeq;
        applyIdentifierCaseAndSchemaPolicy(source, target, plan, casePolicy, effectiveCaseSensitive);
    } else {
        plan.caseSensitiveMatching = effectiveCaseSensitive;
        plan.emulateSequencesWithTable = emulateSeq;
    }

    // AllLive re-scan: discover newly added source objects and append to plan.objects while preserving edits.
    if (!filterKeys && plan.selectionMode == ObjectSelectionMode::AllLive && !plan.sourceSchemas.isEmpty()) {
        try {
            MigrationTaskPlan livePlan = planMigrationTask(source, plan.sourceSchemas, target, plan.targetSchema, plan.selectionMode, plan.objectConflict, plan.dataConflict, cancel);
            if (livePlan.cancelled || isCancelled()) { report.cancelled = true; report.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate); return report; }
            if (livePlan.identifierCasePolicy != casePolicy || livePlan.caseSensitiveMatching != effectiveCaseSensitive || livePlan.emulateSequencesWithTable != emulateSeq) {
                livePlan.emulateSequencesWithTable = emulateSeq;
                applyIdentifierCaseAndSchemaPolicy(source, target, livePlan, casePolicy, effectiveCaseSensitive);
            }
            QSet<QString> knownKeys;
            for (const auto &obj : plan.objects)
                knownKeys.insert(obj.objectKey);
            for (const auto &liveObj : livePlan.objects) {
                if (!knownKeys.contains(liveObj.objectKey)) {
                    plan.objects.push_back(liveObj);
                    knownKeys.insert(liveObj.objectKey);
                }
            }
            std::stable_sort(plan.objects.begin(), plan.objects.end(),
                             [](const MigrationObjectPlan &a, const MigrationObjectPlan &b) {
                                 return objectKindOrderRank(a.kind) < objectKindOrderRank(b.kind);
                             });
        } catch (const std::exception &) {
            if (isCancelled()) {
                report.cancelled = true;
                report.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                return report;
            }
        }
    }

    if (options.autoCreateTargetSchema && !plan.targetSchema.trimmed().isEmpty()) {
        const QString schemaErr = ensureTargetSchemaExists(target, plan.targetSchema, cancel);
        if (isCancelled()) {
            report.cancelled = true;
            report.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
            return report;
        }
        if (!schemaErr.isEmpty()) {
            MigrationErrorRecord err;
            err.objectKey = QStringLiteral("schema:") + plan.targetSchema;
            err.schema = plan.targetSchema;
            err.objectName = plan.targetSchema;
            err.phase = MigrationPhase::SchemaCreate;
            err.errorCode = extractMigrationErrorCode(schemaErr);
            err.category = classifyMigrationError(schemaErr);
            err.rawMessage = schemaErr;
            err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
            err.suggestedAction = suggestedActionForError(err.category, schemaErr);
            report.errors.push_back(std::move(err));
            if (!options.continueOnError) {
                report.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                report.elapsedMs = totalTimer.elapsed();
                return report;
            }
        }
    }

    if (checkpoint) {
        checkpoint->taskId = report.taskId;
        checkpoint->sourceProfileId = source.id; checkpoint->targetProfileId = target.id;
        checkpoint->sourceDatabase = source.database; checkpoint->targetDatabase = target.database;
        checkpoint->sourceSchemas = plan.sourceSchemas; checkpoint->targetSchema = plan.targetSchema;
    }

    auto persistCheckpoint = [&]() {
        if (!checkpoint || options.checkpointDir.trimmed().isEmpty())
            return;
        checkpoint->updatedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        saveMigrationCheckpoint(options.checkpointDir, *checkpoint);
    };

    auto makeTableDataKey = [](const QString &schema, const QString &tableName) {
        return makeObjectKey(MigrationObjectKind::TableData, schema, tableName);
    };

    MigrationProgressUpdate prog;
    struct SelectedSlotConfig {
        int planIndex = -1;
        bool runSchema = true;
        bool runData = false;
        QVector<int> subIndices;
    };
    QVector<SelectedSlotConfig> slotConfigs;
    for (int i = 0; i < plan.objects.size(); ++i) {
        const auto &obj = plan.objects[i];
        if (!obj.selected)
            continue;
        SelectedSlotConfig cfg;
        cfg.planIndex = i;
        if (!filterKeys) {
            cfg.runSchema = true;
            cfg.runData = (obj.kind == MigrationObjectKind::Table && obj.migrateData);
            if (obj.kind == MigrationObjectKind::Table) {
                for (int s = 0; s < obj.subObjects.size(); ++s) {
                    if (obj.subObjects[s].selected)
                        cfg.subIndices.push_back(s);
                }
            }
        } else {
            const bool directHit = filterKeys->contains(obj.objectKey);
            const QString dataKey = makeTableDataKey(obj.schema, obj.name);
            const bool dataHit = (obj.kind == MigrationObjectKind::Table && filterKeys->contains(dataKey));
            QVector<int> matchingSubs;
            if (obj.kind == MigrationObjectKind::Table) {
                for (int s = 0; s < obj.subObjects.size(); ++s) {
                    if (directHit || filterKeys->contains(obj.subObjects[s].objectKey)) {
                        if (obj.subObjects[s].selected || filterKeys->contains(obj.subObjects[s].objectKey))
                            matchingSubs.push_back(s);
                    }
                }
            }
            if (!directHit && !dataHit && matchingSubs.isEmpty())
                continue;
            cfg.runSchema = directHit;
            cfg.runData = (obj.kind == MigrationObjectKind::Table) &&
                          (dataHit || (directHit && obj.migrateData));
            cfg.subIndices = std::move(matchingSubs);
        }

        if (cfg.runSchema) {
            ++prog.totalObjects;
            if (obj.kind == MigrationObjectKind::Table) {
                ++prog.totalTables;
            } else if (obj.kind == MigrationObjectKind::View || obj.kind == MigrationObjectKind::MaterializedView) {
                ++prog.totalViews;
            } else if (obj.kind == MigrationObjectKind::Function || obj.kind == MigrationObjectKind::Procedure ||
                       obj.kind == MigrationObjectKind::Package) {
                ++prog.totalRoutines;
            } else {
                ++prog.totalOther;
            }
        }
        if (cfg.runData) {
            ++prog.totalObjects;
            prog.estimatedTotalRows += qMax<qint64>(0, obj.rowCount);
        }
        prog.totalObjects += cfg.subIndices.size();
        prog.totalOther += cfg.subIndices.size();
        slotConfigs.push_back(std::move(cfg));
    }

    QVector<int> stage1Slots;
    QVector<int> stage2TableSlots;
    QVector<int> stage3DataSlots;
    QVector<int> stage5ViewSlots;
    QVector<int> stage6RoutineSlots;
    QVector<int> stage7TriggerLinkSlots;

    struct Stage4SubTask {
        int slot = -1;
        int subPlanIndex = -1;
        int subResultIndex = -1;
    };
    QVector<Stage4SubTask> stage4SubTasks;

    QVector<MigrationObjectResult> objectResults(slotConfigs.size());
    QVector<MigrationObjectResult> dataResults(slotConfigs.size());
    QVector<bool> hasDataResult(slotConfigs.size(), false);
    QVector<MigrationObjectResult> subResults;

    QVector<bool> slotSchemaDone(slotConfigs.size(), false);
    QVector<bool> tableFailedInStage2(slotConfigs.size(), false);
    QVector<bool> tableSkippedInStage2(slotConfigs.size(), false);
    QVector<QString> slotEffectiveTargetNames(slotConfigs.size());
    QSet<QString> stage2CreatedTableKeys;

    const Qt::CaseSensitivity matchCs = plan.caseSensitiveMatching ? Qt::CaseSensitive : Qt::CaseInsensitive;
    const ConnectionProfile scopedDst = scopedProfileForSchema(target, plan.targetSchema);
    const QString effTargetSchema = effectiveSchemaName(target, plan.targetSchema);

    auto tableStage2Ddl = [&](const MigrationObjectPlan &obj, const TableSplitDdl &split) -> QString {
        if (!obj.manuallyEdited && !split.baseTableSql.trimmed().isEmpty())
            return composeStage2TableDdl(split);
        return obj.activeTargetDdl();
    };

    for (int slot = 0; slot < slotConfigs.size(); ++slot) {
        const auto &cfg = slotConfigs[slot];
        MigrationObjectPlan &obj = plan.objects[cfg.planIndex];
        QString effectiveTargetName = obj.targetName.trimmed().isEmpty() ? obj.name : obj.targetName.trimmed();
        if (plan.objectConflict == ObjectConflictPolicy::Rename &&
            effectiveTargetName.compare(obj.name, matchCs) == 0) {
            effectiveTargetName = transformIdentifierCase(obj.name, plan.identifierCasePolicy, target.driver) +
                                  QStringLiteral("_migrated");
            obj.targetName = effectiveTargetName;
        }
        slotEffectiveTargetNames[slot] = effectiveTargetName;

        MigrationObjectResult &res = objectResults[slot];
        res.objectKey = obj.objectKey;
        res.schema = obj.schema;
        res.objectName = obj.name;
        res.targetName = effectiveTargetName;
        res.kind = obj.kind;
        res.stageOrder = migrationStageOrder(obj.kind);
        res.semanticAudit = obj.semanticAudit;
        if (obj.kind == MigrationObjectKind::View || obj.kind == MigrationObjectKind::MaterializedView)
            res.semanticAudit = assessViewSemantics(obj.sourceDdl, source.driver, target.driver);
        res.status = QStringLiteral("pending");
        res.sourceRows = obj.rowCount;
        res.sourceDdl = obj.sourceDdl;
        res.targetDdl = (obj.kind == MigrationObjectKind::Table)
                            ? tableStage2Ddl(obj, obj.splitDdl)
                            : obj.activeTargetDdl();
        if (cfg.runSchema)
            report.sourceTotalBytes += qMax<qint64>(0, obj.sizeBytes);

        if (obj.kind == MigrationObjectKind::Sequence || obj.kind == MigrationObjectKind::Type) {
            if (cfg.runSchema)
                stage1Slots.push_back(slot);
        } else if (obj.kind == MigrationObjectKind::Table) {
            if (cfg.runSchema)
                stage2TableSlots.push_back(slot);
            if (cfg.runData) {
                hasDataResult[slot] = true;
                MigrationObjectResult &dRes = dataResults[slot];
                dRes.objectKey = makeTableDataKey(obj.schema, obj.name);
                dRes.parentObjectKey = obj.objectKey;
                dRes.schema = obj.schema;
                dRes.objectName = quesail::trText(QStringLiteral("%1 [数据]")).arg(obj.name);
                dRes.targetName = quesail::trText(QStringLiteral("%1 [数据]")).arg(effectiveTargetName);
                dRes.kind = MigrationObjectKind::TableData;
                dRes.stageOrder = static_cast<int>(MigrationStage::TableData);
                dRes.status = QStringLiteral("pending");
                dRes.sourceRows = obj.rowCount;
                dRes.sourceDdl = obj.previewSelectSql;
                dRes.targetDdl = obj.previewInsertSql;
                stage3DataSlots.push_back(slot);
            }
            if (!cfg.subIndices.isEmpty()) {
                for (int subPlanIdx : cfg.subIndices) {
                    const TableSubObjectPlan &sub = obj.subObjects[subPlanIdx];
                    const int resIdx = subResults.size();
                    MigrationObjectResult sRes;
                    sRes.objectKey = sub.objectKey;
                    sRes.parentObjectKey = obj.objectKey;
                    sRes.schema = obj.schema;
                    sRes.objectName = obj.name + QLatin1Char('.') + sub.name;
                    sRes.targetName = effectiveTargetName + QLatin1Char('.') +
                                      (sub.targetName.isEmpty() ? sub.name : sub.targetName);
                    sRes.kind = sub.kind;
                    sRes.stageOrder = static_cast<int>(MigrationStage::ForeignKeysAndIndexes);
                    sRes.status = QStringLiteral("pending");
                    sRes.semanticAudit = sub.semanticAudit;
                    sRes.disposition = sub.disposition;
                    sRes.storageTypeLabel = sub.storageTypeLabel;
                    sRes.incompatibilityCategory = sub.incompatibilityCategory;
                    sRes.incompatibilityReason = sub.incompatibilityReason;
                    sRes.migrationImpact = sub.migrationImpact;
                    sRes.migrationRecommendation = sub.migrationRecommendation;
                    sRes.sourceDdl = sub.sourceDdl;
                    sRes.targetDdl = sub.activeTargetDdl();
                    subResults.push_back(std::move(sRes));
                    stage4SubTasks.push_back({slot, subPlanIdx, resIdx});
                }
            }
        } else if (obj.kind == MigrationObjectKind::View || obj.kind == MigrationObjectKind::MaterializedView) {
            if (cfg.runSchema)
                stage5ViewSlots.push_back(slot);
        } else if (obj.kind == MigrationObjectKind::Function || obj.kind == MigrationObjectKind::Procedure ||
                   obj.kind == MigrationObjectKind::Package) {
            if (cfg.runSchema)
                stage6RoutineSlots.push_back(slot);
        } else {
            if (cfg.runSchema)
                stage7TriggerLinkSlots.push_back(slot);
        }
    }

    // Order Stage 4 sub-tasks: Unique Index -> Normal Index -> Constraint -> Foreign Key
    std::stable_sort(stage4SubTasks.begin(), stage4SubTasks.end(),
                     [&](const Stage4SubTask &a, const Stage4SubTask &b) {
                         const auto &subA = plan.objects[slotConfigs[a.slot].planIndex].subObjects[a.subPlanIndex];
                         const auto &subB = plan.objects[slotConfigs[b.slot].planIndex].subObjects[b.subPlanIndex];
                         auto rankSub = [](const TableSubObjectPlan &s) {
                             if (s.kind == MigrationObjectKind::Index)
                                 return s.unique ? 0 : 1;
                             if (s.kind == MigrationObjectKind::Constraint)
                                 return 2;
                             return 3;
                         };
                         return rankSub(subA) < rankSub(subB);
                     });

    prog.s4Total = stage1Slots.size() + stage2TableSlots.size() + stage5ViewSlots.size() +
                   stage6RoutineSlots.size() + stage7TriggerLinkSlots.size();
    prog.s5TablesTotal = stage3DataSlots.size();
    prog.s6Total = stage4SubTasks.size();

    const int boundedBatch = qBound(1, options.batchSize, 5000);
    QElapsedTimer throttleTimer;
    throttleTimer.start();
    qint64 throttledRows = 0;
    qint64 throttledBytes = 0;
    QMutex stateMutex;
    std::atomic_int activeWorkers{0};

    std::unique_ptr<Database> dstDbHandle;
    QHash<QString, std::shared_ptr<Database>> srcDbBySchema;
    std::atomic<bool> sourceVersionCaptured{!report.sourceVersion.isEmpty()};

    auto getSourceDb = [&](const QString &schemaName) -> Database & {
        const QString eff = effectiveSchemaName(source, schemaName);
        auto it = srcDbBySchema.find(eff);
        if (it != srcDbBySchema.end())
            return *it.value();
        const ConnectionProfile scopedSrc = scopedProfileForSchema(source, eff);
        std::shared_ptr<Database> db(connectDatabase(scopedSrc).release());
        if (!sourceVersionCaptured.load()) {
            const QString v = db->serverVersion().trimmed();
            if (!v.isEmpty()) {
                QMutexLocker lock(&stateMutex);
                if (report.sourceVersion.isEmpty())
                    report.sourceVersion = v;
                sourceVersionCaptured.store(true);
            }
        }
        auto *ptr = db.get();
        srcDbBySchema.insert(eff, std::move(db));
        return *ptr;
    };

    bool sqliteRestoreFk = false;
    bool abortedFatal = false;
    bool s7Done = false;

    auto updateWeightedProgressLocked = [&]() {
        prog.activeThreads = activeWorkers.load();
        prog.migratedRows = report.totalMigratedRows;
        prog.errorCount = report.errors.size();
        prog.elapsedMs = totalTimer.elapsed();
        const double sec = qMax(0.001, static_cast<double>(prog.elapsedMs) / 1000.0);
        prog.rowsPerSecond = static_cast<double>(report.totalMigratedRows) / sec;
        prog.mbPerSecond = (static_cast<double>(throttledBytes) / (1024.0 * 1024.0)) / sec;

        if (prog.totalObjects <= 0) {
            prog.overallWeightedPercent = 100;
        } else if (prog.s5TablesTotal == 0) {
            prog.overallWeightedPercent = qBound(0, prog.completedObjects * 100 / prog.totalObjects, 100);
        } else {
            const int s4W = prog.s4Total > 0 ? 20 : 0;
            const int s5W = 65;
            const int s6W = (prog.s6Total > 0) ? 10 : 0;
            const int s7W = 100 - s4W - s5W - s6W;
            const double s4Frac = prog.s4Total > 0 ? qMin(1.0, static_cast<double>(prog.s4Done) / prog.s4Total) : 1.0;
            const double tblFrac = prog.s5TablesTotal > 0
                                       ? qMin(1.0, static_cast<double>(prog.s5TablesDone) / prog.s5TablesTotal)
                                       : 1.0;
            const double rowFrac = prog.estimatedTotalRows > 0
                                       ? qMin(1.0, static_cast<double>(prog.migratedRows) / prog.estimatedTotalRows)
                                       : tblFrac;
            const double s5Frac = prog.estimatedTotalRows > 0 ? (0.8 * rowFrac + 0.2 * tblFrac) : tblFrac;
            const double s6Frac = (s6W > 0 && prog.s6Total > 0)
                                      ? qMin(1.0, static_cast<double>(prog.s6Done) / prog.s6Total)
                                      : 0.0;
            const double s7Frac = s7Done ? 1.0 : 0.0;
            prog.overallWeightedPercent = qBound(
                0,
                static_cast<int>(std::lround(s4W * s4Frac + s5W * s5Frac + s6W * s6Frac + s7W * s7Frac)),
                100);
        }

        if (prog.overallWeightedPercent >= 100) {
            prog.estimatedRemainingSeconds = 0;
        } else if (prog.overallWeightedPercent > 0) {
            prog.estimatedRemainingSeconds = qMax<qint64>(
                0, (prog.elapsedMs * (100 - prog.overallWeightedPercent)) / (prog.overallWeightedPercent * 1000));
        } else {
            prog.estimatedRemainingSeconds = -1;
        }
    };

    auto emitProgressLocked = [&](const QString &currentObj, const QString &logLine) {
        updateWeightedProgressLocked();
        if (!progress)
            return;
        prog.currentObject = currentObj;
        prog.logLine = logLine;
        prog.hasObjectUpdate = false;
        prog.objectUpdate = MigrationObjectResult{};
        progress(prog);
    };

    auto emitObjectStatusLocked = [&](const MigrationObjectResult &objRes, const QString &logLine) {
        updateWeightedProgressLocked();
        if (!progress)
            return;
        prog.currentObject = objRes.objectKey;
        prog.logLine = logLine;
        prog.hasObjectUpdate = true;
        prog.objectUpdate = objRes;
        progress(prog);
        prog.hasObjectUpdate = false;
        prog.objectUpdate = MigrationObjectResult{};
    };

    auto incrementKindCompletedLocked = [&](MigrationObjectKind kind) {
        ++prog.completedObjects;
        if (kind == MigrationObjectKind::Table || kind == MigrationObjectKind::TableData)
            ++prog.completedTables;
        else if (kind == MigrationObjectKind::View || kind == MigrationObjectKind::MaterializedView)
            ++prog.completedViews;
        else if (kind == MigrationObjectKind::Function || kind == MigrationObjectKind::Procedure ||
                 kind == MigrationObjectKind::Package)
            ++prog.completedRoutines;
        else
            ++prog.completedOther;
    };

    QElapsedTimer schemaStageTimer;
    schemaStageTimer.start();
    qint64 stage3ElapsedMs = 0;
    qint64 stage4ElapsedMs = 0;
    std::atomic<qint64> migratedPayloadBytes{0};

    try {
        auto dstConn = openScopedTargetDatabase(target, plan.targetSchema, cancel);
        dstDbHandle = std::move(dstConn.db);
        Database &dstDb = *dstDbHandle;
        if (!dstConn.schemaSwitchWarning.isEmpty()) { QMutexLocker lock(&stateMutex); emitProgressLocked({}, QStringLiteral("[WARN] ") + dstConn.schemaSwitchWarning); }
        if (report.targetVersion.isEmpty()) report.targetVersion = dstDb.serverVersion().trimmed();

        if ((plan.objectConflict == ObjectConflictPolicy::Overwrite || options.splitTableConstraints) &&
            isSqliteFamily(target.driver)) {
            try {
                const auto fk = dstDb.execute(QStringLiteral("PRAGMA foreign_keys"), {1, 4096, 1024}, cancel);
                if (fk.error.isEmpty() && !fk.rows.isEmpty() && fk.rows.front().value(0).toInt() != 0) {
                    sqliteRestoreFk = true;
                    dstDb.execute(QStringLiteral("PRAGMA foreign_keys=OFF"), {}, cancel);
                }
            } catch (const std::exception &) {
            }
        }

        auto isSlotSchemaInCheckpoint = [&](int slot) -> bool {
            const MigrationObjectPlan &obj = plan.objects[slotConfigs[slot].planIndex];
            return (checkpoint && checkpoint->completedObjects.contains(obj.objectKey)) ||
                   (skipSchemaKeys && skipSchemaKeys->contains(obj.objectKey));
        };

        const bool effectiveTargetExistsCs = plan.caseSensitiveMatching || planHasCaseCollidingObjects(plan);
        auto safeTargetExists = [&](MigrationObjectKind kind, const QString &name) -> bool {
            try { return targetObjectExists(dstDb, scopedDst, kind, plan.targetSchema, name, cancel, effectiveTargetExistsCs); }
            catch (const std::exception &) { if (cancel && cancel->load()) throw; return false; }
        };

        auto safeDropObject = [&](MigrationObjectKind kind, const QString &name) {
            const QString dropSql = buildDropObjectSql(scopedDst, kind, plan.targetSchema, name);
            if (dropSql.isEmpty())
                return;
            try {
                const QueryResult dropRes = dstDb.executeDefinition(dropSql, {}, cancel);
                if (dropRes.cancelled || isCancelled())
                    report.cancelled = true;
            } catch (const std::exception &) {
                if (cancel && cancel->load())
                    report.cancelled = true;
            }
        };

        // Pre-drop Overwrite targets in reverse dependency order:
        // Stage 7 -> Stage 6 -> Stage 5 -> Stage 2 reverse -> Stage 1 reverse
        if (plan.objectConflict == ObjectConflictPolicy::Overwrite) {
            QVector<int> dropOrder;
            for (int i = stage7TriggerLinkSlots.size() - 1; i >= 0; --i)
                dropOrder.push_back(stage7TriggerLinkSlots[i]);
            for (int i = stage6RoutineSlots.size() - 1; i >= 0; --i)
                dropOrder.push_back(stage6RoutineSlots[i]);
            for (int i = stage5ViewSlots.size() - 1; i >= 0; --i)
                dropOrder.push_back(stage5ViewSlots[i]);
            for (int i = stage2TableSlots.size() - 1; i >= 0; --i)
                dropOrder.push_back(stage2TableSlots[i]);
            for (int i = stage1Slots.size() - 1; i >= 0; --i)
                dropOrder.push_back(stage1Slots[i]);

            for (int slot : dropOrder) {
                if (isCancelled()) {
                    report.cancelled = true;
                    break;
                }
                if (isPaused()) {
                    report.paused = true;
                    persistCheckpoint();
                    break;
                }
                if (isSlotSchemaInCheckpoint(slot))
                    continue;
                const MigrationObjectPlan &obj = plan.objects[slotConfigs[slot].planIndex];
                if (source.driver != target.driver &&
                    (obj.conversionStatus == DdlConversionStatus::ManualRequired ||
                     obj.conversionStatus == DdlConversionStatus::Skippable ||
                     obj.conversionStatus == DdlConversionStatus::Degradable) &&
                    !obj.manuallyEdited)
                    continue;
                const QString &effectiveTargetName = slotEffectiveTargetNames[slot];
                if (safeTargetExists(obj.kind, effectiveTargetName)) {
                    safeDropObject(obj.kind, effectiveTargetName);
                    if (report.cancelled)
                        break;
                }
            }
        }

        auto runSchemaStage = [&](const QVector<int> &stageSlots, MigrationStage stage) {
            if (stageSlots.isEmpty() || report.cancelled || report.paused || abortedFatal)
                return;
            const QString stageTitle = migrationStageLabel(stage);
            {
                QMutexLocker lock(&stateMutex);
                prog.currentStep = stageTitle;
                emitProgressLocked({}, quesail::trText(QStringLiteral("开始 %1（共 %2 个对象）")).arg(stageTitle).arg(stageSlots.size()));
            }

            for (int slot : stageSlots) {
                if (report.cancelled || report.paused || abortedFatal)
                    break;
                if (isCancelled()) {
                    report.cancelled = true;
                    break;
                }
                if (isPaused()) {
                    report.paused = true;
                    persistCheckpoint();
                    break;
                }

                MigrationObjectPlan &obj = plan.objects[slotConfigs[slot].planIndex];
                MigrationObjectResult &objRes = objectResults[slot];
                QString &effectiveTargetName = slotEffectiveTargetNames[slot];
                QElapsedTimer objTimer;
                objTimer.start();

                const bool schemaAlreadyInCheckpoint = isSlotSchemaInCheckpoint(slot);
                if (schemaAlreadyInCheckpoint) {
                    objRes.status = QStringLiteral("success");
                    objRes.schemaApplied = true;
                    if (checkpoint && checkpoint->tables.contains(obj.objectKey))
                        objRes.migratedRows = checkpoint->tables.value(obj.objectKey).migratedRows;
                    objRes.elapsedMs = objTimer.elapsed();
                    slotSchemaDone[slot] = true;
                    {
                        QMutexLocker lock(&stateMutex);
                        ++prog.s4Done;
                        incrementKindCompletedLocked(obj.kind);
                        emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("断点续传跳过已建结构 %1")).arg(obj.name));
                    }
                    continue;
                }

                {
                    QMutexLocker lock(&stateMutex);
                    objRes.status = QStringLiteral("running");
                    emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("[%1] 正在创建 %2 %3"))
                                                       .arg(migrationStageShortLabel(stage), migrationObjectKindLabel(obj.kind), obj.name));
                }

                if ((obj.conversionStatus == DdlConversionStatus::Skippable ||
                     obj.conversionStatus == DdlConversionStatus::Degradable) &&
                    !obj.manuallyEdited) {
                    const QString category = obj.incompatibilityCategory.trimmed().isEmpty()
                                                 ? QStringLiteral("物理存储能力不兼容")
                                                 : obj.incompatibilityCategory.trimmed();
                    const QString typeText = obj.storageTypeLabel.trimmed().isEmpty()
                                                 ? migrationObjectKindLabel(obj.kind)
                                                 : obj.storageTypeLabel.trimmed();
                    const QString reasonText = obj.incompatibilityReason.trimmed().isEmpty()
                                                   ? (obj.conversionNotes.isEmpty()
                                                          ? QStringLiteral("目标数据库缺少等价能力。")
                                                          : obj.conversionNotes.join(QStringLiteral("；")))
                                                   : obj.incompatibilityReason.trimmed();
                    const QString impactText = obj.migrationImpact.trimmed().isEmpty()
                                                   ? QStringLiteral("不影响表结构及数据完整性。")
                                                   : obj.migrationImpact.trimmed();
                    const QString recText = obj.migrationRecommendation.trimmed().isEmpty()
                                                ? QStringLiteral("迁移完成后根据实际查询负载优化。")
                                                : obj.migrationRecommendation.trimmed();
                    objRes.status = QStringLiteral("skipped");
                    objRes.disposition = obj.disposition;
                    objRes.storageTypeLabel = typeText;
                    objRes.incompatibilityCategory = category;
                    objRes.incompatibilityReason = reasonText;
                    objRes.migrationImpact = impactText;
                    objRes.migrationRecommendation = recText;
                    objRes.errorSummary = quesail::trText(QStringLiteral("已跳过 · %1\n对象：%2\n类型：%3\n原因：%4\n影响：%5\n建议：%6"))
                                              .arg(category, obj.name, typeText, reasonText, impactText, recText);
                    objRes.elapsedMs = objTimer.elapsed();
                    {
                        QMutexLocker lock(&stateMutex);
                        ++prog.s4Done;
                        emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("[WARN] 已跳过 %1 · %2：%3"))
                                                           .arg(obj.name, category, reasonText));
                    }
                    continue;
                }

                if (options.prepareObjectBeforeExecute &&
                    obj.conversionStatus == DdlConversionStatus::ManualRequired && !obj.manuallyEdited &&
                    !obj.aiPreConverted && obj.disposition != ConversionDisposition::Skippable &&
                    obj.allowAiSuggestion) {
                    {
                        QMutexLocker lock(&stateMutex);
                        emitObjectStatusLocked(objRes,
                                               quesail::trText(QStringLiteral("等待并行 AI 等价转换完成：%1")).arg(obj.name));
                    }
                    options.prepareObjectBeforeExecute(obj);
                    if (isCancelled()) {
                        report.cancelled = true;
                        break;
                    }
                }

                if (source.driver != target.driver &&
                    obj.conversionStatus == DdlConversionStatus::ManualRequired && !obj.manuallyEdited) {
                    const QString message = quesail::trText(QStringLiteral("目标 DDL 需人工调整：%1"))
                                                .arg(obj.conversionNotes.join(QStringLiteral("；")));
                    MigrationErrorRecord error;
                    error.stepId = QStringLiteral("S4");
                    error.objectKey = obj.objectKey;
                    error.schema = obj.schema;
                    error.objectName = obj.name;
                    error.kind = obj.kind;
                    error.phase = phaseForStatement(obj.kind, obj.activeTargetDdl());
                    error.category = MigrationErrorCategory::Syntax;
                    error.failedSql = obj.activeTargetDdl();
                    error.rawMessage = message;
                    error.suggestedAction = suggestedActionForError(error.category, message);
                    error.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                    {
                        QMutexLocker lock(&stateMutex);
                        report.errors.push_back(std::move(error));
                        objRes.status = QStringLiteral("failed");
                        objRes.errorSummary = message;
                        objRes.elapsedMs = objTimer.elapsed();
                        slotSchemaDone[slot] = true;
                        if (obj.kind == MigrationObjectKind::Table)
                            tableFailedInStage2[slot] = true;
                        ++prog.s4Done;
                        emitObjectStatusLocked(objRes, message);
                        abortedFatal = !options.continueOnError;
                    }
                    continue;
                }

                const bool existsOnTarget = safeTargetExists(obj.kind, effectiveTargetName);
                if (existsOnTarget) {
                    if (plan.objectConflict == ObjectConflictPolicy::Skip) {
                        objRes.status = QStringLiteral("skipped");
                        objRes.elapsedMs = objTimer.elapsed();
                        slotSchemaDone[slot] = true;
                        if (obj.kind == MigrationObjectKind::Table)
                            tableSkippedInStage2[slot] = true;
                        {
                            QMutexLocker lock(&stateMutex);
                            ++prog.s4Done;
                            incrementKindCompletedLocked(obj.kind);
                            emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("已跳过目标已存在对象 %1")).arg(effectiveTargetName));
                        }
                        continue;
                    } else if (plan.objectConflict == ObjectConflictPolicy::Overwrite) {
                        safeDropObject(obj.kind, effectiveTargetName);
                        if (report.cancelled)
                            break;
                    } else if (plan.objectConflict == ObjectConflictPolicy::Rename) {
                        int suffixNum = 2;
                        QString candidate = effectiveTargetName;
                        const QString baseTarget = transformIdentifierCase(obj.name, plan.identifierCasePolicy, target.driver);
                        while (safeTargetExists(obj.kind, candidate) && suffixNum < 100) {
                            candidate = baseTarget + QStringLiteral("_migrated_%1").arg(suffixNum++);
                        }
                        effectiveTargetName = candidate;
                        obj.targetName = effectiveTargetName;
                        objRes.targetName = effectiveTargetName;
                        if (obj.kind == MigrationObjectKind::Table) {
                            obj.tablePlan.targetTable.object = obj.tablePlan.targetTable.name = effectiveTargetName;
                            obj.tablePlan.targetDefinition.node.object = obj.tablePlan.targetDefinition.node.name = effectiveTargetName;
                        }
                    }
                }

                const bool mappingsSynced = (obj.kind == MigrationObjectKind::Table)
                                                ? syncTableDefinitionFromMappings(obj, target.driver)
                                                : false;
                if (mappingsSynced && !obj.manuallyEdited && !obj.tablePlan.targetDefinition.columns.isEmpty()) {
                    TableDefinition syncedDef = obj.tablePlan.targetDefinition;
                    syncedDef.node.kind = QStringLiteral("table");
                    syncedDef.node.object = syncedDef.node.name = effectiveTargetName;
                    if (isMySqlFamily(target.driver) || isAnalyticalMySql(target.driver)) {
                        syncedDef.node.database = effTargetSchema;
                        syncedDef.node.schema.clear();
                    } else {
                        syncedDef.node.database = scopedDst.database;
                        syncedDef.node.schema = effTargetSchema;
                    }
                    obj.tablePlan.targetDefinition.node = syncedDef.node;
                    obj.tablePlan.targetTable = syncedDef.node;
                    try {
                        obj.tablePlan.createTableDdl = createTableSql(scopedDst, syncedDef);
                    } catch (const std::exception &) {
                    }
                    obj.splitDdl = buildSplitTableDdl(scopedDst, syncedDef);
                    const QStringList objSrcQuals = collectSourceQualifiers(
                        source, plan.sourceSchemas, effectiveSchemaName(source, obj.schema));
                    rewriteSplitDdlQualifiers(obj.splitDdl, objSrcQuals, effTargetSchema,
                                              source.driver, target.driver, plan.caseSensitiveMatching);
                    populateTableSubObjects(source, target, obj, objSrcQuals, effTargetSchema,
                                            plan.caseSensitiveMatching, nullptr);
                    const QString stage2Ddl = composeStage2TableDdl(obj.splitDdl);
                    if (!stage2Ddl.isEmpty())
                        obj.convertedDdl = stage2Ddl;
                    else if (!obj.tablePlan.createTableDdl.trimmed().isEmpty())
                        obj.convertedDdl = obj.tablePlan.createTableDdl.trimmed();
                }

                QStringList stmts;
                QString executedTargetDdl;
                if (obj.kind == MigrationObjectKind::Table && !obj.manuallyEdited) {
                    TableSplitDdl splitToRun = obj.splitDdl;
                    if ((splitToRun.baseTableSql.trimmed().isEmpty() || effectiveTargetName != obj.name) &&
                        !obj.tablePlan.targetDefinition.columns.isEmpty()) {
                        TableDefinition renamedDef = obj.tablePlan.targetDefinition;
                        renamedDef.node.kind = QStringLiteral("table");
                        renamedDef.node.object = renamedDef.node.name = effectiveTargetName;
                        if (isMySqlFamily(target.driver) || isAnalyticalMySql(target.driver)) {
                            renamedDef.node.database = effTargetSchema;
                            renamedDef.node.schema.clear();
                        } else {
                            renamedDef.node.database = scopedDst.database;
                            renamedDef.node.schema = effTargetSchema;
                        }
                        splitToRun = buildSplitTableDdl(scopedDst, renamedDef);
                        obj.splitDdl = splitToRun;
                    }
                    executedTargetDdl = tableStage2Ddl(obj, splitToRun);
                    if (!splitToRun.baseTableSql.trimmed().isEmpty())
                        stmts.append(splitExecutableStatementsImpl(splitToRun.baseTableSql, obj.kind, target.driver));
                    if (!splitToRun.primaryKeySql.trimmed().isEmpty())
                        stmts.append(splitExecutableStatementsImpl(splitToRun.primaryKeySql, obj.kind, target.driver));
                }

                if (stmts.isEmpty()) {
                    QString ddl = obj.activeTargetDdl();
                    if (effectiveTargetName != obj.name) {
                        if (obj.kind == MigrationObjectKind::Table && !obj.tablePlan.targetDefinition.columns.isEmpty()) {
                            TableDefinition renamedDef = obj.tablePlan.targetDefinition;
                            renamedDef.node.object = renamedDef.node.name = effectiveTargetName;
                            if (isMySqlFamily(target.driver) || isAnalyticalMySql(target.driver)) {
                                renamedDef.node.database = effTargetSchema;
                                renamedDef.node.schema.clear();
                            } else {
                                renamedDef.node.schema = effTargetSchema;
                            }
                            const QString stage2Ddl = composeStage2TableDdl(buildSplitTableDdl(scopedDst, renamedDef));
                            if (!stage2Ddl.isEmpty()) {
                                ddl = stage2Ddl;
                            } else {
                                try {
                                    ddl = createTableSql(scopedDst, renamedDef);
                                } catch (const std::exception &) {
                                    ddl = rewriteObjectNameInDdl(ddl, obj.kind, obj.name, effectiveTargetName, target.driver);
                                }
                            }
                        } else {
                            ddl = rewriteObjectNameInDdl(ddl, obj.kind, obj.name, effectiveTargetName, target.driver);
                        }
                    }
                    executedTargetDdl = ddl;
                    stmts = splitExecutableStatementsImpl(ddl, obj.kind, target.driver);
                }
                objRes.targetDdl = executedTargetDdl;

                if (stmts.isEmpty()) {
                    const QString msg = quesail::trText(QStringLiteral("目标 DDL 为空，无法创建 %1")).arg(obj.name);
                    {
                        QMutexLocker lock(&stateMutex);
                        MigrationErrorRecord err;
                        err.stepId = QStringLiteral("S4");
                        err.objectKey = obj.objectKey;
                        err.schema = obj.schema;
                        err.objectName = obj.name;
                        err.kind = obj.kind;
                        err.phase = (obj.kind == MigrationObjectKind::Function || obj.kind == MigrationObjectKind::Procedure ||
                                     obj.kind == MigrationObjectKind::Package || obj.kind == MigrationObjectKind::Trigger)
                                        ? MigrationPhase::RoutineCompile
                                        : MigrationPhase::SchemaCreate;
                        err.category = MigrationErrorCategory::Syntax;
                        err.rawMessage = msg;
                        err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                        err.retryCount = prevRetryCounts ? prevRetryCounts->value(obj.objectKey, 0) + 1 : 0;
                        err.suggestedAction = suggestedActionForError(err.category, msg);
                        report.errors.push_back(std::move(err));

                        objRes.status = QStringLiteral("failed");
                        objRes.errorSummary = msg;
                        objRes.elapsedMs = objTimer.elapsed();
                        slotSchemaDone[slot] = true;
                        if (obj.kind == MigrationObjectKind::Table)
                            tableFailedInStage2[slot] = true;
                        ++prog.s4Done;
                        emitObjectStatusLocked(objRes, msg);
                    }
                    if (!options.continueOnError) {
                        abortedFatal = true;
                        break;
                    }
                    continue;
                }

                bool ddlFailed = false;
                for (const QString &stmt : stmts) {
                    if (isCancelled()) {
                        report.cancelled = true;
                        ddlFailed = true;
                        break;
                    }
                    QueryResult execRes;
                    try {
                        execRes = dstDb.executeDefinition(stmt, {}, cancel);
                    } catch (const std::exception &e) {
                        execRes.error = QString::fromUtf8(e.what());
                    }
                    if (execRes.cancelled || isCancelled()) {
                        report.cancelled = true;
                        ddlFailed = true;
                        break;
                    }
                    if (!execRes.error.isEmpty()) {
                        QMutexLocker lock(&stateMutex);
                        MigrationErrorRecord err;
                        err.stepId = QStringLiteral("S4");
                        err.objectKey = obj.objectKey;
                        err.schema = obj.schema;
                        err.objectName = obj.name;
                        err.kind = obj.kind;
                        err.phase = phaseForStatement(obj.kind, stmt);
                        err.failedSql = stmt;
                        err.errorCode = extractMigrationErrorCode(execRes.error);
                        err.category = classifyMigrationError(execRes.error);
                        err.rawMessage = execRes.error;
                        err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                        err.retryCount = prevRetryCounts ? prevRetryCounts->value(obj.objectKey, 0) + 1 : 0;
                        err.suggestedAction = suggestedActionForError(err.category, execRes.error);
                        report.errors.push_back(std::move(err));

                        objRes.status = QStringLiteral("failed");
                        objRes.errorSummary = execRes.error;
                        ddlFailed = true;
                        break;
                    }
                }

                if (report.cancelled)
                    break;
                if (ddlFailed) {
                    {
                        QMutexLocker lock(&stateMutex);
                        objRes.elapsedMs = objTimer.elapsed();
                        slotSchemaDone[slot] = true;
                        if (obj.kind == MigrationObjectKind::Table)
                            tableFailedInStage2[slot] = true;
                        ++prog.s4Done;
                        persistCheckpoint();
                        emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("[%1] 创建失败 %2: %3"))
                                                           .arg(migrationStageShortLabel(stage), obj.name, objRes.errorSummary));
                    }
                    if (!options.continueOnError) {
                        abortedFatal = true;
                        break;
                    }
                    continue;
                }

                objRes.schemaApplied = true;
                if (obj.kind == MigrationObjectKind::Table)
                    stage2CreatedTableKeys.insert(obj.objectKey);
                if (checkpoint) {
                    checkpoint->completedObjects.insert(obj.objectKey);
                    persistCheckpoint();
                }

                {
                    QMutexLocker lock(&stateMutex);
                    ++prog.s4Done;
                    objRes.status = (obj.conversionStatus == DdlConversionStatus::Warning)
                                        ? QStringLiteral("warning")
                                        : QStringLiteral("success");
                    if (obj.conversionStatus == DdlConversionStatus::Warning &&
                        objRes.errorSummary.trimmed().isEmpty() && !obj.conversionNotes.isEmpty()) {
                        objRes.errorSummary = obj.conversionNotes.join(QStringLiteral("；"));
                    }
                    objRes.elapsedMs = objTimer.elapsed();
                    slotSchemaDone[slot] = true;
                    incrementKindCompletedLocked(obj.kind);
                    emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("[%1] 已完成 %2 %3"))
                                                       .arg(migrationStageShortLabel(stage), migrationObjectKindLabel(obj.kind), obj.name));
                }
            }
        };

        // Stage 1: Sequences & Custom Types
        // Stage 2: Base Tables & Primary Keys
        runSchemaStage(stage1Slots, MigrationStage::SequencesAndTypes);
        runSchemaStage(stage2TableSlots, MigrationStage::TablesAndPrimaryKeys);

        // Disable triggers on target tables before Stage 3 bulk data load.
        if (!report.cancelled && !report.paused && !abortedFatal && options.disableTriggersDuringDataLoad) {
            for (int slot : stage2TableSlots) {
                if (tableFailedInStage2[slot] || tableSkippedInStage2[slot])
                    continue;
                const QStringList disableSqls = buildTriggerToggleSql(
                    target.driver, effTargetSchema, slotEffectiveTargetNames[slot], QString{}, false);
                for (const QString &sql : disableSqls) {
                    try {
                        dstDb.executeDefinition(sql, {}, cancel);
                    } catch (const std::exception &) {
                    }
                }
            }
        }
        report.stepElapsedMs[QStringLiteral("S4")] = schemaStageTimer.elapsed();

        // =========================================================================
        // Stage 3: Table Data Batch Migration (Multi-Threaded)
        // =========================================================================
        QElapsedTimer s5Timer;
        s5Timer.start();

        QVector<int> s5Slots;
        for (int slot : stage3DataSlots) {
            if (tableFailedInStage2[slot] || tableSkippedInStage2[slot]) {
                MigrationObjectResult &dRes = dataResults[slot];
                dRes.status = QStringLiteral("skipped");
                dRes.errorSummary = tableFailedInStage2[slot]
                                        ? QStringLiteral("因基础表创建失败而跳过数据迁移")
                                        : QStringLiteral("因父表已跳过而跳过数据迁移");
                QMutexLocker lock(&stateMutex);
                ++prog.s5TablesDone;
                emitObjectStatusLocked(dRes, dRes.errorSummary);
                continue;
            }
            const MigrationObjectPlan &obj = plan.objects[slotConfigs[slot].planIndex];
            if (checkpoint && checkpoint->dataCompletedTables.contains(obj.objectKey)) {
                MigrationObjectResult &dRes = dataResults[slot];
                dRes.status = QStringLiteral("success");
                dRes.schemaApplied = true;
                if (checkpoint->tables.contains(obj.objectKey))
                    dRes.migratedRows = checkpoint->tables.value(obj.objectKey).migratedRows;
                objectResults[slot].migratedRows = dRes.migratedRows;
                QMutexLocker lock(&stateMutex);
                ++prog.s5TablesDone;
                incrementKindCompletedLocked(MigrationObjectKind::TableData);
                emitObjectStatusLocked(dRes, quesail::trText(QStringLiteral("断点续传跳过已完成数据表 %1")).arg(obj.name));
                continue;
            }
            s5Slots.push_back(slot);
        }

        bool scaleHandled = false;
        if (options.scale.enableScalePipeline && options.maxRowsPerSecond == 0 && options.maxBytesPerSecond == 0 && !s5Slots.isEmpty()) {
            QVector<int> planIdxs; planIdxs.reserve(slotConfigs.size()); for (const auto &sc : slotConfigs) planIdxs.push_back(sc.planIndex);
            ScaleStageExecContext sctx{report.taskId, source, target, effTargetSchema, scopedDst, plan, options, s5Slots, planIdxs, slotEffectiveTargetNames, objectResults, dataResults, checkpoint, report, cancel, pauseFlag.get(), getSourceDb, [](Database &d, const ConnectionProfile &p, const CatalogNode &n, const Cancellation &c, bool load) { return readTableDefinition(d, p, n, c, load); }, [&](int slot, const QString &msg) { QMutexLocker lk(&stateMutex); emitObjectStatusLocked(dataResults[slot], msg); }, [&](int slot, bool ok, bool) { QMutexLocker lk(&stateMutex); if (ok) incrementKindCompletedLocked(MigrationObjectKind::TableData); ++prog.s5TablesDone; emitObjectStatusLocked(dataResults[slot], dataResults[slot].errorSummary); }};
            scaleHandled = dispatchScaleStageIfEligible(sctx, abortedFatal);
        }
        if (!scaleHandled && !report.cancelled && !report.paused && !abortedFatal && !s5Slots.isEmpty()) {
            { QMutexLocker lock(&stateMutex); prog.currentStep = migrationStageLabel(MigrationStage::TableData); emitProgressLocked({}, quesail::trText(QStringLiteral("开始 %1（待迁移 %2 张表）")).arg(migrationStageLabel(MigrationStage::TableData)).arg(s5Slots.size())); }

            const int desiredThreads = qBound(1, options.workerThreads, 16);
            const int effectiveThreads = (isSqliteFamily(target.driver) || target.driver == K::DuckDb)
                                             ? 1
                                             : qMin(desiredThreads, static_cast<int>(s5Slots.size()));

            QVector<QVector<int>> buckets(effectiveThreads);
            if (effectiveThreads == 1) {
                buckets[0] = s5Slots;
            } else {
                QVector<int> sortedSlots = s5Slots;
                std::stable_sort(sortedSlots.begin(), sortedSlots.end(), [&](int a, int b) {
                    const auto &oa = plan.objects[slotConfigs[a].planIndex];
                    const auto &ob = plan.objects[slotConfigs[b].planIndex];
                    const qint64 wa = oa.sizeBytes > 0 ? oa.sizeBytes : qMax<qint64>(1, oa.rowCount);
                    const qint64 wb = ob.sizeBytes > 0 ? ob.sizeBytes : qMax<qint64>(1, ob.rowCount);
                    return wa > wb;
                });
                QVector<qint64> bucketWeights(effectiveThreads, 0);
                for (int slot : sortedSlots) {
                    int bestBucket = 0;
                    for (int b = 1; b < effectiveThreads; ++b) {
                        if (bucketWeights[b] < bucketWeights[bestBucket])
                            bestBucket = b;
                    }
                    buckets[bestBucket].push_back(slot);
                    const auto &o = plan.objects[slotConfigs[slot].planIndex];
                    bucketWeights[bestBucket] += (o.sizeBytes > 0 ? o.sizeBytes : qMax<qint64>(1, o.rowCount));
                }
            }

            std::atomic_bool workerAbort{false};
            std::atomic_bool atomicCancelled{report.cancelled};
            std::atomic_bool atomicPaused{report.paused};

            auto runTableSlot = [&](int slot, Database &workerDstDb,
                                    const std::function<Database &(const QString &)> &workerGetSrcDb) {
                if (isCancelled()) {
                    atomicCancelled.store(true);
                    return;
                }
                if (isPaused()) {
                    atomicPaused.store(true);
                    return;
                }
                if (workerAbort.load())
                    return;

                MigrationObjectPlan &obj = plan.objects[slotConfigs[slot].planIndex];
                MigrationObjectResult &tblRes = objectResults[slot];
                MigrationObjectResult &objRes = dataResults[slot];
                const QString &effectiveTargetName = slotEffectiveTargetNames[slot];
                QElapsedTimer objTimer;
                objTimer.start();

                {
                    QMutexLocker lock(&stateMutex);
                    objRes.status = QStringLiteral("running");
                    emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("[3. 表数据迁移] 正在迁移 %1 数据")).arg(obj.name));
                }

                const ConnectionProfile scopedSrc = scopedProfileForSchema(source, effectiveSchemaName(source, obj.schema));
                Database &srcDb = workerGetSrcDb(obj.schema);

                TableDefinition targetDef = obj.tablePlan.targetDefinition;
                if (targetDef.columns.isEmpty()) {
                    CatalogNode srcNode;
                    srcNode.kind = QStringLiteral("table");
                    srcNode.object = srcNode.name = obj.name;
                    srcNode.schema = effectiveSchemaName(source, obj.schema);
                    srcNode.database = scopedSrc.database;
                    targetDef = readTableDefinition(srcDb, scopedSrc, srcNode, cancel, true);
                }
                targetDef.node.kind = QStringLiteral("table");
                targetDef.node.object = targetDef.node.name = effectiveTargetName;
                if (isMySqlFamily(target.driver) || isAnalyticalMySql(target.driver)) {
                    targetDef.node.database = effTargetSchema;
                    targetDef.node.schema.clear();
                } else {
                    targetDef.node.database = scopedDst.database;
                    targetDef.node.schema = effTargetSchema;
                }
                obj.tablePlan.targetTable = targetDef.node;
                obj.tablePlan.targetDefinition.node = targetDef.node;

                CatalogNode srcTableNode = obj.tablePlan.sourceTable;
                if (srcTableNode.object.isEmpty()) {
                    srcTableNode.kind = QStringLiteral("table");
                    srcTableNode.object = srcTableNode.name = obj.name;
                    srcTableNode.schema = effectiveSchemaName(source, obj.schema);
                    srcTableNode.database = scopedSrc.database;
                }

                const ResolvedTransferColumns resolvedCols = resolveTransferColumns(
                    obj, targetDef, source.driver, target.driver, plan.caseSensitiveMatching);
                const QVector<TableColumn> &transferCols = resolvedCols.transferCols;
                const QStringList &srcQuotedCols = resolvedCols.srcQuotedCols;
                const QStringList &dstQuotedCols = resolvedCols.dstQuotedCols;
                const QVector<int> &pkColIndices = resolvedCols.pkColIndices;
                const QStringList &srcPkQuoted = resolvedCols.srcPkQuoted;

                if (transferCols.isEmpty()) {
                    QMutexLocker lock(&stateMutex);
                    if (checkpoint) {
                        checkpoint->dataCompletedTables.insert(obj.objectKey);
                        persistCheckpoint();
                    }
                    objRes.status = QStringLiteral("success");
                    objRes.schemaApplied = true;
                    objRes.elapsedMs = objTimer.elapsed();
                    ++prog.s5TablesDone;
                    incrementKindCompletedLocked(MigrationObjectKind::TableData);
                    emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("表 %1 无可迁移字段，已跳过数据写入")).arg(obj.name));
                    return;
                }

                TableCheckpoint tblCp;
                bool resumingTable = false;
                {
                    QMutexLocker lock(&stateMutex);
                    if (checkpoint && checkpoint->tables.contains(obj.objectKey)) {
                        tblCp = checkpoint->tables.value(obj.objectKey);
                        if (tblCp.status == QLatin1String("in_progress") || tblCp.status == QLatin1String("paused"))
                            resumingTable = true;
                    }
                }

                if (!resumingTable) {
                    tblCp.schema = obj.schema;
                    tblCp.tableName = obj.name;
                    tblCp.migratedRows = 0;
                    tblCp.lastBatchIndex = 0;
                    tblCp.lastPkValues.clear();
                    tblCp.status = QStringLiteral("in_progress");
                    tblCp.updatedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

                    if (plan.dataConflict == DataConflictPolicy::TruncateAndInsert) {
                        const QString qTarget = tableQualifiedName(scopedDst, targetDef.node);
                        const QueryResult delRes = workerDstDb.execute(((scopedDst.driver == K::ClickHouse || isAnalyticalMySql(scopedDst.driver)) ? QStringLiteral("TRUNCATE TABLE ") : QStringLiteral("DELETE FROM ")) + qTarget, {}, cancel);
                        if (delRes.cancelled || isCancelled()) {
                            atomicCancelled.store(true);
                            return;
                        }
                        if (!delRes.error.isEmpty()) {
                            QMutexLocker lock(&stateMutex);
                            MigrationErrorRecord err;
                            err.stepId = QStringLiteral("S5");
                            err.objectKey = objRes.objectKey;
                            err.schema = obj.schema;
                            err.objectName = objRes.objectName;
                            err.kind = MigrationObjectKind::TableData;
                            err.phase = MigrationPhase::DataInsert;
                            err.failedSql = QStringLiteral("DELETE FROM ") + qTarget;
                            err.errorCode = extractMigrationErrorCode(delRes.error);
                            err.category = classifyMigrationError(delRes.error);
                            err.rawMessage = delRes.error;
                            err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                            err.suggestedAction = suggestedActionForError(err.category, delRes.error);
                            report.errors.push_back(std::move(err));
                            objRes.status = QStringLiteral("failed");
                            objRes.errorSummary = delRes.error;
                            objRes.elapsedMs = objTimer.elapsed();
                            ++prog.s5TablesDone;
                            emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("表 %1 清空目标数据失败: %2")).arg(obj.name, delRes.error));
                            if (!options.continueOnError)
                                workerAbort.store(true);
                            return;
                        }
                    }
                }

                try {
                    const EstimatedRowCount est = (options.scale.rowCountStrategy == MigrationRowCountStrategy::EstimatedFast) ? estimateTableRowCountFast(srcDb, scopedSrc, srcTableNode, obj.whereFilter, cancel) : EstimatedRowCount{};
                    const qint64 exactSrcRows = (est.rows >= 0) ? est.rows : queryTableRowCountSafe(srcDb, scopedSrc, srcTableNode, obj.whereFilter, cancel);
                    objRes.sourceRows = exactSrcRows; tblRes.sourceRows = exactSrcRows;
                } catch (const std::exception &) {
                    if (isCancelled()) {
                        atomicCancelled.store(true);
                        return;
                    }
                }

                QStringList chunkPredicates = buildRecordsetChunkPredicates(obj, source.driver);
                if (chunkPredicates.isEmpty())
                    chunkPredicates.append(QString{});

                const bool useSqliteRowid = pkColIndices.isEmpty() && isSqliteFamily(source.driver) && !targetDef.withoutRowid;
                QStringList selectCols = srcQuotedCols;
                if (useSqliteRowid)
                    selectCols.append(QStringLiteral("_rowid_"));
                const QStringList orderCols = !srcPkQuoted.isEmpty()
                                                  ? srcPkQuoted
                                                  : buildOrderByColumns(resolvedCols.srcOrderDef, source.driver);

                QString lastSql;
                bool tableFailed = false;
                bool localCancelled = false;
                bool localPaused = false;
                int startChunkIdx = 0;
                if (resumingTable && chunkPredicates.size() > 1 && tblCp.lastBatchIndex > 0)
                    startChunkIdx = qBound(0, tblCp.lastBatchIndex, chunkPredicates.size() - 1);

                for (int cIdx = startChunkIdx; cIdx < chunkPredicates.size(); ++cIdx) {
                    qint64 offset = 0;
                    if (resumingTable && chunkPredicates.size() == 1 && pkColIndices.isEmpty() && !useSqliteRowid)
                        offset = tblCp.migratedRows;

                    while (true) {
                        if (isCancelled()) {
                            localCancelled = true;
                            break;
                        }
                        if (isPaused()) {
                            localPaused = true;
                            tblCp.status = QStringLiteral("paused");
                            tblCp.updatedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                            QMutexLocker lock(&stateMutex);
                            if (checkpoint) {
                                checkpoint->tables.insert(obj.objectKey, tblCp);
                                persistCheckpoint();
                            }
                            break;
                        }
                        if (workerAbort.load())
                            break;

                        QStringList whereParts;
                        if (!obj.whereFilter.trimmed().isEmpty())
                            whereParts.append(QStringLiteral("(") + obj.whereFilter.trimmed() + QStringLiteral(")"));
                        if (!chunkPredicates[cIdx].isEmpty())
                            whereParts.append(QStringLiteral("(") + chunkPredicates[cIdx] + QStringLiteral(")"));

                        bool usingKeyset = false;
                        if (!pkColIndices.isEmpty() && tblCp.lastPkValues.size() == pkColIndices.size()) {
                            const QString ks = buildKeysetPredicate(srcPkQuoted, tblCp.lastPkValues, source.driver);
                            if (!ks.isEmpty()) {
                                whereParts.append(ks);
                                usingKeyset = true;
                            }
                        } else if (useSqliteRowid && tblCp.lastPkValues.size() == 1) {
                            whereParts.append(QStringLiteral("_rowid_ > %1").arg(tblCp.lastPkValues.first().toLongLong()));
                            usingKeyset = true;
                        }

                        const qint64 effectiveOffset = usingKeyset ? 0 : offset;
                        const QString selectSql = buildFilteredPagedSelectSql(
                            scopedSrc, srcTableNode, selectCols, orderCols, whereParts, effectiveOffset, boundedBatch);
                        lastSql = selectSql;

                        QueryLimits limits;
                        limits.maxRows = boundedBatch + 1;
                        limits.maxBytes = 32 * 1024 * 1024;
                        limits.maxCellBytes = 1048576;

                        const QueryResult page = srcDb.execute(selectSql, limits, cancel);
                        if (page.cancelled || isCancelled()) {
                            localCancelled = true;
                            break;
                        }
                        if (!page.error.isEmpty()) {
                            QMutexLocker lock(&stateMutex);
                            MigrationErrorRecord err;
                            err.stepId = QStringLiteral("S5");
                            err.objectKey = objRes.objectKey;
                            err.schema = obj.schema;
                            err.objectName = objRes.objectName;
                            err.kind = MigrationObjectKind::TableData;
                            err.phase = MigrationPhase::DataInsert;
                            err.failedSql = selectSql;
                            err.errorCode = extractMigrationErrorCode(page.error);
                            err.category = classifyMigrationError(page.error);
                            err.rawMessage = page.error;
                            err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                            err.retryCount = prevRetryCounts ? prevRetryCounts->value(objRes.objectKey, 0) + 1 : 0;
                            err.suggestedAction = suggestedActionForError(err.category, page.error);
                            report.errors.push_back(std::move(err));
                            objRes.status = QStringLiteral("failed");
                            objRes.errorSummary = page.error;
                            emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("表 %1 读取源数据失败: %2")).arg(obj.name, page.error));
                            tableFailed = true;
                            break;
                        }
                        if (page.rows.isEmpty())
                            break;

                        QVector<QVector<QVariant>> batchRows = page.rows;
                        if ((isOracleFamily(source.driver) || source.driver == K::Dameng) && effectiveOffset > 0) {
                            for (auto &r : batchRows) {
                                if (r.size() > transferCols.size())
                                    r.resize(transferCols.size());
                            }
                        }

                        QVariantList nextLastPk;
                        const auto &lastRow = batchRows.back();
                        if (!pkColIndices.isEmpty()) {
                            for (int pkIdx : pkColIndices)
                                nextLastPk.append(pkIdx < lastRow.size() ? lastRow[pkIdx] : QVariant{});
                        } else if (useSqliteRowid && lastRow.size() > transferCols.size()) {
                            nextLastPk.append(lastRow[transferCols.size()]);
                        }

                        if (useSqliteRowid) {
                            for (auto &r : batchRows) {
                                if (r.size() > transferCols.size())
                                    r.resize(transferCols.size());
                            }
                        }

                        try {
                            writeBatchRowsWithPolicy(workerDstDb, scopedDst, targetDef, transferCols, dstQuotedCols,
                                                     pkColIndices, batchRows, plan.dataConflict,
                                                     options.transactionPerChunk, lastSql, cancel);
                        } catch (const std::exception &e) {
                            if (isCancelled()) {
                                localCancelled = true;
                                break;
                            }
                            const QString msg = QString::fromUtf8(e.what());
                            QMutexLocker lock(&stateMutex);
                            MigrationErrorRecord err;
                            err.stepId = QStringLiteral("S5");
                            err.objectKey = objRes.objectKey;
                            err.schema = obj.schema;
                            err.objectName = objRes.objectName;
                            err.kind = MigrationObjectKind::TableData;
                            err.phase = MigrationPhase::DataInsert;
                            err.failedSql = lastSql;
                            err.errorCode = extractMigrationErrorCode(msg);
                            err.category = classifyMigrationError(msg);
                            err.rawMessage = msg;
                            err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                            err.retryCount = prevRetryCounts ? prevRetryCounts->value(objRes.objectKey, 0) + 1 : 0;
                            err.suggestedAction = suggestedActionForError(err.category, msg);
                            report.errors.push_back(std::move(err));
                            objRes.status = QStringLiteral("failed");
                            objRes.errorSummary = msg;
                            report.totalFailedRows += batchRows.size();
                            emitObjectStatusLocked(objRes, quesail::trText(QStringLiteral("表 %1 写入数据失败: %2")).arg(obj.name, msg));
                            tableFailed = true;
                            break;
                        }

                        const qint64 batchCount = batchRows.size();
                        const qint64 batchBytes = estimateRowPayloadBytes(batchRows);
                        migratedPayloadBytes.fetch_add(batchBytes);
                        tblCp.migratedRows += batchCount;
                        if (chunkPredicates.size() == 1)
                            ++tblCp.lastBatchIndex;
                        else
                            tblCp.lastBatchIndex = cIdx;
                        if (!nextLastPk.isEmpty())
                            tblCp.lastPkValues = nextLastPk;
                        tblCp.status = QStringLiteral("in_progress");
                        tblCp.updatedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

                        if (!usingKeyset)
                            offset += batchCount;

                        qint64 targetThrottleMs = 0;
                        {
                            QMutexLocker lock(&stateMutex);
                            if (checkpoint) {
                                checkpoint->tables.insert(obj.objectKey, tblCp);
                                persistCheckpoint();
                            }
                            report.totalMigratedRows += batchCount;
                            objRes.status = QStringLiteral("running");
                            objRes.migratedRows = tblCp.migratedRows;
                            tblRes.migratedRows = tblCp.migratedRows;
                            throttledRows += batchCount;
                            throttledBytes += batchBytes;
                            emitObjectStatusLocked(objRes,
                                                   quesail::trText(QStringLiteral("表 %1 已迁移 %2 行")).arg(obj.name).arg(tblCp.migratedRows));

                            if (options.maxRowsPerSecond > 0 || options.maxBytesPerSecond > 0) {
                                const qint64 reqRowsMs = (options.maxRowsPerSecond > 0)
                                                             ? (throttledRows * 1000 / options.maxRowsPerSecond)
                                                             : 0;
                                const qint64 reqBytesMs = (options.maxBytesPerSecond > 0)
                                                              ? (throttledBytes * 1000 / options.maxBytesPerSecond)
                                                              : 0;
                                targetThrottleMs = qMax(reqRowsMs, reqBytesMs);
                            }
                        }

                        // Rate throttling in bounded 50ms slices checking cancel/pause.
                        if (targetThrottleMs > 0) {
                            while (throttleTimer.elapsed() < targetThrottleMs) {
                                if (isCancelled()) {
                                    localCancelled = true;
                                    break;
                                }
                                if (isPaused()) {
                                    localPaused = true;
                                    break;
                                }
                                const qint64 rem = targetThrottleMs - throttleTimer.elapsed();
                                QThread::msleep(static_cast<unsigned long>(qMin<qint64>(rem, 50)));
                            }
                            if (localCancelled)
                                break;
                            if (localPaused) {
                                tblCp.status = QStringLiteral("paused");
                                QMutexLocker lock(&stateMutex);
                                if (checkpoint) {
                                    checkpoint->tables.insert(obj.objectKey, tblCp);
                                    persistCheckpoint();
                                }
                                break;
                            }
                        }

                        if (batchCount < boundedBatch)
                            break;
                    }

                    if (localCancelled || localPaused || tableFailed || workerAbort.load())
                        break;
                }

                if (localCancelled) {
                    atomicCancelled.store(true);
                    return;
                }
                if (localPaused) {
                    atomicPaused.store(true);
                    objRes.elapsedMs = objTimer.elapsed();
                    return;
                }
                if (tableFailed) {
                    tblCp.status = QStringLiteral("failed");
                    QMutexLocker lock(&stateMutex);
                    if (checkpoint) {
                        checkpoint->tables.insert(obj.objectKey, tblCp);
                        persistCheckpoint();
                    }
                    objRes.elapsedMs = objTimer.elapsed();
                    ++prog.s5TablesDone;
                    if (!options.continueOnError)
                        workerAbort.store(true);
                    return;
                }

                if (workerAbort.load())
                    return;

                tblCp.status = QStringLiteral("completed");
                tblCp.updatedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                {
                    QMutexLocker lock(&stateMutex);
                    if (checkpoint) {
                        checkpoint->tables.insert(obj.objectKey, tblCp);
                        checkpoint->dataCompletedTables.insert(obj.objectKey);
                        persistCheckpoint();
                    }
                    objRes.migratedRows = tblCp.migratedRows;
                    tblRes.migratedRows = tblCp.migratedRows;
                    objRes.status = QStringLiteral("success");
                    objRes.schemaApplied = true;
                    objRes.elapsedMs = objTimer.elapsed();
                    ++prog.s5TablesDone;
                    incrementKindCompletedLocked(MigrationObjectKind::TableData);
                    emitObjectStatusLocked(objRes,
                                           quesail::trText(QStringLiteral("表 %1 数据迁移完成 (%2 行)")).arg(obj.name).arg(tblCp.migratedRows));
                }
            };

            if (effectiveThreads == 1) {
                activeWorkers.store(1);
                for (int slot : buckets[0]) {
                    if (atomicCancelled.load() || atomicPaused.load() || workerAbort.load())
                        break;
                    runTableSlot(slot, dstDb, getSourceDb);
                }
                activeWorkers.store(0);
            } else {
                QVector<QThread *> threads;
                threads.reserve(effectiveThreads);
                for (int b = 0; b < effectiveThreads; ++b) {
                    QThread *t = QThread::create([&, b]() {
                        activeWorkers.fetch_add(1);
                        struct WorkerGuard {
                            std::atomic_int &cnt;
                            ~WorkerGuard() { cnt.fetch_sub(1); }
                        } guard{activeWorkers};

                        try {
                            auto wDstConn = openScopedTargetDatabase(target, plan.targetSchema, cancel);
                            std::unique_ptr<Database> wDst = std::move(wDstConn.db);
                            QHash<QString, std::shared_ptr<Database>> wSrcMap;
                            auto wGetSrc = [&](const QString &schemaName) -> Database & {
                                const QString eff = effectiveSchemaName(source, schemaName);
                                auto it = wSrcMap.find(eff);
                                if (it != wSrcMap.end())
                                    return *it.value();
                                const ConnectionProfile scopedSrc = scopedProfileForSchema(source, eff);
                                std::shared_ptr<Database> db(connectDatabase(scopedSrc).release());
                                auto *ptr = db.get();
                                wSrcMap.insert(eff, std::move(db));
                                return *ptr;
                            };

                            for (int slot : buckets[b]) {
                                if (isCancelled()) {
                                    atomicCancelled.store(true);
                                    break;
                                }
                                if (isPaused()) {
                                    atomicPaused.store(true);
                                    break;
                                }
                                if (workerAbort.load() || atomicCancelled.load() || atomicPaused.load())
                                    break;
                                runTableSlot(slot, *wDst, wGetSrc);
                            }
                        } catch (const std::exception &e) {
                            QMutexLocker lock(&stateMutex);
                            const QString msg = QString::fromUtf8(e.what());
                            MigrationErrorRecord err;
                            err.stepId = QStringLiteral("S5");
                            err.objectKey = QStringLiteral("task:worker_%1").arg(b);
                            err.objectName = report.targetName;
                            err.phase = MigrationPhase::DataInsert;
                            err.errorCode = extractMigrationErrorCode(msg);
                            err.category = classifyMigrationError(msg);
                            err.rawMessage = msg;
                            err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                            err.suggestedAction = suggestedActionForError(err.category, msg);
                            report.errors.push_back(std::move(err));
                            if (!options.continueOnError)
                                workerAbort.store(true);
                        }
                    });
                    t->setStackSize(sql::compiler::workerStackBytes);
                    threads.push_back(t);
                    t->start();
                }
                for (QThread *t : threads) {
                    t->wait();
                    delete t;
                }
                activeWorkers.store(0);
            }

            if (atomicCancelled.load())
                report.cancelled = true;
            if (atomicPaused.load())
                report.paused = true;
            if (workerAbort.load() && !options.continueOnError)
                abortedFatal = true;
        }
        stage3ElapsedMs = s5Timer.elapsed();
        report.stepElapsedMs[QStringLiteral("S5")] = stage3ElapsedMs;

        // =========================================================================
        // Stage 4: Secondary Indexes, Constraints & Foreign Keys (Individual Tracking)
        // =========================================================================
        QElapsedTimer s6Timer;
        s6Timer.start();
        qint64 stage4IndexElapsedMs = 0;
        qint64 stage4ConstraintElapsedMs = 0;
        qint64 stage4FkElapsedMs = 0;
        auto addSubStageElapsed = [&](MigrationObjectKind subKind, qint64 ms) {
            const qint64 safeMs = qMax<qint64>(0, ms);
            if (subKind == MigrationObjectKind::Index)
                stage4IndexElapsedMs += safeMs;
            else if (subKind == MigrationObjectKind::ForeignKey)
                stage4FkElapsedMs += safeMs;
            else if (subKind == MigrationObjectKind::Constraint)
                stage4ConstraintElapsedMs += safeMs;
        };
        if (!report.cancelled && !report.paused && !abortedFatal && !stage4SubTasks.isEmpty()) {
            {
                QMutexLocker lock(&stateMutex);
                prog.currentStep = migrationStageLabel(MigrationStage::ForeignKeysAndIndexes);
                emitProgressLocked({}, quesail::trText(QStringLiteral("开始 %1（共 %2 项）"))
                                           .arg(migrationStageLabel(MigrationStage::ForeignKeysAndIndexes))
                                           .arg(stage4SubTasks.size()));
            }

            for (const Stage4SubTask &taskItem : stage4SubTasks) {
                if (report.cancelled || report.paused || abortedFatal)
                    break;
                if (isCancelled()) {
                    report.cancelled = true;
                    break;
                }
                if (isPaused()) {
                    report.paused = true;
                    persistCheckpoint();
                    break;
                }

                const int slot = taskItem.slot;
                const MigrationObjectPlan &obj = plan.objects[slotConfigs[slot].planIndex];
                const TableSubObjectPlan &sub = obj.subObjects[taskItem.subPlanIndex];
                MigrationObjectResult &subRes = subResults[taskItem.subResultIndex];
                QElapsedTimer subTimer;
                subTimer.start();

                if (tableFailedInStage2[slot] || tableSkippedInStage2[slot]) {
                    subRes.status = QStringLiteral("skipped");
                    subRes.errorSummary = tableFailedInStage2[slot]
                                              ? QStringLiteral("因父表结构创建失败而跳过")
                                              : QStringLiteral("因父表已跳过而跳过");
                    subRes.elapsedMs = subTimer.elapsed();
                    addSubStageElapsed(sub.kind, subRes.elapsedMs);
                    QMutexLocker lock(&stateMutex);
                    ++prog.s6Done;
                    emitObjectStatusLocked(subRes, quesail::trText(QStringLiteral("[%1] 跳过 %2: %3"))
                                                       .arg(migrationObjectKindLabel(sub.kind), subRes.objectName, subRes.errorSummary));
                    continue;
                }

                const bool emptyEdit = sub.manuallyEdited && !hasExecutableSqlTokens(sub.editedDdl, target.driver);
                const bool optionalIndex = sub.kind == MigrationObjectKind::Index && !sub.unique &&
                    (sub.disposition == ConversionDisposition::Skippable ||
                     sub.disposition == ConversionDisposition::Degradable);
                if (optionalIndex && (!sub.manuallyEdited || emptyEdit)) {
                    subRes.semanticAudit.check = SemanticCheck::Skipped;
                    subRes.targetDdl.clear();
                    const QString category = sub.incompatibilityCategory.trimmed().isEmpty()
                                                 ? QStringLiteral("物理存储能力不兼容")
                                                 : sub.incompatibilityCategory.trimmed();
                    const QString typeText = sub.storageTypeLabel.trimmed().isEmpty()
                                                 ? migrationObjectKindLabel(sub.kind)
                                                 : sub.storageTypeLabel.trimmed();
                    const QString reasonText = sub.incompatibilityReason.trimmed().isEmpty()
                                                   ? (sub.conversionNotes.isEmpty()
                                                          ? QStringLiteral("目标数据库缺少等价的物理存储或扩展索引能力。")
                                                          : sub.conversionNotes.join(QStringLiteral("；")))
                                                   : sub.incompatibilityReason.trimmed();
                    const QString impactText = sub.migrationImpact.trimmed().isEmpty()
                                                   ? QStringLiteral("可能影响查询性能，不影响表结构、主键及数据完整性。")
                                                   : sub.migrationImpact.trimmed();
                    const QString recText = sub.migrationRecommendation.trimmed().isEmpty()
                                                ? QStringLiteral("迁移完成后根据实际查询负载优化索引。")
                                                : sub.migrationRecommendation.trimmed();
                    const QString summary = quesail::trText(QStringLiteral("已跳过 · %1\n对象：%2\n类型：%3\n原因：%4\n影响：%5\n建议：%6"))
                                                .arg(category, sub.name, typeText, reasonText, impactText, recText);
                    subRes.status = QStringLiteral("skipped");
                    subRes.disposition = sub.disposition;
                    subRes.storageTypeLabel = typeText;
                    subRes.incompatibilityCategory = category;
                    subRes.incompatibilityReason = reasonText;
                    subRes.migrationImpact = impactText;
                    subRes.migrationRecommendation = recText;
                    subRes.errorSummary = summary;
                    subRes.elapsedMs = subTimer.elapsed();
                    addSubStageElapsed(sub.kind, subRes.elapsedMs);
                    QMutexLocker lock(&stateMutex);
                    ++prog.s6Done;
                    incrementKindCompletedLocked(sub.kind);
                    emitObjectStatusLocked(subRes, quesail::trText(QStringLiteral("[WARN] 已跳过 %1 · %2：%3"))
                                                       .arg(sub.name, category, reasonText));
                    continue;
                }

                if (emptyEdit || (!sub.manuallyEdited && (sub.conversionStatus == DdlConversionStatus::ManualRequired ||
                    (sub.unique && sub.convertedDdl.trimmed().isEmpty())))) {
                    const QString message = emptyEdit ? QStringLiteral("目标 DDL 为空或仅含注释")
                        : quesail::trText(QStringLiteral("目标 DDL 需人工调整：%1")).arg(sub.conversionNotes.join(QStringLiteral("；")));
                    MigrationErrorRecord err;
                    err.stepId = QStringLiteral("S6");
                    err.objectKey = sub.objectKey;
                    err.schema = obj.schema;
                    err.objectName = subRes.objectName;
                    err.kind = sub.kind;
                    err.phase = phaseForStatement(sub.kind, sub.activeTargetDdl());
                    err.category = MigrationErrorCategory::Syntax;
                    err.failedSql = sub.activeTargetDdl();
                    err.rawMessage = message;
                    err.suggestedAction = suggestedActionForError(err.category, message);
                    err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                    {
                        QMutexLocker lock(&stateMutex);
                        report.errors.push_back(std::move(err));
                        subRes.status = QStringLiteral("failed");
                        subRes.errorSummary = message;
                        subRes.elapsedMs = subTimer.elapsed();
                        addSubStageElapsed(sub.kind, subRes.elapsedMs);
                        ++prog.s6Done;
                        emitObjectStatusLocked(subRes, message);
                        if (!options.continueOnError)
                            abortedFatal = true;
                    }
                    continue;
                }

                const bool embeddedInManualTableDdl =
                    obj.manuallyEdited && manualTableDdlContainsSubObject(obj.editedDdl, sub);
                if (slotConfigs[slot].runSchema && embeddedInManualTableDdl) {
                    subRes.status = QStringLiteral("skipped");
                    subRes.schemaApplied = true;
                    subRes.errorSummary = QStringLiteral("已随基础表 DDL 合并执行");
                    subRes.elapsedMs = subTimer.elapsed();
                    addSubStageElapsed(sub.kind, subRes.elapsedMs);
                    QMutexLocker lock(&stateMutex);
                    ++prog.s6Done;
                    incrementKindCompletedLocked(sub.kind);
                    emitObjectStatusLocked(subRes, quesail::trText(QStringLiteral("%1 已随基础表建表语句执行")).arg(subRes.objectName));
                    continue;
                }

                {
                    QMutexLocker lock(&stateMutex);
                    subRes.status = QStringLiteral("running");
                    emitObjectStatusLocked(subRes, quesail::trText(QStringLiteral("[4. 外键与索引] 正在创建 %1 %2"))
                                                       .arg(migrationObjectKindLabel(sub.kind), subRes.objectName));
                }

                if (plan.objectConflict == ObjectConflictPolicy::Overwrite && sub.kind == MigrationObjectKind::Index) {
                    const QString effIdxName = sub.targetName.trimmed().isEmpty() ? sub.name : sub.targetName.trimmed();
                    safeDropObject(MigrationObjectKind::Index, effIdxName);
                }

                const QString activeSql = sub.activeTargetDdl();
                subRes.targetDdl = activeSql;
                const QStringList subStmts = splitExecutableStatementsImpl(activeSql, MigrationObjectKind::Table, target.driver);
                bool subFailed = false;
                if (subStmts.isEmpty()) {
                    const QString msg = quesail::trText(QStringLiteral("目标 SQL 为空，无法应用 %1")).arg(subRes.objectName);
                    QMutexLocker lock(&stateMutex);
                    MigrationErrorRecord err;
                    err.stepId = QStringLiteral("S6");
                    err.objectKey = sub.objectKey;
                    err.schema = obj.schema;
                    err.objectName = subRes.objectName;
                    err.kind = sub.kind;
                    err.phase = (sub.kind == MigrationObjectKind::Index) ? MigrationPhase::IndexCreate : MigrationPhase::ConstraintAdd;
                    err.category = MigrationErrorCategory::Syntax;
                    err.rawMessage = msg;
                    err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                    err.retryCount = prevRetryCounts ? prevRetryCounts->value(sub.objectKey, 0) + 1 : 0;
                    err.suggestedAction = suggestedActionForError(err.category, msg);
                    report.errors.push_back(std::move(err));
                    subRes.status = QStringLiteral("failed");
                    subRes.errorSummary = msg;
                    subFailed = true;
                } else {
                    for (const QString &stmt : subStmts) {
                        if (isCancelled()) {
                            report.cancelled = true;
                            subFailed = true;
                            break;
                        }
                        QueryResult execRes;
                        try {
                            execRes = dstDb.executeDefinition(stmt, {}, cancel);
                        } catch (const std::exception &e) {
                            execRes.error = QString::fromUtf8(e.what());
                        }
                        if (execRes.cancelled || isCancelled()) {
                            report.cancelled = true;
                            subFailed = true;
                            break;
                        }
                        if (!execRes.error.isEmpty()) {
                            QMutexLocker lock(&stateMutex);
                            MigrationErrorRecord err;
                            err.stepId = QStringLiteral("S6");
                            err.objectKey = sub.objectKey;
                            err.schema = obj.schema;
                            err.objectName = subRes.objectName;
                            err.kind = sub.kind;
                            err.phase = (sub.kind == MigrationObjectKind::Index)
                                            ? MigrationPhase::IndexCreate
                                            : MigrationPhase::ConstraintAdd;
                            err.failedSql = stmt;
                            err.errorCode = extractMigrationErrorCode(execRes.error);
                            err.category = classifyMigrationError(execRes.error);
                            err.rawMessage = execRes.error;
                            err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
                            err.retryCount = prevRetryCounts ? prevRetryCounts->value(sub.objectKey, 0) + 1 : 0;
                            err.suggestedAction = suggestedActionForError(err.category, execRes.error);
                            report.errors.push_back(std::move(err));

                            subRes.status = QStringLiteral("failed");
                            subRes.errorSummary = execRes.error;
                            subFailed = true;
                            break;
                        }
                    }
                }

                if (report.cancelled)
                    break;
                {
                    QMutexLocker lock(&stateMutex);
                    ++prog.s6Done;
                    subRes.elapsedMs = subTimer.elapsed();
                    addSubStageElapsed(sub.kind, subRes.elapsedMs);
                    if (!subFailed) {
                        subRes.schemaApplied = true;
                        subRes.status = (sub.conversionStatus == DdlConversionStatus::Warning)
                                            ? QStringLiteral("warning")
                                            : QStringLiteral("success");
                        if (sub.conversionStatus == DdlConversionStatus::Warning &&
                            subRes.errorSummary.trimmed().isEmpty() && !sub.conversionNotes.isEmpty()) {
                            subRes.errorSummary = sub.conversionNotes.join(QStringLiteral("；"));
                        }
                        incrementKindCompletedLocked(sub.kind);
                        emitObjectStatusLocked(subRes, quesail::trText(QStringLiteral("[4. 外键与索引] 已完成 %1 %2"))
                                                           .arg(migrationObjectKindLabel(sub.kind), subRes.objectName));
                    } else {
                        emitObjectStatusLocked(subRes, quesail::trText(QStringLiteral("[4. 外键与索引] 失败 %1: %2"))
                                                           .arg(subRes.objectName, subRes.errorSummary));
                        if (!options.continueOnError)
                            abortedFatal = true;
                    }
                }
            }
        }

        // Re-enable pre-existing triggers on target tables after Stage 3 & Stage 4.
        if (!report.cancelled && !report.paused && !abortedFatal && options.disableTriggersDuringDataLoad) {
            for (int slot : stage2TableSlots) {
                if (tableFailedInStage2[slot] || tableSkippedInStage2[slot])
                    continue;
                const QStringList enableSqls = buildTriggerToggleSql(
                    target.driver, effTargetSchema, slotEffectiveTargetNames[slot], QString{}, true);
                for (const QString &sql : enableSqls) {
                    try {
                        dstDb.executeDefinition(sql, {}, cancel);
                    } catch (const std::exception &) {
                    }
                }
            }
        }
        stage4ElapsedMs = s6Timer.elapsed();
        report.stepElapsedMs[QStringLiteral("S6")] = stage4ElapsedMs;
        report.stepElapsedMs[QStringLiteral("S6_INDEX")] = stage4IndexElapsedMs;
        report.stepElapsedMs[QStringLiteral("S6_CONSTRAINT")] = stage4ConstraintElapsedMs;
        report.stepElapsedMs[QStringLiteral("S6_FK")] = stage4FkElapsedMs;

        // Stage 5: Views & Materialized Views
        // Stage 6: Functions, Procedures & Packages
        // Stage 7: Triggers & DBLinks
        runSchemaStage(stage5ViewSlots, MigrationStage::ViewsAndMaterialized);
        runSchemaStage(stage6RoutineSlots, MigrationStage::RoutinesAndPackages);
        runSchemaStage(stage7TriggerLinkSlots, MigrationStage::TriggersAndDbLinks);
        report.stepElapsedMs[QStringLiteral("S4")] = qMax<qint64>(0, schemaStageTimer.elapsed() - stage3ElapsedMs - stage4ElapsedMs);

        if (sqliteRestoreFk) {
            try {
                dstDb.execute(QStringLiteral("PRAGMA foreign_keys=ON"), {}, cancellation());
            } catch (...) {
            }
            sqliteRestoreFk = false;
        }
    } catch (const std::exception &e) {
        if (sqliteRestoreFk && dstDbHandle) {
            try {
                dstDbHandle->execute(QStringLiteral("PRAGMA foreign_keys=ON"), {}, cancellation());
            } catch (...) {
            }
        }
        if (isCancelled()) {
            report.cancelled = true;
        } else {
            const QString msg = QString::fromUtf8(e.what());
            MigrationErrorRecord err;
            err.stepId = QStringLiteral("S4");
            err.objectKey = QStringLiteral("task:connection");
            err.objectName = report.targetName;
            err.phase = MigrationPhase::SchemaCreate;
            err.errorCode = extractMigrationErrorCode(msg);
            err.category = classifyMigrationError(msg);
            err.rawMessage = msg;
            err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
            err.suggestedAction = suggestedActionForError(err.category, msg);
            report.errors.push_back(std::move(err));
        }
    }

    auto normalizeResultState = [&](MigrationObjectResult &r) {
        if (r.status == QLatin1String("running")) {
            if (report.cancelled) {
                r.status = QStringLiteral("cancelled");
                if (r.errorSummary.isEmpty())
                    r.errorSummary = QStringLiteral("任务已取消");
            } else if (report.paused) {
                r.status = QStringLiteral("paused");
                if (r.errorSummary.isEmpty())
                    r.errorSummary = QStringLiteral("任务已暂停，可断点续传");
            } else {
                r.status = QStringLiteral("failed");
                if (r.errorSummary.isEmpty() && !report.errors.isEmpty())
                    r.errorSummary = report.errors.last().rawMessage;
            }
        } else if (r.status.isEmpty() || r.status == QLatin1String("pending")) {
            if (report.cancelled) {
                r.status = QStringLiteral("cancelled");
            } else if (report.paused) {
                r.status = QStringLiteral("paused");
            } else if (abortedFatal) {
                r.status = QStringLiteral("skipped");
                if (r.errorSummary.isEmpty())
                    r.errorSummary = QStringLiteral("因前置对象报错中止而跳过");
            } else {
                r.status = QStringLiteral("pending");
            }
        }
    };

    for (int slot : stage1Slots) {
        normalizeResultState(objectResults[slot]);
        report.objects.push_back(std::move(objectResults[slot]));
    }
    for (int slot : stage2TableSlots) {
        normalizeResultState(objectResults[slot]);
        report.objects.push_back(std::move(objectResults[slot]));
    }
    for (int slot : stage3DataSlots) {
        normalizeResultState(dataResults[slot]);
        report.objects.push_back(std::move(dataResults[slot]));
    }
    for (const Stage4SubTask &st : stage4SubTasks) {
        normalizeResultState(subResults[st.subResultIndex]);
        report.objects.push_back(std::move(subResults[st.subResultIndex]));
    }
    for (int slot : stage5ViewSlots) {
        normalizeResultState(objectResults[slot]);
        report.objects.push_back(std::move(objectResults[slot]));
    }
    for (int slot : stage6RoutineSlots) {
        normalizeResultState(objectResults[slot]);
        report.objects.push_back(std::move(objectResults[slot]));
    }
    for (int slot : stage7TriggerLinkSlots) {
        normalizeResultState(objectResults[slot]);
        report.objects.push_back(std::move(objectResults[slot]));
    }

    // =========================================================================
    // S7: Post-Migration Verification
    // =========================================================================
    if (!report.cancelled && !report.paused && !slotConfigs.isEmpty()) {
        QElapsedTimer s7Timer;
        s7Timer.start();
        try {
            MigrationTaskPlan verifyPlan = plan;
            if (filterKeys) {
                for (auto &obj : verifyPlan.objects) {
                    const bool tableHit = filterKeys->contains(obj.objectKey) ||
                                          filterKeys->contains(makeTableDataKey(obj.schema, obj.name));
                    bool subHit = false;
                    for (auto &sub : obj.subObjects) {
                        if (filterKeys->contains(sub.objectKey))
                            subHit = sub.selected = true;
                        else if (!tableHit)
                            sub.selected = false;
                    }
                    if (!tableHit && !subHit)
                        obj.selected = false;
                }
            }
            // Never credit an existing namesake for an object that was not applied by this run.
            QSet<QString> appliedKeys;
            for (const auto &item : report.objects) {
                if (item.schemaApplied)
                    appliedKeys.insert(item.objectKey);
            }
            for (auto &obj : verifyPlan.objects) {
                for (auto &sub : obj.subObjects)
                    sub.selected = sub.selected && appliedKeys.contains(sub.objectKey);
            }
            report.verification = runPostMigrationVerification(source, target, verifyPlan, options.sampleVerifyRows, cancel);
            for (auto &item : report.objects) {
                const auto audit = report.verification.semanticChecks.constFind(item.objectKey);
                if (!item.schemaApplied || audit == report.verification.semanticChecks.cend())
                    continue;
                item.semanticAudit = *audit;
                if (audit->check == SemanticCheck::Mismatch || audit->check == SemanticCheck::Inconclusive) {
                    if (item.status == QLatin1String("success") || item.status == QLatin1String("skipped"))
                        item.status = QStringLiteral("warning");
                    if (!item.errorSummary.isEmpty())
                        item.errorSummary += QStringLiteral("；");
                    item.errorSummary += audit->detail;
                }
            }
            QHash<QString, qint64> targetCountsByTable;
            for (const auto &rc : report.verification.rowCounts) {
                const QString rcKey = plan.caseSensitiveMatching ? rc.tableName : rc.tableName.toCaseFolded();
                targetCountsByTable.insert(rcKey, rc.targetRows);
            }
            for (auto &objRes : report.objects) {
                if (objRes.kind == MigrationObjectKind::Table || objRes.kind == MigrationObjectKind::TableData) {
                    QString rawName = objRes.targetName.isEmpty() ? objRes.objectName : objRes.targetName;
                    rawName.remove(QStringLiteral(" [数据]"));
                    const QString key = plan.caseSensitiveMatching ? rawName : rawName.toCaseFolded();
                    if (targetCountsByTable.contains(key))
                        objRes.targetRows = targetCountsByTable.value(key);
                }
            }
        } catch (const std::exception &) {
            if (isCancelled())
                report.cancelled = true;
            else
                report.verification.warnings << QStringLiteral("结果校验未完成，未核对的对象仍需复核。");
        }
        report.stepElapsedMs[QStringLiteral("S7")] = s7Timer.elapsed();
        s7Done = true;
        if (!report.cancelled && progress) {
            QMutexLocker lock(&stateMutex);
            prog.currentStep = QStringLiteral("S7 结果校验");
            emitProgressLocked({}, QStringLiteral("迁移任务与一致性校验完成"));
        }
    }

    report.errorCategoryCounts.clear();
    for (const auto &err : report.errors)
        report.errorCategoryCounts[err.category] = report.errorCategoryCounts.value(err.category, 0) + 1;

    if (!report.cancelled) {
        const QString effTargetSchema = effectiveSchemaName(target, plan.targetSchema);
        const ConnectionProfile scopedDst = scopedProfileForSchema(target, effTargetSchema);
        const qint64 measuredTarget = measureSchemaStorageBytes(scopedDst, effTargetSchema, cancel);
        report.targetTotalBytes = measuredTarget > 0 ? measuredTarget : migratedPayloadBytes.load();
        if (report.sourceTotalBytes <= 0) {
            qint64 srcMeasuredSum = 0;
            for (const QString &srcSchema : plan.sourceSchemas) {
                const QString effSrc = effectiveSchemaName(source, srcSchema);
                srcMeasuredSum += measureSchemaStorageBytes(scopedProfileForSchema(source, effSrc), effSrc, cancel);
            }
            report.sourceTotalBytes = srcMeasuredSum > 0 ? srcMeasuredSum : migratedPayloadBytes.load();
        }
    }

    report.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
    report.elapsedMs = totalTimer.elapsed();
    return report;
}

} // namespace migration_detail

using namespace quesail::migration_detail;

bool saveMigrationCheckpoint(const QString &checkpointDir, const MigrationCheckpoint &checkpoint, QString *errorOut) {
    if (checkpointDir.trimmed().isEmpty() || checkpoint.taskId.trimmed().isEmpty()) {
        if (errorOut)
            *errorOut = QStringLiteral("检查点目录或任务 ID 为空");
        return false;
    }

    QDir dir(checkpointDir);
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("无法创建检查点目录：%1")).arg(checkpointDir);
        return false;
    }

    QJsonObject root;
    root.insert(QStringLiteral("taskId"), checkpoint.taskId);
    root.insert(QStringLiteral("sourceProfileId"), checkpoint.sourceProfileId); root.insert(QStringLiteral("targetProfileId"), checkpoint.targetProfileId);
    root.insert(QStringLiteral("sourceDatabase"), checkpoint.sourceDatabase); root.insert(QStringLiteral("targetDatabase"), checkpoint.targetDatabase);
    root.insert(QStringLiteral("sourceSchemas"), QJsonArray::fromStringList(checkpoint.sourceSchemas)); root.insert(QStringLiteral("targetSchema"), checkpoint.targetSchema);
    root.insert(QStringLiteral("updatedAt"), checkpoint.updatedAt.isEmpty() ? QDateTime::currentDateTimeUtc().toString(Qt::ISODate) : checkpoint.updatedAt);

    QStringList compList(checkpoint.completedObjects.cbegin(), checkpoint.completedObjects.cend());
    std::sort(compList.begin(), compList.end());
    root.insert(QStringLiteral("completedObjects"), QJsonArray::fromStringList(compList));

    QStringList dataCompList(checkpoint.dataCompletedTables.cbegin(), checkpoint.dataCompletedTables.cend());
    std::sort(dataCompList.begin(), dataCompList.end());
    root.insert(QStringLiteral("dataCompletedTables"), QJsonArray::fromStringList(dataCompList));

    QJsonObject tablesObj;
    for (auto it = checkpoint.tables.cbegin(); it != checkpoint.tables.cend(); ++it) {
        const TableCheckpoint &tc = it.value();
        QJsonObject tObj;
        tObj.insert(QStringLiteral("schema"), tc.schema);
        tObj.insert(QStringLiteral("tableName"), tc.tableName);
        tObj.insert(QStringLiteral("migratedRows"), tc.migratedRows);
        tObj.insert(QStringLiteral("lastBatchIndex"), tc.lastBatchIndex);
        tObj.insert(QStringLiteral("status"), tc.status);
        tObj.insert(QStringLiteral("updatedAt"), tc.updatedAt);
        QJsonArray pkArr;
        for (const QVariant &v : tc.lastPkValues)
            pkArr.append(variantToCheckpointJson(v));
        tObj.insert(QStringLiteral("lastPkValues"), pkArr);
        tablesObj.insert(it.key(), tObj);
    }
    root.insert(QStringLiteral("tables"), tablesObj);

    const QString path = checkpointFilePath(checkpointDir, checkpoint.taskId);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("打开检查点文件失败：%1")).arg(file.errorString());
        return false;
    }
    file.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        if (errorOut)
            *errorOut = quesail::trText(QStringLiteral("提交检查点文件失败：%1")).arg(file.errorString());
        return false;
    }
    return true;
}

bool loadMigrationCheckpoint(const QString &checkpointDir, const QString &taskId, MigrationCheckpoint &out) {
    if (checkpointDir.trimmed().isEmpty() || taskId.trimmed().isEmpty())
        return false;
    QFile file(checkpointFilePath(checkpointDir, taskId));
    if (!file.open(QIODevice::ReadOnly))
        return false;
    const QJsonDocument doc = QJsonDocument::fromJson(file.readAll());
    if (!doc.isObject())
        return false;
    const QJsonObject root = doc.object();

    out = MigrationCheckpoint{};
    out.taskId = root.value(QStringLiteral("taskId")).toString();
    out.sourceProfileId = root.value(QStringLiteral("sourceProfileId")).toString(); out.targetProfileId = root.value(QStringLiteral("targetProfileId")).toString();
    out.sourceDatabase = root.value(QStringLiteral("sourceDatabase")).toString(); out.targetDatabase = root.value(QStringLiteral("targetDatabase")).toString();
    out.targetSchema = root.value(QStringLiteral("targetSchema")).toString(); out.updatedAt = root.value(QStringLiteral("updatedAt")).toString();

    for (const auto &v : root.value(QStringLiteral("sourceSchemas")).toArray())
        out.sourceSchemas.append(v.toString());
    for (const auto &v : root.value(QStringLiteral("completedObjects")).toArray())
        out.completedObjects.insert(v.toString());
    for (const auto &v : root.value(QStringLiteral("dataCompletedTables")).toArray())
        out.dataCompletedTables.insert(v.toString());

    const QJsonObject tablesObj = root.value(QStringLiteral("tables")).toObject();
    for (auto it = tablesObj.begin(); it != tablesObj.end(); ++it) {
        const QJsonObject tObj = it.value().toObject();
        TableCheckpoint tc;
        tc.schema = tObj.value(QStringLiteral("schema")).toString();
        tc.tableName = tObj.value(QStringLiteral("tableName")).toString();
        tc.migratedRows = tObj.value(QStringLiteral("migratedRows")).toVariant().toLongLong();
        tc.lastBatchIndex = tObj.value(QStringLiteral("lastBatchIndex")).toInt();
        tc.status = tObj.value(QStringLiteral("status")).toString();
        tc.updatedAt = tObj.value(QStringLiteral("updatedAt")).toString();
        for (const auto &pv : tObj.value(QStringLiteral("lastPkValues")).toArray())
            tc.lastPkValues.append(checkpointJsonToVariant(pv));
        out.tables.insert(it.key(), std::move(tc));
    }

    return !out.taskId.isEmpty();
}

QVector<MigrationCheckpoint> listMigrationCheckpoints(const QString &checkpointDir) {
    QVector<MigrationCheckpoint> list;
    QDir dir(checkpointDir);
    if (!dir.exists())
        return list;
    const QFileInfoList files = dir.entryInfoList(QStringList{QStringLiteral("*.json")}, QDir::Files);
    for (const QFileInfo &fi : files) {
        MigrationCheckpoint cp;
        if (loadMigrationCheckpoint(checkpointDir, fi.completeBaseName(), cp))
            list.push_back(std::move(cp));
    }
    std::sort(list.begin(), list.end(), [](const MigrationCheckpoint &a, const MigrationCheckpoint &b) {
        return a.updatedAt > b.updatedAt;
    });
    return list;
}

bool deleteMigrationCheckpoint(const QString &checkpointDir, const QString &taskId) {
    if (checkpointDir.trimmed().isEmpty() || taskId.trimmed().isEmpty())
        return false;
    return QFile::remove(checkpointFilePath(checkpointDir, taskId));
}

MigrationTaskReport runMigrationTask(const ConnectionProfile &source, const ConnectionProfile &target,
                                     MigrationTaskPlan &plan, const MigrationExecutionOptions &options,
                                     MigrationCheckpoint *checkpoint,
                                     const Cancellation &cancel,
                                     const std::shared_ptr<std::atomic_bool> &pauseFlag,
                                     const MigrationProgressCallback &progress) {
    return runMigrationTaskInternal(source, target, plan, options, nullptr, nullptr, nullptr,
                                    checkpoint, cancel, pauseFlag, progress);
}

MigrationTaskReport remigrateSingleTable(const ConnectionProfile &source, const ConnectionProfile &target,
                                         MigrationTaskPlan &plan, const QString &objectKey,
                                         const MigrationExecutionOptions &options,
                                         MigrationCheckpoint *checkpoint,
                                         const Cancellation &cancel,
                                         const MigrationProgressCallback &progress) {
    MigrationTaskReport errReport;
    errReport.taskId = plan.taskId;
    errReport.sourceName = source.name.trimmed().isEmpty() ? source.database : source.name;
    errReport.targetName = target.name.trimmed().isEmpty() ? target.database : target.name;
    errReport.sourceDriver = source.driver;
    errReport.targetDriver = target.driver;
    errReport.sourceVersion = source.serverVersion.trimmed();
    errReport.targetVersion = target.serverVersion.trimmed();
    errReport.startedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);

    if (cancel && cancel->load()) {
        errReport.cancelled = true;
        errReport.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        return errReport;
    }

    if (target.readOnly) {
        MigrationErrorRecord err;
        err.stepId = QStringLiteral("S5");
        err.objectKey = objectKey;
        err.phase = MigrationPhase::DataInsert;
        err.category = MigrationErrorCategory::Permission;
        err.rawMessage = QStringLiteral("目标连接处于只读模式，无法重迁单表");
        err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        err.suggestedAction = suggestedActionForError(err.category, err.rawMessage);
        errReport.errors.push_back(std::move(err));
        errReport.errorCategoryCounts[MigrationErrorCategory::Permission] = 1;
        errReport.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        return errReport;
    }

    int foundIdx = -1;
    for (int i = 0; i < plan.objects.size(); ++i) {
        if (plan.objects[i].kind == MigrationObjectKind::Table &&
            plan.objects[i].objectKey == objectKey) {
            foundIdx = i;
            break;
        }
    }
    if (foundIdx < 0 && !plan.caseSensitiveMatching) {
        for (int i = 0; i < plan.objects.size(); ++i) {
            if (plan.objects[i].kind == MigrationObjectKind::Table &&
                plan.objects[i].objectKey.compare(objectKey, Qt::CaseInsensitive) == 0) {
                foundIdx = i;
                break;
            }
        }
    }

    if (foundIdx < 0) {
        MigrationErrorRecord err;
        err.stepId = QStringLiteral("S5");
        err.objectKey = objectKey;
        err.phase = MigrationPhase::DataInsert;
        err.category = MigrationErrorCategory::MissingDependency;
        err.rawMessage = quesail::trText(QStringLiteral("未在迁移计划中找到表对象：%1")).arg(objectKey);
        err.occurredAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        err.suggestedAction = suggestedActionForError(err.category, err.rawMessage);
        errReport.errors.push_back(std::move(err));
        errReport.errorCategoryCounts[MigrationErrorCategory::MissingDependency] = 1;
        errReport.finishedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        return errReport;
    }

    MigrationObjectPlan &obj = plan.objects[foundIdx];
    obj.selected = true;
    const QString effectiveKey = obj.objectKey;
    const QString tgtName = obj.targetName.trimmed().isEmpty() ? obj.name : obj.targetName.trimmed();
    const ConnectionProfile scopedDst = scopedProfileForSchema(target, plan.targetSchema);
    const QString effTargetSchema = effectiveSchemaName(target, plan.targetSchema);

    QSet<QString> skipSchemaKeys;
    bool tableExists = false;
    try {
        auto dstConn = openScopedTargetDatabase(target, plan.targetSchema, cancel);
        auto dstDb = std::move(dstConn.db);
        tableExists = targetObjectExists(*dstDb, scopedDst, MigrationObjectKind::Table, plan.targetSchema, tgtName, cancel, plan.caseSensitiveMatching || planHasCaseCollidingObjects(plan));
        if (tableExists) {
            skipSchemaKeys.insert(effectiveKey);
            CatalogNode tblNode = obj.tablePlan.targetTable;
            tblNode.kind = QStringLiteral("table");
            tblNode.object = tblNode.name = tgtName;
            if (isMySqlFamily(target.driver)) {
                tblNode.database = effTargetSchema;
                tblNode.schema.clear();
            } else {
                tblNode.database = scopedDst.database;
                tblNode.schema = effTargetSchema;
            }
            const QString qTarget = tableQualifiedName(scopedDst, tblNode);

            bool sqliteRestoreFk = false;
            if (isSqliteFamily(target.driver)) {
                const auto fk = dstDb->execute(QStringLiteral("PRAGMA foreign_keys"), {1, 4096, 1024}, cancel);
                if (fk.error.isEmpty() && !fk.rows.isEmpty() && fk.rows.front().value(0).toInt() != 0) {
                    sqliteRestoreFk = true;
                    dstDb->execute(QStringLiteral("PRAGMA foreign_keys=OFF"), {}, cancel);
                }
            }

            if (options.disableTriggersDuringDataLoad) {
                for (const QString &trigSql : buildTriggerToggleSql(target.driver, effTargetSchema, tgtName, {}, false)) {
                    try {
                        dstDb->executeDefinition(trigSql, {}, cancel);
                    } catch (const std::exception &) {
                    }
                }
            }

            const QueryResult delRes = dstDb->execute(QStringLiteral("DELETE FROM ") + qTarget, {}, cancel);
            if (!delRes.error.isEmpty()) {
                // Fallback to TRUNCATE TABLE when DELETE fails or is restricted
                dstDb->execute(QStringLiteral("TRUNCATE TABLE ") + qTarget, {}, cancel);
            }

            if (sqliteRestoreFk) {
                try {
                    dstDb->execute(QStringLiteral("PRAGMA foreign_keys=ON"), {}, cancellation());
                } catch (...) {
                }
            }
        }
    } catch (const std::exception &) {
    }

    if (checkpoint) {
        if (tableExists)
            checkpoint->completedObjects.insert(effectiveKey);
        else
            checkpoint->completedObjects.remove(effectiveKey);
        checkpoint->dataCompletedTables.remove(effectiveKey);
        TableCheckpoint &tc = checkpoint->tables[effectiveKey];
        tc.schema = obj.schema;
        tc.tableName = obj.name;
        tc.migratedRows = 0;
        tc.lastPkValues.clear();
        tc.lastBatchIndex = 0;
        tc.status = QStringLiteral("in_progress");
        tc.updatedAt = QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
        if (!options.checkpointDir.trimmed().isEmpty())
            saveMigrationCheckpoint(options.checkpointDir, *checkpoint);
    }

    const QSet<QString> filterKeys{effectiveKey};
    return runMigrationTaskInternal(source, target, plan, options, &filterKeys, nullptr,
                                    tableExists ? &skipSchemaKeys : nullptr,
                                    checkpoint, cancel, {}, progress);
}

MigrationTaskReport retryFailedMigrationObjects(const ConnectionProfile &source, const ConnectionProfile &target,
                                                MigrationTaskPlan &plan, const MigrationExecutionOptions &options,
                                                const QSet<QString> &objectKeys,
                                                const QVector<MigrationErrorRecord> &previousErrors,
                                                MigrationCheckpoint *checkpoint,
                                                const Cancellation &cancel,
                                                const MigrationProgressCallback &progress) {
    QSet<QString> targetKeys = objectKeys;
    if (targetKeys.isEmpty()) {
        for (const auto &e : previousErrors) {
            if (!e.resolvedManually)
                targetKeys.insert(e.objectKey);
        }
    }

    QHash<QString, int> prevRetryCounts;
    QHash<QString, MigrationPhase> prevFailurePhases;
    for (const auto &e : previousErrors) {
        if (!targetKeys.contains(e.objectKey))
            continue;
        prevRetryCounts[e.objectKey] = qMax(prevRetryCounts.value(e.objectKey, 0), e.retryCount);
        prevFailurePhases[e.objectKey] = e.phase;
    }

    QSet<QString> skipSchemaKeys;
    const ConnectionProfile scopedDst = scopedProfileForSchema(target, plan.targetSchema);
    std::unique_ptr<Database> dstDbHandle;

    for (auto &obj : plan.objects) {
        const QString dataKey = makeObjectKey(MigrationObjectKind::TableData, obj.schema, obj.name);
        const bool directHit = targetKeys.contains(obj.objectKey);
        const bool dataHit = (obj.kind == MigrationObjectKind::Table && targetKeys.contains(dataKey));
        bool subHit = false;
        if (obj.kind == MigrationObjectKind::Table) {
            for (auto &sub : obj.subObjects) {
                if (targetKeys.contains(sub.objectKey)) {
                    sub.selected = true;
                    subHit = true;
                }
            }
        }
        if (!directHit && !dataHit && !subHit)
            continue;

        obj.selected = true;
        if (dataHit)
            obj.migrateData = true;

        MigrationPhase failPhase = prevFailurePhases.value(obj.objectKey, MigrationPhase::SchemaCreate);
        if (dataHit || (!prevFailurePhases.contains(obj.objectKey) && prevFailurePhases.contains(dataKey)))
            failPhase = prevFailurePhases.value(dataKey, MigrationPhase::DataInsert);

        if (failPhase == MigrationPhase::DataInsert && obj.kind == MigrationObjectKind::Table && (directHit || dataHit)) {
            // Yashan-style recovery: clear target table data without dropping/recreating schema.
            skipSchemaKeys.insert(obj.objectKey);
            if (checkpoint) {
                checkpoint->completedObjects.insert(obj.objectKey);
                checkpoint->dataCompletedTables.remove(obj.objectKey);
                checkpoint->tables.remove(obj.objectKey);
            }
            try {
                if (!dstDbHandle)
                    dstDbHandle = openScopedTargetDatabase(target, plan.targetSchema, cancel).db;
                CatalogNode tblNode = obj.tablePlan.targetTable;
                const QString tgtName = obj.targetName.trimmed().isEmpty() ? obj.name : obj.targetName.trimmed();
                if (tblNode.object.isEmpty()) {
                    tblNode.kind = QStringLiteral("table");
                    tblNode.object = tblNode.name = tgtName;
                    if (isMySqlFamily(target.driver))
                        tblNode.database = effectiveSchemaName(target, plan.targetSchema);
                    else
                        tblNode.schema = effectiveSchemaName(target, plan.targetSchema);
                } else {
                    tblNode.object = tblNode.name = tgtName;
                }
                const QString qTarget = tableQualifiedName(scopedDst, tblNode);
                dstDbHandle->execute(QStringLiteral("DELETE FROM ") + qTarget, {}, cancel);
            } catch (const std::exception &) {
            }
        } else if (directHit) {
            if (checkpoint) {
                checkpoint->completedObjects.remove(obj.objectKey);
                checkpoint->dataCompletedTables.remove(obj.objectKey);
                checkpoint->tables.remove(obj.objectKey);
            }
        }
    }
    dstDbHandle.reset();

    return runMigrationTaskInternal(source, target, plan, options, &targetKeys, &prevRetryCounts, &skipSchemaKeys,
                                    checkpoint, cancel, {}, progress);
}


SingleObjectExecutionResult executeSingleObjectDdl(const ConnectionProfile &target, const QString &targetSchema,
                                                   const QString &ddl, MigrationObjectKind kind,
                                                   const QString &objectName, ObjectConflictPolicy conflict,
                                                   const Cancellation &cancel) {
    SingleObjectExecutionResult res;
    if (target.readOnly) {
        res.errorMessage = QStringLiteral("目标连接处于只读模式，禁止执行 DDL");
        return res;
    }
    if (ddl.trimmed().isEmpty()) {
        res.errorMessage = QStringLiteral("目标 DDL 为空");
        return res;
    }
    if (!hasExecutableSqlTokens(ddl, target.driver)) {
        res.errorMessage = QStringLiteral("目标 DDL 不包含可执行 SQL 语句（请勿将纯注释作为目标 DDL 执行）");
        return res;
    }

    const ConnectionProfile scopedDst = scopedProfileForSchema(target, targetSchema);
    try {
        auto dstConn = openScopedTargetDatabase(target, targetSchema, cancel);
        auto db = std::move(dstConn.db);
        if (conflict == ObjectConflictPolicy::Overwrite && !objectName.trimmed().isEmpty()) {
            if (targetObjectExists(*db, scopedDst, kind, targetSchema, objectName, cancel)) {
                const QString dropSql = buildDropObjectSql(scopedDst, kind, targetSchema, objectName);
                if (!dropSql.isEmpty()) db->executeDefinition(dropSql, {}, cancel);
            }
        }
        const QStringList stmts = splitExecutableStatements(ddl, kind, target.driver);
        if (stmts.isEmpty()) { res.errorMessage = QStringLiteral("目标 DDL 不包含可执行 SQL 语句"); return res; }
        QStringList executed;
        for (const QString &stmt : stmts) {
            executed.append(stmt);
            const QueryResult qr = db->executeDefinition(stmt, {}, cancel);
            if (qr.cancelled || (cancel && cancel->load())) { res.executedSql = executed.join(QStringLiteral(";\n")); res.errorMessage = QStringLiteral("执行已取消"); return res; }
            if (!qr.error.isEmpty()) {
                res.executedSql = stmt;
                res.errorCode = extractMigrationErrorCode(qr.error);
                res.errorMessage = dstConn.schemaSwitchWarning.isEmpty() ? qr.error : (qr.error + QStringLiteral("\n[WARN] ") + dstConn.schemaSwitchWarning);
                return res;
            }
        }
        res.ok = true;
        res.executedSql = executed.join(QStringLiteral(";\n"));
        return res;
    } catch (const std::exception &e) {
        res.executedSql = ddl.trimmed();
        res.errorMessage = QString::fromUtf8(e.what());
        res.errorCode = extractMigrationErrorCode(res.errorMessage);
        return res;
    }
}


} // namespace quesail
