// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/dump_config.hpp"
#include "quesail/dump_executor.hpp"
#include "quesail/mysql_fast_dump.hpp"

#include <QBuffer>
#include <QRegularExpression>
#include <QSet>
#include <QTest>
#include <QVariant>
#include <atomic>
#include <mutex>

using namespace quesail;

namespace {

struct MockRowSet {
    QStringList columns;
    QStringList columnTypes;
    QVector<QVector<QVariant>> rows;
};

class SharedMockState {
public:
    std::mutex mu;
    QStringList queries;
    int activeWorkers = 0;
    int maxObservedWorkers = 0;
    int connectionsCreated = 0;
    bool failTimeZone = false;
    bool cancelAfterFirstDataQuery = false;
    Cancellation cancelFlag;
    bool simulateCellTruncated = false;

    void recordQuery(const QString& sql) {
        std::lock_guard<std::mutex> lock(mu);
        queries << sql;
    }

    int countMatching(const QString& needle) {
        std::lock_guard<std::mutex> lock(mu);
        int count = 0;
        for (const QString& q : queries) {
            if (q.contains(needle, Qt::CaseInsensitive))
                ++count;
        }
        return count;
    }
};

class MockMysqlDatabase final : public Database {
public:
    explicit MockMysqlDatabase(std::shared_ptr<SharedMockState> state)
        : state_(std::move(state)) {}

    QStringList tables() override { return {}; }
    QString serverVersion() override { return QStringLiteral("8.0.36"); }

    QueryResult execute(const QString& sql, QueryLimits limits, const Cancellation& cancel) override {
        return executeBound(sql, {}, limits, cancel);
    }

    QueryResult executeBound(const QString& sql,
                             const QVector<QVariant>&,
                             QueryLimits limits,
                             const Cancellation& cancel) override {
        if (limits.maxRows < 1 || limits.maxRows > 100000 ||
            limits.maxBytes < 128 || limits.maxCellBytes < 1 || limits.maxCellBytes > 1048576) {
            throw std::runtime_error("结果缓存限制无效");
        }
        state_->recordQuery(sql);
        if (cancel && cancel->load()) {
            QueryResult cancelled;
            cancelled.cancelled = true;
            return cancelled;
        }
        if (sql.startsWith(QStringLiteral("SET SESSION time_zone"))) {
            QueryResult r;
            if (state_->failTimeZone)
                r.error = QStringLiteral("unknown time zone");
            return r;
        }
        if (sql.startsWith(QStringLiteral("SET ")) ||
            sql.startsWith(QStringLiteral("START TRANSACTION")) ||
            sql == QLatin1String("ROLLBACK")) {
            return {};
        }

        if (sql.contains(QStringLiteral("information_schema.TABLES"), Qt::CaseInsensitive)) {
            QueryResult r;
            r.columns = QStringList{QStringLiteral("TABLE_NAME"), QStringLiteral("TABLE_TYPE")};
            for (int i = 0; i < 10; ++i) {
                r.rows.push_back({QStringLiteral("tbl_%1").arg(i, 2, 10, QLatin1Char('0')),
                                  QStringLiteral("BASE TABLE")});
            }
            r.rows.push_back({QStringLiteral("big_pk"), QStringLiteral("BASE TABLE")});
            r.rows.push_back({QStringLiteral("no_pk"), QStringLiteral("BASE TABLE")});
            r.rows.push_back({QStringLiteral("special_types"), QStringLiteral("BASE TABLE")});
            r.rows.push_back({QStringLiteral("tmp_skip"), QStringLiteral("BASE TABLE")});
            r.rows.push_back({QStringLiteral("v_first"), QStringLiteral("VIEW")});
            r.rows.push_back({QStringLiteral("v_second"), QStringLiteral("VIEW")});
            return r;
        }

        if (sql.contains(QStringLiteral("information_schema.COLUMNS"), Qt::CaseInsensitive)) {
            QueryResult r;
            r.columns = QStringList{
                QStringLiteral("TABLE_NAME"), QStringLiteral("COLUMN_NAME"),
                QStringLiteral("DATA_TYPE"), QStringLiteral("EXTRA"),
                QStringLiteral("COLUMN_KEY"), QStringLiteral("ORDINAL_POSITION")};
            for (int i = 0; i < 10; ++i) {
                const QString t = QStringLiteral("tbl_%1").arg(i, 2, 10, QLatin1Char('0'));
                r.rows.push_back({t, QStringLiteral("id"), QStringLiteral("bigint"), QString{}, QStringLiteral("PRI"), 1});
                r.rows.push_back({t, QStringLiteral("name"), QStringLiteral("varchar"), QString{}, QString{}, 2});
            }
            r.rows.push_back({QStringLiteral("big_pk"), QStringLiteral("id"), QStringLiteral("int"), QString{}, QStringLiteral("PRI"), 1});
            r.rows.push_back({QStringLiteral("big_pk"), QStringLiteral("val"), QStringLiteral("varchar"), QString{}, QString{}, 2});
            r.rows.push_back({QStringLiteral("big_pk"), QStringLiteral("gen_col"), QStringLiteral("varchar"), QStringLiteral("VIRTUAL GENERATED"), QString{}, 3});
            r.rows.push_back({QStringLiteral("big_pk"), QStringLiteral("stored_gen"), QStringLiteral("int"), QStringLiteral("STORED GENERATED"), QString{}, 4});

            r.rows.push_back({QStringLiteral("no_pk"), QStringLiteral("code"), QStringLiteral("varchar"), QString{}, QString{}, 1});
            r.rows.push_back({QStringLiteral("no_pk"), QStringLiteral("seq"), QStringLiteral("int"), QString{}, QString{}, 2});

            r.rows.push_back({QStringLiteral("special_types"), QStringLiteral("id"), QStringLiteral("int"), QString{}, QStringLiteral("PRI"), 1});
            r.rows.push_back({QStringLiteral("special_types"), QStringLiteral("bin_data"), QStringLiteral("varbinary"), QString{}, QString{}, 2});
            r.rows.push_back({QStringLiteral("special_types"), QStringLiteral("empty_bin"), QStringLiteral("blob"), QString{}, QString{}, 3});
            r.rows.push_back({QStringLiteral("special_types"), QStringLiteral("flags"), QStringLiteral("bit"), QString{}, QString{}, 4});
            r.rows.push_back({QStringLiteral("special_types"), QStringLiteral("note"), QStringLiteral("text"), QString{}, QString{}, 5});

            r.rows.push_back({QStringLiteral("v_first"), QStringLiteral("id"), QStringLiteral("int"), QString{}, QString{}, 1});
            r.rows.push_back({QStringLiteral("v_second"), QStringLiteral("id"), QStringLiteral("int"), QString{}, QString{}, 1});
            r.rows.push_back({QStringLiteral("v_second"), QStringLiteral("name"), QStringLiteral("varchar"), QString{}, QString{}, 2});
            return r;
        }

        if (sql.contains(QStringLiteral("information_schema.TRIGGERS"), Qt::CaseInsensitive)) {
            QueryResult r;
            r.columns = QStringList{QStringLiteral("TRIGGER_NAME"), QStringLiteral("EVENT_OBJECT_TABLE")};
            r.rows.push_back({QStringLiteral("trg_audit"), QStringLiteral("big_pk")});
            r.rows.push_back({QStringLiteral("trg_skipped"), QStringLiteral("tmp_skip")});
            return r;
        }

        if (sql.contains(QStringLiteral("information_schema.ROUTINES"), Qt::CaseInsensitive)) {
            QueryResult r;
            r.columns = QStringList{QStringLiteral("ROUTINE_NAME"), QStringLiteral("ROUTINE_TYPE")};
            r.rows.push_back({QStringLiteral("sp_hello"), QStringLiteral("PROCEDURE")});
            return r;
        }

        if (sql.contains(QStringLiteral("information_schema.EVENTS"), Qt::CaseInsensitive)) {
            QueryResult r;
            r.columns = QStringList{QStringLiteral("EVENT_NAME")};
            // Deliberately 0 events to verify SHOW CREATE EVENT is never issued.
            return r;
        }

        if (sql.startsWith(QStringLiteral("SHOW CREATE TABLE "), Qt::CaseInsensitive)) {
            const int dot = sql.lastIndexOf(QLatin1Char('.'));
            QString tbl = sql.mid(dot + 1).trimmed();
            tbl.remove(QLatin1Char('`'));
            QueryResult r;
            r.columns = QStringList{QStringLiteral("Table"), QStringLiteral("Create Table")};
            r.rows.push_back({tbl, QStringLiteral("CREATE TABLE `%1` (`id` int NOT NULL) ENGINE=InnoDB").arg(tbl)});
            return r;
        }

        if (sql.startsWith(QStringLiteral("SHOW CREATE VIEW "), Qt::CaseInsensitive)) {
            const int dot = sql.lastIndexOf(QLatin1Char('.'));
            QString vw = sql.mid(dot + 1).trimmed();
            vw.remove(QLatin1Char('`'));
            QueryResult r;
            r.columns = QStringList{QStringLiteral("View"), QStringLiteral("Create View")};
            r.rows.push_back({vw, QStringLiteral("CREATE VIEW `app`.`%1` AS SELECT 1 AS `id`").arg(vw)});
            return r;
        }

        if (sql.startsWith(QStringLiteral("SHOW CREATE PROCEDURE "), Qt::CaseInsensitive)) {
            QueryResult r;
            r.columns = QStringList{QStringLiteral("Procedure"), QStringLiteral("sql_mode"), QStringLiteral("Create Procedure")};
            r.rows.push_back({QStringLiteral("sp_hello"), QString{}, QStringLiteral("CREATE PROCEDURE `app`.`sp_hello`() BEGIN SELECT 1; END")});
            return r;
        }

        if (sql.startsWith(QStringLiteral("SHOW CREATE TRIGGER "), Qt::CaseInsensitive)) {
            QueryResult r;
            r.columns = QStringList{QStringLiteral("Trigger"), QStringLiteral("sql_mode"), QStringLiteral("SQL Original Statement")};
            r.rows.push_back({QStringLiteral("trg_audit"), QString{}, QStringLiteral("CREATE TRIGGER `app`.`trg_audit` BEFORE INSERT ON `app`.`big_pk` FOR EACH ROW SET NEW.`val` = 'x'")});
            return r;
        }

        if (sql.startsWith(QStringLiteral("SELECT "), Qt::CaseInsensitive)) {
            if (state_->cancelAfterFirstDataQuery && state_->cancelFlag) {
                state_->cancelFlag->store(true);
            }
            if (state_->simulateCellTruncated) {
                QueryResult r;
                r.columns = QStringList{QStringLiteral("id"), QStringLiteral("val")};
                r.rows.push_back({1, QStringLiteral("huge")});
                r.cellTruncated = true;
                return r;
            }
            if (sql.contains(QStringLiteral("`big_pk`"))) {
                // Verify generated columns were excluded.
                Q_ASSERT(!sql.contains(QStringLiteral("gen_col")));
                Q_ASSERT(!sql.contains(QStringLiteral("stored_gen")));
                int startId = 1;
                static const QRegularExpression re(QStringLiteral("`id` > (\\d+)"));
                const auto m = re.match(sql);
                if (m.hasMatch())
                    startId = m.captured(1).toInt() + 1;
                static const QRegularExpression limRe(QStringLiteral("LIMIT (\\d+)"));
                const int lim = limRe.match(sql).captured(1).toInt();
                QueryResult r;
                r.columns = QStringList{QStringLiteral("id"), QStringLiteral("val")};
                r.columnTypes = QStringList{QStringLiteral("INT"), QStringLiteral("VARCHAR")};
                const int total = 7;
                for (int id = startId; id <= total && int(r.rows.size()) < lim; ++id) {
                    r.rows.push_back({id, QStringLiteral("row_%1").arg(id)});
                }
                return r;
            }
            if (sql.contains(QStringLiteral("`no_pk`"))) {
                static const QRegularExpression offRe(QStringLiteral("OFFSET (\\d+)"));
                static const QRegularExpression limRe(QStringLiteral("LIMIT (\\d+)"));
                const int off = offRe.match(sql).captured(1).toInt();
                const int lim = limRe.match(sql).captured(1).toInt();
                QueryResult r;
                r.columns = QStringList{QStringLiteral("code"), QStringLiteral("seq")};
                r.columnTypes = QStringList{QStringLiteral("VARCHAR"), QStringLiteral("INT")};
                const int total = 5;
                for (int i = off; i < total && int(r.rows.size()) < lim; ++i) {
                    r.rows.push_back({QStringLiteral("c_%1").arg(i), i});
                }
                return r;
            }
            if (sql.contains(QStringLiteral("`special_types`"))) {
                QueryResult r;
                r.columns = QStringList{
                    QStringLiteral("id"), QStringLiteral("bin_data"),
                    QStringLiteral("empty_bin"), QStringLiteral("flags"), QStringLiteral("note")};
                r.columnTypes = QStringList{
                    QStringLiteral("INT"), QStringLiteral("VARBINARY"),
                    QStringLiteral("BLOB"), QStringLiteral("BIT(4)"), QStringLiteral("TEXT")};
                r.rows.push_back({
                    1,
                    QByteArray::fromHex("deadbeef"),
                    QByteArray{},
                    QByteArray(1, '\x05'),
                    QStringLiteral("你好'world\\!\n\r")
                });
                return r;
            }
            // tbl_00 .. tbl_09
            for (int i = 0; i < 10; ++i) {
                const QString t = QStringLiteral("`tbl_%1`").arg(i, 2, 10, QLatin1Char('0'));
                if (sql.contains(t)) {
                    QueryResult r;
                    r.columns = QStringList{QStringLiteral("id"), QStringLiteral("name")};
                    r.columnTypes = QStringList{QStringLiteral("BIGINT"), QStringLiteral("VARCHAR")};
                    if (!sql.contains(QStringLiteral("`id` >"))) {
                        r.rows.push_back({1, QStringLiteral("v_%1").arg(i)});
                    }
                    return r;
                }
            }
        }
        return {};
    }

private:
    std::shared_ptr<SharedMockState> state_;
};

} // namespace

class MysqlFastDumpTest final : public QObject {
    Q_OBJECT

private slots:
    void literalFormattingAndTypeHelpers() {
        QCOMPARE(formatMysqlSqlLiteral(QVariant{}, QStringLiteral("varchar")), QByteArray("NULL"));
        QCOMPARE(formatMysqlSqlLiteral(QStringLiteral("42"), QStringLiteral("int")), QByteArray("42"));
        QCOMPARE(formatMysqlSqlLiteral(QStringLiteral("-3.14"), QStringLiteral("decimal")), QByteArray("-3.14"));
        QCOMPARE(formatMysqlSqlLiteral(QStringLiteral("1.5e-3"), QStringLiteral("double")), QByteArray("1.5e-3"));
        QCOMPARE(formatMysqlSqlLiteral(QStringLiteral("not-a-num"), QStringLiteral("int")), QByteArray("'not-a-num'"));

        const QByteArray escaped = formatMysqlSqlLiteral(
            QString::fromUtf8("a'b\\c\nd\re") + QChar::Null + QChar(0x1A) + QStringLiteral("中文"),
            QStringLiteral("text"));
        QCOMPARE(escaped, QByteArray("'a\\'b\\\\c\\nd\\re\\0\\Z中文'"));

        QCOMPARE(formatMysqlSqlLiteral(QByteArray::fromHex("ab01"), QStringLiteral("blob")), QByteArray("0xab01"));
        QCOMPARE(formatMysqlSqlLiteral(QByteArray{}, QStringLiteral("blob")), QByteArray("''"));
        QCOMPARE(formatMysqlSqlLiteral(QByteArray{}, QStringLiteral("varbinary")), QByteArray("''"));
        QCOMPARE(formatMysqlSqlLiteral(QByteArray::fromHex("0102"), QStringLiteral("geometry")), QByteArray("0x0102"));
        QCOMPARE(formatMysqlSqlLiteral(QByteArray(1, '\x05'), QStringLiteral("bit")), QByteArray("b'101'"));
        QCOMPARE(formatMysqlSqlLiteral(QByteArray(1, '\x00'), QStringLiteral("bit")), QByteArray("b'0'"));
        QCOMPARE(formatMysqlSqlLiteral(QStringLiteral("9"), QStringLiteral("bit")), QByteArray("b'1001'"));

        QVERIFY(isMysqlGeneratedColumnExtra(QStringLiteral("VIRTUAL GENERATED")));
        QVERIFY(isMysqlGeneratedColumnExtra(QStringLiteral("STORED GENERATED")));
        QVERIFY(!isMysqlGeneratedColumnExtra(QStringLiteral("auto_increment")));

        QVERIFY(isLoopbackHost(QStringLiteral("localhost")));
        QVERIFY(isLoopbackHost(QStringLiteral("127.0.0.1")));
        QVERIFY(isLoopbackHost(QStringLiteral("::1")));
        QVERIFY(isLoopbackHost(QString{}));
        QVERIFY(!isLoopbackHost(QStringLiteral("db.prod.example.com")));

        QVERIFY(usesFastMysqlDump(DatabaseKind::MySQL));
        QVERIFY(usesFastMysqlDump(DatabaseKind::MariaDB));
        QVERIFY(usesFastMysqlDump(DatabaseKind::TiDB));
        QVERIFY(!usesFastMysqlDump(DatabaseKind::Dolt));
        QVERIFY(!usesFastMysqlDump(DatabaseKind::OceanBase));
        QVERIFY(!usesFastMysqlDump(DatabaseKind::PostgreSQL));
    }

    void mockParallelDumpMinimalRttsAndCorrectness() {
        auto state = std::make_shared<SharedMockState>();
        MockMysqlDatabase metaDb(state);

        MysqlFastDumpOptions opts;
        opts.includeStructure = true;
        opts.includeData = true;
        opts.includeTriggers = true;
        opts.includeViews = true;
        opts.includeRoutines = true;
        opts.includeEvents = true;
        opts.addDropStatements = true;
        opts.omitSchemaQualifier = true;
        opts.cycleFreeOrder = true;
        opts.parallelism = 4;
        opts.dataPageRows = 3; // force multi-page keyset and offset pagination
        opts.maxRowsPerInsert = 2;
        opts.excludeTablePatterns = QStringList{QStringLiteral("tmp_*")};
        opts.globalWhereClause = QStringLiteral("1=1");
        opts.tableWhereClauses.insert(QStringLiteral("big_pk"), QStringLiteral("id >= 1"));
        opts.connectionFactory = [state]() -> std::unique_ptr<Database> {
            std::lock_guard<std::mutex> lock(state->mu);
            ++state->connectionsCreated;
            return std::make_unique<MockMysqlDatabase>(state);
        };

        int progressCalls = 0;
        opts.onProgress = [&](int, int, const QString&) { ++progressCalls; };

        QByteArray out;
        QBuffer buf(&out);
        buf.open(QIODevice::WriteOnly);
        TaskContext task;
        task.cancel = cancellation();
        writeMysqlFastDumpSql(metaDb, QStringLiteral("app"), buf, task, opts);

        const QString sql = QString::fromUtf8(out);

        // Minimal RTTs: no COLUMN_STATISTICS and no SHOW CREATE EVENT when 0 events exist.
        QCOMPARE(state->countMatching(QStringLiteral("COLUMN_STATISTICS")), 0);
        QCOMPARE(state->countMatching(QStringLiteral("SHOW CREATE EVENT")), 0);
        QCOMPARE(state->countMatching(QStringLiteral("information_schema.TABLES")), 1);
        QCOMPARE(state->countMatching(QStringLiteral("information_schema.COLUMNS")), 1);
        QCOMPARE(state->countMatching(QStringLiteral("information_schema.TRIGGERS")), 1);
        QCOMPARE(state->countMatching(QStringLiteral("information_schema.ROUTINES")), 1);
        QCOMPARE(state->countMatching(QStringLiteral("information_schema.EVENTS")), 1);
        QVERIFY(state->connectionsCreated >= 1 && state->connectionsCreated <= 3);
        QVERIFY(progressCalls > 0);

        // Excluded table and its trigger must not appear.
        QVERIFY(!sql.contains(QStringLiteral("tmp_skip")));
        QVERIFY(!sql.contains(QStringLiteral("trg_skipped")));

        // Deterministic table DDL ordering before data.
        int prevPos = -1;
        for (int i = 0; i < 10; ++i) {
            const int pos = sql.indexOf(
                QStringLiteral("-- Table structure for table `tbl_%1`").arg(i, 2, 10, QLatin1Char('0')));
            QVERIFY(pos > prevPos);
            prevPos = pos;
        }
        const int firstDataPos = sql.indexOf(QStringLiteral("-- Dumping data for table"));
        QVERIFY(firstDataPos > prevPos);

        // Keyset pagination exported all 7 rows of big_pk without generated columns.
        QVERIFY(!sql.contains(QStringLiteral("gen_col")));
        QVERIFY(!sql.contains(QStringLiteral("stored_gen")));
        for (int id = 1; id <= 7; ++id) {
            QVERIFY(sql.contains(QStringLiteral("(%1,'row_%1')").arg(id)));
        }
        QVERIFY(state->countMatching(QStringLiteral("WHERE (id >= 1)")) >= 1);

        // OFFSET pagination exported all 5 rows of no_pk.
        for (int i = 0; i < 5; ++i) {
            QVERIFY(sql.contains(QStringLiteral("('c_%1',%1)").arg(i)));
        }
        QVERIFY(state->countMatching(QStringLiteral("OFFSET 3")) >= 1);

        // Special literals: hex blob, empty binary -> '', BIT -> b'101', escaped UTF-8 string.
        QVERIFY(sql.contains(QStringLiteral("0xdeadbeef")));
        QVERIFY(!sql.contains(QStringLiteral(",0x,")));
        QVERIFY(sql.contains(QStringLiteral("0xdeadbeef,'',b'101','你好\\'world\\\\!\\n\\r'")));

        // Multi-view stub tables emitted before final views; schema qualifier omitted.
        QVERIFY(sql.contains(QStringLiteral("Temporary view structure stubs")));
        QVERIFY(sql.contains(QStringLiteral("/*!50001 DROP TABLE IF EXISTS `v_first` */")));
        QVERIFY(sql.contains(QStringLiteral("DROP TABLE IF EXISTS `big_pk`;")));
        QVERIFY(!sql.contains(QStringLiteral("`app`.")));

        // Routine and trigger exported with DELIMITER ;;
        QVERIFY(sql.contains(QStringLiteral("DROP PROCEDURE IF EXISTS `sp_hello`;")));
        QVERIFY(sql.contains(QStringLiteral("DROP TRIGGER IF EXISTS `trg_audit`;")));
        QVERIFY(sql.contains(QStringLiteral("DELIMITER ;;")));

        // UTC header emitted only when SET SESSION time_zone succeeded.
        QVERIFY(sql.contains(QStringLiteral("TIME_ZONE='+00:00'")));

        // Cancellation test.
        auto cancelState = std::make_shared<SharedMockState>();
        cancelState->cancelFlag = cancellation();
        cancelState->cancelAfterFirstDataQuery = true;
        MockMysqlDatabase cancelDb(cancelState);
        TaskContext cancelTask;
        cancelTask.cancel = cancelState->cancelFlag;
        MysqlFastDumpOptions cancelOpts;
        cancelOpts.parallelism = 1;
        QByteArray cancelOut;
        QBuffer cancelBuf(&cancelOut);
        cancelBuf.open(QIODevice::WriteOnly);
        bool threwCancel = false;
        try {
            writeMysqlFastDumpSql(cancelDb, QStringLiteral("app"), cancelBuf, cancelTask, cancelOpts);
        } catch (const std::exception&) {
            threwCancel = true;
        }
        QVERIFY(threwCancel);
        QVERIFY(cancelState->cancelFlag->load());

        // Truncated cell must throw instead of silently writing bad dump.
        auto truncState = std::make_shared<SharedMockState>();
        truncState->simulateCellTruncated = true;
        MockMysqlDatabase truncDb(truncState);
        MysqlFastDumpOptions truncOpts;
        truncOpts.parallelism = 1;
        truncOpts.includeStructure = false;
        QByteArray truncOut;
        QBuffer truncBuf(&truncOut);
        truncBuf.open(QIODevice::WriteOnly);
        bool threwTrunc = false;
        try {
            writeMysqlFastDumpSql(truncDb, QStringLiteral("app"), truncBuf, task, truncOpts);
        } catch (const std::exception&) {
            threwTrunc = true;
        }
        QVERIFY(threwTrunc);
    }

    void mysqlDumpCliArgsColumnStatsAndRemoteCompress() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::MySQL;
        profile.host = QStringLiteral("db.prod.example.com");
        profile.port = 3306;
        profile.user = QStringLiteral("admin");
        profile.database = QStringLiteral("shop");

        DumpConfig cfg;
        DumpTargetItem target;
        target.database = QStringLiteral("shop");

        const QStringList remoteArgs = buildMysqlDumpCliArgs(
            profile, cfg, target, QStringLiteral("/tmp/my.cnf"), true, true);
        QVERIFY(remoteArgs.contains(QStringLiteral("--column-statistics=0")));
        QVERIFY(remoteArgs.contains(QStringLiteral("--compress")));

        const QStringList noStatsArgs = buildMysqlDumpCliArgs(
            profile, cfg, target, QStringLiteral("/tmp/my.cnf"), true, true, true, true, false, false);
        QVERIFY(!noStatsArgs.contains(QStringLiteral("--column-statistics=0")));
        QVERIFY(!noStatsArgs.contains(QStringLiteral("--compress")));

        profile.host = QStringLiteral("127.0.0.1");
        const QStringList loopbackArgs = buildMysqlDumpCliArgs(
            profile, cfg, target, QStringLiteral("/tmp/my.cnf"), true, true);
        QVERIFY(loopbackArgs.contains(QStringLiteral("--column-statistics=0")));
        QVERIFY(!loopbackArgs.contains(QStringLiteral("--compress")));

        profile.host = QStringLiteral("db.prod.example.com");
        profile.advanced.socketFile = QStringLiteral("/tmp/mysql.sock");
        const QStringList socketArgs = buildMysqlDumpCliArgs(
            profile, cfg, target, QStringLiteral("/tmp/my.cnf"), true, true);
        QVERIFY(!socketArgs.contains(QStringLiteral("--compress")));

        profile.driver = DatabaseKind::MariaDB;
        profile.advanced.socketFile.clear();
        const QStringList mariaRemoteArgs = buildMysqlDumpCliArgs(
            profile, cfg, target, QStringLiteral("/tmp/maria.cnf"), true, true);
        QVERIFY(!mariaRemoteArgs.contains(QStringLiteral("--column-statistics=0")));
        QVERIFY(mariaRemoteArgs.contains(QStringLiteral("--compress")));
    }
};

QTEST_MAIN(MysqlFastDumpTest)
#include "mysql_fast_dump_test.moc"
