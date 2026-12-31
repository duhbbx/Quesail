// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_generation_pushdown.hpp"
#include "data_generation_scale.hpp"
#include "quesail/data_generation.hpp"
#include "quesail/data_generation_turbo.hpp"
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
};

QTEST_MAIN(DataGenerationTurboTest)
#include "data_generation_turbo_test.moc"
