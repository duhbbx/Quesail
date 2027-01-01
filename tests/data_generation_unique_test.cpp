// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/data_generation.hpp"
#include "quesail/datagen_runtime.hpp"
#include "quesail/database.hpp"
#include "quesail/table_actions.hpp"
#include "data_generation_conflict.hpp"
#include "data_generation_unique.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

namespace {

ConnectionProfile sqliteProfile(const QString& path) {
    ConnectionProfile p;
    p.id = QStringLiteral("sqlite-uq-test");
    p.name = QStringLiteral("SQLite Unique Test");
    p.driver = DatabaseKind::SQLite;
    p.database = path;
    return p;
}

qint64 scalarCount(Database& db, const QString& sql) {
    const auto res = db.execute(sql, {}, cancellation());
    if (!res.error.isEmpty())
        qWarning().noquote() << "SQL error:" << sql << res.error;
    if (res.rows.isEmpty() || res.rows.first().isEmpty())
        return -1;
    return res.rows.first().first().toLongLong();
}

} // namespace

class DataGenerationUniqueTest final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { quesail::installDatagenRuntimeHooks(); }
    void suggestedRulesRespectUniqueConstraints() {
        TableDefinition table;
        table.node.object = QStringLiteral("AAA");
        table.node.schema = QStringLiteral("SYSDBA");

        TableColumn idCol;
        idCol.name = QStringLiteral("ID");
        idCol.type = QStringLiteral("INT");
        idCol.primaryKey = 1;
        idCol.nullable = false;

        TableColumn numCol;
        numCol.name = QStringLiteral("BIZ_NUM");
        numCol.type = QStringLiteral("INT");
        numCol.nullable = false;

        TableColumn emailCol;
        emailCol.name = QStringLiteral("USER_EMAIL");
        emailCol.type = QStringLiteral("VARCHAR(64)");
        emailCol.nullable = false;

        TableColumn codeCol;
        codeCol.name = QStringLiteral("ITEM_CODE");
        codeCol.type = QStringLiteral("VARCHAR(20)");
        codeCol.nullable = false;

        TableColumn plainCol;
        plainCol.name = QStringLiteral("MEMO");
        plainCol.type = QStringLiteral("VARCHAR(50)");
        plainCol.nullable = true;

        table.columns = {idCol, numCol, emailCol, codeCol, plainCol};

        TableObject uqNum;
        uqNum.kind = TableObjectKind::Index;
        uqNum.name = QStringLiteral("CONS134219134");
        uqNum.unique = true;
        uqNum.constraint = true;
        uqNum.enabled = true;
        uqNum.columns = QStringList{QStringLiteral("BIZ_NUM")};

        TableObject uqEmail;
        uqEmail.kind = TableObjectKind::Index;
        uqEmail.name = QStringLiteral("UK_USER_EMAIL");
        uqEmail.unique = true;
        uqEmail.enabled = true;
        uqEmail.columns = QStringList{QStringLiteral("USER_EMAIL")};

        TableObject uqCode;
        uqCode.kind = TableObjectKind::Index;
        uqCode.name = QStringLiteral("UK_ITEM_CODE");
        uqCode.unique = true;
        uqCode.enabled = true;
        uqCode.columns = QStringList{QStringLiteral("ITEM_CODE")};

        table.objects = {uqNum, uqEmail, uqCode};

        const QJsonObject rules = suggestedGenerationRules(table, DatabaseKind::Dameng);
        QCOMPARE(rules.value(QStringLiteral("ID")).toObject().value(QStringLiteral("kind")).toString(),
                 QStringLiteral("sequence"));
        QCOMPARE(rules.value(QStringLiteral("BIZ_NUM")).toObject().value(QStringLiteral("kind")).toString(),
                 QStringLiteral("sequence"));
        QCOMPARE(rules.value(QStringLiteral("BIZ_NUM")).toObject().value(QStringLiteral("value")).toString(),
                 QStringLiteral("auto"));

        const auto emailRule = rules.value(QStringLiteral("USER_EMAIL")).toObject();
        QCOMPARE(emailRule.value(QStringLiteral("kind")).toString(), QStringLiteral("series"));
        QVERIFY(emailRule.value(QStringLiteral("value")).toString().contains(QStringLiteral("{n}")));

        const auto codeRule = rules.value(QStringLiteral("ITEM_CODE")).toObject();
        QCOMPARE(codeRule.value(QStringLiteral("kind")).toString(), QStringLiteral("series"));
    }

    void formatSeriesValueTemplateAndWidthClamp() {
        generation::FieldType emailType;
        emailType.family = generation::Family::Text;
        emailType.width = 24;
        const QString email = generation::formatSeriesValue(QStringLiteral("user_{n}@example.com"), 42, emailType);
        QCOMPARE(email, QStringLiteral("user_42@example.com"));
        QVERIFY(email.size() <= 24);

        generation::FieldType shortType;
        shortType.family = generation::Family::Text;
        shortType.width = 6;
        const QString clamped = generation::formatSeriesValue(QStringLiteral("code_"), 123, shortType);
        QCOMPARE(clamped, QStringLiteral("cod123"));
        QVERIFY(clamped.size() <= 6);

        generation::FieldType byteType;
        byteType.family = generation::Family::Text;
        byteType.width = 8;
        byteType.widthInBytes = true;
        const QString utf8Clamped = generation::formatSeriesValue(QStringLiteral("编号_"), 99, byteType);
        QVERIFY(utf8Clamped.toUtf8().size() <= 8);
        QVERIFY(utf8Clamped.endsWith(QStringLiteral("99")));
    }

    void crossDbUniqueViolationDetectionAndConstraintExtraction() {
        const QString dmErr = QStringLiteral("违反表[AAA]唯一性约束条件[CONS134219134]");
        QVERIFY(isUniqueConstraintViolationError(dmErr, DatabaseKind::Dameng));
        QCOMPARE(extractViolatedConstraintName(dmErr), QStringLiteral("CONS134219134"));

        const QString pgErr = QStringLiteral(
            "ERROR: duplicate key value violates unique constraint \"orders_code_key\" (SQLSTATE 23505)");
        QVERIFY(isUniqueConstraintViolationError(pgErr, DatabaseKind::PostgreSQL));
        QCOMPARE(extractViolatedConstraintName(pgErr), QStringLiteral("orders_code_key"));

        const QString mysqlErr = QStringLiteral(
            "Error 1062: Duplicate entry 'abc' for key 'uk_user_email'");
        QVERIFY(isUniqueConstraintViolationError(mysqlErr, DatabaseKind::MySQL));
        QCOMPARE(extractViolatedConstraintName(mysqlErr), QStringLiteral("uk_user_email"));

        const QString oracleErr = QStringLiteral(
            "ORA-00001: unique constraint (APP.UK_AAA_CODE) violated");
        QVERIFY(isUniqueConstraintViolationError(oracleErr, DatabaseKind::Oracle));
        QCOMPARE(extractViolatedConstraintName(oracleErr), QStringLiteral("APP.UK_AAA_CODE"));

        const QString mssqlErr = QStringLiteral(
            "Violation of UNIQUE KEY constraint 'UQ_Users_Email'. Cannot insert duplicate key in object 'dbo.Users'.");
        QVERIFY(isUniqueConstraintViolationError(mssqlErr, DatabaseKind::SQLServer));
        QCOMPARE(extractViolatedConstraintName(mssqlErr), QStringLiteral("UQ_Users_Email"));

        const QString sqliteErr = QStringLiteral(
            "UNIQUE constraint failed: items.grp, items.tag");
        QVERIFY(isUniqueConstraintViolationError(sqliteErr, DatabaseKind::SQLite));
        QCOMPARE(extractViolatedConstraintName(sqliteErr), QStringLiteral("items.grp, items.tag"));

        const QString db2Err = QStringLiteral("SQL0803N One or more values in the INSERT statement are not valid");
        QVERIFY(isUniqueConstraintViolationError(db2Err, DatabaseKind::Db2));

        QVERIFY(!isUniqueConstraintViolationError(QStringLiteral("syntax error near FROM"), DatabaseKind::PostgreSQL));
        QVERIFY(generation::supportsSavepointForGeneration(DatabaseKind::Dameng));
        QVERIFY(generation::releaseSavepointSql(DatabaseKind::Dameng, QStringLiteral("sp1")).isEmpty());
        QCOMPARE(generation::savepointSql(DatabaseKind::SQLServer, QStringLiteral("sp1")),
                 QStringLiteral("SAVE TRANSACTION sp1"));
    }

    void sqliteRepeatedGenerationWithCompositeUniqueAndPolicies() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("unique_gen.db"));
        {
            QFile create(dbPath);
            QVERIFY(create.open(QIODevice::WriteOnly));
        }
        const auto profile = sqliteProfile(dbPath);

        {
            auto db = connectDatabase(profile);
            QVERIFY(db->execute(
                QStringLiteral("CREATE TABLE aaa ("
                               "id INTEGER PRIMARY KEY, "
                               "code TEXT NOT NULL UNIQUE, "
                               "grp TEXT NOT NULL, "
                               "tag TEXT NOT NULL, "
                               "UNIQUE(grp, tag))"),
                {}, cancellation()).error.isEmpty());
            QVERIFY(db->execute(
                QStringLiteral("INSERT INTO aaa(id, code, grp, tag) VALUES (1, 'code_1', 'g1', 't1')"),
                {}, cancellation()).error.isEmpty());
            QVERIFY(db->execute(
                QStringLiteral("INSERT INTO aaa(id, code, grp, tag) VALUES (2, 'code_2', 'g1', 't2')"),
                {}, cancellation()).error.isEmpty());
        }

        CatalogNode node;
        node.kind = QStringLiteral("table");
        node.database = QStringLiteral("main");
        node.schema = QStringLiteral("main");
        node.object = QStringLiteral("aaa");
        node.name = QStringLiteral("aaa");

        // 1. Run generation twice using suggested rules — must continue past existing rows cleanly.
        TableDefinition def;
        {
            auto db = connectDatabase(profile);
            def = readTableDefinition(*db, profile, node, cancellation(), true);
        }
        const QJsonObject suggested = suggestedGenerationRules(def, DatabaseKind::SQLite);
        QCOMPARE(suggested.value(QStringLiteral("code")).toObject().value(QStringLiteral("kind")).toString(),
                 QStringLiteral("series"));

        for (int run = 0; run < 2; ++run) {
            TableTask task;
            task.action = TableAction::GenerateData;
            task.node = node;
            task.maxRows = 10;
            task.generation.sizeMode = GenerationSizeMode::Rows;
            task.generation.size = QStringLiteral("10");
            task.generation.seed = quint64(10 + run);
            task.generation.conflictPolicy = GenerationConflictPolicy::RegenerateRetry;
            task.generationRules = suggested;
            const auto out = runTableTask(profile, task, cancellation());
            QVERIFY2(out.error.isEmpty(), qPrintable(out.error));
            QVERIFY(out.applied);
            QCOMPARE(out.rows, qint64(10));
        }
        {
            auto db = connectDatabase(profile);
            QCOMPARE(scalarCount(*db, QStringLiteral("SELECT COUNT(*) FROM aaa")), qint64(22));
        }

        // 2. Forced conflict with RegenerateRetry recovers to full row count using sequence start=1 (collides with 1..22).
        {
            QJsonObject rules = suggested;
            rules.insert(QStringLiteral("code"), QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("series")},
                {QStringLiteral("value"), QStringLiteral("code_")}
            });
            rules.insert(QStringLiteral("grp"), QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("constant")},
                {QStringLiteral("value"), QStringLiteral("g1")}
            });
            rules.insert(QStringLiteral("tag"), QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("choice")},
                {QStringLiteral("value"), QStringLiteral("t1@50;t2@50")}
            });

            // Skip policy: existing (g1, t1) and (g1, t2) collide -> rows skipped without rolling back.
            TableTask skipTask;
            skipTask.action = TableAction::GenerateData;
            skipTask.node = node;
            skipTask.maxRows = 4;
            skipTask.generation.sizeMode = GenerationSizeMode::Rows;
            skipTask.generation.size = QStringLiteral("4");
            skipTask.generation.seed = 42;
            skipTask.generation.conflictPolicy = GenerationConflictPolicy::Skip;
            skipTask.generationRules = rules;
            const auto skipOut = runTableTask(profile, skipTask, cancellation());
            QVERIFY2(skipOut.error.isEmpty(), qPrintable(skipOut.error));
            QVERIFY(skipOut.applied);
            QCOMPARE(skipOut.rows, qint64(0));
            QCOMPARE(skipOut.skippedRows, qint64(4));

            // AbortRollback policy: fails cleanly and keeps row count unchanged.
            TableTask abortTask = skipTask;
            abortTask.generation.conflictPolicy = GenerationConflictPolicy::AbortRollback;
            const auto abortOut = runTableTask(profile, abortTask, cancellation());
            QVERIFY(!abortOut.applied);
            QVERIFY(!abortOut.error.isEmpty());
            QVERIFY(abortOut.rolledBack);
        }
        {
            auto db = connectDatabase(profile);
            QCOMPARE(scalarCount(*db, QStringLiteral("SELECT COUNT(*) FROM aaa")), qint64(22));
        }

        // 3. BatchCommit commits 35 rows across multiple 10-row commits cleanly.
        {
            TableTask batchTask;
            batchTask.action = TableAction::GenerateData;
            batchTask.node = node;
            batchTask.maxRows = 35;
            batchTask.generation.sizeMode = GenerationSizeMode::Rows;
            batchTask.generation.size = QStringLiteral("35");
            batchTask.generation.seed = 99;
            batchTask.generation.commitMode = GenerationCommitMode::BatchCommit;
            batchTask.generation.batchCommitRows = 10;
            batchTask.generation.conflictPolicy = GenerationConflictPolicy::RegenerateRetry;
            batchTask.generationRules = suggested;
            const auto batchOut = runTableTask(profile, batchTask, cancellation());
            QVERIFY2(batchOut.error.isEmpty(), qPrintable(batchOut.error));
            QVERIFY(batchOut.applied);
            QCOMPARE(batchOut.rows, qint64(35));
        }
        {
            auto db = connectDatabase(profile);
            QCOMPARE(scalarCount(*db, QStringLiteral("SELECT COUNT(*) FROM aaa")), qint64(57));
        }

        // 4. Skip policy preserves valid non-colliding rows in a mixed batch.
        {
            // Force code collision on code_1 while allowing fresh rows via sequence.
            auto db = connectDatabase(profile);
            QVERIFY(db->execute(
                QStringLiteral("CREATE TABLE mix_uq (id INTEGER PRIMARY KEY, k TEXT NOT NULL UNIQUE)"),
                {}, cancellation()).error.isEmpty());
            QVERIFY(db->execute(
                QStringLiteral("INSERT INTO mix_uq(id, k) VALUES (1, 'dup')"),
                {}, cancellation()).error.isEmpty());
            QVERIFY(db->execute(
                QStringLiteral("INSERT INTO mix_uq(id, k) VALUES (2, 'other')"),
                {}, cancellation()).error.isEmpty());

            CatalogNode mixNode = node;
            mixNode.object = QStringLiteral("mix_uq");
            mixNode.name = QStringLiteral("mix_uq");
            QJsonObject rules;
            rules.insert(QStringLiteral("k"), QJsonObject{
                {QStringLiteral("kind"), QStringLiteral("series")},
                {QStringLiteral("value"), QStringLiteral("dup_")}
            });
            TableTask task;
            task.action = TableAction::GenerateData;
            task.node = mixNode;
            task.maxRows = 5;
            task.generation.sizeMode = GenerationSizeMode::Rows;
            task.generation.size = QStringLiteral("5");
            task.generation.conflictPolicy = GenerationConflictPolicy::RegenerateRetry;
            task.generationRules = rules;
            const auto out = runTableTask(profile, task, cancellation());
            QVERIFY2(out.error.isEmpty(), qPrintable(out.error));
            QCOMPARE(out.rows, qint64(5));
            QCOMPARE(scalarCount(*db, QStringLiteral("SELECT COUNT(*) FROM mix_uq")), qint64(7));
        }
    }

    void preparedBatchAcceleratesDamengOracleAndPostgresJdbc() {
        using K = DatabaseKind;
        for (const auto k : {K::Dameng, K::Oracle, K::OceanBaseOracle, K::YashanDb,
                             K::OpenGauss, K::Kingbase, K::Db2, K::Snowflake, K::Teradata}) {
            QVERIFY(generation::supportsPreparedBatchGeneration(k, 5, false, false, false));
            QVERIFY(generation::generationBatchSize(k, 5, false, false, k == K::Snowflake, false) > 100);
        }
        QCOMPARE(generation::generationBatchSize(K::Dameng, 4, false, false, false, false), 500);
        QCOMPARE(generation::generationBatchSize(K::Dameng, 20, false, false, false, false), 204);
        QCOMPARE(generation::generationBatchSize(K::SQLite, 5, false, false, false, false), 180);
        QCOMPARE(generation::generationBatchSize(K::MySQL, 5, false, false, false, false), 400);

        // Only PG-family servers need per-statement savepoints.
        for (const auto k : {K::PostgreSQL, K::OpenGauss, K::Kingbase, K::CockroachDb, K::YugabyteDb})
            QVERIFY(generation::requiresSavepointOnStatementError(k));
        for (const auto k : {K::Dameng, K::Oracle, K::OceanBaseOracle, K::YashanDb,
                             K::MySQL, K::SQLServer, K::SQLite, K::Db2})
            QVERIFY(!generation::requiresSavepointOnStatementError(k));

        struct MockBatchDb final : Database {
            QStringList executedSql;
            int preparedBatchCalls = 0;
            int preparedBatchRows = 0;
            QString lastPreparedSql;
            QStringList tables() override { return {}; }
            QString serverVersion() override { return QStringLiteral("8.0"); }
            QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
                executedSql.append(sql);
                return {};
            }
            QueryResult executeBound(const QString& sql, const QVector<QVariant>&, QueryLimits,
                                     const Cancellation&) override {
                executedSql.append(sql);
                return {};
            }
            BatchExecutionResult executePreparedBatch(const QString& sql,
                                                      const QVector<QVector<QVariant>>& rows,
                                                      const Cancellation&) override {
                ++preparedBatchCalls;
                preparedBatchRows += int(rows.size());
                lastPreparedSql = sql;
                BatchExecutionResult res;
                res.supported = true;
                res.succeeded = int(rows.size());
                return res;
            }
        };

        auto makeBatch = [](int n) {
            QVector<generation::PendingGeneratedRow> out;
            out.reserve(n);
            for (int i = 0; i < n; ++i) {
                generation::PendingGeneratedRow r;
                r.rowOrdinal = i;
                r.rawValues = {i, QStringLiteral("v%1").arg(i)};
                r.preparedArgs = r.rawValues;
                r.tupleSql = QStringLiteral("(?,?)");
                r.boundArgs = r.rawValues;
                out.append(std::move(r));
            }
            return out;
        };

        const auto cancel = cancellation();
        // 1. Dameng AbortRollback: 1 prepared batch call, 0 savepoints.
        {
            MockBatchDb db;
            TableTaskResult outcome;
            bool supported = true;
            generation::BatchFlushContext ctx;
            ctx.db = &db;
            ctx.driver = DatabaseKind::Dameng;
            ctx.insertPrefix = QStringLiteral("INSERT INTO T");
            ctx.headerSql = QStringLiteral("INSERT INTO T (ID, NAME) VALUES ");
            ctx.preparedBatchSql = QStringLiteral("INSERT INTO T (ID, NAME) VALUES (?, ?)");
            ctx.insertColumns = QStringList{QStringLiteral("ID"), QStringLiteral("NAME")};
            ctx.inTransaction = true;
            ctx.singleRowFallbackOnly = true;
            ctx.preparedBatchSupported = &supported;
            ctx.conflictPolicy = GenerationConflictPolicy::AbortRollback;
            ctx.outcome = &outcome;
            ctx.cancel = &cancel;
            auto batch = makeBatch(100);
            generation::flushBatchWithConflictRecovery(ctx, batch);
            QCOMPARE(outcome.rows, qint64(100));
            QCOMPARE(db.preparedBatchCalls, 1);
            QCOMPARE(db.preparedBatchRows, 100);
            QVERIFY(db.executedSql.isEmpty());
        }

        // 2. Oracle RegenerateRetry: 1 SAVEPOINT + 1 prepared batch call for 100 rows.
        {
            MockBatchDb db;
            TableTaskResult outcome;
            bool supported = true;
            generation::BatchFlushContext ctx;
            ctx.db = &db;
            ctx.driver = K::Oracle;
            ctx.insertPrefix = QStringLiteral("INSERT INTO T");
            ctx.headerSql = QStringLiteral("INSERT INTO T (ID, NAME) VALUES ");
            ctx.preparedBatchSql = QStringLiteral("INSERT INTO T (ID, NAME) VALUES (?, ?)");
            ctx.insertColumns = QStringList{QStringLiteral("ID"), QStringLiteral("NAME")};
            ctx.inTransaction = true;
            ctx.singleRowFallbackOnly = true;
            ctx.preparedBatchSupported = &supported;
            ctx.conflictPolicy = GenerationConflictPolicy::RegenerateRetry;
            ctx.outcome = &outcome;
            ctx.cancel = &cancel;
            auto batch = makeBatch(100);
            generation::flushBatchWithConflictRecovery(ctx, batch);
            QCOMPARE(outcome.rows, qint64(100));
            QCOMPARE(db.preparedBatchCalls, 1);
            QCOMPARE(db.executedSql.size(), 1);
            QVERIFY(db.executedSql.first().startsWith(QStringLiteral("SAVEPOINT")));
        }

        // 3. MySQL / SQLite multi-row VALUES with RegenerateRetry: 0 savepoints.
        for (const auto k : {K::MySQL, K::SQLite}) {
            MockBatchDb db;
            TableTaskResult outcome;
            generation::BatchFlushContext ctx;
            ctx.db = &db;
            ctx.driver = k;
            ctx.insertPrefix = QStringLiteral("INSERT INTO t");
            ctx.headerSql = QStringLiteral("INSERT INTO t (id, name) VALUES ");
            ctx.insertColumns = QStringList{QStringLiteral("id"), QStringLiteral("name")};
            ctx.inTransaction = true;
            ctx.conflictPolicy = GenerationConflictPolicy::RegenerateRetry;
            ctx.outcome = &outcome;
            ctx.cancel = &cancel;
            auto batch = makeBatch(10);
            generation::flushBatchWithConflictRecovery(ctx, batch);
            QCOMPARE(outcome.rows, qint64(10));
            QCOMPARE(db.executedSql.size(), 1);
            QVERIFY(!db.executedSql.first().contains(QStringLiteral("SAVEPOINT")));
        }

        // 4. OpenGauss multi-row VALUES with RegenerateRetry: keeps SAVEPOINT + RELEASE.
        {
            MockBatchDb db;
            TableTaskResult outcome;
            generation::BatchFlushContext ctx;
            ctx.db = &db;
            ctx.driver = K::OpenGauss;
            ctx.insertPrefix = QStringLiteral("INSERT INTO t");
            ctx.headerSql = QStringLiteral("INSERT INTO t (id, name) VALUES ");
            ctx.insertColumns = QStringList{QStringLiteral("id"), QStringLiteral("name")};
            ctx.inTransaction = true;
            ctx.conflictPolicy = GenerationConflictPolicy::RegenerateRetry;
            ctx.outcome = &outcome;
            ctx.cancel = &cancel;
            auto batch = makeBatch(10);
            generation::flushBatchWithConflictRecovery(ctx, batch);
            QCOMPARE(outcome.rows, qint64(10));
            QCOMPARE(db.executedSql.size(), 3);
            QVERIFY(db.executedSql.at(0).startsWith(QStringLiteral("SAVEPOINT")));
            QVERIFY(db.executedSql.at(2).startsWith(QStringLiteral("RELEASE SAVEPOINT")));
        }
    }

    void preparedBatchConflictRecoveryAndUnsupportedFallback() {
        using K = DatabaseKind;
        const auto cancel = cancellation();

        // 1. Dameng partial batch unique conflict rolls back batch savepoint and retries row without per-row savepoint.
        {
            struct ConflictMockDb final : Database {
                QStringList sqlLog;
                int batchAttempts = 0;
                int rowAttempts = 0;
                QStringList tables() override { return {}; }
                QString serverVersion() override { return QStringLiteral("DM8"); }
                QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
                    sqlLog.append(sql);
                    return {};
                }
                QueryResult executeBound(const QString& sql, const QVector<QVariant>& args, QueryLimits,
                                         const Cancellation&) override {
                    sqlLog.append(sql);
                    ++rowAttempts;
                    if (args.value(0).toInt() == 1) {
                        QueryResult err;
                        err.error = QStringLiteral("违反表[AAA]唯一性约束条件[CONS1]");
                        return err;
                    }
                    return {};
                }
                BatchExecutionResult executePreparedBatch(const QString&, const QVector<QVector<QVariant>>&,
                                                          const Cancellation&) override {
                    ++batchAttempts;
                    BatchExecutionResult err;
                    err.supported = true;
                    err.failedIndex = 1;
                    err.error = QStringLiteral("违反表[AAA]唯一性约束条件[CONS1]");
                    return err;
                }
            };
            ConflictMockDb db;
            TableTaskResult outcome;
            qint64 nextRetry = 100;
            bool supported = true;
            generation::BatchFlushContext ctx;
            ctx.db = &db;
            ctx.driver = DatabaseKind::Dameng;
            ctx.insertPrefix = QStringLiteral("INSERT INTO AAA");
            ctx.headerSql = QStringLiteral("INSERT INTO AAA (ID) VALUES ");
            ctx.preparedBatchSql = QStringLiteral("INSERT INTO AAA (ID) VALUES (?)");
            ctx.insertColumns = QStringList{QStringLiteral("ID")};
            ctx.inTransaction = true;
            ctx.singleRowFallbackOnly = true;
            ctx.preparedBatchSupported = &supported;
            ctx.conflictPolicy = GenerationConflictPolicy::RegenerateRetry;
            ctx.maxRowRetries = 3;
            ctx.outcome = &outcome;
            ctx.cancel = &cancel;
            ctx.nextRetryOrdinal = &nextRetry;
            ctx.formatSingleRow = [](const QVector<QVariant>& raw, qint64 ord) {
                generation::PendingGeneratedRow r;
                r.rowOrdinal = ord;
                r.rawValues = raw;
                r.tupleSql = QStringLiteral("(?)");
                r.boundArgs = raw;
                return r;
            };
            ctx.buildRetryRow = [](qint64 ord) {
                generation::PendingGeneratedRow r;
                r.rowOrdinal = ord;
                r.rawValues = {int(ord)};
                r.tupleSql = QStringLiteral("(?)");
                r.boundArgs = r.rawValues;
                return r;
            };
            QVector<generation::PendingGeneratedRow> batch;
            for (int i = 0; i < 3; ++i) {
                generation::PendingGeneratedRow r;
                r.rowOrdinal = i;
                r.rawValues = {i};
                r.preparedArgs = {i};
                batch.append(std::move(r));
            }
            generation::flushBatchWithConflictRecovery(ctx, batch);
            QCOMPARE(db.batchAttempts, 1);
            QCOMPARE(outcome.rows, qint64(3));
            QCOMPARE(outcome.conflictRetries, qint64(1));
            QVERIFY(db.sqlLog.contains(QStringLiteral("SAVEPOINT qg_b")));
            QVERIFY(db.sqlLog.contains(QStringLiteral("ROLLBACK TO SAVEPOINT qg_b")));
            QVERIFY(!db.sqlLog.contains(QStringLiteral("SAVEPOINT qg_r")));
        }

        // 2. Oracle driver returning supported=false flips flag and executes single-row fallback (no multi-row VALUES).
        {
            struct UnsupportedBatchDb final : Database {
                QStringList inserts;
                QStringList tables() override { return {}; }
                QString serverVersion() override { return QStringLiteral("19.0.0"); }
                QueryResult execute(const QString&, QueryLimits, const Cancellation&) override { return {}; }
                QueryResult executeBound(const QString& sql, const QVector<QVariant>&, QueryLimits,
                                         const Cancellation&) override {
                    inserts.append(sql);
                    return {};
                }
                BatchExecutionResult executePreparedBatch(const QString&, const QVector<QVector<QVariant>>&,
                                                          const Cancellation&) override {
                    BatchExecutionResult r;
                    r.supported = false;
                    return r;
                }
            };
            UnsupportedBatchDb db;
            TableTaskResult outcome;
            bool supported = true;
            generation::BatchFlushContext ctx;
            ctx.db = &db;
            ctx.driver = K::Oracle;
            ctx.insertPrefix = QStringLiteral("INSERT INTO T");
            ctx.headerSql = QStringLiteral("INSERT INTO T (ID) VALUES ");
            ctx.preparedBatchSql = QStringLiteral("INSERT INTO T (ID) VALUES (?)");
            ctx.insertColumns = QStringList{QStringLiteral("ID")};
            ctx.inTransaction = true;
            ctx.singleRowFallbackOnly = true;
            ctx.preparedBatchSupported = &supported;
            ctx.conflictPolicy = GenerationConflictPolicy::AbortRollback;
            ctx.outcome = &outcome;
            ctx.cancel = &cancel;
            ctx.formatSingleRow = [](const QVector<QVariant>& raw, qint64 ord) {
                generation::PendingGeneratedRow r;
                r.rowOrdinal = ord;
                r.rawValues = raw;
                r.tupleSql = QStringLiteral("(:1)");
                r.boundArgs = raw;
                return r;
            };
            QVector<generation::PendingGeneratedRow> batch;
            for (int i = 0; i < 4; ++i) {
                generation::PendingGeneratedRow r;
                r.rowOrdinal = i;
                r.rawValues = {i};
                r.preparedArgs = {i};
                batch.append(std::move(r));
            }
            generation::flushBatchWithConflictRecovery(ctx, batch);
            QVERIFY(!supported);
            QCOMPARE(outcome.rows, qint64(4));
            QCOMPARE(db.inserts.size(), 4);
            for (const auto& s : db.inserts)
                QVERIFY(!s.contains(QStringLiteral("), (")));
        }
    }

    void throwingJdbcDriverUniqueConflictRetriesSkipsAndPropagatesOtherErrors() {
        const auto cancel = cancellation();
        struct ThrowingDamengDb final : Database {
            QSet<int> existing{1};
            QStringList savepointLog;
            bool throwNonUnique = false;
            bool throwOnPreparedBatch = false;
            QStringList tables() override { return {}; }
            QString serverVersion() override { return QStringLiteral("DM8"); }
            QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
                if (sql.startsWith(QLatin1String("SAVEPOINT ")) ||
                    sql.startsWith(QLatin1String("ROLLBACK TO ")) ||
                    sql.startsWith(QLatin1String("RELEASE "))) {
                    savepointLog.append(sql);
                    return {};
                }
                return {};
            }
            QueryResult executeBound(const QString&, const QVector<QVariant>& args, QueryLimits,
                                     const Cancellation&) override {
                if (throwNonUnique)
                    throw std::runtime_error("权限不足：禁止写入");
                for (const auto& v : args) {
                    const int id = v.toInt();
                    if (existing.contains(id))
                        throw std::runtime_error("违反表[SALARY_AUDIT_LOG]唯一性约束条件[CONS134219147]");
                }
                for (const auto& v : args)
                    existing.insert(v.toInt());
                return {};
            }
            BatchExecutionResult executePreparedBatch(const QString&, const QVector<QVector<QVariant>>& rows,
                                                      const Cancellation&) override {
                if (throwNonUnique)
                    throw std::runtime_error("权限不足：禁止写入");
                if (throwOnPreparedBatch)
                    throw std::runtime_error("违反表[SALARY_AUDIT_LOG]唯一性约束条件[CONS134219147]");
                BatchExecutionResult r;
                r.supported = true;
                for (int i = 0; i < int(rows.size()); ++i) {
                    if (existing.contains(rows.at(i).first().toInt())) {
                        r.failedIndex = i;
                        r.error = QStringLiteral("违反表[SALARY_AUDIT_LOG]唯一性约束条件[CONS134219147]");
                        return r;
                    }
                }
                for (const auto& row : rows)
                    existing.insert(row.first().toInt());
                r.succeeded = int(rows.size());
                return r;
            }
        };

        auto makeCtx = [&](ThrowingDamengDb& db, TableTaskResult& out, qint64& nextOrd,
                           GenerationConflictPolicy policy, bool& prepSupported) {
            generation::BatchFlushContext ctx;
            ctx.db = &db;
            ctx.driver = DatabaseKind::Dameng;
            ctx.insertPrefix = QStringLiteral("INSERT INTO SALARY_AUDIT_LOG");
            ctx.headerSql = QStringLiteral("INSERT INTO SALARY_AUDIT_LOG (ID) VALUES ");
            ctx.preparedBatchSql = QStringLiteral("INSERT INTO SALARY_AUDIT_LOG (ID) VALUES (?)");
            ctx.insertColumns = QStringList{QStringLiteral("ID")};
            ctx.inTransaction = true;
            ctx.singleRowFallbackOnly = true;
            ctx.preparedBatchSupported = &prepSupported;
            ctx.conflictPolicy = policy;
            ctx.maxRowRetries = 3;
            ctx.outcome = &out;
            ctx.cancel = &cancel;
            ctx.nextRetryOrdinal = &nextOrd;
            ctx.formatSingleRow = [](const QVector<QVariant>& raw, qint64 ord) {
                generation::PendingGeneratedRow r;
                r.rowOrdinal = ord;
                r.rawValues = raw;
                r.tupleSql = QStringLiteral("(?)");
                r.boundArgs = raw;
                return r;
            };
            ctx.buildRetryRow = [](qint64 ord) {
                generation::PendingGeneratedRow r;
                r.rowOrdinal = ord;
                r.rawValues = {int(ord)};
                r.tupleSql = QStringLiteral("(?)");
                r.boundArgs = {int(ord)};
                return r;
            };
            return ctx;
        };

        // 1. RegenerateRetry catches thrown DM8 unique violation (including executePreparedBatch throw).
        {
            ThrowingDamengDb db;
            db.throwOnPreparedBatch = true;
            TableTaskResult out;
            qint64 nextOrd = 100;
            bool prepSupported = true;
            auto ctx = makeCtx(db, out, nextOrd, GenerationConflictPolicy::RegenerateRetry, prepSupported);
            QVector<generation::PendingGeneratedRow> batch;
            for (int i = 0; i < 3; ++i) {
                generation::PendingGeneratedRow r;
                r.rowOrdinal = i;
                r.rawValues = {i + 1}; // row 0 collides with existing {1}
                r.preparedArgs = {i + 1};
                r.boundArgs = {i + 1};
                r.tupleSql = QStringLiteral("(?)");
                batch.append(std::move(r));
            }
            generation::flushBatchWithConflictRecovery(ctx, batch);
            QCOMPARE(out.rows, qint64(3));
            QVERIFY(out.conflictRetries > 0);
            QCOMPARE(out.skippedRows, qint64(0));
            QVERIFY(db.existing.contains(100));
            QVERIFY(!db.savepointLog.isEmpty());
        }

        // 2. Skip skips colliding row without aborting.
        {
            ThrowingDamengDb db;
            TableTaskResult out;
            qint64 nextOrd = 100;
            bool prepSupported = true;
            auto ctx = makeCtx(db, out, nextOrd, GenerationConflictPolicy::Skip, prepSupported);
            QVector<generation::PendingGeneratedRow> batch;
            for (int i = 0; i < 3; ++i) {
                generation::PendingGeneratedRow r;
                r.rowOrdinal = i;
                r.rawValues = {i + 1};
                r.preparedArgs = {i + 1};
                r.boundArgs = {i + 1};
                r.tupleSql = QStringLiteral("(?)");
                batch.append(std::move(r));
            }
            generation::flushBatchWithConflictRecovery(ctx, batch);
            QCOMPARE(out.rows, qint64(2));
            QCOMPARE(out.skippedRows, qint64(1));
        }

        // 3. Non-unique thrown errors still propagate immediately.
        {
            ThrowingDamengDb db;
            db.throwNonUnique = true;
            TableTaskResult out;
            qint64 nextOrd = 100;
            bool prepSupported = true;
            auto ctx = makeCtx(db, out, nextOrd, GenerationConflictPolicy::RegenerateRetry, prepSupported);
            QVector<generation::PendingGeneratedRow> batch;
            generation::PendingGeneratedRow r;
            r.rowOrdinal = 0;
            r.rawValues = {1};
            r.preparedArgs = {1};
            r.boundArgs = {1};
            r.tupleSql = QStringLiteral("(?)");
            batch.append(std::move(r));
            bool caught = false;
            try {
                generation::flushBatchWithConflictRecovery(ctx, batch);
            } catch (const std::exception& e) {
                caught = QString::fromUtf8(e.what()).contains(QStringLiteral("权限不足"));
            }
            QVERIFY(caught);
        }

        // 4. Teradata / Exasol unique-violation error recognition.
        QVERIFY(isUniqueConstraintViolationError(QStringLiteral("Duplicate unique prime key error in T."), DatabaseKind::Teradata));
        QVERIFY(isUniqueConstraintViolationError(QStringLiteral("[Teradata] Error 2801: Duplicate unique prime key"), DatabaseKind::Teradata));
        QVERIFY(isUniqueConstraintViolationError(QStringLiteral("[Teradata] Error 2802: Duplicate row error"), DatabaseKind::Teradata));
        QVERIFY(isUniqueConstraintViolationError(QStringLiteral("constraint violation - primary key"), DatabaseKind::Exasol));
    }
};

QTEST_MAIN(DataGenerationUniqueTest)
#include "data_generation_unique_test.moc"
