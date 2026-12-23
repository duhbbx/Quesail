// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/dameng_schema_export.hpp"
#include "quesail/database.hpp"
#include "quesail/sql_file_task.hpp"
#include "sqlite_fixture.hpp"

#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

class SqlFileErrorContextTest final : public QObject {
    Q_OBJECT

private slots:
    void damengMultilineErrorShowsNearbyContextAndCaret() {
        QStringList sqlLines;
        sqlLines << QStringLiteral("CREATE OR REPLACE PROCEDURE demo_proc AS");
        for (int i = 2; i <= 18; ++i)
            sqlLines << QStringLiteral("  -- body line %1").arg(i);
        sqlLines << QStringLiteral("CREATE TABLE bad_nested (id INT);");
        for (int i = 20; i <= 24; ++i)
            sqlLines << QStringLiteral("  -- tail line %1").arg(i);
        const QString err = QStringLiteral("第 19 行, 第 1 列[CREATE]附近出现错误:\n语法分析出错");
        const QString out = quesail::formatSqlFileErrorEntry(
            QStringLiteral("skylerx-dm8-DM_DEMO.sql"), err, 112, sqlLines.join(QLatin1Char('\n')), 112);

        QVERIFY(out.contains(QStringLiteral("skylerx-dm8-DM_DEMO.sql 第 112 行")));
        QVERIFY(out.contains(QStringLiteral("（报错位于第 130 行）")));
        QVERIFY(out.contains(QStringLiteral("报错附近 SQL：")));
        QVERIFY(out.contains(QStringLiteral("  127 |   -- body line 16")));
        QVERIFY(out.contains(QStringLiteral("> 130 | CREATE TABLE bad_nested (id INT);")));
        QVERIFY(out.contains(QStringLiteral("      | ^")));
        QVERIFY(out.contains(QStringLiteral("  133 |   -- tail line 22")));
        QVERIFY(out.contains(QStringLiteral("导出失败 SQL")));
    }

    void leadingBlankLinesUseSpanStartLine() {
        const QString sql = QStringLiteral("\n\nSELECT 1\nFROM t1\nWHERE bad_col = 1");
        const QString out = quesail::formatSqlFileErrorEntry(
            QStringLiteral("script.sql"),
            QStringLiteral("第 5 行附近出现错误:\n无效的列名[bad_col]"),
            112, sql, 110);

        QVERIFY(out.contains(QStringLiteral("script.sql 第 112 行")));
        QVERIFY(out.contains(QStringLiteral("（报错位于第 114 行）")));
        QVERIFY(out.contains(QStringLiteral("> 114 | WHERE bad_col = 1")));
    }

    void postgresAndMysqlLinePatternsAreParsed() {
        const QString sql = QStringLiteral("SELECT\n  a,\n  bad_expr\nFROM t");
        const QString pgOut = quesail::formatSqlFileErrorEntry(
            QStringLiteral("pg.sql"), QStringLiteral("ERROR: syntax error\nLINE 3:   bad_expr"), 10, sql, 10);
        QVERIFY(pgOut.contains(QStringLiteral("（报错位于第 12 行）")));
        QVERIFY(pgOut.contains(QStringLiteral(">  12 |   bad_expr")));

        const QString myOut = quesail::formatSqlFileErrorEntry(
            QStringLiteral("my.sql"), QStringLiteral("You have an error in your SQL syntax ... at line 2"), 20, sql, 20);
        QVERIFY(myOut.contains(QStringLiteral("（报错位于第 21 行）")));
        QVERIFY(myOut.contains(QStringLiteral(">  21 |   a,")));
    }

    void sqliteEndToEndShowsFailingStatement() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = quesail::test::sqliteFixture(dir.path());
        const QString path = dir.filePath(QStringLiteral("failing.sql"));
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write("CREATE TABLE ok_tbl (id INT);\nSELECT * FROM missing_table;\n");
        file.close();

        quesail::ConnectionProfile profile;
        profile.driver = quesail::DatabaseKind::SQLite;
        profile.database = dbPath;
        quesail::SqlFileTask req;
        req.files = {path};
        const auto res = quesail::executeSqlFileTask(profile, req, {quesail::cancellation(), {}});
        QVERIFY(res.error.contains(QStringLiteral("failing.sql 第 2 行")));
        QVERIFY(res.error.contains(QStringLiteral("missing_table")));
        QVERIFY(res.error.contains(QStringLiteral("失败语句：")));
        QVERIFY2(res.error.contains(QStringLiteral("    2 | SELECT * FROM missing_table")), qPrintable(res.error));
    }

    void longLineClippingAndEmptySqlFallback() {
        const QString longSql = QStringLiteral("SELECT '") + QString(260, QLatin1Char('x')) + QStringLiteral("' FROM t");
        const QString out = quesail::formatSqlFileErrorEntry(
            QStringLiteral("long.sql"), QStringLiteral("第 1 行, 第 150 列附近错误"), 1, longSql, 1);
        QVERIFY(out.contains(QStringLiteral("...")));
        QVERIFY(out.contains(QStringLiteral("^")));

        const QString emptyOut = quesail::formatSqlFileErrorEntry(
            QStringLiteral("empty.sql"), QStringLiteral("读取失败"), 0, {}, 0);
        QCOMPARE(emptyOut, QStringLiteral("empty.sql\n读取失败"));
    }

    void formatElapsedDurationTiersAndLiveTick() {
        QCOMPARE(quesail::formatElapsedDuration(0), QStringLiteral("0 ms"));
        QCOMPARE(quesail::formatElapsedDuration(350), QStringLiteral("350 ms"));
        QCOMPARE(quesail::formatElapsedDuration(1250), QStringLiteral("1.3 秒"));
        QCOMPARE(quesail::formatElapsedDuration(59949), QStringLiteral("59.9 秒"));
        QCOMPARE(quesail::formatElapsedDuration(59950), QStringLiteral("1 分 0 秒"));
        QCOMPARE(quesail::formatElapsedDuration(358165), QStringLiteral("5 分 58 秒"));
        QCOMPARE(quesail::formatElapsedDuration(3665000), QStringLiteral("1 小时 1 分 5 秒"));
        QCOMPARE(quesail::formatElapsedDuration(90060000), QStringLiteral("1 天 1 小时 1 分"));

        QCOMPARE(quesail::formatElapsedDuration(0, true), QStringLiteral("0 秒"));
        QCOMPARE(quesail::formatElapsedDuration(12500, true), QStringLiteral("12 秒"));
        QCOMPARE(quesail::formatElapsedDuration(358165, true), QStringLiteral("5 分 58 秒"));
    }

    void batchableDmlClassification() {
        using quesail::isBatchableSqlFileDml;
        const auto d = quesail::sql::Dialect::Oracle;
        QVERIFY(isBatchableSqlFileDml("INSERT INTO t (a) VALUES (1)", d));
        QVERIFY(isBatchableSqlFileDml("/* lead */ UPDATE t SET a = 2 WHERE id = 1", d));
        QVERIFY(isBatchableSqlFileDml("-- comment\nDELETE FROM t WHERE id = 1", d));
        QVERIFY(isBatchableSqlFileDml("MERGE INTO t USING s ON (t.id = s.id) WHEN MATCHED THEN UPDATE SET a = 1", d));
        QVERIFY(!isBatchableSqlFileDml("INSERT INTO t (a) VALUES (1) RETURNING id", quesail::sql::Dialect::PostgreSQL));
        QVERIFY(!isBatchableSqlFileDml("UPDATE t SET a = 1 OUTPUT inserted.id", quesail::sql::Dialect::SQLServer));
        QVERIFY(!isBatchableSqlFileDml("CREATE TABLE t (id INT)", d));
        QVERIFY(!isBatchableSqlFileDml("SELECT * FROM t", d));
        QVERIFY(!isBatchableSqlFileDml("COMMIT", d));
        QVERIFY(!isBatchableSqlFileDml("SET IDENTITY_INSERT t ON", d));
    }

    void batchedDmlExecutionAndPeriodicCommit() {
        struct MockBatchDb final : quesail::Database {
            int executeCalls = 0;
            int batchCalls = 0;
            int commitCalls = 0;
            int rollbackCalls = 0;
            bool autoCommit = true;
            QVector<bool> autoCommitHistory;
            QStringList executedSingle;
            int failBatchAtIndex = -1;
            bool batchSupported = true;
            QString failToken;

            quesail::QueryResult execute(const QString& sql, quesail::QueryLimits, const quesail::Cancellation&) override {
                ++executeCalls;
                executedSingle << sql;
                quesail::QueryResult r;
                if (!failToken.isEmpty() && sql.contains(failToken))
                    r.error = QStringLiteral("simulated failure on %1").arg(failToken);
                return r;
            }
            quesail::BatchExecutionResult executeBatch(const QStringList& stmts, const quesail::Cancellation&) override {
                ++batchCalls;
                quesail::BatchExecutionResult r;
                if (!batchSupported) {
                    r.supported = false;
                    return r;
                }
                if (failBatchAtIndex >= 0) {
                    r.failedIndex = failBatchAtIndex;
                    r.succeeded = failBatchAtIndex;
                    r.error = QStringLiteral("batch error");
                    failBatchAtIndex = -1;
                    return r;
                }
                for (int i = 0; i < stmts.size(); ++i) {
                    if (!failToken.isEmpty() && stmts.at(i).contains(failToken)) {
                        r.failedIndex = i;
                        r.succeeded = i;
                        r.error = QStringLiteral("batch error");
                        return r;
                    }
                }
                r.succeeded = stmts.size();
                return r;
            }
            void setAutoCommit(bool enabled) override {
                autoCommit = enabled;
                autoCommitHistory << enabled;
            }
            quesail::QueryResult transaction(quesail::TransactionAction a, const quesail::Cancellation&) override {
                if (a == quesail::TransactionAction::Commit) ++commitCalls;
                if (a == quesail::TransactionAction::Rollback) ++rollbackCalls;
                return {};
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return QStringLiteral("8.1.3"); }
        };

        quesail::ConnectionProfile dm;
        dm.driver = quesail::DatabaseKind::Dameng;
        const auto dialect = quesail::sql::Dialect::Oracle;

        // 1. 600 INSERTs + CREATE INDEX + 50 INSERTs -> fast batch path with periodic commits
        QByteArray sqlBytes;
        for (int i = 1; i <= 600; ++i)
            sqlBytes += QByteArray("INSERT INTO t (id) VALUES (") + QByteArray::number(i) + ");\n";
        sqlBytes += "CREATE INDEX idx_t ON t (id);\n";
        for (int i = 601; i <= 650; ++i)
            sqlBytes += QByteArray("INSERT INTO t (id) VALUES (") + QByteArray::number(i) + ");\n";
        const std::string_view src(sqlBytes.constData(), std::size_t(sqlBytes.size()));
        const auto spans = quesail::sql::splitStatements(src, dialect, {16 * 1024 * 1024, 10000});

        MockBatchDb db1;
        int failCount = 0;
        const auto sum1 = quesail::executeSqlFileStatementsBatched(
            db1, dm, src, spans, dialect, {10, 65536, 4096}, false, false, quesail::cancellation(),
            [&](int, const QString&, int, const QString&) { ++failCount; });
        QCOMPARE(failCount, 0);
        QCOMPARE(sum1.attempted, 651);
        QCOMPARE(sum1.succeeded, 651);
        QVERIFY2(db1.batchCalls <= 4, qPrintable(QString::number(db1.batchCalls)));
        QCOMPARE(db1.executeCalls, 1); // only CREATE INDEX
        QVERIFY(db1.commitCalls >= 2);
        QVERIFY(db1.autoCommit); // restored to true at end

        // 2. Batch failure rolls back and pinpoints exact failing line and SQL
        MockBatchDb db2;
        db2.failToken = QStringLiteral("(4)");
        QByteArray smallSql;
        for (int i = 1; i <= 6; ++i)
            smallSql += QByteArray("INSERT INTO t (id) VALUES (") + QByteArray::number(i) + ");\n";
        const std::string_view smallSrc(smallSql.constData(), std::size_t(smallSql.size()));
        const auto smallSpans = quesail::sql::splitStatements(smallSrc, dialect, {1024 * 1024, 1000});
        int failedLine = -1;
        QString failedSql;
        const auto sum2 = quesail::executeSqlFileStatementsBatched(
            db2, dm, smallSrc, smallSpans, dialect, {10, 65536, 4096}, false, false, quesail::cancellation(),
            [&](int line, const QString& sql, int, const QString&) { failedLine = line; failedSql = sql; });
        QCOMPARE(db2.rollbackCalls, 1);
        QCOMPARE(failedLine, 4);
        QVERIFY(failedSql.contains(QStringLiteral("VALUES (4)")));
        QVERIFY(sum2.stoppedOnError);
        QCOMPARE(sum2.succeeded, 3);
        QVERIFY(db2.autoCommit);

        // 3. Unsupported executeBatch falls back cleanly via single execute()
        MockBatchDb db3;
        db3.batchSupported = false;
        const auto sum3 = quesail::executeSqlFileStatementsBatched(
            db3, dm, smallSrc, smallSpans, dialect, {10, 65536, 4096}, false, false, quesail::cancellation(),
            [&](int, const QString&, int, const QString&) { QFAIL("unexpected error"); });
        QCOMPARE(sum3.succeeded, 6);
        QCOMPARE(db3.executeCalls, 6);
        QVERIFY(db3.autoCommit);
    }

    void damengMultiRowInsertCompaction() {
        QByteArray input;
        for (int i = 1; i <= 250; ++i) {
            input += QByteArray("INSERT INTO \"S\".\"T\" (\"ID\", \"TXT\") VALUES (")
                   + QByteArray::number(i) + ", 'a''b;c');\n";
        }
        const QByteArray compacted = quesail::compactDamengInsertRows(input, 100, 64 * 1024);
        QCOMPARE(compacted.count("INSERT INTO "), 3);
        QCOMPARE(compacted.count("'a''b;c'"), 250);
        QVERIFY(compacted.contains("VALUES\n(1, 'a''b;c'),\n(2, 'a''b;c')"));

        QByteArray withLob =
            "INSERT INTO \"S\".\"T\" (\"ID\", \"B\") VALUES (1, 'x');\n"
            "DECLARE\n  quesail_blob_2 BLOB;\nBEGIN\n  INSERT INTO \"S\".\"T\" (\"ID\", \"B\") VALUES (2, quesail_blob_2);\nEND;\n/\n"
            "INSERT INTO \"S\".\"T\" (\"ID\", \"B\") VALUES (3, 'y');\n";
        const QByteArray lobOut = quesail::compactDamengInsertRows(withLob, 100, 64 * 1024);
        QCOMPARE(lobOut.count("DECLARE\n"), 1);
        QCOMPARE(lobOut.count("\nEND;\n/\n"), 1);
        QCOMPARE(lobOut.count("INSERT INTO "), 3);
    }

    void runtimeInsertCoalescingCompactsAndSelfHealsOnRejection() {
        const auto d = quesail::sql::Dialect::Oracle;
        const QStringList mixed = {
            QStringLiteral("-- Table data: \"AAA\"\nINSERT INTO \"AAA\" (\"ID\", \"NAME\", \"AGE\") VALUES (1, '张洋', 1340)"),
            QStringLiteral("INSERT INTO \"AAA\" (\"ID\", \"NAME\", \"AGE\") VALUES (2, '无线机械键盘', 539)"),
            QStringLiteral("INSERT INTO \"AAA\" (\"ID\", \"NAME\", \"AGE\") VALUES (3, 'a''b(c)', 99)"),
            QStringLiteral("INSERT INTO \"BBB\" (\"ID\", \"DT\") VALUES (1, DATE '2026-11-02')"),
            QStringLiteral("INSERT INTO \"BBB\" (\"ID\", \"DT\") VALUES (2, TIMESTAMP '2026-12-11 14:35:58.000000')"),
            QStringLiteral("UPDATE \"BBB\" SET \"DT\" = NULL WHERE \"ID\" = 1"),
            QStringLiteral("INSERT INTO \"CCC\" (\"ID\") VALUES (1) ON CONFLICT (\"ID\") DO NOTHING"),
            QStringLiteral("INSERT INTO \"CCC\" (\"ID\") VALUES (2) ON CONFLICT (\"ID\") DO NOTHING"),
        };
        const QStringList out = quesail::coalesceSingleRowInserts(mixed, d, 100, 64 * 1024);
        QCOMPARE(out.size(), 5);
        QVERIFY(!out[0].contains(QStringLiteral("-- Table data")));
        QVERIFY(out[0].contains(QStringLiteral("'张洋'")));
        QVERIFY(out[0].contains(QStringLiteral("'无线机械键盘'")));
        QVERIFY(out[0].contains(QStringLiteral("'a''b(c)'")));
        QCOMPARE(out[0].count(QStringLiteral("),\n(")), 2);
        QCOMPARE(out[1].count(QStringLiteral("),\n(")), 1);
        QVERIFY(out[2].startsWith(QStringLiteral("UPDATE ")));
        QCOMPARE(out[3], mixed[6]);
        QCOMPARE(out[4], mixed[7]);

        struct CountingDb final : quesail::Database {
            int totalStatementsSent = 0;
            bool rejectMultiRow = false;
            bool autoCommit = true;
            quesail::QueryResult execute(const QString& sql, quesail::QueryLimits, const quesail::Cancellation&) override {
                ++totalStatementsSent;
                quesail::QueryResult r;
                if (rejectMultiRow && sql.contains(QStringLiteral("),\n(")))
                    r.error = QStringLiteral("multi-row VALUES unsupported");
                return r;
            }
            quesail::BatchExecutionResult executeBatch(const QStringList& stmts, const quesail::Cancellation&) override {
                totalStatementsSent += stmts.size();
                quesail::BatchExecutionResult r;
                for (int i = 0; i < stmts.size(); ++i) {
                    if (rejectMultiRow && stmts[i].contains(QStringLiteral("),\n("))) {
                        r.failedIndex = i;
                        r.succeeded = i;
                        r.error = QStringLiteral("multi-row VALUES unsupported");
                        return r;
                    }
                }
                r.succeeded = stmts.size();
                return r;
            }
            void setAutoCommit(bool enabled) override { autoCommit = enabled; }
            quesail::QueryResult transaction(quesail::TransactionAction, const quesail::Cancellation&) override { return {}; }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return QStringLiteral("8.1.3"); }
        };

        quesail::ConnectionProfile my;
        my.driver = quesail::DatabaseKind::MySQL;

        QByteArray big;
        for (int i = 1; i <= 500; ++i)
            big += QByteArray("INSERT INTO \"AAA\" (\"ID\", \"NAME\") VALUES (") + QByteArray::number(i) + ", '张洋');\n";
        for (int i = 1; i <= 500; ++i)
            big += QByteArray("INSERT INTO \"BBB\" (\"ID\", \"NAME\") VALUES (") + QByteArray::number(i) + ", '李磊');\n";
        const std::string_view bigSrc(big.constData(), std::size_t(big.size()));
        const auto bigSpans = quesail::sql::splitStatements(bigSrc, d, {16 * 1024 * 1024, 10000});

        CountingDb db1;
        const auto sum1 = quesail::executeSqlFileStatementsBatched(
            db1, my, bigSrc, bigSpans, d, {10, 65536, 4096}, false, false, quesail::cancellation(),
            [](int, const QString&, int, const QString&) { QFAIL("unexpected error"); });
        QCOMPARE(sum1.attempted, 1000);
        QCOMPARE(sum1.succeeded, 1000);
        QVERIFY2(db1.totalStatementsSent <= 12, qPrintable(QString::number(db1.totalStatementsSent)));
        QVERIFY(db1.autoCommit);

        // Self-healing fallback when server rejects multi-row VALUES syntax
        QByteArray six;
        for (int i = 1; i <= 6; ++i)
            six += QByteArray("INSERT INTO \"AAA\" (\"ID\") VALUES (") + QByteArray::number(i) + ");\n";
        const std::string_view sixSrc(six.constData(), std::size_t(six.size()));
        const auto sixSpans = quesail::sql::splitStatements(sixSrc, d, {1024 * 1024, 100});
        CountingDb db2;
        db2.rejectMultiRow = true;
        int fails = 0;
        const auto sum2 = quesail::executeSqlFileStatementsBatched(
            db2, my, sixSrc, sixSpans, d, {10, 65536, 4096}, false, false, quesail::cancellation(),
            [&](int, const QString&, int, const QString&) { ++fails; });
        QCOMPARE(fails, 0);
        QCOMPARE(sum2.succeeded, 6);
        QVERIFY(db2.autoCommit);
    }

    void preparedInsertBatchGroupingAndExecution() {
        const auto d = quesail::sql::Dialect::Oracle;
        const QStringList stmts = {
            QStringLiteral("-- Table data: \"CUSTOMERS\"\nINSERT INTO \"CUSTOMERS\" (\"ID\", \"AMT\", \"NAME\", \"OPT\", \"ALLNULL\", \"DT\", \"TM\", \"TS\", \"CREATED\", \"FLAG\") VALUES (1, 10, '张洋', NULL, NULL, DATE '2026-11-02', TIME '14:35:58', TIMESTAMP '2026-12-11 14:35:58.000000', SYSDATE, TRUE)"),
            QStringLiteral("INSERT INTO \"CUSTOMERS\" (\"ID\", \"AMT\", \"NAME\", \"OPT\", \"ALLNULL\", \"DT\", \"TM\", \"TS\", \"CREATED\", \"FLAG\") VALUES (-2, 12.50, 'a''b', 'ok', NULL, DATE '2026-11-03', TIME '09:00:00.123', TIMESTAMP '2026-12-12 01:02:03.456789', SYSDATE, FALSE)"),
            QStringLiteral("INSERT INTO \"CUSTOMERS\" (\"ID\", \"AMT\", \"NAME\", \"OPT\", \"ALLNULL\", \"DT\", \"TM\", \"TS\", \"CREATED\", \"FLAG\") VALUES (3, 15, '李磊', NULL, NULL, NULL, NULL, NULL, SYSDATE, NULL)"),
            // Incompatible type on column 0 splits group (single row not emitted)
            QStringLiteral("INSERT INTO \"CUSTOMERS\" (\"ID\", \"AMT\", \"NAME\", \"OPT\", \"ALLNULL\", \"DT\", \"TM\", \"TS\", \"CREATED\", \"FLAG\") VALUES ('X', 1, 'z', NULL, NULL, DATE '2026-11-03', TIME '09:00:00', TIMESTAMP '2026-12-12 01:02:03', SYSDATE, TRUE)"),
        };
        const auto groups = quesail::buildPreparedInsertBatches(stmts, d, 500, 1024 * 1024);
        QCOMPARE(groups.size(), 1);
        const auto& g = groups[0];
        QCOMPARE(g.startIndex, 0);
        QCOMPARE(g.count, 3);
        QVERIFY(!g.sqlTemplate.contains(QStringLiteral("-- Table data")));
        QCOMPARE(g.sqlTemplate,
                 QStringLiteral("INSERT INTO \"CUSTOMERS\" (\"ID\", \"AMT\", \"NAME\", \"OPT\", \"ALLNULL\", \"DT\", \"TM\", \"TS\", \"CREATED\", \"FLAG\") VALUES (?, ?, ?, ?, NULL, ?, ?, ?, SYSDATE, ?)"));
        QCOMPARE(g.paramRows.size(), 3);
        QCOMPARE(g.paramRows[0].size(), 8);
        QCOMPARE(g.paramRows[0][0].toLongLong(), 1LL);
        QCOMPARE(g.paramRows[1][0].toLongLong(), -2LL);
        // Int promoted to Decimal (JdbcTypedParameter type 3)
        QCOMPARE(g.paramRows[0][1].userType(), qMetaTypeId<quesail::JdbcTypedParameter>());
        QCOMPARE(g.paramRows[0][1].value<quesail::JdbcTypedParameter>().type, 3);
        QCOMPARE(g.paramRows[0][1].value<quesail::JdbcTypedParameter>().value.toString(), QStringLiteral("10"));
        QCOMPARE(g.paramRows[1][1].value<quesail::JdbcTypedParameter>().value.toString(), QStringLiteral("12.50"));
        QCOMPARE(g.paramRows[0][2].toString(), QStringLiteral("张洋"));
        QCOMPARE(g.paramRows[1][2].toString(), QStringLiteral("a'b"));
        QCOMPARE(g.paramRows[0][3].value<quesail::JdbcTypedParameter>().type, 12);
        QVERIFY(g.paramRows[0][3].value<quesail::JdbcTypedParameter>().value.isNull());
        QCOMPARE(g.paramRows[1][3].toString(), QStringLiteral("ok"));
        QCOMPARE(g.paramRows[0][4].value<quesail::JdbcTypedParameter>().type, 91);
        QCOMPARE(g.paramRows[0][4].value<quesail::JdbcTypedParameter>().value.toString(), QStringLiteral("2026-11-02"));
        QCOMPARE(g.paramRows[0][5].value<quesail::JdbcTypedParameter>().type, 92);
        QCOMPARE(g.paramRows[1][5].value<quesail::JdbcTypedParameter>().value.toString(), QStringLiteral("09:00:00.123"));
        QCOMPARE(g.paramRows[0][6].value<quesail::JdbcTypedParameter>().type, 93);
        QCOMPARE(g.paramRows[1][6].value<quesail::JdbcTypedParameter>().value.toString(), QStringLiteral("2026-12-12 01:02:03.456789"));
        QCOMPARE(g.paramRows[0][7].toBool(), true);
        QCOMPARE(g.paramRows[1][7].toBool(), false);
        QCOMPARE(g.paramRows[2][7].value<quesail::JdbcTypedParameter>().type, 16);
        QVERIFY(g.paramRows[2][7].value<quesail::JdbcTypedParameter>().value.isNull());

        // MySQL backslash inside single quotes must stay RawExpr (not mis-unescaped)
        const QStringList mysqlBs = {
            QStringLiteral("INSERT INTO t (s) VALUES ('a\\'b')"),
            QStringLiteral("INSERT INTO t (s) VALUES ('c\\'d')"),
        };
        QVERIFY(quesail::buildPreparedInsertBatches(mysqlBs, quesail::sql::Dialect::MySQL).isEmpty());

        QVERIFY(!quesail::supportsMultiRowValuesInsert(quesail::DatabaseKind::Dameng));
        QVERIFY(quesail::prefersPreparedBatchInsert(quesail::DatabaseKind::Dameng));

        struct MockPreparedDb final : quesail::Database {
            int preparedCalls = 0;
            int batchCalls = 0;
            int singleCalls = 0;
            int commits = 0;
            int rollbacks = 0;
            bool unsupported = false;
            bool rejectPrepared = false;
            int failId = -1;
            bool autoCommit = true;
            QVector<int> uncommittedIds;
            QVector<int> committedIds;

            quesail::QueryResult execute(const QString& sql, quesail::QueryLimits, const quesail::Cancellation&) override {
                ++singleCalls;
                quesail::QueryResult r;
                if (failId >= 0 && sql.contains(QStringLiteral("VALUES (%1,").arg(failId))) {
                    r.error = QStringLiteral("row %1 failed").arg(failId);
                    return r;
                }
                if (sql.contains(QStringLiteral("VALUES ("))) {
                    const int open = sql.indexOf(QStringLiteral("VALUES (")) + 8;
                    const int comma = sql.indexOf(',', open);
                    if (comma > open)
                        uncommittedIds.append(sql.mid(open, comma - open).trimmed().toInt());
                }
                return r;
            }
            quesail::BatchExecutionResult executeBatch(const QStringList& stmts, const quesail::Cancellation&) override {
                ++batchCalls;
                quesail::BatchExecutionResult r;
                r.succeeded = stmts.size();
                return r;
            }
            quesail::BatchExecutionResult executePreparedBatch(const QString&, const QVector<QVector<QVariant>>& rows,
                                                               const quesail::Cancellation&) override {
                ++preparedCalls;
                quesail::BatchExecutionResult r;
                if (unsupported) {
                    r.supported = false;
                    return r;
                }
                if (rejectPrepared) {
                    r.failedIndex = 0;
                    r.error = QStringLiteral("prepared batch rejected");
                    return r;
                }
                for (int i = 0; i < rows.size(); ++i) {
                    const int id = rows[i][0].toInt();
                    if (failId == id) {
                        r.failedIndex = i;
                        r.succeeded = i;
                        r.error = QStringLiteral("row %1 failed").arg(id);
                        return r;
                    }
                    uncommittedIds.append(id);
                }
                r.succeeded = rows.size();
                return r;
            }
            void setAutoCommit(bool enabled) override { autoCommit = enabled; }
            quesail::QueryResult transaction(quesail::TransactionAction act, const quesail::Cancellation&) override {
                if (act == quesail::TransactionAction::Commit) {
                    ++commits;
                    committedIds += uncommittedIds;
                    uncommittedIds.clear();
                } else if (act == quesail::TransactionAction::Rollback) {
                    ++rollbacks;
                    uncommittedIds.clear();
                }
                return {};
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return QStringLiteral("8.1.3"); }
        };

        quesail::ConnectionProfile dm;
        dm.driver = quesail::DatabaseKind::Dameng;

        // 1. Happy path: leading comment + 200 rows + SET IDENTITY_INSERT + COMMIT -> 1 prepared call
        QByteArray dmScript;
        dmScript += "SET IDENTITY_INSERT \"CUSTOMERS\" ON;\n";
        dmScript += "-- Table data: \"CUSTOMERS\"\n";
        for (int i = 1; i <= 200; ++i) {
            dmScript += QByteArray("INSERT INTO \"CUSTOMERS\" (\"ID\", \"NAME\", \"DT\", \"OPT\") VALUES (")
                      + QByteArray::number(i) + ", '张洋', DATE '2026-11-02', NULL);\n";
        }
        dmScript += "SET IDENTITY_INSERT \"CUSTOMERS\" OFF;\nCOMMIT;\n";
        const std::string_view dmSrc(dmScript.constData(), std::size_t(dmScript.size()));
        const auto dmSpans = quesail::sql::splitStatements(dmSrc, d, {16 * 1024 * 1024, 10000});

        MockPreparedDb okDb;
        const auto okSum = quesail::executeSqlFileStatementsBatched(
            okDb, dm, dmSrc, dmSpans, d, {10, 65536, 4096}, false, false, quesail::cancellation(),
            [](int, const QString&, int, const QString&) { QFAIL("unexpected error"); });
        QCOMPARE(okSum.attempted, 203);
        QCOMPARE(okSum.succeeded, 203);
        QCOMPARE(okDb.preparedCalls, 1);
        QCOMPARE(okDb.batchCalls, 0);
        QCOMPARE(okDb.committedIds.size(), 200);
        QVERIFY(okDb.autoCommit);

        // 2. Multi-batch failure: batch 1 (500 rows) committed; batch 2 fails at row 502 -> only batch 2 rolled back & replayed
        QByteArray twoBatch;
        for (int i = 1; i <= 510; ++i) {
            twoBatch += QByteArray("INSERT INTO \"T\" (\"ID\", \"NAME\") VALUES (")
                      + QByteArray::number(i) + ", 'ok');\n";
        }
        const std::string_view tbSrc(twoBatch.constData(), std::size_t(twoBatch.size()));
        const auto tbSpans = quesail::sql::splitStatements(tbSrc, d, {16 * 1024 * 1024, 10000});

        MockPreparedDb failDb;
        failDb.failId = 502;
        int failLine = 0;
        QString failSql;
        const auto failSum = quesail::executeSqlFileStatementsBatched(
            failDb, dm, tbSrc, tbSpans, d, {10, 65536, 4096}, false, true, quesail::cancellation(),
            [&](int line, const QString& sql, int, const QString&) { failLine = line; failSql = sql; });
        QCOMPARE(failLine, 502);
        QVERIFY(failSql.contains(QStringLiteral("VALUES (502,")));
        QCOMPARE(failSum.attempted, 510);
        QCOMPARE(failSum.succeeded, 509);
        QCOMPARE(failDb.preparedCalls, 2);
        QCOMPARE(failDb.rollbacks, 1);
        QCOMPARE(failDb.committedIds.size(), 509);
        QVERIFY(!failDb.committedIds.contains(502));
        QVERIFY(failDb.committedIds.contains(1));
        QVERIFY(failDb.committedIds.contains(500));
        QVERIFY(failDb.committedIds.contains(510));

        // 3. Self-healing fallback when executePreparedBatch fails while all single-row replays succeed
        MockPreparedDb healDb;
        healDb.rejectPrepared = true;
        int healFails = 0;
        const auto healSum = quesail::executeSqlFileStatementsBatched(
            healDb, dm, dmSrc, dmSpans, d, {10, 65536, 4096}, false, false, quesail::cancellation(),
            [&](int, const QString&, int, const QString&) { ++healFails; });
        QCOMPARE(healFails, 0);
        QCOMPARE(healSum.succeeded, 203);
        QCOMPARE(healDb.preparedCalls, 1);
        QVERIFY(healDb.autoCommit);

        // 4. Graceful fallback when executePreparedBatch returns supported = false
        MockPreparedDb unsupDb;
        unsupDb.unsupported = true;
        const auto unsupSum = quesail::executeSqlFileStatementsBatched(
            unsupDb, dm, dmSrc, dmSpans, d, {10, 65536, 4096}, false, false, quesail::cancellation(),
            [](int, const QString&, int, const QString&) { QFAIL("unexpected error"); });
        QCOMPARE(unsupSum.succeeded, 203);
        QCOMPARE(unsupDb.preparedCalls, 1);
        QCOMPARE(unsupDb.batchCalls, 1);
        QVERIFY(unsupDb.autoCommit);
    }

    void nativeMultiRowCoalescingAndJdbcCoverage() {
        // Coverage check for newly enabled transactional JDBC drivers vs non-transactional engines
        for (const auto kind : {
                 quesail::DatabaseKind::CustomJdbc,
                 quesail::DatabaseKind::MogDb,
                 quesail::DatabaseKind::H2,
                 quesail::DatabaseKind::Informix,
                 quesail::DatabaseKind::OceanBaseOracle,
                 quesail::DatabaseKind::Dameng,
                 quesail::DatabaseKind::Oracle,
             }) {
            quesail::ConnectionProfile p;
            p.driver = kind;
            QVERIFY2(quesail::prefersPreparedBatchInsert(kind), qPrintable(quesail::databaseKindKey(kind)));
            QVERIFY2(quesail::supportsSqlFileBatchCommit(p), qPrintable(quesail::databaseKindKey(kind)));
        }
        for (const auto kind : {
                 quesail::DatabaseKind::Access,
                 quesail::DatabaseKind::Trino,
                 quesail::DatabaseKind::ClickHouse,
             }) {
            quesail::ConnectionProfile p;
            p.driver = kind;
            QVERIFY2(!quesail::supportsSqlFileBatchCommit(p), qPrintable(quesail::databaseKindKey(kind)));
        }

        struct NativeCoalesceDb final : quesail::Database {
            int executeCalls = 0;
            int commits = 0;
            int rollbacks = 0;
            bool autoCommit = true;
            bool rejectCoalesced = false;
            int failId = -1;
            QVector<int> uncommittedIds;
            QVector<int> committedIds;

            quesail::QueryResult execute(const QString& sql, quesail::QueryLimits, const quesail::Cancellation&) override {
                ++executeCalls;
                quesail::QueryResult r;
                const bool isMulti = sql.contains(QStringLiteral("),\n("));
                if (rejectCoalesced && isMulti) {
                    r.error = QStringLiteral("multi-row VALUES rejected");
                    return r;
                }
                if (failId >= 0 && sql.contains(QStringLiteral("(%1, 'v')").arg(failId))) {
                    r.error = QStringLiteral("row %1 failed").arg(failId);
                    return r;
                }
                int pos = 0;
                while ((pos = sql.indexOf(QLatin1Char('('), pos)) >= 0) {
                    const int comma = sql.indexOf(QStringLiteral(", 'v')"), pos);
                    if (comma > pos + 1) {
                        bool ok = false;
                        const int id = sql.mid(pos + 1, comma - pos - 1).trimmed().toInt(&ok);
                        if (ok) uncommittedIds.append(id);
                    }
                    pos += 1;
                }
                return r;
            }
            void setAutoCommit(bool enabled) override { autoCommit = enabled; }
            quesail::QueryResult transaction(quesail::TransactionAction act, const quesail::Cancellation&) override {
                if (act == quesail::TransactionAction::Commit) {
                    ++commits;
                    committedIds += uncommittedIds;
                    uncommittedIds.clear();
                } else if (act == quesail::TransactionAction::Rollback) {
                    ++rollbacks;
                    uncommittedIds.clear();
                }
                return {};
            }
            QStringList tables() override { return {}; }
            QString serverVersion() override { return QStringLiteral("8.4.0"); }
        };

        QByteArray script;
        for (int i = 1; i <= 250; ++i) {
            script += QByteArray("INSERT INTO t (id, v) VALUES (") + QByteArray::number(i) + ", 'v');\n";
        }
        const auto d = quesail::sql::Dialect::MySQL;
        const std::string_view src(script.constData(), std::size_t(script.size()));
        const auto spans = quesail::sql::splitStatements(src, d, {16 * 1024 * 1024, 10000});

        // 1. Happy path: 250 single-row INSERTs -> 3 coalesced execute() calls (100 + 100 + 50)
        for (const auto kind : {
                 quesail::DatabaseKind::MySQL,
                 quesail::DatabaseKind::PostgreSQL,
                 quesail::DatabaseKind::SQLite,
             }) {
            quesail::ConnectionProfile p;
            p.driver = kind;
            NativeCoalesceDb db;
            const auto sum = quesail::executeSqlFileStatementsBatched(
                db, p, src, spans, d, {10, 65536, 4096}, false, false, quesail::cancellation(),
                [](int, const QString&, int, const QString&) { QFAIL("unexpected error"); });
            QCOMPARE(sum.attempted, 250);
            QCOMPARE(sum.succeeded, 250);
            QCOMPARE(db.executeCalls, 3);
            QCOMPARE(db.committedIds.size(), 250);
            QVERIFY(db.autoCommit);
        }

        // 2. Failure inside batch 2 (row 502): batch 1 preserved, batch 2 rolled back & replayed
        QByteArray big;
        for (int i = 1; i <= 510; ++i) {
            big += QByteArray("INSERT INTO t (id, v) VALUES (") + QByteArray::number(i) + ", 'v');\n";
        }
        const std::string_view bigSrc(big.constData(), std::size_t(big.size()));
        const auto bigSpans = quesail::sql::splitStatements(bigSrc, d, {16 * 1024 * 1024, 10000});
        quesail::ConnectionProfile my;
        my.driver = quesail::DatabaseKind::MySQL;
        NativeCoalesceDb failDb;
        failDb.failId = 502;
        int failLine = 0;
        QString failSql;
        const auto failSum = quesail::executeSqlFileStatementsBatched(
            failDb, my, bigSrc, bigSpans, d, {10, 65536, 4096}, false, true, quesail::cancellation(),
            [&](int line, const QString& sql, int, const QString&) { failLine = line; failSql = sql; });
        QCOMPARE(failLine, 502);
        QVERIFY(failSql.contains(QStringLiteral("(502, 'v')")));
        QCOMPARE(failSum.attempted, 510);
        QCOMPARE(failSum.succeeded, 509);
        QCOMPARE(failDb.rollbacks, 1);
        QCOMPARE(failDb.committedIds.size(), 509);
        QVERIFY(!failDb.committedIds.contains(502));
        QVERIFY(failDb.committedIds.contains(1));
        QVERIFY(failDb.committedIds.contains(500));
        QVERIFY(failDb.committedIds.contains(510));

        // 3. Self-healing disables allowCoalesce when coalesced fails but single-row replays succeed
        NativeCoalesceDb healDb;
        healDb.rejectCoalesced = true;
        int healFails = 0;
        const auto healSum = quesail::executeSqlFileStatementsBatched(
            healDb, my, bigSrc, bigSpans, d, {10, 65536, 4096}, false, false, quesail::cancellation(),
            [&](int, const QString&, int, const QString&) { ++healFails; });
        QCOMPARE(healFails, 0);
        QCOMPARE(healSum.succeeded, 510);
        QCOMPARE(healDb.rollbacks, 1);
        // Batch 1 tried 1 coalesced chunk (failed) + replayed 500 singles; batch 2 ran 10 singles directly (no coalescing).
        QCOMPARE(healDb.executeCalls, 1 + 500 + 10);
        QVERIFY(healDb.autoCommit);
    }

    void sqliteEndToEndSqlFileThroughLeasedDatabase() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = quesail::test::sqliteFixture(dir.path());
        const QString sqlPath = dir.filePath(QStringLiteral("seed.sql"));

        QFile sqlFile(sqlPath);
        QVERIFY(sqlFile.open(QIODevice::WriteOnly | QIODevice::Truncate));
        sqlFile.write("CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT NOT NULL);\n");
        for (int i = 1; i <= 250; ++i) {
            sqlFile.write(QStringLiteral("INSERT INTO items (id, name) VALUES (%1, 'item_%1');\n").arg(i).toUtf8());
        }
        sqlFile.close();

        quesail::ConnectionProfile profile;
        profile.driver = quesail::DatabaseKind::SQLite;
        profile.database = dbPath;

        quesail::SqlFileTask task;
        task.files = {sqlPath};
        quesail::TaskContext ctx;
        ctx.cancel = quesail::cancellation();

        const quesail::TaskResult res = quesail::executeSqlFileTask(profile, task, ctx);
        QVERIFY2(res.error.isEmpty(), qPrintable(res.error));
        QVERIFY(res.detail.contains(QStringLiteral("251")));

        auto db = quesail::connectDatabase(profile);
        const auto check = db->execute(QStringLiteral("SELECT COUNT(*), MIN(id), MAX(id) FROM items"),
                                       {10, 65536, 4096}, quesail::cancellation());
        QVERIFY2(check.error.isEmpty(), qPrintable(check.error));
        QCOMPARE(check.rows.size(), 1);
        QCOMPARE(check.rows[0][0].toInt(), 250);
        QCOMPARE(check.rows[0][1].toInt(), 1);
        QCOMPARE(check.rows[0][2].toInt(), 250);
    }
};

QTEST_GUILESS_MAIN(SqlFileErrorContextTest)
#include "sql_file_error_context_test.moc"
