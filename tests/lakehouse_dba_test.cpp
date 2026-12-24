// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "lakehouse_tools_dialog.hpp"
#include "quesail/lakehouse_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QLabel>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest/QtTest>
#include <stdexcept>

using namespace quesail;

class LakehouseDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void engineFamiliesAndQuoting() {
        QVERIFY(isLakehouseDbaKind(DatabaseKind::DatabricksSql));
        QVERIFY(isLakehouseDbaKind(DatabaseKind::SparkSql));
        QVERIFY(isLakehouseDbaKind(DatabaseKind::Hive));
        QVERIFY(isLakehouseDbaKind(DatabaseKind::Kyuubi));
        QVERIFY(isLakehouseDbaKind(DatabaseKind::Impala));
        QVERIFY(!isLakehouseDbaKind(DatabaseKind::MySQL));

        QCOMPARE(lakehouseDbaEngineFamily(DatabaseKind::DatabricksSql),
                 LakehouseDbaEngineFamily::Databricks);
        QCOMPARE(lakehouseDbaEngineFamily(DatabaseKind::Impala),
                 LakehouseDbaEngineFamily::Impala);

        QCOMPARE(quoteLakehouseDbaIdentifier(QStringLiteral("events"), DatabaseKind::SparkSql),
                 QStringLiteral("`events`"));
        QCOMPARE(quoteLakehouseDbaIdentifier(QStringLiteral("my`tbl"), DatabaseKind::SparkSql),
                 QStringLiteral("`my``tbl`"));
        QCOMPARE(quoteLakehouseDbaQualifiedTable(QStringLiteral("main.analytics.orders"),
                                                 DatabaseKind::DatabricksSql),
                 QStringLiteral("`main`.`analytics`.`orders`"));
        QCOMPARE(quoteLakehouseDbaQualifiedTable(QStringLiteral("analytics.orders"),
                                                 DatabaseKind::Impala),
                 QStringLiteral("`analytics`.`orders`"));
        QCOMPARE(quoteLakehouseDbaStringLiteral(QStringLiteral("a'b\\c")),
                 QStringLiteral("'a''b\\\\c'"));
    }

    void multiEngineSqlBuilders() {
        // Catalog / Schema / Tables / Describe / Partitions
        QCOMPARE(buildLakehouseDbaShowCatalogsSql(DatabaseKind::DatabricksSql),
                 QStringLiteral("SHOW CATALOGS;"));
        QCOMPARE(buildLakehouseDbaShowCatalogsSql(DatabaseKind::SparkSql),
                 QStringLiteral("SHOW CATALOGS;"));
        QCOMPARE(buildLakehouseDbaShowSchemasSql(DatabaseKind::DatabricksSql, QStringLiteral("main")),
                 QStringLiteral("SHOW SCHEMAS IN `main`;"));
        QCOMPARE(buildLakehouseDbaShowSchemasSql(DatabaseKind::Hive),
                 QStringLiteral("SHOW DATABASES;"));
        QCOMPARE(buildLakehouseDbaShowSchemasSql(DatabaseKind::Impala),
                 QStringLiteral("SHOW DATABASES;"));
        QCOMPARE(buildLakehouseDbaShowTablesSql(DatabaseKind::Kyuubi,
                                                QStringLiteral("dwd"),
                                                QStringLiteral("hive_cat")),
                 QStringLiteral("SHOW TABLES IN `hive_cat`.`dwd`;"));
        QCOMPARE(buildLakehouseDbaShowTablesSql(DatabaseKind::Impala, QStringLiteral("sales")),
                 QStringLiteral("SHOW TABLES IN `sales`;"));
        QCOMPARE(buildLakehouseDbaDescribeExtendedSql(DatabaseKind::Hive, QStringLiteral("ods.events")),
                 QStringLiteral("DESCRIBE EXTENDED `ods`.`events`;"));
        QCOMPARE(buildLakehouseDbaShowPartitionsSql(DatabaseKind::SparkSql, QStringLiteral("ods.events")),
                 QStringLiteral("SHOW PARTITIONS `ods`.`events`;"));

        // Delta Lake & Iceberg
        QCOMPARE(buildLakehouseDbaDeltaHistorySql(DatabaseKind::DatabricksSql,
                                                  QStringLiteral("main.db.tbl"),
                                                  999),
                 QStringLiteral("DESCRIBE HISTORY `main`.`db`.`tbl` LIMIT 500;"));
        QCOMPARE(buildLakehouseDbaOptimizeSql(DatabaseKind::DatabricksSql,
                                              QStringLiteral("main.db.tbl"),
                                              QStringList{QStringLiteral("dt"), QStringLiteral("user_id")}),
                 QStringLiteral("OPTIMIZE `main`.`db`.`tbl` ZORDER BY (`dt`, `user_id`);"));
        QCOMPARE(buildLakehouseDbaOptimizeSql(DatabaseKind::SparkSql, QStringLiteral("db.tbl")),
                 QStringLiteral("OPTIMIZE `db`.`tbl`;"));
        QCOMPARE(buildLakehouseDbaVacuumSql(DatabaseKind::Kyuubi, QStringLiteral("db.tbl"), 168),
                 QStringLiteral("VACUUM `db`.`tbl` RETAIN 168 HOURS;"));
        QCOMPARE(buildLakehouseDbaIcebergSnapshotsSql(DatabaseKind::SparkSql,
                                                      QStringLiteral("ice.db.events"),
                                                      20),
                 QStringLiteral("SELECT * FROM `ice`.`db`.`events`.snapshots ORDER BY committed_at DESC LIMIT 20;"));
        QCOMPARE(buildLakehouseDbaIcebergExpireSnapshotsSql(DatabaseKind::SparkSql,
                                                            QStringLiteral("ice.db.events"),
                                                            QStringLiteral("2026-01-01 00:00:00"),
                                                            5),
                 QStringLiteral("CALL system.expire_snapshots(table => 'ice.db.events', older_than => TIMESTAMP '2026-01-01 00:00:00', retain_last => 5);"));
        QCOMPARE(buildLakehouseDbaIcebergExpireSnapshotsSql(DatabaseKind::Hive,
                                                            QStringLiteral("db.events"),
                                                            QStringLiteral("2026-01-01 00:00:00"),
                                                            3),
                 QStringLiteral("ALTER TABLE `db`.`events` EXECUTE expire_snapshots('2026-01-01 00:00:00');"));

        // Repair, Statistics & Impala Metadata Sync
        QCOMPARE(buildLakehouseDbaMsckRepairSql(DatabaseKind::Hive, QStringLiteral("db.logs"), true),
                 QStringLiteral("MSCK REPAIR TABLE `db`.`logs` SYNC PARTITIONS;"));
        QCOMPARE(buildLakehouseDbaMsckRepairSql(DatabaseKind::DatabricksSql, QStringLiteral("main.db.logs"), true),
                 QStringLiteral("REPAIR TABLE `main`.`db`.`logs` SYNC METADATA;"));
        QCOMPARE(buildLakehouseDbaMsckRepairSql(DatabaseKind::Impala, QStringLiteral("db.logs"), false),
                 QStringLiteral("ALTER TABLE `db`.`logs` RECOVER PARTITIONS;"));
        QCOMPARE(buildLakehouseDbaAnalyzeTableSql(DatabaseKind::SparkSql, QStringLiteral("db.logs"), true),
                 QStringLiteral("ANALYZE TABLE `db`.`logs` COMPUTE STATISTICS FOR ALL COLUMNS;"));
        QCOMPARE(buildLakehouseDbaAnalyzeTableSql(DatabaseKind::Hive, QStringLiteral("db.logs"), false),
                 QStringLiteral("ANALYZE TABLE `db`.`logs` COMPUTE STATISTICS;"));
        QCOMPARE(buildLakehouseDbaAnalyzeTableSql(DatabaseKind::Impala, QStringLiteral("db.logs"), true),
                 QStringLiteral("COMPUTE STATS `db`.`logs`;"));
        QCOMPARE(buildLakehouseDbaImpalaInvalidateMetadataSql(),
                 QStringLiteral("INVALIDATE METADATA;"));
        QCOMPARE(buildLakehouseDbaImpalaInvalidateMetadataSql(QStringLiteral("db.logs")),
                 QStringLiteral("INVALIDATE METADATA `db`.`logs`;"));
        QCOMPARE(buildLakehouseDbaImpalaRefreshTableSql(QStringLiteral("db.logs")),
                 QStringLiteral("REFRESH `db`.`logs`;"));

        // Session conf, compactions, locks & cancel preview
        QCOMPARE(buildLakehouseDbaShowConfSql(DatabaseKind::SparkSql),
                 QStringLiteral("SET -v;"));
        QCOMPARE(buildLakehouseDbaShowConfSql(DatabaseKind::SparkSql, QStringLiteral("spark.sql.shuffle.partitions")),
                 QStringLiteral("SET spark.sql.shuffle.partitions;"));
        QCOMPARE(buildLakehouseDbaShowConfSql(DatabaseKind::Impala, QStringLiteral("ignored")),
                 QStringLiteral("SET;"));
        QCOMPARE(buildLakehouseDbaShowCompactionsSql(DatabaseKind::Hive, QStringLiteral("ods")),
                 QStringLiteral("SHOW COMPACTIONS IN `ods`;"));
        QCOMPARE(buildLakehouseDbaShowLocksSql(DatabaseKind::Hive, QStringLiteral("ods.events"), true),
                 QStringLiteral("SHOW LOCKS `ods`.`events` EXTENDED;"));

        const QString hiveCancel = buildLakehouseDbaCancelQueryPreview(DatabaseKind::Hive, QStringLiteral("hive_20260101_001"));
        QVERIFY(hiveCancel.contains(QStringLiteral("KILL QUERY 'hive_20260101_001';")));

        const QString dbxCancel = buildLakehouseDbaCancelQueryPreview(DatabaseKind::DatabricksSql, QStringLiteral("01ef-stmt-123"));
        QVERIFY(dbxCancel.contains(QStringLiteral("statements/01ef-stmt-123/cancel")));
        QVERIFY(dbxCancel.contains(QStringLiteral("<PASSWORD>")));

        const QString impCancel = buildLakehouseDbaCancelQueryPreview(DatabaseKind::Impala, QStringLiteral("a1b2c3:d4e5f6"));
        QVERIFY(impCancel.contains(QStringLiteral("cancel_query?query_id=a1b2c3:d4e5f6")));
    }

    void validationRejectsInvalidInputs() {
        QVERIFY_EXCEPTION_THROWN(quoteLakehouseDbaIdentifier(QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteLakehouseDbaIdentifier(QStringLiteral("bad\nname")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteLakehouseDbaIdentifier(QStringLiteral("a`b"), DatabaseKind::Impala), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteLakehouseDbaQualifiedTable(QStringLiteral("a.b.c.d")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteLakehouseDbaQualifiedTable(QStringLiteral("a.b.c"), DatabaseKind::Impala), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteLakehouseDbaQualifiedTable(QStringLiteral("a..b")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteLakehouseDbaQualifiedTable(QStringLiteral("`unclosed.b")), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildLakehouseDbaShowCatalogsSql(DatabaseKind::Impala), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildLakehouseDbaShowCatalogsSql(DatabaseKind::PostgreSQL), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildLakehouseDbaShowSchemasSql(DatabaseKind::Impala, QStringLiteral("main")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildLakehouseDbaShowTablesSql(DatabaseKind::SparkSql, QString{}, QStringLiteral("main")), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildLakehouseDbaDeltaHistorySql(DatabaseKind::Hive, QStringLiteral("db.t")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildLakehouseDbaOptimizeSql(DatabaseKind::Impala, QStringLiteral("db.t")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildLakehouseDbaVacuumSql(DatabaseKind::SparkSql, QStringLiteral("db.t"), -1), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildLakehouseDbaIcebergSnapshotsSql(DatabaseKind::Impala, QStringLiteral("db.t")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildLakehouseDbaIcebergExpireSnapshotsSql(DatabaseKind::SparkSql, QStringLiteral("db.t"), QStringLiteral("not-a-date"), 5), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildLakehouseDbaIcebergExpireSnapshotsSql(DatabaseKind::SparkSql, QStringLiteral("db.t"), QStringLiteral("2026-01-01 00:00:00"), 0), std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildLakehouseDbaShowCompactionsSql(DatabaseKind::Impala), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildLakehouseDbaShowLocksSql(DatabaseKind::DatabricksSql), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildLakehouseDbaShowConfSql(DatabaseKind::SparkSql, QStringLiteral("bad; DROP TABLE t")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildLakehouseDbaCancelQueryPreview(DatabaseKind::Hive, QStringLiteral("id'; DROP TABLE t")), std::runtime_error);
    }

    void secretRedactionAndSensitiveKeys() {
        QVERIFY(isLakehouseDbaSensitiveKey(QStringLiteral("aws_secret_access_key")));
        QVERIFY(isLakehouseDbaSensitiveKey(QStringLiteral("spark.hadoop.fs.s3a.secret.key")));
        QVERIFY(isLakehouseDbaSensitiveKey(QStringLiteral("hive_password")));
        QVERIFY(isLakehouseDbaSensitiveKey(QStringLiteral("databricks_token")));
        QVERIFY(!isLakehouseDbaSensitiveKey(QStringLiteral("spark.sql.shuffle.partitions")));

        const QString raw = QStringLiteral("api_key='supersecret' aws_secret_access_key=XYZ123 Bearer abcdef.gh");
        const QString masked = redactLakehouseDbaSecrets(raw);
        QVERIFY(!masked.contains(QStringLiteral("supersecret")));
        QVERIFY(!masked.contains(QStringLiteral("XYZ123")));
        QVERIFY(!masked.contains(QStringLiteral("abcdef.gh")));
        QVERIFY(masked.contains(QStringLiteral("<REDACTED>")));
    }

    void queryResultParsers() {
        // Catalog list
        QueryResult catRes;
        catRes.columns = QStringList{
            QStringLiteral("namespace"), QStringLiteral("tableName"), QStringLiteral("isTemporary")
        };
        catRes.rows.append(QVector<QVariant>{QStringLiteral("analytics"), QStringLiteral("events"), false});
        const auto catEntries = parseLakehouseDbaCatalogList(catRes, QStringLiteral("TABLE"));
        QCOMPARE(int(catEntries.size()), 1);
        QCOMPARE(catEntries.at(0).kind, QStringLiteral("TABLE"));
        QCOMPARE(catEntries.at(0).namespaceName, QStringLiteral("analytics"));
        QCOMPARE(catEntries.at(0).name, QStringLiteral("events"));

        // Describe extended
        QueryResult descRes;
        descRes.columns = QStringList{
            QStringLiteral("col_name"), QStringLiteral("data_type"), QStringLiteral("comment")
        };
        descRes.rows.append(QVector<QVariant>{QStringLiteral("Location"), QStringLiteral("s3://bucket/events"), QString{}});
        const auto descRows = parseLakehouseDbaDescribeExtended(descRes);
        QCOMPARE(int(descRows.size()), 1);
        QCOMPARE(descRows.at(0).dataType, QStringLiteral("s3://bucket/events"));

        // Partitions
        QueryResult partRes;
        partRes.columns = QStringList{QStringLiteral("partition"), QStringLiteral("#Rows")};
        partRes.rows.append(QVector<QVariant>{QStringLiteral("dt=2026-01-01/region=us"), qint64(1024)});
        const auto parts = parseLakehouseDbaPartitions(partRes);
        QCOMPARE(int(parts.size()), 1);
        QCOMPARE(parts.at(0).partition, QStringLiteral("dt=2026-01-01/region=us"));
        QVERIFY(parts.at(0).detail.contains(QStringLiteral("1024")));

        // Delta history
        QueryResult histRes;
        histRes.columns = QStringList{
            QStringLiteral("version"), QStringLiteral("timestamp"), QStringLiteral("userName"),
            QStringLiteral("operation"), QStringLiteral("operationParameters"),
            QStringLiteral("readVersion"), QStringLiteral("isolationLevel"), QStringLiteral("isBlindAppend")
        };
        histRes.rows.append(QVector<QVariant>{
            qint64(12), QStringLiteral("2026-01-02 10:00:00"), QStringLiteral("etl_bot"),
            QStringLiteral("OPTIMIZE"), QStringLiteral("zOrderBy=[dt]"), qint64(11),
            QStringLiteral("SnapshotIsolation"), QStringLiteral("false")
        });
        const auto hist = parseLakehouseDbaDeltaHistory(histRes);
        QCOMPARE(int(hist.size()), 1);
        QCOMPARE(hist.at(0).version, qint64(12));
        QCOMPARE(hist.at(0).operation, QStringLiteral("OPTIMIZE"));

        // Iceberg snapshots
        QueryResult snapRes;
        snapRes.columns = QStringList{
            QStringLiteral("committed_at"), QStringLiteral("snapshot_id"), QStringLiteral("parent_id"),
            QStringLiteral("operation"), QStringLiteral("manifest_list"), QStringLiteral("summary")
        };
        snapRes.rows.append(QVector<QVariant>{
            QStringLiteral("2026-01-03 12:00:00"), QStringLiteral("9988776655"),
            QStringLiteral("1122334455"), QStringLiteral("append"),
            QStringLiteral("s3://lake/meta/snap.avro"), QStringLiteral("added-records=500")
        });
        const auto snaps = parseLakehouseDbaIcebergSnapshots(snapRes);
        QCOMPARE(int(snaps.size()), 1);
        QCOMPARE(snaps.at(0).snapshotId, QStringLiteral("9988776655"));

        // Session conf (single-column key=value + secret redaction)
        QueryResult confRes;
        confRes.columns = QStringList{QStringLiteral("set")};
        confRes.rows.append(QVector<QVariant>{QStringLiteral("spark.sql.shuffle.partitions=200")});
        confRes.rows.append(QVector<QVariant>{QStringLiteral("hive_password=mySecretValue")});
        const auto confs = parseLakehouseDbaConf(confRes);
        QCOMPARE(int(confs.size()), 2);
        QCOMPARE(confs.at(0).value, QStringLiteral("200"));
        QCOMPARE(confs.at(1).value, QStringLiteral("<REDACTED>"));
        QVERIFY(confs.at(1).redacted);

        // Compactions
        QueryResult compRes;
        compRes.columns = QStringList{
            QStringLiteral("compactionId"), QStringLiteral("dbname"), QStringLiteral("tabname"),
            QStringLiteral("partname"), QStringLiteral("type"), QStringLiteral("state"),
            QStringLiteral("workerid"), QStringLiteral("starttime"), QStringLiteral("duration")
        };
        compRes.rows.append(QVector<QVariant>{
            QStringLiteral("42"), QStringLiteral("ods"), QStringLiteral("events"),
            QStringLiteral("dt=2026-01-01"), QStringLiteral("MAJOR"), QStringLiteral("working"),
            QStringLiteral("worker-1"), QStringLiteral("2026-01-01 01:00:00"), QStringLiteral("15s")
        });
        const auto comps = parseLakehouseDbaCompactions(compRes);
        QCOMPARE(int(comps.size()), 1);
        QCOMPARE(comps.at(0).state, QStringLiteral("working"));

        // Locks
        QueryResult lockRes;
        lockRes.columns = QStringList{
            QStringLiteral("Lock ID"), QStringLiteral("Database"), QStringLiteral("Table"),
            QStringLiteral("Partition"), QStringLiteral("State"), QStringLiteral("Type"),
            QStringLiteral("Transaction ID"), QStringLiteral("User"), QStringLiteral("Hostname")
        };
        lockRes.rows.append(QVector<QVariant>{
            QStringLiteral("77"), QStringLiteral("ods"), QStringLiteral("events"),
            QString{}, QStringLiteral("ACQUIRED"), QStringLiteral("SHARED_READ"),
            QStringLiteral("900"), QStringLiteral("alice"), QStringLiteral("host1")
        });
        const auto locks = parseLakehouseDbaLocks(lockRes);
        QCOMPARE(int(locks.size()), 1);
        QCOMPARE(locks.at(0).lockType, QStringLiteral("SHARED_READ"));
    }

    void dialogPagesPreviewsAcrossEnginesAndThemes() {
        const QString originalTheme = currentThemeId();
        const QStringList themes = QStringList{
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green")
        };

        // 1. Databricks SQL profile
        ConnectionProfile dbx;
        dbx.name = QStringLiteral("Test Databricks");
        dbx.driver = DatabaseKind::DatabricksSql;
        dbx.host = QStringLiteral("workspace.example.com");
        dbx.port = 443;
        dbx.database = QStringLiteral("analytics");
        dbx.user = QStringLiteral("data_eng");
        dbx.password = QStringLiteral("NEVER_SHOW_THIS_PASSWORD");

        QPointer<ui::LakehouseToolsDialog> dbxDlg(new ui::LakehouseToolsDialog(dbx));
        QVERIFY(!dbxDlg.isNull());
        QVERIFY(dbxDlg->testAttribute(Qt::WA_DeleteOnClose));

        auto *sidebar = dbxDlg->findChild<QListWidget *>(QStringLiteral("lakehouseSidebar"));
        auto *pages = dbxDlg->findChild<QStackedWidget *>(QStringLiteral("lakehousePages"));
        auto *console = dbxDlg->findChild<QPlainTextEdit *>(QStringLiteral("lakehouseConsole"));
        auto *engineBadge = dbxDlg->findChild<QLabel *>(QStringLiteral("lakehouseEngineBadge"));
        QVERIFY(sidebar != nullptr);
        QVERIFY(pages != nullptr);
        QVERIFY(console != nullptr);
        QVERIFY(engineBadge != nullptr);
        QCOMPARE(pages->count(), 4);
        QCOMPARE(engineBadge->text(), QStringLiteral("Databricks SQL"));

        for (int i = 0; i < 4; ++i) {
            sidebar->setCurrentRow(i);
            QCOMPARE(pages->currentIndex(), i);
            QCOMPARE(dbxDlg->currentPageIndex(), i);
        }

        // Catalog & Optimize previews
        dbxDlg->switchToPage(0);
        dbxDlg->setCatalogFilterValues(QStringLiteral("main"), QStringLiteral("analytics"), QStringLiteral("main.analytics.orders"));
        dbxDlg->findChild<QPushButton *>(QStringLiteral("lakehousePreviewCatalogsBtn"))->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("SHOW CATALOGS;")));

        dbxDlg->switchToPage(1);
        dbxDlg->setSnapshotFormValues(QStringLiteral("main.analytics.orders"), QStringLiteral("dt, user_id"), 168);
        dbxDlg->findChild<QPushButton *>(QStringLiteral("lakehousePreviewOptimizeBtn"))->click();
        QVERIFY(console->toPlainText().contains(
            QStringLiteral("OPTIMIZE `main`.`analytics`.`orders` ZORDER BY (`dt`, `user_id`);")));

        dbxDlg->switchToPage(3);
        dbxDlg->setDiagnosticsFormValues(QString{}, QString{}, QStringLiteral("stmt-42"));
        dbxDlg->findChild<QPushButton *>(QStringLiteral("lakehousePreviewCancelBtn"))->click();
        QVERIFY(console->toPlainText().contains(QStringLiteral("stmt-42")));
        QVERIFY(!console->toPlainText().contains(QStringLiteral("NEVER_SHOW_THIS_PASSWORD")));

        for (int i = 0; i < int(themes.size()); ++i) {
            setCurrentThemeId(themes.at(i));
            ui::notifyThemeRefreshes();
            dbxDlg->refreshThemeStyles();
            QCoreApplication::processEvents();
        }
        dbxDlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(dbxDlg.isNull());

        // 2. Hive profile
        ConnectionProfile hive;
        hive.name = QStringLiteral("Test Hive");
        hive.driver = DatabaseKind::Hive;
        hive.host = QStringLiteral("127.0.0.1");
        hive.port = 10000;
        hive.database = QStringLiteral("ods");
        hive.user = QStringLiteral("hive");

        QPointer<ui::LakehouseToolsDialog> hiveDlg(new ui::LakehouseToolsDialog(hive));
        hiveDlg->switchToPage(2);
        hiveDlg->setRepairFormValues(QStringLiteral("ods.events"), true, true);
        hiveDlg->findChild<QPushButton *>(QStringLiteral("lakehousePreviewMsckBtn"))->click();
        QVERIFY(hiveDlg->consoleText().contains(
            QStringLiteral("MSCK REPAIR TABLE `ods`.`events` SYNC PARTITIONS;")));
        hiveDlg->switchToPage(3);
        hiveDlg->findChild<QPushButton *>(QStringLiteral("lakehousePreviewCompactionsBtn"))->click();
        QVERIFY(hiveDlg->consoleText().contains(QStringLiteral("SHOW COMPACTIONS;")));
        hiveDlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(hiveDlg.isNull());

        // 3. Impala profile
        ConnectionProfile impala;
        impala.name = QStringLiteral("Test Impala");
        impala.driver = DatabaseKind::Impala;
        impala.host = QStringLiteral("127.0.0.1");
        impala.port = 21050;
        impala.database = QStringLiteral("sales");
        impala.user = QStringLiteral("impala");

        QPointer<ui::LakehouseToolsDialog> impDlg(new ui::LakehouseToolsDialog(impala));
        impDlg->switchToPage(2);
        impDlg->setRepairFormValues(QStringLiteral("sales.orders"), false, true);
        impDlg->findChild<QPushButton *>(QStringLiteral("lakehousePreviewAnalyzeBtn"))->click();
        QVERIFY(impDlg->consoleText().contains(QStringLiteral("COMPUTE STATS `sales`.`orders`;")));
        impDlg->findChild<QPushButton *>(QStringLiteral("lakehousePreviewInvalidateBtn"))->click();
        QVERIFY(impDlg->consoleText().contains(QStringLiteral("INVALIDATE METADATA `sales`.`orders`;")));
        impDlg->findChild<QPushButton *>(QStringLiteral("lakehousePreviewRefreshBtn"))->click();
        QVERIFY(impDlg->consoleText().contains(QStringLiteral("REFRESH `sales`.`orders`;")));
        impDlg->close();
        QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
        QVERIFY(impDlg.isNull());

        setCurrentThemeId(originalTheme);
        ui::notifyThemeRefreshes();
    }
};

QTEST_MAIN(LakehouseDbaTest)
#include "lakehouse_dba_test.moc"
