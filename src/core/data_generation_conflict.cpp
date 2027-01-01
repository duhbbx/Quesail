// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_generation_conflict.hpp"

#include "quesail/data_edit.hpp"
#include "quesail/engine_dialect_profile.hpp"
#include "quesail/engine_registry.hpp"
#include "quesail/i18n.hpp"

#include <QRegularExpression>

namespace quesail {

bool isUniqueConstraintViolationError(const QString& error, DatabaseKind kind) {
    Q_UNUSED(kind);
    if (error.isEmpty())
        return false;
    const QString lower = error.toLower();
    // Dameng
    if (error.contains(QStringLiteral("唯一性约束")) ||
        lower.contains(QStringLiteral("violate unique")) ||
        lower.contains(QStringLiteral("[-6602]")) ||
        lower.contains(QStringLiteral("code=-6602")) ||
        lower.contains(QStringLiteral("sqlcode=-6602"))) {
        return true;
    }
    // PostgreSQL / openGauss / Kingbase / GaussDB / CockroachDB / YugabyteDB / Greenplum
    if (lower.contains(QStringLiteral("23505")) ||
        lower.contains(QStringLiteral("duplicate key")) ||
        lower.contains(QStringLiteral("unique constraint")) ||
        error.contains(QStringLiteral("唯一约束")) ||
        error.contains(QString::fromUtf8("\xe8\xbf\x9d\xe5\x8f\x8d\xe5\x94\xaf\xe4\xb8\x80"))) {
        return true;
    }
    static const QRegularExpression kPgZhDup(QString::fromUtf8("\xe9\x94\xae\xe5\x80\xbc.*\xe5\xb7\xb2\xe5\xad\x98\xe5\x9c\xa8"));
    if (kPgZhDup.match(error).hasMatch())
        return true;
    // MySQL / MariaDB / TiDB / OceanBase / Doris / StarRocks
    if (lower.contains(QStringLiteral("duplicate entry")) ||
        (lower.contains(QStringLiteral("1062")) && lower.contains(QStringLiteral("for key")))) {
        return true;
    }
    // Oracle / OceanBaseOracle
    if (lower.contains(QStringLiteral("ora-00001")))
        return true;
    // SQL Server
    if (lower.contains(QStringLiteral("violation of primary key")) ||
        lower.contains(QStringLiteral("violation of unique key")) ||
        lower.contains(QStringLiteral("cannot insert duplicate key")) ||
        lower.contains(QStringLiteral("error 2627")) ||
        lower.contains(QStringLiteral("error 2601"))) {
        return true;
    }
    // SQLite / DuckDB
    if (lower.contains(QStringLiteral("unique constraint failed")) ||
        lower.contains(QStringLiteral("primary key constraint failed"))) {
        return true;
    }
    // DB2 / Firebird / H2 / HSQLDB / Informix
    if (lower.contains(QStringLiteral("sql0803n")) ||
        lower.contains(QStringLiteral("sqlcode=-803")) ||
        lower.contains(QStringLiteral("violation of primary or unique key")) ||
        lower.contains(QStringLiteral("unique index or primary key violation")) ||
        lower.contains(QStringLiteral("duplicate value for a record with unique key"))) {
        return true;
    }
    // Teradata / Exasol
    if (lower.contains(QStringLiteral("duplicate unique prime key")) ||
        lower.contains(QStringLiteral("error 2801")) ||
        lower.contains(QStringLiteral("error 2802")) ||
        lower.contains(QStringLiteral("constraint violation - primary key"))) {
        return true;
    }
    return false;
}

QString extractViolatedConstraintName(const QString& error) {
    if (error.isEmpty())
        return {};
    static const QRegularExpression kDmConstraint(QStringLiteral(R"(唯一性约束(?:条件)?\[([^\]]+)\])"));
    if (const auto m = kDmConstraint.match(error); m.hasMatch())
        return m.captured(1).trimmed();

    static const QRegularExpression kPgConstraint(QStringLiteral(R"(unique constraint \"([^\"]+)\")"),
                                                  QRegularExpression::CaseInsensitiveOption);
    if (const auto m = kPgConstraint.match(error); m.hasMatch())
        return m.captured(1).trimmed();

    static const QRegularExpression kOracleConstraint(QStringLiteral(R"(ORA-00001:[^(]*\(([^)]+)\))"),
                                                      QRegularExpression::CaseInsensitiveOption);
    if (const auto m = kOracleConstraint.match(error); m.hasMatch())
        return m.captured(1).trimmed();

    static const QRegularExpression kMySqlKey(QStringLiteral(R"(for key '([^']+)')"),
                                              QRegularExpression::CaseInsensitiveOption);
    if (const auto m = kMySqlKey.match(error); m.hasMatch())
        return m.captured(1).trimmed();

    static const QRegularExpression kMssqlConstraint(QStringLiteral(R"(constraint '([^']+)')"),
                                                     QRegularExpression::CaseInsensitiveOption);
    if (const auto m = kMssqlConstraint.match(error); m.hasMatch())
        return m.captured(1).trimmed();

    static const QRegularExpression kSqliteCols(QStringLiteral(R"(UNIQUE constraint failed:\s*([^\n\r]+))"),
                                                QRegularExpression::CaseInsensitiveOption);
    if (const auto m = kSqliteCols.match(error); m.hasMatch())
        return m.captured(1).trimmed();

    return {};
}

} // namespace quesail

namespace quesail::generation {
namespace {

QueryResult runRaw(Database& db, const QString& sql, const Cancellation& cancel,
                   const QVector<QVariant>& args = {}) {
    if (cancel && cancel->load())
        fail(QStringLiteral("操作已停止"));
    QueryLimits limits;
    try {
        return args.isEmpty() ? db.execute(sql, limits, cancel)
                              : db.executeBound(sql, args, limits, cancel);
    } catch (const std::exception& e) {
        QueryResult res;
        if (cancel && cancel->load())
            res.cancelled = true;
        else
            res.error = QString::fromUtf8(e.what());
        return res;
    }
}

QString buildInsertSql(const BatchFlushContext& ctx, const QVector<PendingGeneratedRow>& rows) {
    if (ctx.emptyInsert) {
        return ctx.insertPrefix + (isMySqlFamily(ctx.driver)
            ? QStringLiteral(" () VALUES ()") : QStringLiteral(" DEFAULT VALUES"));
    }
    QStringList tuples;
    tuples.reserve(rows.size());
    for (const auto& r : rows)
        tuples.append(r.tupleSql);
    if (ctx.warehouse) {
        return ctx.insertPrefix + QStringLiteral(" (") + ctx.insertColumns.join(QStringLiteral(", ")) +
               QStringLiteral(") ") + tuples.join(QStringLiteral(" UNION ALL "));
    }
    return ctx.headerSql + tuples.join(QStringLiteral(", "));
}

QVector<QVariant> collectArgs(const QVector<PendingGeneratedRow>& rows) {
    QVector<QVariant> args;
    for (const auto& r : rows) {
        for (const auto& a : r.boundArgs)
            args.append(a);
    }
    return args;
}

void execOrThrow(const QueryResult& res) {
    if (res.cancelled)
        fail(QStringLiteral("操作已停止"));
    if (!res.error.isEmpty())
        fail(res.error);
}

void tryExecSavepoint(Database& db, const QString& sql, const Cancellation& cancel) {
    if (sql.isEmpty())
        return;
    QueryLimits limits;
    try {
        db.execute(sql, limits, cancel);
    } catch (...) {
    }
}

} // namespace

bool requiresSavepointOnStatementError(DatabaseKind driver) {
    return engineStatementErrorAbortsTransaction(driver);
}

bool supportsPreparedBatchGeneration(DatabaseKind driver, int insertColumnCount,
                                     bool warehouse, bool trino, bool phoenix) {
    if (insertColumnCount < 1 || insertColumnCount > 1024 || warehouse || trino || phoenix)
        return false;
    return usesOracleSql(driver) || usesSchemaOnlyJdbc(driver) || usesPostgresJdbcBindings(driver) ||
           driver == DatabaseKind::Db2 || isH2Family(driver) || driver == DatabaseKind::HsqlDb ||
           driver == DatabaseKind::Derby || driver == DatabaseKind::Snowflake ||
           driver == DatabaseKind::Teradata || driver == DatabaseKind::Vertica ||
           driver == DatabaseKind::Exasol || driver == DatabaseKind::SapHana ||
           driver == DatabaseKind::GBase8a;
}

int generationBatchSize(DatabaseKind driver, int insertColumnCount,
                        bool warehouse, bool trino, bool snowflake, bool phoenix) {
    Q_UNUSED(snowflake);
    if (warehouse || trino || driver == DatabaseKind::RisingWave)
        return 1000;
    if (insertColumnCount <= 0 || driver == DatabaseKind::Access || phoenix)
        return 1;
    if (supportsPreparedBatchGeneration(driver, insertColumnCount, warehouse, trino, phoenix))
        return std::max(1, std::min(500, 4096 / insertColumnCount));
    if (driver == DatabaseKind::SQLite)
        return std::max(1, std::min(250, 900 / insertColumnCount));
    return std::max(1, std::min(500, 2000 / insertColumnCount));
}

QString buildPreparedBatchInsertSql(DatabaseKind driver, const QString& prefix,
                                    const QStringList& insertColumns,
                                    const QStringList& preparedMarkers) {
    Q_UNUSED(driver);
    if (insertColumns.isEmpty() || insertColumns.size() != preparedMarkers.size())
        return {};
    return prefix + QStringLiteral(" (") + insertColumns.join(QStringLiteral(", ")) +
           QStringLiteral(") VALUES (") + preparedMarkers.join(QStringLiteral(", ")) + QLatin1Char(')');
}

QString preparedBatchMarker(DatabaseKind driver, bool isDate, bool isDateTime, bool hasTimeZone,
                            const QString& pgFallbackMarker) {
    if (usesOracleSql(driver) || usesSchemaOnlyJdbc(driver)) {
        if (isDate) return QStringLiteral("TO_DATE(?, 'YYYY-MM-DD')");
        if (isDateTime)
            return hasTimeZone ? QStringLiteral("TO_TIMESTAMP_TZ(?, 'YYYY-MM-DD HH24:MI:SS TZH:TZM')")
                               : QStringLiteral("TO_TIMESTAMP(?, 'YYYY-MM-DD HH24:MI:SS')");
        return QStringLiteral("?");
    }
    if (usesPostgresJdbcBindings(driver))
        return pgFallbackMarker;
    return QStringLiteral("?");
}

bool appendPreparedBatchArg(DatabaseKind driver, bool typedBind, bool isDateOrDateTime, bool isDecimal,
                            const QVariant& val, const TableColumn& column,
                            QVector<QVariant>& preparedArgs) {
    const bool useBind = (typedBind && !(usesSchemaOnlyJdbc(driver) && isDateOrDateTime)) ||
                         (driver == DatabaseKind::OceanBaseOracle && isDecimal);
    if (!useBind) {
        preparedArgs << val;
        return true;
    }
    const int before = int(preparedArgs.size());
    return bindDataColumn(preparedArgs, val, driver, column) == QLatin1String("?") &&
           int(preparedArgs.size()) == before + 1;
}

bool supportsSavepointForGeneration(DatabaseKind driver) {
    return engineSupportsSavepoints(driver);
}

QString savepointSql(DatabaseKind driver, const QString& name) {
    return engineSavepointSql(driver, name);
}

QString rollbackToSavepointSql(DatabaseKind driver, const QString& name) {
    return engineRollbackToSavepointSql(driver, name);
}

QString releaseSavepointSql(DatabaseKind driver, const QString& name) {
    return engineReleaseSavepointSql(driver, name);
}

ScopedGenerationSavepoint::ScopedGenerationSavepoint(Database& db,
                                                     DatabaseKind driver,
                                                     const QString& name,
                                                     bool active,
                                                     const Cancellation& cancel,
                                                     bool allowProbedStandard)
    : db_(&db), driver_(driver), name_(name), cancel_(cancel) {
    if (!active || !db_ || name_.isEmpty())
        return;
    QString sql;
    if (supportsSavepointForGeneration(driver_)) {
        sql = savepointSql(driver_, name_);
    } else if (allowProbedStandard && !EngineRegistry::instance().contains(driver_)) {
        sql = QStringLiteral("SAVEPOINT ") + name_;
        probedStandard_ = true;
    }
    if (sql.isEmpty())
        return;
    try {
        QueryLimits limits;
        limits.maxRows = 1;
        limits.maxBytes = 4096;
        limits.maxCellBytes = 256;
        const auto res = db_->execute(sql, limits, cancel_ ? cancel_ : cancellation());
        if (res.error.isEmpty() && !res.cancelled)
            armed_ = true;
    } catch (...) {
        armed_ = false;
    }
}

ScopedGenerationSavepoint::~ScopedGenerationSavepoint() {
    rollback();
}

void ScopedGenerationSavepoint::release() {
    if (!armed_ || !db_)
        return;
    armed_ = false;
    try {
        const QString sql = probedStandard_
            ? (QStringLiteral("RELEASE SAVEPOINT ") + name_)
            : releaseSavepointSql(driver_, name_);
        tryExecSavepoint(*db_, sql, cancel_ ? cancel_ : cancellation());
    } catch (...) {
    }
}

void ScopedGenerationSavepoint::rollback() {
    if (!armed_ || !db_)
        return;
    armed_ = false;
    try {
        const Cancellation tok = cancel_ ? cancel_ : cancellation();
        const QString rbSql = probedStandard_
            ? (QStringLiteral("ROLLBACK TO SAVEPOINT ") + name_)
            : rollbackToSavepointSql(driver_, name_);
        const QString relSql = probedStandard_
            ? (QStringLiteral("RELEASE SAVEPOINT ") + name_)
            : releaseSavepointSql(driver_, name_);
        tryExecSavepoint(*db_, rbSql, tok);
        tryExecSavepoint(*db_, relSql, tok);
    } catch (...) {
    }
}

namespace {
[[noreturn]] void failUniqueOrError(const QString& error, DatabaseKind driver) {
    const QString cName = extractViolatedConstraintName(error);
    if (!cName.isEmpty() && isUniqueConstraintViolationError(error, driver)) {
        fail(quesail::trText(QStringLiteral("%1（冲突约束：%2；可在“唯一冲突”中选择自动重生成重试或跳过冲突行）"))
                 .arg(error, cName));
    }
    fail(error);
}

void recoverBatchRows(const BatchFlushContext& ctx,
                      const QVector<PendingGeneratedRow>& batch,
                      bool needStmtSavepoint) {
    const QString spRow = QStringLiteral("qg_r");
    for (int i = 0; i < int(batch.size()); ++i) {
        if (ctx.cancel && (*ctx.cancel)->load())
            fail(QStringLiteral("操作已停止"));

        PendingGeneratedRow candidate = ctx.formatSingleRow
            ? ctx.formatSingleRow(batch.at(i).rawValues, batch.at(i).rowOrdinal)
            : batch.at(i);
        bool inserted = false;
        const int maxAttempts = (ctx.conflictPolicy == GenerationConflictPolicy::RegenerateRetry && ctx.buildRetryRow)
            ? std::max(1, ctx.maxRowRetries) : 0;

        for (int attempt = 0; attempt <= maxAttempts; ++attempt) {
            QVector<PendingGeneratedRow> single{candidate};
            if (needStmtSavepoint)
                tryExecSavepoint(*ctx.db, savepointSql(ctx.driver, spRow), *ctx.cancel);
            const auto rowRes = runRaw(*ctx.db, buildInsertSql(ctx, single), *ctx.cancel, collectArgs(single));
            if (rowRes.cancelled)
                fail(QStringLiteral("操作已停止"));
            if (rowRes.error.isEmpty()) {
                if (needStmtSavepoint)
                    tryExecSavepoint(*ctx.db, releaseSavepointSql(ctx.driver, spRow), *ctx.cancel);
                if (ctx.uniqueTracker)
                    ctx.uniqueTracker->record(candidate.rawValues);
                ++ctx.outcome->rows;
                inserted = true;
                break;
            }
            if (needStmtSavepoint)
                tryExecSavepoint(*ctx.db, rollbackToSavepointSql(ctx.driver, spRow), *ctx.cancel);
            if (!isUniqueConstraintViolationError(rowRes.error, ctx.driver))
                fail(rowRes.error);

            if (ctx.uniqueTracker)
                ctx.uniqueTracker->record(candidate.rawValues);

            if (attempt < maxAttempts && ctx.buildRetryRow && ctx.nextRetryOrdinal) {
                ++ctx.outcome->conflictRetries;
                const qint64 nextOrd = (*ctx.nextRetryOrdinal)++;
                candidate = ctx.buildRetryRow(nextOrd);
            }
        }
        if (!inserted)
            ++ctx.outcome->skippedRows;
    }
}
} // namespace

void flushBatchWithConflictRecovery(const BatchFlushContext& ctx,
                                    QVector<PendingGeneratedRow>& batch) {
    if (batch.isEmpty() || !ctx.db || !ctx.outcome)
        return;

    const bool canSavepoint = ctx.inTransaction && supportsSavepointForGeneration(ctx.driver);
    const bool abortsWithoutSavepoint = ctx.inTransaction &&
        requiresSavepointOnStatementError(ctx.driver) && !canSavepoint;
    const bool needStmtSavepoint = canSavepoint && requiresSavepointOnStatementError(ctx.driver);
    const bool recover = ctx.conflictPolicy != GenerationConflictPolicy::AbortRollback &&
                         !ctx.warehouse && !ctx.trino && !ctx.emptyInsert &&
                         !abortsWithoutSavepoint;

    if (ctx.warehouse || ctx.trino) {
        if (ctx.beginWrite)
            ctx.beginWrite();
        execOrThrow(runRaw(*ctx.db, buildInsertSql(ctx, batch), *ctx.cancel, collectArgs(batch)));
        ctx.outcome->rows += int(batch.size());
        batch.clear();
        return;
    }

    const QString spBatch = QStringLiteral("qg_b");

    // Fast path A: native prepared batch (JDBC addBatch/executeBatch or Oracle OCI array bind).
    const int expectedCols = int(ctx.insertColumns.size());
    const bool canTryPrepared = !ctx.preparedBatchSql.isEmpty() &&
                                (!ctx.preparedBatchSupported || *ctx.preparedBatchSupported) &&
                                !ctx.emptyInsert && int(batch.size()) >= 2 && expectedCols > 0;
    if (canTryPrepared) {
        bool argsValid = true;
        QVector<QVector<QVariant>> paramRows;
        paramRows.reserve(int(batch.size()));
        for (const auto& r : batch) {
            if (int(r.preparedArgs.size()) != expectedCols) {
                argsValid = false;
                break;
            }
            paramRows.append(r.preparedArgs);
        }
        if (argsValid) {
            // One batch savepoint guards partial rows on conflict recovery even on Oracle/Dameng.
            if (recover && canSavepoint)
                tryExecSavepoint(*ctx.db, savepointSql(ctx.driver, spBatch), *ctx.cancel);
            BatchExecutionResult batchRes;
            try {
                batchRes = ctx.db->executePreparedBatch(ctx.preparedBatchSql, paramRows, *ctx.cancel);
            } catch (const std::exception& e) {
                if (ctx.cancel && (*ctx.cancel)->load())
                    batchRes.cancelled = true;
                else {
                    batchRes.supported = true;
                    batchRes.failedIndex = 0;
                    batchRes.error = QString::fromUtf8(e.what());
                }
            }
            if (batchRes.cancelled)
                fail(QStringLiteral("操作已停止"));
            if (batchRes.supported) {
                if (batchRes.failedIndex < 0 && batchRes.error.isEmpty()) {
                    if (recover && canSavepoint)
                        tryExecSavepoint(*ctx.db, releaseSavepointSql(ctx.driver, spBatch), *ctx.cancel);
                    ctx.outcome->rows += int(batch.size());
                    batch.clear();
                    return;
                }
                if (!isUniqueConstraintViolationError(batchRes.error, ctx.driver) || !recover)
                    failUniqueOrError(batchRes.error, ctx.driver);
                if (canSavepoint)
                    tryExecSavepoint(*ctx.db, rollbackToSavepointSql(ctx.driver, spBatch), *ctx.cancel);
                recoverBatchRows(ctx, batch, needStmtSavepoint);
                if (canSavepoint)
                    tryExecSavepoint(*ctx.db, releaseSavepointSql(ctx.driver, spBatch), *ctx.cancel);
                batch.clear();
                return;
            }
            if (recover && canSavepoint) {
                if (!batchRes.error.isEmpty() && needStmtSavepoint)
                    tryExecSavepoint(*ctx.db, rollbackToSavepointSql(ctx.driver, spBatch), *ctx.cancel);
                tryExecSavepoint(*ctx.db, releaseSavepointSql(ctx.driver, spBatch), *ctx.cancel);
            }
            if (ctx.preparedBatchSupported)
                *ctx.preparedBatchSupported = false;
        }
    }

    // Fallback for engines without multi-row VALUES syntax when executePreparedBatch is unsupported.
    if (ctx.singleRowFallbackOnly && int(batch.size()) > 1) {
        if (recover) {
            recoverBatchRows(ctx, batch, needStmtSavepoint);
            batch.clear();
            return;
        }
        for (int i = 0; i < int(batch.size()); ++i) {
            if (ctx.cancel && (*ctx.cancel)->load())
                fail(QStringLiteral("操作已停止"));
            const PendingGeneratedRow singleRow = ctx.formatSingleRow
                ? ctx.formatSingleRow(batch.at(i).rawValues, batch.at(i).rowOrdinal)
                : batch.at(i);
            const QVector<PendingGeneratedRow> single{singleRow};
            const auto rowRes = runRaw(*ctx.db, buildInsertSql(ctx, single), *ctx.cancel, collectArgs(single));
            if (rowRes.cancelled)
                fail(QStringLiteral("操作已停止"));
            if (!rowRes.error.isEmpty())
                failUniqueOrError(rowRes.error, ctx.driver);
            ++ctx.outcome->rows;
        }
        batch.clear();
        return;
    }

    // Fast path B: execute entire multi-row VALUES batch (or single row) at once.
    if (recover && needStmtSavepoint)
        tryExecSavepoint(*ctx.db, savepointSql(ctx.driver, spBatch), *ctx.cancel);

    const auto fastRes = runRaw(*ctx.db, buildInsertSql(ctx, batch), *ctx.cancel, collectArgs(batch));
    if (fastRes.cancelled)
        fail(QStringLiteral("操作已停止"));
    if (fastRes.error.isEmpty()) {
        if (recover && needStmtSavepoint)
            tryExecSavepoint(*ctx.db, releaseSavepointSql(ctx.driver, spBatch), *ctx.cancel);
        ctx.outcome->rows += int(batch.size());
        batch.clear();
        return;
    }

    if (!isUniqueConstraintViolationError(fastRes.error, ctx.driver) || !recover)
        failUniqueOrError(fastRes.error, ctx.driver);

    if (needStmtSavepoint)
        tryExecSavepoint(*ctx.db, rollbackToSavepointSql(ctx.driver, spBatch), *ctx.cancel);
    recoverBatchRows(ctx, batch, needStmtSavepoint);
    if (needStmtSavepoint)
        tryExecSavepoint(*ctx.db, releaseSavepointSql(ctx.driver, spBatch), *ctx.cancel);
    batch.clear();
}

QString formatGenerationSummaryReport(qint64 insertedRows,
                                      qint64 conflictRetries,
                                      qint64 skippedRows) {
    if (conflictRetries == 0 && skippedRows == 0)
        return quesail::trText(QStringLiteral("已生成并写入 %1 行。")).arg(insertedRows);
    QStringList extras;
    if (conflictRetries > 0)
        extras.append(quesail::trText(QStringLiteral("冲突自动重生成 %1 次")).arg(conflictRetries));
    if (skippedRows > 0)
        extras.append(quesail::trText(QStringLiteral("跳过冲突 %1 行")).arg(skippedRows));
    return quesail::trText(QStringLiteral("已生成并写入 %1 行（%2）。"))
        .arg(insertedRows)
        .arg(extras.join(QStringLiteral("，")));
}

} // namespace quesail::generation
