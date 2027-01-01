// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "data_compare_pane.hpp"
#include "data_transfer_pane.hpp"
#include "catalog_surface_spec.hpp"
#include "components.hpp"
#include "quesail/migration_task.hpp"
#include "schema_compare_pane.hpp"
#include "task_origin_snapshots.hpp"

#include <QApplication>
#include <QComboBox>
#include <QLabel>
#include <QTemporaryDir>
#include <QToolButton>
#include <QtTest/QtTest>

using namespace quesail;

namespace {

ConnectionProfile makeProfile(const QString &id,
                              const QString &name,
                              DatabaseKind kind,
                              const QString &database = {},
                              const QString &user = QStringLiteral("app")) {
    ConnectionProfile p;
    p.id = id;
    p.name = name;
    p.driver = kind;
    p.host = QStringLiteral("127.0.0.1");
    p.database = database;
    p.user = user;
    return p;
}

} // namespace

class DataTransferDatabaseScopeTest final : public QObject {
    Q_OBJECT

private slots:
    void twoLevelEnginesShowDatabaseSelectors() {
        const QVector<DatabaseKind> twoLevelKinds = {
            DatabaseKind::OpenGauss, DatabaseKind::PostgreSQL, DatabaseKind::GaussDb,
            DatabaseKind::Kingbase, DatabaseKind::UxDb, DatabaseKind::SQLServer,
            DatabaseKind::CockroachDb, DatabaseKind::YugabyteDb,
            DatabaseKind::Snowflake, DatabaseKind::Redshift, DatabaseKind::Vertica,
            DatabaseKind::Hologres, DatabaseKind::KwDb,
        };
        QVector<ConnectionProfile> profiles;
        for (int i = 0; i < int(twoLevelKinds.size()); ++i) {
            const DatabaseKind k = twoLevelKinds.at(i);
            profiles.append(makeProfile(QStringLiteral("p%1").arg(i),
                                        databaseKindKey(k), k,
                                        QStringLiteral("db_%1").arg(i)));
        }

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        DataTransferPane pane(&profiles, [](const QString &) -> std::optional<ConnectionProfile> { return std::nullopt; }, dir.path());
        pane.show();
        QCoreApplication::processEvents();

        auto *srcDb = pane.findChild<QComboBox *>(QStringLiteral("transferSourceDatabaseSelect"));
        auto *dstDb = pane.findChild<QComboBox *>(QStringLiteral("transferTargetDatabaseSelect"));
        QVERIFY(srcDb != nullptr);
        QVERIFY(dstDb != nullptr);

        for (int i = 0; i < int(profiles.size()); ++i) {
            const auto &p = profiles.at(i);
            pane.setSourceSelection(p.id, QStringLiteral("public"), p.database);
            pane.setTargetSelection(p.id, QStringLiteral("public"), QStringLiteral("target_%1").arg(i));
            QVERIFY2(!srcDb->isHidden(), qPrintable(p.name));
            QVERIFY2(!dstDb->isHidden(), qPrintable(p.name));
            QCOMPARE(srcDb->currentData().toString(), p.database);
            QCOMPARE(dstDb->currentData().toString(), QStringLiteral("target_%1").arg(i));
        }
    }

    void singleLevelAndRootSchemaEnginesHideDatabaseSelectors() {
        const QVector<DatabaseKind> hiddenKinds = {
            DatabaseKind::MySQL, DatabaseKind::MariaDB, DatabaseKind::TiDB,
            DatabaseKind::ClickHouse, DatabaseKind::Doris,
            DatabaseKind::Oracle, DatabaseKind::Dameng, DatabaseKind::YashanDb,
            DatabaseKind::Db2, DatabaseKind::MogDb, DatabaseKind::SQLite, DatabaseKind::DuckDb,
            DatabaseKind::CustomJdbc,
        };
        QVector<ConnectionProfile> profiles;
        for (int i = 0; i < int(hiddenKinds.size()); ++i) {
            const DatabaseKind k = hiddenKinds.at(i);
            profiles.append(makeProfile(QStringLiteral("h%1").arg(i),
                                        databaseKindKey(k), k,
                                        QStringLiteral("db_%1").arg(i)));
        }

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        DataTransferPane pane(&profiles, [](const QString &) -> std::optional<ConnectionProfile> { return std::nullopt; }, dir.path());
        pane.show();
        QCoreApplication::processEvents();

        auto *srcDb = pane.findChild<QComboBox *>(QStringLiteral("transferSourceDatabaseSelect"));
        auto *dstDb = pane.findChild<QComboBox *>(QStringLiteral("transferTargetDatabaseSelect"));
        QVERIFY(srcDb != nullptr);
        QVERIFY(dstDb != nullptr);

        for (int i = 0; i < int(profiles.size()); ++i) {
            const auto &p = profiles.at(i);
            pane.setSourceSelection(p.id, QStringLiteral("app"));
            pane.setTargetSelection(p.id, QStringLiteral("app"));
            QVERIFY2(srcDb->isHidden(), qPrintable(p.name));
            QVERIFY2(dstDb->isHidden(), qPrintable(p.name));
        }
    }

    void snapshotTaskPersistenceAndSwapRoundTripDatabases() {
        QVector<ConnectionProfile> profiles{
            makeProfile(QStringLiteral("og-src"), QStringLiteral("OG Src"), DatabaseKind::OpenGauss, QStringLiteral("opengauss")),
            makeProfile(QStringLiteral("og-dst"), QStringLiteral("OG Dst"), DatabaseKind::OpenGauss, QStringLiteral("postgres")),
        };
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        // 1. MigrationTaskRecord JSON round-trip without credentials.
        MigrationTaskRecord rec;
        rec.taskId = QStringLiteral("task_db_scope_test");
        rec.title = QStringLiteral("OpenGauss DB Scope Test");
        rec.sourceProfileId = QStringLiteral("og-src");
        rec.targetProfileId = QStringLiteral("og-dst");
        rec.sourceDatabase = QStringLiteral("test");
        rec.targetDatabase = QStringLiteral("test_copy");
        rec.sourceSchemas = QStringList{QStringLiteral("public")};
        rec.targetSchema = QStringLiteral("archive");
        rec.sourceDriver = DatabaseKind::OpenGauss;
        rec.targetDriver = DatabaseKind::OpenGauss;
        QVERIFY(saveMigrationTask(dir.path(), rec));

        MigrationTaskRecord loaded;
        QVERIFY(loadMigrationTask(dir.path(), rec.taskId, loaded));
        QCOMPARE(loaded.sourceDatabase, QStringLiteral("test"));
        QCOMPARE(loaded.targetDatabase, QStringLiteral("test_copy"));

        // 2. DataTransferPane snapshot round-trip & swapSides preserves databases.
        DataTransferPane pane(&profiles, [](const QString &) -> std::optional<ConnectionProfile> { return std::nullopt; }, dir.path());
        pane.show();
        pane.setSourceSelection(QStringLiteral("og-src"), QStringLiteral("public"), QStringLiteral("test"));
        pane.setTargetSelection(QStringLiteral("og-dst"), QStringLiteral("archive"), QStringLiteral("test_copy"));

        const TaskSpec spec = pane.buildBackgroundTaskSpec(QStringLiteral("t"), QStringLiteral("s"));
        const auto payloadOpt = quesail::ui::parseOriginPayload(spec.originPayloadJson);
        QVERIFY(payloadOpt.has_value());
        const QJsonObject payload = *payloadOpt;
        QCOMPARE(payload.value(QStringLiteral("sourceDatabase")).toString(), QStringLiteral("test"));
        QCOMPARE(payload.value(QStringLiteral("targetDatabase")).toString(), QStringLiteral("test_copy"));

        pane.setSourceSelection(QStringLiteral("og-src"), QStringLiteral("other"), QStringLiteral("opengauss"));
        pane.setTargetSelection(QStringLiteral("og-dst"), QStringLiteral("other"), QStringLiteral("postgres"));
        QVERIFY(pane.restoreFromTaskSnapshot(payload));

        auto *srcDb = pane.findChild<QComboBox *>(QStringLiteral("transferSourceDatabaseSelect"));
        auto *dstDb = pane.findChild<QComboBox *>(QStringLiteral("transferTargetDatabaseSelect"));
        QVERIFY(srcDb != nullptr && dstDb != nullptr);
        QCOMPARE(srcDb->currentData().toString(), QStringLiteral("test"));
        QCOMPARE(dstDb->currentData().toString(), QStringLiteral("test_copy"));

        auto *swapBtn = pane.findChild<QToolButton *>(QStringLiteral("swapTransferEndpoints"));
        QVERIFY(swapBtn != nullptr);
        swapBtn->click();
        QCOMPARE(srcDb->currentData().toString(), QStringLiteral("test_copy"));
        QCOMPARE(dstDb->currentData().toString(), QStringLiteral("test"));
    }

    void singleLevelSourceWithTwoLevelTargetHasNoBlankGap() {
        QVector<ConnectionProfile> profiles{
            makeProfile(QStringLiteral("mysql-src"), QStringLiteral("mysql-wire"),
                        DatabaseKind::MySQL, QStringLiteral("forge-test_copy")),
            makeProfile(QStringLiteral("og-dst"), QStringLiteral("openGauss 5.0"),
                        DatabaseKind::OpenGauss, QStringLiteral("test")),
        };
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        DataTransferPane pane(&profiles, [](const QString &) -> std::optional<ConnectionProfile> { return std::nullopt; }, dir.path());
        pane.resize(1100, 720);
        pane.show();
        pane.setSourceSelection(QStringLiteral("mysql-src"), QStringLiteral("forge-test_copy"));
        pane.setTargetSelection(QStringLiteral("og-dst"), QStringLiteral("forge-test_copy"), QStringLiteral("test"));
        QCoreApplication::processEvents();

        auto *srcDb = pane.findChild<QComboBox *>(QStringLiteral("transferSourceDatabaseSelect"));
        auto *dstDb = pane.findChild<QComboBox *>(QStringLiteral("transferTargetDatabaseSelect"));
        auto *srcConn = pane.findChild<QComboBox *>(QStringLiteral("transferSourceConnection"));
        auto *dstConn = pane.findChild<QComboBox *>(QStringLiteral("transferTargetConnection"));
        auto *srcSchemaLbl = pane.findChild<QLabel *>(QStringLiteral("transferSourceSchemaLabel"));
        auto *dstSchemaLbl = pane.findChild<QLabel *>(QStringLiteral("transferTargetSchemaLabel"));
        auto *swapBtn = pane.findChild<QToolButton *>(QStringLiteral("swapTransferEndpoints"));
        QVERIFY(srcDb && dstDb && srcConn && dstConn && srcSchemaLbl && dstSchemaLbl && swapBtn);

        QVERIFY(srcDb->isHidden());
        QVERIFY(!dstDb->isHidden());
        QVERIFY2(srcSchemaLbl->geometry().left() - srcConn->geometry().right() <= 24,
                 qPrintable(QStringLiteral("Unexpected blank gap in source row: %1")
                                .arg(srcSchemaLbl->geometry().left() - srcConn->geometry().right())));

        swapBtn->click();
        QCoreApplication::processEvents();
        QVERIFY(!srcDb->isHidden());
        QVERIFY(dstDb->isHidden());
        QVERIFY2(dstSchemaLbl->geometry().left() - dstConn->geometry().right() <= 24,
                 qPrintable(QStringLiteral("Unexpected blank gap in target row: %1")
                                .arg(dstSchemaLbl->geometry().left() - dstConn->geometry().right())));
    }

    void schemaAndDataCompareSingleVsTwoLevelHaveNoBlankGap() {
        QVector<ConnectionProfile> profiles{
            makeProfile(QStringLiteral("ora-src"), QStringLiteral("oracle-src"),
                        DatabaseKind::Oracle, QStringLiteral("ORCL")),
            makeProfile(QStringLiteral("og-dst"), QStringLiteral("openGauss 5.0"),
                        DatabaseKind::OpenGauss, QStringLiteral("test")),
        };

        // 1. SchemaComparePane (Oracle hides database selector; OpenGauss shows both)
        {
            SchemaComparePane pane(&profiles, {}, {});
            pane.resize(1100, 720);
            pane.show();
            pane.setSourceSelection(QStringLiteral("ora-src"), QStringLiteral("APP"));
            pane.setTargetSelection(QStringLiteral("og-dst"), QStringLiteral("forge-test_copy"), QStringLiteral("test"));
            QCoreApplication::processEvents();

            auto *srcConn = pane.findChild<QComboBox *>(QStringLiteral("schemaSourceConnection"));
            auto *srcDb = pane.findChild<QComboBox *>(QStringLiteral("schemaSourceDatabase"));
            auto *srcSchema = pane.findChild<QComboBox *>(QStringLiteral("schemaSourceSchema"));
            auto *dstConn = pane.findChild<QComboBox *>(QStringLiteral("schemaTargetConnection"));
            auto *dstDb = pane.findChild<QComboBox *>(QStringLiteral("schemaTargetDatabase"));
            auto *dstSchema = pane.findChild<QComboBox *>(QStringLiteral("schemaTargetSchema"));
            auto *swapBtn = pane.findChild<QToolButton *>(QStringLiteral("swapSchemaSides"));
            QVERIFY(srcConn && srcDb && srcSchema && dstConn && dstDb && dstSchema && swapBtn);

            QVERIFY(srcDb->isHidden());
            QVERIFY(!srcSchema->isHidden());
            QVERIFY(!dstDb->isHidden());
            QVERIFY(!dstSchema->isHidden());
            QVERIFY2(srcSchema->geometry().left() - srcConn->geometry().right() <= 24,
                     qPrintable(QStringLiteral("SchemaCompare source row gap: %1")
                                    .arg(srcSchema->geometry().left() - srcConn->geometry().right())));

            swapBtn->click();
            QCoreApplication::processEvents();
            QVERIFY(!srcDb->isHidden());
            QVERIFY(dstDb->isHidden());
            QVERIFY(!dstSchema->isHidden());
            QVERIFY2(dstSchema->geometry().left() - dstConn->geometry().right() <= 24,
                     qPrintable(QStringLiteral("SchemaCompare target row gap: %1")
                                    .arg(dstSchema->geometry().left() - dstConn->geometry().right())));
        }

        // 2. DataComparePane (Oracle hides database selector; OpenGauss shows both)
        {
            DataComparePane pane(&profiles, {}, {});
            pane.resize(1100, 720);
            pane.show();
            pane.setSourceSelection(QStringLiteral("ora-src"), QString(), QStringLiteral("APP"));
            pane.setTargetSelection(QStringLiteral("og-dst"), QStringLiteral("test"), QStringLiteral("forge-test_copy"));
            QCoreApplication::processEvents();

            auto *srcConn = pane.findChild<QComboBox *>(QStringLiteral("dataSourceConnection"));
            auto *srcDb = pane.findChild<QComboBox *>(QStringLiteral("dataSourceDatabase"));
            auto *srcSchema = pane.findChild<QComboBox *>(QStringLiteral("dataSourceSchema"));
            auto *dstConn = pane.findChild<QComboBox *>(QStringLiteral("dataTargetConnection"));
            auto *dstDb = pane.findChild<QComboBox *>(QStringLiteral("dataTargetDatabase"));
            auto *dstSchema = pane.findChild<QComboBox *>(QStringLiteral("dataTargetSchema"));
            auto *swapBtn = pane.findChild<QToolButton *>(QStringLiteral("swapDataCompareSides"));
            QVERIFY(srcConn && srcDb && srcSchema && dstConn && dstDb && dstSchema && swapBtn);

            QVERIFY(srcDb->isHidden());
            QVERIFY(!srcSchema->isHidden());
            QVERIFY(!dstDb->isHidden());
            QVERIFY(!dstSchema->isHidden());
            QVERIFY2(srcSchema->geometry().left() - srcConn->geometry().right() <= 24,
                     qPrintable(QStringLiteral("DataCompare source row gap: %1")
                                    .arg(srcSchema->geometry().left() - srcConn->geometry().right())));

            swapBtn->click();
            QCoreApplication::processEvents();
            QVERIFY(!srcDb->isHidden());
            QVERIFY(dstDb->isHidden());
            QVERIFY(!dstSchema->isHidden());
            QVERIFY2(dstSchema->geometry().left() - dstConn->geometry().right() <= 24,
                     qPrintable(QStringLiteral("DataCompare target row gap: %1")
                                    .arg(dstSchema->geometry().left() - dstConn->geometry().right())));
        }
    }
};

QTEST_MAIN(DataTransferDatabaseScopeTest)
#include "data_transfer_database_scope_test.moc"
