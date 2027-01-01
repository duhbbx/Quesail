// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "automation_pane.hpp"
#include "database_copy_dialog.hpp"
#include "quesail/automation_pipeline.hpp"
#include "quesail/database_clone.hpp"
#include "quesail/migration_engine.hpp"
#include "visual_query_builder_pane.hpp"

#include <QAbstractButton>
#include <QApplication>
#include <QComboBox>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QPushButton>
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

class TwoLevelDatabaseScopeTest final : public QObject {
    Q_OBJECT

private slots:
    void migrationCheckpointPersistsDatabasesAndLoadsLegacyJson() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        MigrationCheckpoint ckpt;
        ckpt.taskId = QStringLiteral("task-db-scope-1");
        ckpt.sourceProfileId = QStringLiteral("src-og");
        ckpt.targetProfileId = QStringLiteral("dst-pg");
        ckpt.sourceDatabase = QStringLiteral("test");
        ckpt.targetDatabase = QStringLiteral("analytics");
        ckpt.sourceSchemas = QStringList{QStringLiteral("public")};
        ckpt.targetSchema = QStringLiteral("ods");
        ckpt.completedObjects.insert(QStringLiteral("table:public.orders"));

        QString err;
        QVERIFY2(saveMigrationCheckpoint(dir.path(), ckpt, &err), qPrintable(err));

        MigrationCheckpoint loaded;
        QVERIFY(loadMigrationCheckpoint(dir.path(), ckpt.taskId, loaded));
        QCOMPARE(loaded.sourceDatabase, QStringLiteral("test"));
        QCOMPARE(loaded.targetDatabase, QStringLiteral("analytics"));
        QCOMPARE(loaded.sourceSchemas, QStringList{QStringLiteral("public")});
        QCOMPARE(loaded.targetSchema, QStringLiteral("ods"));

        // Legacy checkpoint JSON without sourceDatabase/targetDatabase must still load cleanly.
        const QString legacyId = QStringLiteral("task-legacy-1");
        const QJsonObject legacyObj{
            {QStringLiteral("taskId"), legacyId},
            {QStringLiteral("sourceProfileId"), QStringLiteral("src-og")},
            {QStringLiteral("targetProfileId"), QStringLiteral("dst-pg")},
            {QStringLiteral("targetSchema"), QStringLiteral("public")},
        };
        QFile f(dir.filePath(legacyId + QStringLiteral(".json")));
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(QJsonDocument(legacyObj).toJson());
        f.close();

        MigrationCheckpoint legacyLoaded;
        QVERIFY(loadMigrationCheckpoint(dir.path(), legacyId, legacyLoaded));
        QCOMPARE(legacyLoaded.taskId, legacyId);
        QVERIFY(legacyLoaded.sourceDatabase.isEmpty());
        QVERIFY(legacyLoaded.targetDatabase.isEmpty());
    }

    void automationStepSerializationAndPaneDatabaseSelectors() {
        const QVector<ConnectionProfile> profiles = {
            makeProfile(QStringLiteral("og"), QStringLiteral("openGauss"), DatabaseKind::OpenGauss, QStringLiteral("opengauss")),
            makeProfile(QStringLiteral("pg"), QStringLiteral("PostgreSQL"), DatabaseKind::PostgreSQL, QStringLiteral("postgres")),
            makeProfile(QStringLiteral("ms"), QStringLiteral("SQL Server"), DatabaseKind::SQLServer, QStringLiteral("master")),
            makeProfile(QStringLiteral("gb"), QStringLiteral("GaussDB"), DatabaseKind::GaussDb, QStringLiteral("postgres")),
            makeProfile(QStringLiteral("kb"), QStringLiteral("Kingbase"), DatabaseKind::Kingbase, QStringLiteral("test")),
            makeProfile(QStringLiteral("my"), QStringLiteral("MySQL"), DatabaseKind::MySQL, QStringLiteral("shop")),
            makeProfile(QStringLiteral("ch"), QStringLiteral("ClickHouse"), DatabaseKind::ClickHouse, QStringLiteral("default")),
            makeProfile(QStringLiteral("ora"), QStringLiteral("Oracle"), DatabaseKind::Oracle, QStringLiteral("ORCL")),
            makeProfile(QStringLiteral("dm"), QStringLiteral("Dameng"), DatabaseKind::Dameng, QStringLiteral("DAMENG")),
            makeProfile(QStringLiteral("sq"), QStringLiteral("SQLite"), DatabaseKind::SQLite, QStringLiteral("/tmp/a.db")),
        };

        // Core serialization & equality roundtrip.
        AutomationPipeline p;
        p.id = QStringLiteral("pipe-1");
        p.name = QStringLiteral("TwoLevelPipe");
        AutomationStep step;
        step.id = QStringLiteral("s1");
        step.name = QStringLiteral("Transfer");
        step.kind = AutomationStepKind::DataTransfer;
        step.connectionId = QStringLiteral("og");
        step.targetConnectionId = QStringLiteral("pg");
        step.sourceDatabase = QStringLiteral("test");
        step.targetDatabase = QStringLiteral("analytics");
        step.sourceSchema = QStringLiteral("public");
        step.targetSchema = QStringLiteral("ods");
        p.steps.append(step);

        const AutomationPipeline roundtripped = parseAutomationPipeline(serializeAutomationPipeline(p));
        QCOMPARE(roundtripped, p);
        QCOMPARE(roundtripped.steps.first().sourceDatabase, QStringLiteral("test"));
        QCOMPARE(roundtripped.steps.first().targetDatabase, QStringLiteral("analytics"));

        AutomationStep diffStep = step;
        diffStep.targetDatabase = QStringLiteral("other");
        QVERIFY(diffStep != step);

        // UI checks in AutomationPane.
        AutomationPane pane;
        pane.connectionsProvider = [profiles] { return profiles; };
        pane.refreshConnections();
        pane.setPipeline(p);
        pane.show();
        QCoreApplication::processEvents();

        auto *srcDb = pane.findChild<QComboBox *>(QStringLiteral("automationSourceDb"));
        auto *dstDb = pane.findChild<QComboBox *>(QStringLiteral("automationTargetDb"));
        QVERIFY(srcDb != nullptr);
        QVERIFY(dstDb != nullptr);
        QVERIFY(!srcDb->isHidden());
        QVERIFY(!dstDb->isHidden());
        QCOMPARE(srcDb->currentText(), QStringLiteral("test"));
        QCOMPARE(dstDb->currentText(), QStringLiteral("analytics"));

        // Edit database fields and verify saved back into step.
        srcDb->setCurrentText(QStringLiteral("${SRC_DB}"));
        dstDb->setCurrentText(QStringLiteral("warehouse"));
        QCoreApplication::processEvents();
        QCOMPARE(pane.pipeline().steps.first().sourceDatabase, QStringLiteral("${SRC_DB}"));
        QCOMPARE(pane.pipeline().steps.first().targetDatabase, QStringLiteral("warehouse"));

        // Two-level engines show DB selectors; DB-only / root-schema hide them when empty.
        const QStringList twoLevelIds{QStringLiteral("og"), QStringLiteral("pg"), QStringLiteral("ms"),
                                      QStringLiteral("gb"), QStringLiteral("kb")};
        for (int i = 0; i < int(twoLevelIds.size()); ++i) {
            AutomationStep s = step;
            s.connectionId = twoLevelIds.at(i);
            s.targetConnectionId = twoLevelIds.at(i);
            s.sourceDatabase.clear();
            s.targetDatabase.clear();
            AutomationPipeline tp = p;
            tp.steps = {s};
            pane.setPipeline(tp);
            QCoreApplication::processEvents();
            QVERIFY2(!srcDb->isHidden(), qPrintable(twoLevelIds.at(i)));
            QVERIFY2(!dstDb->isHidden(), qPrintable(twoLevelIds.at(i)));
        }

        const QStringList hiddenIds{QStringLiteral("my"), QStringLiteral("ch"), QStringLiteral("ora"),
                                    QStringLiteral("dm"), QStringLiteral("sq")};
        for (int i = 0; i < int(hiddenIds.size()); ++i) {
            AutomationStep s = step;
            s.connectionId = hiddenIds.at(i);
            s.targetConnectionId = hiddenIds.at(i);
            s.sourceDatabase.clear();
            s.targetDatabase.clear();
            AutomationPipeline tp = p;
            tp.steps = {s};
            pane.setPipeline(tp);
            QCoreApplication::processEvents();
            QVERIFY2(srcDb->isHidden(), qPrintable(hiddenIds.at(i)));
            QVERIFY2(dstDb->isHidden(), qPrintable(hiddenIds.at(i)));
        }
    }

    void visualQueryBuilderDatabaseSelectorAndQueryHandoff() {
        const QVector<ConnectionProfile> twoLevel = {
            makeProfile(QStringLiteral("og"), QStringLiteral("openGauss"), DatabaseKind::OpenGauss, QStringLiteral("opengauss")),
            makeProfile(QStringLiteral("pg"), QStringLiteral("PostgreSQL"), DatabaseKind::PostgreSQL, QStringLiteral("postgres")),
            makeProfile(QStringLiteral("ms"), QStringLiteral("SQL Server"), DatabaseKind::SQLServer, QStringLiteral("master")),
            makeProfile(QStringLiteral("gb"), QStringLiteral("GaussDB"), DatabaseKind::GaussDb, QStringLiteral("postgres")),
            makeProfile(QStringLiteral("kb"), QStringLiteral("Kingbase"), DatabaseKind::Kingbase, QStringLiteral("test")),
        };
        const QVector<ConnectionProfile> hidden = {
            makeProfile(QStringLiteral("my"), QStringLiteral("MySQL"), DatabaseKind::MySQL, QStringLiteral("shop")),
            makeProfile(QStringLiteral("ora"), QStringLiteral("Oracle"), DatabaseKind::Oracle, QStringLiteral("ORCL")),
            makeProfile(QStringLiteral("dm"), QStringLiteral("Dameng"), DatabaseKind::Dameng, QStringLiteral("DAMENG")),
            makeProfile(QStringLiteral("sq"), QStringLiteral("SQLite"), DatabaseKind::SQLite, QStringLiteral("/tmp/a.db")),
        };
        QVector<ConnectionProfile> all = twoLevel;
        all += hidden;

        VisualQueryBuilderPane pane;
        pane.connectionsProvider = [all] { return all; };
        QString capturedConnId, capturedDb, capturedSchema, capturedSql;
        pane.openInQueryRequested = [&](const QString &connId, const QString &db, const QString &schema, const QString &sql) {
            capturedConnId = connId;
            capturedDb = db;
            capturedSchema = schema;
            capturedSql = sql;
        };
        pane.show();
        QCoreApplication::processEvents();

        auto *dbSelect = pane.findChild<QComboBox *>(QStringLiteral("vqDatabaseSelect"));
        QVERIFY(dbSelect != nullptr);

        for (int i = 0; i < int(twoLevel.size()); ++i) {
            pane.setConnection(twoLevel.at(i), QStringLiteral("public"), QStringLiteral("test"));
            QCoreApplication::processEvents();
            QVERIFY2(!dbSelect->isHidden(), qPrintable(twoLevel.at(i).name));
            QCOMPARE(dbSelect->currentData().toString(), QStringLiteral("test"));
        }
        for (int i = 0; i < int(hidden.size()); ++i) {
            pane.setConnection(hidden.at(i), QStringLiteral("public"), {});
            QCoreApplication::processEvents();
            QVERIFY2(dbSelect->isHidden(), qPrintable(hidden.at(i).name));
        }

        // Verify sessionState and openInQueryRequested preserve the selected database.
        pane.setConnection(twoLevel.first(), QStringLiteral("public"), QStringLiteral("test"));
        TableDefinition def;
        def.node.kind = QStringLiteral("table");
        def.node.database = QStringLiteral("test");
        def.node.schema = QStringLiteral("public");
        def.node.name = QStringLiteral("orders");
        def.node.object = QStringLiteral("orders");
        TableColumn idCol;
        idCol.name = QStringLiteral("id");
        idCol.type = QStringLiteral("BIGINT");
        idCol.primaryKey = 1;
        def.columns.append(idCol);
        pane.addTableDefinition(def);

        QCOMPARE(pane.sessionState().value(QStringLiteral("database")).toString(), QStringLiteral("test"));

        QToolButton *runBtn = nullptr;
        const auto buttons = pane.findChildren<QToolButton *>();
        for (QToolButton *b : buttons) {
            if (b->text() == QStringLiteral("在查询页运行")) {
                runBtn = b;
                break;
            }
        }
        QVERIFY(runBtn != nullptr);
        QVERIFY(runBtn->isEnabled());
        runBtn->click();
        QCOMPARE(capturedConnId, QStringLiteral("og"));
        QCOMPARE(capturedDb, QStringLiteral("test"));
        QCOMPARE(capturedSchema, QStringLiteral("public"));
        QVERIFY(capturedSql.contains(QStringLiteral("orders")));
    }

    void databaseCopyDialogTargetDatabaseAndCloneRouting() {
        const QVector<ConnectionProfile> profiles = {
            makeProfile(QStringLiteral("og"), QStringLiteral("openGauss"), DatabaseKind::OpenGauss, QStringLiteral("opengauss")),
            makeProfile(QStringLiteral("pg"), QStringLiteral("PostgreSQL"), DatabaseKind::PostgreSQL, QStringLiteral("postgres")),
            makeProfile(QStringLiteral("ms"), QStringLiteral("SQL Server"), DatabaseKind::SQLServer, QStringLiteral("master")),
            makeProfile(QStringLiteral("ora"), QStringLiteral("Oracle"), DatabaseKind::Oracle, QStringLiteral("ORCL")),
            makeProfile(QStringLiteral("dm"), QStringLiteral("Dameng"), DatabaseKind::Dameng, QStringLiteral("DAMENG")),
        };

        // 1. Two-level Schema copy shows copyTargetDatabaseSelect, defaults to source DB, and updates request.
        for (const QString &pid : QStringList{QStringLiteral("og"), QStringLiteral("pg"), QStringLiteral("ms")}) {
            CatalogNode node;
            node.kind = QStringLiteral("schema");
            node.database = QStringLiteral("test");
            node.schema = QStringLiteral("public");
            node.name = QStringLiteral("public");

            quesail::ui::DatabaseCopyDialog dlg(profiles, pid, node);
            dlg.setTargetExistCheckEnabled(false);
            dlg.show();
            QCoreApplication::processEvents();

            auto *targetDb = dlg.findChild<QComboBox *>(QStringLiteral("copyTargetDatabaseSelect"));
            auto *targetName = dlg.findChild<QLineEdit *>(QStringLiteral("copyTargetDatabase"));
            auto *okBtn = dlg.findChild<QPushButton *>(QStringLiteral("copyPrimaryAction"));
            QVERIFY(targetDb != nullptr);
            QVERIFY(targetName != nullptr);
            QVERIFY(okBtn != nullptr);
            QVERIFY2(!targetDb->isHidden(), qPrintable(pid));
            QCOMPARE(targetDb->currentText(), QStringLiteral("test"));

            targetDb->setCurrentText(QStringLiteral("analytics"));
            targetName->setText(QStringLiteral("public"));
            QCoreApplication::processEvents();
            QVERIFY(okBtn->isEnabled());
            QCOMPARE(dlg.currentPlan().strategy, DatabaseCloneStrategy::CrossConnectionNativeStream);
            okBtn->click();
            QCOMPARE(dlg.resultAction(), quesail::ui::DatabaseCopyDialog::ResultAction::DirectClone);
            QCOMPARE(dlg.cloneRequest().targetDatabase, QStringLiteral("analytics"));
            QCOMPARE(dlg.cloneRequest().targetSchema, QStringLiteral("public"));
        }

        // 2. Database-level copy hides copyTargetDatabaseSelect.
        {
            CatalogNode dbNode;
            dbNode.kind = QStringLiteral("database");
            dbNode.database = QStringLiteral("test");
            dbNode.name = QStringLiteral("test");
            quesail::ui::DatabaseCopyDialog dlg(profiles, QStringLiteral("og"), dbNode);
            dlg.setTargetExistCheckEnabled(false);
            dlg.show();
            QCoreApplication::processEvents();
            auto *targetDb = dlg.findChild<QComboBox *>(QStringLiteral("copyTargetDatabaseSelect"));
            QVERIFY(targetDb != nullptr);
            QVERIFY(targetDb->isHidden());
        }

        // 3. Root-schema engines (Oracle / Dameng) hide copyTargetDatabaseSelect.
        for (const QString &pid : QStringList{QStringLiteral("ora"), QStringLiteral("dm")}) {
            CatalogNode schemaNode;
            schemaNode.kind = QStringLiteral("schema");
            schemaNode.schema = QStringLiteral("APP");
            schemaNode.name = QStringLiteral("APP");
            quesail::ui::DatabaseCopyDialog dlg(profiles, pid, schemaNode);
            dlg.setTargetExistCheckEnabled(false);
            dlg.show();
            QCoreApplication::processEvents();
            auto *targetDb = dlg.findChild<QComboBox *>(QStringLiteral("copyTargetDatabaseSelect"));
            QVERIFY(targetDb != nullptr);
            QVERIFY2(targetDb->isHidden(), qPrintable(pid));
        }

        // 4. Direct planDatabaseClone routing invariants for same-connection schema clones.
        DatabaseCloneRequest req;
        req.source = profiles.first();
        req.target = profiles.first();
        req.isSchemaScope = true;
        req.sourceDatabase = QStringLiteral("test");
        req.sourceSchema = QStringLiteral("public");
        req.targetDatabase = QStringLiteral("analytics");
        req.targetSchema = QStringLiteral("public");
        const auto crossDbPlan = planDatabaseClone(req);
        QVERIFY(crossDbPlan.valid);
        QVERIFY(crossDbPlan.canRunDirectClone);
        QCOMPARE(crossDbPlan.strategy, DatabaseCloneStrategy::CrossConnectionNativeStream);

        req.targetDatabase = QStringLiteral("test");
        req.targetSchema = QStringLiteral("public_copy");
        const auto sameDbPlan = planDatabaseClone(req);
        QVERIFY(sameDbPlan.valid);
        QVERIFY(sameDbPlan.canRunDirectClone);
        QCOMPARE(sameDbPlan.strategy, DatabaseCloneStrategy::SameConnectionNative);

        req.targetSchema = QStringLiteral("public");
        const auto identicalPlan = planDatabaseClone(req);
        QVERIFY(!identicalPlan.valid);
    }
};

QTEST_MAIN(TwoLevelDatabaseScopeTest)
#include "two_level_database_scope_test.moc"
