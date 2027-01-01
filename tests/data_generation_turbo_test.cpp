// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_generation_conflict.hpp"
#include "data_generation_pushdown.hpp"
#include "data_generation_scale.hpp"
#include "data_generation_unique.hpp"
#include "quesail/data_generation.hpp"
#include "quesail/data_generation_turbo.hpp"
#include "quesail/datagen_runtime.hpp"
#include "quesail/database.hpp"
#include "quesail/driver_traits.hpp"
#include "quesail/table_actions.hpp"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTemporaryDir>
#include <QtTest/QtTest>
#include <atomic>
#include <stdexcept>

using namespace quesail;

namespace {

ConnectionProfile sqliteProfile(const QString &path) {
    QFile f(path);
    if (!f.exists()) {
        (void)f.open(QIODevice::WriteOnly);
        f.close();
    }
    ConnectionProfile p;
    p.id = QStringLiteral("sqlite-turbo-test");
    p.name = QStringLiteral("SQLite Turbo Test");
    p.driver = DatabaseKind::SQLite;
    p.database = path;
    return p;
}

TableDefinition makeSimpleTable(const QString &schema, const QString &name) {
    TableDefinition t;
    t.node.kind = QStringLiteral("table");
    t.node.schema = schema;
    t.node.object = name;
    t.node.name = name;

    TableColumn cId;
    cId.name = QStringLiteral("id");
    cId.type = QStringLiteral("INTEGER");
    cId.primaryKey = 1;
    cId.nullable = false;

    TableColumn cCode;
    cCode.name = QStringLiteral("code");
    cCode.type = QStringLiteral("VARCHAR(64)");
    cCode.nullable = false;

    TableColumn cScore;
    cScore.name = QStringLiteral("score");
    cScore.type = QStringLiteral("INTEGER");
    cScore.nullable = false;

    TableColumn cStatus;
    cStatus.name = QStringLiteral("status");
    cStatus.type = QStringLiteral("VARCHAR(16)");
    cStatus.nullable = false;

    TableColumn cDay;
    cDay.name = QStringLiteral("biz_date");
    cDay.type = QStringLiteral("DATE");
    cDay.nullable = false;

    t.columns = {cId, cCode, cScore, cStatus, cDay};
    return t;
}

QJsonObject makePushdownRules() {
    QJsonObject rules;
    rules.insert(QStringLiteral("id"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("sequence")},
                                                   {QStringLiteral("value"), QStringLiteral("1")}});
    rules.insert(QStringLiteral("code"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("series")},
                                                     {QStringLiteral("value"), QStringLiteral("ORD_")}});
    rules.insert(QStringLiteral("score"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("number")},
                                                      {QStringLiteral("value"), QStringLiteral("10..99")}});
    rules.insert(QStringLiteral("status"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("choice")},
                                                       {QStringLiteral("value"), QStringLiteral("NEW@50;PAID@30;DONE@20")}});
    rules.insert(QStringLiteral("biz_date"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("temporal")},
                                                         {QStringLiteral("value"), QStringLiteral("2025-01-01..2025-12-31")}});
    return rules;
}

class MockBulkDatabase final : public Database, private IBulkIngest {
public:
    bool supportBulk = true;
    bool failOnChunk = false;
    bool cancelAfterFirst = false;
    qint64 maxChunkBytesSeen = 0;
    int chunkCount = 0;
    QByteArray capturedCsv;
    QStringList executedSql;

    void *queryTrait(DriverTraitId id) override {
        return id == DriverTraitId::BulkIngest ? static_cast<IBulkIngest *>(this) : nullptr;
    }
    BulkIngestFormat preferredBulkIngestFormat() const override {
        return BulkIngestFormat::Csv;
    }
    BulkIngestResult ingestCsvStream(const BulkIngestRequest &,
                                     const BulkChunkProducer &producer,
                                     const Cancellation &cancel) override {
        BulkIngestResult res;
        res.engineLabel = QStringLiteral("Mock COPY IN");
        if (!supportBulk) {
            res.supported = false;
            return res;
        }
        res.supported = true;
        qint64 lines = 0;
        while (true) {
            if (cancel && cancel->load()) {
                res.cancelled = true;
                return res;
            }
            const QByteArray chunk = producer();
            if (chunk.isEmpty())
                break;
            ++chunkCount;
            if (qint64(chunk.size()) > maxChunkBytesSeen)
                maxChunkBytesSeen = qint64(chunk.size());
            if (failOnChunk) {
                res.error = QStringLiteral("simulated copy failure");
                return res;
            }
            capturedCsv.append(chunk);
            lines += chunk.count('\n');
            if (cancelAfterFirst && cancel)
                cancel->store(true);
        }
        res.rowsInserted = lines;
        return res;
    }

    QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
        executedSql.append(sql);
        QueryResult r;
        r.affectedRows = 1;
        return r;
    }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return QStringLiteral("mock-1.0"); }
    TransactionState transactionState() const override { return TransactionState::Idle; }
};

class StrictPgTransactionMockDb final : public Database, private IBulkIngest {
public:
    struct SavepointFrame {
        QString name;
        qint64 insertedRows = 0;
        bool aborted = false;
    };

    bool inTx = false;
    bool txAborted = false;
    qint64 insertedRows = 0;
    QVector<SavepointFrame> savepoints;
    QStringList executedSql;
    int copyInCalls = 0;
    int preparedBatchCalls = 0;
    int sawAbortedErrorCount = 0;

    bool rejectSetLocal = false;
    bool failBaselineSelect = false;
    bool failPushdownInsert = false;
    bool failPushdownAfterPartial = false;
    QString copyInError;
    QString standardInsertError;
    bool failPreparedBatchOnce = false;
    int preparedBatchFailCount = 0;
    bool preparedBatchSupported = true;
    int pushdownChunkCount = 0;

    static QString abortedMsg() {
        return QStringLiteral("ERROR: current transaction is aborted, commands ignored until end of transaction block, firstChar[P]");
    }

    void *queryTrait(DriverTraitId id) override {
        return id == DriverTraitId::BulkIngest ? static_cast<IBulkIngest *>(this) : nullptr;
    }
    BulkIngestFormat preferredBulkIngestFormat() const override {
        return BulkIngestFormat::Csv;
    }

    BulkIngestResult ingestCsvStream(const BulkIngestRequest &,
                                     const BulkChunkProducer &producer,
                                     const Cancellation &) override {
        ++copyInCalls;
        BulkIngestResult res;
        res.engineLabel = QStringLiteral("Mock COPY IN");
        res.supported = true;
        if (inTx && txAborted) {
            ++sawAbortedErrorCount;
            res.error = abortedMsg();
            return res;
        }
        qint64 rows = 0;
        while (true) {
            const QByteArray chunk = producer();
            if (chunk.isEmpty())
                break;
            if (!copyInError.isEmpty()) {
                if (inTx)
                    txAborted = true;
                res.error = copyInError;
                return res;
            }
            rows += chunk.count('\n');
        }
        insertedRows += rows;
        res.rowsInserted = rows;
        return res;
    }

    BatchExecutionResult executePreparedBatch(const QString &,
                                              const QVector<QVector<QVariant>> &rows,
                                              const Cancellation &) override {
        ++preparedBatchCalls;
        BatchExecutionResult res;
        if (!preparedBatchSupported) {
            res.supported = false;
            return res;
        }
        res.supported = true;
        if (inTx && txAborted) {
            ++sawAbortedErrorCount;
            res.error = abortedMsg();
            res.failedIndex = 0;
            return res;
        }
        if (failPreparedBatchOnce && preparedBatchFailCount == 0) {
            ++preparedBatchFailCount;
            if (inTx)
                txAborted = true;
            res.error = QStringLiteral("ERROR: duplicate key value violates unique constraint \"customers_pkey\"");
            res.failedIndex = 0;
            return res;
        }
        if (!standardInsertError.isEmpty()) {
            if (inTx)
                txAborted = true;
            res.error = standardInsertError;
            res.failedIndex = 0;
            return res;
        }
        insertedRows += int(rows.size());
        res.succeeded = int(rows.size());
        return res;
    }

    QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
        executedSql.append(sql);
        QueryResult r;
        const QString trimmed = sql.trimmed();
        const QString upper = trimmed.toUpper();

        if (upper == QStringLiteral("BEGIN")) {
            inTx = true;
            txAborted = false;
            savepoints.clear();
            return r;
        }
        if (upper == QStringLiteral("COMMIT")) {
            if (inTx && txAborted) {
                ++sawAbortedErrorCount;
                r.error = abortedMsg();
            }
            inTx = false;
            txAborted = false;
            savepoints.clear();
            return r;
        }
        if (upper == QStringLiteral("ROLLBACK")) {
            inTx = false;
            txAborted = false;
            savepoints.clear();
            return r;
        }
        if (upper.startsWith(QStringLiteral("SAVEPOINT "))) {
            if (inTx && txAborted) {
                ++sawAbortedErrorCount;
                r.error = abortedMsg();
                return r;
            }
            const QString name = trimmed.mid(10).trimmed();
            savepoints.append(SavepointFrame{name, insertedRows, txAborted});
            return r;
        }
        if (upper.startsWith(QStringLiteral("ROLLBACK TO SAVEPOINT "))) {
            const QString name = trimmed.mid(22).trimmed();
            for (int i = int(savepoints.size()) - 1; i >= 0; --i) {
                if (savepoints.at(i).name.compare(name, Qt::CaseInsensitive) == 0) {
                    insertedRows = savepoints.at(i).insertedRows;
                    txAborted = savepoints.at(i).aborted;
                    savepoints.resize(i + 1);
                    return r;
                }
            }
            r.error = QStringLiteral("ERROR: savepoint \"%1\" does not exist").arg(name);
            return r;
        }
        if (upper.startsWith(QStringLiteral("RELEASE SAVEPOINT "))) {
            const QString name = trimmed.mid(18).trimmed();
            for (int i = int(savepoints.size()) - 1; i >= 0; --i) {
                if (savepoints.at(i).name.compare(name, Qt::CaseInsensitive) == 0) {
                    savepoints.resize(i);
                    return r;
                }
            }
            r.error = QStringLiteral("ERROR: savepoint \"%1\" does not exist").arg(name);
            return r;
        }

        if (inTx && txAborted) {
            ++sawAbortedErrorCount;
            r.error = abortedMsg();
            return r;
        }

        if (upper.startsWith(QStringLiteral("SET ")) && rejectSetLocal) {
            if (inTx)
                txAborted = true;
            r.error = QStringLiteral("ERROR: permission denied to set parameter \"synchronous_commit\"");
            return r;
        }
        if (upper.startsWith(QStringLiteral("SELECT ")) && failBaselineSelect) {
            if (inTx)
                txAborted = true;
            r.error = QStringLiteral("ERROR: permission denied for table customers");
            return r;
        }
        if (upper.startsWith(QStringLiteral("INSERT "))) {
            const bool isPushdown = upper.contains(QStringLiteral("GENERATE_SERIES"));
            if (isPushdown) {
                ++pushdownChunkCount;
                if (failPushdownInsert && (!failPushdownAfterPartial || pushdownChunkCount >= 2)) {
                    if (inTx)
                        txAborted = true;
                    r.error = QStringLiteral("ERROR: function generate_series error on chunk %1").arg(pushdownChunkCount);
                    return r;
                }
                insertedRows += failPushdownAfterPartial ? 200000 : 1000;
                r.affectedRows = failPushdownAfterPartial ? 200000 : 1000;
                return r;
            }
            if (!standardInsertError.isEmpty()) {
                if (inTx)
                    txAborted = true;
                r.error = standardInsertError;
                return r;
            }
            insertedRows += 1;
            r.affectedRows = 1;
            return r;
        }
        r.affectedRows = 1;
        return r;
    }

    QStringList tables() override { return {}; }
    QString serverVersion() override { return QStringLiteral("openGauss 5.0 mock"); }
    TransactionState transactionState() const override {
        if (!inTx)
            return TransactionState::Idle;
        return txAborted ? TransactionState::Failed : TransactionState::Active;
    }
};

qint64 scalarCount(Database &db, const QString &sql) {
    const auto res = db.execute(sql, {}, cancellation());
    if (!res.error.isEmpty()) {
        qWarning().noquote() << "SQL error:" << sql << res.error;
        return -1;
    }
    if (res.rows.isEmpty() || res.rows.first().isEmpty())
        return -1;
    return res.rows.first().first().toLongLong();
}

} // namespace

class DataGenerationTurboTest final : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { quesail::installDatagenRuntimeHooks(); }
    void testDeterministicUniqueCodec() {
        constexpr quint64 kRows = 200000;
        constexpr quint64 kDomain = 1000000;
        QSet<quint64> seenIds;
        seenIds.reserve(int(kRows));
        for (quint64 i = 0; i < kRows; ++i) {
            const quint64 v1 = DeterministicUniqueCodec::permute64(i, kDomain, 42);
            const quint64 v2 = DeterministicUniqueCodec::permute64(i, kDomain, 42);
            QCOMPARE(v1, v2);
            QVERIFY(v1 < kDomain);
            QVERIFY(!seenIds.contains(v1));
            seenIds.insert(v1);
        }
        QCOMPARE(seenIds.size(), int(kRows));

        QSet<QString> seenTexts;
        seenTexts.reserve(50000);
        for (quint64 i = 0; i < 50000; ++i) {
            const QString code = DeterministicUniqueCodec::encodeUniqueText(i, 12345, QStringLiteral("U_"), 10, false);
            QVERIFY(code.size() <= 10);
            QVERIFY(code.startsWith(QStringLiteral("U_")));
            QVERIFY(!seenTexts.contains(code));
            seenTexts.insert(code);
        }
        QCOMPARE(seenTexts.size(), 50000);

        const QVector<quint64> cards = {100, 100, 10};
        QSet<QString> seenComp;
        seenComp.reserve(50000);
        for (quint64 i = 0; i < 50000; ++i) {
            const auto tuple = DeterministicUniqueCodec::decomposeCartesian(i, 999, cards);
            QCOMPARE(tuple.size(), 3);
            QVERIFY(tuple.at(0) < 100 && tuple.at(1) < 100 && tuple.at(2) < 10);
            const QString key = QStringLiteral("%1:%2:%3").arg(tuple.at(0)).arg(tuple.at(1)).arg(tuple.at(2));
            QVERIFY(!seenComp.contains(key));
            seenComp.insert(key);
        }
        QCOMPARE(seenComp.size(), 50000);
    }

    void testServerSidePushdownPlanAndSql() {
        const auto rules = makePushdownRules();
        struct Case {
            DatabaseKind kind;
            QString schema;
            QString expectedSnippet;
        };
        const QVector<Case> cases = {
            {DatabaseKind::PostgreSQL, QStringLiteral("public"), QStringLiteral("generate_series(")},
            {DatabaseKind::OpenGauss, QStringLiteral("public"), QStringLiteral("generate_series(")},
            {DatabaseKind::ClickHouse, QStringLiteral("default"), QStringLiteral("numbers(")},
            {DatabaseKind::Oracle, QStringLiteral("HR"), QStringLiteral("CONNECT BY LEVEL")},
            {DatabaseKind::Dameng, QStringLiteral("SYSDBA"), QStringLiteral("CONNECT BY LEVEL")},
            {DatabaseKind::MySQL, QStringLiteral("test"), QStringLiteral("CROSS JOIN")},
            {DatabaseKind::SQLServer, QStringLiteral("dbo"), QStringLiteral("DATEADD(day,")},
            {DatabaseKind::SQLite, QString(), QStringLiteral("date('2025-01-01'")},
            {DatabaseKind::Db2, QStringLiteral("DB2INST1"), QStringLiteral("SYSIBM.SYSDUMMY1")},
        };
        for (int i = 0; i < int(cases.size()); ++i) {
            const auto &c = cases.at(i);
            const TableDefinition table = makeSimpleTable(c.schema, QStringLiteral("orders"));
            const auto plan = planServerSidePushdown(table, c.kind, rules, 50000, 77, true);
            QVERIFY2(plan.eligible, qPrintable(QStringLiteral("kind=%1 reason=%2").arg(int(c.kind)).arg(plan.reason)));
            QVERIFY(!plan.sampleChunkSql.isEmpty());
            const QString sql = plan.sampleChunkSql.first();
            QVERIFY2(sql.contains(c.expectedSnippet, Qt::CaseInsensitive),
                     qPrintable(QStringLiteral("missing '%1' in SQL: %2").arg(c.expectedSnippet, sql)));
            if (c.kind == DatabaseKind::Oracle || c.kind == DatabaseKind::Dameng)
                QVERIFY(sql.contains(QStringLiteral("/*+ APPEND */")));
        }

        // Unsupported rule (regex / foreign) must cleanly report eligible = false.
        QJsonObject regexRules = rules;
        regexRules.insert(QStringLiteral("code"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("regex")},
                                                             {QStringLiteral("value"), QStringLiteral("[A-Z]{4}")}});
        const auto rejected = planServerSidePushdown(makeSimpleTable(QString(), QStringLiteral("orders")),
                                                     DatabaseKind::PostgreSQL, regexRules, 10000, 1, false);
        QVERIFY(!rejected.eligible);
        QVERIFY(!rejected.reason.isEmpty());
    }

    void testServerSidePushdownEndToEndSqlite() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("pushdown.sqlite"));
        const auto profile = sqliteProfile(dbPath);
        auto db = connectDatabase(profile);
        QVERIFY(db->execute(QStringLiteral(
            "CREATE TABLE orders (id INTEGER PRIMARY KEY, code TEXT NOT NULL, "
            "score INTEGER NOT NULL, status TEXT NOT NULL, biz_date TEXT NOT NULL)"),
            {}, cancellation()).error.isEmpty());

        const TableDefinition table = makeSimpleTable(QString(), QStringLiteral("orders"));
        const QJsonObject rules = makePushdownRules();
        qint64 inserted = 0;
        QString err;
        QString strategy;
        int progressCalls = 0;
        qint64 lastDone = 0;
        const bool ok = executeServerSidePushdown(
            *db, table, DatabaseKind::SQLite, rules, 50000, 123, false, cancellation(),
            [&](qint64 done, qint64 total) {
                ++progressCalls;
                QVERIFY(done >= lastDone);
                QCOMPARE(total, qint64(50000));
                lastDone = done;
            },
            inserted, err, strategy);
        QVERIFY2(ok, qPrintable(err));
        QCOMPARE(inserted, qint64(50000));
        QVERIFY(progressCalls >= 1);
        QVERIFY(!strategy.isEmpty());
        QCOMPARE(scalarCount(*db, QStringLiteral("SELECT COUNT(*) FROM orders")), qint64(50000));
        QCOMPARE(scalarCount(*db, QStringLiteral("SELECT COUNT(DISTINCT id) FROM orders")), qint64(50000));
        QCOMPARE(scalarCount(*db, QStringLiteral("SELECT COUNT(*) FROM orders WHERE score < 10 OR score > 99")), qint64(0));

        // Verify cancellation aborts cleanly before inserting.
        auto preCancelled = cancellation();
        preCancelled->store(true);
        qint64 cancelInserted = 0;
        const bool cancelOk = executeServerSidePushdown(
            *db, table, DatabaseKind::SQLite, rules, 10000, 1, false, preCancelled, {},
            cancelInserted, err, strategy);
        QVERIFY(cancelOk);
        QCOMPARE(cancelInserted, qint64(0));
    }

    void testSqliteNativeBulkIngestEndToEnd() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("bulkingest.sqlite"));
        const auto profile = sqliteProfile(dbPath);
        auto db = connectDatabase(profile);
        QVERIFY(db->execute(QStringLiteral(
            "CREATE TABLE items (id INTEGER PRIMARY KEY, val REAL, label TEXT, payload BLOB)"),
            {}, cancellation()).error.isEmpty());

        auto *bulk = static_cast<IBulkIngest *>(db->queryTrait(DriverTraitId::BulkIngest));
        QVERIFY(bulk != nullptr);
        QCOMPARE(bulk->preferredBulkIngestFormat(), BulkIngestFormat::TypedRows);

        BulkIngestRequest req;
        req.qualifiedTable = QStringLiteral("\"items\"");
        req.table = QStringLiteral("items");
        req.columns = QStringList{QStringLiteral("id"), QStringLiteral("val"), QStringLiteral("label"), QStringLiteral("payload")};
        req.quotedColumns = QStringList{QStringLiteral("\"id\""), QStringLiteral("\"val\""), QStringLiteral("\"label\""), QStringLiteral("\"payload\"")};
        req.format = BulkIngestFormat::TypedRows;

        qint64 emitted = 0;
        const qint64 total = 20000;
        const auto res = bulk->ingestRowBatches(req, [&](QVector<QVector<QVariant>> &outRows, int maxBatch) -> bool {
            if (emitted >= total) return false;
            const int take = int(qMin<qint64>(maxBatch, total - emitted));
            for (int i = 0; i < take; ++i) {
                const qint64 id = ++emitted;
                QVector<QVariant> row;
                row.append(id);
                if (id % 5 == 0) row.append(QVariant());
                else row.append(double(id) * 0.25);
                row.append(QStringLiteral("中文_%1").arg(id));
                row.append(QByteArray::fromHex("DEADBEEF"));
                outRows.append(std::move(row));
            }
            return true;
        }, cancellation());
        QVERIFY(res.supported);
        QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        QCOMPARE(res.rowsInserted, total);
        QCOMPARE(scalarCount(*db, QStringLiteral("SELECT COUNT(*) FROM items")), total);
        QCOMPARE(scalarCount(*db, QStringLiteral("SELECT COUNT(*) FROM items WHERE val IS NULL")), total / 5);

        const auto check = db->execute(QStringLiteral("SELECT label, payload FROM items WHERE id = 1"), {}, cancellation());
        QCOMPARE(check.rows.size(), 1);
        QCOMPARE(check.rows.first().at(0).toString(), QStringLiteral("中文_1"));
        QCOMPARE(check.rows.first().at(1).toByteArray(), QByteArray::fromHex("DEADBEEF"));

        // End-to-end through runTableTask with GenerationEngineMode::StreamingBulk
        QVERIFY(db->execute(QStringLiteral("DELETE FROM items"), {}, cancellation()).error.isEmpty());
        TableTask task;
        task.action = TableAction::GenerateData;
        task.node.kind = QStringLiteral("table");
        task.node.object = QStringLiteral("items");
        task.generation.sizeMode = GenerationSizeMode::Rows;
        task.generation.size = QStringLiteral("5000");
        task.generation.seed = 42;
        task.generation.engineMode = GenerationEngineMode::StreamingBulk;
        task.generationRules.insert(QStringLiteral("id"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("sequence")},
                                                                       {QStringLiteral("value"), QStringLiteral("1")}});
        const auto taskRes = runTableTask(profile, task, cancellation());
        QVERIFY2(taskRes.error.isEmpty(), qPrintable(taskRes.error));
        QCOMPARE(taskRes.rows, qint64(5000));
        QCOMPARE(scalarCount(*db, QStringLiteral("SELECT COUNT(*) FROM items")), qint64(5000));
    }

    void testMockCsvBulkIngestAndFallback() {
        // Verify RFC-4180 CSV escaping
        QByteArray csvRow;
        QVector<QVariant> fields;
        fields.append(QVariant(42));
        fields.append(QVariant());
        fields.append(QVariant(QStringLiteral("a,b\"c\nd")));
        fields.append(QVariant(QStringLiteral("plain")));
        generation::appendCsvRowUtf8(csvRow, fields, "\\N");
        QCOMPARE(csvRow, QByteArray("42,\\N,\"a,b\"\"c\nd\",plain\n"));

        // Verify streaming chunk bounds & MockBulkDatabase capture
        MockBulkDatabase mockDb;
        TableDefinition table = makeSimpleTable(QStringLiteral("public"), QStringLiteral("events"));
        QJsonObject rules = makePushdownRules();
        generation::TurboGenerationContext ctx;
        ctx.db = &mockDb;
        ctx.table = &table;
        ctx.rules = &rules;
        ctx.driver = DatabaseKind::PostgreSQL;
        ctx.totalRows = 10000;
        ctx.seed = 7;
        ctx.insertColumns = QStringList{QStringLiteral("id"), QStringLiteral("code")};
        ctx.insertIndices = {0, 1};
        ctx.engineMode = GenerationEngineMode::StreamingBulk;
        ctx.parallelWorkers = 1;
        ctx.singleTransaction = true;
        ctx.generateRow = [](qint64 ord, generation::Random &) {
            QVector<QVariant> r;
            r.append(ord + 1);
            r.append(QStringLiteral("C,%1").arg(ord));
            return r;
        };
        const auto res = generation::tryRunTurboGeneration(ctx, {});
        QVERIFY(res.handled);
        QCOMPARE(res.rowsInserted, qint64(10000));
        QVERIFY(mockDb.chunkCount >= 1);
        QVERIFY(mockDb.maxChunkBytesSeen <= 600 * 1024);
        QCOMPARE(qint64(mockDb.capturedCsv.count('\n')), qint64(10000));

        // When driver reports supported=false, tryRunTurboGeneration must gracefully return handled=false.
        mockDb.supportBulk = false;
        const auto fallback = generation::tryRunTurboGeneration(ctx, {});
        QVERIFY(!fallback.handled);
    }

    void testParallelShardedGeneration() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("shard.sqlite"));
        const auto profile = sqliteProfile(dbPath);
        // Use PostgreSQL driver flag in TurboGenerationContext only to trigger shard splitting,
        // while shard callback writes disjoint ordinals directly into SQLite (verifying shard math & error propagation).
        TableDefinition table = makeSimpleTable(QString(), QStringLiteral("shard_items"));
        QJsonObject rules = makePushdownRules();
        MockBulkDatabase coordinatorDb;

        generation::TurboGenerationContext ctx;
        ctx.db = &coordinatorDb;
        ctx.profile = &profile;
        ctx.table = &table;
        ctx.rules = &rules;
        ctx.driver = DatabaseKind::Dameng; // non-embedded, non-IBulkIngest triggers runShardFallback
        ctx.totalRows = 10000;
        ctx.seed = 55;
        ctx.insertColumns = QStringList{QStringLiteral("id")};
        ctx.insertIndices = {0};
        ctx.engineMode = GenerationEngineMode::ParallelBatch;
        ctx.parallelWorkers = 4;
        auto cancel = cancellation();
        ctx.cancel = &cancel;

        std::mutex seenMu;
        QSet<qint64> seenOrdinals;
        int shardCalls = 0;
        qint64 lastReported = 0;
        GenerationProgress prog = [&](qint64 done, qint64 total) {
            QVERIFY(done >= lastReported);
            QCOMPARE(total, qint64(10000));
            lastReported = done;
        };
        ctx.progress = &prog;

        const auto res = generation::tryRunTurboGeneration(
            ctx,
            [&](const ConnectionProfile &, const TableDefinition &, qint64 start, qint64 count,
                quint64, bool, const Cancellation &, std::atomic<qint64> &sharedDone, qint64 &outInserted) {
                std::lock_guard<std::mutex> lk(seenMu);
                ++shardCalls;
                for (qint64 i = 0; i < count; ++i) {
                    const qint64 ord = start + i;
                    QVERIFY(!seenOrdinals.contains(ord));
                    seenOrdinals.insert(ord);
                }
                sharedDone.fetch_add(count);
                outInserted = count;
            });
        QVERIFY(res.handled);
        QCOMPARE(shardCalls, 4);
        QCOMPARE(res.rowsInserted, qint64(10000));
        QCOMPARE(seenOrdinals.size(), 10000);

        // Verify worker exception is propagated (not masked by worker setting cancel=true).
        auto errCancel = cancellation();
        ctx.cancel = &errCancel;
        bool caught = false;
        QString errMsg;
        try {
            generation::tryRunTurboGeneration(
                ctx,
                [](const ConnectionProfile &, const TableDefinition &, qint64 start, qint64,
                   quint64, bool, const Cancellation &, std::atomic<qint64> &, qint64 &) {
                    if (start == 0)
                        throw std::runtime_error("shard zero boom");
                });
        } catch (const std::exception &ex) {
            caught = true;
            errMsg = QString::fromUtf8(ex.what());
        }
        QVERIFY(caught);
        QVERIFY2(errMsg.contains(QStringLiteral("shard zero boom")), qPrintable(errMsg));
    }

    void testExternalLoaderSpecsAndNoPasswordLeak() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString secret = QStringLiteral("Sup3r_S3cr3t_P@ss_999");
        const QStringList cols = QStringList{QStringLiteral("id"), QStringLiteral("code"), QStringLiteral("score")};
        const QVector<QPair<DatabaseKind, QString>> engines = {
            {DatabaseKind::Dameng, QStringLiteral("dmfldr")},
            {DatabaseKind::Oracle, QStringLiteral("sqlldr")},
            {DatabaseKind::SQLServer, QStringLiteral("bcp")},
            {DatabaseKind::Db2, QStringLiteral("db2 LOAD")},
            {DatabaseKind::PostgreSQL, QStringLiteral("psql")},
            {DatabaseKind::OpenGauss, QStringLiteral("gsql")},
            {DatabaseKind::MySQL, QStringLiteral("mysql")},
        };
        for (int i = 0; i < int(engines.size()); ++i) {
            ConnectionProfile p;
            p.driver = engines.at(i).first;
            p.host = QStringLiteral("10.0.0.5");
            p.port = 5236;
            p.database = QStringLiteral("demo_db");
            p.user = QStringLiteral("loader_user");
            p.password = secret;
            TableDefinition table = makeSimpleTable(QStringLiteral("APP"), QStringLiteral("orders"));
            const auto spec = buildExternalBulkLoaderSpec(p, table, cols, dir.path(), QStringLiteral("orders"));
            QVERIFY(spec.supported);
            QCOMPARE(spec.toolName, engines.at(i).second);
            QVERIFY(!spec.controlFileContent.contains(secret));
            QVERIFY(!spec.commandTemplate.contains(secret));
        }

        // End-to-end export bundle check (DM8 dmfldr)
        ConnectionProfile dm;
        dm.driver = DatabaseKind::Dameng;
        dm.host = QStringLiteral("127.0.0.1");
        dm.port = 5236;
        dm.database = QStringLiteral("DAMENG");
        dm.user = QStringLiteral("SYSDBA");
        dm.password = secret;
        TableDefinition table = makeSimpleTable(QStringLiteral("SYSDBA"), QStringLiteral("orders"));
        GenerationRequest req;
        req.sizeMode = GenerationSizeMode::Rows;
        req.size = QStringLiteral("1000");
        req.seed = 42;
        const auto exported = exportExternalLoaderBundle(dm, table, makePushdownRules(), req, dir.path(), cancellation(), {});
        QVERIFY2(exported.ok, qPrintable(exported.error));
        QCOMPARE(exported.rowsWritten, qint64(1000));
        QVERIFY(QFile::exists(exported.dataFilePath));
        QVERIFY(QFile::exists(exported.controlFilePath));
        QVERIFY(QFile::exists(exported.scriptFilePath));

        for (const QString &path : {exported.dataFilePath, exported.controlFilePath, exported.scriptFilePath}) {
            QFile f(path);
            QVERIFY(f.open(QIODevice::ReadOnly));
            const QString content = QString::fromUtf8(f.readAll());
            QVERIFY2(!content.contains(secret), qPrintable(QStringLiteral("password leaked in %1").arg(path)));
        }
        QFile csv(exported.dataFilePath);
        QVERIFY(csv.open(QIODevice::ReadOnly));
        QCOMPARE(qint64(csv.readAll().count('\n')), qint64(1000));
    }

    void testCsvBackslashEscapingPerDialect() {
        QByteArray rfcCsv;
        QVector<QVariant> row;
        row.append(QVariant(QStringLiteral("a\\b")));
        row.append(QVariant(QStringLiteral("\\N")));
        row.append(QVariant(QStringLiteral("{\"k\":\"v\\\"1\"}")));
        row.append(QVariant());
        generation::appendCsvRowUtf8(rfcCsv, row, "\\N", false);
        QCOMPARE(rfcCsv, QByteArray("\"a\\b\",\"\\N\",\"{\"\"k\"\":\"\"v\\\"\"1\"\"}\",\\N\n"));

        QByteArray mysqlCsv;
        generation::appendCsvRowUtf8(mysqlCsv, row, "\\N", true);
        QCOMPARE(mysqlCsv, QByteArray("\"a\\\\b\",\"\\\\N\",\"{\"\"k\"\":\"\"v\\\\\"\"1\"\"}\",\\N\n"));
    }

    void testPgAbortSafetySavepoints() {
        for (DatabaseKind kind : {DatabaseKind::OpenGauss, DatabaseKind::PostgreSQL}) {
            ConnectionProfile profile;
            profile.driver = kind;
            TableDefinition table = makeSimpleTable(QStringLiteral("public"), QStringLiteral("customers"));
            TableObject pk;
            pk.kind = TableObjectKind::Index;
            pk.name = QStringLiteral("customers_pkey");
            pk.unique = true;
            pk.columns = QStringList{QStringLiteral("id")};
            table.objects.append(pk);
            const QJsonObject rules = makePushdownRules();
            const Cancellation cancel = cancellation();

            // 1. Failed COPY_IN in Auto mode inside active tx rolls back savepoint, leaves tx healthy.
            {
                StrictPgTransactionMockDb db;
                db.execute(QStringLiteral("BEGIN"), {}, cancel);
                db.copyInError = QStringLiteral("ERROR: invalid input syntax for COPY");

                generation::TurboGenerationContext ctx;
                ctx.db = &db;
                ctx.profile = &profile;
                ctx.table = &table;
                ctx.rules = &rules;
                ctx.driver = kind;
                ctx.totalRows = 100;
                ctx.seed = 1;
                ctx.insertColumns = QStringList{QStringLiteral("id"), QStringLiteral("code")};
                ctx.insertIndices = {0, 1};
                ctx.engineMode = GenerationEngineMode::Auto;
                ctx.inTransaction = true;
                ctx.singleTransaction = true;
                ctx.cancel = &cancel;
                ctx.generateRow = [](qint64 ord, generation::Random &) {
                    return QVector<QVariant>{ord + 1, QStringLiteral("C%1").arg(ord)};
                };

                const auto turbo = generation::tryRunTurboGeneration(ctx, {});
                QVERIFY(!turbo.handled);
                QCOMPARE(db.copyInCalls, 1);
                QVERIFY(!db.txAborted);
                QCOMPARE(db.sawAbortedErrorCount, 0);
                QVERIFY(db.savepoints.isEmpty());

                // Follow-up standard batch succeeds cleanly without 25P02.
                TableTaskResult outcome;
                generation::BatchFlushContext fctx;
                fctx.db = &db;
                fctx.driver = kind;
                fctx.headerSql = QStringLiteral("INSERT INTO \"public\".\"customers\" (\"id\", \"code\") VALUES ");
                fctx.preparedBatchSql = QStringLiteral("INSERT INTO \"public\".\"customers\" (\"id\", \"code\") VALUES ($1, $2)");
                fctx.insertColumns = ctx.insertColumns;
                fctx.inTransaction = true;
                fctx.outcome = &outcome;
                fctx.cancel = &cancel;
                QVector<generation::PendingGeneratedRow> batch;
                for (int i = 0; i < 3; ++i) {
                    generation::PendingGeneratedRow r;
                    r.rowOrdinal = i;
                    r.rawValues = QVector<QVariant>{i + 1, QStringLiteral("C%1").arg(i)};
                    r.preparedArgs = r.rawValues;
                    batch.append(r);
                }
                generation::flushBatchWithConflictRecovery(fctx, batch);
                QCOMPARE(outcome.rows, qint64(3));
                QVERIFY(!db.txAborted);
                QCOMPARE(db.sawAbortedErrorCount, 0);
            }

            // 2. Real trigger error on COPY_IN + standard INSERT surfaces trigger error, never 25P02.
            {
                StrictPgTransactionMockDb db;
                db.execute(QStringLiteral("BEGIN"), {}, cancel);
                const QString triggerErr = QStringLiteral(
                    "ERROR: function to_jsonb(customers) does not exist\n"
                    "PL/pgSQL function audit_customers_trigger() line 4 at SQL statement");
                db.copyInError = triggerErr;
                db.standardInsertError = triggerErr;

                generation::TurboGenerationContext ctx;
                ctx.db = &db;
                ctx.profile = &profile;
                ctx.table = &table;
                ctx.rules = &rules;
                ctx.driver = kind;
                ctx.totalRows = 10;
                ctx.seed = 2;
                ctx.insertColumns = QStringList{QStringLiteral("id"), QStringLiteral("code")};
                ctx.insertIndices = {0, 1};
                ctx.engineMode = GenerationEngineMode::Auto;
                ctx.inTransaction = true;
                ctx.singleTransaction = true;
                ctx.cancel = &cancel;
                ctx.generateRow = [](qint64 ord, generation::Random &) {
                    return QVector<QVariant>{ord + 1, QStringLiteral("C%1").arg(ord)};
                };

                const auto turbo = generation::tryRunTurboGeneration(ctx, {});
                QVERIFY(!turbo.handled);
                QVERIFY(!db.txAborted);
                QCOMPARE(db.sawAbortedErrorCount, 0);

                TableTaskResult outcome;
                generation::BatchFlushContext fctx;
                fctx.db = &db;
                fctx.driver = kind;
                fctx.headerSql = QStringLiteral("INSERT INTO \"public\".\"customers\" (\"id\", \"code\") VALUES ");
                fctx.preparedBatchSql = QStringLiteral("INSERT INTO \"public\".\"customers\" (\"id\", \"code\") VALUES ($1, $2)");
                fctx.insertColumns = ctx.insertColumns;
                fctx.inTransaction = true;
                fctx.outcome = &outcome;
                fctx.cancel = &cancel;
                QVector<generation::PendingGeneratedRow> batch;
                for (int i = 0; i < 2; ++i) {
                    generation::PendingGeneratedRow r;
                    r.rowOrdinal = i;
                    r.rawValues = QVector<QVariant>{i + 1, QStringLiteral("C%1").arg(i)};
                    r.preparedArgs = r.rawValues;
                    batch.append(r);
                }
                QString caught;
                try {
                    generation::flushBatchWithConflictRecovery(fctx, batch);
                } catch (const std::exception &ex) {
                    caught = QString::fromUtf8(ex.what());
                }
                QVERIFY(caught.contains(QStringLiteral("audit_customers_trigger")));
                QVERIFY(!caught.contains(QStringLiteral("current transaction is aborted")));
                QCOMPARE(db.sawAbortedErrorCount, 0);
            }

            // 3. Failed ServerPushdown after partial chunk rolls back savepoint cleanly, no duplicates or 25P02.
            {
                StrictPgTransactionMockDb db;
                db.execute(QStringLiteral("BEGIN"), {}, cancel);
                db.failPushdownInsert = true;
                db.failPushdownAfterPartial = true;

                generation::TurboGenerationContext ctx;
                ctx.db = &db;
                ctx.profile = &profile;
                ctx.table = &table;
                ctx.rules = &rules;
                ctx.driver = kind;
                ctx.totalRows = 250000;
                ctx.seed = 3;
                ctx.insertColumns = QStringList{QStringLiteral("id"), QStringLiteral("code")};
                ctx.insertIndices = {0, 1};
                ctx.engineMode = GenerationEngineMode::Auto;
                ctx.inTransaction = true;
                ctx.singleTransaction = true;
                ctx.cancel = &cancel;
                ctx.generateRow = [](qint64 ord, generation::Random &) {
                    return QVector<QVariant>{ord + 1, QStringLiteral("C%1").arg(ord)};
                };

                const auto turbo = generation::tryRunTurboGeneration(ctx, {});
                QVERIFY(turbo.handled);
                QCOMPARE(turbo.rowsInserted, qint64(250000));
                QCOMPARE(db.insertedRows, qint64(250000));
                QVERIFY(db.pushdownChunkCount >= 2);
                QCOMPARE(db.copyInCalls, 1);
                QVERIFY(!db.txAborted);
                QCOMPARE(db.sawAbortedErrorCount, 0);
                QVERIFY(db.savepoints.isEmpty());
            }

            // 4. Rejected FastLoadSessionGuard SET LOCAL inside active tx does not abort tx.
            {
                StrictPgTransactionMockDb db;
                db.execute(QStringLiteral("BEGIN"), {}, cancel);
                db.rejectSetLocal = true;
                {
                    generation::FastLoadSessionGuard guard(db, kind, true, cancel, true);
                }
                QVERIFY(!db.txAborted);
                QCOMPARE(db.sawAbortedErrorCount, 0);
                QVERIFY(db.savepoints.isEmpty());
                bool sawSetLocal = false;
                for (const QString &sql : db.executedSql) {
                    if (sql.contains(QStringLiteral("SET LOCAL synchronous_commit"), Qt::CaseInsensitive))
                        sawSetLocal = true;
                }
                QVERIFY(sawSetLocal);
            }

            // 5. Failed querySeriesStartOffset and preloadExistingBaselines inside active tx do not abort tx.
            {
                StrictPgTransactionMockDb db;
                db.execute(QStringLiteral("BEGIN"), {}, cancel);
                db.failBaselineSelect = true;
                const qint64 offset = generation::querySeriesStartOffset(
                    db, profile, table, table.columns.at(1), QStringLiteral("ORD_"), cancel, true);
                QCOMPARE(offset, qint64(1));
                QVERIFY(!db.txAborted);
                QCOMPARE(db.sawAbortedErrorCount, 0);

                const auto keys = generation::collectUniqueKeys(table, kind);
                generation::CompositeUniqueTracker tracker(keys, kind);
                tracker.preloadExistingBaselines(db, profile, table, {0, 1}, {}, cancel, true);
                QVERIFY(tracker.baselineIncomplete());
                QVERIFY(!db.txAborted);
                QCOMPARE(db.sawAbortedErrorCount, 0);
                QVERIFY(db.savepoints.isEmpty());
            }

            // 6. Failed executePreparedBatch rolls back savepoint and runs row-by-row recovery without 25P02.
            {
                StrictPgTransactionMockDb db;
                db.execute(QStringLiteral("BEGIN"), {}, cancel);
                db.failPreparedBatchOnce = true;

                TableTaskResult outcome;
                generation::BatchFlushContext fctx;
                fctx.db = &db;
                fctx.driver = kind;
                fctx.headerSql = QStringLiteral("INSERT INTO \"public\".\"customers\" (\"id\", \"code\") VALUES ");
                fctx.preparedBatchSql = QStringLiteral("INSERT INTO \"public\".\"customers\" (\"id\", \"code\") VALUES ($1, $2)");
                fctx.insertColumns = QStringList{QStringLiteral("id"), QStringLiteral("code")};
                fctx.inTransaction = true;
                fctx.conflictPolicy = GenerationConflictPolicy::RegenerateRetry;
                fctx.outcome = &outcome;
                fctx.cancel = &cancel;
                QVector<generation::PendingGeneratedRow> batch;
                for (int i = 0; i < 3; ++i) {
                    generation::PendingGeneratedRow r;
                    r.rowOrdinal = i;
                    r.rawValues = QVector<QVariant>{i + 1, QStringLiteral("C%1").arg(i)};
                    r.tupleSql = QStringLiteral("(%1, 'C%1')").arg(i + 1);
                    r.preparedArgs = r.rawValues;
                    batch.append(r);
                }
                generation::flushBatchWithConflictRecovery(fctx, batch);
                QCOMPARE(outcome.rows, qint64(3));
                QCOMPARE(db.insertedRows, qint64(3));
                QVERIFY(!db.txAborted);
                QCOMPARE(db.sawAbortedErrorCount, 0);
                QVERIFY(db.savepoints.isEmpty());
            }
        }
    }

    void testMultiEngineCapabilitySavepointGuards() {
        const Cancellation cancel = cancellation();
        const QJsonObject rules = makePushdownRules();

        // 1. DuckDB & Redshift (abort-on-error, no savepoints): Auto mode must surface real error, never fall back.
        for (DatabaseKind kind : {DatabaseKind::DuckDb, DatabaseKind::Redshift}) {
            ConnectionProfile profile;
            profile.driver = kind;
            TableDefinition table = makeSimpleTable(QStringLiteral("main"), QStringLiteral("items"));

            // 1a. Pushdown failure (DuckDB executes generate_series; Redshift has no pushdown planner so Auto falls through cleanly to bulk ingest)
            {
                StrictPgTransactionMockDb db;
                db.execute(QStringLiteral("BEGIN"), {}, cancel);
                db.failPushdownInsert = true;
                db.copyInError = (kind == DatabaseKind::Redshift)
                    ? QStringLiteral("ERROR: redshift COPY failed")
                    : QString{};
                generation::TurboGenerationContext ctx;
                ctx.db = &db;
                ctx.profile = &profile;
                ctx.table = &table;
                ctx.rules = &rules;
                ctx.driver = kind;
                ctx.totalRows = 10000;
                ctx.seed = 11;
                ctx.insertColumns = QStringList{QStringLiteral("id"), QStringLiteral("code")};
                ctx.insertIndices = {0, 1};
                ctx.engineMode = GenerationEngineMode::Auto;
                ctx.inTransaction = true;
                ctx.singleTransaction = true;
                ctx.cancel = &cancel;
                ctx.generateRow = [](qint64 ord, generation::Random &) {
                    return QVector<QVariant>{ord + 1, QStringLiteral("I%1").arg(ord)};
                };
                QString caught;
                try {
                    (void)generation::tryRunTurboGeneration(ctx, {});
                } catch (const std::exception &ex) {
                    caught = QString::fromUtf8(ex.what());
                }
                if (kind == DatabaseKind::DuckDb) {
                    QVERIFY2(caught.contains(QStringLiteral("generate_series error")), qPrintable(caught));
                    QCOMPARE(db.copyInCalls, 0);
                } else {
                    QVERIFY2(caught.contains(QStringLiteral("redshift COPY failed")), qPrintable(caught));
                    QCOMPARE(db.pushdownChunkCount, 0);
                    QCOMPARE(db.copyInCalls, 1);
                }
                QCOMPARE(db.sawAbortedErrorCount, 0);
            }

            // 1b. Bulk ingest failure
            {
                StrictPgTransactionMockDb db;
                db.execute(QStringLiteral("BEGIN"), {}, cancel);
                db.copyInError = QStringLiteral("ERROR: appender constraint violation");
                generation::TurboGenerationContext ctx;
                ctx.db = &db;
                ctx.profile = &profile;
                ctx.table = &table;
                ctx.rules = &rules;
                ctx.driver = kind;
                ctx.totalRows = 50;
                ctx.seed = 12;
                ctx.insertColumns = QStringList{QStringLiteral("id"), QStringLiteral("code")};
                ctx.insertIndices = {0, 1};
                ctx.engineMode = GenerationEngineMode::Auto;
                ctx.inTransaction = true;
                ctx.singleTransaction = true;
                ctx.cancel = &cancel;
                ctx.generateRow = [](qint64 ord, generation::Random &) {
                    return QVector<QVariant>{ord + 1, QStringLiteral("I%1").arg(ord)};
                };
                QString caught;
                try {
                    (void)generation::tryRunTurboGeneration(ctx, {});
                } catch (const std::exception &ex) {
                    caught = QString::fromUtf8(ex.what());
                }
                QVERIFY2(caught.contains(QStringLiteral("appender constraint violation")), qPrintable(caught));
                QCOMPARE(db.sawAbortedErrorCount, 0);
            }
        }

        // 2. DB2 requires ON ROLLBACK RETAIN CURSORS and must not emit RELEASE SAVEPOINT.
        {
            StrictPgTransactionMockDb db;
            db.execute(QStringLiteral("BEGIN"), {}, cancel);
            {
                generation::ScopedGenerationSavepoint sp(db, DatabaseKind::Db2, QStringLiteral("qg_push"), true, cancel);
                QVERIFY(sp.isArmed());
                sp.rollback();
            }
            bool sawDb2Savepoint = false;
            bool sawRelease = false;
            for (const QString &sql : db.executedSql) {
                if (sql == QStringLiteral("SAVEPOINT qg_push ON ROLLBACK RETAIN CURSORS"))
                    sawDb2Savepoint = true;
                if (sql.startsWith(QStringLiteral("RELEASE SAVEPOINT")))
                    sawRelease = true;
            }
            QVERIFY(sawDb2Savepoint);
            QVERIFY(!sawRelease);
            QCOMPARE(db.sawAbortedErrorCount, 0);
        }

        // 3. YashanDB partial OracleConnectBy pushdown failure rolls back via savepoint.
        {
            struct YashanMockDb final : Database {
                QVector<QPair<QString, qint64>> frames;
                qint64 rows = 0;
                int chunk = 0;
                QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                    QueryResult r;
                    const QString upper = sql.trimmed().toUpper();
                    if (upper.startsWith(QStringLiteral("SAVEPOINT "))) {
                        frames.append({sql.trimmed().mid(10).trimmed(), rows});
                    } else if (upper.startsWith(QStringLiteral("ROLLBACK TO SAVEPOINT "))) {
                        const QString name = sql.trimmed().mid(22).trimmed();
                        for (int i = int(frames.size()) - 1; i >= 0; --i) {
                            if (frames.at(i).first == name) {
                                rows = frames.at(i).second;
                                frames.resize(i + 1);
                                break;
                            }
                        }
                    } else if (upper.startsWith(QStringLiteral("INSERT "))) {
                        ++chunk;
                        if (chunk >= 2) {
                            r.error = QStringLiteral("YAS-02011: unique constraint violated");
                        } else {
                            rows += 200000;
                            r.affectedRows = 200000;
                        }
                    }
                    return r;
                }
                QStringList tables() override { return {}; }
                QString serverVersion() override { return QStringLiteral("YashanDB mock"); }
            } db;

            ConnectionProfile profile;
            profile.driver = DatabaseKind::YashanDb;
            TableDefinition table = makeSimpleTable(QStringLiteral("APP"), QStringLiteral("orders"));
            generation::TurboGenerationContext ctx;
            ctx.db = &db;
            ctx.profile = nullptr; // stay on single-connection TSV path to exercise chunk-2 partial-write guard
            ctx.table = &table;
            ctx.rules = &rules;
            ctx.driver = DatabaseKind::YashanDb;
            ctx.totalRows = 250000;
            ctx.seed = 13;
            ctx.insertColumns = QStringList{QStringLiteral("id"), QStringLiteral("code")};
            ctx.insertIndices = {0, 1};
            ctx.engineMode = GenerationEngineMode::Auto;
            ctx.inTransaction = true;
            ctx.singleTransaction = true;
            ctx.cancel = &cancel;
            ctx.generateRow = [](qint64 ord, generation::Random &) {
                return QVector<QVariant>{ord + 1, QStringLiteral("Y%1").arg(ord)};
            };
            const auto res = generation::tryRunTurboGeneration(ctx, {});
            QVERIFY(!res.handled);
            QCOMPARE(db.chunk, 2);
            QCOMPARE(db.rows, qint64(0));
        }

        // 4. CustomJdbc (unregistered) probes standard SAVEPOINT when running COPY_IN inside PG tx.
        {
            StrictPgTransactionMockDb db;
            db.execute(QStringLiteral("BEGIN"), {}, cancel);
            db.copyInError = QStringLiteral("ERROR: COPY failed on custom jdbc");
            ConnectionProfile profile;
            profile.driver = DatabaseKind::CustomJdbc;
            TableDefinition table = makeSimpleTable(QStringLiteral("public"), QStringLiteral("customers"));
            generation::TurboGenerationContext ctx;
            ctx.db = &db;
            ctx.profile = nullptr; // stay on single-connection TSV path to exercise chunk-2 partial-write guard
            ctx.table = &table;
            ctx.rules = &rules;
            ctx.driver = DatabaseKind::CustomJdbc;
            ctx.totalRows = 50;
            ctx.seed = 14;
            ctx.insertColumns = QStringList{QStringLiteral("id"), QStringLiteral("code")};
            ctx.insertIndices = {0, 1};
            ctx.engineMode = GenerationEngineMode::Auto;
            ctx.inTransaction = true;
            ctx.singleTransaction = true;
            ctx.cancel = &cancel;
            ctx.generateRow = [](qint64 ord, generation::Random &) {
                return QVector<QVariant>{ord + 1, QStringLiteral("J%1").arg(ord)};
            };
            const auto res = generation::tryRunTurboGeneration(ctx, {});
            QVERIFY(!res.handled);
            QCOMPARE(db.copyInCalls, 1);
            QVERIFY(!db.txAborted);
            QCOMPARE(db.sawAbortedErrorCount, 0);
            QVERIFY(db.savepoints.isEmpty());
        }

        // 5. ClickHouse non-transactional partial TSV failure must throw real error (no duplicate fallback).
        {
            struct ClickHouseMockDb final : Database {
                int inserts = 0;
                QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                    QueryResult r;
                    if (sql.contains(QStringLiteral("FORMAT TabSeparated"), Qt::CaseInsensitive)) {
                        ++inserts;
                        if (inserts >= 2)
                            r.error = QStringLiteral("ClickHouse HTTP 500: chunk 2 failed");
                        else
                            r.affectedRows = 50000;
                    }
                    return r;
                }
                QStringList tables() override { return {}; }
                QString serverVersion() override { return QStringLiteral("ClickHouse mock"); }
            } db;

            ConnectionProfile profile;
            profile.driver = DatabaseKind::ClickHouse;
            TableDefinition table = makeSimpleTable(QStringLiteral("default"), QStringLiteral("events"));
            generation::TurboGenerationContext ctx;
            ctx.db = &db;
            ctx.profile = nullptr; // stay on single-connection TSV path to exercise chunk-2 partial-write guard
            ctx.table = &table;
            ctx.rules = &rules;
            ctx.driver = DatabaseKind::ClickHouse;
            ctx.totalRows = 60000;
            ctx.seed = 15;
            ctx.insertColumns = QStringList{QStringLiteral("id"), QStringLiteral("code")};
            ctx.insertIndices = {0, 1};
            ctx.engineMode = GenerationEngineMode::Auto;
            ctx.hasForeignRule = true; // bypass Tier 0 numbers() pushdown to exercise Tier 1 TSV partial-write guard
            ctx.inTransaction = false;
            ctx.singleTransaction = false;
            ctx.cancel = &cancel;
            ctx.generateRow = [](qint64 ord, generation::Random &) {
                return QVector<QVariant>{ord + 1, QStringLiteral("E%1").arg(ord)};
            };
            QString caught;
            try {
                (void)generation::tryRunTurboGeneration(ctx, {});
            } catch (const std::exception &ex) {
                caught = QString::fromUtf8(ex.what());
            }
            QCOMPARE(db.inserts, 2);
            QVERIFY2(caught.contains(QStringLiteral("chunk 2 failed")), qPrintable(caught));
        }

        // 6. SQLite FastLoadSessionGuard skips PRAGMA synchronous inside tx, runs it outside tx.
        {
            StrictPgTransactionMockDb dbInTx;
            {
                generation::FastLoadSessionGuard g(dbInTx, DatabaseKind::SQLite, true, cancel, true);
            }
            for (const QString &sql : dbInTx.executedSql)
                QVERIFY(!sql.contains(QStringLiteral("PRAGMA synchronous"), Qt::CaseInsensitive));

            StrictPgTransactionMockDb dbOutside;
            {
                generation::FastLoadSessionGuard g(dbOutside, DatabaseKind::SQLite, true, cancel, false);
            }
            QVERIFY(dbOutside.executedSql.contains(QStringLiteral("PRAGMA synchronous = OFF")));
            QVERIFY(dbOutside.executedSql.contains(QStringLiteral("PRAGMA synchronous = NORMAL")));
        }
    }

    void testSecondPassAuditGuards() {
        const Cancellation cancel = cancellation();

        // 1. DuckDB & Redshift unique conflict in RegenerateRetry mode surfaces real error, no secondary abort.
        for (DatabaseKind kind : {DatabaseKind::DuckDb, DatabaseKind::Redshift}) {
            StrictPgTransactionMockDb db;
            db.execute(QStringLiteral("BEGIN"), {}, cancel);
            db.failPreparedBatchOnce = true;

            TableTaskResult outcome;
            generation::BatchFlushContext fctx;
            fctx.db = &db;
            fctx.driver = kind;
            fctx.headerSql = QStringLiteral("INSERT INTO \"main\".\"customers\" (\"id\", \"code\") VALUES ");
            fctx.preparedBatchSql = QStringLiteral("INSERT INTO \"main\".\"customers\" (\"id\", \"code\") VALUES ($1, $2)");
            fctx.insertColumns = QStringList{QStringLiteral("id"), QStringLiteral("code")};
            fctx.inTransaction = true;
            fctx.conflictPolicy = GenerationConflictPolicy::RegenerateRetry;
            fctx.outcome = &outcome;
            fctx.cancel = &cancel;
            QVector<generation::PendingGeneratedRow> batch;
            for (int i = 0; i < 3; ++i) {
                generation::PendingGeneratedRow r;
                r.rowOrdinal = i;
                r.rawValues = QVector<QVariant>{i + 1, QStringLiteral("C%1").arg(i)};
                r.preparedArgs = r.rawValues;
                batch.append(r);
            }
            QString caught;
            try {
                generation::flushBatchWithConflictRecovery(fctx, batch);
            } catch (const std::exception &ex) {
                caught = QString::fromUtf8(ex.what());
            }
            QVERIFY2(caught.contains(QStringLiteral("duplicate key")), qPrintable(caught));
            QVERIFY(!caught.contains(QStringLiteral("current transaction is aborted")));
            QCOMPARE(db.sawAbortedErrorCount, 0);
        }

        // 2. Parallel shard partial-bulk failure policy helper.
        QVERIFY(generation::shouldAbortTurboFallbackOnError(
            GenerationEngineMode::Auto, GenerationEngineMode::StreamingBulk, false, 100, false, false,
            QStringLiteral("chunk 2 failed")));
        QVERIFY(generation::shouldAbortTurboFallbackOnError(
            GenerationEngineMode::StreamingBulk, GenerationEngineMode::StreamingBulk, false, 0, false, false,
            QStringLiteral("explicit bulk failed")));
        QVERIFY(!generation::shouldAbortTurboFallbackOnError(
            GenerationEngineMode::Auto, GenerationEngineMode::StreamingBulk, false, 0, false, false,
            QStringLiteral("recoverable bulk error")));
        QVERIFY(!generation::shouldAbortTurboFallbackOnError(
            GenerationEngineMode::StreamingBulk, GenerationEngineMode::StreamingBulk, false, 500, true, true,
            QString{}));

        // 3. DuckDB real temporary file E2E with omitted DEFAULT column (must opt out of appender cleanly).
        {
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            ConnectionProfile p;
            p.id = QStringLiteral("duckdb-audit-test");
            p.name = QStringLiteral("DuckDB Audit Test");
            p.driver = DatabaseKind::DuckDb;
            p.database = dir.filePath(QStringLiteral("audit.duckdb"));
            std::unique_ptr<Database> db;
            try {
                db = connectDatabase(p);
            } catch (const std::exception &ex) {
                QSKIP(ex.what());
            }
            const auto ddlRes = db->execute(
                QStringLiteral("CREATE TABLE t (id INTEGER PRIMARY KEY, note VARCHAR DEFAULT 'auto', score INTEGER)"),
                {}, cancel);
            QVERIFY2(ddlRes.error.isEmpty(), qPrintable(ddlRes.error));

            TableTask task;
            task.action = TableAction::GenerateData;
            task.node.kind = QStringLiteral("table");
            task.node.schema = QStringLiteral("main");
            task.node.object = QStringLiteral("t");
            task.node.name = QStringLiteral("t");
            task.generation.sizeMode = GenerationSizeMode::Rows;
            task.generation.size = QStringLiteral("200");
            task.generation.seed = 9;
            task.generation.engineMode = GenerationEngineMode::Auto;
            task.generation.conflictPolicy = GenerationConflictPolicy::RegenerateRetry;
            task.generationRules.insert(QStringLiteral("id"),
                QJsonObject{{QStringLiteral("kind"), QStringLiteral("sequence")}, {QStringLiteral("value"), QStringLiteral("1")}});
            task.generationRules.insert(QStringLiteral("note"),
                QJsonObject{{QStringLiteral("kind"), QStringLiteral("default")}});
            task.generationRules.insert(QStringLiteral("score"),
                QJsonObject{{QStringLiteral("kind"), QStringLiteral("number")}, {QStringLiteral("value"), QStringLiteral("1..100")}});

            const auto taskRes = runTableTask(p, task, cancel);
            QVERIFY2(taskRes.error.isEmpty(), qPrintable(taskRes.error));
            QCOMPARE(taskRes.rows, qint64(200));
            QCOMPARE(scalarCount(*db, QStringLiteral("SELECT COUNT(*) FROM main.t WHERE note = 'auto'")), qint64(200));
        }

        // 4. Pre-flight queries throw real error on abort-without-savepoint engines inside active tx.
        for (DatabaseKind kind : {DatabaseKind::DuckDb, DatabaseKind::Redshift}) {
            ConnectionProfile profile;
            profile.driver = kind;
            TableDefinition table = makeSimpleTable(QStringLiteral("main"), QStringLiteral("customers"));

            StrictPgTransactionMockDb db1;
            db1.execute(QStringLiteral("BEGIN"), {}, cancel);
            db1.failBaselineSelect = true;
            QString caughtOffset;
            try {
                (void)generation::querySeriesStartOffset(
                    db1, profile, table, table.columns.at(1), QStringLiteral("ORD_"), cancel, true);
            } catch (const std::exception &ex) {
                caughtOffset = QString::fromUtf8(ex.what());
            }
            QVERIFY2(caughtOffset.contains(QStringLiteral("permission denied")), qPrintable(caughtOffset));
            QCOMPARE(db1.sawAbortedErrorCount, 0);

            StrictPgTransactionMockDb db2;
            db2.execute(QStringLiteral("BEGIN"), {}, cancel);
            db2.failBaselineSelect = true;
            const auto keys = generation::collectUniqueKeys(table, kind);
            generation::CompositeUniqueTracker tracker(keys, kind);
            QString caughtBaseline;
            try {
                tracker.preloadExistingBaselines(db2, profile, table, {0, 1}, {}, cancel, true);
            } catch (const std::exception &ex) {
                caughtBaseline = QString::fromUtf8(ex.what());
            }
            QVERIFY2(caughtBaseline.contains(QStringLiteral("permission denied")), qPrintable(caughtBaseline));
            QCOMPARE(db2.sawAbortedErrorCount, 0);
        }

        // 5. PostgreSQL-family CSV BYTEA uses \x hex prefix; non-PG keeps bare hex.
        {
            const QVector<QVariant> binRow{QVariant(QByteArray::fromHex("deadbeef"))};
            QByteArray pgCsv;
            generation::appendCsvRowUtf8(pgCsv, binRow, "\\N", false, true);
            QCOMPARE(pgCsv, QByteArray("\"\\xdeadbeef\"\n"));

            QByteArray otherCsv;
            generation::appendCsvRowUtf8(otherCsv, binRow, "\\N", false, false);
            QCOMPARE(otherCsv, QByteArray("deadbeef\n"));
        }
    }

    void damengThrowingPushdownRollsBackAndFallsBackAndSkipsDynamicSequence() {
        const auto cancel = cancellation();
        struct ThrowingDamengPushdownDb final : Database {
            QStringList sqlLog;
            int pushdownCalls = 0;
            QStringList tables() override { return {}; }
            QString serverVersion() override { return QStringLiteral("DM8"); }
            QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                sqlLog.append(sql);
                if (sql.startsWith(QLatin1String("INSERT "), Qt::CaseInsensitive)) {
                    ++pushdownCalls;
                    throw std::runtime_error("违反表[SALARY_AUDIT_LOG]唯一性约束条件[CONS134219147]");
                }
                return {};
            }
        };

        TableDefinition table = makeSimpleTable(QStringLiteral("demo001"), QStringLiteral("SALARY_AUDIT_LOG"));
        QJsonObject rules{
            {QStringLiteral("id"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("sequence")},
                                               {QStringLiteral("value"), QStringLiteral("1")}}},
            {QStringLiteral("note"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("constant")},
                                                 {QStringLiteral("value"), QStringLiteral("ok")}}},
        };

        // 1. executeServerSidePushdown catches thrown DM8 exception and returns false cleanly.
        {
            ThrowingDamengPushdownDb db;
            qint64 inserted = 0;
            QString err;
            QString strategy;
            const bool ok = executeServerSidePushdown(db, table, DatabaseKind::Dameng, rules,
                                                      6000, 1, false, cancel, {}, inserted, err, strategy, true);
            QVERIFY(!ok);
            QCOMPARE(inserted, qint64(0));
            QVERIFY(err.contains(QStringLiteral("CONS134219147")));
        }

        // 2. tryRunTurboGeneration in Auto mode rolls back qg_push and falls back (handled == false).
        {
            ThrowingDamengPushdownDb db;
            generation::TurboGenerationContext ctx;
            ctx.db = &db;
            ctx.table = &table;
            ctx.rules = &rules;
            ctx.driver = DatabaseKind::Dameng;
            ctx.totalRows = 6000;
            ctx.seed = 1;
            ctx.engineMode = GenerationEngineMode::Auto;
            ctx.inTransaction = true;
            ctx.cancel = &cancel;
            const auto res = generation::tryRunTurboGeneration(ctx, {});
            QVERIFY(!res.handled);
            QCOMPARE(db.pushdownCalls, 1);
            QVERIFY(db.sqlLog.contains(QStringLiteral("SAVEPOINT qg_push")));
            QVERIFY(db.sqlLog.contains(QStringLiteral("ROLLBACK TO SAVEPOINT qg_push")));
        }

        // 3. Auto mode skips ServerPushdown when table has dynamic sequence: auto rule.
        {
            ThrowingDamengPushdownDb db;
            generation::TurboGenerationContext ctx;
            ctx.db = &db;
            ctx.table = &table;
            ctx.rules = &rules;
            ctx.driver = DatabaseKind::Dameng;
            ctx.totalRows = 6000;
            ctx.seed = 1;
            ctx.engineMode = GenerationEngineMode::Auto;
            ctx.inTransaction = true;
            ctx.hasDynamicSequenceRule = true;
            ctx.cancel = &cancel;
            const auto res = generation::tryRunTurboGeneration(ctx, {});
            QVERIFY(!res.handled);
            QCOMPARE(db.pushdownCalls, 0);
        }

        // 4. Oracle /*+ APPEND */ omitted on multi-chunk transactional pushdown to avoid ORA-12838.
        {
            struct RecordingOracleDb final : Database {
                QStringList inserts;
                QStringList tables() override { return {}; }
                QString serverVersion() override { return QStringLiteral("19c"); }
                QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
                    if (sql.startsWith(QLatin1String("INSERT "), Qt::CaseInsensitive))
                        inserts.append(sql);
                    return {};
                }
            };
            const TableDefinition oraTable = makeSimpleTable(QStringLiteral("APP"), QStringLiteral("BIG_LOG"));
            auto runCase = [&](qint64 rows, bool inTx, QStringList &outInserts) {
                RecordingOracleDb db;
                qint64 inserted = 0;
                QString err;
                QString strategy;
                const bool ok = executeServerSidePushdown(db, oraTable, DatabaseKind::Oracle, rules,
                                                          rows, 1, true, cancel, {}, inserted, err, strategy, inTx);
                QVERIFY2(ok, qPrintable(err));
                QCOMPARE(inserted, rows);
                outInserts = db.inserts;
            };
            QStringList singleTx;
            runCase(1000, true, singleTx);
            QCOMPARE(singleTx.size(), 1);
            QVERIFY(singleTx.first().contains(QStringLiteral("/*+ APPEND */")));

            QStringList multiNoTx;
            runCase(250000, false, multiNoTx);
            QCOMPARE(multiNoTx.size(), 2);
            for (const QString &sql : multiNoTx)
                QVERIFY(sql.contains(QStringLiteral("/*+ APPEND */")));

            QStringList multiTx;
            runCase(250000, true, multiTx);
            QCOMPARE(multiTx.size(), 2);
            for (const QString &sql : multiTx)
                QVERIFY(!sql.contains(QStringLiteral("/*+ APPEND */")));
        }
    }
};

QTEST_MAIN(DataGenerationTurboTest)
#include "data_generation_turbo_test.moc"
