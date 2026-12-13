#include "quesail/data_transfer.hpp"
#include "quesail/database.hpp"

#include <QByteArray>
#include <QFile>
#include <QTemporaryDir>
#include <QtTest>
#include <stdexcept>

namespace {

quesail::ConnectionProfile sqliteFixture(const QString &path) {
    quesail::ConnectionProfile p;
    p.driver = quesail::DatabaseKind::SQLite;
    p.database = path;
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly))
        throw std::runtime_error(file.errorString().toStdString());
    return p;
}

void execSql(quesail::Database &db, const QString &sql) {
    const auto res = db.executeDefinition(sql, {}, quesail::cancellation());
    if (!res.error.isEmpty())
        throw std::runtime_error((res.error + QStringLiteral("\n") + sql).toStdString());
}

int indexOfTable(const quesail::DataTransferPlan &plan, const QString &name) {
    for (int i = 0; i < plan.tables.size(); ++i) {
        if (plan.tables[i].sourceTable.object.compare(name, Qt::CaseInsensitive) == 0)
            return i;
    }
    return -1;
}

const quesail::DataTransferTableReport *findTableReport(const quesail::DataTransferReport &report, const QString &name) {
    for (const auto &tbl : report.tables) {
        if (tbl.tableName.compare(name, Qt::CaseInsensitive) == 0)
            return &tbl;
    }
    return nullptr;
}

} // namespace

class DataTransferTest : public QObject {
    Q_OBJECT

private slots:
    void mapColumnTypeBetweenDialectsCoversCoreTypes() {
        using K = quesail::DatabaseKind;

        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("INT"), K::MySQL, K::PostgreSQL),
                 QStringLiteral("INTEGER"));
        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("BIGINT"), K::MySQL, K::Oracle),
                 QStringLiteral("NUMBER(19)"));
        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("SMALLINT"), K::PostgreSQL, K::SQLServer),
                 QStringLiteral("SMALLINT"));
        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("TINYINT(1)"), K::MySQL, K::PostgreSQL),
                 QStringLiteral("BOOLEAN"));
        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("TINYINT"), K::MySQL, K::PostgreSQL),
                 QStringLiteral("SMALLINT"));
        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("VARCHAR(120)"), K::MySQL, K::Oracle),
                 QStringLiteral("VARCHAR2(120)"));
        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("VARCHAR(120)"), K::PostgreSQL, K::SQLite),
                 QStringLiteral("TEXT"));
        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("TEXT"), K::PostgreSQL, K::SQLServer),
                 QStringLiteral("NVARCHAR(MAX)"));
        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("CLOB"), K::Oracle, K::MySQL),
                 QStringLiteral("LONGTEXT"));
        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("DECIMAL(12,2)"), K::MySQL, K::PostgreSQL),
                 QStringLiteral("NUMERIC(12,2)"));
        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("DOUBLE"), K::MySQL, K::PostgreSQL),
                 QStringLiteral("DOUBLE PRECISION"));
        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("FLOAT"), K::MySQL, K::SQLite),
                 QStringLiteral("REAL"));
        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("BOOLEAN"), K::PostgreSQL, K::SQLServer),
                 QStringLiteral("BIT"));
        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("DATE"), K::MySQL, K::DuckDb),
                 QStringLiteral("DATE"));
        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("DATETIME"), K::MySQL, K::PostgreSQL),
                 QStringLiteral("TIMESTAMP"));
        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("TIMESTAMP WITH TIME ZONE"), K::PostgreSQL, K::DuckDb),
                 QStringLiteral("TIMESTAMPTZ"));
        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("BLOB"), K::SQLite, K::PostgreSQL),
                 QStringLiteral("BYTEA"));
        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("JSON"), K::MySQL, K::PostgreSQL),
                 QStringLiteral("JSONB"));
        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("JSON"), K::MySQL, K::DuckDb),
                 QStringLiteral("JSON"));
        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("VARCHAR(64)"), K::MySQL, K::Dameng),
                 QStringLiteral("VARCHAR(64)"));
        QCOMPARE(quesail::mapColumnTypeBetweenDialects(QStringLiteral("BOOLEAN"), K::PostgreSQL, K::Unknown),
                 QStringLiteral("BOOLEAN"));
    }

    void endToEndSqliteTransferWithFkOrderingAndVerification() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto source = sqliteFixture(dir.filePath(QStringLiteral("source.sqlite")));
        const auto target = sqliteFixture(dir.filePath(QStringLiteral("target.sqlite")));

        {
            auto srcDb = quesail::connectDatabase(source);
            execSql(*srcDb, QStringLiteral(
                "CREATE TABLE z_departments ("
                "id INTEGER PRIMARY KEY, "
                "dept_name TEXT NOT NULL, "
                "budget REAL)"));
            execSql(*srcDb, QStringLiteral(
                "CREATE TABLE a_employees ("
                "id INTEGER PRIMARY KEY, "
                "dept_id INTEGER NOT NULL, "
                "full_name TEXT NOT NULL, "
                "avatar BLOB, "
                "note TEXT, "
                "CONSTRAINT fk_emp_dept FOREIGN KEY (dept_id) REFERENCES z_departments(id))"));
            execSql(*srcDb, QStringLiteral(
                "CREATE TABLE audit_logs ("
                "id INTEGER PRIMARY KEY, "
                "event_name TEXT NOT NULL)"));

            execSql(*srcDb, QStringLiteral("INSERT INTO z_departments VALUES (1, 'Engineering', 125000.5)"));
            execSql(*srcDb, QStringLiteral("INSERT INTO z_departments VALUES (2, 'Design', NULL)"));
            execSql(*srcDb, QStringLiteral("INSERT INTO z_departments VALUES (3, 'Operations', 80000.0)"));

            const QByteArray avatar1 = QByteArray::fromHex("89504e470d0a1a0a0001");
            const auto ins1 = srcDb->executeBound(
                QStringLiteral("INSERT INTO a_employees (id, dept_id, full_name, avatar, note) VALUES (?, ?, ?, ?, ?)"),
                {1, 1, QStringLiteral("张敏 'Alice'"), avatar1, QVariant{}},
                {}, quesail::cancellation());
            QVERIFY2(ins1.error.isEmpty(), qPrintable(ins1.error));

            for (int id = 2; id <= 5; ++id) {
                const auto ins = srcDb->executeBound(
                    QStringLiteral("INSERT INTO a_employees (id, dept_id, full_name, avatar, note) VALUES (?, ?, ?, ?, ?)"),
                    {id, (id % 3) + 1, QStringLiteral("Member %1").arg(id), QVariant{}, QStringLiteral("ok")},
                    {}, quesail::cancellation());
                QVERIFY2(ins.error.isEmpty(), qPrintable(ins.error));
            }

            execSql(*srcDb, QStringLiteral("INSERT INTO audit_logs VALUES (10, 'init')"));
            execSql(*srcDb, QStringLiteral("INSERT INTO audit_logs VALUES (11, 'sync')"));
        }

        const auto plan = quesail::planDataTransfer(
            source, QStringLiteral("main"),
            target, QStringLiteral("main"),
            {},
            quesail::DataTransferMode::SchemaAndData,
            quesail::DataTransferConflict::Fail);

        QVERIFY(!plan.cancelled);
        QCOMPARE(plan.tables.size(), 3);

        // Parent table z_departments must precede child table a_employees despite reverse alphabetical name.
        const int deptIdx = indexOfTable(plan, QStringLiteral("z_departments"));
        const int empIdx = indexOfTable(plan, QStringLiteral("a_employees"));
        QVERIFY(deptIdx >= 0);
        QVERIFY(empIdx >= 0);
        QVERIFY(deptIdx < empIdx);
        QVERIFY(!plan.tables[deptIdx].createTableDdl.trimmed().isEmpty());
        QVERIFY(!plan.tables[empIdx].columnMappings.isEmpty());

        int progressCalls = 0;
        // Use small batchSize=2 to exercise multi-batch pagination and transactional commits.
        const auto report = quesail::runDataTransfer(
            source, target, plan, 2, quesail::cancellation(),
            [&](int, int, const QString &) { ++progressCalls; });

        QVERIFY2(report.error.isEmpty(), qPrintable(report.error));
        QVERIFY(!report.cancelled);
        QCOMPARE(report.tables.size(), 3);
        QCOMPARE(report.totalTransferredRows, qint64(10));
        QVERIFY(progressCalls >= 3);

        const auto *deptRep = findTableReport(report, QStringLiteral("z_departments"));
        const auto *empRep = findTableReport(report, QStringLiteral("a_employees"));
        const auto *logRep = findTableReport(report, QStringLiteral("audit_logs"));
        QVERIFY(deptRep && empRep && logRep);

        QVERIFY(deptRep->schemaApplied);
        QVERIFY(deptRep->verified);
        QCOMPARE(deptRep->sourceRows, qint64(3));
        QCOMPARE(deptRep->transferredRows, qint64(3));
        QCOMPARE(deptRep->targetRows, qint64(3));

        QVERIFY(empRep->schemaApplied);
        QVERIFY(empRep->verified);
        QCOMPARE(empRep->sourceRows, qint64(5));
        QCOMPARE(empRep->transferredRows, qint64(5));
        QCOMPARE(empRep->targetRows, qint64(5));

        QVERIFY(logRep->schemaApplied);
        QVERIFY(logRep->verified);
        QCOMPARE(logRep->sourceRows, qint64(2));
        QCOMPARE(logRep->transferredRows, qint64(2));
        QCOMPARE(logRep->targetRows, qint64(2));

        // Verify copied data integrity including BLOB, NULL, and Unicode text.
        auto dstDb = quesail::connectDatabase(target);
        const auto row1 = dstDb->execute(
            QStringLiteral("SELECT id, dept_id, full_name, avatar, note FROM \"main\".\"a_employees\" WHERE id = 1"),
            {}, quesail::cancellation());
        QVERIFY2(row1.error.isEmpty(), qPrintable(row1.error));
        QCOMPARE(row1.rows.size(), 1);
        QCOMPARE(row1.rows[0][1].toInt(), 1);
        QCOMPARE(row1.rows[0][2].toString(), QStringLiteral("张敏 'Alice'"));
        QCOMPARE(row1.rows[0][3].toByteArray(), QByteArray::fromHex("89504e470d0a1a0a0001"));
        QVERIFY(row1.rows[0][4].isNull());
    }

    void conflictModesAndTableFilterWorkAsExpected() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto source = sqliteFixture(dir.filePath(QStringLiteral("src_modes.sqlite")));
        const auto target = sqliteFixture(dir.filePath(QStringLiteral("dst_modes.sqlite")));

        {
            auto srcDb = quesail::connectDatabase(source);
            execSql(*srcDb, QStringLiteral("CREATE TABLE t1 (id INTEGER PRIMARY KEY, v TEXT)"));
            execSql(*srcDb, QStringLiteral("CREATE TABLE t2 (id INTEGER PRIMARY KEY, t1_id INTEGER REFERENCES t1(id), v TEXT)"));
            execSql(*srcDb, QStringLiteral("INSERT INTO t1 VALUES (1, 'one'), (2, 'two')"));
            execSql(*srcDb, QStringLiteral("INSERT INTO t2 VALUES (10, 1, 'child')"));
        }

        // Pre-populate target with conflicting table and stale row.
        {
            auto dstDb = quesail::connectDatabase(target);
            execSql(*dstDb, QStringLiteral("CREATE TABLE t1 (id INTEGER PRIMARY KEY, v TEXT)"));
            execSql(*dstDb, QStringLiteral("INSERT INTO t1 VALUES (99, 'stale')"));
        }

        // 1. Fail conflict stops when t1 already exists.
        const auto failPlan = quesail::planDataTransfer(
            source, QStringLiteral("main"),
            target, QStringLiteral("main"),
            {QStringLiteral("t1")},
            quesail::DataTransferMode::SchemaAndData,
            quesail::DataTransferConflict::Fail);
        QCOMPARE(failPlan.tables.size(), 1);
        const auto failReport = quesail::runDataTransfer(source, target, failPlan);
        QVERIFY(!failReport.error.isEmpty());

        // 2. Truncate clears stale row and transfers source rows cleanly.
        const auto truncPlan = quesail::planDataTransfer(
            source, QStringLiteral("main"),
            target, QStringLiteral("main"),
            {QStringLiteral("t1")},
            quesail::DataTransferMode::SchemaAndData,
            quesail::DataTransferConflict::Truncate);
        const auto truncReport = quesail::runDataTransfer(source, target, truncPlan);
        QVERIFY2(truncReport.error.isEmpty(), qPrintable(truncReport.error));
        QCOMPARE(truncReport.tables.size(), 1);
        QVERIFY(truncReport.tables[0].verified);
        QCOMPARE(truncReport.tables[0].targetRows, qint64(2));

        // 3. DropAndRecreate drops child-before-parent and recreates all tables cleanly.
        const auto dropPlan = quesail::planDataTransfer(
            source, QStringLiteral("main"),
            target, QStringLiteral("main"),
            {},
            quesail::DataTransferMode::SchemaAndData,
            quesail::DataTransferConflict::DropAndRecreate);
        const auto dropReport = quesail::runDataTransfer(source, target, dropPlan);
        QVERIFY2(dropReport.error.isEmpty(), qPrintable(dropReport.error));
        QCOMPARE(dropReport.tables.size(), 2);
        QVERIFY(dropReport.tables[0].verified);
        QVERIFY(dropReport.tables[1].verified);

        // 4. SchemaOnly with DropAndRecreate creates empty tables.
        const auto schemaOnlyPlan = quesail::planDataTransfer(
            source, QStringLiteral("main"),
            target, QStringLiteral("main"),
            {QStringLiteral("t1")},
            quesail::DataTransferMode::SchemaOnly,
            quesail::DataTransferConflict::DropAndRecreate);
        const auto schemaOnlyReport = quesail::runDataTransfer(source, target, schemaOnlyPlan);
        QVERIFY2(schemaOnlyReport.error.isEmpty(), qPrintable(schemaOnlyReport.error));
        QVERIFY(schemaOnlyReport.tables[0].schemaApplied);
        QVERIFY(schemaOnlyReport.tables[0].verified);
        QCOMPARE(schemaOnlyReport.tables[0].transferredRows, qint64(0));
        QCOMPARE(schemaOnlyReport.tables[0].targetRows, qint64(0));
    }

    void cancellationAndReadOnlyTargetAreRespected() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto source = sqliteFixture(dir.filePath(QStringLiteral("cancel_src.sqlite")));
        auto target = sqliteFixture(dir.filePath(QStringLiteral("cancel_dst.sqlite")));
        {
            auto srcDb = quesail::connectDatabase(source);
            execSql(*srcDb, QStringLiteral("CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT)"));
            execSql(*srcDb, QStringLiteral("INSERT INTO items VALUES (1, 'a')"));
        }

        const auto cancelled = quesail::cancellation();
        cancelled->store(true);
        const auto cancelledPlan = quesail::planDataTransfer(
            source, QStringLiteral("main"), target, QStringLiteral("main"), {},
            quesail::DataTransferMode::SchemaAndData, quesail::DataTransferConflict::Fail, cancelled);
        QVERIFY(cancelledPlan.cancelled);

        const auto validPlan = quesail::planDataTransfer(source, QStringLiteral("main"), target, QStringLiteral("main"));
        const auto cancelledRun = quesail::runDataTransfer(source, target, validPlan, 500, cancelled);
        QVERIFY(cancelledRun.cancelled);

        target.readOnly = true;
        const auto roRun = quesail::runDataTransfer(source, target, validPlan);
        QVERIFY(!roRun.error.isEmpty());
    }
};

QTEST_GUILESS_MAIN(DataTransferTest)
#include "data_transfer_test.moc"
