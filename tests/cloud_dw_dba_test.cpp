// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "cloud_dw_tools_dialog.hpp"
#include "quesail/cloud_dw_dba.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QApplication>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QStackedWidget>
#include <QtTest/QtTest>
#include <limits>
#include <stdexcept>

using namespace quesail;

class CloudDwDbaTest final : public QObject {
    Q_OBJECT

private slots:
    void engineDetectionAndQuoting() {
        QCOMPARE(detectCloudDwDbaEngine(DatabaseKind::BigQuery), CloudDwDbaEngine::BigQuery);
        QCOMPARE(detectCloudDwDbaEngine(DatabaseKind::Redshift), CloudDwDbaEngine::Redshift);
        QCOMPARE(detectCloudDwDbaEngine(DatabaseKind::Hologres), CloudDwDbaEngine::Hologres);

        QCOMPARE(quoteCloudDwDbaIdentifier(CloudDwDbaEngine::BigQuery, QStringLiteral("my`ds")),
                 QStringLiteral("`my\\`ds`"));
        QCOMPARE(quoteCloudDwDbaIdentifier(CloudDwDbaEngine::Redshift, QStringLiteral("a\"b")),
                 QStringLiteral("\"a\"\"b\""));
        QCOMPARE(quoteCloudDwDbaIdentifier(CloudDwDbaEngine::Hologres, QStringLiteral("events")),
                 QStringLiteral("\"events\""));
        QCOMPARE(validateCloudDwDbaRegion(QStringLiteral("EU")), QStringLiteral("region-eu"));
        QCOMPARE(validateCloudDwDbaRegion(QString{}), QStringLiteral("region-us"));
    }

    void jobCostAndStorageSqlBuilders() {
        // BigQuery Page 0 & Page 1
        const QString bqJobs = buildCloudDwDbaJobCostSql(
            CloudDwDbaEngine::BigQuery, QStringLiteral("region-us"), 12, 2.5, 50);
        QVERIFY(bqJobs.contains(QStringLiteral("`region-us`.INFORMATION_SCHEMA.JOBS_BY_PROJECT")));
        QVERIFY(bqJobs.contains(QStringLiteral("total_slot_ms")));
        QVERIFY(bqJobs.contains(QStringLiteral("total_bytes_billed")));
        QVERIFY(bqJobs.contains(QStringLiteral("INTERVAL 12 HOUR")));
        QVERIFY(bqJobs.contains(QStringLiteral(">= 2500")));
        QVERIFY(bqJobs.contains(QStringLiteral("LIMIT 50;")));

        const QString bqStorage = buildCloudDwDbaTableStorageSql(
            CloudDwDbaEngine::BigQuery, QStringLiteral("analytics"), QStringLiteral("events"),
            QStringLiteral("region-us"), 80);
        QVERIFY(bqStorage.contains(QStringLiteral("`region-us`.INFORMATION_SCHEMA.TABLE_STORAGE")));
        QVERIFY(bqStorage.contains(QStringLiteral("table_schema = 'analytics'")));
        QVERIFY(bqStorage.contains(QStringLiteral("table_name = 'events'")));
        QVERIFY(bqStorage.contains(QStringLiteral("LIMIT 80;")));

        // Redshift Page 0 & Page 1
        const QString rsJobs = buildCloudDwDbaJobCostSql(
            CloudDwDbaEngine::Redshift, {}, 6, 1.0, 999);
        QVERIFY(rsJobs.contains(QStringLiteral("FROM SVL_QLOG")));
        QVERIFY(rsJobs.contains(QStringLiteral("DATEADD(hour, -6, GETDATE())")));
        QVERIFY(rsJobs.contains(QStringLiteral("LIMIT 500;")));

        const QString rsStorage = buildCloudDwDbaTableStorageSql(
            CloudDwDbaEngine::Redshift, QStringLiteral("public"), QStringLiteral("sales"), {}, 0);
        QVERIFY(rsStorage.contains(QStringLiteral("FROM SVV_TABLE_INFO")));
        QVERIFY(rsStorage.contains(QStringLiteral("\"schema\" = 'public'")));
        QVERIFY(rsStorage.contains(QStringLiteral("unsorted")));
        QVERIFY(rsStorage.contains(QStringLiteral("LIMIT 1;")));

        // Hologres Page 0 & Page 1
        const QString hgJobs = buildCloudDwDbaJobCostSql(
            CloudDwDbaEngine::Hologres, {}, 24, 0.5, 40);
        QVERIFY(hgJobs.contains(QStringLiteral("FROM hologres.hg_query_log")));
        QVERIFY(hgJobs.contains(QStringLiteral("cpu_time_ms")));
        QVERIFY(hgJobs.contains(QStringLiteral("INTERVAL '24 hours'")));
        QVERIFY(hgJobs.contains(QStringLiteral("LIMIT 40;")));

        const QString hgStorage = buildCloudDwDbaTableStorageSql(
            CloudDwDbaEngine::Hologres, QStringLiteral("dw"), QStringLiteral("orders"), {}, 30);
        QVERIFY(hgStorage.contains(QStringLiteral("FROM hologres.hg_table_storage_status")));
        QVERIFY(hgStorage.contains(QStringLiteral("shard_count")));
        QVERIFY(hgStorage.contains(QStringLiteral("LIMIT 30;")));
    }

    void locksAndMaintenanceSqlBuilders() {
        // Page 2: Locks & Sessions
        const QString rsLocks = buildCloudDwDbaLocksAndSessionsSql(CloudDwDbaEngine::Redshift, {}, 25);
        QVERIFY(rsLocks.contains(QStringLiteral("FROM STV_LOCKS")));
        QCOMPARE(buildCloudDwDbaCancelSessionSql(CloudDwDbaEngine::Redshift, QStringLiteral("12345")),
                 QStringLiteral("CANCEL 12345;"));

        const QString hgLocks = buildCloudDwDbaLocksAndSessionsSql(CloudDwDbaEngine::Hologres, {}, 25);
        QVERIFY(hgLocks.contains(QStringLiteral("FROM pg_locks")));
        QVERIFY(hgLocks.contains(QStringLiteral("pg_stat_activity")));
        QCOMPARE(buildCloudDwDbaCancelSessionSql(CloudDwDbaEngine::Hologres, QStringLiteral("67890")),
                 QStringLiteral("SELECT pg_terminate_backend(67890);"));

        const QString bqLocks = buildCloudDwDbaLocksAndSessionsSql(
            CloudDwDbaEngine::BigQuery, QStringLiteral("region-eu"), 20);
        QVERIFY(bqLocks.contains(QStringLiteral("`region-eu`.INFORMATION_SCHEMA.JOBS_BY_PROJECT")));
        QVERIFY(bqLocks.contains(QStringLiteral("state IN ('PENDING', 'RUNNING')")));
        const QString bqCancel = buildCloudDwDbaCancelSessionSql(
            CloudDwDbaEngine::BigQuery, QStringLiteral("bquxjob_1234"));
        QVERIFY(bqCancel.contains(QStringLiteral("bq cancel bquxjob_1234")));

        // Page 3: VACUUM, ANALYZE, Export, MV, Table Group
        QCOMPARE(buildCloudDwDbaVacuumSql(
                     CloudDwDbaEngine::Redshift, QStringLiteral("public"), QStringLiteral("sales"), QStringLiteral("SORT ONLY")),
                 QStringLiteral("VACUUM SORT ONLY \"public\".\"sales\";"));
        QCOMPARE(buildCloudDwDbaAnalyzeSql(
                     CloudDwDbaEngine::Redshift, QStringLiteral("public"), QStringLiteral("sales")),
                 QStringLiteral("ANALYZE \"public\".\"sales\";"));
        const QString rsUnload = buildCloudDwDbaExportSql(
            CloudDwDbaEngine::Redshift, QStringLiteral("public"), QStringLiteral("sales"),
            QStringLiteral("s3://my-bucket/out/"), QStringLiteral("PARQUET"),
            QStringLiteral("arn:aws:iam::123456789012:role/MyRole"));
        QVERIFY(rsUnload.contains(QStringLiteral("UNLOAD (")));
        QVERIFY(rsUnload.contains(QStringLiteral("IAM_ROLE '<IAM_ROLE>'")));
        QVERIFY(!rsUnload.contains(QStringLiteral("123456789012")));

        const QString bqExport = buildCloudDwDbaExportSql(
            CloudDwDbaEngine::BigQuery, QStringLiteral("analytics"), QStringLiteral("events"),
            QStringLiteral("gs://my-bucket/out/*.parquet"), QStringLiteral("PARQUET"));
        QVERIFY(bqExport.contains(QStringLiteral("EXPORT DATA OPTIONS")));
        QVERIFY(bqExport.contains(QStringLiteral("gs://my-bucket/out/*.parquet")));
        QVERIFY(buildCloudDwDbaMaterializedViewSql(
                    CloudDwDbaEngine::BigQuery, QStringLiteral("analytics"), QStringLiteral("mv_kpi"))
                    .contains(QStringLiteral("BQ.REFRESH_MATERIALIZED_VIEW")));
        QVERIFY(buildCloudDwDbaVacuumSql(
                    CloudDwDbaEngine::BigQuery, QStringLiteral("analytics"), QStringLiteral("events"))
                    .startsWith(QLatin1String("--")));

        QCOMPARE(buildCloudDwDbaVacuumSql(
                     CloudDwDbaEngine::Hologres, QStringLiteral("public"), QStringLiteral("orders"), QStringLiteral("ANALYZE")),
                 QStringLiteral("VACUUM ANALYZE \"public\".\"orders\";"));
        QCOMPARE(buildCloudDwDbaHologresTableGroupSql(
                     QStringLiteral("create"), QStringLiteral("tg_core"), 40),
                 QStringLiteral("CALL hg_create_table_group('tg_core', 40);"));
        QCOMPARE(buildCloudDwDbaHologresTableGroupSql(
                     QStringLiteral("move"), QStringLiteral("tg_core"), 40, QStringLiteral("public"), QStringLiteral("orders")),
                 QStringLiteral("CALL hg_move_table_to_table_group('\"public\".\"orders\"', 'tg_core');"));
        QVERIFY(buildCloudDwDbaHologresTableGroupSql(QStringLiteral("inspect"), QString{})
                    .contains(QStringLiteral("hologres.hg_table_group_properties")));
    }

    void validationAndCredentialRejections() {
        QVERIFY_EXCEPTION_THROWN(validateCloudDwDbaRegion(QStringLiteral("bad region; DROP")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteCloudDwDbaIdentifier(CloudDwDbaEngine::Redshift, QString{}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(quoteCloudDwDbaIdentifier(CloudDwDbaEngine::BigQuery, QStringLiteral("bad\nname")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildCloudDwDbaJobCostSql(CloudDwDbaEngine::BigQuery, QStringLiteral("region-us"), 1, -1.0, 10), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildCloudDwDbaJobCostSql(CloudDwDbaEngine::BigQuery, QStringLiteral("region-us"), 1, std::numeric_limits<double>::quiet_NaN(), 10), std::runtime_error);

        // Credential keyword & token rejections (including underscore-joined names)
        QVERIFY_EXCEPTION_THROWN(validateCloudDwDbaNoCredentials(QStringLiteral("aws_secret_access_key=abc")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(validateCloudDwDbaNoCredentials(QStringLiteral("my_password=123")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(validateCloudDwDbaNoCredentials(QStringLiteral("AKIAIOSFODNN7EXAMPLE")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(validateCloudDwDbaNoCredentials(QStringLiteral("AIzaSyDUMMYDUMMYDUMMY123456")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildCloudDwDbaExportSql(
                                     CloudDwDbaEngine::Redshift, QStringLiteral("public"), QStringLiteral("t"),
                                     QStringLiteral("s3://bucket/?aws_access_key_id=AKIAIOSFODNN7EXAMPLE")),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildCloudDwDbaExportSql(
                                     CloudDwDbaEngine::BigQuery, QStringLiteral("ds"), QStringLiteral("t"),
                                     QStringLiteral("s3://wrong-scheme/")),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildCloudDwDbaExportSql(
                                     CloudDwDbaEngine::Redshift, QStringLiteral("public"), QStringLiteral("t"),
                                     QStringLiteral("gs://wrong-scheme/")),
                                 std::runtime_error);

        QVERIFY_EXCEPTION_THROWN(buildCloudDwDbaCancelSessionSql(CloudDwDbaEngine::Redshift, QStringLiteral("0")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildCloudDwDbaCancelSessionSql(CloudDwDbaEngine::Hologres, QStringLiteral("-5")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildCloudDwDbaCancelSessionSql(CloudDwDbaEngine::BigQuery, QStringLiteral("bad job; rm")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildCloudDwDbaVacuumSql(CloudDwDbaEngine::Redshift, QStringLiteral("public"), QStringLiteral("t"), QStringLiteral("INVALID")), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildCloudDwDbaHologresTableGroupSql(QStringLiteral("create"), QStringLiteral("tg"), 0), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(buildCloudDwDbaHologresTableGroupSql(QStringLiteral("drop"), QStringLiteral("tg"), 10), std::runtime_error);
    }

    void queryResultParsers() {
        // BigQuery Job Cost
        QueryResult bqJobRes;
        bqJobRes.columns = QStringList{
            QStringLiteral("job_id"), QStringLiteral("user_email"), QStringLiteral("state"),
            QStringLiteral("job_type"), QStringLiteral("duration_ms"),
            QStringLiteral("total_bytes_processed"), QStringLiteral("total_bytes_billed"),
            QStringLiteral("total_slot_ms"), QStringLiteral("cache_hit"), QStringLiteral("query")};
        bqJobRes.rows.append(QVector<QVariant>{
            QStringLiteral("job_1"), QStringLiteral("alice@example.com"), QStringLiteral("DONE"),
            QStringLiteral("QUERY"), 1250.5, qint64(10485760), qint64(10485760),
            qint64(4500), true, QStringLiteral("SELECT 1")});
        const auto jobs = parseCloudDwDbaJobCost(CloudDwDbaEngine::BigQuery, bqJobRes);
        QCOMPARE(int(jobs.size()), 1);
        QCOMPARE(jobs.at(0).jobOrQueryId, QStringLiteral("job_1"));
        QCOMPARE(jobs.at(0).totalBytesBilled, qint64(10485760));
        QCOMPARE(jobs.at(0).slotMsOrCpuMs, qint64(4500));
        QVERIFY(jobs.at(0).cacheHitOrAborted);

        // Redshift Storage (size_mb conversion)
        QueryResult rsStorRes;
        rsStorRes.columns = QStringList{
            QStringLiteral("schema"), QStringLiteral("table"), QStringLiteral("diststyle"),
            QStringLiteral("sortkey1"), QStringLiteral("size_mb"), QStringLiteral("tbl_rows"),
            QStringLiteral("unsorted"), QStringLiteral("stats_off")};
        rsStorRes.rows.append(QVector<QVariant>{
            QStringLiteral("public"), QStringLiteral("sales"), QStringLiteral("KEY(id)"),
            QStringLiteral("dt"), qint64(256), qint64(5000000), 12.5, 4.0});
        const auto rsStor = parseCloudDwDbaTableStorage(CloudDwDbaEngine::Redshift, rsStorRes);
        QCOMPARE(int(rsStor.size()), 1);
        QCOMPARE(rsStor.at(0).totalBytes, qint64(256) * 1024LL * 1024LL);
        QCOMPARE(rsStor.at(0).bloatOrUnsortedPct, 12.5);

        // Hologres Storage
        QueryResult hgStorRes;
        hgStorRes.columns = QStringList{
            QStringLiteral("schema_name"), QStringLiteral("table_name"),
            QStringLiteral("total_size"), QStringLiteral("hot_size"), QStringLiteral("cold_size"),
            QStringLiteral("shard_count"), QStringLiteral("row_count"), QStringLiteral("orientation")};
        hgStorRes.rows.append(QVector<QVariant>{
            QStringLiteral("dw"), QStringLiteral("orders"), qint64(4096000),
            qint64(3096000), qint64(1000000), qint64(40), qint64(90000), QStringLiteral("column")});
        const auto hgStor = parseCloudDwDbaTableStorage(CloudDwDbaEngine::Hologres, hgStorRes);
        QCOMPARE(int(hgStor.size()), 1);
        QCOMPARE(hgStor.at(0).shardCount, qint64(40));
        QCOMPARE(hgStor.at(0).distOrOrientation, QStringLiteral("column"));

        // Hologres Locks
        QueryResult lockRes;
        lockRes.columns = QStringList{
            QStringLiteral("pid"), QStringLiteral("usename"), QStringLiteral("datname"),
            QStringLiteral("object_name"), QStringLiteral("lock_mode"), QStringLiteral("granted"),
            QStringLiteral("state"), QStringLiteral("wait_event")};
        lockRes.rows.append(QVector<QVariant>{
            qint64(4321), QStringLiteral("bi_user"), QStringLiteral("prod"),
            QStringLiteral("orders"), QStringLiteral("AccessExclusiveLock"), false,
            QStringLiteral("active"), QStringLiteral("Lock")});
        const auto locks = parseCloudDwDbaLocksAndSessions(CloudDwDbaEngine::Hologres, lockRes);
        QCOMPARE(int(locks.size()), 1);
        QCOMPARE(locks.at(0).pidOrJobId, QStringLiteral("4321"));
        QVERIFY(!locks.at(0).granted);
    }

    void dialogPagesPreviewsAndThemesAcrossAllEngines() {
        const QVector<DatabaseKind> engines{
            DatabaseKind::BigQuery,
            DatabaseKind::Redshift,
            DatabaseKind::Hologres
        };
        const QString originalTheme = currentThemeId();
        const QStringList themes = QStringList{
            QStringLiteral("light"),
            QStringLiteral("dark"),
            QStringLiteral("light-yellow"),
            QStringLiteral("light-green")
        };

        for (int e = 0; e < int(engines.size()); ++e) {
            ConnectionProfile profile;
            profile.name = QStringLiteral("Test CloudDW");
            profile.driver = engines.at(e);
            profile.host = QStringLiteral("cloud.example.com");
            profile.port = 5432;
            profile.user = QStringLiteral("dba_user");
            profile.database = QStringLiteral("warehouse");
            profile.bigQueryLocation = QStringLiteral("region-us");

            QPointer<ui::CloudDwToolsDialog> dlg(new ui::CloudDwToolsDialog(profile));
            QVERIFY(!dlg.isNull());
            QVERIFY(dlg->testAttribute(Qt::WA_DeleteOnClose));

            auto *sidebar = dlg->findChild<QListWidget *>(QStringLiteral("cloudDwSidebar"));
            auto *pages = dlg->findChild<QStackedWidget *>(QStringLiteral("cloudDwPages"));
            auto *console = dlg->findChild<QPlainTextEdit *>(QStringLiteral("cloudDwConsole"));
            QVERIFY(sidebar != nullptr);
            QVERIFY(pages != nullptr);
            QVERIFY(console != nullptr);
            QCOMPARE(pages->count(), 4);

            for (int i = 0; i < 4; ++i) {
                sidebar->setCurrentRow(i);
                QCOMPARE(pages->currentIndex(), i);
                QCOMPARE(dlg->currentPageIndex(), i);
            }

            // Page 0 preview button
            dlg->switchToPage(0);
            auto *jobPreviewBtn = dlg->findChild<QPushButton *>(QStringLiteral("cloudDwPreviewJobCostBtn"));
            QVERIFY(jobPreviewBtn != nullptr);
            jobPreviewBtn->click();
            if (engines.at(e) == DatabaseKind::BigQuery)
                QVERIFY(console->toPlainText().contains(QStringLiteral("JOBS_BY_PROJECT")));
            else if (engines.at(e) == DatabaseKind::Redshift)
                QVERIFY(console->toPlainText().contains(QStringLiteral("SVL_QLOG")));
            else
                QVERIFY(console->toPlainText().contains(QStringLiteral("hologres.hg_query_log")));

            // Page 1 preview button
            dlg->switchToPage(1);
            auto *storPreviewBtn = dlg->findChild<QPushButton *>(QStringLiteral("cloudDwPreviewStorageBtn"));
            QVERIFY(storPreviewBtn != nullptr);
            storPreviewBtn->click();
            if (engines.at(e) == DatabaseKind::BigQuery)
                QVERIFY(console->toPlainText().contains(QStringLiteral("TABLE_STORAGE")));
            else if (engines.at(e) == DatabaseKind::Redshift)
                QVERIFY(console->toPlainText().contains(QStringLiteral("SVV_TABLE_INFO")));
            else
                QVERIFY(console->toPlainText().contains(QStringLiteral("hologres.hg_table_storage_status")));

            // Page 2 preview buttons
            dlg->switchToPage(2);
            auto *locksPreviewBtn = dlg->findChild<QPushButton *>(QStringLiteral("cloudDwPreviewLocksBtn"));
            QVERIFY(locksPreviewBtn != nullptr);
            locksPreviewBtn->click();
            dlg->setCancelSessionId(engines.at(e) == DatabaseKind::BigQuery
                                        ? QStringLiteral("job_999")
                                        : QStringLiteral("7777"));
            auto *cancelPreviewBtn = dlg->findChild<QPushButton *>(QStringLiteral("cloudDwPreviewCancelSessionBtn"));
            QVERIFY(cancelPreviewBtn != nullptr);
            cancelPreviewBtn->click();
            if (engines.at(e) == DatabaseKind::BigQuery)
                QVERIFY(console->toPlainText().contains(QStringLiteral("bq cancel job_999")));
            else if (engines.at(e) == DatabaseKind::Redshift)
                QVERIFY(console->toPlainText().contains(QStringLiteral("CANCEL 7777;")));
            else
                QVERIFY(console->toPlainText().contains(QStringLiteral("pg_terminate_backend(7777)")));

            // Page 3 export / table group preview buttons
            dlg->switchToPage(3);
            const QString uri = engines.at(e) == DatabaseKind::BigQuery
                                    ? QStringLiteral("gs://bucket/p/*.parquet")
                                    : (engines.at(e) == DatabaseKind::Redshift
                                           ? QStringLiteral("s3://bucket/p/")
                                           : QStringLiteral("<EXPORT_URI>"));
            dlg->setExportFormValues(QStringLiteral("public"), QStringLiteral("events"), uri);
            auto *exportPreviewBtn = dlg->findChild<QPushButton *>(QStringLiteral("cloudDwPreviewExportBtn"));
            QVERIFY(exportPreviewBtn != nullptr);
            exportPreviewBtn->click();
            if (engines.at(e) == DatabaseKind::Redshift)
                QVERIFY(console->toPlainText().contains(QStringLiteral("<IAM_ROLE>")));
            else if (engines.at(e) == DatabaseKind::BigQuery)
                QVERIFY(console->toPlainText().contains(QStringLiteral("EXPORT DATA OPTIONS")));

            if (engines.at(e) == DatabaseKind::Hologres) {
                dlg->setTableGroupFormValues(QStringLiteral("create"), QStringLiteral("tg_demo"), 24);
                auto *tgBtn = dlg->findChild<QPushButton *>(QStringLiteral("cloudDwPreviewTableGroupBtn"));
                QVERIFY(tgBtn != nullptr);
                tgBtn->click();
                QVERIFY(console->toPlainText().contains(QStringLiteral("hg_create_table_group('tg_demo', 24)")));
            }

            // 4-theme live refresh
            for (int t = 0; t < int(themes.size()); ++t) {
                setCurrentThemeId(themes.at(t));
                ui::notifyThemeRefreshes();
                dlg->refreshThemeStyles();
                QCoreApplication::processEvents();
            }

            dlg->close();
            QCoreApplication::sendPostedEvents(nullptr, QEvent::DeferredDelete);
            QVERIFY(dlg.isNull());
        }

        setCurrentThemeId(originalTheme);
        ui::notifyThemeRefreshes();
    }
};

QTEST_MAIN(CloudDwDbaTest)
#include "cloud_dw_dba_test.moc"
