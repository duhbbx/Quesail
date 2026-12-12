#include "quesail/data_compare.hpp"
#include "quesail/database.hpp"

#include <QDir>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>
#include <stdexcept>

using namespace quesail;

namespace {

ConnectionProfile sqliteProfile(const QString &path) {
    QFile f(path);
    if (!f.exists()) {
        if (!f.open(QIODevice::WriteOnly))
            throw std::runtime_error(f.errorString().toStdString());
        f.close();
    }
    ConnectionProfile profile;
    profile.driver = DatabaseKind::SQLite;
    profile.database = path;
    profile.name = QFileInfo(path).baseName();
    return profile;
}

CatalogNode sqliteTableNode(const QString &tableName) {
    CatalogNode node;
    node.kind = QStringLiteral("table");
    node.schema = QStringLiteral("main");
    node.name = tableName;
    node.object = tableName;
    return node;
}

void execSql(Database &db, const QString &sql) {
    const auto res = db.execute(sql, {}, cancellation());
    if (!res.error.isEmpty())
        throw std::runtime_error((res.error + QLatin1Char('\n') + sql).toStdString());
}

} // namespace

class DataCompareTest final : public QObject {
    Q_OBJECT

private slots:
    void compositePrimaryKeyCompareSyncAndRecompare() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto src = sqliteProfile(QDir(dir.path()).filePath(QStringLiteral("src.db")));
        const auto dst = sqliteProfile(QDir(dir.path()).filePath(QStringLiteral("dst.db")));
        const auto table = sqliteTableNode(QStringLiteral("items"));

        {
            auto db = connectDatabase(src);
            execSql(*db, QStringLiteral(
                "CREATE TABLE items ("
                "tenant_id INTEGER NOT NULL, "
                "item_id INTEGER NOT NULL, "
                "title TEXT, "
                "price REAL, "
                "note TEXT, "
                "payload BLOB, "
                "PRIMARY KEY (tenant_id, item_id))"));
            execSql(*db, QStringLiteral(
                "INSERT INTO items VALUES (1, 10, 'Alpha', 12.5, 'same', X'0102')"));
            execSql(*db, QStringLiteral(
                "INSERT INTO items VALUES (1, 20, 'O''Brien', 19.75, 'updated', X'AABBCC')"));
            execSql(*db, QStringLiteral(
                "INSERT INTO items VALUES (2, 10, 'New Row', 5.0, NULL, X'DEADBEEF')"));
        }
        {
            auto db = connectDatabase(dst);
            execSql(*db, QStringLiteral(
                "CREATE TABLE items ("
                "tenant_id INTEGER NOT NULL, "
                "item_id INTEGER NOT NULL, "
                "title TEXT, "
                "price REAL, "
                "note TEXT, "
                "payload BLOB, "
                "PRIMARY KEY (tenant_id, item_id))"));
            execSql(*db, QStringLiteral(
                "INSERT INTO items VALUES (1, 10, 'Alpha', 12.5, 'same', X'0102')"));
            execSql(*db, QStringLiteral(
                "INSERT INTO items VALUES (1, 20, 'Old Title', 19.75, 'old', X'0001')"));
            execSql(*db, QStringLiteral(
                "INSERT INTO items VALUES (2, 99, 'To Delete', 1.25, 'gone', NULL)"));
        }

        const auto initial = compareTableData(src, table, dst, table);
        QVERIFY(!initial.cancelled);
        QVERIFY(!initial.truncated);
        QCOMPARE(initial.keyColumns, (QStringList{QStringLiteral("tenant_id"), QStringLiteral("item_id")}));
        QCOMPARE(initial.identicalCount, 1);
        QCOMPARE(initial.differentCount, 1);
        QCOMPARE(initial.onlyInSourceCount, 1);
        QCOMPARE(initial.onlyInTargetCount, 1);
        QCOMPARE(initial.diffs.size(), 4);

        QVector<int> syncIndexes;
        for (int i = 0; i < initial.diffs.size(); ++i) {
            if (initial.diffs[i].kind != DataRowDiffKind::Identical)
                syncIndexes.append(i);
            if (initial.diffs[i].kind == DataRowDiffKind::Different) {
                // Columns: 0=tenant_id, 1=item_id, 2=title, 3=price, 4=note, 5=payload
                QCOMPARE(initial.diffs[i].changedColumns, (QVector<int>{2, 4, 5}));
            }
        }

        const QStringList statements = generateDataSyncSql(dst, table, initial, syncIndexes);
        QCOMPARE(statements.size(), 3);
        QVERIFY(statements[0].startsWith(QStringLiteral("UPDATE ")));
        QVERIFY(statements[0].contains(QStringLiteral("O''Brien")));
        QVERIFY(statements[1].startsWith(QStringLiteral("INSERT INTO ")));
        QVERIFY(statements[1].contains(QStringLiteral("X'deadbeef'"), Qt::CaseInsensitive));
        QVERIFY(statements[2].startsWith(QStringLiteral("DELETE FROM ")));

        const auto applied = applyDataSyncSql(dst, statements, 2);
        QVERIFY2(applied.error.isEmpty(), qPrintable(applied.error));
        QVERIFY(!applied.cancelled);
        QVERIFY(!applied.rolledBack);
        QCOMPARE(applied.appliedStatements, 3);

        const auto after = compareTableData(src, table, dst, table);
        QCOMPARE(after.identicalCount, 3);
        QCOMPARE(after.onlyInSourceCount, 0);
        QCOMPARE(after.onlyInTargetCount, 0);
        QCOMPARE(after.differentCount, 0);
    }

    void compareOptionsNullEmptyTrimCaseAndFloatEpsilon() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto src = sqliteProfile(QDir(dir.path()).filePath(QStringLiteral("opt_src.db")));
        const auto dst = sqliteProfile(QDir(dir.path()).filePath(QStringLiteral("opt_dst.db")));
        const auto table = sqliteTableNode(QStringLiteral("metrics"));

        {
            auto db = connectDatabase(src);
            execSql(*db, QStringLiteral(
                "CREATE TABLE metrics (id INTEGER PRIMARY KEY, label TEXT, empty_or_null TEXT, num_zero INTEGER, val REAL)"));
            execSql(*db, QStringLiteral(
                "INSERT INTO metrics VALUES (1, '  Alice  ', NULL, NULL, 1.00000000001)"));
            execSql(*db, QStringLiteral(
                "INSERT INTO metrics VALUES (2, 'Beta', 'x', 1, 2.5)"));
        }
        {
            auto db = connectDatabase(dst);
            execSql(*db, QStringLiteral(
                "CREATE TABLE metrics (id INTEGER PRIMARY KEY, label TEXT, empty_or_null TEXT, num_zero INTEGER, val REAL)"));
            execSql(*db, QStringLiteral(
                "INSERT INTO metrics VALUES (1, 'alice', '', 0, 1.0)"));
            execSql(*db, QStringLiteral(
                "INSERT INTO metrics VALUES (2, 'beta', 'x', 1, 2.501)"));
        }

        // Default options: val within 1e-9 is equal, but label & empty_or_null & num_zero differ on row 1,
        // and label & val differ on row 2.
        const auto strictRes = compareTableData(src, table, dst, table);
        QCOMPARE(strictRes.differentCount, 2);
        QCOMPARE(strictRes.identicalCount, 0);
        // Row 1: col 1 (label), col 2 (empty_or_null), col 3 (num_zero); col 4 (val) within epsilon!
        QCOMPARE(strictRes.diffs[0].changedColumns, (QVector<int>{1, 2, 3}));
        // Row 2: col 1 (label), col 4 (val: 2.5 vs 2.501)
        QCOMPARE(strictRes.diffs[1].changedColumns, (QVector<int>{1, 4}));

        // Enable trimStrings + caseInsensitiveStrings + nullEqualsEmpty:
        // Row 1 still differs ONLY on num_zero (NULL vs 0 must NOT match under nullEqualsEmpty!).
        DataCompareOptions relaxed;
        relaxed.trimStrings = true;
        relaxed.caseInsensitiveStrings = true;
        relaxed.nullEqualsEmpty = true;
        relaxed.floatEpsilon = 1e-9;

        const auto relaxedRes = compareTableData(src, table, dst, table, relaxed);
        QCOMPARE(relaxedRes.differentCount, 2);
        QCOMPARE(relaxedRes.diffs[0].changedColumns, (QVector<int>{3}));
        QCOMPARE(relaxedRes.diffs[1].changedColumns, (QVector<int>{4}));

        // Larger epsilon makes row 2 identical too.
        relaxed.floatEpsilon = 0.01;
        const auto wideRes = compareTableData(src, table, dst, table, relaxed);
        QCOMPARE(wideRes.identicalCount, 1);
        QCOMPARE(wideRes.differentCount, 1);
    }

    void keylessTableValidationCustomKeysAndBatchRollback() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto src = sqliteProfile(QDir(dir.path()).filePath(QStringLiteral("nokey_src.db")));
        const auto dst = sqliteProfile(QDir(dir.path()).filePath(QStringLiteral("nokey_dst.db")));
        const auto table = sqliteTableNode(QStringLiteral("events"));

        {
            auto db = connectDatabase(src);
            execSql(*db, QStringLiteral("CREATE TABLE events (code TEXT, amount INTEGER)"));
            execSql(*db, QStringLiteral("INSERT INTO events VALUES ('A', 10), (NULL, 5)"));
        }
        {
            auto db = connectDatabase(dst);
            execSql(*db, QStringLiteral("CREATE TABLE events (code TEXT, amount INTEGER)"));
            execSql(*db, QStringLiteral("INSERT INTO events VALUES ('A', 10), (NULL, 9)"));
        }

        // No primary key and no keyColumns -> throws
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, compareTableData(src, table, dst, table));

        // Explicit keyColumns works, including NULL key handling in WHERE
        DataCompareOptions opts;
        opts.keyColumns = {QStringLiteral("code")};
        const auto res = compareTableData(src, table, dst, table, opts);
        QCOMPARE(res.identicalCount, 1);
        QCOMPARE(res.differentCount, 1);

        QVector<int> diffIdx;
        for (int i = 0; i < res.diffs.size(); ++i) {
            if (res.diffs[i].kind == DataRowDiffKind::Different)
                diffIdx.append(i);
        }
        const auto sql = generateDataSyncSql(dst, table, res, diffIdx);
        QCOMPARE(sql.size(), 1);
        QVERIFY(sql[0].contains(QStringLiteral("\"code\" IS NULL")));

        // Reverse direction uses target values
        const auto revSql = generateDataSyncSql(src, table, res, diffIdx, true);
        QCOMPARE(revSql.size(), 1);
        QVERIFY(revSql[0].contains(QStringLiteral("SET \"amount\" = 9")));

        // Batch rollback: batchSize=2, statement 1-2 succeed (committed), statement 3 succeeds in batch 2,
        // statement 4 fails -> batch 2 rolls back, so only batch 1 (2 statements) persists.
        const QStringList batchStmts{
            QStringLiteral("INSERT INTO events VALUES ('B', 1)"),
            QStringLiteral("INSERT INTO events VALUES ('C', 2)"),
            QStringLiteral("INSERT INTO events VALUES ('D', 3)"),
            QStringLiteral("INSERT INTO missing_table VALUES (1)")
        };
        const auto applyRes = applyDataSyncSql(dst, batchStmts, 2);
        QVERIFY(!applyRes.error.isEmpty());
        QVERIFY(applyRes.rolledBack);
        QCOMPARE(applyRes.appliedStatements, 2);

        auto verifyDb = connectDatabase(dst);
        const auto countRes = verifyDb->execute(
            QStringLiteral("SELECT code FROM events WHERE code IN ('B','C','D') ORDER BY code"),
            {}, cancellation());
        QCOMPARE(countRes.rows.size(), 2);
        QCOMPARE(countRes.rows[0][0].toString(), QStringLiteral("B"));
        QCOMPARE(countRes.rows[1][0].toString(), QStringLiteral("C"));
    }

    void dialectSqlGenerationFormatting() {
        DataCompareResult res;
        res.columns = {QStringLiteral("id"), QStringLiteral("name"), QStringLiteral("active"), QStringLiteral("raw")};
        res.keyColumns = {QStringLiteral("id")};

        DataRowDiff ins;
        ins.kind = DataRowDiffKind::OnlyInSource;
        ins.keyValues = {1};
        ins.sourceValues = {1, QStringLiteral("a\\b'c"), true, QByteArray::fromHex("cafe")};
        res.diffs.append(ins);

        ConnectionProfile pg;
        pg.driver = DatabaseKind::PostgreSQL;
        CatalogNode pgNode{QStringLiteral("table"), QStringLiteral("users"), QString(), QStringLiteral("public"), QStringLiteral("users")};
        const auto pgSql = generateDataSyncSql(pg, pgNode, res, {0});
        QCOMPARE(pgSql.size(), 1);
        QVERIFY(pgSql[0].contains(QStringLiteral("\"public\".\"users\"")));
        QVERIFY(pgSql[0].contains(QStringLiteral("E'a\\\\b''c'")));
        QVERIFY(pgSql[0].contains(QStringLiteral("TRUE")));
        QVERIFY(pgSql[0].contains(QStringLiteral("decode('cafe','hex')")));

        ConnectionProfile mssql;
        mssql.driver = DatabaseKind::SQLServer;
        CatalogNode msNode{QStringLiteral("table"), QStringLiteral("users"), QString(), QStringLiteral("dbo"), QStringLiteral("users")};
        const auto msSql = generateDataSyncSql(mssql, msNode, res, {0});
        QCOMPARE(msSql.size(), 1);
        QVERIFY(msSql[0].contains(QStringLiteral("[dbo].[users]")));
        QVERIFY(msSql[0].contains(QStringLiteral("N'a\\b''c'")));
        QVERIFY(msSql[0].contains(QStringLiteral("0xcafe")));
    }
};

QTEST_GUILESS_MAIN(DataCompareTest)
#include "data_compare_test.moc"
