#include "quesail/migration_assessment.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"
#include "quesail/migration_engine.hpp"
#include "quesail/migration_ir.hpp"
#include "quesail/migration_task.hpp"
#include "quesail/data_transfer.hpp"
#include "quesail/extended_objects.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/table_design.hpp"
#include "quesail/types.hpp"
#include "migration_report_dashboard.hpp"
#include "migration_report_pdf.hpp"
#include "data_transfer_pane.hpp"
#include "editor.hpp"

#include <QAbstractButton>
#include <QAbstractItemModel>
#include <QButtonGroup>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QItemSelectionModel>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMenu>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QSplitter>
#include <QProgressBar>
#include <QPushButton>
#include <QStackedWidget>
#include <QTabWidget>
#include <QTableView>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QToolButton>
#include <QWidget>
#include <QtTest>

#include <algorithm>
#include <atomic>
#include <memory>
#include <optional>
#include <stdexcept>

namespace {

quesail::ConnectionProfile makeSqliteProfile(const QString &id, const QString &name, const QString &dbPath) {
    QFile file(dbPath);
    if (!file.exists()) {
        if (!file.open(QIODevice::WriteOnly)) {
            throw std::runtime_error(file.errorString().toStdString());
        }
        file.close();
    }
    quesail::ConnectionProfile profile;
    profile.id = id;
    profile.name = name;
    profile.driver = quesail::DatabaseKind::SQLite;
    profile.database = dbPath;
    profile.credentialSource = quesail::CredentialSource::Passwordless;
    return profile;
}

void execSql(quesail::Database &db, const QString &sql) {
    const quesail::QueryResult res = db.execute(sql, {1000, 16 * 1024 * 1024, 1048576}, quesail::cancellation());
    if (!res.error.isEmpty()) {
        throw std::runtime_error((res.error + QStringLiteral("\nSQL: ") + sql).toStdString());
    }
}

void execDef(quesail::Database &db, const QString &sql) {
    const quesail::QueryResult res = db.executeDefinition(sql, {1000, 16 * 1024 * 1024, 1048576}, quesail::cancellation());
    if (!res.error.isEmpty()) {
        throw std::runtime_error((res.error + QStringLiteral("\nDDL: ") + sql).toStdString());
    }
}

QVariant scalarQuery(quesail::Database &db, const QString &sql) {
    const quesail::QueryResult res = db.execute(sql, {10, 1024 * 1024, 65536}, quesail::cancellation());
    if (!res.error.isEmpty()) {
        throw std::runtime_error((res.error + QStringLiteral("\nSQL: ") + sql).toStdString());
    }
    if (res.rows.isEmpty() || res.rows.front().isEmpty()) {
        return {};
    }
    return res.rows.front().front();
}

bool sqliteObjectExists(quesail::Database &db, const QString &type, const QString &name) {
    const quesail::QueryResult res = db.execute(
        QStringLiteral("SELECT COUNT(*) FROM main.sqlite_master WHERE type = '%1' AND name = '%2'")
            .arg(type, name),
        {4, 4096, 256},
        quesail::cancellation());
    if (!res.error.isEmpty() || res.rows.isEmpty()) {
        return false;
    }
    return res.rows.front().front().toInt() > 0;
}

} // namespace

class MigrationV2Test : public QObject {
    Q_OBJECT

private slots:
    void schemaDiscoveryAndTargetAutoCreate() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("src-1"), QStringLiteral("SourceSQLite"), dir.filePath(QStringLiteral("src.sqlite")));
        const auto dstProfile = makeSqliteProfile(
            QStringLiteral("dst-1"), QStringLiteral("TargetSQLite"), dir.filePath(QStringLiteral("dst.sqlite")));

        {
            auto srcDb = quesail::connectDatabase(srcProfile);
            execDef(*srcDb, QStringLiteral("CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT NOT NULL)"));
            execDef(*srcDb, QStringLiteral("CREATE TABLE orders (id INTEGER PRIMARY KEY, user_id INTEGER, total INTEGER)"));
            execDef(*srcDb, QStringLiteral("CREATE VIEW v_user_orders AS SELECT u.id, u.name, o.total FROM users u LEFT JOIN orders o ON o.user_id = u.id"));
            execSql(*srcDb, QStringLiteral("INSERT INTO users VALUES (1, 'Alice'), (2, 'Bob')"));
            execSql(*srcDb, QStringLiteral("INSERT INTO orders VALUES (10, 1, 250)"));
        }

        const QVector<quesail::MigrationSchemaSummary> schemas = quesail::discoverMigrationSchemas(srcProfile);
        QVERIFY(!schemas.isEmpty());

        bool foundMain = false;
        for (const auto &s : schemas) {
            if (s.name == QLatin1String("main")) {
                foundMain = true;
                QVERIFY(s.exists);
                QCOMPARE(s.tableCount, 2);
                QCOMPARE(s.objectCount, 3);
            }
        }
        QVERIFY(foundMain);

        {
            auto dstDb = quesail::connectDatabase(dstProfile);
            execDef(*dstDb, QStringLiteral("CREATE TABLE pre_existing (id INTEGER PRIMARY KEY)"));
        }

        const quesail::TargetSchemaInspection inspection =
            quesail::inspectTargetSchema(dstProfile, QStringLiteral("main"));
        QCOMPARE(inspection.schemaName, QStringLiteral("main"));
        QVERIFY(inspection.exists);
        QCOMPARE(inspection.existingObjectCount, 1);
        QVERIFY(inspection.existingObjects.contains(QStringLiteral("pre_existing")));

        const QString ensureErr = quesail::ensureTargetSchemaExists(dstProfile, QStringLiteral("main"));
        QVERIFY(ensureErr.isEmpty());
    }

    void sourcePortraitAndStrategyGeneration() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("src-portrait"), QStringLiteral("PortraitDB"), dir.filePath(QStringLiteral("portrait.sqlite")));

        {
            auto srcDb = quesail::connectDatabase(srcProfile);
            for (int i = 1; i <= 9; ++i) {
                const QString tbl = QStringLiteral("metric_tbl_%1").arg(i, 2, 10, QLatin1Char('0'));
                execDef(*srcDb, QStringLiteral("CREATE TABLE %1 (id INTEGER PRIMARY KEY, label TEXT, extra TEXT)").arg(tbl));
                const int rowCount = i * 4;
                for (int r = 1; r <= rowCount; ++r) {
                    execSql(*srcDb, QStringLiteral("INSERT INTO %1 VALUES (%2, 'row_%2', 'payload_%2')").arg(tbl).arg(r));
                }
            }

            execDef(*srcDb, QStringLiteral("CREATE TABLE lob_docs (id INTEGER PRIMARY KEY, bin_data BLOB, doc_body CLOB)"));
            for (int r = 1; r <= 6; ++r) {
                execSql(*srcDb, QStringLiteral("INSERT INTO lob_docs VALUES (%1, X'DEADBEEF', 'long clob body %1')").arg(r));
            }

            execDef(*srcDb, QStringLiteral("CREATE TABLE keyless_log (msg TEXT, created_at TEXT)"));
            for (int r = 1; r <= 3; ++r) {
                execSql(*srcDb, QStringLiteral("INSERT INTO keyless_log VALUES ('evt_%1', '2026-01-0%1')").arg(r));
            }

            execDef(*srcDb, QStringLiteral("CREATE TABLE audit_source (id INTEGER PRIMARY KEY, status TEXT)"));
            execDef(*srcDb, QStringLiteral("CREATE TABLE audit_trail (id INTEGER PRIMARY KEY, note TEXT)"));
            execDef(*srcDb, QStringLiteral(
                "CREATE TRIGGER trg_audit_source AFTER INSERT ON audit_source "
                "BEGIN INSERT INTO audit_trail(note) VALUES (NEW.status); END"));
            execSql(*srcDb, QStringLiteral("INSERT INTO audit_source VALUES (1, 'active'), (2, 'closed')"));

            execDef(*srcDb, QStringLiteral("CREATE TABLE \"SELECT\" (id INTEGER PRIMARY KEY, \"SELECT\" TEXT)"));
            execSql(*srcDb, QStringLiteral("INSERT INTO \"SELECT\" VALUES (1, 'reserved')"));

            execDef(*srcDb, QStringLiteral("CREATE VIEW v_audit AS SELECT id, status FROM audit_source"));
        }

        const quesail::SourceDatabasePortrait portrait = quesail::collectSourcePortrait(
            srcProfile, {QStringLiteral("main")}, quesail::DatabaseKind::PostgreSQL);

        QCOMPARE(portrait.databaseKind, quesail::DatabaseKind::SQLite);
        QVERIFY(!portrait.version.isEmpty());
        QVERIFY(!portrait.charset.isEmpty());
        QVERIFY(portrait.objectCounts.value(quesail::MigrationObjectKind::Table) >= 12);
        QVERIFY(portrait.objectCounts.value(quesail::MigrationObjectKind::View) >= 1);
        QVERIFY(portrait.objectCounts.value(quesail::MigrationObjectKind::Trigger) >= 1);

        QCOMPARE(portrait.topLargestTables.size(), 10);
        for (int i = 0; i + 1 < portrait.topLargestTables.size(); ++i) {
            QVERIFY(portrait.topLargestTables[i].sizeBytes >= portrait.topLargestTables[i + 1].sizeBytes);
        }

        auto hasTableNamed = [](const QVector<quesail::SourceTablePortrait> &list, const QString &name) {
            return std::any_of(list.cbegin(), list.cend(), [&](const quesail::SourceTablePortrait &tp) {
                return tp.name.compare(name, Qt::CaseInsensitive) == 0;
            });
        };

        QVERIFY(hasTableNamed(portrait.lobTables, QStringLiteral("lob_docs")));
        QVERIFY(hasTableNamed(portrait.noPrimaryKeyTables, QStringLiteral("keyless_log")));
        QVERIFY(hasTableNamed(portrait.triggeredTables, QStringLiteral("audit_source")));

        bool hasReservedRisk = false;
        bool hasTriggerRisk = false;
        bool hasViewRisk = false;
        for (const auto &risk : portrait.compatibilityRisks) {
            if (risk.riskCategory.contains(QStringLiteral("保留字"))) {
                hasReservedRisk = true;
            }
            if (risk.kind == quesail::MigrationObjectKind::Trigger) {
                hasTriggerRisk = true;
            }
            if (risk.kind == quesail::MigrationObjectKind::View) {
                hasViewRisk = true;
            }
        }
        QVERIFY(hasReservedRisk);
        QVERIFY(hasTriggerRisk);
        QVERIFY(hasViewRisk);

        const quesail::MigrationStrategy strategy =
            quesail::generateMigrationStrategy(portrait, quesail::DatabaseKind::PostgreSQL);
        QVERIFY(!strategy.targetInitRecommendations.isEmpty());
        QVERIFY(!strategy.recommendedOrder.isEmpty());
        QVERIFY(strategy.estimatedMinSeconds >= 1);
        QVERIFY(strategy.estimatedMaxSeconds >= strategy.estimatedMinSeconds);
    }

    void sevenDimensionPreChecksPassWarnAndBlock() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("pc-src"), QStringLiteral("PreSrc"), dir.filePath(QStringLiteral("pc_src.sqlite")));
        const auto dstProfile = makeSqliteProfile(
            QStringLiteral("pc-dst"), QStringLiteral("PreDst"), dir.filePath(QStringLiteral("pc_dst.sqlite")));

        {
            auto srcDb = quesail::connectDatabase(srcProfile);
            execDef(*srcDb, QStringLiteral("CREATE TABLE accounts (id INTEGER PRIMARY KEY, name TEXT)"));
            execSql(*srcDb, QStringLiteral("INSERT INTO accounts VALUES (1, 'Acme')"));
        }

        const quesail::SourceDatabasePortrait portrait = quesail::collectSourcePortrait(
            srcProfile, {QStringLiteral("main")}, quesail::DatabaseKind::SQLite);

        const QVector<quesail::PreCheckItem> passChecks = quesail::runMigrationPreChecks(
            srcProfile, {QStringLiteral("main")}, dstProfile, QStringLiteral("main"), &portrait, true);

        const QStringList expectedIds = {
            QStringLiteral("connection"),
            QStringLiteral("permissions"),
            QStringLiteral("charset"),
            QStringLiteral("capacity"),
            QStringLiteral("version"),
            QStringLiteral("tablespace"),
            QStringLiteral("name_conflict"),
            QStringLiteral("circular_fk"),
            QStringLiteral("no_primary_key"),
            QStringLiteral("case_collision")
        };
        QCOMPARE(passChecks.size(), 10);
        for (const QString &id : expectedIds) {
            const auto it = std::find_if(passChecks.cbegin(), passChecks.cend(), [&](const quesail::PreCheckItem &item) {
                return item.id == id;
            });
            QVERIFY2(it != passChecks.cend(), qPrintable(id));
            QCOMPARE(it->severity, quesail::PreCheckSeverity::Pass);
        }

        // Create conflicting table on target -> name_conflict becomes Warning.
        {
            auto dstDb = quesail::connectDatabase(dstProfile);
            execDef(*dstDb, QStringLiteral("CREATE TABLE accounts (id INTEGER PRIMARY KEY, name TEXT)"));
        }
        const QVector<quesail::PreCheckItem> warnChecks = quesail::runMigrationPreChecks(
            srcProfile, {QStringLiteral("main")}, dstProfile, QStringLiteral("main"), &portrait, true);
        const auto conflictIt = std::find_if(warnChecks.cbegin(), warnChecks.cend(), [](const quesail::PreCheckItem &item) {
            return item.id == QLatin1String("name_conflict");
        });
        QVERIFY(conflictIt != warnChecks.cend());
        QCOMPARE(conflictIt->severity, quesail::PreCheckSeverity::Warning);

        // Nonexistent target path -> connection becomes Blocker.
        quesail::ConnectionProfile missingDst;
        missingDst.id = QStringLiteral("missing-dst");
        missingDst.name = QStringLiteral("MissingDst");
        missingDst.driver = quesail::DatabaseKind::SQLite;
        missingDst.database = dir.filePath(QStringLiteral("nonexistent_subdir/missing_target.sqlite"));

        const QVector<quesail::PreCheckItem> blockChecks = quesail::runMigrationPreChecks(
            srcProfile, {QStringLiteral("main")}, missingDst, QStringLiteral("main"), &portrait, true);
        const auto connIt = std::find_if(blockChecks.cbegin(), blockChecks.cend(), [](const quesail::PreCheckItem &item) {
            return item.id == QLatin1String("connection");
        });
        QVERIFY(connIt != blockChecks.cend());
        QCOMPARE(connIt->severity, quesail::PreCheckSeverity::Blocker);
    }

    void selectionModesConflictPoliciesAndSqlPreview() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("sel-src"), QStringLiteral("SelSrc"), dir.filePath(QStringLiteral("sel_src.sqlite")));
        const auto dstLive = makeSqliteProfile(
            QStringLiteral("sel-dst-live"), QStringLiteral("SelDstLive"), dir.filePath(QStringLiteral("sel_dst_live.sqlite")));
        const auto dstSnap = makeSqliteProfile(
            QStringLiteral("sel-dst-snap"), QStringLiteral("SelDstSnap"), dir.filePath(QStringLiteral("sel_dst_snap.sqlite")));

        {
            auto srcDb = quesail::connectDatabase(srcProfile);
            execDef(*srcDb, QStringLiteral("CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT)"));
            execSql(*srcDb, QStringLiteral("INSERT INTO items VALUES (1, 'from_src')"));
            execDef(*srcDb, QStringLiteral("CREATE VIEW v_items AS SELECT id, name FROM items"));
        }

        // 1. AllLive picks up newly created table after planMigrationTask.
        quesail::MigrationTaskPlan livePlan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, dstLive, QStringLiteral("main"),
            quesail::ObjectSelectionMode::AllLive,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);

        quesail::MigrationTaskPlan snapPlan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, dstSnap, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);

        {
            auto srcDb = quesail::connectDatabase(srcProfile);
            execDef(*srcDb, QStringLiteral("CREATE TABLE late_added (id INTEGER PRIMARY KEY, tag TEXT)"));
            execSql(*srcDb, QStringLiteral("INSERT INTO late_added VALUES (10, 'new_a'), (20, 'new_b')"));
        }

        const auto liveReport = quesail::runMigrationTask(srcProfile, dstLive, livePlan);
        QVERIFY(liveReport.errors.isEmpty());
        {
            auto dstDb = quesail::connectDatabase(dstLive);
            QVERIFY(sqliteObjectExists(*dstDb, QStringLiteral("table"), QStringLiteral("late_added")));
            QCOMPARE(scalarQuery(*dstDb, QStringLiteral("SELECT COUNT(*) FROM late_added")).toInt(), 2);
        }

        const auto snapReport = quesail::runMigrationTask(srcProfile, dstSnap, snapPlan);
        QVERIFY(snapReport.errors.isEmpty());
        {
            auto dstDb = quesail::connectDatabase(dstSnap);
            QVERIFY(!sqliteObjectExists(*dstDb, QStringLiteral("table"), QStringLiteral("late_added")));
            QVERIFY(sqliteObjectExists(*dstDb, QStringLiteral("table"), QStringLiteral("items")));
        }

        // 2. ObjectConflictPolicy: Skip, Overwrite, Rename.
        const auto dstConflict = makeSqliteProfile(
            QStringLiteral("sel-dst-conf"), QStringLiteral("SelDstConf"), dir.filePath(QStringLiteral("sel_dst_conf.sqlite")));
        {
            auto dstDb = quesail::connectDatabase(dstConflict);
            execDef(*dstDb, QStringLiteral("CREATE TABLE items (id INTEGER PRIMARY KEY, name TEXT)"));
            execSql(*dstDb, QStringLiteral("INSERT INTO items VALUES (999, 'preexisting')"));
            execDef(*dstDb, QStringLiteral("CREATE VIEW v_items AS SELECT 999 AS id, 'preexisting' AS name"));
        }

        quesail::MigrationTaskPlan skipPlan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, dstConflict, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Skip,
            quesail::DataConflictPolicy::TruncateAndInsert);
        const auto skipReport = quesail::runMigrationTask(srcProfile, dstConflict, skipPlan);
        QVERIFY(skipReport.errors.isEmpty());
        {
            auto dstDb = quesail::connectDatabase(dstConflict);
            QCOMPARE(scalarQuery(*dstDb, QStringLiteral("SELECT name FROM items WHERE id = 999")).toString(), QStringLiteral("preexisting"));
            QCOMPARE(scalarQuery(*dstDb, QStringLiteral("SELECT COUNT(*) FROM items")).toInt(), 1);
        }

        quesail::MigrationTaskPlan renamePlan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, dstConflict, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Rename,
            quesail::DataConflictPolicy::TruncateAndInsert);
        const auto renameReport = quesail::runMigrationTask(srcProfile, dstConflict, renamePlan);
        QVERIFY2(renameReport.errors.isEmpty(),
                 qPrintable(renameReport.errors.isEmpty()
                                ? QString()
                                : (renameReport.errors.first().objectKey + QStringLiteral(": ") +
                                   renameReport.errors.first().rawMessage + QStringLiteral("\nSQL: ") +
                                   renameReport.errors.first().failedSql)));
        {
            auto dstDb = quesail::connectDatabase(dstConflict);
            QVERIFY(sqliteObjectExists(*dstDb, QStringLiteral("table"), QStringLiteral("items")));
            QVERIFY(sqliteObjectExists(*dstDb, QStringLiteral("table"), QStringLiteral("items_migrated")));
            QVERIFY(sqliteObjectExists(*dstDb, QStringLiteral("view"), QStringLiteral("v_items_migrated")));
            QCOMPARE(scalarQuery(*dstDb, QStringLiteral("SELECT name FROM items_migrated WHERE id = 1")).toString(),
                     QStringLiteral("from_src"));
        }

        quesail::MigrationTaskPlan overwritePlan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, dstConflict, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);
        const auto overwriteReport = quesail::runMigrationTask(srcProfile, dstConflict, overwritePlan);
        QVERIFY(overwriteReport.errors.isEmpty());
        {
            auto dstDb = quesail::connectDatabase(dstConflict);
            QCOMPARE(scalarQuery(*dstDb, QStringLiteral("SELECT COUNT(*) FROM items")).toInt(), 1);
            QCOMPARE(scalarQuery(*dstDb, QStringLiteral("SELECT name FROM items WHERE id = 1")).toString(),
                     QStringLiteral("from_src"));
        }

        // 3. DataConflictPolicy: UpsertByPrimaryKey, Append, TruncateAndInsert.
        const auto srcData = makeSqliteProfile(
            QStringLiteral("dc-src"), QStringLiteral("DcSrc"), dir.filePath(QStringLiteral("dc_src.sqlite")));
        const auto dstData = makeSqliteProfile(
            QStringLiteral("dc-dst"), QStringLiteral("DcDst"), dir.filePath(QStringLiteral("dc_dst.sqlite")));
        {
            auto sDb = quesail::connectDatabase(srcData);
            execDef(*sDb, QStringLiteral("CREATE TABLE products (id INTEGER PRIMARY KEY, name TEXT, price INTEGER)"));
            execSql(*sDb, QStringLiteral("INSERT INTO products VALUES (1, 'alpha', 100), (2, 'beta', 200)"));
        }

        quesail::MigrationTaskPlan dataPlan = quesail::planMigrationTask(
            srcData, {QStringLiteral("main")}, dstData, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);
        quesail::MigrationCheckpoint dataCp;
        const auto initDataReport = quesail::runMigrationTask(srcData, dstData, dataPlan, {}, &dataCp);
        QVERIFY(initDataReport.errors.isEmpty());

        // Append non-conflicting row id=3 via whereFilter while preserving schema checkpoint.
        {
            auto sDb = quesail::connectDatabase(srcData);
            execSql(*sDb, QStringLiteral("INSERT INTO products VALUES (3, 'gamma', 300)"));
        }
        dataCp.dataCompletedTables.clear();
        dataCp.tables.clear();
        dataPlan.dataConflict = quesail::DataConflictPolicy::Append;
        dataPlan.objects[0].whereFilter = QStringLiteral("id = 3");
        const auto appendReport = quesail::runMigrationTask(srcData, dstData, dataPlan, {}, &dataCp);
        QVERIFY(appendReport.errors.isEmpty());
        {
            auto dDb = quesail::connectDatabase(dstData);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM products")).toInt(), 3);
        }

        // UpsertByPrimaryKey updates id=2 and inserts id=4.
        {
            auto sDb = quesail::connectDatabase(srcData);
            execSql(*sDb, QStringLiteral("UPDATE products SET name = 'beta_v2', price = 250 WHERE id = 2"));
            execSql(*sDb, QStringLiteral("INSERT INTO products VALUES (4, 'delta', 400)"));
        }
        dataCp.dataCompletedTables.clear();
        dataCp.tables.clear();
        dataPlan.dataConflict = quesail::DataConflictPolicy::UpsertByPrimaryKey;
        dataPlan.objects[0].whereFilter = QStringLiteral("id IN (2, 4)");
        const auto upsertReport = quesail::runMigrationTask(srcData, dstData, dataPlan, {}, &dataCp);
        QVERIFY(upsertReport.errors.isEmpty());
        {
            auto dDb = quesail::connectDatabase(dstData);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM products")).toInt(), 4);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT name FROM products WHERE id = 2")).toString(),
                     QStringLiteral("beta_v2"));
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT price FROM products WHERE id = 2")).toInt(), 250);
        }

        // TruncateAndInsert resets target cleanly to source (delete extra row on target first to confirm truncate).
        {
            auto dDb = quesail::connectDatabase(dstData);
            execSql(*dDb, QStringLiteral("INSERT INTO products VALUES (99, 'stale', 999)"));
        }
        dataCp.dataCompletedTables.clear();
        dataCp.tables.clear();
        dataPlan.dataConflict = quesail::DataConflictPolicy::TruncateAndInsert;
        dataPlan.objects[0].whereFilter.clear();
        const auto truncReport = quesail::runMigrationTask(srcData, dstData, dataPlan, {}, &dataCp);
        QVERIFY(truncReport.errors.isEmpty());
        {
            auto dDb = quesail::connectDatabase(dstData);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM products")).toInt(), 4);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM products WHERE id = 99")).toInt(), 0);
        }

        // 4. computeDdlLineDiff
        const QString srcDdl = QStringLiteral("CREATE TABLE t (\n  id INT,\n  a INT\n);");
        const QString dstDdl = QStringLiteral("CREATE TABLE t (\n  id BIGINT,\n  b INT,\n  a INT\n);");
        const QVector<quesail::DdlDiffLine> diff = quesail::computeDdlLineDiff(srcDdl, dstDdl);
        QCOMPARE(diff.size(), 5);
        QCOMPARE(diff[0].kind, quesail::DdlDiffKind::Unchanged);
        QCOMPARE(diff[1].kind, quesail::DdlDiffKind::Modified);
        QCOMPARE(diff[2].kind, quesail::DdlDiffKind::Added);
        QCOMPARE(diff[3].kind, quesail::DdlDiffKind::Unchanged);
        QCOMPARE(diff[4].kind, quesail::DdlDiffKind::Unchanged);

        // 5. buildTableDataSqlPreview & buildRecordsetChunkPredicates
        quesail::ConnectionProfile pgProfile;
        pgProfile.driver = quesail::DatabaseKind::PostgreSQL;
        pgProfile.database = QStringLiteral("app");
        const auto upsertPreview = quesail::buildTableDataSqlPreview(
            srcData, pgProfile, dataPlan.objects.first(), quesail::DataConflictPolicy::UpsertByPrimaryKey);
        QVERIFY(upsertPreview.first.contains(QStringLiteral("SELECT"), Qt::CaseInsensitive));
        QVERIFY(upsertPreview.second.contains(QStringLiteral("INSERT INTO"), Qt::CaseInsensitive));
        QVERIFY(upsertPreview.second.contains(QStringLiteral("ON CONFLICT"), Qt::CaseInsensitive));

        quesail::MigrationObjectPlan sliceObj;
        sliceObj.splitColumn = QStringLiteral("id");
        sliceObj.splitRangeStart = QStringLiteral("1");
        sliceObj.splitRangeEnd = QStringLiteral("100");
        sliceObj.splitChunkCount = 4;
        const QStringList numSlices = quesail::buildRecordsetChunkPredicates(sliceObj, quesail::DatabaseKind::SQLite);
        QCOMPARE(numSlices.size(), 4);
        QVERIFY(numSlices.first().contains(QStringLiteral(">= 1")));
        QVERIFY(numSlices.last().contains(QStringLiteral("<= 100")));

        quesail::MigrationObjectPlan dateSliceObj;
        dateSliceObj.splitColumn = QStringLiteral("created_at");
        dateSliceObj.splitRangeStart = QStringLiteral("2026-01-01");
        dateSliceObj.splitRangeEnd = QStringLiteral("2026-01-31");
        dateSliceObj.splitChunkCount = 3;
        const QStringList dateSlices = quesail::buildRecordsetChunkPredicates(dateSliceObj, quesail::DatabaseKind::SQLite);
        QCOMPARE(dateSlices.size(), 3);
        QVERIFY(dateSlices.first().contains(QStringLiteral("'2026-01-01'")));
        QVERIFY(dateSlices.last().contains(QStringLiteral("'2026-01-31'")));
    }

    void pauseResumeCheckpointsThrottlingAndNoSecrets() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const QString cpDir = dir.filePath(QStringLiteral("checkpoints"));
        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("cp-src"), QStringLiteral("CpSrc"), dir.filePath(QStringLiteral("cp_src.sqlite")));
        const auto dstProfile = makeSqliteProfile(
            QStringLiteral("cp-dst"), QStringLiteral("CpDst"), dir.filePath(QStringLiteral("cp_dst.sqlite")));

        {
            auto sDb = quesail::connectDatabase(srcProfile);
            execDef(*sDb, QStringLiteral("CREATE TABLE big_pk (id INTEGER PRIMARY KEY, payload TEXT)"));
            execSql(*sDb, QStringLiteral(
                "WITH RECURSIVE seq(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM seq WHERE x < 250) "
                "INSERT INTO big_pk SELECT x, 'row_' || x FROM seq"));
        }

        quesail::MigrationTaskPlan pkPlan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, dstProfile, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);

        quesail::MigrationExecutionOptions opts;
        opts.batchSize = 25;
        opts.checkpointDir = cpDir;

        quesail::MigrationCheckpoint cp;
        auto pauseFlag = std::make_shared<std::atomic_bool>(false);
        int batchesSeen = 0;

        const auto pausedReport = quesail::runMigrationTask(
            srcProfile, dstProfile, pkPlan, opts, &cp, quesail::cancellation(), pauseFlag,
            [&](const quesail::MigrationProgressUpdate &u) {
                if (u.migratedRows > 0) {
                    ++batchesSeen;
                }
                if (u.migratedRows >= 50 && !pauseFlag->load()) {
                    pauseFlag->store(true);
                }
            });

        QVERIFY(pausedReport.paused);
        QVERIFY(!pausedReport.cancelled);
        QVERIFY(batchesSeen >= 2);

        const QString cpFilePath = QDir(cpDir).filePath(pkPlan.taskId + QStringLiteral(".json"));
        QVERIFY(QFileInfo::exists(cpFilePath));
        {
            QFile f(cpFilePath);
            QVERIFY(f.open(QIODevice::ReadOnly));
            const QString jsonText = QString::fromUtf8(f.readAll());
            QVERIFY(!jsonText.contains(QStringLiteral("password"), Qt::CaseInsensitive));
            QVERIFY(!jsonText.contains(QStringLiteral("token"), Qt::CaseInsensitive));
            QVERIFY(!jsonText.contains(QStringLiteral("secret"), Qt::CaseInsensitive));
        }

        {
            auto dDb = quesail::connectDatabase(dstProfile);
            const int midCount = scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM big_pk")).toInt();
            QVERIFY(midCount >= 50);
            QVERIFY(midCount < 250);
        }

        quesail::MigrationCheckpoint loadedCp;
        QVERIFY(quesail::loadMigrationCheckpoint(cpDir, pkPlan.taskId, loadedCp));
        QCOMPARE(loadedCp.taskId, pkPlan.taskId);

        auto resumePauseFlag = std::make_shared<std::atomic_bool>(false);
        const auto resumedReport = quesail::runMigrationTask(
            srcProfile, dstProfile, pkPlan, opts, &loadedCp, quesail::cancellation(), resumePauseFlag);
        QVERIFY(!resumedReport.paused);
        QVERIFY(!resumedReport.cancelled);
        QVERIFY(resumedReport.errors.isEmpty());

        {
            auto dDb = quesail::connectDatabase(dstProfile);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM big_pk")).toInt(), 250);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT COUNT(DISTINCT id) FROM big_pk")).toInt(), 250);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT MIN(id) FROM big_pk")).toInt(), 1);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT MAX(id) FROM big_pk")).toInt(), 250);
        }

        // Keyless table checkpoint resume.
        const auto keylessSrc = makeSqliteProfile(
            QStringLiteral("kl-src"), QStringLiteral("KeylessSrc"), dir.filePath(QStringLiteral("kl_src.sqlite")));
        const auto keylessDst = makeSqliteProfile(
            QStringLiteral("kl-dst"), QStringLiteral("KeylessDst"), dir.filePath(QStringLiteral("kl_dst.sqlite")));
        {
            auto sDb = quesail::connectDatabase(keylessSrc);
            execDef(*sDb, QStringLiteral("CREATE TABLE keyless_items (code INTEGER, label TEXT)"));
            execSql(*sDb, QStringLiteral(
                "WITH RECURSIVE seq(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM seq WHERE x < 120) "
                "INSERT INTO keyless_items SELECT x, 'kl_' || x FROM seq"));
        }

        quesail::MigrationTaskPlan klPlan = quesail::planMigrationTask(
            keylessSrc, {QStringLiteral("main")}, keylessDst, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);
        quesail::MigrationExecutionOptions klOpts;
        klOpts.batchSize = 20;
        klOpts.checkpointDir = cpDir;

        quesail::MigrationCheckpoint klCp;
        auto klPause = std::make_shared<std::atomic_bool>(false);
        const auto klPausedReport = quesail::runMigrationTask(
            keylessSrc, keylessDst, klPlan, klOpts, &klCp, quesail::cancellation(), klPause,
            [&](const quesail::MigrationProgressUpdate &u) {
                if (u.migratedRows >= 40 && !klPause->load()) {
                    klPause->store(true);
                }
            });
        QVERIFY(klPausedReport.paused);
        {
            auto dDb = quesail::connectDatabase(keylessDst);
            const int midKl = scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM keyless_items")).toInt();
            QVERIFY(midKl >= 40);
            QVERIFY(midKl < 120);
        }

        quesail::MigrationCheckpoint klLoadedCp;
        QVERIFY(quesail::loadMigrationCheckpoint(cpDir, klPlan.taskId, klLoadedCp));
        auto klResumePause = std::make_shared<std::atomic_bool>(false);
        const auto klResumedReport = quesail::runMigrationTask(
            keylessSrc, keylessDst, klPlan, klOpts, &klLoadedCp, quesail::cancellation(), klResumePause);
        QVERIFY(!klResumedReport.paused);
        QVERIFY(klResumedReport.errors.isEmpty());
        {
            auto dDb = quesail::connectDatabase(keylessDst);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM keyless_items")).toInt(), 120);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT COUNT(DISTINCT code) FROM keyless_items")).toInt(), 120);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT MIN(code) FROM keyless_items")).toInt(), 1);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT MAX(code) FROM keyless_items")).toInt(), 120);
        }

        // Throttled transfer (maxRowsPerSecond = 200 on 80 rows).
        const auto thrSrc = makeSqliteProfile(
            QStringLiteral("thr-src"), QStringLiteral("ThrSrc"), dir.filePath(QStringLiteral("thr_src.sqlite")));
        const auto thrDst = makeSqliteProfile(
            QStringLiteral("thr-dst"), QStringLiteral("ThrDst"), dir.filePath(QStringLiteral("thr_dst.sqlite")));
        {
            auto sDb = quesail::connectDatabase(thrSrc);
            execDef(*sDb, QStringLiteral("CREATE TABLE throttled_tbl (id INTEGER PRIMARY KEY, v TEXT)"));
            execSql(*sDb, QStringLiteral(
                "WITH RECURSIVE seq(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM seq WHERE x < 80) "
                "INSERT INTO throttled_tbl SELECT x, 'v_' || x FROM seq"));
        }
        quesail::MigrationTaskPlan thrPlan = quesail::planMigrationTask(
            thrSrc, {QStringLiteral("main")}, thrDst, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);
        quesail::MigrationExecutionOptions thrOpts;
        thrOpts.batchSize = 20;
        thrOpts.maxRowsPerSecond = 200;
        const auto thrReport = quesail::runMigrationTask(thrSrc, thrDst, thrPlan, thrOpts);
        QVERIFY(!thrReport.cancelled);
        QVERIFY(!thrReport.paused);
        QVERIFY(thrReport.errors.isEmpty());
        QCOMPARE(thrReport.totalMigratedRows, qint64(80));
        {
            auto dDb = quesail::connectDatabase(thrDst);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM throttled_tbl")).toInt(), 80);
        }
    }

    void errorQueueBatchExportInlineFixAndYashanRetry() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("err-src"), QStringLiteral("ErrSrc"), dir.filePath(QStringLiteral("err_src.sqlite")));
        const auto dstProfile = makeSqliteProfile(
            QStringLiteral("err-dst"), QStringLiteral("ErrDst"), dir.filePath(QStringLiteral("err_dst.sqlite")));

        {
            auto sDb = quesail::connectDatabase(srcProfile);
            execDef(*sDb, QStringLiteral("CREATE TABLE good_tbl (id INTEGER PRIMARY KEY, label TEXT)"));
            execSql(*sDb, QStringLiteral("INSERT INTO good_tbl VALUES (1, 'one'), (2, 'two'), (3, 'three'), (4, 'four')"));
            execDef(*sDb, QStringLiteral("CREATE VIEW broken_view AS SELECT id, label FROM good_tbl"));
        }

        quesail::MigrationTaskPlan plan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, dstProfile, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);

        QString brokenKey;
        for (auto &obj : plan.objects) {
            if (obj.kind == quesail::MigrationObjectKind::View && obj.name == QLatin1String("broken_view")) {
                brokenKey = obj.objectKey;
                obj.convertedDdl = QStringLiteral("ALTER TABLE nonexistent_missing_tbl_999 ADD COLUMN bad_col INT");
            }
        }
        QVERIFY(!brokenKey.isEmpty());

        quesail::MigrationExecutionOptions opts;
        opts.continueOnError = true;
        quesail::MigrationCheckpoint cp;

        const auto report = quesail::runMigrationTask(srcProfile, dstProfile, plan, opts, &cp);
        QCOMPARE(report.errors.size(), 1);
        const auto &err = report.errors.first();
        QCOMPARE(err.objectKey, brokenKey);
        QCOMPARE(err.phase, quesail::MigrationPhase::SchemaCreate);
        QCOMPARE(err.category, quesail::MigrationErrorCategory::MissingDependency);
        QVERIFY(!err.failedSql.isEmpty());
        QVERIFY(!err.rawMessage.isEmpty());
        QVERIFY(!err.occurredAt.isEmpty());

        {
            auto dDb = quesail::connectDatabase(dstProfile);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM good_tbl")).toInt(), 4);
            QVERIFY(!sqliteObjectExists(*dDb, QStringLiteral("view"), QStringLiteral("broken_view")));
        }

        const QString failedSql = quesail::exportFailedObjectsSql(plan, report.errors);
        QVERIFY(!failedSql.isEmpty());
        QVERIFY(failedSql.contains(QStringLiteral("broken_view")));

        // Inline fix on failed object and retry.
        for (auto &obj : plan.objects) {
            if (obj.objectKey == brokenKey) {
                obj.editedDdl = QStringLiteral("CREATE VIEW broken_view AS SELECT id, label FROM good_tbl");
                obj.manuallyEdited = true;
            }
        }

        const auto retryReport = quesail::retryFailedMigrationObjects(
            srcProfile, dstProfile, plan, opts, {brokenKey}, report.errors, &cp);
        QVERIFY(retryReport.errors.isEmpty());
        QCOMPARE(retryReport.objects.size(), 1);
        QVERIFY(retryReport.objects.first().status == QLatin1String("success") ||
                retryReport.objects.first().status == QLatin1String("warning"));
        {
            auto dDb = quesail::connectDatabase(dstProfile);
            QVERIFY(sqliteObjectExists(*dDb, QStringLiteral("view"), QStringLiteral("broken_view")));
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM broken_view")).toInt(), 4);
        }

        // Yashan-style DataInsert failure recovery: clears target table data without dropping table, then retries.
        const auto ySrc = makeSqliteProfile(
            QStringLiteral("y-src"), QStringLiteral("YSrc"), dir.filePath(QStringLiteral("y_src.sqlite")));
        const auto yDst = makeSqliteProfile(
            QStringLiteral("y-dst"), QStringLiteral("YDst"), dir.filePath(QStringLiteral("y_dst.sqlite")));
        {
            auto sDb = quesail::connectDatabase(ySrc);
            execDef(*sDb, QStringLiteral("CREATE TABLE yashan_tbl (id INTEGER PRIMARY KEY, name TEXT)"));
            execSql(*sDb, QStringLiteral("INSERT INTO yashan_tbl VALUES (1, 'a'), (2, 'b'), (3, 'c')"));
            auto dDb = quesail::connectDatabase(yDst);
            execDef(*dDb, QStringLiteral("CREATE TABLE yashan_tbl (id INTEGER PRIMARY KEY, name TEXT)"));
            execSql(*dDb, QStringLiteral("INSERT INTO yashan_tbl VALUES (2, 'stale_conflict')"));
        }

        quesail::MigrationTaskPlan yPlan = quesail::planMigrationTask(
            ySrc, {QStringLiteral("main")}, yDst, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::Append);
        QCOMPARE(yPlan.objects.size(), 1);
        const QString yKey = yPlan.objects.first().objectKey;

        quesail::MigrationCheckpoint yCp;
        yCp.completedObjects.insert(yKey);

        const auto yFailReport = quesail::runMigrationTask(ySrc, yDst, yPlan, opts, &yCp);
        QCOMPARE(yFailReport.errors.size(), 1);
        QCOMPARE(yFailReport.errors.first().phase, quesail::MigrationPhase::DataInsert);
        QCOMPARE(yFailReport.errors.first().category, quesail::MigrationErrorCategory::UniqueOrPkConflict);

        const auto yRetryReport = quesail::retryFailedMigrationObjects(
            ySrc, yDst, yPlan, opts, {yKey}, yFailReport.errors, &yCp);
        QVERIFY(yRetryReport.errors.isEmpty());
        {
            auto dDb = quesail::connectDatabase(yDst);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM yashan_tbl")).toInt(), 3);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT name FROM yashan_tbl WHERE id = 2")).toString(),
                     QStringLiteral("b"));
        }
    }

    void aiRoutineConversionRuleBasedJsonParsingAndVerification() {
        // 1. buildAiRoutineConversionMessages
        quesail::AiConversionContext ctx;
        ctx.schema = QStringLiteral("HR");
        ctx.objectName = QStringLiteral("FN_EMP_TITLE");
        ctx.kind = quesail::MigrationObjectKind::Function;
        ctx.sourceKind = quesail::DatabaseKind::Oracle;
        ctx.sourceVersion = QStringLiteral("19c");
        ctx.targetKind = quesail::DatabaseKind::PostgreSQL;
        ctx.targetVersion = QStringLiteral("16.2");
        ctx.sourceDdl = QStringLiteral(
            "CREATE OR REPLACE FUNCTION fn_emp_title(p_name IN VARCHAR2) RETURN VARCHAR2 AS "
            "BEGIN RETURN NVL(p_name, TO_CHAR(SYSDATE)) FROM DUAL; END;");
        ctx.callsObjects = QStringList{QStringLiteral("HR.EMP_LOOKUP")};
        ctx.calledByObjects = QStringList{QStringLiteral("HR.TRG_EMP_AUDIT")};
        ctx.knownRuleNotes = QStringList{QStringLiteral("NVL -> COALESCE")};
        ctx.previousAttemptDdl = QStringLiteral("CREATE FUNCTION fn_emp_title(...)");
        ctx.previousCompileError = QStringLiteral("ERROR: syntax error at or near \"FROM\"");

        const QJsonArray msgs = quesail::buildAiRoutineConversionMessages(ctx);
        QCOMPARE(msgs.size(), 2);
        QCOMPARE(msgs[0].toObject().value(QStringLiteral("role")).toString(), QStringLiteral("system"));
        QCOMPARE(msgs[1].toObject().value(QStringLiteral("role")).toString(), QStringLiteral("user"));

        const QJsonObject payload = QJsonDocument::fromJson(
            msgs[1].toObject().value(QStringLiteral("content")).toString().toUtf8()).object();
        QCOMPARE(payload.value(QStringLiteral("schema")).toString(), QStringLiteral("HR"));
        QCOMPARE(payload.value(QStringLiteral("objectName")).toString(), QStringLiteral("FN_EMP_TITLE"));
        QCOMPARE(payload.value(QStringLiteral("sourceVersion")).toString(), QStringLiteral("19c"));
        QCOMPARE(payload.value(QStringLiteral("targetVersion")).toString(), QStringLiteral("16.2"));
        QVERIFY(payload.value(QStringLiteral("sourceDdl")).toString().contains(QStringLiteral("VARCHAR2")));
        QVERIFY(payload.value(QStringLiteral("sourceDdl")).toString().contains(QStringLiteral("NVL")));
        QVERIFY(payload.value(QStringLiteral("sourceDdl")).toString().contains(QStringLiteral("SYSDATE")));
        QCOMPARE(payload.value(QStringLiteral("callsObjects")).toArray().first().toString(), QStringLiteral("HR.EMP_LOOKUP"));
        QCOMPARE(payload.value(QStringLiteral("calledByObjects")).toArray().first().toString(), QStringLiteral("HR.TRG_EMP_AUDIT"));
        QCOMPARE(payload.value(QStringLiteral("previousCompileError")).toString(), ctx.previousCompileError);

        // 2. parseAiRoutineConversionResponse on fenced JSON
        const QString fencedJson = QStringLiteral(
            "Converted output:\n"
            "```json\n"
            "{\n"
            "  \"converted_code\": \"CREATE OR REPLACE FUNCTION fn_emp_title(p_name VARCHAR) RETURNS VARCHAR LANGUAGE plpgsql AS $$ BEGIN RETURN COALESCE(p_name, CURRENT_TIMESTAMP::text); END; $$;\",\n"
            "  \"changes\": [\n"
            "    {\"source_snippet\": \"NVL(p_name, ...)\", \"target_snippet\": \"COALESCE(p_name, ...)\", \"reason\": \"ANSI SQL null coalescing\"}\n"
            "  ],\n"
            "  \"risks\": [\"Verify timestamp formatting\"],\n"
            "  \"confidence\": \"高\"\n"
            "}\n"
            "```");
        quesail::AiConversionSuggestion parsed;
        QVERIFY(quesail::parseAiRoutineConversionResponse(fencedJson, parsed));
        QVERIFY(parsed.convertedCode.contains(QStringLiteral("COALESCE")));
        QCOMPARE(parsed.changes.size(), 1);
        QCOMPARE(parsed.changes.first().sourceSnippet, QStringLiteral("NVL(p_name, ...)"));
        QCOMPARE(parsed.changes.first().targetSnippet, QStringLiteral("COALESCE(p_name, ...)"));
        QCOMPARE(parsed.risks, QStringList{QStringLiteral("Verify timestamp formatting")});
        QCOMPARE(parsed.confidence, QStringLiteral("高"));

        // 3. runRuleBasedRoutineConversion
        quesail::AiConversionContext ruleCtx;
        ruleCtx.kind = quesail::MigrationObjectKind::Function;
        ruleCtx.sourceKind = quesail::DatabaseKind::Oracle;
        ruleCtx.targetKind = quesail::DatabaseKind::PostgreSQL;
        ruleCtx.sourceDdl = QStringLiteral(
            "CREATE OR REPLACE FUNCTION fn_rule(p_val VARCHAR2(50)) RETURN VARCHAR2(50) AS "
            "BEGIN RETURN NVL(p_val, 'ok'); END;");

        const quesail::AiConversionSuggestion ruleOut = quesail::runRuleBasedRoutineConversion(ruleCtx);
        QVERIFY(ruleOut.convertedCode.contains(QStringLiteral("VARCHAR(")));
        QVERIFY(ruleOut.convertedCode.contains(QStringLiteral("COALESCE(")));
        QVERIFY(!ruleOut.changes.isEmpty());

        // 4. runPostMigrationVerification (match + 1-cell mismatch detection)
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto vSrc = makeSqliteProfile(
            QStringLiteral("ver-src"), QStringLiteral("VerSrc"), dir.filePath(QStringLiteral("ver_src.sqlite")));
        const auto vDst = makeSqliteProfile(
            QStringLiteral("ver-dst"), QStringLiteral("VerDst"), dir.filePath(QStringLiteral("ver_dst.sqlite")));
        {
            auto sDb = quesail::connectDatabase(vSrc);
            execDef(*sDb, QStringLiteral("CREATE TABLE customers (id INTEGER PRIMARY KEY, name TEXT, city TEXT)"));
            execSql(*sDb, QStringLiteral("INSERT INTO customers VALUES (1, 'Alice', 'Beijing'), (2, 'Bob', 'Shanghai')"));
            execDef(*sDb, QStringLiteral("CREATE TABLE tags (id INTEGER PRIMARY KEY, tag TEXT)"));
            execSql(*sDb, QStringLiteral("INSERT INTO tags VALUES (1, 'vip')"));
            execDef(*sDb, QStringLiteral("CREATE VIEW v_customers AS SELECT id, name FROM customers"));
        }

        quesail::MigrationTaskPlan vPlan = quesail::planMigrationTask(
            vSrc, {QStringLiteral("main")}, vDst, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);
        const auto vReport = quesail::runMigrationTask(vSrc, vDst, vPlan);
        QVERIFY(vReport.errors.isEmpty());

        const quesail::PostMigrationVerification cleanVer =
            quesail::runPostMigrationVerification(vSrc, vDst, vPlan, 20);
        QVERIFY(!cleanVer.objectCounts.isEmpty());
        for (const auto &oc : cleanVer.objectCounts) {
            QCOMPARE(oc.sourceCount, oc.targetCount);
        }
        QCOMPARE(cleanVer.rowCounts.size(), 2);
        for (const auto &rc : cleanVer.rowCounts) {
            QVERIFY(rc.matched);
        }
        QCOMPARE(cleanVer.routineChecks.size(), 1);
        QVERIFY(cleanVer.routineChecks.first().valid);
        QVERIFY(!cleanVer.sampledDiffs.isEmpty());
        for (const auto &sd : cleanVer.sampledDiffs) {
            QCOMPARE(sd.mismatchedRows, 0);
        }

        // Tamper 1 cell in target and verify SampledDataDiff catches the 1-cell mismatch.
        {
            auto dDb = quesail::connectDatabase(vDst);
            execSql(*dDb, QStringLiteral("UPDATE customers SET name = 'TamperedAlice' WHERE id = 1"));
        }
        const quesail::PostMigrationVerification mismatchVer =
            quesail::runPostMigrationVerification(vSrc, vDst, vPlan, 20);
        const auto custDiffIt = std::find_if(
            mismatchVer.sampledDiffs.cbegin(), mismatchVer.sampledDiffs.cend(),
            [](const quesail::SampledDataDiff &d) { return d.tableName == QLatin1String("customers"); });
        QVERIFY(custDiffIt != mismatchVer.sampledDiffs.cend());
        QCOMPARE(custDiffIt->mismatchedRows, 1);
        QVERIFY(!custDiffIt->mismatchExamples.isEmpty());
    }

    void reportPdfAndCsvExport() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("rep-src"), QStringLiteral("RepSrc"), dir.filePath(QStringLiteral("rep_src.sqlite")));
        const auto dstProfile = makeSqliteProfile(
            QStringLiteral("rep-dst"), QStringLiteral("RepDst"), dir.filePath(QStringLiteral("rep_dst.sqlite")));
        {
            auto sDb = quesail::connectDatabase(srcProfile);
            execDef(*sDb, QStringLiteral("CREATE TABLE ledger (id INTEGER PRIMARY KEY, amount INTEGER, note TEXT)"));
            execSql(*sDb, QStringLiteral("INSERT INTO ledger VALUES (1, 100, 'init'), (2, 250, 'sale')"));
            execDef(*sDb, QStringLiteral("CREATE VIEW v_ledger AS SELECT id, amount FROM ledger"));
        }

        const auto portrait = quesail::collectSourcePortrait(
            srcProfile, {QStringLiteral("main")}, quesail::DatabaseKind::SQLite);
        const auto strategy = quesail::generateMigrationStrategy(portrait, quesail::DatabaseKind::SQLite);
        const auto preChecks = quesail::runMigrationPreChecks(
            srcProfile, {QStringLiteral("main")}, dstProfile, QStringLiteral("main"), &portrait, true);

        const QString assessHtml = quesail::renderAssessmentReportHtml(
            portrait, strategy, preChecks, QStringLiteral("RepSrc"), QStringLiteral("RepDst"));
        QVERIFY(assessHtml.contains(QStringLiteral("ledger")));

        const QDir exportDir(qEnvironmentVariable("QUESAIL_TEST_MIGRATION_EXPORT_DIR", dir.path()));
        const QString assessPdfPath = exportDir.filePath(QStringLiteral("assessment.pdf"));
        QString err;
        QVERIFY2(quesail::ui::exportHtmlReportToPdf(assessHtml, assessPdfPath, QStringLiteral("Assessment Report"), &err),
                 qPrintable(err));
        const QFileInfo assessInfo(assessPdfPath);
        QVERIFY(assessInfo.exists());
        QVERIFY(assessInfo.size() > 1000);
        {
            QFile f(assessPdfPath);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QVERIFY(f.read(5) == QByteArray("%PDF-"));
        }

        auto plan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, dstProfile, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);
        const auto report = quesail::runMigrationTask(srcProfile, dstProfile, plan);
        QVERIFY(report.errors.isEmpty());

        const QString migHtml = quesail::renderMigrationReportHtml(report);
        QVERIFY(migHtml.contains(QStringLiteral("ledger")));

        const QString migPdfPath = exportDir.filePath(QStringLiteral("migration_report.pdf"));
        QVERIFY2(quesail::ui::exportHtmlReportToPdf(migHtml, migPdfPath, QStringLiteral("Migration Report"), &err),
                 qPrintable(err));
        const QFileInfo migInfo(migPdfPath);
        QVERIFY(migInfo.exists());
        QVERIFY(migInfo.size() > 1000);
        {
            QFile f(migPdfPath);
            QVERIFY(f.open(QIODevice::ReadOnly));
            QVERIFY(f.read(5) == QByteArray("%PDF-"));
        }

        const QString migDocxPath = exportDir.filePath(QStringLiteral("migration_report.docx"));
        QVERIFY2(quesail::ui::exportHtmlReportToDocx(migHtml, migDocxPath, QStringLiteral("Migration Report"), &err),
                 qPrintable(err));
        {
            QFile f(migDocxPath);
            QVERIFY(f.open(QIODevice::ReadOnly));
            const QByteArray bytes = f.readAll();
            QVERIFY(bytes.size() > 500);
            QVERIFY(bytes.startsWith(QByteArray("PK\x03\x04", 4)));
            QVERIFY(bytes.contains("word/document.xml"));
            QVERIFY(bytes.contains("word/styles.xml"));
            QVERIFY(bytes.contains("word/footer.xml"));
            QVERIFY(bytes.contains("<w:tblHeader/>"));
            QVERIFY(bytes.contains("<w:tblCellMar>"));
            QVERIFY(bytes.contains("<w:cantSplit/>"));
            QVERIFY(!bytes.contains("header1.xml"));
            QVERIFY(!bytes.contains("PowerPlusWaterMarkObject"));
        }

        const QString csvPath = dir.filePath(QStringLiteral("migration_report.csv"));
        QVERIFY2(quesail::exportMigrationReportCsv(report, csvPath, &err), qPrintable(err));
        {
            QFile f(csvPath);
            QVERIFY(f.open(QIODevice::ReadOnly));
            const QString csvText = QString::fromUtf8(f.readAll());
            QVERIFY(!csvText.isEmpty());
            const QStringList lines = csvText.split(QStringLiteral("\r\n"), Qt::SkipEmptyParts);
            QCOMPARE(lines.size(), report.objects.size() + 1);
            QVERIFY(lines.first().contains(QStringLiteral("ObjectKey,Schema,SourceName")));
            QVERIFY(csvText.contains(QStringLiteral("ledger")));
        }
    }

    void desktopDataTransferPaneWidgetSmoke() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("ui-src"), QStringLiteral("UiSource"), dir.filePath(QStringLiteral("ui_src.sqlite")));
        const auto dstProfile = makeSqliteProfile(
            QStringLiteral("ui-dst"), QStringLiteral("UiTarget"), dir.filePath(QStringLiteral("ui_dst.sqlite")));
        {
            auto sDb = quesail::connectDatabase(srcProfile);
            execDef(*sDb, QStringLiteral("CREATE TABLE smoke_items(id INTEGER PRIMARY KEY, title TEXT NOT NULL, amount INTEGER DEFAULT 0)"));
            execSql(*sDb, QStringLiteral("INSERT INTO smoke_items VALUES (1, 'alpha', 10), (2, 'beta', 20)"));
            execDef(*sDb, QStringLiteral("CREATE VIEW v_smoke_items AS SELECT id, title FROM smoke_items"));
        }

        QVector<quesail::ConnectionProfile> profiles = {srcProfile, dstProfile};
        auto authenticate = [&profiles](const QString &id) -> std::optional<quesail::ConnectionProfile> {
            for (const auto &p : profiles) {
                if (p.id == id) {
                    return p;
                }
            }
            return std::nullopt;
        };

        DataTransferPane pane(&profiles, authenticate, dir.path());
        pane.resize(1280, 820);
        pane.show();
        QCoreApplication::processEvents();

        // 0. Pane starts on the Migration Task List view, supports unique titles, create/rename/delete, and opens Task Detail.
        QVERIFY(pane.isShowingTaskList());
        QString createErr;
        const QString createdId1 = pane.createTaskWithTitle(QStringLiteral("Orders Migration Task"), {}, {}, &createErr);
        QVERIFY2(!createdId1.isEmpty(), qPrintable(createErr));
        QVERIFY(!pane.isShowingTaskList());
        pane.showTaskList();
        QVERIFY(pane.isShowingTaskList());

        QString dupErr;
        const QString dupId = pane.createTaskWithTitle(QStringLiteral("orders migration task"), {}, {}, &dupErr);
        QVERIFY(dupId.isEmpty());
        QVERIFY(!dupErr.isEmpty());

        QString renameErr;
        QVERIFY2(pane.renameTaskTitle(createdId1, QStringLiteral("Orders Migration Renamed"), &renameErr),
                 qPrintable(renameErr));
        const QString createdId2 = pane.createTaskWithTitle(QStringLiteral("Second Migration Task"), {}, {}, &createErr);
        QVERIFY2(!createdId2.isEmpty(), qPrintable(createErr));
        QVERIFY(!pane.renameTaskTitle(createdId2, QStringLiteral("Orders Migration Renamed"), &renameErr));
        QVERIFY(!renameErr.isEmpty());
        QVERIFY(pane.deleteTaskById(createdId2));
        pane.openTaskDetailById(createdId1);
        QVERIFY(!pane.isShowingTaskList());

        // 1. pageStack has 5 pages (0..4); skip-assess is removed and steps 1..4 stay locked until portrait + pre-checks pass.
        auto *pageStack = pane.findChild<QStackedWidget *>(QStringLiteral("transferPageStack"));
        QVERIFY(pageStack != nullptr && pageStack->count() == 5 && pane.currentPageIndex() == 0);
        QVERIFY(pane.findChild<QToolButton *>(QStringLiteral("transferSkipAssess")) == nullptr);

        auto *stepGroup = pane.findChild<QButtonGroup *>();
        QVERIFY(stepGroup != nullptr && stepGroup->buttons().size() == 5);
        QVERIFY(stepGroup->button(0)->isEnabled());
        for (int page = 1; page < 5; ++page)
            QVERIFY(!stepGroup->button(page)->isEnabled());

        // 2. transferSourceSchemaSelect (QComboBox) has !isEditable().
        auto *srcSchemaSelect = pane.findChild<QComboBox *>(QStringLiteral("transferSourceSchemaSelect"));
        QVERIFY(srcSchemaSelect != nullptr && !srcSchemaSelect->isEditable());

        // 3. Select fixtures, run mandatory portrait + pre-checks via assessNext, then verify stepper unlocks.
        pane.setSourceSelection(srcProfile.id, QStringLiteral("main"));
        pane.setTargetSelection(dstProfile.id, QStringLiteral("main"));
        QTRY_VERIFY_WITH_TIMEOUT(srcSchemaSelect->count() > 0, 5000);
        auto *assessNextBtn = pane.findChild<QPushButton *>(QStringLiteral("transferAssessNext"));
        QVERIFY(assessNextBtn != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(assessNextBtn->isEnabled(), 5000);
        assessNextBtn->click();
        QTRY_VERIFY_WITH_TIMEOUT(stepGroup->button(1)->isEnabled() && stepGroup->button(2)->isEnabled() && pane.currentPageIndex() == 1, 10000);

        for (int page = 2; page < 5; ++page) {
            stepGroup->button(page)->click();
            QCoreApplication::processEvents();
            QCOMPARE(pane.currentPageIndex(), page);
            QCOMPARE(pageStack->currentIndex(), page);
        }
        stepGroup->button(1)->click();
        QCoreApplication::processEvents();
        QCOMPARE(pane.currentPageIndex(), 1);

        QWidget *page2 = pageStack->widget(1);
        QVERIFY(page2 != nullptr);
        QAbstractButton *planBtn = nullptr;
        for (QAbstractButton *btn : page2->findChildren<QAbstractButton *>()) {
            const QString objName = btn->objectName();
            const QString text = btn->text();
            if (objName.contains(QStringLiteral("plan"), Qt::CaseInsensitive) ||
                text.contains(QStringLiteral("规划")) ||
                text.contains(QStringLiteral("扫描")) ||
                text.contains(QStringLiteral("加载"))) {
                planBtn = btn;
                break;
            }
        }
        if (planBtn) {
            QTRY_VERIFY_WITH_TIMEOUT(planBtn->isEnabled(), 5000);
            planBtn->click();
        }

        QTableView *page2Table = page2->findChild<QTableView *>();
        QVERIFY(page2Table != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(page2Table->model() != nullptr && page2Table->model()->rowCount() >= 2, 10000);

        QPushButton *toPreviewBtn = nullptr;
        for (QPushButton *pb : page2->findChildren<QPushButton *>()) {
            if (pb->text().contains(QStringLiteral("预览")) || pb->text().contains(QStringLiteral("下一步"))) {
                toPreviewBtn = pb;
                break;
            }
        }
        if (toPreviewBtn) {
            QTRY_VERIFY_WITH_TIMEOUT(toPreviewBtn->isEnabled(), 5000);
            toPreviewBtn->click();
            QCoreApplication::processEvents();
        } else {
            pane.setCurrentPageIndex(2);
            QCoreApplication::processEvents();
        }

        auto *srcDdlEditor = pane.findChild<SqlEditor *>(QStringLiteral("transferSourceDdlEditor"));
        auto *dstDdlEditor = pane.findChild<SqlEditor *>(QStringLiteral("transferTargetDdlEditor"));
        QVERIFY(srcDdlEditor != nullptr);
        QVERIFY(dstDdlEditor != nullptr);

        QWidget *page3 = pageStack->widget(2);
        QVERIFY(page3 != nullptr);
        if (srcDdlEditor->toPlainText().trimmed().isEmpty()) {
            for (QTableView *tv : page3->findChildren<QTableView *>()) {
                if (tv->model() && tv->model()->rowCount() > 0) {
                    const QModelIndex firstIdx = tv->model()->index(0, 0);
                    tv->setCurrentIndex(firstIdx);
                    if (tv->selectionModel()) {
                        tv->selectionModel()->select(firstIdx, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
                    }
                    QTest::mouseClick(tv->viewport(), Qt::LeftButton, Qt::NoModifier, tv->visualRect(firstIdx).center());
                    break;
                }
            }
        }

        QTRY_VERIFY_WITH_TIMEOUT(!srcDdlEditor->toPlainText().trimmed().isEmpty(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!dstDdlEditor->toPlainText().trimmed().isEmpty(), 5000);
        QVERIFY(!srcDdlEditor->extraSelections().isEmpty() || !dstDdlEditor->extraSelections().isEmpty());

        // 4. Editing transferTargetDdlEditor marks "已手动编辑" and preserves edit without throwing.
        const QString manualDdl = dstDdlEditor->toPlainText() + QStringLiteral("\n-- manual edit");
        dstDdlEditor->setPlainText(manualDdl);
        QCoreApplication::processEvents();

        auto hasManualBadge = [&]() {
            for (QLabel *lbl : page3->findChildren<QLabel *>()) {
                if (lbl->text().contains(QStringLiteral("已手动编辑"))) {
                    return true;
                }
            }
            return false;
        };
        QTRY_VERIFY_WITH_TIMEOUT(hasManualBadge(), 2000);

        for (QAbstractButton *btn : page3->findChildren<QAbstractButton *>()) {
            if (btn->isEnabled() &&
                (btn->text().contains(QStringLiteral("保存")) ||
                 btn->objectName().contains(QStringLiteral("save"), Qt::CaseInsensitive))) {
                btn->click();
                QCoreApplication::processEvents();
                break;
            }
        }
        QVERIFY(dstDdlEditor->toPlainText().contains(QStringLiteral("-- manual edit")));

        QVERIFY(pane.findChild<QWidget *>(QStringLiteral("transferTaskSelect")) != nullptr);
        QVERIFY(pane.findChild<QWidget *>(QStringLiteral("transferLengthMultiplier")) != nullptr);
        QVERIFY(pane.findChild<QWidget *>(QStringLiteral("transferWorkerThreads")) != nullptr);
        QVERIFY(pane.findChild<QComboBox *>(QStringLiteral("transferIdentifierCasePolicy")) != nullptr);
        QVERIFY(pane.findChild<QCheckBox *>(QStringLiteral("transferCaseSensitiveCheck")) != nullptr);
        QVERIFY(!dstDdlEditor->isReadOnly());
        QVERIFY(srcDdlEditor->isReadOnly());

        // Verify Page 4 progress bars are arranged horizontally, each occupying its own distinct row.
        pane.setCurrentPageIndex(3);
        QCoreApplication::processEvents();
        QWidget *page4 = pageStack->widget(3);
        QVERIFY(page4 != nullptr);
        const QList<QProgressBar *> bars = page4->findChildren<QProgressBar *>();
        QCOMPARE(bars.size(), 8);
        QSet<int> barRowYs;
        for (QProgressBar *bar : bars) {
            QVERIFY(bar->geometry().width() > 0);
            barRowYs.insert(bar->mapTo(page4, QPoint(0, 0)).y());
        }
        QCOMPARE(barRowYs.size(), bars.size());

        // Verify Page 5 pending error queue uses selectable text, highlighted SqlEditors,
        // vertical drag splitter, and Page 5 report provides warning detail & resolve controls.
        pane.setCurrentPageIndex(4);
        QCoreApplication::processEvents();
        QWidget *page5 = pageStack->widget(4);
        QVERIFY(page5 != nullptr);
        auto *pendingRawView = page5->findChild<QPlainTextEdit *>(QStringLiteral("transferPendingRawErrorView"));
        QVERIFY(pendingRawView != nullptr);
        QVERIFY(pendingRawView->isReadOnly());
        QVERIFY(pendingRawView->textInteractionFlags().testFlag(Qt::TextSelectableByMouse));
        QVERIFY(page5->findChild<SqlEditor *>(QStringLiteral("transferPendingFailedSqlEditor")) != nullptr);
        QVERIFY(page5->findChild<SqlEditor *>(QStringLiteral("transferPendingSourceDdlEditor")) != nullptr);
        auto *pendingVSplit = page5->findChild<QSplitter *>(QStringLiteral("transferPendingVerticalSplitter"));
        QVERIFY(pendingVSplit != nullptr);
        QCOMPARE(pendingVSplit->orientation(), Qt::Vertical);
        QVERIFY(page5->findChild<QWidget *>(QStringLiteral("transferReportResolveWarning")) != nullptr);
        QVERIFY(page5->findChild<QPlainTextEdit *>(QStringLiteral("transferReportObjectDetailView")) != nullptr);
    }

    void columnLengthExpansionAndAutoPromotion() {
        // 1. Multipliers 1.5x, 2.0x, 3.0x on VARCHAR(100), VARCHAR2(200), and CHAR(50) with/without widenCharToVarchar.
        quesail::ColumnLengthPolicy p15;
        p15.charLengthMultiplier = 1.5;
        p15.widenCharToVarchar = false;

        quesail::ColumnLengthPolicy p20;
        p20.charLengthMultiplier = 2.0;
        p20.widenCharToVarchar = false;

        quesail::ColumnLengthPolicy p30;
        p30.charLengthMultiplier = 3.0;
        p30.widenCharToVarchar = false;

        QCOMPARE(quesail::applyColumnLengthPolicy(QStringLiteral("VARCHAR(100)"), quesail::DatabaseKind::MySQL, p15),
                 QStringLiteral("VARCHAR(150)"));
        QCOMPARE(quesail::applyColumnLengthPolicy(QStringLiteral("VARCHAR(100)"), quesail::DatabaseKind::MySQL, p20),
                 QStringLiteral("VARCHAR(200)"));
        QCOMPARE(quesail::applyColumnLengthPolicy(QStringLiteral("VARCHAR(100)"), quesail::DatabaseKind::MySQL, p30),
                 QStringLiteral("VARCHAR(300)"));

        QCOMPARE(quesail::applyColumnLengthPolicy(QStringLiteral("VARCHAR2(200)"), quesail::DatabaseKind::Oracle, p15),
                 QStringLiteral("VARCHAR2(300)"));
        QCOMPARE(quesail::applyColumnLengthPolicy(QStringLiteral("VARCHAR2(200)"), quesail::DatabaseKind::Oracle, p20),
                 QStringLiteral("VARCHAR2(400)"));
        QCOMPARE(quesail::applyColumnLengthPolicy(QStringLiteral("VARCHAR2(200)"), quesail::DatabaseKind::Oracle, p30),
                 QStringLiteral("VARCHAR2(600)"));

        QCOMPARE(quesail::applyColumnLengthPolicy(QStringLiteral("CHAR(50)"), quesail::DatabaseKind::MySQL, p15),
                 QStringLiteral("CHAR(75)"));
        QCOMPARE(quesail::applyColumnLengthPolicy(QStringLiteral("CHAR(50)"), quesail::DatabaseKind::MySQL, p20),
                 QStringLiteral("CHAR(100)"));
        QCOMPARE(quesail::applyColumnLengthPolicy(QStringLiteral("CHAR(50)"), quesail::DatabaseKind::MySQL, p30),
                 QStringLiteral("CHAR(150)"));

        quesail::ColumnLengthPolicy p15Widen = p15;
        p15Widen.widenCharToVarchar = true;
        quesail::ColumnLengthPolicy p20Widen = p20;
        p20Widen.widenCharToVarchar = true;
        quesail::ColumnLengthPolicy p30Widen = p30;
        p30Widen.widenCharToVarchar = true;

        QCOMPARE(quesail::applyColumnLengthPolicy(QStringLiteral("CHAR(50)"), quesail::DatabaseKind::PostgreSQL, p15Widen),
                 QStringLiteral("VARCHAR(75)"));
        QCOMPARE(quesail::applyColumnLengthPolicy(QStringLiteral("CHAR(50)"), quesail::DatabaseKind::MySQL, p20Widen),
                 QStringLiteral("VARCHAR(100)"));
        QCOMPARE(quesail::applyColumnLengthPolicy(QStringLiteral("CHAR(50)"), quesail::DatabaseKind::Oracle, p30Widen),
                 QStringLiteral("VARCHAR2(150)"));

        // 2. Over-limit auto-promotion: VARCHAR(3000) at 2.0x -> engine large-text type.
        QCOMPARE(quesail::applyColumnLengthPolicy(QStringLiteral("VARCHAR(3000)"), quesail::DatabaseKind::MySQL, p20),
                 QStringLiteral("LONGTEXT"));
        QCOMPARE(quesail::applyColumnLengthPolicy(QStringLiteral("VARCHAR(3000)"), quesail::DatabaseKind::SQLServer, p20),
                 QStringLiteral("NVARCHAR(MAX)"));
        QCOMPARE(quesail::applyColumnLengthPolicy(QStringLiteral("VARCHAR(3000)"), quesail::DatabaseKind::Oracle, p20),
                 QStringLiteral("CLOB"));
        QCOMPARE(quesail::applyColumnLengthPolicy(QStringLiteral("VARCHAR(3000)"), quesail::DatabaseKind::PostgreSQL, p20),
                 QStringLiteral("TEXT"));

        // 3. Per-column length override: "users.bio" -> 1024.
        quesail::ColumnLengthPolicy overridePolicy = p20;
        overridePolicy.perColumnLengthOverrides.insert(QStringLiteral("users.bio"), 1024);
        QString adjNote;
        const QString bioMapped = quesail::applyColumnLengthPolicy(
            QStringLiteral("VARCHAR(255)"), quesail::DatabaseKind::MySQL, overridePolicy,
            QStringLiteral("users.bio"), &adjNote);
        QCOMPARE(bioMapped, QStringLiteral("VARCHAR(1024)"));
        QVERIFY(!adjNote.isEmpty());

        // 4. reapplyColumnLengthPolicy across MySQL, PostgreSQL, and SQLite plans.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("colpol-src"), QStringLiteral("ColPolSrc"), dir.filePath(QStringLiteral("colpol_src.sqlite")));
        {
            auto sDb = quesail::connectDatabase(srcProfile);
            execDef(*sDb, QStringLiteral(
                "CREATE TABLE users ("
                "id INTEGER PRIMARY KEY, "
                "username VARCHAR(100), "
                "bio VARCHAR(200), "
                "code CHAR(50), "
                "summary VARCHAR(3000))"));
        }

        auto findMappingType = [](const quesail::MigrationObjectPlan &obj, const QString &colName) -> QString {
            for (const auto &cm : obj.tablePlan.columnMappings) {
                if (cm.columnName.compare(colName, Qt::CaseInsensitive) == 0) {
                    return cm.targetType;
                }
            }
            return {};
        };

        quesail::ColumnLengthPolicy planPolicy;
        planPolicy.charLengthMultiplier = 2.0;
        planPolicy.widenCharToVarchar = true;
        planPolicy.promoteOverLimitToText = true;
        planPolicy.perColumnLengthOverrides.insert(QStringLiteral("users.bio"), 1024);

        // MySQL target plan
        quesail::ConnectionProfile mysqlTarget;
        mysqlTarget.id = QStringLiteral("colpol-mysql");
        mysqlTarget.name = QStringLiteral("ColPolMySQL");
        mysqlTarget.driver = quesail::DatabaseKind::MySQL;
        mysqlTarget.database = QStringLiteral("app_db");

        quesail::MigrationTaskPlan mysqlPlan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, mysqlTarget, QStringLiteral("app_db"));
        QCOMPARE(mysqlPlan.objects.size(), 1);
        quesail::reapplyColumnLengthPolicy(mysqlTarget, mysqlPlan, planPolicy);
        const auto &mysqlObj = mysqlPlan.objects.first();
        QCOMPARE(findMappingType(mysqlObj, QStringLiteral("username")), QStringLiteral("VARCHAR(200)"));
        QCOMPARE(findMappingType(mysqlObj, QStringLiteral("bio")), QStringLiteral("VARCHAR(1024)"));
        QCOMPARE(findMappingType(mysqlObj, QStringLiteral("code")), QStringLiteral("VARCHAR(100)"));
        QCOMPARE(findMappingType(mysqlObj, QStringLiteral("summary")), QStringLiteral("LONGTEXT"));
        QVERIFY(mysqlObj.tablePlan.createTableDdl.contains(QStringLiteral("VARCHAR(200)"), Qt::CaseInsensitive));
        QVERIFY(mysqlObj.tablePlan.createTableDdl.contains(QStringLiteral("VARCHAR(1024)"), Qt::CaseInsensitive));
        QVERIFY(mysqlObj.tablePlan.createTableDdl.contains(QStringLiteral("LONGTEXT"), Qt::CaseInsensitive));
        QVERIFY(mysqlObj.convertedDdl.contains(QStringLiteral("VARCHAR(1024)"), Qt::CaseInsensitive));
        QVERIFY(!mysqlObj.conversionNotes.isEmpty());

        // PostgreSQL target plan
        quesail::ConnectionProfile pgTarget;
        pgTarget.id = QStringLiteral("colpol-pg");
        pgTarget.name = QStringLiteral("ColPolPG");
        pgTarget.driver = quesail::DatabaseKind::PostgreSQL;
        pgTarget.database = QStringLiteral("app_db");

        quesail::MigrationTaskPlan pgPlan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, pgTarget, QStringLiteral("public"));
        QCOMPARE(pgPlan.objects.size(), 1);
        quesail::reapplyColumnLengthPolicy(pgTarget, pgPlan, planPolicy);
        const auto &pgObj = pgPlan.objects.first();
        QCOMPARE(findMappingType(pgObj, QStringLiteral("username")), QStringLiteral("VARCHAR(200)"));
        QCOMPARE(findMappingType(pgObj, QStringLiteral("bio")), QStringLiteral("VARCHAR(1024)"));
        QCOMPARE(findMappingType(pgObj, QStringLiteral("code")), QStringLiteral("VARCHAR(100)"));
        QCOMPARE(findMappingType(pgObj, QStringLiteral("summary")), QStringLiteral("TEXT"));
        QVERIFY(pgObj.tablePlan.createTableDdl.contains(QStringLiteral("VARCHAR(200)"), Qt::CaseInsensitive));
        QVERIFY(pgObj.tablePlan.createTableDdl.contains(QStringLiteral("VARCHAR(1024)"), Qt::CaseInsensitive));
        QVERIFY(pgObj.tablePlan.createTableDdl.contains(QStringLiteral("TEXT"), Qt::CaseInsensitive));
        QVERIFY(pgObj.convertedDdl.contains(QStringLiteral("VARCHAR(1024)"), Qt::CaseInsensitive));
        QVERIFY(!pgObj.conversionNotes.isEmpty());

        // SQLite target plan (TEXT affinity preserved cleanly on reapply)
        const auto sqliteTarget = makeSqliteProfile(
            QStringLiteral("colpol-sqlite"), QStringLiteral("ColPolSQLite"), dir.filePath(QStringLiteral("colpol_dst.sqlite")));
        quesail::MigrationTaskPlan sqlitePlan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, sqliteTarget, QStringLiteral("main"));
        QCOMPARE(sqlitePlan.objects.size(), 1);
        quesail::reapplyColumnLengthPolicy(sqliteTarget, sqlitePlan, planPolicy);
        const auto &sqliteObj = sqlitePlan.objects.first();
        QCOMPARE(findMappingType(sqliteObj, QStringLiteral("username")), QStringLiteral("TEXT"));
        QCOMPARE(findMappingType(sqliteObj, QStringLiteral("bio")), QStringLiteral("TEXT"));
        QVERIFY(sqliteObj.tablePlan.createTableDdl.contains(QStringLiteral("CREATE TABLE"), Qt::CaseInsensitive));
        QVERIFY(sqliteObj.convertedDdl.contains(QStringLiteral("CREATE TABLE"), Qt::CaseInsensitive));
    }

    void circularFkDetectionSplitDdlAndPostConstraints() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("cfk-src"), QStringLiteral("CfkSrc"), dir.filePath(QStringLiteral("cfk_src.sqlite")));
        const auto dstProfile = makeSqliteProfile(
            QStringLiteral("cfk-dst"), QStringLiteral("CfkDst"), dir.filePath(QStringLiteral("cfk_dst.sqlite")));

        {
            auto sDb = quesail::connectDatabase(srcProfile);
            execDef(*sDb, QStringLiteral(
                "CREATE TABLE dept ("
                "id INTEGER PRIMARY KEY, "
                "name TEXT NOT NULL, "
                "head_emp_id INTEGER, "
                "FOREIGN KEY (head_emp_id) REFERENCES emp(id))"));
            execDef(*sDb, QStringLiteral(
                "CREATE TABLE emp ("
                "id INTEGER PRIMARY KEY, "
                "full_name TEXT NOT NULL, "
                "dept_id INTEGER, "
                "FOREIGN KEY (dept_id) REFERENCES dept(id))"));
            execSql(*sDb, QStringLiteral("PRAGMA foreign_keys=OFF"));
            execSql(*sDb, QStringLiteral("INSERT INTO dept VALUES (1, 'Engineering', 100), (2, 'Design', 101)"));
            execSql(*sDb, QStringLiteral("INSERT INTO emp VALUES (100, 'Alice', 1), (101, 'Bob', 2)"));
            execSql(*sDb, QStringLiteral("PRAGMA foreign_keys=ON"));
        }

        // 1. Inspect via readTableDefinition and detectCircularForeignKeys.
        quesail::TableDefinition deptDef;
        quesail::TableDefinition empDef;
        {
            auto sDb = quesail::connectDatabase(srcProfile);
            quesail::CatalogNode deptNode;
            deptNode.kind = QStringLiteral("table");
            deptNode.schema = QStringLiteral("main");
            deptNode.object = deptNode.name = QStringLiteral("dept");
            deptDef = quesail::readTableDefinition(*sDb, srcProfile, deptNode, quesail::cancellation(), true);

            quesail::CatalogNode empNode;
            empNode.kind = QStringLiteral("table");
            empNode.schema = QStringLiteral("main");
            empNode.object = empNode.name = QStringLiteral("emp");
            empDef = quesail::readTableDefinition(*sDb, srcProfile, empNode, quesail::cancellation(), true);
        }

        const QVector<quesail::CircularDependencyCycle> cycles =
            quesail::detectCircularForeignKeys({deptDef, empDef});
        QVERIFY(!cycles.isEmpty());
        bool hasDept = false;
        bool hasEmp = false;
        for (const QString &tbl : cycles.first().tables) {
            if (tbl.compare(QStringLiteral("dept"), Qt::CaseInsensitive) == 0)
                hasDept = true;
            if (tbl.compare(QStringLiteral("emp"), Qt::CaseInsensitive) == 0)
                hasEmp = true;
        }
        QVERIFY(hasDept);
        QVERIFY(hasEmp);

        // 2. runMigrationPreChecks emits circular_fk Warning.
        const quesail::SourceDatabasePortrait portrait = quesail::collectSourcePortrait(
            srcProfile, {QStringLiteral("main")}, quesail::DatabaseKind::PostgreSQL);
        QVERIFY(!portrait.circularFkTables.isEmpty());

        const QVector<quesail::PreCheckItem> checks = quesail::runMigrationPreChecks(
            srcProfile, {QStringLiteral("main")}, dstProfile, QStringLiteral("main"), &portrait, true);
        const auto cfkIt = std::find_if(checks.cbegin(), checks.cend(), [](const quesail::PreCheckItem &item) {
            return item.id == QLatin1String("circular_fk");
        });
        QVERIFY(cfkIt != checks.cend());
        QCOMPARE(cfkIt->severity, quesail::PreCheckSeverity::Warning);

        // 3. buildSplitTableDdl for PostgreSQL and MySQL profiles.
        quesail::TableDefinition splitInput = deptDef;
        splitInput.node.kind = QStringLiteral("table");
        splitInput.node.object = splitInput.node.name = QStringLiteral("dept");
        for (auto &c : splitInput.columns) {
            if (c.name == QLatin1String("id")) {
                c.type = QStringLiteral("INTEGER");
                c.primaryKey = 1;
                c.nullable = false;
            } else if (c.name == QLatin1String("name")) {
                c.type = QStringLiteral("VARCHAR(100)");
            } else if (c.name == QLatin1String("head_emp_id")) {
                c.type = QStringLiteral("INTEGER");
            }
        }
        bool foundFk = false;
        for (const auto &obj : splitInput.objects) {
            if (obj.kind == quesail::TableObjectKind::ForeignKey) {
                foundFk = true;
                break;
            }
        }
        if (!foundFk) {
            quesail::TableObject fk;
            fk.kind = quesail::TableObjectKind::ForeignKey;
            fk.name = QStringLiteral("fk_dept_head");
            fk.columns = {QStringLiteral("head_emp_id")};
            fk.referenceTable = QStringLiteral("emp");
            fk.referenceColumns = {QStringLiteral("id")};
            splitInput.objects.push_back(fk);
        }

        quesail::ConnectionProfile pgProfile;
        pgProfile.driver = quesail::DatabaseKind::PostgreSQL;
        pgProfile.database = QStringLiteral("hr");
        quesail::TableDefinition pgDef = splitInput;
        pgDef.node.schema = QStringLiteral("public");
        const quesail::TableSplitDdl pgSplit = quesail::buildSplitTableDdl(pgProfile, pgDef);
        QVERIFY(!pgSplit.baseTableSql.isEmpty());
        QVERIFY(!pgSplit.baseTableSql.contains(QStringLiteral("FOREIGN KEY"), Qt::CaseInsensitive));
        QVERIFY(!pgSplit.primaryKeySql.isEmpty());
        QVERIFY(pgSplit.primaryKeySql.contains(QStringLiteral("ADD CONSTRAINT"), Qt::CaseInsensitive));
        QVERIFY(pgSplit.primaryKeySql.contains(QStringLiteral("PRIMARY KEY"), Qt::CaseInsensitive));
        QVERIFY(!pgSplit.foreignKeySqls.isEmpty());
        QVERIFY(pgSplit.foreignKeySqls.first().contains(QStringLiteral("FOREIGN KEY"), Qt::CaseInsensitive));

        quesail::ConnectionProfile mysqlProfile;
        mysqlProfile.driver = quesail::DatabaseKind::MySQL;
        mysqlProfile.database = QStringLiteral("hr");
        quesail::TableDefinition mysqlDef = splitInput;
        mysqlDef.node.database = QStringLiteral("hr");
        mysqlDef.node.schema.clear();
        const quesail::TableSplitDdl mysqlSplit = quesail::buildSplitTableDdl(mysqlProfile, mysqlDef);
        QVERIFY(!mysqlSplit.baseTableSql.isEmpty());
        QVERIFY(!mysqlSplit.baseTableSql.contains(QStringLiteral("FOREIGN KEY"), Qt::CaseInsensitive));
        QVERIFY(!mysqlSplit.primaryKeySql.isEmpty());
        QVERIFY(mysqlSplit.primaryKeySql.contains(QStringLiteral("ADD CONSTRAINT"), Qt::CaseInsensitive));
        QVERIFY(mysqlSplit.primaryKeySql.contains(QStringLiteral("PRIMARY KEY"), Qt::CaseInsensitive));
        QVERIFY(!mysqlSplit.foreignKeySqls.isEmpty());
        QVERIFY(mysqlSplit.foreignKeySqls.first().contains(QStringLiteral("FOREIGN KEY"), Qt::CaseInsensitive));

        // 4. Full runMigrationTask across SQLite fixtures with circular-FK tables and data.
        quesail::MigrationTaskPlan plan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, dstProfile, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);
        quesail::MigrationExecutionOptions opts;
        opts.splitTableConstraints = true;

        const auto report = quesail::runMigrationTask(srcProfile, dstProfile, plan, opts);
        QVERIFY2(report.errors.isEmpty(),
                 qPrintable(report.errors.isEmpty() ? QString() : report.errors.first().rawMessage));
        QCOMPARE(report.totalMigratedRows, qint64(4));
        QCOMPARE(report.verification.rowCounts.size(), 2);
        for (const auto &rc : report.verification.rowCounts) {
            QVERIFY(rc.matched);
        }
        {
            auto dDb = quesail::connectDatabase(dstProfile);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM dept")).toInt(), 2);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM emp")).toInt(), 2);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT name FROM dept WHERE id = 1")).toString(),
                     QStringLiteral("Engineering"));
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT full_name FROM emp WHERE id = 101")).toString(),
                     QStringLiteral("Bob"));
        }
    }

    void targetPortraitIndexOverheadAndMultiThreadWorkers() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("mt-src"), QStringLiteral("MtSrc"), dir.filePath(QStringLiteral("mt_src.sqlite")));
        const auto dstProfile = makeSqliteProfile(
            QStringLiteral("mt-dst"), QStringLiteral("MtDst"), dir.filePath(QStringLiteral("mt_dst.sqlite")));

        {
            auto sDb = quesail::connectDatabase(srcProfile);
            execDef(*sDb, QStringLiteral("CREATE TABLE tbl_alpha (id INTEGER PRIMARY KEY, title TEXT)"));
            execDef(*sDb, QStringLiteral(
                "CREATE TABLE tbl_beta (id INTEGER PRIMARY KEY, alpha_id INTEGER, label TEXT, "
                "FOREIGN KEY (alpha_id) REFERENCES tbl_alpha(id))"));
            execDef(*sDb, QStringLiteral("CREATE TABLE tbl_gamma (id INTEGER PRIMARY KEY, payload TEXT)"));
            execDef(*sDb, QStringLiteral("CREATE TABLE tbl_delta (id INTEGER PRIMARY KEY, code TEXT)"));

            execSql(*sDb, QStringLiteral(
                "WITH RECURSIVE seq(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM seq WHERE x < 10) "
                "INSERT INTO tbl_alpha SELECT x, 'alpha_' || x FROM seq"));
            execSql(*sDb, QStringLiteral(
                "WITH RECURSIVE seq(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM seq WHERE x < 35) "
                "INSERT INTO tbl_beta SELECT x, ((x - 1) % 10) + 1, 'beta_' || x FROM seq"));
            execSql(*sDb, QStringLiteral(
                "WITH RECURSIVE seq(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM seq WHERE x < 80) "
                "INSERT INTO tbl_gamma SELECT x, 'gamma_payload_' || x FROM seq"));
            execSql(*sDb, QStringLiteral(
                "WITH RECURSIVE seq(x) AS (VALUES(1) UNION ALL SELECT x+1 FROM seq WHERE x < 20) "
                "INSERT INTO tbl_delta SELECT x, 'delta_' || x FROM seq"));
        }

        // 1. Target portrait 1.3x index overhead factor.
        const quesail::SourceDatabasePortrait srcPortrait = quesail::collectSourcePortrait(
            srcProfile, {QStringLiteral("main")}, quesail::DatabaseKind::SQLite);
        const quesail::TargetDatabasePortrait dstPortrait = quesail::collectTargetPortrait(
            dstProfile, QStringLiteral("main"), &srcPortrait, 1.3);

        QVERIFY(qFuzzyCompare(dstPortrait.indexOverheadFactor, 1.3));
        QCOMPARE(dstPortrait.sourceEstimatedBytes, srcPortrait.totalEstimatedBytes);
        QCOMPARE(dstPortrait.estimatedRequiredBytes,
                 qRound64(static_cast<double>(srcPortrait.totalEstimatedBytes) * 1.3));
        QVERIFY(dstPortrait.spaceStatus == QStringLiteral("充足") ||
                dstPortrait.spaceStatus == QStringLiteral("警告") ||
                dstPortrait.spaceStatus == QStringLiteral("不足"));

        // 2. Multi-threaded workers (workerThreads = 4) across 4 populated tables.
        quesail::MigrationTaskPlan plan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, dstProfile, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);

        quesail::MigrationExecutionOptions opts;
        opts.workerThreads = 4;
        opts.batchSize = 15;

        const auto report = quesail::runMigrationTask(srcProfile, dstProfile, plan, opts);
        QVERIFY2(report.errors.isEmpty(),
                 qPrintable(report.errors.isEmpty() ? QString() : report.errors.first().rawMessage));
        QCOMPARE(report.totalMigratedRows, qint64(10 + 35 + 80 + 20));
        QVERIFY(!report.stepElapsedMs.isEmpty());
        QVERIFY(report.stepElapsedMs.contains(QStringLiteral("S4")));
        QVERIFY(report.stepElapsedMs.contains(QStringLiteral("S5")));
        QVERIFY(report.stepElapsedMs.contains(QStringLiteral("S6")));
        QVERIFY(report.stepElapsedMs.contains(QStringLiteral("S7")));
        QVERIFY(!report.verification.foreignKeyChecks.isEmpty());
        QCOMPARE(report.verification.rowCounts.size(), 4);
        for (const auto &rc : report.verification.rowCounts) {
            QVERIFY(rc.matched);
        }

        // 3. Corrupt/delete rows in tbl_beta and call remigrateSingleTable for tbl_beta only.
        {
            auto dDb = quesail::connectDatabase(dstProfile);
            execSql(*dDb, QStringLiteral("DELETE FROM tbl_beta WHERE id = 1"));
            execSql(*dDb, QStringLiteral("UPDATE tbl_beta SET label = 'corrupted' WHERE id = 2"));
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM tbl_beta")).toInt(), 34);
        }

        QString betaKey;
        for (const auto &obj : plan.objects) {
            if (obj.kind == quesail::MigrationObjectKind::Table && obj.name == QLatin1String("tbl_beta")) {
                betaKey = obj.objectKey;
                break;
            }
        }
        QVERIFY(!betaKey.isEmpty());

        const auto remigReport = quesail::remigrateSingleTable(srcProfile, dstProfile, plan, betaKey, opts);
        QVERIFY2(remigReport.errors.isEmpty(),
                 qPrintable(remigReport.errors.isEmpty() ? QString() : remigReport.errors.first().rawMessage));
        {
            auto dDb = quesail::connectDatabase(dstProfile);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM tbl_beta")).toInt(), 35);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT label FROM tbl_beta WHERE id = 1")).toString(),
                     QStringLiteral("beta_1"));
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT label FROM tbl_beta WHERE id = 2")).toString(),
                     QStringLiteral("beta_2"));
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM tbl_alpha")).toInt(), 10);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM tbl_gamma")).toInt(), 80);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM tbl_delta")).toInt(), 20);
        }
    }

    void taskLifecyclePersistenceArchivingLogsAndWebhookPayload() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString taskDir = dir.filePath(QStringLiteral("tasks"));

        quesail::MigrationTaskRecord rec;
        rec.taskId = QStringLiteral("task-v3-001");
        rec.title = QStringLiteral("Orders Production Migration");
        rec.sourceProfileId = QStringLiteral("src-prod");
        rec.targetProfileId = QStringLiteral("dst-prod");
        rec.sourceName = QStringLiteral("OracleProd");
        rec.targetName = QStringLiteral("PgTarget");
        rec.sourceSchemas = {QStringLiteral("APP")};
        rec.targetSchema = QStringLiteral("public");
        rec.sourceDriver = quesail::DatabaseKind::Oracle;
        rec.targetDriver = quesail::DatabaseKind::PostgreSQL;
        rec.status = quesail::MigrationTaskStatus::CompletedWithErrors;
        rec.createdAt = QStringLiteral("2026-12-12T01:00:00Z");
        rec.updatedAt = QStringLiteral("2026-12-12T01:10:00Z");
        rec.steps = quesail::defaultMigrationTaskSteps();
        QCOMPARE(rec.steps.size(), 8);
        QCOMPARE(rec.steps.first().id, QStringLiteral("S1"));
        QCOMPARE(rec.steps.last().id, QStringLiteral("S8"));

        rec.lengthPolicy.charLengthMultiplier = 2.0;
        rec.lengthPolicy.widenCharToVarchar = true;
        rec.lengthPolicy.perColumnLengthOverrides.insert(QStringLiteral("orders.memo"), 2048);

        rec.options.workerThreads = 4;
        rec.options.indexOverheadFactor = 1.3;
        rec.options.lengthPolicy = rec.lengthPolicy;
        rec.options.notifyWebhookUrl = QStringLiteral("https://hooks.example.test/quesail");
        rec.options.notifyOnComplete = true;

        rec.report.taskId = rec.taskId;
        rec.report.sourceName = rec.sourceName;
        rec.report.targetName = rec.targetName;
        rec.report.totalMigratedRows = 12345;
        rec.report.totalFailedRows = 2;
        rec.report.elapsedMs = 4567;

        rec.logs.push_back({QStringLiteral("2026-12-12T01:01:00Z"), QStringLiteral("S1"), QStringLiteral("INFO"),
                            QStringLiteral("APP"), QStringLiteral("Collected source portrait")});
        rec.logs.push_back({QStringLiteral("2026-12-12T01:05:00Z"), QStringLiteral("S4"), QStringLiteral("WARN"),
                            QStringLiteral("orders"), QStringLiteral("Expanded VARCHAR column")});
        rec.logs.push_back({QStringLiteral("2026-12-12T01:08:00Z"), QStringLiteral("S5"), QStringLiteral("ERROR"),
                            QStringLiteral("orders"), QStringLiteral("Duplicate key on batch 3")});
        rec.logs.push_back({QStringLiteral("2026-12-12T01:09:00Z"), QStringLiteral("S5"), QStringLiteral("INFO"),
                            QStringLiteral("users"), QStringLiteral("Copied 500 rows")});

        QString err;
        QVERIFY2(quesail::saveMigrationTask(taskDir, rec, &err), qPrintable(err));

        // Verify saved JSON file never persists sensitive credential fields.
        const QString savedFile = QDir(taskDir).filePath(rec.taskId + QStringLiteral(".json"));
        QVERIFY(QFileInfo::exists(savedFile));
        {
            QFile f(savedFile);
            QVERIFY(f.open(QIODevice::ReadOnly));
            const QString rawJson = QString::fromUtf8(f.readAll());
            QVERIFY(!rawJson.contains(QStringLiteral("password"), Qt::CaseInsensitive));
            QVERIFY(!rawJson.contains(QStringLiteral("token"), Qt::CaseInsensitive));
            QVERIFY(!rawJson.contains(QStringLiteral("secret"), Qt::CaseInsensitive));
        }

        // Reload and verify fields.
        quesail::MigrationTaskRecord loaded;
        QVERIFY(quesail::loadMigrationTask(taskDir, rec.taskId, loaded));
        QCOMPARE(loaded.taskId, rec.taskId);
        QCOMPARE(loaded.title, rec.title);
        QCOMPARE(loaded.status, quesail::MigrationTaskStatus::CompletedWithErrors);
        QCOMPARE(loaded.steps.size(), 8);
        QCOMPARE(loaded.logs.size(), 4);
        QCOMPARE(loaded.report.totalMigratedRows, qint64(12345));
        QCOMPARE(loaded.report.totalFailedRows, qint64(2));
        QVERIFY(qFuzzyCompare(loaded.lengthPolicy.charLengthMultiplier, 2.0));
        QCOMPARE(loaded.lengthPolicy.perColumnLengthOverrides.value(QStringLiteral("orders.memo")), 2048);

        // Save a second task and verify listMigrationTasks.
        quesail::MigrationTaskRecord rec2 = rec;
        rec2.taskId = QStringLiteral("task-v3-002");
        rec2.title = QStringLiteral("Secondary Task");
        rec2.updatedAt = QStringLiteral("2026-12-12T02:00:00Z");
        QVERIFY(quesail::saveMigrationTask(taskDir, rec2, &err));

        const QVector<quesail::MigrationTaskRecord> listed = quesail::listMigrationTasks(taskDir);
        QCOMPARE(listed.size(), 2);
        QCOMPARE(listed.first().taskId, QStringLiteral("task-v3-002"));

        // Archive first task and verify Archived status and non-empty archivedAt.
        QVERIFY2(quesail::archiveMigrationTask(taskDir, rec.taskId, &err), qPrintable(err));
        quesail::MigrationTaskRecord archived;
        QVERIFY(quesail::loadMigrationTask(taskDir, rec.taskId, archived));
        QCOMPARE(archived.status, quesail::MigrationTaskStatus::Archived);
        QVERIFY(!archived.archivedAt.isEmpty());

        // Test filterMigrationLogs.
        const auto s5Logs = quesail::filterMigrationLogs(loaded.logs, QStringLiteral("S5"), QStringLiteral("ALL"), {});
        QCOMPARE(s5Logs.size(), 2);
        const auto errLogs = quesail::filterMigrationLogs(loaded.logs, QStringLiteral("ALL"), QStringLiteral("ERROR"), {});
        QCOMPARE(errLogs.size(), 1);
        QCOMPARE(errLogs.first().objectName, QStringLiteral("orders"));
        const auto orderLogs = quesail::filterMigrationLogs(loaded.logs, {}, {}, QStringLiteral("orders"));
        QCOMPARE(orderLogs.size(), 2);
        const auto allLogs = quesail::filterMigrationLogs(loaded.logs, QStringLiteral("ALL"), QStringLiteral("ALL"), {});
        QCOMPARE(allLogs.size(), 4);

        // Test buildMigrationNotificationPayload.
        const QJsonObject payload = quesail::buildMigrationNotificationPayload(archived, QStringLiteral("complete"));
        QCOMPARE(payload.value(QStringLiteral("event")).toString(), QStringLiteral("complete"));
        QCOMPARE(payload.value(QStringLiteral("taskId")).toString(), archived.taskId);
        QCOMPARE(payload.value(QStringLiteral("title")).toString(), archived.title);
        QCOMPARE(payload.value(QStringLiteral("status")).toString(), QStringLiteral("archived"));
        QCOMPARE(payload.value(QStringLiteral("sourceName")).toString(), archived.sourceName);
        QCOMPARE(payload.value(QStringLiteral("targetName")).toString(), archived.targetName);
        QCOMPARE(payload.value(QStringLiteral("totalMigratedRows")).toVariant().toLongLong(), qint64(12345));
        QCOMPARE(payload.value(QStringLiteral("totalFailedRows")).toVariant().toLongLong(), qint64(2));
        QVERIFY(!payload.value(QStringLiteral("timestamp")).toString().isEmpty());

        const QString payloadText = QString::fromUtf8(QJsonDocument(payload).toJson(QJsonDocument::Compact));
        QVERIFY(!payloadText.contains(QStringLiteral("password"), Qt::CaseInsensitive));
        QVERIFY(!payloadText.contains(QStringLiteral("token"), Qt::CaseInsensitive));
        QVERIFY(!payloadText.contains(QStringLiteral("secret"), Qt::CaseInsensitive));
    }

    void identifierCaseFoldingAndCaseSensitivity() {
        // 1. transformIdentifierCase across TargetDefault, LowerCase, UpperCase, and Preserve.
        const QString mixedIdent = QStringLiteral("User_Accounts");
        QCOMPARE(quesail::transformIdentifierCase(mixedIdent, quesail::IdentifierCasePolicy::TargetDefault,
                                                  quesail::DatabaseKind::PostgreSQL),
                 QStringLiteral("user_accounts"));
        QCOMPARE(quesail::transformIdentifierCase(mixedIdent, quesail::IdentifierCasePolicy::TargetDefault,
                                                  quesail::DatabaseKind::Oracle),
                 QStringLiteral("USER_ACCOUNTS"));
        QCOMPARE(quesail::transformIdentifierCase(mixedIdent, quesail::IdentifierCasePolicy::TargetDefault,
                                                  quesail::DatabaseKind::Dameng),
                 QStringLiteral("USER_ACCOUNTS"));
        QCOMPARE(quesail::transformIdentifierCase(mixedIdent, quesail::IdentifierCasePolicy::TargetDefault,
                                                  quesail::DatabaseKind::MySQL),
                 QStringLiteral("User_Accounts"));
        QCOMPARE(quesail::transformIdentifierCase(mixedIdent, quesail::IdentifierCasePolicy::TargetDefault,
                                                  quesail::DatabaseKind::SQLite),
                 QStringLiteral("User_Accounts"));

        QCOMPARE(quesail::transformIdentifierCase(mixedIdent, quesail::IdentifierCasePolicy::LowerCase,
                                                  quesail::DatabaseKind::Oracle),
                 QStringLiteral("user_accounts"));
        QCOMPARE(quesail::transformIdentifierCase(mixedIdent, quesail::IdentifierCasePolicy::LowerCase,
                                                  quesail::DatabaseKind::MySQL),
                 QStringLiteral("user_accounts"));

        QCOMPARE(quesail::transformIdentifierCase(mixedIdent, quesail::IdentifierCasePolicy::UpperCase,
                                                  quesail::DatabaseKind::PostgreSQL),
                 QStringLiteral("USER_ACCOUNTS"));
        QCOMPARE(quesail::transformIdentifierCase(mixedIdent, quesail::IdentifierCasePolicy::UpperCase,
                                                  quesail::DatabaseKind::SQLite),
                 QStringLiteral("USER_ACCOUNTS"));

        QCOMPARE(quesail::transformIdentifierCase(mixedIdent, quesail::IdentifierCasePolicy::Preserve,
                                                  quesail::DatabaseKind::PostgreSQL),
                 QStringLiteral("User_Accounts"));
        QCOMPARE(quesail::transformIdentifierCase(mixedIdent, quesail::IdentifierCasePolicy::Preserve,
                                                  quesail::DatabaseKind::Oracle),
                 QStringLiteral("User_Accounts"));

        // 2. End-to-end LowerCase migration on SQLite USER_ACCOUNTS(USER_ID, FULL_NAME) -> user_accounts(user_id, full_name).
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("case-src"), QStringLiteral("CaseSrc"), dir.filePath(QStringLiteral("case_src.sqlite")));
        const auto dstProfile = makeSqliteProfile(
            QStringLiteral("case-dst"), QStringLiteral("CaseDst"), dir.filePath(QStringLiteral("case_dst.sqlite")));
        {
            auto sDb = quesail::connectDatabase(srcProfile);
            execDef(*sDb, QStringLiteral("CREATE TABLE USER_ACCOUNTS (USER_ID INTEGER PRIMARY KEY, FULL_NAME TEXT)"));
            execSql(*sDb, QStringLiteral("INSERT INTO USER_ACCOUNTS VALUES (1, 'Alice'), (2, 'Bob')"));
        }

        quesail::MigrationTaskPlan plan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, dstProfile, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);
        plan.identifierCasePolicy = quesail::IdentifierCasePolicy::LowerCase;
        plan.caseSensitiveMatching = false;
        quesail::applyIdentifierCaseAndSchemaPolicy(
            srcProfile, dstProfile, plan, quesail::IdentifierCasePolicy::LowerCase, false);

        QVERIFY(!plan.objects.isEmpty());
        QCOMPARE(plan.objects.first().targetName, QStringLiteral("user_accounts"));

        quesail::MigrationExecutionOptions opts;
        opts.identifierCasePolicy = quesail::IdentifierCasePolicy::LowerCase;
        opts.caseSensitiveMatching = false;
        const auto report = quesail::runMigrationTask(srcProfile, dstProfile, plan, opts);
        QVERIFY2(report.errors.isEmpty(),
                 qPrintable(report.errors.isEmpty() ? QString() : report.errors.first().rawMessage));
        QCOMPARE(report.totalMigratedRows, qint64(2));

        {
            auto dDb = quesail::connectDatabase(dstProfile);
            QVERIFY(sqliteObjectExists(*dDb, QStringLiteral("table"), QStringLiteral("user_accounts")));
            QVERIFY(!sqliteObjectExists(*dDb, QStringLiteral("table"), QStringLiteral("USER_ACCOUNTS")));

            const quesail::QueryResult infoRes = dDb->execute(
                QStringLiteral("PRAGMA table_info('user_accounts')"), {16, 4096, 256}, quesail::cancellation());
            QVERIFY(infoRes.error.isEmpty());
            QCOMPARE(infoRes.rows.size(), 2);
            QCOMPARE(infoRes.rows[0][1].toString(), QStringLiteral("user_id"));
            QCOMPARE(infoRes.rows[1][1].toString(), QStringLiteral("full_name"));

            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM \"user_accounts\"")).toInt(), 2);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT \"full_name\" FROM \"user_accounts\" WHERE \"user_id\" = 1")).toString(),
                     QStringLiteral("Alice"));
            QCOMPARE(scalarQuery(*dDb, QStringLiteral("SELECT \"full_name\" FROM \"user_accounts\" WHERE \"user_id\" = 2")).toString(),
                     QStringLiteral("Bob"));
        }

        // 3. case_collision warning detection in runMigrationPreChecks when two tables differ only by case.
        const auto emptyDst = makeSqliteProfile(
            QStringLiteral("case-empty-dst"), QStringLiteral("CaseEmptyDst"), dir.filePath(QStringLiteral("case_empty_dst.sqlite")));
        quesail::SourceDatabasePortrait portrait = quesail::collectSourcePortrait(
            srcProfile, {QStringLiteral("main")}, quesail::DatabaseKind::PostgreSQL);
        quesail::SourceTablePortrait lowerCollision;
        lowerCollision.schema = QStringLiteral("main");
        lowerCollision.name = QStringLiteral("user_accounts");
        lowerCollision.rowCount = 1;
        lowerCollision.hasPrimaryKey = true;
        portrait.topLargestTables.push_back(lowerCollision);

        const QVector<quesail::PreCheckItem> checks = quesail::runMigrationPreChecks(
            srcProfile, {QStringLiteral("main")}, emptyDst, QStringLiteral("main"),
            &portrait, true, quesail::cancellation(), 1.3, false);
        const auto caseIt = std::find_if(checks.cbegin(), checks.cend(), [](const quesail::PreCheckItem &item) {
            return item.id == QStringLiteral("case_collision");
        });
        QVERIFY(caseIt != checks.cend());
        QCOMPARE(caseIt->severity, quesail::PreCheckSeverity::Warning);
    }

    void sourceToDifferentTargetSchemaRewriting() {
        const QStringList srcQuals = {QStringLiteral("src_app")};
        const QString dstQual = QStringLiteral("dst_analytics");

        // 1. Cross-dialect rewriting across MySQL, PostgreSQL, Oracle/Dameng, SQLServer, and SQLite "main".
        const QString sampleDdl = QStringLiteral(
            "CREATE TABLE `src_app`.`users` (\n"
            "  id INT PRIMARY KEY,\n"
            "  dept_id INT REFERENCES src_app.dept(id),\n"
            "  note VARCHAR(64) DEFAULT 'src_app.keep_literal'\n"
            ");\n"
            "CREATE VIEW src_app.orders AS SELECT * FROM \"SRC_APP\".\"ITEMS\" "
            "UNION ALL SELECT * FROM [src_app].[logs];");

        for (quesail::DatabaseKind targetKind : {quesail::DatabaseKind::MySQL,
                                                quesail::DatabaseKind::PostgreSQL,
                                                quesail::DatabaseKind::Oracle,
                                                quesail::DatabaseKind::Dameng,
                                                quesail::DatabaseKind::SQLServer}) {
            const QString rewritten = quesail::rewriteSchemaAndDatabaseReferences(
                sampleDdl, srcQuals, dstQual, quesail::DatabaseKind::MySQL, targetKind, false);
            QVERIFY2(rewritten.contains(dstQual, Qt::CaseInsensitive), qPrintable(rewritten));
            QVERIFY2(rewritten.contains(QStringLiteral("'src_app.keep_literal'")), qPrintable(rewritten));
            QVERIFY2(!rewritten.contains(QStringLiteral("src_app.orders"), Qt::CaseInsensitive), qPrintable(rewritten));
            QVERIFY2(!rewritten.contains(QStringLiteral("src_app.dept"), Qt::CaseInsensitive), qPrintable(rewritten));
            QVERIFY2(!rewritten.contains(QStringLiteral("`src_app`"), Qt::CaseInsensitive), qPrintable(rewritten));
            QVERIFY2(!rewritten.contains(QStringLiteral("\"SRC_APP\""), Qt::CaseInsensitive), qPrintable(rewritten));
            QVERIFY2(!rewritten.contains(QStringLiteral("[src_app]"), Qt::CaseInsensitive), qPrintable(rewritten));
        }

        const QString sqliteRewritten = quesail::rewriteSchemaAndDatabaseReferences(
            sampleDdl, srcQuals, QStringLiteral("main"),
            quesail::DatabaseKind::PostgreSQL, quesail::DatabaseKind::SQLite, false);
        QVERIFY2(sqliteRewritten.contains(QStringLiteral("'src_app.keep_literal'")), qPrintable(sqliteRewritten));
        QVERIFY2(!sqliteRewritten.contains(QStringLiteral("src_app.orders"), Qt::CaseInsensitive), qPrintable(sqliteRewritten));
        QVERIFY2(!sqliteRewritten.contains(QStringLiteral("src_app.dept"), Qt::CaseInsensitive), qPrintable(sqliteRewritten));
        QVERIFY2(!sqliteRewritten.contains(QStringLiteral("`src_app`"), Qt::CaseInsensitive), qPrintable(sqliteRewritten));
        QVERIFY2(!sqliteRewritten.contains(QStringLiteral("\"SRC_APP\""), Qt::CaseInsensitive), qPrintable(sqliteRewritten));
        QVERIFY2(!sqliteRewritten.contains(QStringLiteral("[src_app]"), Qt::CaseInsensitive), qPrintable(sqliteRewritten));

        // 2. planMigrationTask + applyIdentifierCaseAndSchemaPolicy + buildSplitTableDdl with legacy_db -> modern_db.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("schema-src"), QStringLiteral("SchemaSrc"), dir.filePath(QStringLiteral("schema_src.sqlite")));
        {
            auto sDb = quesail::connectDatabase(srcProfile);
            execDef(*sDb, QStringLiteral("CREATE TABLE dept (id INTEGER PRIMARY KEY, name TEXT)"));
            execDef(*sDb, QStringLiteral("CREATE TABLE orders (id INTEGER PRIMARY KEY, dept_id INTEGER REFERENCES dept(id))"));
            execDef(*sDb, QStringLiteral("CREATE VIEW v_orders AS SELECT id, dept_id FROM main.orders"));
        }

        quesail::ConnectionProfile pgTarget;
        pgTarget.id = QStringLiteral("pg-modern");
        pgTarget.name = QStringLiteral("PgModern");
        pgTarget.driver = quesail::DatabaseKind::PostgreSQL;
        pgTarget.database = QStringLiteral("analytics_db");

        quesail::MigrationTaskPlan plan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, pgTarget, QStringLiteral("modern_db"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);

        // Simulate sourceSchema = "legacy_db" -> targetSchema = "modern_db" rewriting across planned objects.
        quesail::ConnectionProfile legacySource = srcProfile;
        legacySource.driver = quesail::DatabaseKind::PostgreSQL;
        legacySource.database = QStringLiteral("legacy_db");
        plan.sourceSchemas = {QStringLiteral("legacy_db")};
        plan.targetSchema = QStringLiteral("modern_db");
        for (auto &obj : plan.objects) {
            obj.schema = QStringLiteral("legacy_db");
            obj.convertedDdl.replace(QStringLiteral("main."), QStringLiteral("legacy_db."));
            obj.convertedDdl.replace(QStringLiteral("\"main\"."), QStringLiteral("\"legacy_db\"."));
            obj.splitDdl.baseTableSql.replace(QStringLiteral("main."), QStringLiteral("legacy_db."));
            for (QString &fkSql : obj.splitDdl.foreignKeySqls) {
                fkSql.replace(QStringLiteral("main."), QStringLiteral("legacy_db."));
                fkSql.replace(QStringLiteral("\"main\"."), QStringLiteral("\"legacy_db\"."));
            }
            for (auto &tObj : obj.tablePlan.targetDefinition.objects) {
                if (tObj.kind == quesail::TableObjectKind::ForeignKey) {
                    tObj.referenceSchema = QStringLiteral("legacy_db");
                }
            }
        }
        quesail::applyIdentifierCaseAndSchemaPolicy(
            legacySource, pgTarget, plan, quesail::IdentifierCasePolicy::TargetDefault, false);

        bool verifiedOrdersFk = false;
        for (const auto &obj : plan.objects) {
            QVERIFY2(!obj.convertedDdl.contains(QStringLiteral("legacy_db"), Qt::CaseInsensitive),
                     qPrintable(obj.convertedDdl));
            QVERIFY2(obj.convertedDdl.contains(QStringLiteral("modern_db"), Qt::CaseInsensitive),
                     qPrintable(obj.convertedDdl));
            if (obj.kind == quesail::MigrationObjectKind::Table && obj.name == QStringLiteral("orders")) {
                QVERIFY2(!obj.splitDdl.baseTableSql.contains(QStringLiteral("legacy_db"), Qt::CaseInsensitive),
                         qPrintable(obj.splitDdl.baseTableSql));
                QVERIFY2(obj.splitDdl.baseTableSql.contains(QStringLiteral("modern_db"), Qt::CaseInsensitive),
                         qPrintable(obj.splitDdl.baseTableSql));
                QVERIFY(!obj.splitDdl.foreignKeySqls.isEmpty());
                for (const QString &fkSql : obj.splitDdl.foreignKeySqls) {
                    QVERIFY2(!fkSql.contains(QStringLiteral("legacy_db"), Qt::CaseInsensitive), qPrintable(fkSql));
                    QVERIFY2(fkSql.contains(QStringLiteral("modern_db"), Qt::CaseInsensitive), qPrintable(fkSql));
                }
                verifiedOrdersFk = true;
            }
        }
        QVERIFY(verifiedOrdersFk);

        // 3. Direct buildSplitTableDdl check targeting modern_db.
        quesail::TableDefinition splitDef;
        splitDef.node.kind = QStringLiteral("table");
        splitDef.node.database = pgTarget.database;
        splitDef.node.schema = QStringLiteral("modern_db");
        splitDef.node.object = splitDef.node.name = QStringLiteral("orders");

        quesail::TableColumn idCol;
        idCol.name = QStringLiteral("id");
        idCol.type = QStringLiteral("INTEGER");
        idCol.primaryKey = 1;
        idCol.nullable = false;
        quesail::TableColumn deptCol;
        deptCol.name = QStringLiteral("dept_id");
        deptCol.type = QStringLiteral("INTEGER");
        splitDef.columns = {idCol, deptCol};

        quesail::TableObject fkObj;
        fkObj.kind = quesail::TableObjectKind::ForeignKey;
        fkObj.name = QStringLiteral("fk_orders_dept");
        fkObj.columns = {QStringLiteral("dept_id")};
        fkObj.referenceSchema = QStringLiteral("modern_db");
        fkObj.referenceTable = QStringLiteral("dept");
        fkObj.referenceColumns = {QStringLiteral("id")};
        splitDef.objects = {fkObj};

        const quesail::TableSplitDdl split = quesail::buildSplitTableDdl(pgTarget, splitDef);
        QVERIFY(split.baseTableSql.contains(QStringLiteral("modern_db"), Qt::CaseInsensitive));
        QVERIFY(!split.baseTableSql.contains(QStringLiteral("legacy_db"), Qt::CaseInsensitive));
        QVERIFY(split.primaryKeySql.contains(QStringLiteral("modern_db"), Qt::CaseInsensitive));
        QVERIFY(!split.foreignKeySqls.isEmpty());
        QVERIFY(split.foreignKeySqls.first().contains(QStringLiteral("REFERENCES"), Qt::CaseInsensitive));
        QVERIFY(split.foreignKeySqls.first().contains(QStringLiteral("modern_db"), Qt::CaseInsensitive));
        QVERIFY(!split.foreignKeySqls.first().contains(QStringLiteral("legacy_db"), Qt::CaseInsensitive));
    }

    void liveAllObjectProgressUpdatesAndDefaultResultTab() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("live-src"), QStringLiteral("LiveSrc"), dir.filePath(QStringLiteral("live_src.sqlite")));
        const auto dstProfile = makeSqliteProfile(
            QStringLiteral("live-dst"), QStringLiteral("LiveDst"), dir.filePath(QStringLiteral("live_dst.sqlite")));
        {
            auto sDb = quesail::connectDatabase(srcProfile);
            execDef(*sDb, QStringLiteral("CREATE TABLE t_alpha (id INTEGER PRIMARY KEY, val TEXT)"));
            execDef(*sDb, QStringLiteral("CREATE TABLE t_beta (id INTEGER PRIMARY KEY, score INTEGER)"));
            execDef(*sDb, QStringLiteral("CREATE VIEW v_broken AS SELECT id, val FROM t_alpha"));
            execSql(*sDb, QStringLiteral("INSERT INTO t_alpha VALUES (1, 'a1'), (2, 'a2')"));
            execSql(*sDb, QStringLiteral("INSERT INTO t_beta VALUES (10, 100)"));
        }

        quesail::MigrationTaskPlan plan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, dstProfile, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);

        bool brokeView = false;
        for (auto &obj : plan.objects) {
            if (obj.kind == quesail::MigrationObjectKind::View && obj.name == QStringLiteral("v_broken")) {
                obj.manuallyEdited = true;
                obj.editedDdl = QStringLiteral("CREATE VIEW v_broken AS SELECT FROM INVALID_SYNTAX (((");
                brokeView = true;
            }
        }
        QVERIFY(brokeView);

        quesail::MigrationExecutionOptions opts;
        opts.continueOnError = true;
        opts.workerThreads = 2;

        QVector<quesail::MigrationProgressUpdate> updates;
        const auto report = quesail::runMigrationTask(
            srcProfile, dstProfile, plan, opts, nullptr, quesail::cancellation(), {},
            [&updates](const quesail::MigrationProgressUpdate &u) {
                updates.push_back(u);
            });

        QVERIFY(!report.errors.isEmpty());
        QCOMPARE(report.totalMigratedRows, qint64(3));

        QHash<QString, QStringList> statusesByObject;
        for (const auto &u : updates) {
            if (!u.hasObjectUpdate) {
                continue;
            }
            const QString key = u.objectUpdate.objectName.toLower();
            statusesByObject[key].append(u.objectUpdate.status);
        }

        for (const QString &name : {QStringLiteral("t_alpha"), QStringLiteral("t_beta"), QStringLiteral("v_broken")}) {
            QVERIFY2(statusesByObject.contains(name), qPrintable(name));
            const QStringList &st = statusesByObject[name];
            QVERIFY2(st.contains(QStringLiteral("running")), qPrintable(name + QStringLiteral(": ") + st.join(QLatin1Char(','))));
            if (name == QStringLiteral("v_broken")) {
                QCOMPARE(st.last(), QStringLiteral("failed"));
            } else {
                QCOMPARE(st.last(), QStringLiteral("success"));
            }
        }

        // Verify DataTransferPane Page 4 live object tab and Page 5 default all-objects result overview tab.
        QVector<quesail::ConnectionProfile> profiles = {srcProfile, dstProfile};
        auto authenticate = [&profiles](const QString &id) -> std::optional<quesail::ConnectionProfile> {
            for (const auto &p : profiles) {
                if (p.id == id) {
                    return p;
                }
            }
            return std::nullopt;
        };
        DataTransferPane pane(&profiles, authenticate, dir.path());
        pane.openTaskDetailById({});

        auto *execBottomTabs = pane.findChild<QTabWidget *>(QStringLiteral("transferExecBottomTabs"));
        QVERIFY(execBottomTabs != nullptr);
        QVERIFY(execBottomTabs->count() >= 1);
        QWidget *execTab0 = execBottomTabs->widget(0);
        QVERIFY(execTab0 != nullptr);
        auto *liveObjTable = execTab0->findChild<QTableView *>(QStringLiteral("transferLiveObjectTable"));
        QVERIFY(liveObjTable != nullptr);

        auto *resultSubTabs = pane.findChild<QTabWidget *>(QStringLiteral("transferResultSubTabs"));
        QVERIFY(resultSubTabs != nullptr);
        QVERIFY(resultSubTabs->count() >= 1);
        QVERIFY(resultSubTabs->tabText(0).contains(QStringLiteral("全部对象处理情况")));
        QWidget *resultTab0 = resultSubTabs->widget(0);
        QVERIFY(resultTab0 != nullptr);
        auto *reportTable = resultTab0->findChild<QTableView *>(QStringLiteral("transferReportTable"));
        QVERIFY(reportTable != nullptr);
    }

    void sqlServerToDamengDdlAndDefaults() {
        QStringList warnings;
        auto renderDef = [&](const QString &expr, const QString &col) {
            return quesail::renderDefaultExprFromIr(
                quesail::parseDefaultExprToIr(expr, quesail::DatabaseKind::SQLServer),
                quesail::DatabaseKind::Dameng, col, &warnings);
        };
        QCOMPARE(renderDef(QStringLiteral("(sysutcdatetime())"), QStringLiteral("customers.created_at")),
                 QStringLiteral("SYS_EXTRACT_UTC(SYSTIMESTAMP)"));
        QCOMPARE(renderDef(QStringLiteral("(getdate())"), QStringLiteral("orders.ordered_at")),
                 QStringLiteral("CURRENT_TIMESTAMP"));
        QCOMPARE(renderDef(QStringLiteral("((0))"), QStringLiteral("orders.total")),
                 QStringLiteral("0"));
        QCOMPARE(renderDef(QStringLiteral("(N'active')"), QStringLiteral("customers.status")),
                 QStringLiteral("'active'"));
        QCOMPARE(renderDef(QStringLiteral("(NEXT VALUE FOR [sales].[shipment_number_seq])"),
                           QStringLiteral("shipments.shipment_no")),
                 QStringLiteral("\"sales\".\"shipment_number_seq\".NEXTVAL"));

        // Sequence ALTER/AS BIGINT/NO CYCLE/NO CACHE conversion for Dameng
        QStringList seqNotes;
        auto seqStatus = quesail::DdlConversionStatus::AutoSuccess;
        const QString seqConverted = quesail::convertObjectDdl(
            QStringLiteral("ALTER SEQUENCE [sales].[shipment_number_seq] AS BIGINT RESTART WITH 100 INCREMENT BY 1 NO CYCLE NO CACHE;"),
            quesail::MigrationObjectKind::Sequence,
            quesail::DatabaseKind::SQLServer, quesail::DatabaseKind::Dameng,
            seqNotes, seqStatus);
        QVERIFY(seqConverted.startsWith(QStringLiteral("CREATE SEQUENCE"), Qt::CaseInsensitive));
        QVERIFY(seqConverted.contains(QStringLiteral("START WITH 100"), Qt::CaseInsensitive));
        QVERIFY(!seqConverted.contains(QStringLiteral("AS BIGINT"), Qt::CaseInsensitive));
        QVERIFY(seqConverted.contains(QStringLiteral("NOCYCLE"), Qt::CaseInsensitive));
        QVERIFY(seqConverted.contains(QStringLiteral("NOCACHE"), Qt::CaseInsensitive));

        // SQL Server TVP CREATE TYPE ... AS TABLE -> Dameng OBJECT + TABLE OF
        QStringList tvpNotes;
        auto tvpStatus = quesail::DdlConversionStatus::AutoSuccess;
        const QString tvpConverted = quesail::convertObjectDdl(
            QStringLiteral("CREATE TYPE [sales].[OrderItemList] AS TABLE (\n  [product_id] INT NOT NULL,\n  [qty] INT NOT NULL,\n  [note] NVARCHAR(100) NULL\n);"),
            quesail::MigrationObjectKind::Type,
            quesail::DatabaseKind::SQLServer, quesail::DatabaseKind::Dameng,
            tvpNotes, tvpStatus);
        QVERIFY(tvpConverted.contains(QStringLiteral("AS OBJECT"), Qt::CaseInsensitive));
        QVERIFY(tvpConverted.contains(QStringLiteral("AS TABLE OF"), Qt::CaseInsensitive));
        QVERIFY(tvpConverted.contains(QStringLiteral("_ROW"), Qt::CaseInsensitive));
        const auto typeStatements = quesail::sql::splitStatements(tvpConverted.toStdString(), quesail::sql::Dialect::Oracle);
        QCOMPARE(typeStatements.size(), size_t(2));

        // SQL Server Trigger ON table AFTER INSERT -> Dameng BEFORE/AFTER ... ON table FOR EACH STATEMENT
        QStringList trgNotes;
        auto trgStatus = quesail::DdlConversionStatus::AutoSuccess;
        const QString trgConverted = quesail::convertObjectDdl(
            QStringLiteral("CREATE TRIGGER [sales].[trg_order_items_audit] ON [sales].[order_items] AFTER INSERT AS BEGIN SET NOCOUNT ON; UPDATE [sales].[orders] SET updated_at = GETDATE(); END"),
            quesail::MigrationObjectKind::Trigger,
            quesail::DatabaseKind::SQLServer, quesail::DatabaseKind::Dameng,
            trgNotes, trgStatus);
        QVERIFY(trgConverted.contains(QStringLiteral("CREATE OR REPLACE TRIGGER"), Qt::CaseInsensitive));
        QVERIFY(trgConverted.contains(QStringLiteral("AFTER INSERT ON"), Qt::CaseInsensitive));
        QVERIFY(trgConverted.contains(QStringLiteral("FOR EACH STATEMENT"), Qt::CaseInsensitive));
        QVERIFY(trgConverted.contains(QStringLiteral("CURRENT_TIMESTAMP"), Qt::CaseInsensitive));
        QVERIFY(!trgConverted.contains(QStringLiteral("NOCOUNT"), Qt::CaseInsensitive));
        QVERIFY(trgConverted.endsWith(QStringLiteral("END;")));
        QCOMPARE(trgStatus, quesail::DdlConversionStatus::Warning);
    }

    void sqlServerToDamengRefreshesAutomaticDdl() {
        using K = quesail::DatabaseKind;
        using Object = quesail::MigrationObjectKind;
        quesail::ConnectionProfile source;
        source.driver = K::SQLServer;
        quesail::ConnectionProfile target;
        target.driver = K::Dameng;
        quesail::MigrationTaskPlan plan;
        plan.sourceSchemas << QStringLiteral("sales");
        plan.targetSchema = QStringLiteral("SALES_TEST");

        auto add = [&](Object kind, const QString &name, const QString &ddl) {
            quesail::MigrationObjectPlan obj;
            obj.kind = kind;
            obj.schema = QStringLiteral("sales");
            obj.name = name;
            obj.sourceDdl = obj.convertedDdl = ddl;
            plan.objects.append(obj);
        };
        add(Object::Sequence, QStringLiteral("shipment_number_seq"),
            QStringLiteral("CREATE SEQUENCE [sales].[shipment_number_seq] AS BIGINT START WITH 5 NO CYCLE NO CACHE;"));
        add(Object::Table, QStringLiteral("shipments"), {});
        add(Object::Procedure, QStringLiteral("usp_top_customers"),
            QStringLiteral("CREATE PROCEDURE [sales].[usp_top_customers] @limit INT = 10 AS BEGIN\n"
                           "SET NOCOUNT ON;\nSELECT TOP (@limit) [shipment_id] FROM [sales].[shipments]\nEND"));
        add(Object::Procedure, QStringLiteral("usp_create_order"),
            QStringLiteral("CREATE PROCEDURE [sales].[usp_create_order] @items [sales].[OrderItemList] READONLY AS "
                           "BEGIN SELECT * FROM @items; END"));
        add(Object::View, QStringLiteral("saved_view"), QStringLiteral("CREATE VIEW [sales].[saved_view] AS SELECT 1 AS n;"));

        quesail::TableColumn shipmentId;
        shipmentId.name = QStringLiteral("shipment_id");
        shipmentId.type = QStringLiteral("BIGINT");
        shipmentId.defaultExpression = QStringLiteral("((NEXT VALUE FOR [sales].[shipment_number_seq]))");
        plan.objects[1].tablePlan.targetDefinition.columns.append(shipmentId);
        plan.objects[4].manuallyEdited = true;
        plan.objects[4].editedDdl = QStringLiteral("CREATE VIEW \"SALES_TEST\".\"CUSTOM_VIEW\" AS SELECT 1 AS n;");

        quesail::applyIdentifierCaseAndSchemaPolicy(
            source, target, plan, quesail::IdentifierCasePolicy::TargetDefault, false);
        QVERIFY(plan.objects[0].activeTargetDdl().contains(QStringLiteral("\"SALES_TEST\".\"SHIPMENT_NUMBER_SEQ\"")));
        QVERIFY(plan.objects[0].activeTargetDdl().contains(QStringLiteral("NOCACHE")));
        QVERIFY(plan.objects[1].activeTargetDdl().contains(
            QStringLiteral("DEFAULT \"SALES_TEST\".\"SHIPMENT_NUMBER_SEQ\".NEXTVAL")));
        const auto proc = plan.objects[2].activeTargetDdl();
        QVERIFY2(proc.contains(QStringLiteral("p_limit IN")), qPrintable(proc));
        QVERIFY2(proc.contains(QStringLiteral("TOP p_limit \"SHIPMENT_ID\" FROM \"SALES_TEST\".\"SHIPMENTS\";")),
                 qPrintable(proc));
        QVERIFY(!proc.contains(QStringLiteral("NOCOUNT")));
        QVERIFY(!proc.contains(QLatin1Char('@')));
        QCOMPARE(plan.objects[3].conversionStatus, quesail::DdlConversionStatus::ManualRequired);
        QVERIFY(plan.objects[3].activeTargetDdl().contains(QStringLiteral("\"SALES_TEST\".\"ORDERITEMLIST\"")));
        QCOMPARE(plan.objects[4].activeTargetDdl(), plan.objects[4].editedDdl);
    }

    void extendedObjectsCustomTypesCoverage() {
        for (const auto driver : {quesail::DatabaseKind::Dameng,
                                  quesail::DatabaseKind::Oracle,
                                  quesail::DatabaseKind::OceanBaseOracle,
                                  quesail::DatabaseKind::YashanDb,
                                  quesail::DatabaseKind::Db2,
                                  quesail::DatabaseKind::PostgreSQL,
                                  quesail::DatabaseKind::SQLServer}) {
            quesail::ConnectionProfile prof;
            prof.driver = driver;
            quesail::CatalogNode schemaNode;
            schemaNode.kind = QStringLiteral("schema");
            schemaNode.schema = QStringLiteral("APP");

            const auto folders = quesail::extendedObjectFolders(prof, schemaNode);
            const bool hasTypesFolder = std::any_of(folders.cbegin(), folders.cend(), [](const quesail::CatalogNode &n) {
                return n.kind == QLatin1String("types");
            });
            QVERIFY2(hasTypesFolder, qPrintable(quesail::databaseKindName(driver)));

            quesail::CatalogNode typeNode = schemaNode;
            typeNode.kind = QStringLiteral("type");
            typeNode.object = typeNode.name = QStringLiteral("OrderItemList");

            QVERIFY(!quesail::extendedObjectDefinitionSql(prof, typeNode).isEmpty());
            QVERIFY(!quesail::extendedObjectCreateTemplate(prof, schemaNode).isEmpty() ||
                    !quesail::extendedObjectCreateTemplate(prof, typeNode).isEmpty());

            const auto folderActions = quesail::baseNodeActions(QStringLiteral("types"), true, driver);
            QVERIFY(folderActions.contains(quesail::NodeAction::NewSource));

            const auto itemActions = quesail::baseNodeActions(QStringLiteral("type"), true, driver);
            QVERIFY(itemActions.contains(quesail::NodeAction::DropSource));
            QVERIFY(itemActions.contains(quesail::NodeAction::Definition));

            if (driver == quesail::DatabaseKind::Dameng || driver == quesail::DatabaseKind::Oracle ||
                driver == quesail::DatabaseKind::OceanBaseOracle || driver == quesail::DatabaseKind::YashanDb) {
                QVERIFY(quesail::supportsExtendedObjectCascade(driver, QStringLiteral("type")));
                const QString dropForce = quesail::extendedObjectDropSql(prof, typeNode, true);
                QVERIFY(dropForce.contains(QStringLiteral("FORCE"), Qt::CaseInsensitive));
            }
        }
    }

    void uniqueMigrationTaskTitlesEnforced() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString taskDir = dir.path();

        QVERIFY(!quesail::isMigrationTaskTitleAvailable(taskDir, QStringLiteral("   ")));
        QCOMPARE(quesail::generateUniqueMigrationTaskTitle(taskDir, QStringLiteral("核心库迁移")),
                 QStringLiteral("核心库迁移"));

        quesail::MigrationTaskRecord t1;
        t1.taskId = QStringLiteral("t1");
        t1.title = QStringLiteral("核心库迁移");
        QString err;
        QVERIFY2(quesail::saveMigrationTask(taskDir, t1, &err), qPrintable(err));

        QVERIFY(!quesail::isMigrationTaskTitleAvailable(taskDir, QStringLiteral("核心库迁移")));
        QVERIFY(quesail::isMigrationTaskTitleAvailable(taskDir, QStringLiteral("核心库迁移"), QStringLiteral("t1")));
        QCOMPARE(quesail::generateUniqueMigrationTaskTitle(taskDir, QStringLiteral("核心库迁移")),
                 QStringLiteral("核心库迁移 2"));

        quesail::MigrationTaskRecord t2;
        t2.taskId = QStringLiteral("t2");
        t2.title = QStringLiteral("核心库迁移");
        QVERIFY(!quesail::saveMigrationTask(taskDir, t2, &err));
        QVERIFY(err.contains(QStringLiteral("已存在")));

        t2.title = QStringLiteral("核心库迁移 2");
        QVERIFY2(quesail::saveMigrationTask(taskDir, t2, &err), qPrintable(err));
    }

    void unifiedMigrationIrRoundTripMatrix() {
        // 1. DefaultExprIR: M -> IR -> N across heterogeneous dialects
        {
            const auto utcIr = quesail::parseDefaultExprToIr(
                QStringLiteral("(sysutcdatetime())"), quesail::DatabaseKind::SQLServer);
            QCOMPARE(utcIr.kind, quesail::DefaultExprKind::CurrentUtcTimestamp);
            QVERIFY(quesail::renderDefaultExprFromIr(utcIr, quesail::DatabaseKind::Dameng)
                        .contains(QStringLiteral("SYS_EXTRACT_UTC(SYSTIMESTAMP)"), Qt::CaseInsensitive));
            QCOMPARE(quesail::renderDefaultExprFromIr(utcIr, quesail::DatabaseKind::PostgreSQL),
                     QStringLiteral("TIMEZONE('UTC', CURRENT_TIMESTAMP)"));

            const auto seqIr = quesail::parseDefaultExprToIr(
                QStringLiteral("(NEXT VALUE FOR [sales].[shipment_number_seq])"),
                quesail::DatabaseKind::SQLServer);
            QCOMPARE(seqIr.kind, quesail::DefaultExprKind::SequenceNextVal);
            QVERIFY(quesail::renderDefaultExprFromIr(seqIr, quesail::DatabaseKind::Dameng)
                        .contains(QStringLiteral(".NEXTVAL"), Qt::CaseInsensitive));
            QVERIFY(quesail::renderDefaultExprFromIr(seqIr, quesail::DatabaseKind::PostgreSQL)
                        .contains(QStringLiteral("nextval("), Qt::CaseInsensitive));
            QVERIFY(quesail::renderDefaultExprFromIr(seqIr, quesail::DatabaseKind::SQLServer)
                        .contains(QStringLiteral("NEXT VALUE FOR"), Qt::CaseInsensitive));
        }

        // 2. SequenceSpecIR: SQLServer -> Dameng / PostgreSQL and Dameng -> PostgreSQL
        {
            const QString srcSeq = QStringLiteral(
                "CREATE SEQUENCE [sales].[shipment_number_seq]\n"
                "    AS BIGINT\n"
                "    START WITH 1000\n"
                "    INCREMENT BY 1\n"
                "    NO CYCLE\n"
                "    NO CACHE;");
            const auto seqIr = quesail::parseSequenceDdlToIr(srcSeq, quesail::DatabaseKind::SQLServer);
            QVERIFY(seqIr.parsed);
            QCOMPARE(seqIr.name, QStringLiteral("shipment_number_seq"));
            QCOMPARE(seqIr.schema, QStringLiteral("sales"));
            QCOMPARE(seqIr.cycle, false);
            QCOMPARE(seqIr.noCache, true);

            quesail::DdlConversionStatus dmStatus = quesail::DdlConversionStatus::AutoSuccess;
            QStringList dmNotes;
            const QString dmSeq = quesail::renderSequenceIr(
                seqIr, quesail::DatabaseKind::Dameng, dmNotes, dmStatus);
            QVERIFY(!dmSeq.contains(QStringLiteral("AS BIGINT"), Qt::CaseInsensitive));
            QVERIFY(dmSeq.contains(QStringLiteral("NOCYCLE"), Qt::CaseInsensitive));
            QVERIFY(dmSeq.contains(QStringLiteral("NOCACHE"), Qt::CaseInsensitive));

            quesail::DdlConversionStatus pgStatus = quesail::DdlConversionStatus::AutoSuccess;
            QStringList pgNotes;
            const QString pgSeq = quesail::renderSequenceIr(
                seqIr, quesail::DatabaseKind::PostgreSQL, pgNotes, pgStatus);
            QVERIFY(!quesail::parseSequenceDdlToIr(pgSeq, quesail::DatabaseKind::PostgreSQL).cycle);

            const auto dmBackIr = quesail::parseSequenceDdlToIr(dmSeq, quesail::DatabaseKind::Dameng);
            QVERIFY(dmBackIr.parsed);
            quesail::DdlConversionStatus pg2Status = quesail::DdlConversionStatus::AutoSuccess;
            QStringList pg2Notes;
            const QString dmToPg = quesail::renderSequenceIr(
                dmBackIr, quesail::DatabaseKind::PostgreSQL, pg2Notes, pg2Status);
            QVERIFY(dmToPg.contains(QStringLiteral("CREATE SEQUENCE"), Qt::CaseInsensitive));
            QVERIFY(!quesail::parseSequenceDdlToIr(dmToPg, quesail::DatabaseKind::PostgreSQL).cycle);
        }

        // 3. CustomTypeSpecIR: Table Type across Dameng & PostgreSQL & SQLServer
        {
            const QString srcType = QStringLiteral(
                "CREATE TYPE [sales].[OrderItemList] AS TABLE (\n"
                "    [product_id] INT NOT NULL,\n"
                "    [quantity] INT NOT NULL DEFAULT 1\n"
                ");");
            const auto typeIr = quesail::parseCustomTypeDdlToIr(srcType, quesail::DatabaseKind::SQLServer);
            QVERIFY(typeIr.parsed);
            QCOMPARE(typeIr.kind, quesail::CustomTypeKind::TableType);
            QCOMPARE(typeIr.fields.size(), 2);

            quesail::DdlConversionStatus dmStatus = quesail::DdlConversionStatus::AutoSuccess;
            QStringList dmNotes;
            const QString dmType = quesail::renderCustomTypeIr(
                typeIr, quesail::DatabaseKind::Dameng, dmNotes, dmStatus);
            QVERIFY(dmType.contains(QStringLiteral("AS OBJECT"), Qt::CaseInsensitive));
            QVERIFY(dmType.contains(QStringLiteral("AS TABLE OF"), Qt::CaseInsensitive));

            quesail::DdlConversionStatus pgStatus = quesail::DdlConversionStatus::AutoSuccess;
            QStringList pgNotes;
            const QString pgType = quesail::renderCustomTypeIr(
                typeIr, quesail::DatabaseKind::PostgreSQL, pgNotes, pgStatus);
            QVERIFY(pgType.contains(QStringLiteral("CREATE TYPE"), Qt::CaseInsensitive));
            QVERIFY(pgType.contains(QStringLiteral("AS ("), Qt::CaseInsensitive));
        }

        // 4. TriggerHeaderIR & RoutineHeaderIR: T-SQL -> Dameng/Oracle/PostgreSQL & Oracle -> SQLServer
        {
            const QString tsqlTrig = QStringLiteral(
                "CREATE OR ALTER TRIGGER [sales].[trg_order_items_audit]\n"
                "ON [sales].[order_items]\n"
                "AFTER INSERT, UPDATE\n"
                "AS\nBEGIN\n"
                "    UPDATE [sales].[orders] SET updated_at = GETDATE() FROM inserted i;\n"
                "END;");
            const auto trigIr = quesail::parseTriggerHeaderToIr(tsqlTrig, quesail::DatabaseKind::SQLServer);
            QVERIFY(trigIr.parsed);
            QCOMPARE(trigIr.tableName, QStringLiteral("order_items"));

            quesail::DdlConversionStatus dmStatus = quesail::DdlConversionStatus::AutoSuccess;
            QStringList dmNotes;
            const QString dmTrig = quesail::renderTriggerFromIr(
                trigIr, quesail::DatabaseKind::Dameng, dmNotes, dmStatus);
            QVERIFY(dmTrig.contains(QStringLiteral("AFTER INSERT OR UPDATE ON"), Qt::CaseInsensitive));
            QVERIFY(dmTrig.contains(QStringLiteral("FOR EACH STATEMENT"), Qt::CaseInsensitive));
            QCOMPARE(dmStatus, quesail::DdlConversionStatus::ManualRequired);

            const QString oraProc = QStringLiteral(
                "CREATE OR REPLACE PROCEDURE SALES.USP_SYNC(\n"
                "    P_ID IN NUMBER,\n"
                "    P_NAME OUT VARCHAR2\n"
                ") AS\nBEGIN\n    NULL;\nEND;");
            const auto procIr = quesail::parseRoutineHeaderToIr(oraProc, quesail::DatabaseKind::Oracle, false);
            QVERIFY(procIr.parsed);
            quesail::DdlConversionStatus ssStatus = quesail::DdlConversionStatus::AutoSuccess;
            QStringList ssNotes;
            const QString ssProc = quesail::renderRoutineFromIr(
                procIr, quesail::DatabaseKind::SQLServer, ssNotes, ssStatus);
            QVERIFY(ssProc.contains(QStringLiteral("CREATE OR ALTER PROCEDURE"), Qt::CaseInsensitive));
            QVERIFY(ssProc.contains(QStringLiteral("@P_ID"), Qt::CaseInsensitive));
        }

        // 5. Base-dialect compiler IR activation for View conversion (SQLServer -> Dameng)
        {
            const QString srcView = QStringLiteral(
                "CREATE VIEW [sales].[v_customer_orders] AS\n"
                "SELECT c.[id], ISNULL(c.[name], N'匿名') AS customer_name, COUNT(o.[id]) AS order_cnt\n"
                "FROM [sales].[customers] c\n"
                "LEFT JOIN [sales].[orders] o ON o.[customer_id] = c.[id]\n"
                "GROUP BY c.[id], c.[name];");
            QStringList notes;
            quesail::DdlConversionStatus status = quesail::DdlConversionStatus::AutoSuccess;
            const QString converted = quesail::convertObjectDdl(
                srcView,
                quesail::MigrationObjectKind::View,
                quesail::DatabaseKind::SQLServer,
                quesail::DatabaseKind::Dameng,
                notes,
                status);
            QVERIFY(converted.contains(QStringLiteral("CREATE"), Qt::CaseInsensitive));
            QVERIFY(converted.contains(QStringLiteral("VIEW"), Qt::CaseInsensitive));
            QVERIFY(!converted.contains(QStringLiteral("[sales]")));
        }
    }

    void failedMigrationIndexUsesOrderedKeys() {
        using K = quesail::DatabaseKind;
        quesail::ConnectionProfile source, target;
        source.driver = K::SQLServer;
        target.driver = K::Dameng;
        quesail::MigrationTaskPlan plan;
        plan.sourceSchemas = {QStringLiteral("sales")};
        plan.targetSchema = QStringLiteral("testaaa");
        quesail::MigrationObjectPlan table;
        table.kind = quesail::MigrationObjectKind::Table;
        table.objectKey = QStringLiteral("table:sales:orders");
        table.schema = QStringLiteral("sales");
        table.name = QStringLiteral("orders");

        auto &definition = table.tablePlan.targetDefinition;
        for (const auto &name : {QStringLiteral("customer_id"), QStringLiteral("order_date")}) {
            quesail::TableColumn column;
            column.name = name;
            column.type = name.startsWith(QLatin1String("customer")) ? QStringLiteral("INT") : QStringLiteral("DATE");
            column.nullable = false;
            definition.columns.append(column);
        }
        quesail::TableObject index;
        index.name = QStringLiteral("ix_orders_customer_date");
        // Older plans have only a source-dialect expression, with no column list.
        index.expression = QStringLiteral("[customer_id], [order_date] DESC");
        index.method = QStringLiteral("NONCLUSTERED");
        definition.objects.append(index);
        index.name = QStringLiteral("ux_orders_customer");
        index.expression = QStringLiteral("[customer_id]");
        index.unique = true;
        definition.objects.append(index);
        index.name = QStringLiteral("ux_orders_filtered");
        index.predicate = QStringLiteral("[customer_id] > 5");
        definition.objects.append(index);
        plan.objects.append(table);

        auto checkPlan = [&] {
            const auto &result = plan.objects.front();
            QCOMPARE(result.subObjects.size(), 3);
            QCOMPARE(result.splitDdl.normalIndexSqls.size(), 1);
            QCOMPARE(result.splitDdl.uniqueIndexSqls.size(), 1);
            for (const auto &sub : result.subObjects) {
                if (sub.name.contains(QStringLiteral("filtered"), Qt::CaseInsensitive)) {
                    QCOMPARE(sub.conversionStatus, quesail::DdlConversionStatus::ManualRequired);
                    QVERIFY(sub.activeTargetDdl().isEmpty());
                    QVERIFY(sub.conversionNotes.join(QString()).contains(QStringLiteral("谓词")));
                } else {
                    const auto sql = sub.activeTargetDdl();
                    QVERIFY2(sql.contains(QStringLiteral("\"testaaa\".\"ORDERS\"")), qPrintable(sql));
                    QVERIFY2(sql.contains(sub.unique ? QStringLiteral("(\"CUSTOMER_ID\")")
                                                    : QStringLiteral("(\"CUSTOMER_ID\", \"ORDER_DATE\" DESC)")),
                             qPrintable(sql));
                    QVERIFY(!sql.contains(QLatin1Char('[')));
                }
            }
        };
        quesail::applyIdentifierCaseAndSchemaPolicy(source, target, plan, quesail::IdentifierCasePolicy::TargetDefault, false);
        checkPlan();
        const auto json = quesail::tableDefinitionJson(plan.objects.front().tablePlan.targetDefinition);
        plan.objects.front().tablePlan.targetDefinition = quesail::tableDefinitionFromJson(json);
        quesail::applyIdentifierCaseAndSchemaPolicy(source, target, plan, quesail::IdentifierCasePolicy::TargetDefault, false);
        checkPlan();
    }

    void failedMigrationViewAndProceduralSemantics() {
        using K = quesail::DatabaseKind;
        using O = quesail::MigrationObjectKind;
        using Status = quesail::DdlConversionStatus;
        QStringList notes;
        Status status;
        const QString view = quesail::convertObjectDdl(QStringLiteral(
            "/* exported view */ CREATE VIEW sales.v_customer_orders AS "
            "SELECT c.customer_id, c.full_name, c.city, COUNT_BIG(o.order_id) AS order_count, "
            "COALESCE(SUM(o.total), 0) AS lifetime_total "
            "FROM sales.customers c LEFT JOIN sales.orders o ON o.customer_id = c.customer_id "
            "GROUP BY c.customer_id, c.full_name, c.city;"),
            O::View, K::SQLServer, K::Dameng, notes, status);
        QVERIFY2(status != Status::ManualRequired, qPrintable(notes.join(QLatin1Char('\n'))));
        QVERIFY(view.contains(QStringLiteral("CREATE VIEW")));
        QVERIFY(view.contains(QStringLiteral("AS BIGINT")));
        QVERIFY(!view.contains(QStringLiteral("COUNT_BIG")));

        const auto procSql = QStringLiteral(
            "/* procedures */\nCREATE PROCEDURE sales.usp_create_order "
            "@customer_id INT, @items sales.OrderItemList READONLY, @order_id INT OUTPUT AS BEGIN\n"
            "SET XACT_ABORT ON; BEGIN TRY BEGIN TRANSACTION; "
            "INSERT sales.orders(customer_id) VALUES (@customer_id); "
            "SET @order_id = CAST(SCOPE_IDENTITY() AS INT); COMMIT TRANSACTION; END TRY "
            "BEGIN CATCH IF @@TRANCOUNT > 0 ROLLBACK TRANSACTION; THROW; END CATCH; END;");
        const auto proc = quesail::parseRoutineHeaderToIr(procSql, K::SQLServer, false);
        QVERIFY(proc.parsed);
        QCOMPARE(proc.params.size(), 3);
        QVERIFY(proc.params.at(1).readOnly);
        QCOMPARE(proc.params.at(2).mode, QStringLiteral("IN OUT"));
        QVERIFY(proc.body.usesExceptionHandling);
        QVERIFY(proc.body.usesTransactionControl);
        QVERIFY(proc.body.readsGeneratedIdentity);
        QVERIFY(quesail::convertObjectDdl(procSql, O::Procedure, K::SQLServer, K::Dameng, notes, status).isEmpty());
        QCOMPARE(status, Status::ManualRequired);
        const auto procedureNotes = notes.join(QString());
        QVERIFY(procedureNotes.contains(QStringLiteral("TVP READONLY")));
        QVERIFY(procedureNotes.contains(QStringLiteral("事务回滚")));
        QVERIFY(procedureNotes.contains(QStringLiteral("当前 INSERT")));

        const auto triggerSql = QStringLiteral(
            "-- audit\n/* DML trigger */ CREATE TRIGGER sales.trg_order_items_audit ON sales.order_items "
            "AFTER INSERT, UPDATE, DELETE AS BEGIN SET NOCOUNT ON; "
            "INSERT audit.change_log(payload) "
            "SELECT (SELECT order_item_id FROM inserted UNION ALL SELECT order_item_id FROM deleted "
            "FOR JSON PATH, INCLUDE_NULL_VALUES); END;");
        const auto trigger = quesail::parseTriggerHeaderToIr(triggerSql, K::SQLServer);
        QVERIFY(trigger.parsed);
        QVERIFY(!trigger.rowLevel);
        QCOMPARE(trigger.events.size(), 3);
        QVERIFY(trigger.usesRowSetPseudoTables);
        QVERIFY(trigger.body.usesJsonRowSerialization);
        QVERIFY(quesail::convertObjectDdl(triggerSql, O::Trigger, K::SQLServer, K::Dameng, notes, status).isEmpty());
        QCOMPARE(status, Status::ManualRequired);
        QVERIFY(notes.join(QString()).contains(QStringLiteral("INSERTED / DELETED")));
        QVERIFY(notes.join(QString()).contains(QStringLiteral("FOR JSON")));
    }

    void canonicalFunctionMatrixViewFallbackAndFidelity() {
        using K = quesail::DatabaseKind;
        using O = quesail::MigrationObjectKind;
        using Status = quesail::DdlConversionStatus;
        QStringList notes;
        Status status = Status::AutoSuccess;
        const QString view = quesail::convertObjectDdl(QStringLiteral(
            "CREATE VIEW sales.v_recent_orders AS "
            "SELECT order_id, IFNULL(total_amount, 0) AS safe_total "
            "FROM sales.orders;"),
            O::View, K::MySQL, K::PostgreSQL, notes, status);
        QVERIFY2(status != Status::ManualRequired, qPrintable(notes.join(QLatin1Char('\n'))));
        QVERIFY2(view.contains(QStringLiteral("COALESCE"), Qt::CaseInsensitive), qPrintable(view));
    }

    void sequenceNextvalSchemaCaseAndWarnings() {
        // 1. Lowercase target schema ("testaaa") stays consistent across table, sequence, NEXTVAL default, and FK refs.
        quesail::ConnectionProfile source;
        source.id = QStringLiteral("src_ss");
        source.driver = quesail::DatabaseKind::SQLServer;
        source.database = QStringLiteral("ShopDb");

        quesail::ConnectionProfile target;
        target.id = QStringLiteral("dst_dm");
        target.driver = quesail::DatabaseKind::Dameng;
        target.database = QStringLiteral("DAMENG");

        quesail::MigrationTaskPlan plan;
        plan.sourceSchemas = {QStringLiteral("sales")};
        plan.targetSchema = QStringLiteral("testaaa");

        quesail::MigrationObjectPlan seqObj;
        seqObj.kind = quesail::MigrationObjectKind::Sequence;
        seqObj.schema = QStringLiteral("sales");
        seqObj.name = QStringLiteral("shipment_number_seq");
        seqObj.targetName = QStringLiteral("shipment_number_seq");
        seqObj.objectKey = QStringLiteral("sequence:sales:shipment_number_seq");
        seqObj.sourceDdl = QStringLiteral(
            "CREATE SEQUENCE [sales].[shipment_number_seq] AS BIGINT START WITH 100 INCREMENT BY 1 NO CYCLE NO CACHE;");
        seqObj.convertedDdl = quesail::convertObjectDdl(
            seqObj.sourceDdl, seqObj.kind, source.driver, target.driver,
            seqObj.conversionNotes, seqObj.conversionStatus);
        QCOMPARE(seqObj.conversionStatus, quesail::DdlConversionStatus::AutoSuccess);

        quesail::MigrationObjectPlan tblObj;
        tblObj.kind = quesail::MigrationObjectKind::Table;
        tblObj.schema = QStringLiteral("sales");
        tblObj.name = QStringLiteral("shipments");
        tblObj.targetName = QStringLiteral("shipments");
        tblObj.objectKey = QStringLiteral("table:sales:shipments");

        quesail::TableColumn cId;
        cId.name = QStringLiteral("shipment_id");
        cId.originalName = cId.name;
        cId.type = QStringLiteral("INT");
        cId.nullable = false;
        cId.primaryKey = 1;
        cId.autoIncrement = true;

        quesail::TableColumn cNo;
        cNo.name = QStringLiteral("shipment_no");
        cNo.originalName = cNo.name;
        cNo.type = QStringLiteral("INT");
        cNo.nullable = false;
        cNo.defaultExpression = QStringLiteral("\"TESTAAA\".\"SHIPMENT_NUMBER_SEQ\".NEXTVAL");

        quesail::TableColumn cOrd;
        cOrd.name = QStringLiteral("order_id");
        cOrd.originalName = cOrd.name;
        cOrd.type = QStringLiteral("INT");
        cOrd.nullable = false;
        tblObj.tablePlan.targetDefinition.columns = {cId, cNo, cOrd};
        quesail::TableObject fk;
        fk.kind = quesail::TableObjectKind::ForeignKey;
        fk.name = QStringLiteral("FK_SHIPMENTS_ORDER");
        fk.columns = {QStringLiteral("order_id")};
        fk.referenceSchema = QStringLiteral("sales");
        fk.referenceTable = QStringLiteral("orders");
        fk.referenceColumns = {QStringLiteral("order_id")};
        tblObj.tablePlan.targetDefinition.objects = {fk};

        plan.objects = {seqObj, tblObj};
        quesail::applyIdentifierCaseAndSchemaPolicy(
            source, target, plan, quesail::IdentifierCasePolicy::TargetDefault, false);

        const QString seqDdl = plan.objects[0].activeTargetDdl();
        QVERIFY2(seqDdl.contains(QStringLiteral("\"testaaa\".\"SHIPMENT_NUMBER_SEQ\"")), qPrintable(seqDdl));
        QVERIFY2(!seqDdl.contains(QStringLiteral("\"TESTAAA\"")), qPrintable(seqDdl));

        const QString tblDdl = plan.objects[1].activeTargetDdl();
        QVERIFY2(tblDdl.contains(QStringLiteral("CREATE TABLE \"testaaa\".\"SHIPMENTS\"")), qPrintable(tblDdl));
        QVERIFY2(tblDdl.contains(QStringLiteral("DEFAULT \"testaaa\".\"SHIPMENT_NUMBER_SEQ\".NEXTVAL")),
                 qPrintable(tblDdl));
        QVERIFY2(!tblDdl.contains(QStringLiteral("REFERENCES"), Qt::CaseInsensitive), qPrintable(tblDdl));
        QVERIFY2(!tblDdl.contains(QStringLiteral("\"TESTAAA\"")), qPrintable(tblDdl));
        QVERIFY(!plan.objects[1].splitDdl.foreignKeySqls.isEmpty());
        const QString fkDdl = plan.objects[1].splitDdl.foreignKeySqls.constFirst();
        QVERIFY2(fkDdl.contains(QStringLiteral("REFERENCES \"testaaa\".\"ORDERS\"")), qPrintable(fkDdl));
        QVERIFY2(!fkDdl.contains(QStringLiteral("\"TESTAAA\"")), qPrintable(fkDdl));

        // 2. Sequence NEXTVAL IR handles quoted ."NEXTVAL", nested PG nextval(('...')), and routine body lowering.
        const auto quotedOra = quesail::parseDefaultExprToIr(
            QStringLiteral("\"testaaa\".\"MY_SEQ\".\"NEXTVAL\""), quesail::DatabaseKind::Dameng);
        QCOMPARE(quotedOra.kind, quesail::DefaultExprKind::SequenceNextVal);
        QCOMPARE(quotedOra.sequenceSchema, QStringLiteral("testaaa"));
        QCOMPARE(quotedOra.sequenceName, QStringLiteral("MY_SEQ"));

        const auto nestedPg = quesail::parseDefaultExprToIr(
            QStringLiteral("nextval(('\"sales\".\"shipment_number_seq\"'::regclass))"),
            quesail::DatabaseKind::PostgreSQL);
        QCOMPARE(nestedPg.kind, quesail::DefaultExprKind::SequenceNextVal);
        QCOMPARE(nestedPg.sequenceSchema, QStringLiteral("sales"));
        QCOMPARE(nestedPg.sequenceName, QStringLiteral("shipment_number_seq"));

        const QString procSql = QStringLiteral(
            "CREATE PROCEDURE [sales].[usp_next_num] @out_no INT OUTPUT AS BEGIN\n"
            "  SET @out_no = NEXT VALUE FOR [sales].[shipment_number_seq];\n"
            "END;");
        const auto procIr = quesail::parseRoutineHeaderToIr(procSql, quesail::DatabaseKind::SQLServer, false);
        QVERIFY(procIr.parsed);
        QStringList procNotes;
        auto procStatus = quesail::DdlConversionStatus::AutoSuccess;
        const QString dmProc = quesail::renderRoutineFromIr(procIr, quesail::DatabaseKind::Dameng, procNotes, procStatus);
        QVERIFY2(dmProc.contains(QStringLiteral("\"sales\".\"shipment_number_seq\".NEXTVAL")), qPrintable(dmProc));
        const QString pgProc = quesail::renderRoutineFromIr(procIr, quesail::DatabaseKind::PostgreSQL, procNotes, procStatus);
        QVERIFY2(pgProc.contains(QStringLiteral("nextval('\"sales\".\"shipment_number_seq\"')")), qPrintable(pgProc));

        // 3. Narrow TINYINT sequence without bounds still raises Warning cleanly.
        const auto tinySeqIr = quesail::parseSequenceDdlToIr(
            QStringLiteral("CREATE SEQUENCE [sales].[tiny_seq] AS TINYINT START WITH 1 INCREMENT BY 1;"),
            quesail::DatabaseKind::SQLServer);
        QStringList tinyNotes;
        auto tinyStatus = quesail::DdlConversionStatus::AutoSuccess;
        (void)quesail::renderSequenceIr(tinySeqIr, quesail::DatabaseKind::Dameng, tinyNotes, tinyStatus);
        QCOMPARE(tinyStatus, quesail::DdlConversionStatus::Warning);
        QVERIFY(!tinyNotes.isEmpty());
    }

    void sevenStageSplitOrderAndDefaultPreserveCase() {
        // 1. Default identifierCasePolicy is Preserve across both task plan and execution options.
        const quesail::MigrationTaskPlan defaultPlan;
        const quesail::MigrationExecutionOptions defaultOpts;
        QCOMPARE(defaultPlan.identifierCasePolicy, quesail::IdentifierCasePolicy::Preserve);
        QCOMPARE(defaultOpts.identifierCasePolicy, quesail::IdentifierCasePolicy::Preserve);

        // 2. Verify 7-stage dependency ordering mapping for every object kind.
        QCOMPARE(quesail::migrationStageOrder(quesail::MigrationObjectKind::Sequence), 1);
        QCOMPARE(quesail::migrationStageOrder(quesail::MigrationObjectKind::Type), 1);
        QCOMPARE(quesail::migrationStageOrder(quesail::MigrationObjectKind::Table), 2);
        QCOMPARE(quesail::migrationStageOrder(quesail::MigrationObjectKind::TableData), 3);
        QCOMPARE(quesail::migrationStageOrder(quesail::MigrationObjectKind::Index), 4);
        QCOMPARE(quesail::migrationStageOrder(quesail::MigrationObjectKind::Constraint), 4);
        QCOMPARE(quesail::migrationStageOrder(quesail::MigrationObjectKind::ForeignKey), 4);
        QCOMPARE(quesail::migrationStageOrder(quesail::MigrationObjectKind::View), 5);
        QCOMPARE(quesail::migrationStageOrder(quesail::MigrationObjectKind::MaterializedView), 5);
        QCOMPARE(quesail::migrationStageOrder(quesail::MigrationObjectKind::Function), 6);
        QCOMPARE(quesail::migrationStageOrder(quesail::MigrationObjectKind::Procedure), 6);
        QCOMPARE(quesail::migrationStageOrder(quesail::MigrationObjectKind::Package), 6);
        QCOMPARE(quesail::migrationStageOrder(quesail::MigrationObjectKind::Trigger), 7);
        QCOMPARE(quesail::migrationStageOrder(quesail::MigrationObjectKind::DbLink), 7);

        // 3. End-to-end 7-stage SQLite migration with mixed-case table, index, view, trigger, and broken view.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("stage7-src"), QStringLiteral("Stage7Src"), dir.filePath(QStringLiteral("s7_src.sqlite")));
        const auto dstProfile = makeSqliteProfile(
            QStringLiteral("stage7-dst"), QStringLiteral("Stage7Dst"), dir.filePath(QStringLiteral("s7_dst.sqlite")));
        {
            auto sDb = quesail::connectDatabase(srcProfile);
            execDef(*sDb, QStringLiteral(
                "CREATE TABLE OrderItems (ItemId INTEGER PRIMARY KEY, OrderId INTEGER NOT NULL, Note TEXT)"));
            execDef(*sDb, QStringLiteral("CREATE TABLE AuditLog (Id INTEGER PRIMARY KEY, ItemId INTEGER)"));
            execDef(*sDb, QStringLiteral("CREATE INDEX idx_OrderItems_OrderId ON OrderItems(OrderId)"));
            execDef(*sDb, QStringLiteral("CREATE VIEW v_OrderItems AS SELECT ItemId, OrderId FROM OrderItems"));
            execDef(*sDb, QStringLiteral("CREATE VIEW v_BrokenView AS SELECT ItemId FROM OrderItems"));
            execDef(*sDb, QStringLiteral(
                "CREATE TRIGGER trg_OrderItems_Audit AFTER INSERT ON OrderItems "
                "BEGIN INSERT INTO AuditLog(ItemId) VALUES (NEW.ItemId); END"));
            execSql(*sDb, QStringLiteral("INSERT INTO OrderItems VALUES (1, 100, 'ok'), (2, 101, 'ok2')"));
        }

        quesail::MigrationTaskPlan plan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, dstProfile, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);
        QCOMPARE(plan.identifierCasePolicy, quesail::IdentifierCasePolicy::Preserve);

        bool foundIdxSub = false;
        bool brokeView = false;
        for (auto &obj : plan.objects) {
            if (obj.kind == quesail::MigrationObjectKind::Table && obj.name == QStringLiteral("OrderItems")) {
                QCOMPARE(obj.targetName, QStringLiteral("OrderItems"));
                for (const auto &sub : obj.subObjects) {
                    if (sub.kind == quesail::MigrationObjectKind::Index &&
                        sub.name.contains(QStringLiteral("idx_OrderItems_OrderId"), Qt::CaseInsensitive)) {
                        foundIdxSub = true;
                    }
                }
            }
            if (obj.kind == quesail::MigrationObjectKind::View && obj.name == QStringLiteral("v_BrokenView")) {
                obj.manuallyEdited = true;
                obj.editedDdl = QStringLiteral("CREATE VIEW v_BrokenView AS SELECT FROM SYNTAX_ERROR (((");
                brokeView = true;
            }
        }
        QVERIFY(foundIdxSub);
        QVERIFY(brokeView);

        // Run A: continueOnError = true -> all stages present, ordered 1..7, zero "running" items.
        // Note: trg_OrderItems_Audit populates 2 rows in AuditLog on insert, so 2 + 2 = 4 rows migrate.
        quesail::MigrationExecutionOptions opts;
        opts.continueOnError = true;
        opts.workerThreads = 2;
        const auto report = quesail::runMigrationTask(srcProfile, dstProfile, plan, opts);

        QCOMPARE(report.totalMigratedRows, qint64(4));
        QVERIFY(!report.errors.isEmpty());

        int prevStage = 0;
        bool seenTable = false;
        bool seenData = false;
        bool seenIndex = false;
        bool seenGoodView = false;
        bool seenBrokenView = false;
        bool seenTrigger = false;
        for (const auto &r : report.objects) {
            QVERIFY2(r.status != QLatin1String("running"),
                     qPrintable(QStringLiteral("Unexpected running status on %1").arg(r.objectKey)));
            QVERIFY2(!r.status.trimmed().isEmpty(), qPrintable(r.objectKey));
            QVERIFY2(r.stageOrder >= prevStage,
                     qPrintable(QStringLiteral("Stage order regressed at %1").arg(r.objectKey)));
            prevStage = r.stageOrder;

            if (r.kind == quesail::MigrationObjectKind::Table && r.objectName == QStringLiteral("OrderItems")) {
                seenTable = true;
                QCOMPARE(r.stageOrder, 2);
                QCOMPARE(r.targetName, QStringLiteral("OrderItems"));
            } else if (r.kind == quesail::MigrationObjectKind::TableData &&
                       r.objectName.startsWith(QStringLiteral("OrderItems"))) {
                seenData = true;
                QCOMPARE(r.stageOrder, 3);
                QCOMPARE(r.migratedRows, qint64(2));
                QCOMPARE(r.status, QStringLiteral("success"));
            } else if (r.kind == quesail::MigrationObjectKind::Index &&
                       r.objectName.contains(QStringLiteral("idx_OrderItems_OrderId"), Qt::CaseInsensitive)) {
                seenIndex = true;
                QCOMPARE(r.stageOrder, 4);
                QCOMPARE(r.status, QStringLiteral("success"));
            } else if (r.kind == quesail::MigrationObjectKind::View && r.objectName == QStringLiteral("v_OrderItems")) {
                seenGoodView = true;
                QCOMPARE(r.stageOrder, 5);
                QCOMPARE(r.status, QStringLiteral("success"));
            } else if (r.kind == quesail::MigrationObjectKind::View && r.objectName == QStringLiteral("v_BrokenView")) {
                seenBrokenView = true;
                QCOMPARE(r.stageOrder, 5);
                QCOMPARE(r.status, QStringLiteral("failed"));
            } else if (r.kind == quesail::MigrationObjectKind::Trigger &&
                       r.objectName == QStringLiteral("trg_OrderItems_Audit")) {
                seenTrigger = true;
                QCOMPARE(r.stageOrder, 7);
                QCOMPARE(r.status, QStringLiteral("success"));
            }
        }
        QVERIFY(seenTable);
        QVERIFY(seenData);
        QVERIFY(seenIndex);
        QVERIFY(seenGoodView);
        QVERIFY(seenBrokenView);
        QVERIFY(seenTrigger);

        // Run B: continueOnError = false -> failure stops remaining stages, yet ALL selected items remain in report.objects as skipped/failed.
        opts.continueOnError = false;
        const auto dstProfile2 = makeSqliteProfile(
            QStringLiteral("stage7-dst2"), QStringLiteral("Stage7Dst2"), dir.filePath(QStringLiteral("s7_dst2.sqlite")));
        const auto abortReport = quesail::runMigrationTask(srcProfile, dstProfile2, plan, opts);
        QCOMPARE(abortReport.objects.size(), report.objects.size());
        bool foundTriggerInAbort = false;
        for (const auto &r : abortReport.objects) {
            QVERIFY2(r.status != QLatin1String("running"), qPrintable(r.objectKey));
            if (r.kind == quesail::MigrationObjectKind::Trigger) {
                foundTriggerInAbort = true;
                QCOMPARE(r.status, QStringLiteral("skipped"));
            }
        }
        QVERIFY(foundTriggerInAbort);
    }

    void previewSwitchingAndDiagnosticCopyBundle() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("prev-src"), QStringLiteral("PrevSrc"), dir.filePath(QStringLiteral("p_src.sqlite")));
        const auto dstProfile = makeSqliteProfile(
            QStringLiteral("prev-dst"), QStringLiteral("PrevDst"), dir.filePath(QStringLiteral("p_dst.sqlite")));
        {
            auto sDb = quesail::connectDatabase(srcProfile);
            execDef(*sDb, QStringLiteral("CREATE TABLE AlphaTbl (Id INTEGER PRIMARY KEY, Name TEXT)"));
            execDef(*sDb, QStringLiteral("CREATE INDEX idx_Alpha_Name ON AlphaTbl(Name)"));
            execDef(*sDb, QStringLiteral("CREATE VIEW v_Alpha AS SELECT Id, Name FROM AlphaTbl"));
        }

        QVector<quesail::ConnectionProfile> profiles = {srcProfile, dstProfile};
        auto authenticate = [&profiles](const QString &id) -> std::optional<quesail::ConnectionProfile> {
            for (const auto &p : profiles) {
                if (p.id == id)
                    return p;
            }
            return std::nullopt;
        };

        DataTransferPane pane(&profiles, authenticate, dir.path());
        pane.openTaskDetailById({});
        pane.setSourceSelection(srcProfile.id, QStringLiteral("main"));
        pane.setTargetSelection(dstProfile.id, QStringLiteral("main"));

        // Verify default identifier case policy combobox selects Preserve.
        auto *caseCombo = pane.findChild<QComboBox *>(QStringLiteral("transferIdentifierCasePolicy"));
        QVERIFY(caseCombo != nullptr);
        QCOMPARE(caseCombo->currentData().toInt(), static_cast<int>(quesail::IdentifierCasePolicy::Preserve));

        auto *planBtn = pane.findChild<QToolButton *>(QStringLiteral("transferPlanObjects"));
        QVERIFY(planBtn != nullptr);
        planBtn->click();

        auto *previewList = pane.findChild<QTableView *>(QStringLiteral("transferPreviewObjectList"));
        QVERIFY(previewList != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(previewList->model() && previewList->model()->rowCount() >= 3, 5000);

        auto *targetEditor = pane.findChild<SqlEditor *>(QStringLiteral("transferTargetDdlEditor"));
        auto *sourceEditor = pane.findChild<SqlEditor *>(QStringLiteral("transferSourceDdlEditor"));
        auto *copyDiagBtn = pane.findChild<QToolButton *>(QStringLiteral("transferCopyPreviewDiagnostic"));
        QVERIFY(targetEditor != nullptr);
        QVERIFY(sourceEditor != nullptr);
        QVERIFY(copyDiagBtn != nullptr);

        QSet<QString> distinctDdls;
        const int rowCount = previewList->model()->rowCount();
        for (int r = 0; r < rowCount; ++r) {
            previewList->selectRow(r);
            QCoreApplication::processEvents();
            const QString ddlText = targetEditor->textSnapshot().trimmed();
            if (!ddlText.isEmpty())
                distinctDdls.insert(ddlText);
            // Column 2 is status text; switching through objects must NOT falsely set "已人工编辑".
            const QString statusText = previewList->model()->data(previewList->model()->index(r, 2)).toString();
            QVERIFY2(statusText != QLatin1String("已人工编辑"),
                     qPrintable(QStringLiteral("Row %1 spuriously flagged ManuallyEdited").arg(r)));
        }
        // Switching objects updated targetDdlEditor_ across distinct objects rather than staying stuck on row 0.
        QVERIFY2(distinctDdls.size() >= 3, qPrintable(QString::number(distinctDdls.size())));

        // Verify one-click diagnostic copy bundle captures object, reason, Source DDL, and Target DDL.
        previewList->selectRow(0);
        QCoreApplication::processEvents();
        QApplication::clipboard()->clear();
        copyDiagBtn->click();
        const QString copied = QApplication::clipboard()->text();
        QVERIFY2(copied.contains(QStringLiteral("=== Quesail 跨库迁移诊断信息 ===")), qPrintable(copied));
        QVERIFY2(copied.contains(QStringLiteral("--- 源库 DDL ---")), qPrintable(copied));
        QVERIFY2(copied.contains(QStringLiteral("--- 目标库 DDL ---")), qPrintable(copied));
        QVERIFY2(copied.contains(QStringLiteral("原因：")), qPrintable(copied));
    }

    void failedObjectDiagnosticExportSingleAndAll() {
        quesail::MigrationTaskPlan plan;
        plan.taskId = QStringLiteral("mig-export-diag-test");
        plan.targetSchema = QStringLiteral("TESTAAA");

        // 1. Table object with FK sub-object having NO independent sourceDdl (must fall back to parent table + DDL)
        quesail::MigrationObjectPlan ordersTbl;
        ordersTbl.objectKey = QStringLiteral("table:sales:orders");
        ordersTbl.schema = QStringLiteral("sales");
        ordersTbl.name = QStringLiteral("orders");
        ordersTbl.targetName = QStringLiteral("ORDERS");
        ordersTbl.kind = quesail::MigrationObjectKind::Table;
        ordersTbl.sourceDdl = QStringLiteral("CREATE TABLE [sales].[orders] (\n  [order_id] INT NOT NULL PRIMARY KEY,\n  [customer_id] INT NOT NULL\n)");
        ordersTbl.convertedDdl = QStringLiteral("CREATE TABLE \"TESTAAA\".\"ORDERS\" (\n  \"ORDER_ID\" INT NOT NULL,\n  \"CUSTOMER_ID\" INT NOT NULL\n)");
        ordersTbl.previewInsertSql = QStringLiteral("INSERT INTO \"TESTAAA\".\"ORDERS\" (\"ORDER_ID\", \"CUSTOMER_ID\") VALUES (?, ?)");

        quesail::TableSubObjectPlan fkSub;
        fkSub.objectKey = QStringLiteral("fk:sales:orders:fk_orders_customer");
        fkSub.parentTableKey = ordersTbl.objectKey;
        fkSub.schema = QStringLiteral("sales");
        fkSub.tableName = QStringLiteral("orders");
        fkSub.name = QStringLiteral("fk_orders_customer");
        fkSub.targetName = QStringLiteral("FK_ORDERS_CUSTOMER");
        fkSub.kind = quesail::MigrationObjectKind::ForeignKey;
        fkSub.sourceDdl.clear(); // No independent source DDL -> should emit parent Table + parent DDL
        fkSub.convertedDdl = QStringLiteral("ALTER TABLE \"TESTAAA\".\"ORDERS\" ADD CONSTRAINT \"FK_ORDERS_CUSTOMER\" FOREIGN KEY (\"CUSTOMER_ID\") REFERENCES \"TESTAAA\".\"CUSTOMERS\" (\"CUSTOMER_ID\")");
        fkSub.conversionStatus = quesail::DdlConversionStatus::AutoSuccess;
        ordersTbl.subObjects.push_back(fkSub);

        // 2. Procedure object that cannot be auto-converted ("不能转换") with conversion notes
        quesail::MigrationObjectPlan procObj;
        procObj.objectKey = QStringLiteral("procedure:sales:usp_create_order");
        procObj.schema = QStringLiteral("sales");
        procObj.name = QStringLiteral("usp_create_order");
        procObj.targetName = QStringLiteral("USP_CREATE_ORDER");
        procObj.kind = quesail::MigrationObjectKind::Procedure;
        procObj.sourceDdl = QStringLiteral("CREATE PROCEDURE [sales].[usp_create_order] @OrderItemList [sales].[OrderItemList] READONLY AS BEGIN SELECT 1; END");
        procObj.convertedDdl.clear();
        procObj.conversionStatus = quesail::DdlConversionStatus::ManualRequired;
        procObj.conversionNotes = {QStringLiteral("不支持表值参数 (TVP READONLY)，需人工改写为达梦临时表或游标参数")};

        plan.objects.push_back(ordersTbl);
        plan.objects.push_back(procObj);

        QVector<quesail::MigrationErrorRecord> errors;
        {
            quesail::MigrationErrorRecord e;
            e.objectKey = fkSub.objectKey;
            e.schema = QStringLiteral("sales");
            e.objectName = QStringLiteral("orders.fk_orders_customer");
            e.kind = quesail::MigrationObjectKind::ForeignKey;
            e.phase = quesail::MigrationPhase::ConstraintAdd;
            e.category = quesail::MigrationErrorCategory::MissingDependency;
            e.failedSql = fkSub.convertedDdl;
            e.errorCode = QStringLiteral("-2103");
            e.rawMessage = QStringLiteral("引用表 CUSTOMERS 尚未就绪");
            errors.push_back(e);
        }
        {
            quesail::MigrationErrorRecord e;
            e.objectKey = procObj.objectKey;
            e.schema = QStringLiteral("sales");
            e.objectName = QStringLiteral("usp_create_order");
            e.kind = quesail::MigrationObjectKind::Procedure;
            e.phase = quesail::MigrationPhase::RoutineCompile;
            e.category = quesail::MigrationErrorCategory::Syntax;
            e.failedSql = QStringLiteral("-- fallback SQL attempt\nCREATE PROCEDURE \"TESTAAA\".\"USP_CREATE_ORDER\" AS BEGIN NULL; END;");
            e.rawMessage = QStringLiteral("第 3 行 [@] 附近出现语法错误");
            errors.push_back(e);
        }
        {
            quesail::MigrationErrorRecord e;
            e.objectKey = QStringLiteral("data:sales:orders");
            e.schema = QStringLiteral("sales");
            e.objectName = QStringLiteral("orders");
            e.kind = quesail::MigrationObjectKind::TableData;
            e.phase = quesail::MigrationPhase::DataInsert;
            e.category = quesail::MigrationErrorCategory::UniqueOrPkConflict;
            e.failedSql = ordersTbl.previewInsertSql;
            e.rawMessage = QStringLiteral("违反唯一性约束");
            errors.push_back(e);
        }

        quesail::FailedObjectExportContext ctx;
        ctx.sourceDriver = quesail::DatabaseKind::SQLServer;
        ctx.sourceVersion = QStringLiteral("16.0.4150");
        ctx.targetDriver = quesail::DatabaseKind::Dameng;
        ctx.targetVersion = QStringLiteral("8.1.3.140");

        // Export ALL failed objects
        const QString allSql = quesail::exportFailedObjectsSql(plan, errors, {}, ctx);
        QVERIFY2(allSql.contains(QStringLiteral("SQL Server 16.0.4150")), qPrintable(allSql));
        QVERIFY2(allSql.contains(QStringLiteral("达梦 DM8 8.1.3.140")), qPrintable(allSql));
        QVERIFY2(allSql.contains(QStringLiteral("对象类型: 外键")), qPrintable(allSql));
        QVERIFY2(allSql.contains(QStringLiteral("对象类型: 存储过程")), qPrintable(allSql));
        QVERIFY2(allSql.contains(QStringLiteral("对象类型: 表数据")), qPrintable(allSql));
        QVERIFY2(allSql.contains(QStringLiteral("(源对象无独立 DDL 语句)")), qPrintable(allSql));
        QVERIFY2(allSql.contains(QStringLiteral("所属父对象: 表 sales.orders")), qPrintable(allSql));
        QVERIFY2(allSql.contains(QStringLiteral("[父对象源库 DDL]")), qPrintable(allSql));
        QVERIFY2(allSql.contains(QStringLiteral("CREATE TABLE [sales].[orders]")), qPrintable(allSql));
        QVERIFY2(allSql.contains(QStringLiteral("不能转换（目标库不支持或无直接等价语法）")), qPrintable(allSql));
        QVERIFY2(allSql.contains(QStringLiteral("不支持表值参数 (TVP READONLY)")), qPrintable(allSql));
        QVERIFY2(allSql.contains(QStringLiteral("ALTER TABLE \"TESTAAA\".\"ORDERS\" ADD CONSTRAINT \"FK_ORDERS_CUSTOMER\"")), qPrintable(allSql));
        QVERIFY2(allSql.contains(QStringLiteral("INSERT INTO \"TESTAAA\".\"ORDERS\"")), qPrintable(allSql));

        // Single-object export: only procedure, must omit FK and TableData
        const QString singleProc = quesail::exportFailedObjectsSql(plan, errors, {procObj.objectKey}, ctx);
        QVERIFY(singleProc.contains(QStringLiteral("单对象导出（共 1 个对象）")));
        QVERIFY(singleProc.contains(QStringLiteral("usp_create_order")));
        QVERIFY(singleProc.contains(QStringLiteral("不能转换")));
        QVERIFY(singleProc.contains(QStringLiteral("CREATE PROCEDURE [sales].[usp_create_order]")));
        QVERIFY(singleProc.contains(QStringLiteral("CREATE PROCEDURE \"TESTAAA\".\"USP_CREATE_ORDER\"")));
        QVERIFY(!singleProc.contains(QStringLiteral("fk_orders_customer")));
        QVERIFY(!singleProc.contains(QStringLiteral("违反唯一性约束")));

        // UI smoke: verify export-all and export-single buttons exist on DataTransferPane
        QTemporaryDir uiDir;
        QVERIFY(uiDir.isValid());
        const QVector<quesail::ConnectionProfile> profiles;
        DataTransferPane pane(&profiles, {}, uiDir.path());
        QVERIFY(pane.findChild<QWidget *>(QStringLiteral("transferExportFailedSql")) != nullptr);
        QVERIFY(pane.findChild<QWidget *>(QStringLiteral("transferExportSingleFailedSql")) != nullptr);
        QVERIFY(pane.findChild<QWidget *>(QStringLiteral("transferExportReportSingleError")) != nullptr);
    }

    void identifierCasePreserveOverridesStalePlanTargetDefault() {
        QCOMPARE(quesail::identifierCasePolicyFromKey(QString{}), quesail::IdentifierCasePolicy::Preserve);
        QCOMPARE(quesail::identifierCasePolicyFromKey(QStringLiteral("preserve")), quesail::IdentifierCasePolicy::Preserve);
        QCOMPARE(quesail::identifierCasePolicyFromKey(QStringLiteral("target_default")),
                 quesail::IdentifierCasePolicy::TargetDefault);

        // 1. Switching TargetDefault -> Preserve on Dameng target restores original mixed/lowercase names.
        quesail::ConnectionProfile srcFake;
        srcFake.driver = quesail::DatabaseKind::SQLServer;
        srcFake.database = QStringLiteral("sales");
        quesail::ConnectionProfile dmFake;
        dmFake.driver = quesail::DatabaseKind::Dameng;
        dmFake.database = QStringLiteral("testaaa");

        quesail::MigrationTaskPlan dmPlan;
        dmPlan.targetSchema = QStringLiteral("testaaa");
        for (const auto &entry : {
                 qMakePair(quesail::MigrationObjectKind::Sequence, QStringLiteral("shipment_number_seq")),
                 qMakePair(quesail::MigrationObjectKind::Type, QStringLiteral("OrderItemList")),
                 qMakePair(quesail::MigrationObjectKind::Table, QStringLiteral("customers")),
                 qMakePair(quesail::MigrationObjectKind::Table, QStringLiteral("order_archive")),
             }) {
            quesail::MigrationObjectPlan obj;
            obj.kind = entry.first;
            obj.schema = QStringLiteral("sales");
            obj.name = entry.second;
            obj.targetName = entry.second.toUpper();
            obj.objectKey = QStringLiteral("%1:sales:%2").arg(quesail::migrationObjectKindKey(entry.first), entry.second);
            if (entry.first == quesail::MigrationObjectKind::Table) {
                quesail::TableColumn pk;
                pk.name = QStringLiteral("CUSTOMER_ID");
                pk.originalName = QStringLiteral("customer_id");
                pk.type = QStringLiteral("INT");
                pk.primaryKey = 1;
                dmPlan.objects.push_back(obj);
                dmPlan.objects.back().tablePlan.targetDefinition.columns.push_back(pk);
                quesail::TableObject idx;
                idx.kind = quesail::TableObjectKind::Index;
                idx.name = QStringLiteral("IDX_CUSTOMERS_NAME");
                idx.originalName = QStringLiteral("idx_customers_name");
                idx.columns = {QStringLiteral("CUSTOMER_ID")};
                dmPlan.objects.back().tablePlan.targetDefinition.objects.push_back(idx);
            } else {
                dmPlan.objects.push_back(obj);
            }
        }

        quesail::applyIdentifierCaseAndSchemaPolicy(
            srcFake, dmFake, dmPlan, quesail::IdentifierCasePolicy::TargetDefault, false);
        QCOMPARE(dmPlan.objects[0].targetName, QStringLiteral("SHIPMENT_NUMBER_SEQ"));
        QCOMPARE(dmPlan.objects[1].targetName, QStringLiteral("ORDERITEMLIST"));
        QCOMPARE(dmPlan.objects[2].targetName, QStringLiteral("CUSTOMERS"));

        quesail::applyIdentifierCaseAndSchemaPolicy(
            srcFake, dmFake, dmPlan, quesail::IdentifierCasePolicy::Preserve, false);
        QCOMPARE(dmPlan.objects[0].targetName, QStringLiteral("shipment_number_seq"));
        QCOMPARE(dmPlan.objects[1].targetName, QStringLiteral("OrderItemList"));
        QCOMPARE(dmPlan.objects[2].targetName, QStringLiteral("customers"));
        QCOMPARE(dmPlan.objects[3].targetName, QStringLiteral("order_archive"));
        QCOMPARE(dmPlan.objects[2].tablePlan.targetDefinition.columns[0].name, QStringLiteral("customer_id"));
        QCOMPARE(dmPlan.objects[2].tablePlan.targetDefinition.objects[0].name, QStringLiteral("idx_customers_name"));

        // 2. Execution options Preserve must NOT be overridden by stale plan.identifierCasePolicy = TargetDefault.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("case-src"), QStringLiteral("CaseSrc"), dir.filePath(QStringLiteral("case_src.sqlite")));
        const auto dstProfile = makeSqliteProfile(
            QStringLiteral("case-dst"), QStringLiteral("CaseDst"), dir.filePath(QStringLiteral("case_dst.sqlite")));
        {
            auto sDb = quesail::connectDatabase(srcProfile);
            execDef(*sDb, QStringLiteral("CREATE TABLE customers (customer_id INTEGER PRIMARY KEY, full_name TEXT)"));
            execDef(*sDb, QStringLiteral("CREATE TABLE OrderItemList (OrderId INTEGER PRIMARY KEY, ItemTitle TEXT)"));
            execSql(*sDb, QStringLiteral("INSERT INTO customers VALUES (1, 'Alice')"));
            execSql(*sDb, QStringLiteral("INSERT INTO OrderItemList VALUES (10, 'Pen')"));
        }

        quesail::MigrationTaskPlan plan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, dstProfile, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);
        // Simulate stale plan state whose targetName & policy were previously saved as TargetDefault uppercase.
        plan.identifierCasePolicy = quesail::IdentifierCasePolicy::TargetDefault;
        for (auto &obj : plan.objects)
            obj.targetName = obj.name.toUpper();

        quesail::MigrationExecutionOptions opts;
        opts.identifierCasePolicy = quesail::IdentifierCasePolicy::Preserve;
        opts.workerThreads = 1;
        const auto rep = quesail::runMigrationTask(srcProfile, dstProfile, plan, opts);
        QVERIFY2(rep.errors.isEmpty(), qPrintable(rep.errors.isEmpty() ? QString{} : rep.errors.first().rawMessage));
        QCOMPARE(plan.identifierCasePolicy, quesail::IdentifierCasePolicy::Preserve);
        for (const auto &obj : plan.objects)
            QCOMPARE(obj.targetName, obj.name);

        auto dDb = quesail::connectDatabase(dstProfile);
        const auto res = dDb->execute(
            QStringLiteral("SELECT name FROM sqlite_master WHERE type='table' ORDER BY name"),
            {20, 4096, 256}, quesail::cancellation());
        QVERIFY(res.error.isEmpty());
        QStringList tables;
        for (const auto &r : res.rows)
            tables.append(r.value(0).toString());
        QVERIFY2(tables.contains(QStringLiteral("customers")), qPrintable(tables.join(QLatin1Char(','))));
        QVERIFY2(tables.contains(QStringLiteral("OrderItemList")), qPrintable(tables.join(QLatin1Char(','))));
    }

    void sampledDiffDetailsTypesQueryAndExport() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("sdiff-src"), QStringLiteral("DiffSrc"), dir.filePath(QStringLiteral("sdiff_src.sqlite")));
        const auto dstProfile = makeSqliteProfile(
            QStringLiteral("sdiff-dst"), QStringLiteral("DiffDst"), dir.filePath(QStringLiteral("sdiff_dst.sqlite")));
        {
            auto sDb = quesail::connectDatabase(srcProfile);
            execDef(*sDb, QStringLiteral(
                "CREATE TABLE sales_orders ("
                "id INTEGER PRIMARY KEY, created_at TEXT NOT NULL, amount REAL NOT NULL, note TEXT NOT NULL)"));
            execSql(*sDb, QStringLiteral(
                "INSERT INTO sales_orders VALUES "
                "(1, '2026-12-11 14:35:58', 100.00, 'same'), "
                "(2, '2026-12-11 14:35:58.120000', 200.50, 'same2'), "
                "(3, '2026-12-11 14:35:58.123000', 10.50, 'alpha'), "
                "(4, '2026-12-11 15:00:00', 50.00, 'missing-target')"));
        }
        {
            auto dDb = quesail::connectDatabase(dstProfile);
            execDef(*dDb, QStringLiteral(
                "CREATE TABLE sales_orders ("
                "id INTEGER PRIMARY KEY, created_at TEXT NOT NULL, amount REAL NOT NULL, note TEXT NOT NULL)"));
            execSql(*dDb, QStringLiteral(
                "INSERT INTO sales_orders VALUES "
                "(1, '2026-12-11 14:35:58.000000', 100.00, 'same'), "
                "(2, '2026-12-11 14:35:58.12', 200.50, 'same2'), "
                "(3, '2026-12-11 14:35:58.456000', 10.99, 'beta')"));
        }

        quesail::MigrationTaskPlan plan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, dstProfile, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);
        QVERIFY(!plan.objects.isEmpty());
        for (auto &obj : plan.objects) {
            if (obj.kind == quesail::MigrationObjectKind::Table && obj.name == QStringLiteral("sales_orders")) {
                auto &maps = obj.tablePlan.columnMappings;
                QCOMPARE(maps.size(), 4);
                maps[0].sourceType = QStringLiteral("INT");
                maps[0].targetType = QStringLiteral("INTEGER");
                maps[1].sourceType = QStringLiteral("DATETIME");
                maps[1].targetType = QStringLiteral("TIMESTAMP(6)");
                maps[2].sourceType = QStringLiteral("DECIMAL(10,2)");
                maps[2].targetType = QStringLiteral("NUMERIC(10,2)");
                maps[3].sourceType = QStringLiteral("VARCHAR(50)");
                maps[3].targetType = QStringLiteral("NVARCHAR(100)");
            }
        }

        const auto ver = quesail::runPostMigrationVerification(srcProfile, dstProfile, plan, 20);
        QCOMPARE(ver.sampledDiffs.size(), 1);
        const auto &diff = ver.sampledDiffs.first();
        QCOMPARE(diff.sampledRows, 4);
        // Rows 1 & 2 match after fractional-zero normalization; rows 3 & 4 mismatch.
        QCOMPARE(diff.mismatchedRows, 2);
        QCOMPARE(diff.sourceTableName, QStringLiteral("sales_orders"));
        QVERIFY(diff.sourceSampleSql.contains(QStringLiteral("SELECT"), Qt::CaseInsensitive));
        QCOMPARE(diff.columnTypes.size(), 4);
        QCOMPARE(diff.columnTypes[1].sourceColumnType, QStringLiteral("DATETIME"));
        QCOMPARE(diff.columnTypes[1].targetColumnType, QStringLiteral("TIMESTAMP(6)"));
        // Row 3 has 3 mismatched columns + Row 4 missing_in_target = 4 detail items total.
        QCOMPARE(diff.details.size(), 4);
        QCOMPARE(diff.details[0].sourceColumnName, QStringLiteral("created_at"));
        QCOMPARE(diff.details[0].sourceColumnType, QStringLiteral("DATETIME"));
        QCOMPARE(diff.details[0].targetColumnType, QStringLiteral("TIMESTAMP(6)"));
        QVERIFY(diff.details[0].sourceLookupSql.contains(QStringLiteral("SELECT")));
        QVERIFY(diff.details[0].targetLookupSql.contains(QStringLiteral("SELECT")));
        QCOMPARE(diff.details[1].sourceColumnName, QStringLiteral("amount"));
        QCOMPARE(diff.details[2].sourceColumnName, QStringLiteral("note"));
        QCOMPARE(diff.details[3].reason, QStringLiteral("missing_in_target"));

        quesail::FailedObjectExportContext ctx;
        ctx.sourceDriver = quesail::DatabaseKind::SQLServer;
        ctx.sourceVersion = QStringLiteral("16.0.4150");
        ctx.targetDriver = quesail::DatabaseKind::Dameng;
        ctx.targetVersion = QStringLiteral("8.1.3.140");

        const QString reportSingle = quesail::exportSampledDataDiffReport(plan, ver.sampledDiffs, 0, ctx);
        const QString reportAll = quesail::exportSampledDataDiffReport(plan, ver.sampledDiffs, -1, ctx);
        for (const QString &repText : {reportSingle, reportAll}) {
            QVERIFY2(repText.contains(QStringLiteral("SQL Server 16.0.4150")), qPrintable(repText));
            QVERIFY2(repText.contains(QStringLiteral("达梦 DM8 8.1.3.140")), qPrintable(repText));
            QVERIFY2(repText.contains(QStringLiteral("源库抽样查询方式")), qPrintable(repText));
            QVERIFY2(repText.contains(QStringLiteral("DATETIME")), qPrintable(repText));
            QVERIFY2(repText.contains(QStringLiteral("TIMESTAMP(6)")), qPrintable(repText));
            QVERIFY2(repText.contains(QStringLiteral("DECIMAL(10,2)")), qPrintable(repText));
            QVERIFY2(repText.contains(QStringLiteral("NUMERIC(10,2)")), qPrintable(repText));
            QVERIFY2(repText.contains(QStringLiteral("alpha")), qPrintable(repText));
            QVERIFY2(repText.contains(QStringLiteral("beta")), qPrintable(repText));
            QVERIFY2(repText.contains(QStringLiteral("源库核对查询 SQL:")), qPrintable(repText));
            QVERIFY2(repText.contains(QStringLiteral("目标库核对查询 SQL:")), qPrintable(repText));
        }

        // JSON persistence round-trip preserves sampledDiffs details, columnTypes & sourceSampleSql.
        quesail::MigrationTaskRecord rec;
        rec.taskId = QStringLiteral("task-sample-diff");
        rec.title = QStringLiteral("抽样差异持久化测试");
        rec.report.verification = ver;
        QString errMsg;
        QVERIFY2(quesail::saveMigrationTask(dir.path(), rec, &errMsg), qPrintable(errMsg));
        quesail::MigrationTaskRecord loaded;
        QVERIFY(quesail::loadMigrationTask(dir.path(), rec.taskId, loaded));
        QCOMPARE(loaded.report.verification.sampledDiffs.size(), 1);
        QCOMPARE(loaded.report.verification.sampledDiffs[0].columnTypes.size(), 4);
        QCOMPARE(loaded.report.verification.sampledDiffs[0].details.size(), 4);
        QCOMPARE(loaded.report.verification.sampledDiffs[0].sourceSampleSql, diff.sourceSampleSql);

        // UI smoke: verify detail inspector and copy/export buttons exist and follow UI conventions.
        QTemporaryDir uiDir;
        QVERIFY(uiDir.isValid());
        const QVector<quesail::ConnectionProfile> profiles;
        DataTransferPane pane(&profiles, {}, uiDir.path());
        auto *detailView = pane.findChild<QPlainTextEdit *>(QStringLiteral("transferVerifySampleDetail"));
        QVERIFY(detailView != nullptr);
        QVERIFY(detailView->isReadOnly());
        QVERIFY(detailView->textInteractionFlags() & Qt::TextSelectableByMouse);
        for (const QString &btnName : {
                 QStringLiteral("transferCopySampleDiff"),
                 QStringLiteral("transferExportSingleSampleDiff"),
                 QStringLiteral("transferExportAllSampleDiff"),
             }) {
            auto *btn = pane.findChild<QAbstractButton *>(btnName);
            QVERIFY2(btn != nullptr, qPrintable(btnName));
            QVERIFY2(!btn->text().contains(QStringLiteral("...")), qPrintable(btn->text()));
            QVERIFY2(!btn->text().contains(QStringLiteral("…")), qPrintable(btn->text()));
        }
    }

    void taskListMultiSelectBatchDelete() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QVector<quesail::ConnectionProfile> profiles;
        DataTransferPane pane(&profiles, {}, dir.path());

        const QString id1 = pane.createTaskWithTitle(QStringLiteral("批量任务-Alpha"));
        const QString id2 = pane.createTaskWithTitle(QStringLiteral("批量任务-Beta"));
        const QString id3 = pane.createTaskWithTitle(QStringLiteral("批量任务-Gamma"));
        const QString id4 = pane.createTaskWithTitle(QStringLiteral("批量任务-Delta"));
        QVERIFY(!id1.isEmpty());
        QVERIFY(!id2.isEmpty());
        QVERIFY(!id3.isEmpty());
        QVERIFY(!id4.isEmpty());

        auto *table = pane.findChild<QTableView *>(QStringLiteral("transferTaskListTable"));
        QVERIFY(table != nullptr);
        QCOMPARE(table->selectionMode(), QAbstractItemView::ExtendedSelection);
        QAbstractItemModel *model = table->model();
        QVERIFY(model != nullptr);
        QCOMPARE(model->rowCount(), 4);

        for (const QString &btnName : {
                 QStringLiteral("transferTaskListSelectAllBtn"),
                 QStringLiteral("transferTaskListClearSelBtn"),
                 QStringLiteral("transferTaskListDeleteBtn"),
             }) {
            auto *btn = pane.findChild<QAbstractButton *>(btnName);
            QVERIFY2(btn != nullptr, qPrintable(btnName));
            QVERIFY2(!btn->text().contains(QStringLiteral("...")), qPrintable(btn->text()));
            QVERIFY2(!btn->text().contains(QStringLiteral("…")), qPrintable(btn->text()));
        }

        // Check two rows using Qt::CheckStateRole on col 0 and verify delete button text updates dynamically.
        QVERIFY(model->setData(model->index(0, 0), Qt::Checked, Qt::CheckStateRole));
        QVERIFY(model->setData(model->index(1, 0), Qt::Checked, Qt::CheckStateRole));
        auto *delBtn = pane.findChild<QAbstractButton *>(QStringLiteral("transferTaskListDeleteBtn"));
        QVERIFY(delBtn != nullptr);
        QVERIFY(delBtn->isEnabled());
        QVERIFY2(delBtn->text().contains(QStringLiteral("2")), qPrintable(delBtn->text()));

        // Select-all and clear-selection buttons toggle all visible checkboxes cleanly.
        auto *selAllBtn = pane.findChild<QAbstractButton *>(QStringLiteral("transferTaskListSelectAllBtn"));
        auto *clearSelBtn = pane.findChild<QAbstractButton *>(QStringLiteral("transferTaskListClearSelBtn"));
        selAllBtn->click();
        QVERIFY2(delBtn->text().contains(QStringLiteral("4")), qPrintable(delBtn->text()));
        clearSelBtn->click();
        QCOMPARE(model->data(model->index(0, 0), Qt::CheckStateRole).toInt(), static_cast<int>(Qt::Unchecked));

        // Batch delete two tasks (including whichever is active), keeping remaining two.
        QString err;
        const int deletedCount = pane.deleteTasksByIds({id1, id3, id1}, &err);
        QCOMPARE(deletedCount, 2);
        QVERIFY2(err.isEmpty(), qPrintable(err));
        QCOMPARE(model->rowCount(), 2);

        const QString taskDir = QDir(dir.path()).filePath(QStringLiteral("migration-tasks"));
        QVERIFY(!QFileInfo::exists(QDir(taskDir).filePath(id1 + QStringLiteral(".json"))));
        QVERIFY(!QFileInfo::exists(QDir(taskDir).filePath(id3 + QStringLiteral(".json"))));
        QVERIFY(QFileInfo::exists(QDir(taskDir).filePath(id2 + QStringLiteral(".json"))));
        QVERIFY(QFileInfo::exists(QDir(taskDir).filePath(id4 + QStringLiteral(".json"))));
    }

    void detailedReportAnalysisTimingStorageAndDashboard() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("rpt-src"), QStringLiteral("RptSrc"), dir.filePath(QStringLiteral("rpt_src.sqlite")));
        const auto dstProfile = makeSqliteProfile(
            QStringLiteral("rpt-dst"), QStringLiteral("RptDst"), dir.filePath(QStringLiteral("rpt_dst.sqlite")));
        {
            auto sDb = quesail::connectDatabase(srcProfile);
            execDef(*sDb, QStringLiteral(
                "CREATE TABLE parents (pid INTEGER PRIMARY KEY, pname TEXT NOT NULL)"));
            execDef(*sDb, QStringLiteral(
                "CREATE TABLE children ("
                "cid INTEGER PRIMARY KEY, pid INTEGER NOT NULL REFERENCES parents(pid), title TEXT)"));
            execDef(*sDb, QStringLiteral("CREATE INDEX idx_children_pid ON children(pid)"));
            execSql(*sDb, QStringLiteral("INSERT INTO parents VALUES (1, 'P1'), (2, 'P2')"));
            execSql(*sDb, QStringLiteral("INSERT INTO children VALUES (10, 1, 'C1'), (11, 2, 'C2')"));
        }

        quesail::MigrationTaskPlan plan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, dstProfile, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);
        quesail::MigrationExecutionOptions opts;
        opts.splitTableConstraints = true;
        opts.workerThreads = 1;
        opts.sampleVerifyRows = 20;
        const quesail::MigrationTaskReport report = quesail::runMigrationTask(srcProfile, dstProfile, plan, opts);

        QVERIFY2(report.errors.isEmpty(), qPrintable(report.errors.isEmpty() ? QString{} : report.errors.first().rawMessage));
        QVERIFY(report.stepElapsedMs.contains(QStringLiteral("S4")));
        QVERIFY(report.stepElapsedMs.contains(QStringLiteral("S5")));
        QVERIFY(report.stepElapsedMs.contains(QStringLiteral("S6")));
        QVERIFY(report.stepElapsedMs.contains(QStringLiteral("S6_INDEX")));
        QVERIFY(report.stepElapsedMs.contains(QStringLiteral("S6_CONSTRAINT")));
        QVERIFY(report.stepElapsedMs.contains(QStringLiteral("S6_FK")));
        QVERIFY(report.stepElapsedMs.contains(QStringLiteral("S7")));
        QVERIFY(report.targetTotalBytes > 0);
        QVERIFY(report.sourceTotalBytes > 0);

        const quesail::MigrationReportAnalysis analysis = quesail::analyzeMigrationReport(report);
        QVERIFY(analysis.totalItems >= 5);
        QVERIFY(analysis.schemaObjectCount >= 3);
        QCOMPARE(analysis.createdObjectCount, analysis.schemaObjectCount);
        QCOMPARE(analysis.dataTableCount, 2);
        QCOMPARE(analysis.migratedRows, qint64(4));
        QCOMPARE(analysis.failedCount, 0);
        QVERIFY(analysis.healthScore >= 90);
        QCOMPARE(analysis.healthGrade, QStringLiteral("优秀"));
        QVERIFY(!analysis.executiveSummary.isEmpty());
        QCOMPARE(analysis.phaseTimings.size(), 6);
        QVERIFY(analysis.targetTotalBytes > 0);
        QVERIFY(!analysis.slowestObjects.isEmpty());
        for (int i = 1; i < analysis.slowestObjects.size(); ++i)
            QVERIFY(analysis.slowestObjects[i - 1].elapsedMs >= analysis.slowestObjects[i].elapsedMs);

        // Synthetic report with a warning & failed item triggers issue analysis + lower health score.
        quesail::MigrationTaskReport mixed = report;
        mixed.objects[0].status = QStringLiteral("warning");
        quesail::MigrationErrorRecord errRec;
        errRec.objectKey = QStringLiteral("view:main:v_bad");
        errRec.objectName = QStringLiteral("v_bad");
        errRec.category = quesail::MigrationErrorCategory::Syntax;
        errRec.rawMessage = QStringLiteral("syntax error");
        mixed.errors.push_back(errRec);
        mixed.errorCategoryCounts[quesail::MigrationErrorCategory::Syntax] = 1;
        const quesail::MigrationReportAnalysis mixedAnalysis = quesail::analyzeMigrationReport(mixed);
        QVERIFY(mixedAnalysis.healthScore < analysis.healthScore);
        QVERIFY(!mixedAnalysis.issues.isEmpty());

        // HTML report contains rich analysis sections & storage/index/FK timing breakdowns.
        const QString html = quesail::renderMigrationReportHtml(report);
        QVERIFY2(html.contains(QStringLiteral("迁移健康度评分")), qPrintable(html.left(400)));
        QVERIFY(html.contains(QStringLiteral("加索引耗时 (S6)")));
        QVERIFY(html.contains(QStringLiteral("加约束与外键耗时 (S6)")));
        QVERIFY(html.contains(QStringLiteral("迁移后目标占用空间")));
        QVERIFY(html.contains(QStringLiteral("最慢对象耗时排行")));
        QVERIFY(html.contains(QStringLiteral("逐对象迁移与耗时明细")));

        // UI Dashboard & DataTransferPane integration smoke + QPainter paint verification
        MigrationReportDashboard dash;
        dash.resize(960, 720);
        dash.setReport(mixed);
        const QPixmap rendered = dash.grab();
        QVERIFY(!rendered.isNull());

        QVERIFY(dash.findChild<QWidget *>(QStringLiteral("transferReportHealthGauge")) != nullptr);
        QVERIFY(dash.findChild<QWidget *>(QStringLiteral("transferReportStatusDonut")) != nullptr);
        QVERIFY(dash.findChild<QWidget *>(QStringLiteral("transferReportPhaseBarChart")) != nullptr);
        QVERIFY(dash.findChild<QWidget *>(QStringLiteral("transferReportKindStackedChart")) != nullptr);
        QVERIFY(dash.findChild<QWidget *>(QStringLiteral("transferReportSlowestBarChart")) != nullptr);
        QVERIFY(dash.findChild<QWidget *>(QStringLiteral("transferReportStorageBarChart")) != nullptr);
        auto *issuesTbl = dash.findChild<QTableWidget *>(QStringLiteral("transferReportIssuesTable"));
        QVERIFY(issuesTbl != nullptr && issuesTbl->rowCount() >= 1);
        auto *timingTbl = dash.findChild<QTableWidget *>(QStringLiteral("transferReportObjectTimingTable"));
        QVERIFY(timingTbl != nullptr && timingTbl->rowCount() == mixed.objects.size());

        auto *dashMenuBtn = dash.findChild<QToolButton *>(QStringLiteral("transferDashboardExportMenu"));
        QVERIFY(dashMenuBtn && dashMenuBtn->popupMode() == QToolButton::InstantPopup && dashMenuBtn->menu() && !dashMenuBtn->text().contains(QStringLiteral("...")) && !dashMenuBtn->text().contains(QStringLiteral("…")));
        auto findAct = [](QToolButton *b, const char *n) { return (b && b->menu()) ? b->menu()->findChild<QAction *>(QLatin1String(n)) : nullptr; };
        for (const char *n : {"transferDashboardExportHtml", "transferDashboardExportPdf", "transferDashboardExportDocx", "transferDashboardExportCsv"}) { auto *a = findAct(dashMenuBtn, n); QVERIFY2(a && !a->text().contains(QStringLiteral("...")) && !a->text().contains(QStringLiteral("…")), n); }
        dash.setExportActionsEnabled(false); QVERIFY(!dashMenuBtn->isEnabled() && !findAct(dashMenuBtn, "transferDashboardExportHtml")->isEnabled());
        dash.setExportActionsEnabled(true); QVERIFY(dashMenuBtn->isEnabled() && findAct(dashMenuBtn, "transferDashboardExportHtml")->isEnabled());
        QSignalSpy htmlSpy(&dash, &MigrationReportDashboard::exportHtmlRequested), csvSpy(&dash, &MigrationReportDashboard::exportCsvRequested);
        findAct(dashMenuBtn, "transferDashboardExportHtml")->trigger(); findAct(dashMenuBtn, "transferDashboardExportCsv")->trigger();
        QCOMPARE(htmlSpy.count(), 1); QCOMPARE(csvSpy.count(), 1);
        const QVector<quesail::ConnectionProfile> profiles;
        DataTransferPane pane(&profiles, {}, dir.path());
        auto *subTabs = pane.findChild<QTabWidget *>(QStringLiteral("transferResultSubTabs"));
        QVERIFY(subTabs && subTabs->count() == 4 && pane.findChild<QWidget *>(QStringLiteral("transferOpenSummaryReportBtn")) && pane.findChild<MigrationReportDashboard *>(QStringLiteral("transferReportDashboard")));
        auto *repBtn = pane.findChild<QToolButton *>(QStringLiteral("transferExportReportMenu")), *assBtn = pane.findChild<QToolButton *>(QStringLiteral("transferExportAssessMenu"));
        for (const char *n : {"transferExportReportHtml", "transferExportReportPdf", "transferExportReportDocx", "transferExportReportCsv"}) QVERIFY2(findAct(repBtn, n) != nullptr, n);
        for (const char *n : {"transferExportAssessPdf", "transferExportAssessDocx"}) QVERIFY2(findAct(assBtn, n) != nullptr, n);
    }

    void nestedViewConversionOnSizedWorkerThread() {
        const QString nestedViewDdl = QStringLiteral(
            "CREATE VIEW [sales].[v_customer_orders] AS\n"
            "SELECT c.customer_id, c.customer_name,\n"
            "  COALESCE(SUM(CASE WHEN o.status = 'PAID' THEN COALESCE(o.total_amount, 0) ELSE 0 END), 0) AS paid_total,\n"
            "  COALESCE(COUNT(o.order_id), 0) AS order_cnt\n"
            "FROM [sales].[customers] c\n"
            "LEFT JOIN [sales].[orders] o ON o.customer_id = c.customer_id\n"
            "GROUP BY c.customer_id, c.customer_name;");

        QString converted;
        QStringList notes;
        quesail::DdlConversionStatus status = quesail::DdlConversionStatus::AutoSuccess;

        QThread *worker = QThread::create([&]() {
            converted = quesail::convertObjectDdl(
                nestedViewDdl, quesail::MigrationObjectKind::View,
                quesail::DatabaseKind::SQLServer, quesail::DatabaseKind::Dameng, notes, status);
        });
        QVERIFY(worker != nullptr);
        worker->setStackSize(quesail::sql::compiler::workerStackBytes);
        worker->start();
        QVERIFY(worker->wait(30000));
        delete worker;

        QVERIFY2(!converted.trimmed().isEmpty(), qPrintable(notes.join(QLatin1Char('\n'))));
        QVERIFY2(converted.contains(QStringLiteral("CREATE"), Qt::CaseInsensitive), qPrintable(converted));
    }

    void aiSuggestionIsolatedPerPreviewObject() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("ai-iso-src"), QStringLiteral("AiIsoSrc"), dir.filePath(QStringLiteral("ai_src.sqlite")));
        const auto dstProfile = makeSqliteProfile(
            QStringLiteral("ai-iso-dst"), QStringLiteral("AiIsoDst"), dir.filePath(QStringLiteral("ai_dst.sqlite")));
        {
            auto sDb = quesail::connectDatabase(srcProfile);
            execDef(*sDb, QStringLiteral("CREATE TABLE AlphaTbl (Id INTEGER PRIMARY KEY, Name TEXT)"));
            execDef(*sDb, QStringLiteral("CREATE INDEX idx_Alpha_Name ON AlphaTbl(Name)"));
            execDef(*sDb, QStringLiteral("CREATE VIEW v_Alpha AS SELECT Id, Name FROM AlphaTbl"));
        }

        QVector<quesail::ConnectionProfile> profiles = {srcProfile, dstProfile};
        auto authenticate = [&profiles](const QString &id) -> std::optional<quesail::ConnectionProfile> {
            for (const auto &p : profiles) {
                if (p.id == id)
                    return p;
            }
            return std::nullopt;
        };

        DataTransferPane pane(&profiles, authenticate, dir.path());
        pane.openTaskDetailById({});
        pane.setSourceSelection(srcProfile.id, QStringLiteral("main"));
        pane.setTargetSelection(dstProfile.id, QStringLiteral("main"));

        auto *planBtn = pane.findChild<QToolButton *>(QStringLiteral("transferPlanObjects"));
        QVERIFY(planBtn != nullptr);
        planBtn->click();

        auto *previewList = pane.findChild<QTableView *>(QStringLiteral("transferPreviewObjectList"));
        QVERIFY(previewList != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(previewList->model() && previewList->model()->rowCount() >= 3, 5000);

        auto *aiCheck = pane.findChild<QCheckBox *>(QStringLiteral("transferEnableAiCheck"));
        auto *aiSuggestBtn = pane.findChild<QToolButton *>(QStringLiteral("transferAiSuggest"));
        auto *copyAiBtn = pane.findChild<QToolButton *>(QStringLiteral("transferCopyAiSql"));
        auto *applyAiBtn = pane.findChild<QToolButton *>(QStringLiteral("transferApplyAiChanges"));
        auto *aiConfidence = pane.findChild<QLabel *>(QStringLiteral("transferAiConfidenceBadge"));
        auto *aiRisks = pane.findChild<QLabel *>(QStringLiteral("transferAiRisksLabel"));
        auto *aiChangesTable = pane.findChild<QTableView *>(QStringLiteral("transferAiChangesTable"));
        QVERIFY(aiCheck && aiSuggestBtn && copyAiBtn && applyAiBtn && aiConfidence && aiRisks && aiChangesTable);
        QVERIFY(!aiCheck->isChecked() && !aiSuggestBtn->isEnabled());
        aiCheck->setChecked(true);
        QCoreApplication::processEvents();

        // Request AI suggestion for row 0
        previewList->selectRow(0);
        QCoreApplication::processEvents();
        aiSuggestBtn->click();
        QTRY_VERIFY_WITH_TIMEOUT(copyAiBtn->isEnabled(), 5000);
        QVERIFY(aiConfidence->text() != QStringLiteral("置信度：-"));
        const QString row0Confidence = aiConfidence->text();
        const QString row0Risks = aiRisks->text();

        // Switch to row 1: AI panel must NOT retain row 0's suggestion
        previewList->selectRow(1);
        QCoreApplication::processEvents();
        QVERIFY(!copyAiBtn->isEnabled());
        QVERIFY(!applyAiBtn->isEnabled());
        QCOMPARE(aiChangesTable->model()->rowCount(), 0);
        QCOMPARE(aiConfidence->text(), QStringLiteral("置信度：-"));
        QVERIFY2(aiRisks->text().contains(QStringLiteral("点击「获取 AI 建议」")), qPrintable(aiRisks->text()));

        // Switch back to row 0: cached AI suggestion for row 0 must restore
        previewList->selectRow(0);
        QCoreApplication::processEvents();
        QVERIFY(copyAiBtn->isEnabled());
        QCOMPARE(aiConfidence->text(), row0Confidence);
        QCOMPARE(aiRisks->text(), row0Risks);
    }

    void semanticPriorityAndCoverage() {
        using namespace quesail;
        using D = ConversionDisposition;
        using K = DatabaseKind;
        TableColumn col;
        col.name = "id";
        col.type = "INT";
        col.nullable = false;
        TableObject index;
        index.name = "ix";
        index.method = "NONCLUSTERED COLUMNSTORE";
        index.referenceColumns = {"id"};
        auto decide = [&] { return evaluateIndexMigration(index, K::SQLServer, K::Dameng, {col}); };
        const auto columnar = decide();
        QCOMPARE(columnar.disposition, D::Skippable);
        QCOMPARE(columnar.audit.coverage, SemanticCoverage::Partial);
        QVERIFY(columnar.audit.atRisk.contains(SemanticFeature::ColumnStore));
        QVERIFY(!columnar.audit.atRisk.contains(SemanticFeature::IncludedColumns));
        QVERIFY(!parseIndexKeysToIr(index, K::SQLServer));
        index.predicate = "id > 5";
        QCOMPARE(decide().disposition, D::ManualRequired);
        QVERIFY(decide().audit.atRisk.contains(SemanticFeature::FilterPredicate));
        index.predicate.clear();
        index.enabled = false;
        QCOMPARE(decide().disposition, D::ManualRequired);
        index.enabled = true;
        index.columns = {"id"};
        index.unique = true;
        for (const auto &method : {"HASH", "BITMAP", "SPATIAL", "CLUSTERED COLUMNSTORE", "NONCLUSTERED"}) {
            index.method = method;
            QCOMPARE(decide().disposition, D::ManualRequired);
            QVERIFY(decide().audit.atRisk.contains(SemanticFeature::Uniqueness));
        }
        index.unique = false;
        index.referenceColumns.clear();
        index.method = "custom_columnstore_algorithm";
        QCOMPARE(decide().audit.coverage, SemanticCoverage::Unparsed);
        QCOMPARE(decide().disposition, D::ManualRequired);
        index.method = "BTREE";
        QCOMPARE(decide().audit.coverage, SemanticCoverage::Modeled);
        QCOMPARE(decide().audit.check, SemanticCheck::NotChecked);
        auto expected = decide().ir;
        auto actual = expected;
        actual.unique = true;
        SemanticAudit audit;
        compareIndexSemantics(audit, expected, actual, Qt::CaseInsensitive);
        QCOMPARE(audit.check, SemanticCheck::Mismatch);
        actual = expected;
        actual.keyColumns.clear();
        compareIndexSemantics(audit, expected, actual, Qt::CaseInsensitive);
        QCOMPARE(audit.check, SemanticCheck::Inconclusive);
        auto view = assessViewSemantics("CREATE VIEW sales.v WITH SCHEMABINDING AS SELECT id FROM sales.t",
                                        K::SQLServer, K::Dameng);
        QVERIFY(view.atRisk.contains(SemanticFeature::SchemaBinding));
        compareViewColumns(view, {"a"}, {}, Qt::CaseInsensitive);
        QCOMPARE(view.check, SemanticCheck::Inconclusive);
        compareViewColumns(view, {"a"}, {"A"}, Qt::CaseInsensitive);
        QCOMPARE(view.check, SemanticCheck::Matched);
        QCOMPARE(view.coverage, SemanticCoverage::Partial);
        compareViewColumns(view, {"a"}, {"A"}, Qt::CaseSensitive);
        QCOMPARE(view.check, SemanticCheck::Mismatch);
        QCOMPARE(assessViewSemantics("-- unknown", K::SQLServer, K::Dameng).coverage, SemanticCoverage::Unparsed);
    }

    void semanticVerificationAndReportRoundTrip() {
        using namespace quesail;
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto src = makeSqliteProfile("semantic-source", "source", dir.filePath("source.sqlite"));
        const auto dst = makeSqliteProfile("semantic-target", "target", dir.filePath("target.sqlite"));
        {
            auto db = connectDatabase(src);
            execDef(*db, "CREATE TABLE orders (id INTEGER PRIMARY KEY, amount INTEGER NOT NULL)");
            execDef(*db, "CREATE INDEX ix_amount ON orders(amount DESC, id)");
            execDef(*db, "CREATE VIEW v_orders AS SELECT id, amount FROM orders");
            execSql(*db, "INSERT INTO orders VALUES (1, 100)");
        }
        auto plan = planMigrationTask(src, {"main"}, dst, "main", ObjectSelectionMode::Snapshot,
                                      ObjectConflictPolicy::Overwrite, DataConflictPolicy::TruncateAndInsert);
        QString viewKey, indexKey;
        for (auto &obj : plan.objects) {
            if (obj.kind == MigrationObjectKind::View) {
                viewKey = obj.objectKey;
                obj.editedDdl = "CREATE VIEW v_orders AS SELECT amount, id FROM orders";
                obj.manuallyEdited = true;
                obj.conversionStatus = DdlConversionStatus::ManuallyEdited;
            }
            if (obj.kind == MigrationObjectKind::Table) {
                QCOMPARE(obj.subObjects.size(), 1);
                auto &sub = obj.subObjects.front();
                indexKey = sub.objectKey;
                QVERIFY(sub.expectedIndex);
                sub.editedDdl = "CREATE INDEX ix_amount ON orders(amount ASC, id)";
                sub.manuallyEdited = true;
                sub.conversionStatus = DdlConversionStatus::ManuallyEdited;
            }
        }
        QVERIFY(!viewKey.isEmpty() && !indexKey.isEmpty());
        const auto report = runMigrationTask(src, dst, plan);
        QVERIFY2(report.errors.isEmpty(), report.errors.isEmpty() ? "" : qPrintable(report.errors.first().rawMessage));
        QCOMPARE(report.totalMigratedRows, 1);
        for (const auto &key : {viewKey, indexKey}) {
            const auto audit = report.verification.semanticChecks.value(key);
            QVERIFY2(audit.check == SemanticCheck::Mismatch, qPrintable(semanticAuditSummary(audit)));
            const auto item = std::find_if(report.objects.cbegin(), report.objects.cend(),
                                          [&](const auto &o) { return o.objectKey == key; });
            QVERIFY(item != report.objects.cend());
            QVERIFY(item->schemaApplied);
            QCOMPARE(item->status, QStringLiteral("warning"));
            QCOMPARE(item->semanticAudit.check, SemanticCheck::Mismatch);
        }
        QVERIFY(report.verification.semanticChecks.value(viewKey).detail.contains("第 1 列"));
        QVERIFY(report.verification.semanticChecks.value(indexKey).detail.contains("排序方向"));
        QVERIFY(renderMigrationReportHtml(report).contains("校验不一致"));
        MigrationTaskRecord rec;
        rec.taskId = "semantic-round-trip";
        rec.title = "semantic";
        rec.report = report;
        QString error;
        QVERIFY2(saveMigrationTask(dir.path(), rec, &error), qPrintable(error));
        MigrationTaskRecord loaded;
        QVERIFY(loadMigrationTask(dir.path(), rec.taskId, loaded));
        const auto saved = loaded.report.verification.semanticChecks.value(viewKey);
        QCOMPARE(saved.check, SemanticCheck::Mismatch);
        QVERIFY(saved.atRisk.contains(SemanticFeature::ViewQuery));
        QVERIFY(renderMigrationReportHtml(loaded.report).contains("校验不一致"));
        {
            auto db = connectDatabase(dst);
            execDef(*db, "DROP INDEX ix_amount");
            execDef(*db, "CREATE INDEX ix_amount ON orders(amount DESC, id ASC)");
            execDef(*db, "DROP VIEW v_orders");
            execDef(*db, "CREATE VIEW v_orders AS SELECT id, amount FROM orders");
        }
        const auto verified = runPostMigrationVerification(src, dst, plan, 0);
        QCOMPARE(verified.semanticChecks.value(indexKey).check, SemanticCheck::Matched);
        QCOMPARE(verified.semanticChecks.value(viewKey).check, SemanticCheck::Matched);
        QVERIFY(verified.semanticChecks.value(viewKey).detail.contains("未比较"));
    }

    void columnstoreAndIncludeIndexSourceDdlAndDiagnostics() {
        quesail::TableColumn c1;
        c1.name = QStringLiteral("id");
        c1.type = QStringLiteral("INT");
        c1.nullable = false;
        quesail::TableColumn c2;
        c2.name = QStringLiteral("amount");
        c2.type = QStringLiteral("DECIMAL(10,2)");
        c2.nullable = true;

        // 1. Unified IndexIR classification across all 6 storage kinds
        {
            quesail::TableObject bt;
            bt.method = QStringLiteral("NONCLUSTERED");
            QCOMPARE(quesail::parseIndexToIr(bt, quesail::DatabaseKind::SQLServer).storageKind,
                     quesail::IndexStorageType::BTree);

            quesail::TableObject hs;
            hs.method = QStringLiteral("HASH");
            QCOMPARE(quesail::parseIndexToIr(hs, quesail::DatabaseKind::PostgreSQL).storageKind,
                     quesail::IndexStorageType::Hash);

            quesail::TableObject bm;
            bm.method = QStringLiteral("BITMAP");
            QCOMPARE(quesail::parseIndexToIr(bm, quesail::DatabaseKind::Oracle).storageKind,
                     quesail::IndexStorageType::Bitmap);

            quesail::TableObject cs;
            cs.method = QStringLiteral("CLUSTERED COLUMNSTORE");
            cs.referenceColumns = {QStringLiteral("id"), QStringLiteral("amount")};
            const auto csIr = quesail::parseIndexToIr(cs, quesail::DatabaseKind::SQLServer);
            QCOMPARE(csIr.storageKind, quesail::IndexStorageType::ColumnStore);
            QVERIFY(csIr.clustered);
            QVERIFY(csIr.includeColumns.isEmpty());
            QCOMPARE(csIr.columnStoreColumns.size(), 2);

            quesail::TableObject sp;
            sp.method = QStringLiteral("SPATIAL");
            QCOMPARE(quesail::parseIndexToIr(sp, quesail::DatabaseKind::SQLServer).storageKind,
                     quesail::IndexStorageType::Spatial);

            quesail::TableObject ft;
            ft.method = QStringLiteral("FULLTEXT");
            QCOMPARE(quesail::parseIndexToIr(ft, quesail::DatabaseKind::MySQL).storageKind,
                     quesail::IndexStorageType::FullText);
        }

        // 2. SQL Server CLUSTERED COLUMNSTORE -> Dameng DM8: Skippable (never mislabeled as INCLUDE)
        quesail::TableObject cciIdx;
        cciIdx.name = QStringLiteral("cci_order_archive");
        cciIdx.originalName = cciIdx.name;
        cciIdx.kind = quesail::TableObjectKind::Index;
        cciIdx.method = QStringLiteral("CLUSTERED COLUMNSTORE");
        cciIdx.referenceColumns = {QStringLiteral("id"), QStringLiteral("amount")};
        cciIdx.protectedReason = QStringLiteral("包含列索引请使用 SQL 修改，以保留 INCLUDE 列");

        const auto cciDecision = quesail::evaluateIndexMigration(
            cciIdx, quesail::DatabaseKind::SQLServer, quesail::DatabaseKind::Dameng, {c1, c2});
        QCOMPARE(cciDecision.disposition, quesail::ConversionDisposition::Skippable);
        QCOMPARE(cciDecision.conversionStatus, quesail::DdlConversionStatus::Skippable);
        QCOMPARE(cciDecision.storageLabel, QStringLiteral("聚集列存储索引"));
        QCOMPARE(cciDecision.categoryLabel, QStringLiteral("物理存储能力不兼容"));
        QVERIFY(!cciDecision.allowAiSuggestion);
        QVERIFY(cciDecision.reason.contains(QStringLiteral("列存储索引")));
        QVERIFY(cciDecision.impact.contains(QStringLiteral("不影响表结构、主键及数据完整性")));
        QVERIFY(!cciDecision.reason.contains(QStringLiteral("INCLUDE")));

        // Target capability checks: Hash -> DM8 degradable; Hash -> PG equivalent; Bitmap -> MySQL degradable; Spatial -> Skippable
        {
            quesail::TableObject hashIdx;
            hashIdx.name = QStringLiteral("ix_hash");
            hashIdx.columns = {QStringLiteral("id")};
            hashIdx.expression = QStringLiteral("\"id\"");
            hashIdx.method = QStringLiteral("HASH");
            QCOMPARE(quesail::evaluateIndexMigration(hashIdx, quesail::DatabaseKind::PostgreSQL,
                                                     quesail::DatabaseKind::Dameng, {c1, c2}).disposition,
                     quesail::ConversionDisposition::Degradable);
            quesail::TableObject mysqlHashIdx = hashIdx;
            mysqlHashIdx.expression = QStringLiteral("`id`");
            QCOMPARE(quesail::evaluateIndexMigration(mysqlHashIdx, quesail::DatabaseKind::MySQL,
                                                     quesail::DatabaseKind::PostgreSQL, {c1, c2}).disposition,
                     quesail::ConversionDisposition::Equivalent);

            quesail::TableObject bmpIdx = hashIdx;
            bmpIdx.method = QStringLiteral("BITMAP");
            QCOMPARE(quesail::evaluateIndexMigration(bmpIdx, quesail::DatabaseKind::Oracle,
                                                     quesail::DatabaseKind::Dameng, {c1, c2}).disposition,
                     quesail::ConversionDisposition::Equivalent);
            QCOMPARE(quesail::evaluateIndexMigration(bmpIdx, quesail::DatabaseKind::Oracle,
                                                     quesail::DatabaseKind::MySQL, {c1, c2}).disposition,
                     quesail::ConversionDisposition::Degradable);

            quesail::TableObject spatialIdx = hashIdx;
            spatialIdx.method = QStringLiteral("SPATIAL");
            const auto spDec = quesail::evaluateIndexMigration(
                spatialIdx, quesail::DatabaseKind::SQLServer, quesail::DatabaseKind::Dameng, {c1, c2});
            QCOMPARE(spDec.disposition, quesail::ConversionDisposition::Skippable);
            QVERIFY(!spDec.allowAiSuggestion);
        }

        // 3. NONCLUSTERED INCLUDE -> Dameng DM8 is Degradable (can drop INCLUDE to B-Tree); -> PG is Compatible
        quesail::TableObject incIdx;
        incIdx.name = QStringLiteral("ix_orders_cov");
        incIdx.originalName = incIdx.name;
        incIdx.kind = quesail::TableObjectKind::Index;
        incIdx.method = QStringLiteral("NONCLUSTERED");
        incIdx.columns = {QStringLiteral("id")};
        incIdx.expression = QStringLiteral("[id]");
        incIdx.referenceColumns = {QStringLiteral("amount")};
        incIdx.protectedReason = QStringLiteral("包含列索引请使用 SQL 修改，以保留 INCLUDE 列");

        const auto incDm = quesail::evaluateIndexMigration(
            incIdx, quesail::DatabaseKind::SQLServer, quesail::DatabaseKind::Dameng, {c1, c2});
        QCOMPARE(incDm.disposition, quesail::ConversionDisposition::Degradable);
        QCOMPARE(incDm.conversionStatus, quesail::DdlConversionStatus::Degradable);
        QVERIFY(incDm.canDegradeToBTree);
        QCOMPARE(incDm.categoryLabel, QStringLiteral("覆盖索引可降级"));
        QCOMPARE(quesail::evaluateIndexMigration(incIdx, quesail::DatabaseKind::SQLServer,
                                                 quesail::DatabaseKind::PostgreSQL, {c1, c2}).disposition,
                 quesail::ConversionDisposition::Compatible);

        // 4. Plan policy rebuild populates Skippable/Degradable metadata, empty auto convertedDdl, degradedDdl, and sourceDdl.
        quesail::ConnectionProfile srcProf;
        srcProf.driver = quesail::DatabaseKind::SQLServer;
        srcProf.database = QStringLiteral("SalesDb");
        quesail::ConnectionProfile dstProf;
        dstProf.driver = quesail::DatabaseKind::Dameng;
        dstProf.database = QStringLiteral("TESTAAA");

        quesail::MigrationTaskPlan plan;
        plan.sourceSchemas = {QStringLiteral("sales")};
        plan.targetSchema = QStringLiteral("TESTAAA");

        quesail::MigrationObjectPlan tbl;
        tbl.objectKey = QStringLiteral("table:sales:orders");
        tbl.schema = QStringLiteral("sales");
        tbl.name = QStringLiteral("orders");
        tbl.targetName = QStringLiteral("orders");
        tbl.kind = quesail::MigrationObjectKind::Table;
        tbl.tablePlan.sourceTable.schema = QStringLiteral("sales");
        tbl.tablePlan.sourceTable.name = QStringLiteral("orders");
        tbl.tablePlan.sourceTable.object = QStringLiteral("orders");
        tbl.tablePlan.targetDefinition.node = tbl.tablePlan.sourceTable;
        tbl.tablePlan.targetDefinition.columns = {c1, c2};
        tbl.tablePlan.targetDefinition.objects = {cciIdx, incIdx};
        plan.objects = {tbl};

        quesail::applyIdentifierCaseAndSchemaPolicy(
            srcProf, dstProf, plan, quesail::IdentifierCasePolicy::Preserve, false);

        QCOMPARE(plan.objects.size(), 1);
        QCOMPARE(plan.objects[0].subObjects.size(), 2);

        bool checkedCci = false;
        bool checkedInc = false;
        for (const auto &sub : plan.objects[0].subObjects) {
            QVERIFY2(!sub.sourceDdl.trimmed().isEmpty(), qPrintable(sub.name));
            QVERIFY2(sub.convertedDdl.trimmed().isEmpty(), qPrintable(sub.convertedDdl));
            if (sub.name == QStringLiteral("cci_order_archive")) {
                checkedCci = true;
                QCOMPARE(sub.conversionStatus, quesail::DdlConversionStatus::Skippable);
                QCOMPARE(sub.disposition, quesail::ConversionDisposition::Skippable);
                QVERIFY(!sub.allowAiSuggestion);
                QVERIFY(sub.degradedDdl.trimmed().isEmpty());
                QCOMPARE(sub.storageTypeLabel, QStringLiteral("聚集列存储索引"));
                QCOMPARE(sub.incompatibilityCategory, QStringLiteral("物理存储能力不兼容"));
                QVERIFY2(sub.sourceDdl.contains(QStringLiteral("CREATE CLUSTERED COLUMNSTORE INDEX"),
                                                Qt::CaseInsensitive),
                         qPrintable(sub.sourceDdl));
            } else if (sub.name == QStringLiteral("ix_orders_cov")) {
                checkedInc = true;
                QCOMPARE(sub.conversionStatus, quesail::DdlConversionStatus::Degradable);
                QCOMPARE(sub.disposition, quesail::ConversionDisposition::Degradable);
                QVERIFY2(sub.sourceDdl.contains(QStringLiteral("INCLUDE ("), Qt::CaseInsensitive),
                         qPrintable(sub.sourceDdl));
                QVERIFY2(sub.degradedDdl.contains(QStringLiteral("CREATE INDEX"), Qt::CaseInsensitive),
                         qPrintable(sub.degradedDdl));
                QVERIFY(!sub.degradedDdl.contains(QStringLiteral("INCLUDE"), Qt::CaseInsensitive));
            }
        }
        QVERIFY(checkedCci);
        QVERIFY(checkedInc);
    }

    void skippableColumnstoreExecutionAndCommentOnlyGuard() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto srcProfile = makeSqliteProfile(
            QStringLiteral("cci-exec-src"), QStringLiteral("CciExecSrc"), dir.filePath(QStringLiteral("c_src.sqlite")));
        const auto dstProfile = makeSqliteProfile(
            QStringLiteral("cci-exec-dst"), QStringLiteral("CciExecDst"), dir.filePath(QStringLiteral("c_dst.sqlite")));
        {
            auto sDb = quesail::connectDatabase(srcProfile);
            execDef(*sDb, QStringLiteral("CREATE TABLE order_archive (archive_id INTEGER PRIMARY KEY, order_year INT, total_amount REAL)"));
            execDef(*sDb, QStringLiteral("INSERT INTO order_archive VALUES (1, 2024, 99.5), (2, 2025, 120.0)"));
        }

        // 1. Comment-only DDL must NEVER execute as SQL
        const auto commentRes = quesail::executeSingleObjectDdl(
            dstProfile,
            QStringLiteral("main"),
            QStringLiteral("-- skipped CCI\n/* do not execute comments */"),
            quesail::MigrationObjectKind::Index,
            QStringLiteral("cci_order_archive"),
            quesail::ObjectConflictPolicy::Skip,
            {});
        QVERIFY(!commentRes.ok);
        QVERIFY2(commentRes.errorMessage.contains(QStringLiteral("不包含可执行 SQL")),
                 qPrintable(commentRes.errorMessage));

        // 2. Plan & attach a Skippable Clustered Columnstore index sub-object, then run with continueOnError=false
        auto plan = quesail::planMigrationTask(
            srcProfile, {QStringLiteral("main")}, dstProfile, QStringLiteral("main"),
            quesail::ObjectSelectionMode::AllLive, quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);
        QCOMPARE(plan.objects.size(), 1);
        auto &tbl = plan.objects[0];

        quesail::TableSubObjectPlan cciSub;
        cciSub.objectKey = QStringLiteral("index:main:order_archive.cci_order_archive");
        cciSub.parentTableKey = tbl.objectKey;
        cciSub.schema = QStringLiteral("main");
        cciSub.tableName = QStringLiteral("order_archive");
        cciSub.name = QStringLiteral("cci_order_archive");
        cciSub.targetName = QStringLiteral("cci_order_archive");
        cciSub.kind = quesail::MigrationObjectKind::Index;
        cciSub.selected = true;
        cciSub.sourceDdl = QStringLiteral("CREATE CLUSTERED COLUMNSTORE INDEX [cci_order_archive] ON [sales].[order_archive]");
        cciSub.conversionStatus = quesail::DdlConversionStatus::Skippable;
        cciSub.disposition = quesail::ConversionDisposition::Skippable;
        cciSub.indexStorageKind = quesail::IndexStorageType::ColumnStore;
        cciSub.indexClustered = true;
        cciSub.storageTypeLabel = QStringLiteral("聚集列存储索引");
        cciSub.incompatibilityCategory = QStringLiteral("物理存储能力不兼容");
        cciSub.incompatibilityReason = QStringLiteral("目标数据库缺少等价的列存储索引能力。");
        cciSub.migrationImpact = QStringLiteral("可能影响分析查询性能，不影响表结构、主键及数据完整性。");
        cciSub.migrationRecommendation = QStringLiteral("迁移完成后根据实际查询负载优化索引。");
        cciSub.allowAiSuggestion = false;
        tbl.subObjects.push_back(cciSub);

        quesail::MigrationExecutionOptions opts;
        opts.continueOnError = false;
        opts.workerThreads = 2;
        const auto report = quesail::runMigrationTask(srcProfile, dstProfile, plan, opts);

        QVERIFY2(report.errors.isEmpty(), qPrintable(QString::number(report.errors.size())));
        QCOMPARE(report.totalMigratedRows, qint64(2));

        bool foundCciRes = false;
        for (const auto &r : report.objects) {
            if (r.objectKey == cciSub.objectKey) {
                foundCciRes = true;
                QCOMPARE(r.status, QStringLiteral("skipped"));
                QCOMPARE(r.disposition, quesail::ConversionDisposition::Skippable);
                QCOMPARE(r.incompatibilityCategory, QStringLiteral("物理存储能力不兼容"));
                QCOMPARE(r.storageTypeLabel, QStringLiteral("聚集列存储索引"));
                QVERIFY2(r.errorSummary.contains(QStringLiteral("已跳过 · 物理存储能力不兼容")), qPrintable(r.errorSummary));
                QVERIFY2(r.errorSummary.contains(QStringLiteral("不影响表结构、主键及数据完整性")), qPrintable(r.errorSummary));
                QVERIFY2(r.errorSummary.contains(QStringLiteral("迁移完成后根据实际查询负载优化索引")), qPrintable(r.errorSummary));
            }
        }
        QVERIFY(foundCciRes);

        const auto analysis = quesail::analyzeMigrationReport(report);
        QCOMPARE(analysis.failedCount, 0);
        QCOMPARE(analysis.skippedCount, 1);
        QCOMPARE(analysis.objectSuccessRatePercent, 100.0);
        bool hasStorageAdvisory = false;
        for (const auto &issue : analysis.issues) {
            if (issue.category == QStringLiteral("物理存储兼容")) {
                hasStorageAdvisory = true;
                QVERIFY(issue.detail.contains(QStringLiteral("cci_order_archive")));
            }
        }
        QVERIFY(hasStorageAdvisory);
    }

    void tableDdlExcludesForeignKeysAndSecondaryIndexesUntilAfterDataLoad() {
        // 1. Cross-dialect table DDL must only carry base table + PK, leaving FKs & secondary indexes in subObjects.
        quesail::ConnectionProfile srcProf;
        srcProf.driver = quesail::DatabaseKind::SQLServer;
        quesail::ConnectionProfile pgProf;
        pgProf.driver = quesail::DatabaseKind::PostgreSQL;
        pgProf.database = QStringLiteral("target_db");

        quesail::MigrationTaskPlan crossPlan;
        crossPlan.sourceSchemas << QStringLiteral("sales");
        crossPlan.targetSchema = QStringLiteral("sales_pg");

        quesail::MigrationObjectPlan pgOrders;
        pgOrders.objectKey = QStringLiteral("table:sales:orders");
        pgOrders.schema = QStringLiteral("sales");
        pgOrders.name = QStringLiteral("orders");
        pgOrders.targetName = QStringLiteral("orders");
        pgOrders.kind = quesail::MigrationObjectKind::Table;
        pgOrders.selected = true;
        pgOrders.migrateData = true;

        auto &tdef = pgOrders.tablePlan.targetDefinition;
        tdef.node.kind = QStringLiteral("table");
        tdef.node.schema = QStringLiteral("sales");
        tdef.node.object = tdef.node.name = QStringLiteral("orders");
        tdef.primaryKeyName = QStringLiteral("pk_orders");

        quesail::TableColumn cId;
        cId.name = QStringLiteral("order_id");
        cId.type = QStringLiteral("INTEGER");
        cId.primaryKey = 1;
        cId.nullable = false;
        quesail::TableColumn cCust;
        cCust.name = QStringLiteral("customer_id");
        cCust.type = QStringLiteral("INTEGER");
        cCust.nullable = false;
        quesail::TableColumn cAmt;
        cAmt.name = QStringLiteral("total_amount");
        cAmt.type = QStringLiteral("DECIMAL(12,2)");
        cAmt.nullable = false;
        tdef.columns = {cId, cCust, cAmt};

        quesail::TableObject secIdx;
        secIdx.kind = quesail::TableObjectKind::Index;
        secIdx.name = QStringLiteral("idx_orders_customer");
        secIdx.columns = {QStringLiteral("customer_id")};
        quesail::TableObject chkObj;
        chkObj.kind = quesail::TableObjectKind::Check;
        chkObj.name = QStringLiteral("chk_orders_total");
        chkObj.expression = QStringLiteral("total_amount >= 0");
        quesail::TableObject fkObj;
        fkObj.kind = quesail::TableObjectKind::ForeignKey;
        fkObj.name = QStringLiteral("fk_orders_customer");
        fkObj.columns = {QStringLiteral("customer_id")};
        fkObj.referenceSchema = QStringLiteral("sales");
        fkObj.referenceTable = QStringLiteral("customers");
        fkObj.referenceColumns = {QStringLiteral("customer_id")};
        tdef.objects = {secIdx, chkObj, fkObj};
        crossPlan.objects.push_back(pgOrders);

        quesail::applyIdentifierCaseAndSchemaPolicy(
            srcProf, pgProf, crossPlan, quesail::IdentifierCasePolicy::TargetDefault, false);

        const auto &refreshedOrders = crossPlan.objects.constFirst();
        QVERIFY2(refreshedOrders.convertedDdl.contains(QStringLiteral("CREATE TABLE"), Qt::CaseInsensitive),
                 qPrintable(refreshedOrders.convertedDdl));
        QVERIFY2(refreshedOrders.convertedDdl.contains(QStringLiteral("PRIMARY KEY"), Qt::CaseInsensitive),
                 qPrintable(refreshedOrders.convertedDdl));
        QVERIFY2(!refreshedOrders.convertedDdl.contains(QStringLiteral("FOREIGN KEY"), Qt::CaseInsensitive),
                 qPrintable(refreshedOrders.convertedDdl));
        QVERIFY2(!refreshedOrders.convertedDdl.contains(QStringLiteral("REFERENCES"), Qt::CaseInsensitive),
                 qPrintable(refreshedOrders.convertedDdl));
        QVERIFY2(!refreshedOrders.convertedDdl.contains(QStringLiteral("CREATE INDEX"), Qt::CaseInsensitive),
                 qPrintable(refreshedOrders.convertedDdl));
        QVERIFY2(!refreshedOrders.convertedDdl.contains(QStringLiteral("idx_orders_customer"), Qt::CaseInsensitive),
                 qPrintable(refreshedOrders.convertedDdl));

        bool seenSubIdx = false;
        bool seenSubFk = false;
        for (const auto &sub : refreshedOrders.subObjects) {
            if (sub.kind == quesail::MigrationObjectKind::Index &&
                sub.name.compare(QStringLiteral("idx_orders_customer"), Qt::CaseInsensitive) == 0) {
                seenSubIdx = !sub.convertedDdl.trimmed().isEmpty();
            }
            if (sub.kind == quesail::MigrationObjectKind::ForeignKey &&
                sub.name.compare(QStringLiteral("fk_orders_customer"), Qt::CaseInsensitive) == 0) {
                seenSubFk = !sub.convertedDdl.trimmed().isEmpty();
            }
        }
        QVERIFY(seenSubIdx);
        QVERIFY(seenSubFk);

        // 2. Manual/AI edit to base table DDL without embedded index + splitTableConstraints=false must STILL run index in Stage 4 after data.
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto sqliteSrc = makeSqliteProfile(
            QStringLiteral("defer-src"), QStringLiteral("DeferSrc"), dir.filePath(QStringLiteral("defer_src.sqlite")));
        const auto sqliteDst = makeSqliteProfile(
            QStringLiteral("defer-dst"), QStringLiteral("DeferDst"), dir.filePath(QStringLiteral("defer_dst.sqlite")));
        {
            auto sDb = quesail::connectDatabase(sqliteSrc);
            execDef(*sDb, QStringLiteral(
                "CREATE TABLE orders (id INTEGER PRIMARY KEY, note TEXT)"));
            execDef(*sDb, QStringLiteral(
                "CREATE INDEX idx_orders_note ON orders (note)"));
            execSql(*sDb, QStringLiteral(
                "INSERT INTO orders VALUES (1, 'alpha'), (2, 'beta')"));
        }

        quesail::MigrationTaskPlan execPlan = quesail::planMigrationTask(
            sqliteSrc, {QStringLiteral("main")}, sqliteDst, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);
        QCOMPARE(execPlan.objects.size(), 1);
        QVERIFY2(!execPlan.objects[0].convertedDdl.contains(QStringLiteral("idx_orders_note"), Qt::CaseInsensitive),
                 qPrintable(execPlan.objects[0].convertedDdl));
        execPlan.objects[0].manuallyEdited = true;
        execPlan.objects[0].editedDdl = execPlan.objects[0].splitDdl.baseTableSql;

        quesail::MigrationExecutionOptions opts;
        opts.splitTableConstraints = false;
        opts.continueOnError = false;
        const auto report = quesail::runMigrationTask(sqliteSrc, sqliteDst, execPlan, opts);
        QVERIFY2(report.errors.isEmpty(),
                 qPrintable(report.errors.isEmpty() ? QString() : report.errors.first().rawMessage));
        QCOMPARE(report.totalMigratedRows, qint64(2));

        int tablePos = -1;
        int dataPos = -1;
        int idxPos = -1;
        for (int i = 0; i < report.objects.size(); ++i) {
            const auto &r = report.objects[i];
            if (r.kind == quesail::MigrationObjectKind::Table && r.objectName == QStringLiteral("orders")) {
                tablePos = i;
                QCOMPARE(r.stageOrder, 2);
            } else if (r.kind == quesail::MigrationObjectKind::TableData && r.objectName.startsWith(QStringLiteral("orders"))) {
                dataPos = i;
                QCOMPARE(r.stageOrder, 3);
            } else if (r.kind == quesail::MigrationObjectKind::Index &&
                       r.objectName.contains(QStringLiteral("idx_orders_note"), Qt::CaseInsensitive)) {
                idxPos = i;
                QCOMPARE(r.stageOrder, 4);
                QCOMPARE(r.status, QStringLiteral("success"));
            }
        }
        QVERIFY(tablePos >= 0 && dataPos > tablePos && idxPos > dataPos);
        {
            auto dDb = quesail::connectDatabase(sqliteDst);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral(
                         "SELECT COUNT(*) FROM sqlite_master WHERE type='index' AND name='idx_orders_note'")).toInt(),
                     1);
        }

        // 3. Duplicate guard: if manually edited table DDL explicitly creates idx_orders_note, Stage 4 skips cleanly without error.
        const auto sqliteDst2 = makeSqliteProfile(
            QStringLiteral("defer-dst2"), QStringLiteral("DeferDst2"), dir.filePath(QStringLiteral("defer_dst2.sqlite")));
        execPlan.objects[0].editedDdl =
            execPlan.objects[0].splitDdl.baseTableSql + QStringLiteral(";\nCREATE INDEX idx_orders_note ON orders (note);");
        const auto report2 = quesail::runMigrationTask(sqliteSrc, sqliteDst2, execPlan, opts);
        QVERIFY2(report2.errors.isEmpty(),
                 qPrintable(report2.errors.isEmpty() ? QString() : report2.errors.first().rawMessage));
        bool idxSkippedAsMerged = false;
        for (const auto &r : report2.objects) {
            if (r.kind == quesail::MigrationObjectKind::Index &&
                r.objectName.contains(QStringLiteral("idx_orders_note"), Qt::CaseInsensitive)) {
                idxSkippedAsMerged = (r.status == QStringLiteral("skipped") &&
                                      r.errorSummary.contains(QStringLiteral("已随基础表 DDL 合并执行")));
            }
        }
        QVERIFY(idxSkippedAsMerged);
    }

    void damengBodyIdentifierCaseAlignmentAndTrailingSlashSplit() {
        using K = quesail::DatabaseKind;
        using Object = quesail::MigrationObjectKind;

        quesail::ConnectionProfile source;
        source.driver = K::SQLServer;
        quesail::ConnectionProfile target;
        target.driver = K::Dameng;

        auto makePlan = [&]() {
            quesail::MigrationTaskPlan plan;
            plan.sourceSchemas << QStringLiteral("sales");
            plan.targetSchema = QStringLiteral("testaaa");

            quesail::MigrationObjectPlan custTbl;
            custTbl.kind = Object::Table;
            custTbl.schema = QStringLiteral("sales");
            custTbl.name = QStringLiteral("customers");
            custTbl.objectKey = QStringLiteral("table:sales:customers");
            quesail::TableColumn cName;
            cName.name = QStringLiteral("full_name");
            cName.originalName = QStringLiteral("full_name");
            cName.type = QStringLiteral("VARCHAR(100)");
            custTbl.tablePlan.targetDefinition.columns = {cName};
            plan.objects.push_back(custTbl);

            quesail::MigrationObjectPlan viewObj;
            viewObj.kind = Object::View;
            viewObj.schema = QStringLiteral("sales");
            viewObj.name = QStringLiteral("v_customer_orders");
            viewObj.objectKey = QStringLiteral("view:sales:v_customer_orders");
            viewObj.sourceDdl = QStringLiteral(
                "CREATE VIEW [sales].[v_customer_orders] AS "
                "SELECT c.[full_name] AS [full_name], COUNT(*) AS [order_count], SUM(o.[total]) AS [lifetime_total] "
                "FROM [sales].[customers] c;");
            viewObj.convertedDdl = viewObj.sourceDdl;
            plan.objects.push_back(viewObj);

            quesail::MigrationObjectPlan procObj;
            procObj.kind = Object::Procedure;
            procObj.schema = QStringLiteral("sales");
            procObj.name = QStringLiteral("usp_top_customers");
            procObj.objectKey = QStringLiteral("procedure:sales:usp_top_customers");
            procObj.sourceDdl = QStringLiteral(
                "CREATE PROCEDURE [sales].[usp_top_customers] @top INT = 5 AS BEGIN\n"
                "  SELECT TOP (@top) full_name, order_count, lifetime_total\n"
                "  FROM sales.v_customer_orders\n"
                "  ORDER BY lifetime_total DESC;\n"
                "END");
            procObj.convertedDdl = procObj.sourceDdl;
            plan.objects.push_back(procObj);
            return plan;
        };

        // 1. IdentifierCasePolicy::Preserve on Dameng must quote lowercase schema, views, and columns.
        auto preservePlan = makePlan();
        quesail::applyIdentifierCaseAndSchemaPolicy(
            source, target, preservePlan, quesail::IdentifierCasePolicy::Preserve, false);
        const QString preserveProc = preservePlan.objects[2].activeTargetDdl();
        QVERIFY2(preserveProc.contains(QStringLiteral("\"testaaa\".\"v_customer_orders\""), Qt::CaseSensitive),
                 qPrintable(preserveProc));
        QVERIFY2(preserveProc.contains(QStringLiteral("\"full_name\""), Qt::CaseSensitive),
                 qPrintable(preserveProc));
        QVERIFY2(preserveProc.contains(QStringLiteral("\"order_count\""), Qt::CaseSensitive),
                 qPrintable(preserveProc));
        QVERIFY2(preserveProc.contains(QStringLiteral("\"lifetime_total\""), Qt::CaseSensitive),
                 qPrintable(preserveProc));
        QVERIFY2(preserveProc.contains(QStringLiteral("p_top"), Qt::CaseSensitive),
                 qPrintable(preserveProc));
        QVERIFY2(!preserveProc.contains(QStringLiteral("\"p_top\""), Qt::CaseSensitive),
                 qPrintable(preserveProc));

        // 2. IdentifierCasePolicy::TargetDefault on Dameng folds body refs consistently to UPPERCASE.
        auto defaultPlan = makePlan();
        quesail::applyIdentifierCaseAndSchemaPolicy(
            source, target, defaultPlan, quesail::IdentifierCasePolicy::TargetDefault, false);
        const QString defaultProc = defaultPlan.objects[2].activeTargetDdl();
        QVERIFY2(defaultProc.contains(QStringLiteral("\"testaaa\".\"USP_TOP_CUSTOMERS\""), Qt::CaseSensitive),
                 qPrintable(defaultProc));
        QVERIFY2(defaultProc.contains(QStringLiteral("\"testaaa\".\"V_CUSTOMER_ORDERS\""), Qt::CaseSensitive),
                 qPrintable(defaultProc));
        QVERIFY2(!defaultProc.contains(QStringLiteral("v_customer_orders"), Qt::CaseSensitive),
                 qPrintable(defaultProc));

        // 3. Dameng statement splitter strips standalone '/' lines and splits multi-statement AI scripts cleanly.
        const QString singleWithSlash = QStringLiteral(
            "CREATE OR REPLACE PROCEDURE \"testaaa\".\"usp_top_customers\" (p_top IN INT DEFAULT 5)\n"
            "AS\nBEGIN\n  SELECT TOP p_top \"full_name\" FROM \"testaaa\".\"v_customer_orders\";\nEND;\n/");
        const QStringList singleStmts = quesail::splitExecutableStatements(
            singleWithSlash, Object::Procedure, K::Dameng);
        QCOMPARE(singleStmts.size(), 1);
        QVERIFY2(!singleStmts.first().contains(QRegularExpression(QStringLiteral("(?m)^\\s*/\\s*$"))),
                 qPrintable(singleStmts.first()));

        const QString multiWithSlashes = QStringLiteral(
            "CREATE OR REPLACE TYPE \"testaaa\".\"OrderItemType\" AS OBJECT (product_id INT, qty INT);\n"
            "/\n"
            "CREATE OR REPLACE PROCEDURE \"testaaa\".\"usp_create_order\" (p_id IN INT)\n"
            "AS\nBEGIN\n  INSERT INTO \"testaaa\".\"orders\"(\"id\") VALUES (p_id);\nEND;\n"
            "  /  ");
        const QStringList multiStmts = quesail::splitExecutableStatements(
            multiWithSlashes, Object::Procedure, K::Dameng);
        QCOMPARE(multiStmts.size(), 2);
        QVERIFY(multiStmts[0].contains(QStringLiteral("CREATE OR REPLACE TYPE"), Qt::CaseInsensitive));
        QVERIFY(multiStmts[1].contains(QStringLiteral("CREATE OR REPLACE PROCEDURE"), Qt::CaseInsensitive));
        QVERIFY(!multiStmts[1].contains(QRegularExpression(QStringLiteral("(?m)^\\s*/\\s*$"))));
    }

    void taskIdPreservedAndTaskListStatusProgressRowsPersisted() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString taskDir = dir.filePath(QStringLiteral("tasks"));
        const auto src = makeSqliteProfile(QStringLiteral("tl-src"), QStringLiteral("SrcDb"),
                                           dir.filePath(QStringLiteral("tl_src.sqlite")));
        const auto dst = makeSqliteProfile(QStringLiteral("tl-dst"), QStringLiteral("DstDb"),
                                           dir.filePath(QStringLiteral("tl_dst.sqlite")));
        {
            auto sDb = quesail::connectDatabase(src);
            execDef(*sDb, QStringLiteral("CREATE TABLE orders (id INTEGER PRIMARY KEY, item TEXT)"));
            execSql(*sDb, QStringLiteral("INSERT INTO orders VALUES (1, 'book'), (2, 'pen'), (3, 'lamp')"));
        }

        quesail::MigrationTaskRecord rec;
        rec.taskId = QStringLiteral("mig_keep_001");
        rec.title = QStringLiteral("订单库迁移");
        rec.sourceName = src.name;
        rec.targetName = dst.name;
        rec.sourceDriver = src.driver;
        rec.targetDriver = dst.driver;
        rec.status = quesail::MigrationTaskStatus::Pending;
        rec.createdAt = QStringLiteral("2026-12-14T00:00:00Z");
        rec.updatedAt = rec.createdAt;
        QString saveErr;
        QVERIFY2(quesail::saveMigrationTask(taskDir, rec, &saveErr), qPrintable(saveErr));

        quesail::MigrationTaskPlan plan = quesail::planMigrationTask(
            src, {QStringLiteral("main")}, dst, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);
        // Simulate caller retaining persistent taskId before running
        plan.taskId = rec.taskId;

        const auto report = quesail::runMigrationTask(src, dst, plan);
        QCOMPARE(report.taskId, QStringLiteral("mig_keep_001"));
        QCOMPARE(report.totalMigratedRows, qint64(3));
        QVERIFY(report.objects.size() >= 2);

        rec.status = quesail::MigrationTaskStatus::Completed;
        rec.updatedAt = QStringLiteral("2026-12-14T00:15:00Z");
        rec.report = report;
        QVERIFY2(quesail::saveMigrationTask(taskDir, rec, &saveErr), qPrintable(saveErr));

        const auto listed = quesail::listMigrationTasks(taskDir);
        QCOMPARE(listed.size(), 1);
        QCOMPARE(listed[0].taskId, QStringLiteral("mig_keep_001"));
        QCOMPARE(listed[0].status, quesail::MigrationTaskStatus::Completed);
        QCOMPARE(listed[0].updatedAt, QStringLiteral("2026-12-14T00:15:00Z"));
        QCOMPARE(listed[0].report.totalMigratedRows, qint64(3));
        QCOMPARE(listed[0].report.objects.size(), report.objects.size());
    }

    void parallelAiPrepareHookRunsJustInTimeAndSingleObjectAlignsDamengCase() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto src = makeSqliteProfile(QStringLiteral("par-src"), QStringLiteral("ParSrc"),
                                           dir.filePath(QStringLiteral("par_src.sqlite")));
        const auto dst = makeSqliteProfile(QStringLiteral("par-dst"), QStringLiteral("ParDst"),
                                           dir.filePath(QStringLiteral("par_dst.sqlite")));
        {
            auto sDb = quesail::connectDatabase(src);
            execDef(*sDb, QStringLiteral("CREATE TABLE orders (id INTEGER PRIMARY KEY, item TEXT)"));
            execSql(*sDb, QStringLiteral("INSERT INTO orders VALUES (1, 'one'), (2, 'two')"));
        }

        // Cross-dialect-shaped plan: table executes in Stage 2 + data in Stage 3 BEFORE the Stage 5 ManualRequired view triggers prepareObjectBeforeExecute.
        quesail::ConnectionProfile mockSqlServer = src;
        mockSqlServer.driver = quesail::DatabaseKind::SQLServer;

        quesail::MigrationTaskPlan execPlan = quesail::planMigrationTask(
            src, {QStringLiteral("main")}, dst, QStringLiteral("main"),
            quesail::ObjectSelectionMode::Snapshot,
            quesail::ObjectConflictPolicy::Overwrite,
            quesail::DataConflictPolicy::TruncateAndInsert);

        quesail::MigrationObjectPlan manualView;
        manualView.objectKey = QStringLiteral("view:main:v_orders_late");
        manualView.schema = QStringLiteral("main");
        manualView.name = QStringLiteral("v_orders_late");
        manualView.targetName = QStringLiteral("v_orders_late");
        manualView.kind = quesail::MigrationObjectKind::View;
        manualView.selected = true;
        manualView.allowAiSuggestion = true;
        manualView.conversionStatus = quesail::DdlConversionStatus::ManualRequired;
        manualView.sourceDdl = QStringLiteral("CREATE VIEW v_orders_late AS SELECT id FROM orders");
        manualView.convertedDdl = QStringLiteral("-- needs AI conversion");
        execPlan.objects.append(manualView);

        // Temporarily override source/target check? Note prepareObjectBeforeExecute checks `source.driver != target.driver`.
        // Verify hook fires only for ManualRequired cross-dialect by setting mockSqlServer -> dst on a view DDL test, and verify Stage 1-3 execute before Stage 5!
        bool hookCalledForView = false;
        bool dataMigratedBeforeViewHook = false;
        quesail::MigrationExecutionOptions opts;
        opts.continueOnError = true;
        opts.prepareObjectBeforeExecute = [&](quesail::MigrationObjectPlan &obj) {
            hookCalledForView = (obj.objectKey == manualView.objectKey);
            auto dDb = quesail::connectDatabase(dst);
            dataMigratedBeforeViewHook =
                scalarQuery(*dDb, QStringLiteral("SELECT COUNT(*) FROM orders")).toInt() == 2;
            obj.convertedDdl = QStringLiteral("CREATE VIEW v_orders_late AS SELECT id FROM orders");
            obj.conversionStatus = quesail::DdlConversionStatus::Warning;
            obj.aiPreConverted = true;
        };

        // Stage 2 (Table) + Stage 3 (TableData) must run BEFORE prepareObjectBeforeExecute is called on the Stage 5 ManualRequired View.
        execPlan.objects[0].manuallyEdited = true;
        execPlan.objects[0].editedDdl = QStringLiteral("CREATE TABLE orders (id INTEGER PRIMARY KEY, item TEXT)");

        const auto report = quesail::runMigrationTask(src, dst, execPlan, opts);
        QVERIFY2(report.errors.isEmpty(),
                 qPrintable(report.errors.isEmpty() ? QString() : report.errors.first().rawMessage));
        QVERIFY(hookCalledForView);
        QVERIFY(dataMigratedBeforeViewHook);
        QCOMPARE(report.totalMigratedRows, qint64(2));
        {
            auto dDb = quesail::connectDatabase(dst);
            QCOMPARE(scalarQuery(*dDb, QStringLiteral(
                         "SELECT COUNT(*) FROM sqlite_master WHERE type='view' AND name='v_orders_late'")).toInt(),
                     1);
        }

        quesail::MigrationTaskPlan ctxPlan;
        ctxPlan.targetSchema = QStringLiteral("testaaa");
        ctxPlan.identifierCasePolicy = quesail::IdentifierCasePolicy::Preserve;
        quesail::MigrationObjectPlan viewCtx;
        viewCtx.objectKey = QStringLiteral("view:sales:v_customer_orders");
        viewCtx.schema = QStringLiteral("sales");
        viewCtx.name = QStringLiteral("v_customer_orders");
        viewCtx.targetName = QStringLiteral("v_customer_orders");
        viewCtx.kind = quesail::MigrationObjectKind::View;
        viewCtx.sourceDdl = QStringLiteral("SELECT c.id AS order_count FROM sales.customers c");
        ctxPlan.objects.append(viewCtx);

        quesail::MigrationObjectPlan procObj;
        procObj.objectKey = QStringLiteral("procedure:sales:usp_top_customers");
        procObj.schema = QStringLiteral("sales");
        procObj.name = QStringLiteral("usp_top_customers");
        procObj.targetName = QStringLiteral("usp_top_customers");
        procObj.kind = quesail::MigrationObjectKind::Procedure;
        procObj.aiPreConverted = true;
        procObj.conversionStatus = quesail::DdlConversionStatus::Warning;
        procObj.convertedDdl = QStringLiteral(
            "CREATE OR REPLACE PROCEDURE \"sales\".\"usp_top_customers\" (p_top IN INT DEFAULT 5)\n"
            "AS\n"
            "BEGIN\n"
            "  SELECT TOP p_top order_count FROM sales.v_customer_orders;\n"
            "END;");
        ctxPlan.objects.append(procObj);

        quesail::ConnectionProfile sqlSrvProf;
        sqlSrvProf.driver = quesail::DatabaseKind::SQLServer;
        quesail::ConnectionProfile dmProf;
        dmProf.driver = quesail::DatabaseKind::Dameng;
        quesail::alignSingleObjectIdentifierCaseAndSchema(sqlSrvProf, dmProf, ctxPlan, procObj);
        QVERIFY2(procObj.convertedDdl.contains(QStringLiteral("\"testaaa\".\"v_customer_orders\"")),
                 qPrintable(procObj.convertedDdl));
        QVERIFY2(procObj.convertedDdl.contains(QStringLiteral("\"order_count\"")),
                 qPrintable(procObj.convertedDdl));
        Q_UNUSED(hookCalledForView);
        Q_UNUSED(dataMigratedBeforeViewHook);
    }
};

QTEST_MAIN(MigrationV2Test)

#include "migration_v2_test.moc"
