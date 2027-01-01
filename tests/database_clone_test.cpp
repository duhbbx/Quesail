// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/database.hpp"
#include "quesail/database_clone.hpp"
#include "../src/core/database_clone_internal.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>
#include <atomic>

using namespace quesail;

namespace {
void createEmptyFile(const QString &path) {
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly));
    f.close();
}

QString formatCloneFailures(const DatabaseCloneReport &rep) {
    QStringList parts;
    parts.push_back(rep.summary);
    for (const auto &it : rep.items) {
        if (it.status == DatabaseCloneItemStatus::Failed ||
            it.status == DatabaseCloneItemStatus::Warning) {
            parts.push_back(QStringLiteral("[%1:%2] %3").arg(databaseCloneObjectKindLabel(it.kind), it.name, it.message));
        }
    }
    return parts.join(QStringLiteral(" | "));
}
} // namespace

class DatabaseCloneTest final : public QObject {
    Q_OBJECT

private slots:
    void engineFamilyClassification();
    void planValidationAndRouting();
    void splitCircularForeignKeys();
    void rewriteObjectDdlScopeAndStripDefiner();
    void viewTopologicalOrderAndCycle();
    void weightedProgressMonotonicity();
    void sqliteEndToEndFileAndLogicalClone();
    void sqliteCancellationAndConflictPolicies();
    void extendedRelationalFamiliesAndExhaustiveInvariant();
    void localFileCopyForAccessAndEmbeddedFirebird();
    void tableRenamesValidationRewriteAndSqliteClone();
    void cqlKeyspaceClonePlanningAndDdlRewrite();
    void postgresDatabaseClonePlanningAndHelpers();
    void postgresAndOracleDamengCloneInspectUseBatchedQueries();
};

void DatabaseCloneTest::engineFamilyClassification() {
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::MySQL, DatabaseKind::MySQL));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::MySQL, DatabaseKind::MariaDB));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::MySQL, DatabaseKind::TiDB));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::MySQL, DatabaseKind::OceanBase));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::Doris, DatabaseKind::StarRocks));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::PostgreSQL, DatabaseKind::TimescaleDb));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::PostgreSQL, DatabaseKind::OpenGauss));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::PostgreSQL, DatabaseKind::Kingbase));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::PostgreSQL, DatabaseKind::CockroachDb));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::Oracle, DatabaseKind::OceanBaseOracle));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::SQLite, DatabaseKind::SQLite));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::DuckDb, DatabaseKind::DuckDb));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::Dameng, DatabaseKind::Dameng));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::SQLServer, DatabaseKind::SQLServer));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::ClickHouse, DatabaseKind::ClickHouse));

    // Cross-family rejections
    QVERIFY(!areSameCloneEngineFamily(DatabaseKind::MySQL, DatabaseKind::PostgreSQL));
    QVERIFY(!areSameCloneEngineFamily(DatabaseKind::MySQL, DatabaseKind::SQLite));
    QVERIFY(!areSameCloneEngineFamily(DatabaseKind::PostgreSQL, DatabaseKind::Oracle));
    QVERIFY(!areSameCloneEngineFamily(DatabaseKind::Oracle, DatabaseKind::Dameng));
    QVERIFY(!areSameCloneEngineFamily(DatabaseKind::SQLServer, DatabaseKind::MySQL));
    QVERIFY(!areSameCloneEngineFamily(DatabaseKind::Redis, DatabaseKind::Redis));
    QVERIFY(!areSameCloneEngineFamily(DatabaseKind::Unknown, DatabaseKind::MySQL));
}

void DatabaseCloneTest::planValidationAndRouting() {
    ConnectionProfile mysqlA;
    mysqlA.id = QStringLiteral("m1");
    mysqlA.name = QStringLiteral("MySQL A");
    mysqlA.driver = DatabaseKind::MySQL;

    ConnectionProfile mysqlB = mysqlA;
    mysqlB.id = QStringLiteral("m2");
    mysqlB.name = QStringLiteral("MySQL B");

    ConnectionProfile pgA;
    pgA.id = QStringLiteral("p1");
    pgA.name = QStringLiteral("PG A");
    pgA.driver = DatabaseKind::PostgreSQL;

    ConnectionProfile sqA;
    sqA.id = QStringLiteral("s1");
    sqA.driver = DatabaseKind::SQLite;

    // Empty target scope rejected
    {
        DatabaseCloneRequest req;
        req.source = mysqlA;
        req.target = mysqlA;
        req.sourceDatabase = QStringLiteral("app");
        const auto plan = planDatabaseClone(req);
        QVERIFY(!plan.valid);
        QVERIFY(!plan.error.isEmpty());
    }

    // Identical source and target rejected
    {
        DatabaseCloneRequest req;
        req.source = mysqlA;
        req.target = mysqlA;
        req.sourceDatabase = QStringLiteral("app");
        req.targetDatabase = QStringLiteral("APP");
        const auto plan = planDatabaseClone(req);
        QVERIFY(!plan.valid);
    }

    // Read-only target rejected
    {
        DatabaseCloneRequest req;
        req.source = mysqlA;
        req.target = mysqlB;
        req.target.readOnly = true;
        req.sourceDatabase = QStringLiteral("app");
        req.targetDatabase = QStringLiteral("app_copy");
        const auto plan = planDatabaseClone(req);
        QVERIFY(!plan.valid);
        QVERIFY(plan.error.contains(QStringLiteral("只读")));
    }

    // DataOnly + DropAndRecreate rejected
    {
        DatabaseCloneRequest req;
        req.source = mysqlA;
        req.target = mysqlA;
        req.sourceDatabase = QStringLiteral("app");
        req.targetDatabase = QStringLiteral("app_copy");
        req.mode = DatabaseCloneMode::DataOnly;
        req.conflictPolicy = DatabaseCloneConflictPolicy::DropAndRecreate;
        const auto plan = planDatabaseClone(req);
        QVERIFY(!plan.valid);
    }

    // Tier 1: Same-connection MySQL native
    {
        DatabaseCloneRequest req;
        req.source = mysqlA;
        req.target = mysqlA;
        req.sourceDatabase = QStringLiteral("app");
        req.targetDatabase = QStringLiteral("app_copy");
        const auto plan = planDatabaseClone(req);
        QVERIFY(plan.valid);
        QVERIFY(plan.canRunDirectClone);
        QCOMPARE(plan.strategy, DatabaseCloneStrategy::SameConnectionNative);
    }

    // Tier 1: PG DB-level prefers WITH TEMPLATE
    {
        DatabaseCloneRequest req;
        req.source = pgA;
        req.target = pgA;
        req.sourceDatabase = QStringLiteral("app");
        req.targetDatabase = QStringLiteral("app_copy");
        const auto plan = planDatabaseClone(req);
        QVERIFY(plan.valid);
        QCOMPARE(plan.strategy, DatabaseCloneStrategy::SameConnectionPgTemplate);

        // Schema-level within the same database uses SameConnectionNative
        req.isSchemaScope = true;
        req.targetDatabase = req.sourceDatabase;
        req.sourceSchema = QStringLiteral("s1");
        req.targetSchema = QStringLiteral("s2");
        const auto schemaPlan = planDatabaseClone(req);
        QVERIFY(schemaPlan.valid);
        QCOMPARE(schemaPlan.strategy, DatabaseCloneStrategy::SameConnectionNative);
    }

    // Tier 1: SQLite file backup
    {
        DatabaseCloneRequest req;
        req.source = sqA;
        req.target = sqA;
        req.sourceDatabase = QStringLiteral("/tmp/a.db");
        req.targetDatabase = QStringLiteral("/tmp/b.db");
        const auto plan = planDatabaseClone(req);
        QVERIFY(plan.valid);
        QCOMPARE(plan.strategy, DatabaseCloneStrategy::LocalFileBackup);
    }

    // Tier 2: Cross-connection same-engine stream
    {
        DatabaseCloneRequest req;
        req.source = mysqlA;
        req.target = mysqlB;
        req.sourceDatabase = QStringLiteral("app");
        req.targetDatabase = QStringLiteral("app_copy");
        const auto plan = planDatabaseClone(req);
        QVERIFY(plan.valid);
        QVERIFY(plan.canRunDirectClone);
        QCOMPARE(plan.strategy, DatabaseCloneStrategy::CrossConnectionNativeStream);
    }

    // Tier 3: Cross-dialect fallback
    {
        DatabaseCloneRequest req;
        req.source = mysqlA;
        req.target = pgA;
        req.sourceDatabase = QStringLiteral("app");
        req.targetDatabase = QStringLiteral("app_copy");
        const auto plan = planDatabaseClone(req);
        QVERIFY(plan.valid);
        QVERIFY(!plan.canRunDirectClone);
        QCOMPARE(plan.strategy, DatabaseCloneStrategy::FallbackCrossDialectMigration);
    }
}

void DatabaseCloneTest::splitCircularForeignKeys() {
    const QString mysqlDdl = QStringLiteral(
        "CREATE TABLE `src_db`.`employees` (\n"
        "  `id` int NOT NULL,\n"
        "  `dept_id` int DEFAULT NULL,\n"
        "  `manager_id` int DEFAULT NULL,\n"
        "  `ext_id` int DEFAULT NULL,\n"
        "  PRIMARY KEY (`id`),\n"
        "  CONSTRAINT `fk_emp_dept` FOREIGN KEY (`dept_id`) REFERENCES `src_db`.`departments` (`id`),\n"
        "  CONSTRAINT `fk_emp_mgr` FOREIGN KEY (`manager_id`) REFERENCES `src_db`.`employees` (`id`),\n"
        "  CONSTRAINT `fk_emp_ext` FOREIGN KEY (`ext_id`) REFERENCES `other_db`.`ext_ref` (`id`)\n"
        ") ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;");

    const auto res = splitTableForeignKeysFromDdl(
        mysqlDdl, DatabaseKind::MySQL,
        QStringLiteral("src_db"), QStringLiteral("dst_db"), QStringLiteral("employees"));

    QCOMPARE(int(res.deferredForeignKeySqls.size()), 3);
    QVERIFY(!res.skeletonDdl.contains(QStringLiteral("FOREIGN KEY"), Qt::CaseInsensitive));
    QVERIFY(res.skeletonDdl.contains(QStringLiteral("PRIMARY KEY (`id`)")));
    QVERIFY(res.skeletonDdl.contains(QStringLiteral("ENGINE=InnoDB")));

    // src_db rewritten to dst_db; third-party other_db preserved!
    QVERIFY(res.deferredForeignKeySqls[0].contains(QStringLiteral("ALTER TABLE `dst_db`.`employees` ADD")));
    QVERIFY(res.deferredForeignKeySqls[0].contains(QStringLiteral("REFERENCES `dst_db`.`departments`")));
    QVERIFY(res.deferredForeignKeySqls[1].contains(QStringLiteral("REFERENCES `dst_db`.`employees`")));
    QVERIFY(res.deferredForeignKeySqls[2].contains(QStringLiteral("REFERENCES `other_db`.`ext_ref`")));

    // PostgreSQL syntax
    const QString pgDdl = QStringLiteral(
        "CREATE TABLE \"public\".\"orders\" (\n"
        "  \"id\" bigint NOT NULL,\n"
        "  \"user_id\" bigint,\n"
        "  CONSTRAINT \"orders_pkey\" PRIMARY KEY (\"id\"),\n"
        "  CONSTRAINT \"orders_user_fk\" FOREIGN KEY (\"user_id\") REFERENCES \"public\".\"users\" (\"id\")\n"
        ")");
    const auto pgRes = splitTableForeignKeysFromDdl(
        pgDdl, DatabaseKind::PostgreSQL,
        QStringLiteral("public"), QStringLiteral("public_copy"), QStringLiteral("orders"));
    QCOMPARE(int(pgRes.deferredForeignKeySqls.size()), 1);
    QVERIFY(pgRes.deferredForeignKeySqls[0].contains(QStringLiteral("ALTER TABLE \"public_copy\".\"orders\" ADD")));
    QVERIFY(pgRes.deferredForeignKeySqls[0].contains(QStringLiteral("REFERENCES \"public_copy\".\"users\"")));
}

void DatabaseCloneTest::rewriteObjectDdlScopeAndStripDefiner() {
    const QString viewDdl = QStringLiteral(
        "CREATE ALGORITHM=UNDEFINED DEFINER=`root`@`%` SQL SECURITY DEFINER "
        "VIEW `src_db`.`v_orders` AS "
        "/* src_db.comment_should_stay */ "
        "SELECT id, 'src_db.literal_should_stay' AS note -- src_db.line_comment\n"
        "FROM `src_db`.`orders` JOIN `other_db`.`cfg` ON 1=1");

    const QString out = rewriteObjectDdlScope(
        viewDdl, DatabaseKind::MySQL, QStringLiteral("src_db"), QStringLiteral("dst_db"), true);

    QVERIFY(!out.contains(QStringLiteral("DEFINER=`root`"), Qt::CaseInsensitive));
    QVERIFY(out.contains(QStringLiteral("VIEW `dst_db`.`v_orders`")));
    QVERIFY(out.contains(QStringLiteral("FROM `dst_db`.`orders`")));
    QVERIFY(out.contains(QStringLiteral("JOIN `other_db`.`cfg`")));
    // String literal & comments untouched!
    QVERIFY(out.contains(QStringLiteral("'src_db.literal_should_stay'")));
    QVERIFY(out.contains(QStringLiteral("/* src_db.comment_should_stay */")));
    QVERIFY(out.contains(QStringLiteral("-- src_db.line_comment")));
}

void DatabaseCloneTest::viewTopologicalOrderAndCycle() {
    QVector<QPair<QString, QString>> views;
    views.push_back({QStringLiteral("v3"), QStringLiteral("CREATE VIEW v3 AS SELECT * FROM v2")});
    views.push_back({QStringLiteral("v1"), QStringLiteral("CREATE VIEW v1 AS SELECT * FROM base_tbl")});
    views.push_back({QStringLiteral("v2"), QStringLiteral("CREATE VIEW v2 AS SELECT * FROM v1")});

    const QStringList order = orderViewsByReference(views, DatabaseKind::MySQL);
    QCOMPARE(int(order.size()), 3);
    QVERIFY(order.indexOf(QStringLiteral("v1")) < order.indexOf(QStringLiteral("v2")));
    QVERIFY(order.indexOf(QStringLiteral("v2")) < order.indexOf(QStringLiteral("v3")));

    // Mutual cycle returns all items deterministically without hanging.
    QVector<QPair<QString, QString>> cycle;
    cycle.push_back({QStringLiteral("va"), QStringLiteral("CREATE VIEW va AS SELECT * FROM vb")});
    cycle.push_back({QStringLiteral("vb"), QStringLiteral("CREATE VIEW vb AS SELECT * FROM va")});
    const QStringList cycleOrder = orderViewsByReference(cycle, DatabaseKind::MySQL);
    QCOMPARE(int(cycleOrder.size()), 2);
}

void DatabaseCloneTest::weightedProgressMonotonicity() {
    for (auto mode : {DatabaseCloneMode::SchemaAndData, DatabaseCloneMode::SchemaOnly, DatabaseCloneMode::DataOnly}) {
        const int maxStage = (mode == DatabaseCloneMode::SchemaAndData) ? 5
                           : (mode == DatabaseCloneMode::SchemaOnly) ? 4 : 3;
        int prev = -1;
        for (int s = 1; s <= maxStage; ++s) {
            for (double f : {0.0, 0.25, 0.5, 0.75, 1.0}) {
                const int pct = computeWeightedClonePercent(mode, s, f);
                QVERIFY(pct >= 0 && pct <= 100);
                QVERIFY(pct >= prev);
                prev = pct;
            }
        }
        QCOMPARE(prev, 100);
    }
}

void DatabaseCloneTest::sqliteEndToEndFileAndLogicalClone() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString srcPath = dir.filePath(QStringLiteral("src.db"));
    const QString hotPath = dir.filePath(QStringLiteral("hot.db"));
    const QString schemaOnlyPath = dir.filePath(QStringLiteral("schema_only.db"));
    createEmptyFile(srcPath);

    // Build source DB with circular FK (departments <-> employees + self-ref manager_id),
    // secondary index, chained views (v2 -> v1), and trigger.
    ConnectionProfile sq;
    sq.id = QStringLiteral("sqlite-src");
    sq.name = QStringLiteral("SQLite Src");
    sq.driver = DatabaseKind::SQLite;
    sq.database = srcPath;

    {
        auto db = connectDatabase(sq);
        QueryLimits lim;
        db->execute(QStringLiteral("PRAGMA foreign_keys = OFF"), lim, cancellation());
        db->execute(QStringLiteral(
            "CREATE TABLE departments (id INTEGER PRIMARY KEY, name TEXT, head_id INTEGER REFERENCES employees(id))"), lim, cancellation());
        db->execute(QStringLiteral(
            "CREATE TABLE employees (id INTEGER PRIMARY KEY, name TEXT, dept_id INTEGER REFERENCES departments(id), manager_id INTEGER REFERENCES employees(id))"), lim, cancellation());
        db->execute(QStringLiteral("CREATE INDEX idx_emp_name ON employees(name)"), lim, cancellation());
        db->execute(QStringLiteral("INSERT INTO departments VALUES (1, 'Eng', 10)"), lim, cancellation());
        db->execute(QStringLiteral("INSERT INTO employees VALUES (10, 'Alice', 1, NULL)"), lim, cancellation());
        db->execute(QStringLiteral("INSERT INTO employees VALUES (11, 'Bob', 1, 10)"), lim, cancellation());
        db->execute(QStringLiteral("CREATE VIEW v_emp AS SELECT id, name FROM employees"), lim, cancellation());
        db->execute(QStringLiteral("CREATE VIEW v_emp_top AS SELECT * FROM v_emp WHERE id = 10"), lim, cancellation());
        db->execute(QStringLiteral("CREATE TABLE audit_log (msg TEXT)"), lim, cancellation());
        db->executeDefinition(QStringLiteral(
            "CREATE TRIGGER trg_emp_ins AFTER INSERT ON employees BEGIN INSERT INTO audit_log VALUES (NEW.name); END"), lim, cancellation());
    }

    // 1. Full hot backup clone
    {
        DatabaseCloneRequest req;
        req.source = sq;
        req.target = sq;
        req.sourceDatabase = srcPath;
        req.targetDatabase = hotPath;
        req.mode = DatabaseCloneMode::SchemaAndData;

        int lastPct = -1;
        TaskContext ctx;
        ctx.cancel = std::make_shared<std::atomic_bool>(false);
        ctx.report = [&](const TaskProgress &tp) {
            if (tp.percentOverride >= 0) {
                QVERIFY(tp.percentOverride >= lastPct);
                lastPct = tp.percentOverride;
            }
        };
        const auto rep = executeDatabaseClone(req, ctx);
        QVERIFY2(rep.succeeded, qPrintable(formatCloneFailures(rep)));
        QCOMPARE(rep.strategyUsed, DatabaseCloneStrategy::LocalFileBackup);
        QVERIFY(QFileInfo::exists(hotPath));

        ConnectionProfile check = sq;
        check.database = hotPath;
        auto dst = connectDatabase(check);
        QueryLimits lim;
        const auto cnt = dst->execute(QStringLiteral("SELECT COUNT(*) FROM employees"), lim, cancellation());
        QCOMPARE(cnt.rows[0][0].toInt(), 2);
        const auto fkc = dst->execute(QStringLiteral("PRAGMA foreign_key_check"), lim, cancellation());
        QVERIFY(fkc.rows.isEmpty());
    }

    // 2. Schema-only logical clone (verifies circular FKs, chained views, triggers, 0 rows)
    {
        DatabaseCloneRequest req;
        req.source = sq;
        req.target = sq;
        req.sourceDatabase = srcPath;
        req.targetDatabase = schemaOnlyPath;
        req.mode = DatabaseCloneMode::SchemaOnly;
        TaskContext ctx;
        ctx.cancel = std::make_shared<std::atomic_bool>(false);
        const auto rep = executeDatabaseClone(req, ctx);
        QVERIFY2(rep.succeeded, qPrintable(formatCloneFailures(rep)));

        ConnectionProfile check = sq;
        check.database = schemaOnlyPath;
        auto dst = connectDatabase(check);
        QueryLimits lim;
        QCOMPARE(dst->execute(QStringLiteral("SELECT COUNT(*) FROM employees"), lim, cancellation()).rows[0][0].toInt(), 0);
        QCOMPARE(dst->execute(QStringLiteral("SELECT COUNT(*) FROM v_emp_top"), lim, cancellation()).rows[0][0].toInt(), 0);

        // 3. Data-only clone into the empty schemaOnly DB
        DatabaseCloneRequest dataReq;
        dataReq.source = sq;
        dataReq.target = sq;
        dataReq.sourceDatabase = srcPath;
        dataReq.targetDatabase = schemaOnlyPath;
        dataReq.mode = DatabaseCloneMode::DataOnly;
        dataReq.conflictPolicy = DatabaseCloneConflictPolicy::Merge;
        const auto dataRep = executeDatabaseClone(dataReq, ctx);
        QVERIFY2(dataRep.succeeded, qPrintable(formatCloneFailures(dataRep)));
        QCOMPARE(dst->execute(QStringLiteral("SELECT COUNT(*) FROM employees"), lim, cancellation()).rows[0][0].toInt(), 2);
        QCOMPARE(dst->execute(QStringLiteral("SELECT COUNT(*) FROM departments"), lim, cancellation()).rows[0][0].toInt(), 1);
        QVERIFY(dst->execute(QStringLiteral("PRAGMA foreign_key_check"), lim, cancellation()).rows.isEmpty());
    }
}

void DatabaseCloneTest::sqliteCancellationAndConflictPolicies() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString srcPath = dir.filePath(QStringLiteral("c_src.db"));
    const QString dstPath = dir.filePath(QStringLiteral("c_dst.db"));
    createEmptyFile(srcPath);
    createEmptyFile(dstPath);

    ConnectionProfile sq;
    sq.id = QStringLiteral("sqlite-c");
    sq.driver = DatabaseKind::SQLite;
    sq.database = srcPath;
    {
        auto db = connectDatabase(sq);
        QueryLimits lim;
        db->execute(QStringLiteral("CREATE TABLE t1 (id INTEGER PRIMARY KEY, v TEXT)"), lim, cancellation());
        db->execute(QStringLiteral("INSERT INTO t1 VALUES (1, 'a')"), lim, cancellation());
    }

    // Create existing destination
    {
        ConnectionProfile dstP = sq;
        dstP.database = dstPath;
        auto db = connectDatabase(dstP);
        QueryLimits lim;
        db->execute(QStringLiteral("CREATE TABLE old_t (id INTEGER PRIMARY KEY)"), lim, cancellation());
    }

    // Abort when target exists
    {
        DatabaseCloneRequest req;
        req.source = sq;
        req.target = sq;
        req.sourceDatabase = srcPath;
        req.targetDatabase = dstPath;
        req.conflictPolicy = DatabaseCloneConflictPolicy::Abort;
        TaskContext ctx;
        ctx.cancel = std::make_shared<std::atomic_bool>(false);
        const auto rep = executeDatabaseClone(req, ctx);
        QVERIFY(!rep.succeeded);
        QVERIFY(rep.objectsFailed > 0);
    }

    // DropAndRecreate replaces target
    {
        DatabaseCloneRequest req;
        req.source = sq;
        req.target = sq;
        req.sourceDatabase = srcPath;
        req.targetDatabase = dstPath;
        req.conflictPolicy = DatabaseCloneConflictPolicy::DropAndRecreate;
        TaskContext ctx;
        ctx.cancel = std::make_shared<std::atomic_bool>(false);
        const auto rep = executeDatabaseClone(req, ctx);
        QVERIFY2(rep.succeeded, qPrintable(formatCloneFailures(rep)));
    }

    // Pre-cancelled token exits cleanly
    {
        const QString cancelDst = dir.filePath(QStringLiteral("cancelled.db"));
        DatabaseCloneRequest req;
        req.source = sq;
        req.target = sq;
        req.sourceDatabase = srcPath;
        req.targetDatabase = cancelDst;
        TaskContext ctx;
        ctx.cancel = std::make_shared<std::atomic_bool>(true);
        const auto rep = executeDatabaseClone(req, ctx);
        QVERIFY(rep.cancelled);
        QVERIFY(!rep.succeeded);
    }
}

void DatabaseCloneTest::extendedRelationalFamiliesAndExhaustiveInvariant() {
    // Newly included MySQL / PG family members
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::MySQL, DatabaseKind::SingleStore));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::MySQL, DatabaseKind::GBase8a));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::PostgreSQL, DatabaseKind::Hologres));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::PostgreSQL, DatabaseKind::Redshift));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::PostgreSQL, DatabaseKind::KwDb));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::PostgreSQL, DatabaseKind::SpannerPostgres));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::PostgreSQL, DatabaseKind::RisingWave));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::PostgreSQL, DatabaseKind::Materialize));

    // Extended standalone relational / SQL engines
    for (const auto k : {
             DatabaseKind::Db2, DatabaseKind::Firebird, DatabaseKind::SapHana,
             DatabaseKind::H2, DatabaseKind::H2Legacy, DatabaseKind::HsqlDb, DatabaseKind::Derby,
             DatabaseKind::Informix, DatabaseKind::GBase8s, DatabaseKind::Oscar,
             DatabaseKind::SunDb, DatabaseKind::XuguDb, DatabaseKind::Teradata,
             DatabaseKind::Access, DatabaseKind::Rqlite, DatabaseKind::Turso, DatabaseKind::CloudflareD1,
             DatabaseKind::Snowflake, DatabaseKind::BigQuery, DatabaseKind::DatabricksSql,
             DatabaseKind::Databend, DatabaseKind::Vertica, DatabaseKind::Exasol,
             DatabaseKind::Trino, DatabaseKind::PrestoSql, DatabaseKind::Hive, DatabaseKind::SparkSql,
             DatabaseKind::Impala, DatabaseKind::Kyuubi, DatabaseKind::Dremio,
             DatabaseKind::Ignite2, DatabaseKind::Ignite3, DatabaseKind::Iris, DatabaseKind::Cache,
             DatabaseKind::Spanner, DatabaseKind::Phoenix, DatabaseKind::Inceptor, DatabaseKind::ArgoDb,
             DatabaseKind::CustomJdbc, DatabaseKind::JdbcX
         }) {
        QVERIFY2(areSameCloneEngineFamily(k, k), qPrintable(databaseKindKey(k)));
    }

    // H2 & H2Legacy share family; heterogeneous ANSI/JDBC/RemoteSqlite must NOT cross-match.
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::H2, DatabaseKind::H2Legacy));
    QVERIFY(!areSameCloneEngineFamily(DatabaseKind::HsqlDb, DatabaseKind::Derby));
    QVERIFY(!areSameCloneEngineFamily(DatabaseKind::H2, DatabaseKind::Derby));
    QVERIFY(!areSameCloneEngineFamily(DatabaseKind::Oscar, DatabaseKind::Informix));
    QVERIFY(!areSameCloneEngineFamily(DatabaseKind::Snowflake, DatabaseKind::BigQuery));
    QVERIFY(!areSameCloneEngineFamily(DatabaseKind::Rqlite, DatabaseKind::Turso));

    // Exhaustive invariant across all registered DatabaseKind values:
    // Non-DB / command / NoSQL / unknown kinds MUST NEVER claim direct-clone support.
    for (const auto k : allDatabaseKinds()) {
        const bool forbidden = (k == DatabaseKind::Unknown ||
                                isNonDatabaseConnection(k) ||
                                isCommandDatabase(k));
        if (forbidden) {
            QVERIFY2(!areSameCloneEngineFamily(k, k), qPrintable(databaseKindKey(k)));
            ConnectionProfile p;
            p.id = QStringLiteral("c1");
            p.driver = k;
            DatabaseCloneRequest req;
            req.source = p;
            req.target = p;
            req.sourceDatabase = QStringLiteral("src");
            req.targetDatabase = QStringLiteral("dst");
            const auto plan = planDatabaseClone(req);
            QVERIFY2(!plan.canRunDirectClone, qPrintable(databaseKindKey(k)));
        }
    }
}

void DatabaseCloneTest::localFileCopyForAccessAndEmbeddedFirebird() {
    QTemporaryDir dir;
    QVERIFY(dir.isValid());

    const auto verifyCopy = [&](DatabaseKind kind, bool fbEmbedded, const QString &ext) {
        const QString srcPath = dir.filePath(QStringLiteral("src_%1.%2").arg(databaseKindKey(kind), ext));
        const QString dstPath = dir.filePath(QStringLiteral("dst_%1.%2").arg(databaseKindKey(kind), ext));
        {
            QFile f(srcPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("QUESAIL_BINARY_PAYLOAD_12345");
            f.close();
        }
        ConnectionProfile p;
        p.id = QStringLiteral("local-%1").arg(databaseKindKey(kind));
        p.driver = kind;
        p.firebirdEmbedded = fbEmbedded;
        p.database = srcPath;

        DatabaseCloneRequest req;
        req.source = p;
        req.target = p;
        req.sourceDatabase = srcPath;
        req.targetDatabase = dstPath;
        const auto plan = planDatabaseClone(req);
        QVERIFY(plan.valid);
        QCOMPARE(plan.strategy, DatabaseCloneStrategy::LocalFileBackup);

        TaskContext ctx;
        ctx.cancel = cancellation();
        const auto rep = executeDatabaseClone(req, ctx);
        QVERIFY2(rep.succeeded, qPrintable(formatCloneFailures(rep)));
        QVERIFY(QFileInfo::exists(dstPath));

        // Abort when target already exists
        req.conflictPolicy = DatabaseCloneConflictPolicy::Abort;
        const auto abortRep = executeDatabaseClone(req, ctx);
        QVERIFY(!abortRep.succeeded);

        // DropAndRecreate succeeds
        req.conflictPolicy = DatabaseCloneConflictPolicy::DropAndRecreate;
        const auto replaceRep = executeDatabaseClone(req, ctx);
        QVERIFY2(replaceRep.succeeded, qPrintable(formatCloneFailures(replaceRep)));
    };

    verifyCopy(DatabaseKind::Access, false, QStringLiteral("accdb"));
    verifyCopy(DatabaseKind::Firebird, true, QStringLiteral("fdb"));
}

void DatabaseCloneTest::tableRenamesValidationRewriteAndSqliteClone() {
    // 1. Lexical table rename rewrite keeps strings/comments untouched
    QHash<QString, QString> renames;
    renames.insert(QStringLiteral("employees"), QStringLiteral("staff"));
    renames.insert(QStringLiteral("departments"), QStringLiteral("org_units"));

    const QString rawSql = QStringLiteral(
        "CREATE TABLE `src_db`.`employees` (id INT, dept_id INT, "
        "/* employees comment */ "
        "note TEXT DEFAULT 'employees literal', "
        "FOREIGN KEY (dept_id) REFERENCES `src_db`.`departments`(id))");
    const QString rewritten = rewriteObjectDdlTableRenames(rawSql, DatabaseKind::MySQL, renames);
    QVERIFY(rewritten.contains(QStringLiteral("`src_db`.`staff`")));
    QVERIFY(rewritten.contains(QStringLiteral("`src_db`.`org_units`")));
    QVERIFY(rewritten.contains(QStringLiteral("/* employees comment */")));
    QVERIFY(rewritten.contains(QStringLiteral("'employees literal'")));

    // 2. Duplicate target table names rejected by planDatabaseClone
    ConnectionProfile p;
    p.id = QStringLiteral("m1");
    p.driver = DatabaseKind::MySQL;
    DatabaseCloneRequest dupReq;
    dupReq.source = p;
    dupReq.target = p;
    dupReq.sourceDatabase = QStringLiteral("app");
    dupReq.targetDatabase = QStringLiteral("app_copy");
    dupReq.scope.tableRenames.insert(QStringLiteral("orders"), QStringLiteral("same_tbl"));
    dupReq.scope.tableRenames.insert(QStringLiteral("users"), QStringLiteral("SAME_TBL"));
    const auto dupPlan = planDatabaseClone(dupReq);
    QVERIFY(!dupPlan.valid);
    QVERIFY(dupPlan.error.contains(QStringLiteral("重复")));

    // 3. End-to-end SQLite logical clone with circular FK + view + trigger + table renames
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString srcPath = dir.filePath(QStringLiteral("rn_src.db"));
    const QString dstPath = dir.filePath(QStringLiteral("rn_dst.db"));
    createEmptyFile(srcPath);

    ConnectionProfile sq;
    sq.id = QStringLiteral("sqlite-rn");
    sq.driver = DatabaseKind::SQLite;
    sq.database = srcPath;
    {
        auto db = connectDatabase(sq);
        QueryLimits lim;
        db->execute(QStringLiteral("PRAGMA foreign_keys = OFF"), lim, cancellation());
        db->execute(QStringLiteral("CREATE TABLE departments (id INTEGER PRIMARY KEY, name TEXT, head_id INTEGER REFERENCES employees(id))"), lim, cancellation());
        db->execute(QStringLiteral("CREATE TABLE employees (id INTEGER PRIMARY KEY, name TEXT, dept_id INTEGER REFERENCES departments(id))"), lim, cancellation());
        db->execute(QStringLiteral("CREATE INDEX idx_emp_name ON employees(name)"), lim, cancellation());
        db->execute(QStringLiteral("INSERT INTO departments VALUES (1, 'Eng', 10)"), lim, cancellation());
        db->execute(QStringLiteral("INSERT INTO employees VALUES (10, 'Alice', 1)"), lim, cancellation());
        db->execute(QStringLiteral("CREATE VIEW v_emp AS SELECT id, name FROM employees"), lim, cancellation());
        db->execute(QStringLiteral("CREATE TABLE audit_log (msg TEXT)"), lim, cancellation());
        db->executeDefinition(QStringLiteral("CREATE TRIGGER trg_emp AFTER INSERT ON employees BEGIN INSERT INTO audit_log VALUES (NEW.name); END"), lim, cancellation());
    }

    DatabaseCloneRequest req;
    req.source = sq;
    req.target = sq;
    req.sourceDatabase = srcPath;
    req.targetDatabase = dstPath;
    req.mode = DatabaseCloneMode::SchemaAndData;
    req.scope.tableRenames = renames;

    const auto plan = planDatabaseClone(req);
    QVERIFY(plan.valid);
    QVERIFY(!req.scope.isFullScope()); // Must use logical clone, not raw file backup!

    TaskContext ctx;
    ctx.cancel = cancellation();
    const auto rep = executeDatabaseClone(req, ctx);
    QVERIFY2(rep.succeeded, qPrintable(formatCloneFailures(rep)));

    ConnectionProfile dstP = sq;
    dstP.database = dstPath;
    auto dst = connectDatabase(dstP);
    QueryLimits lim;
    QCOMPARE(dst->execute(QStringLiteral("SELECT COUNT(*) FROM staff"), lim, cancellation()).rows[0][0].toInt(), 1);
    QCOMPARE(dst->execute(QStringLiteral("SELECT COUNT(*) FROM org_units"), lim, cancellation()).rows[0][0].toInt(), 1);
    QCOMPARE(dst->execute(QStringLiteral("SELECT COUNT(*) FROM v_emp"), lim, cancellation()).rows[0][0].toInt(), 1);
    QCOMPARE(dst->execute(QStringLiteral("SELECT COUNT(*) FROM sqlite_master WHERE type='table' AND name='employees'"), lim, cancellation()).rows[0][0].toInt(), 0);
    QVERIFY(dst->execute(QStringLiteral("PRAGMA foreign_key_check"), lim, cancellation()).rows.isEmpty());
}

void DatabaseCloneTest::cqlKeyspaceClonePlanningAndDdlRewrite() {
    // 1. Engine family compatibility
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::Cassandra, DatabaseKind::Cassandra));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::ScyllaDb, DatabaseKind::ScyllaDb));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::Cassandra, DatabaseKind::ScyllaDb));
    QVERIFY(!areSameCloneEngineFamily(DatabaseKind::Cassandra, DatabaseKind::MySQL));
    QVERIFY(!areSameCloneEngineFamily(DatabaseKind::Cassandra, DatabaseKind::PostgreSQL));

    // 2. Plan routing & validation
    ConnectionProfile c1;
    c1.id = QStringLiteral("c1");
    c1.name = QStringLiteral("Cass Local");
    c1.driver = DatabaseKind::Cassandra;

    ConnectionProfile c2 = c1;
    c2.id = QStringLiteral("c2");
    c2.name = QStringLiteral("Scylla Remote");
    c2.driver = DatabaseKind::ScyllaDb;

    DatabaseCloneRequest req;
    req.source = c1;
    req.target = c1;
    req.sourceSchema = QStringLiteral("demo_ks");
    req.targetSchema = QStringLiteral("demo_ks_copy");
    req.isSchemaScope = true;
    req.mode = DatabaseCloneMode::SchemaAndData;

    const auto samePlan = planDatabaseClone(req);
    QVERIFY(samePlan.valid);
    QVERIFY(samePlan.canRunDirectClone);
    QCOMPARE(samePlan.strategy, DatabaseCloneStrategy::SameConnectionNative);

    req.target = c2;
    const auto crossPlan = planDatabaseClone(req);
    QVERIFY(crossPlan.valid);
    QVERIFY(crossPlan.canRunDirectClone);
    QCOMPARE(crossPlan.strategy, DatabaseCloneStrategy::CrossConnectionNativeStream);

    // Reject system source & target keyspaces
    auto sysSrc = req;
    sysSrc.sourceSchema = QStringLiteral("system");
    QVERIFY(!planDatabaseClone(sysSrc).valid);

    auto sysDst = req;
    sysDst.targetSchema = QStringLiteral("system_schema");
    QVERIFY(!planDatabaseClone(sysDst).valid);

    // Reject invalid keyspace name
    auto badName = req;
    badName.targetSchema = QStringLiteral("bad-name!");
    QVERIFY(!planDatabaseClone(badName).valid);

    // Reject Cassandra target name > 48 chars
    auto tooLong = req;
    tooLong.target = c1;
    tooLong.targetSchema = QString(49, QLatin1Char('a'));
    QVERIFY(!planDatabaseClone(tooLong).valid);

    // ScyllaDB allows > 48 chars
    auto scyllaLong = req;
    scyllaLong.source = c2;
    scyllaLong.target = c2;
    scyllaLong.targetSchema = QString(60, QLatin1Char('a'));
    QVERIFY(planDatabaseClone(scyllaLong).valid);

    // Reject HTTP mode
    auto httpReq = req;
    httpReq.source.http.enabled = true;
    QVERIFY(!planDatabaseClone(httpReq).valid);

    // Reject DataOnly + DropAndRecreate
    auto badPolicy = req;
    badPolicy.mode = DatabaseCloneMode::DataOnly;
    badPolicy.conflictPolicy = DatabaseCloneConflictPolicy::DropAndRecreate;
    QVERIFY(!planDatabaseClone(badPolicy).valid);

    // 3. stripCqlTableIdOption (3 forms)
    const QString formStandalone = QStringLiteral(
        "CREATE TABLE demo.t (id uuid PRIMARY KEY) WITH id = 550e8400-e29b-41d4-a716-446655440000;");
    QVERIFY(!stripCqlTableIdOption(formStandalone).contains(QStringLiteral("550e8400")));
    QVERIFY(!stripCqlTableIdOption(formStandalone).contains(QStringLiteral("WITH"), Qt::CaseInsensitive));

    const QString formTrailing = QStringLiteral(
        "CREATE TABLE demo.t (id uuid PRIMARY KEY) WITH comment = 'hi' AND id = 550e8400-e29b-41d4-a716-446655440000;");
    const QString strippedTrailing = stripCqlTableIdOption(formTrailing);
    QVERIFY(!strippedTrailing.contains(QStringLiteral("550e8400")));
    QVERIFY(strippedTrailing.contains(QStringLiteral("comment = 'hi'")));

    const QString formLeading = QStringLiteral(
        "CREATE TABLE demo.t (id uuid PRIMARY KEY) WITH id = 550e8400-e29b-41d4-a716-446655440000 AND comment = 'hi';");
    const QString strippedLeading = stripCqlTableIdOption(formLeading);
    QVERIFY(!strippedLeading.contains(QStringLiteral("550e8400")));
    QVERIFY(strippedLeading.contains(QStringLiteral("WITH comment = 'hi'")));

    // 4. rewriteCqlKeyspaceCreateDdl
    const QString ksDdl = QStringLiteral(
        "CREATE KEYSPACE demo_ks WITH replication = {'class': 'SimpleStrategy', 'replication_factor': '1'} AND durable_writes = true;");
    const QString ksRewritten = rewriteCqlKeyspaceCreateDdl(ksDdl, DatabaseKind::Cassandra,
                                                            QStringLiteral("demo_ks"), QStringLiteral("demo_ks_copy"));
    QVERIFY(ksRewritten.startsWith(QStringLiteral("CREATE KEYSPACE IF NOT EXISTS \"demo_ks_copy\" WITH")));
    QVERIFY(ksRewritten.contains(QStringLiteral("SimpleStrategy")));
    QVERIFY(ksRewritten.contains(QStringLiteral("durable_writes = true")));

    // ScyllaDB tablets option preserved
    const QString scKsDdl = QStringLiteral(
        "CREATE KEYSPACE sc_src WITH replication = {'class': 'NetworkTopologyStrategy', 'dc1': '3'} AND tablets = {'enabled': true};");
    const QString scRewritten = rewriteCqlKeyspaceCreateDdl(scKsDdl, DatabaseKind::ScyllaDb,
                                                            QStringLiteral("sc_src"), QStringLiteral("sc_dst"));
    QVERIFY(scRewritten.contains(QStringLiteral("tablets = {'enabled': true}")));

    // 5. Scope & table rename rewriting on CQL objects
    const QString tblDdl = QStringLiteral(
        "CREATE TABLE demo_ks.contacts (id uuid PRIMARY KEY, info frozen<demo_ks.contact_info>) "
        "WITH id = 550e8400-e29b-41d4-a716-446655440000 AND comment = 'c';");
    const QString tblScoped = rewriteObjectDdlScope(
        stripCqlTableIdOption(tblDdl), DatabaseKind::Cassandra,
        QStringLiteral("demo_ks"), QStringLiteral("demo_ks_copy"), false);
    QVERIFY(tblScoped.contains(QStringLiteral("\"demo_ks_copy\".contacts")));
    QVERIFY(tblScoped.contains(QStringLiteral("frozen<\"demo_ks_copy\".contact_info>")));
    QVERIFY(!tblScoped.contains(QStringLiteral("550e8400")));

    const QHash<QString, QString> renames{{QStringLiteral("contacts"), QStringLiteral("contacts_v2")}};
    const QString tblRenamed = rewriteObjectDdlTableRenames(tblScoped, DatabaseKind::Cassandra, renames);
    QVERIFY(tblRenamed.contains(QStringLiteral("contacts_v2")));

    const QString idxDdl = QStringLiteral("CREATE INDEX demo_ks.p_idx ON demo_ks.products (KEYS(attributes));");
    const QString idxScoped = rewriteObjectDdlScope(idxDdl, DatabaseKind::Cassandra,
                                                    QStringLiteral("demo_ks"), QStringLiteral("demo_ks_copy"), false);
    QVERIFY(idxScoped.contains(QStringLiteral("ON \"demo_ks_copy\".products")));

    const QString mvDdl = QStringLiteral(
        "CREATE MATERIALIZED VIEW demo_ks.users_by_name AS SELECT * FROM demo_ks.users "
        "WHERE name IS NOT NULL AND id IS NOT NULL PRIMARY KEY (name, id);");
    const QString mvScoped = rewriteObjectDdlScope(mvDdl, DatabaseKind::Cassandra,
                                                   QStringLiteral("demo_ks"), QStringLiteral("demo_ks_copy"), false);
    QVERIFY(mvScoped.contains(QStringLiteral("VIEW \"demo_ks_copy\".users_by_name")));
    QVERIFY(mvScoped.contains(QStringLiteral("FROM \"demo_ks_copy\".users")));
}

void DatabaseCloneTest::postgresDatabaseClonePlanningAndHelpers() {
    // 1. Engine family compatibility
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::PostgreSQL, DatabaseKind::PostgreSQL));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::PostgreSQL, DatabaseKind::TimescaleDb));
    QVERIFY(areSameCloneEngineFamily(DatabaseKind::PostgreSQL, DatabaseKind::OpenGauss));
    QVERIFY(!areSameCloneEngineFamily(DatabaseKind::PostgreSQL, DatabaseKind::MySQL));

    // 2. Template clone capability gating
    QVERIFY(supportsPostgresTemplateClone(DatabaseKind::PostgreSQL));
    QVERIFY(supportsPostgresTemplateClone(DatabaseKind::TimescaleDb));
    QVERIFY(supportsPostgresTemplateClone(DatabaseKind::OpenGauss));
    QVERIFY(supportsPostgresTemplateClone(DatabaseKind::Kingbase));
    QVERIFY(supportsPostgresTemplateClone(DatabaseKind::HighGo));
    QVERIFY(!supportsPostgresTemplateClone(DatabaseKind::CockroachDb));
    QVERIFY(!supportsPostgresTemplateClone(DatabaseKind::Redshift));
    QVERIFY(!supportsPostgresTemplateClone(DatabaseKind::SpannerPostgres));
    QVERIFY(!supportsPostgresTemplateClone(DatabaseKind::Hologres));
    QVERIFY(!supportsPostgresTemplateClone(DatabaseKind::KwDb));
    QVERIFY(!supportsPostgresTemplateClone(DatabaseKind::MySQL));

    // 3. Maintenance DB selection (avoiding src/dst databases and template0)
    QCOMPARE(selectPostgresAdminDatabase(QStringLiteral("postgres"), QStringList{QStringLiteral("app_db"), QStringLiteral("app_db_copy")}),
             QStringLiteral("postgres"));
    QCOMPARE(selectPostgresAdminDatabase(QStringLiteral("postgres"), QStringList{QStringLiteral("postgres"), QStringLiteral("postgres_copy")}),
             QStringLiteral("template1"));
    QCOMPARE(selectPostgresAdminDatabase(QStringLiteral("app_db"), QStringList{QStringLiteral("app_db"), QStringLiteral("app_db_copy")}),
             QStringLiteral("postgres"));
    QCOMPARE(selectPostgresAdminDatabase(QStringLiteral("dst_db"), QStringList{QStringLiteral("app_db"), QStringLiteral("dst_db")}),
             QStringLiteral("postgres"));
    QCOMPARE(selectPostgresAdminDatabase(QStringLiteral("admin_db"), QStringList{QStringLiteral("app_db"), QStringLiteral("app_db_copy")}),
             QStringLiteral("admin_db"));
    QCOMPARE(selectPostgresAdminDatabase(QStringLiteral("template0"), QStringList{QStringLiteral("app_db")}),
             QStringLiteral("postgres"));

    // 4. Plan routing for PostgreSQL database-level clones
    ConnectionProfile pg1;
    pg1.id = QStringLiteral("pg1");
    pg1.name = QStringLiteral("PG Primary");
    pg1.driver = DatabaseKind::PostgreSQL;
    pg1.database = QStringLiteral("postgres");

    ConnectionProfile pg2 = pg1;
    pg2.id = QStringLiteral("pg2");
    pg2.name = QStringLiteral("Timescale Replica");
    pg2.driver = DatabaseKind::TimescaleDb;

    DatabaseCloneRequest req;
    req.source = pg1;
    req.target = pg1;
    req.sourceDatabase = QStringLiteral("app_db");
    req.targetDatabase = QStringLiteral("app_db_copy");
    req.isSchemaScope = false;
    req.mode = DatabaseCloneMode::SchemaAndData;

    const auto tplPlan = planDatabaseClone(req);
    QVERIFY(tplPlan.valid);
    QVERIFY(tplPlan.canRunDirectClone);
    QCOMPARE(tplPlan.strategy, DatabaseCloneStrategy::SameConnectionPgTemplate);

    // SchemaOnly / Merge / disabled template / partial table filter -> SameConnectionNative (multi-schema logical)
    auto schemaOnly = req;
    schemaOnly.mode = DatabaseCloneMode::SchemaOnly;
    QCOMPARE(planDatabaseClone(schemaOnly).strategy, DatabaseCloneStrategy::SameConnectionNative);

    auto mergeReq = req;
    mergeReq.conflictPolicy = DatabaseCloneConflictPolicy::Merge;
    QCOMPARE(planDatabaseClone(mergeReq).strategy, DatabaseCloneStrategy::SameConnectionNative);

    auto noTpl = req;
    noTpl.options.tryPgTemplateFirst = false;
    QCOMPARE(planDatabaseClone(noTpl).strategy, DatabaseCloneStrategy::SameConnectionNative);

    auto filtered = req;
    filtered.scope.tableFilter = QStringList{QStringLiteral("public.users")};
    QCOMPARE(planDatabaseClone(filtered).strategy, DatabaseCloneStrategy::SameConnectionNative);

    // Non-template PG-compatible engines -> SameConnectionNative
    auto crdb = req;
    crdb.source.driver = DatabaseKind::CockroachDb;
    crdb.target.driver = DatabaseKind::CockroachDb;
    QCOMPARE(planDatabaseClone(crdb).strategy, DatabaseCloneStrategy::SameConnectionNative);

    auto rs = req;
    rs.source.driver = DatabaseKind::Redshift;
    rs.target.driver = DatabaseKind::Redshift;
    QCOMPARE(planDatabaseClone(rs).strategy, DatabaseCloneStrategy::SameConnectionNative);

    // Cross-connection PG -> TimescaleDB -> CrossConnectionNativeStream
    auto cross = req;
    cross.target = pg2;
    const auto crossPlan = planDatabaseClone(cross);
    QVERIFY(crossPlan.valid);
    QVERIFY(crossPlan.canRunDirectClone);
    QCOMPARE(crossPlan.strategy, DatabaseCloneStrategy::CrossConnectionNativeStream);

    // Template database guards: reject template0 source and template0/template1 target; allow postgres source
    auto tpl0Src = req;
    tpl0Src.sourceDatabase = QStringLiteral("template0");
    QVERIFY(!planDatabaseClone(tpl0Src).valid);

    auto tpl0Dst = req;
    tpl0Dst.targetDatabase = QStringLiteral("template0");
    QVERIFY(!planDatabaseClone(tpl0Dst).valid);

    auto tpl1Dst = req;
    tpl1Dst.targetDatabase = QStringLiteral("template1");
    QVERIFY(!planDatabaseClone(tpl1Dst).valid);

    auto pgSrc = req;
    pgSrc.sourceDatabase = QStringLiteral("postgres");
    pgSrc.targetDatabase = QStringLiteral("postgres_copy");
    QVERIFY(planDatabaseClone(pgSrc).valid);

    // 5. Multi-schema table filter & rename helpers
    DatabaseCloneScope msScope;
    msScope.tableFilter = QStringList{QStringLiteral("public.users"), QStringLiteral("billing.invoices"), QStringLiteral("orders")};
    QVERIFY(clone_internal::matchPgDatabaseTableFilter(msScope, QStringLiteral("public"), QStringLiteral("users")));
    QVERIFY(clone_internal::matchPgDatabaseTableFilter(msScope, QStringLiteral("public"), QStringLiteral("orders")));
    QVERIFY(clone_internal::matchPgDatabaseTableFilter(msScope, QStringLiteral("billing"), QStringLiteral("invoices")));
    QVERIFY(!clone_internal::matchPgDatabaseTableFilter(msScope, QStringLiteral("billing"), QStringLiteral("orders")));
    QVERIFY(!clone_internal::matchPgDatabaseTableFilter(msScope, QStringLiteral("public"), QStringLiteral("audit")));

    msScope.tableRenames.insert(QStringLiteral("public.users"), QStringLiteral("users_v2"));
    msScope.tableRenames.insert(QStringLiteral("billing.invoices"), QStringLiteral("billing.inv_archive"));
    msScope.tableRenames.insert(QStringLiteral("orders"), QStringLiteral("orders_bak"));
    QCOMPARE(clone_internal::resolvePgDatabaseTargetTable(msScope, QStringLiteral("public"), QStringLiteral("users")),
             QStringLiteral("users_v2"));
    QCOMPARE(clone_internal::resolvePgDatabaseTargetTable(msScope, QStringLiteral("billing"), QStringLiteral("invoices")),
             QStringLiteral("inv_archive"));
    QCOMPARE(clone_internal::resolvePgDatabaseTargetTable(msScope, QStringLiteral("public"), QStringLiteral("orders")),
             QStringLiteral("orders_bak"));
    QCOMPARE(clone_internal::resolvePgDatabaseTargetTable(msScope, QStringLiteral("auth"), QStringLiteral("orders")),
             QStringLiteral("orders"));

    const auto pubRenames = clone_internal::pgSchemaTableRenames(msScope, QStringLiteral("public"));
    QCOMPARE(pubRenames.value(QStringLiteral("users")), QStringLiteral("users_v2"));
    QCOMPARE(pubRenames.value(QStringLiteral("orders")), QStringLiteral("orders_bak"));
    QVERIFY(!pubRenames.contains(QStringLiteral("invoices")));

    const auto billingRenames = clone_internal::pgSchemaTableRenames(msScope, QStringLiteral("billing"));
    QCOMPARE(billingRenames.value(QStringLiteral("invoices")), QStringLiteral("inv_archive"));
    QVERIFY(!billingRenames.contains(QStringLiteral("users")));
}

void DatabaseCloneTest::postgresAndOracleDamengCloneInspectUseBatchedQueries() {
    struct MockCloneDb final : Database {
        QString version;
        QStringList queries;
        std::function<QueryResult(const QString &)> handler;
        QString serverVersion() override { return version; }
        QStringList tables() override { return {}; }
        QueryResult execute(const QString &sql, QueryLimits, const Cancellation &) override {
            queries.push_back(sql);
            return handler ? handler(sql) : QueryResult{};
        }
        QueryResult executeBound(const QString &sql, const QVector<QVariant> &,
                                 QueryLimits lim, const Cancellation &cancel) override {
            return execute(sql, lim, cancel);
        }
        QueryResult jdbcMetadata(JdbcMetadata, const QString &, const QString &,
                                 QueryLimits, const Cancellation &) override {
            return {};
        }
    };

    // 1. PostgreSQL: 10 tables -> <= 6 queries total (1 table list + 3 batched queries)
    {
        MockCloneDb pgDb;
        pgDb.version = QStringLiteral("PostgreSQL 16.2");
        pgDb.handler = [](const QString &sql) {
            QueryResult r;
            if (sql.contains(QStringLiteral("FROM pg_class c JOIN pg_namespace n")) &&
                sql.contains(QStringLiteral("relkind IN ('r','p')"))) {
                for (int i = 0; i < 10; ++i)
                    r.rows.push_back({QStringLiteral("t_%1").arg(i), 100 + i, QStringLiteral("r")});
                return r;
            }
            if (sql.contains(QStringLiteral("FROM pg_attribute a")) && sql.contains(QStringLiteral("IN ("))) {
                for (int i = 0; i < 10; ++i) {
                    const QString t = QStringLiteral("t_%1").arg(i);
                    r.rows.push_back({t, QStringLiteral("id"), QStringLiteral("bigint"), true, QString{}, QString{}, i == 0 ? QStringLiteral("d") : QString{}});
                    r.rows.push_back({t, QStringLiteral("name"), QStringLiteral("text"), false, QString{}, QString{}, QString{}});
                }
                return r;
            }
            if (sql.contains(QStringLiteral("FROM pg_constraint con")) && sql.contains(QStringLiteral("IN ("))) {
                for (int i = 0; i < 10; ++i)
                    r.rows.push_back({QStringLiteral("t_%1").arg(i), QStringLiteral("pk_%1").arg(i), QStringLiteral("p"), QStringLiteral("PRIMARY KEY (id)")});
                return r;
            }
            if (sql.contains(QStringLiteral("FROM pg_index i")) && sql.contains(QStringLiteral("IN ("))) {
                for (int i = 0; i < 10; ++i)
                    r.rows.push_back({QStringLiteral("t_%1").arg(i), QStringLiteral("CREATE INDEX idx_%1 ON public.t_%1 (name)").arg(i)});
                return r;
            }
            return r;
        };
        DatabaseCloneRequest req;
        req.source.driver = DatabaseKind::PostgreSQL;
        req.target = req.source;
        req.sourceSchema = QStringLiteral("public");
        req.targetSchema = QStringLiteral("public_copy");
        req.scope.includeTypes = false;
        req.scope.includeSequences = false;
        req.scope.includeViews = false;
        req.scope.includeRoutines = false;
        req.scope.includeTriggers = false;
        const auto bundle = clone_internal::inspectSourceBundle(pgDb, req, cancellation());
        QCOMPARE(int(bundle.tables.size()), 10);
        QCOMPARE(int(bundle.extraIndexes.size()), 10);
        QVERIFY(bundle.tables[0].hasIdentityColumn);
        QCOMPARE(int(bundle.tables[0].insertColumns.size()), 2);
        QVERIFY(bundle.tables[0].createDdl.contains(QStringLiteral("PRIMARY KEY (id)")));
        QCOMPARE(int(pgDb.queries.size()), 4);
    }

    // 2. Dameng/Oracle: 10 tables + 3 routines + 2 triggers, with 1 table missing from batch GET_DDL (partial fallback)
    {
        MockCloneDb oraDb;
        oraDb.handler = [](const QString &sql) {
            QueryResult r;
            if (sql.contains(QStringLiteral("FROM ALL_TABLES")) && !sql.contains(QStringLiteral("GET_DDL"))) {
                for (int i = 0; i < 10; ++i)
                    r.rows.push_back({QStringLiteral("T_%1").arg(i), 10 + i});
                return r;
            }
            if (sql.contains(QStringLiteral("FROM ALL_OBJECTS")) && !sql.contains(QStringLiteral("GET_DDL"))) {
                r.rows.push_back({QStringLiteral("FN_A"), QStringLiteral("FUNCTION")});
                r.rows.push_back({QStringLiteral("PR_B"), QStringLiteral("PROCEDURE")});
                r.rows.push_back({QStringLiteral("PKG_C"), QStringLiteral("PACKAGE")});
                return r;
            }
            if (sql.contains(QStringLiteral("FROM ALL_TRIGGERS")) && !sql.contains(QStringLiteral("GET_DDL"))) {
                r.rows.push_back({QStringLiteral("TRG_1")});
                r.rows.push_back({QStringLiteral("TRG_2")});
                return r;
            }
            if (sql.contains(QStringLiteral("GET_DDL('TABLE'")) && sql.contains(QStringLiteral("IN ("))) {
                for (int i = 0; i < 9; ++i) // Intentionally omit T_9 to verify partial fallback
                    r.rows.push_back({QStringLiteral("T_%1").arg(i), QStringLiteral("CREATE TABLE \"S\".\"T_%1\" (\"ID\" INT)").arg(i)});
                return r;
            }
            if (sql.contains(QStringLiteral("GET_DDL('TABLE', 'T_9'")) && sql.contains(QStringLiteral("FROM DUAL"))) {
                r.rows.push_back({QStringLiteral("CREATE TABLE \"S\".\"T_9\" (\"ID\" INT)")});
                return r;
            }
            if (sql.contains(QStringLiteral("FROM ALL_TAB_COLUMNS")) && sql.contains(QStringLiteral("IN ("))) {
                for (int i = 0; i < 10; ++i)
                    r.rows.push_back({QStringLiteral("T_%1").arg(i), QStringLiteral("ID")});
                return r;
            }
            if (sql.contains(QStringLiteral("FROM ALL_OBJECTS")) && sql.contains(QStringLiteral("GET_DDL("))) {
                r.rows.push_back({QStringLiteral("FN_A"), QStringLiteral("FUNCTION"), QStringLiteral("CREATE FUNCTION FN_A RETURN INT AS BEGIN RETURN 1; END;")});
                r.rows.push_back({QStringLiteral("PR_B"), QStringLiteral("PROCEDURE"), QStringLiteral("CREATE PROCEDURE PR_B AS BEGIN NULL; END;")});
                r.rows.push_back({QStringLiteral("PKG_C"), QStringLiteral("PACKAGE"), QStringLiteral("CREATE PACKAGE PKG_C AS END;")});
                return r;
            }
            if (sql.contains(QStringLiteral("FROM ALL_TRIGGERS")) && sql.contains(QStringLiteral("GET_DDL('TRIGGER'"))) {
                r.rows.push_back({QStringLiteral("TRG_1"), QStringLiteral("CREATE TRIGGER TRG_1")});
                r.rows.push_back({QStringLiteral("TRG_2"), QStringLiteral("CREATE TRIGGER TRG_2")});
                return r;
            }
            return r;
        };
        DatabaseCloneRequest req;
        req.source.driver = DatabaseKind::Dameng;
        req.target = req.source;
        req.sourceSchema = QStringLiteral("S");
        req.targetSchema = QStringLiteral("S_COPY");
        req.scope.includeSequences = false;
        req.scope.includeViews = false;
        req.scope.includeRoutines = true;
        req.scope.includeTriggers = true;
        const auto bundle = clone_internal::inspectSourceBundle(oraDb, req, cancellation());
        QCOMPARE(int(bundle.tables.size()), 10);
        QCOMPARE(int(bundle.routines.size()), 3);
        QCOMPARE(int(bundle.triggers.size()), 2);
        QVERIFY(bundle.tables[9].createDdl.contains(QStringLiteral("T_9")));
        // 3 list queries + 4 batch queries + 1 partial fallback for T_9 = 8 queries total
        QCOMPARE(int(oraDb.queries.size()), 8);
    }
}

QTEST_MAIN(DatabaseCloneTest)
#include "database_clone_test.moc"
