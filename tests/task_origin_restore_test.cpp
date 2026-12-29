// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "../apps/desktop/data_compare_pane.hpp"
#include "../apps/desktop/editor.hpp"
#include "../apps/desktop/editor_live_template_session.hpp"
#include "../apps/desktop/live_template_manager_dialog.hpp"
#include "../apps/desktop/query_history_pane.hpp"
#include "../apps/desktop/rename_namespace_dialog.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/database.hpp"
#include "../apps/desktop/data_generator_pane.hpp"
#include "../apps/desktop/schema_compare_pane.hpp"
#include "../apps/desktop/task_center.hpp"
#include "../apps/desktop/task_origin_snapshots.hpp"
#include "quesail/query_service.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QFile>
#include <QFormLayout>
#include <QFrame>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QStatusBar>
#include <QTableView>
#include <QTemporaryDir>
#include <QToolButton>
#include <QtTest>

using namespace quesail;
using namespace quesail::ui;

namespace {

bool containsSecretKey(const QJsonObject &obj) {
    static const QStringList kForbidden{
        QStringLiteral("password"),
        QStringLiteral("passphrase"),
        QStringLiteral("secret"),
        QStringLiteral("token"),
        QStringLiteral("credential")
    };
    for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
        const QString lower = it.key().toLower();
        for (const auto &bad : kForbidden) {
            if (lower.contains(bad))
                return true;
        }
        if (it.value().isObject() && containsSecretKey(it.value().toObject()))
            return true;
    }
    return false;
}

ConnectionProfile makeMemoryProfile(const QString &id, const QString &name) {
    ConnectionProfile p;
    p.id = id;
    p.name = name;
    p.driver = DatabaseKind::SQLite;
    p.database = QStringLiteral(":memory:");
    p.password = QStringLiteral("super-secret-do-not-serialize");
    return p;
}

} // namespace

class TaskOriginRestoreTest final : public QObject {
    Q_OBJECT

private slots:
    void snapshotRoundTripsAndVersionValidation() {
        // 1. SQL File
        {
            SqlFileTaskSnapshot s;
            s.profileId = QStringLiteral("p1");
            s.database = QStringLiteral("app");
            s.schema = QStringLiteral("public");
            s.files = QStringList{QStringLiteral("/tmp/a.sql"), QStringLiteral("/tmp/b.sql")};
            s.encoding = 2;
            s.transaction = true;
            s.continueOnError = true;
            s.expandReferences = true;
            s.disableForeignKeys = true;
            s.autoClose = true;
            const auto json = sqlFileSnapshotToJson(s);
            QVERIFY(!containsSecretKey(json));
            const auto payload = serializeOriginPayload(json);
            QVERIFY(!payload.isEmpty());
            const auto parsedObj = parseOriginPayload(payload);
            QVERIFY(parsedObj.has_value());
            const auto restored = sqlFileSnapshotFromJson(*parsedObj);
            QVERIFY(restored.has_value());
            QCOMPARE(restored->profileId, s.profileId);
            QCOMPARE(restored->database, s.database);
            QCOMPARE(restored->schema, s.schema);
            QCOMPARE(restored->files, s.files);
            QCOMPARE(restored->encoding, 2);
            QVERIFY(restored->transaction && restored->continueOnError &&
                    restored->expandReferences && restored->disableForeignKeys && restored->autoClose);
            auto badVer = json;
            badVer.insert(QStringLiteral("version"), 99);
            QVERIFY(!sqlFileSnapshotFromJson(badVer).has_value());
            QVERIFY(!parseOriginPayload(QString::fromUtf8(QJsonDocument(badVer).toJson())).has_value());
            QVERIFY(!parseOriginPayload(QStringLiteral("{bad json")).has_value());
        }

        // 2. Table Task
        {
            TableTask t;
            t.action = TableAction::GenerateData;
            t.node.kind = QStringLiteral("table");
            t.node.database = QStringLiteral("main");
            t.node.schema = QStringLiteral("main");
            t.node.object = t.node.name = QStringLiteral("orders");
            t.maxRows = 250;
            t.generation.sizeMode = GenerationSizeMode::Rows;
            t.generation.size = QStringLiteral("250");
            t.generation.seed = 77;
            t.generationRules = QJsonObject{{QStringLiteral("id"), QJsonObject{{QStringLiteral("kind"), QStringLiteral("sequence")}}}};
            const auto json = tableTaskSnapshotToJson(QStringLiteral("p1"), t);
            QVERIFY(!containsSecretKey(json));
            const auto restored = tableTaskSnapshotFromJson(json);
            QVERIFY(restored.has_value());
            QCOMPARE(restored->profileId, QStringLiteral("p1"));
            const auto back = restored->toTableTask();
            QCOMPARE(back.action, TableAction::GenerateData);
            QCOMPARE(back.node.object, QStringLiteral("orders"));
            QCOMPARE(back.maxRows, 250);
            QCOMPARE(back.generation.seed, quint64(77));
            auto bad = json;
            bad.remove(QStringLiteral("node"));
            QVERIFY(!tableTaskSnapshotFromJson(bad).has_value());
        }

        // 3. Import Wizard
        {
            ImportWizardSnapshot s;
            s.profileId = QStringLiteral("p1");
            s.tableNode.kind = QStringLiteral("table");
            s.tableNode.object = s.tableNode.name = QStringLiteral("users");
            s.files = QStringList{QStringLiteral("/tmp/users.csv")};
            s.sheetIndex = 1;
            s.delimiterKey = QStringLiteral(";");
            s.firstRowHeader = false;
            s.emptyAsNull = false;
            s.commaDecimal = true;
            s.useTransaction = false;
            s.stopOnError = true;
            s.conflictMode = 2;
            const auto json = importWizardSnapshotToJson(s);
            QVERIFY(!containsSecretKey(json));
            const auto restored = importWizardSnapshotFromJson(json);
            QVERIFY(restored.has_value());
            QCOMPARE(restored->delimiterKey, QStringLiteral(";"));
            QCOMPARE(restored->conflictMode, 2);
            QVERIFY(restored->commaDecimal && restored->stopOnError && !restored->firstRowHeader);
        }

        // 4. Data Generator
        {
            DataGeneratorSnapshot s;
            s.profileId = QStringLiteral("p1");
            s.state = QJsonObject{{QStringLiteral("profileId"), QStringLiteral("p1")},
                                  {QStringLiteral("targetObject"), QStringLiteral("items")}};
            const auto json = dataGeneratorSnapshotToJson(s);
            QVERIFY(!containsSecretKey(json));
            const auto restored = dataGeneratorSnapshotFromJson(json);
            QVERIFY(restored.has_value());
            QCOMPARE(restored->state.value(QStringLiteral("targetObject")).toString(), QStringLiteral("items"));
            auto bad = json;
            bad.remove(QStringLiteral("state"));
            QVERIFY(!dataGeneratorSnapshotFromJson(bad).has_value());
        }

        // 5. Data Transfer
        {
            DataTransferSnapshot s;
            s.migrationTaskId = QStringLiteral("mig-1");
            s.sourceProfileId = QStringLiteral("src");
            s.targetProfileId = QStringLiteral("dst");
            s.sourceSchema = QStringLiteral("s1");
            s.targetSchema = QStringLiteral("t1");
            s.pageIndex = 3;
            const auto json = dataTransferSnapshotToJson(s);
            QVERIFY(!containsSecretKey(json));
            const auto restored = dataTransferSnapshotFromJson(json);
            QVERIFY(restored.has_value());
            QCOMPARE(restored->migrationTaskId, QStringLiteral("mig-1"));
            QCOMPARE(restored->pageIndex, 3);
        }

        // 6. Schema Compare
        {
            SchemaCompareSnapshot s;
            s.sourceProfileId = QStringLiteral("src");
            s.sourceSchema = QStringLiteral("s1");
            s.targetProfileId = QStringLiteral("dst");
            s.targetSchema = QStringLiteral("t1");
            s.ignoreComments = true;
            s.detectRenames = true;
            const auto json = schemaCompareSnapshotToJson(s);
            QVERIFY(!containsSecretKey(json));
            const auto restored = schemaCompareSnapshotFromJson(json);
            QVERIFY(restored.has_value());
            QVERIFY(restored->ignoreComments && restored->detectRenames);
            QVERIFY(!restored->caseInsensitive);
        }

        // 7. Data Compare
        {
            DataCompareSnapshot s;
            s.sourceProfileId = QStringLiteral("src");
            s.sourceDatabase = QStringLiteral("main");
            s.sourceSchema = QStringLiteral("main");
            s.sourceTable = QStringLiteral("orders");
            s.targetProfileId = QStringLiteral("dst");
            s.targetDatabase = QStringLiteral("main");
            s.targetSchema = QStringLiteral("main");
            s.targetTable = QStringLiteral("orders_bak");
            s.keyColumns = QStringLiteral("id");
            s.nullEqualsEmpty = true;
            s.trimStrings = true;
            const auto json = dataCompareSnapshotToJson(s);
            QVERIFY(!containsSecretKey(json));
            const auto restored = dataCompareSnapshotFromJson(json);
            QVERIFY(restored.has_value());
            QCOMPARE(restored->sourceTable, QStringLiteral("orders"));
            QCOMPARE(restored->targetTable, QStringLiteral("orders_bak"));
            QCOMPARE(restored->keyColumns, QStringLiteral("id"));
            QVERIFY(restored->nullEqualsEmpty && restored->trimStrings);
        }
    }

    void taskCenterRestoreAndFallback() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QMainWindow window;
        BackgroundTasks tasks(&window, dir.filePath(QStringLiteral("tasks.db")));
        TaskCenter center(tasks, *window.statusBar(), window);

        int restoredCount = 0;
        center.registerOriginRestorer(QString::fromLatin1(kOriginSchemaCompare), [&](const TaskInfo &) {
            ++restoredCount;
            return true;
        });
        center.registerOriginRestorer(QString::fromLatin1(kOriginDataCompare), [](const TaskInfo &) {
            return false; // Simulate deleted connection / invalid snapshot
        });

        TaskSpec specOk{QStringLiteral("结构比对"), QStringLiteral("a ↔ b"), {}, {}};
        specOk.originKind = QString::fromLatin1(kOriginSchemaCompare);
        specOk.originPayloadJson = serializeOriginPayload(schemaCompareSnapshotToJson(
            SchemaCompareSnapshot{QStringLiteral("p1"), QStringLiteral("s1"), QStringLiteral("p2"), QStringLiteral("s2")}));
        const QString idOk = tasks.submit(specOk, [](const TaskContext &) {
            TaskResult r;
            r.detail = QStringLiteral("done");
            return r;
        });

        TaskSpec specFail{QStringLiteral("数据比对"), QStringLiteral("t1 ↔ t2"), {}, {}};
        specFail.originKind = QString::fromLatin1(kOriginDataCompare);
        const QString idFail = tasks.submit(specFail, [](const TaskContext &) {
            TaskResult r;
            r.detail = QStringLiteral("done");
            return r;
        });

        TaskSpec specNone{QStringLiteral("快捷任务"), QStringLiteral("none"), {}, {}};
        const QString idNone = tasks.submit(specNone, [](const TaskContext &) {
            TaskResult r;
            r.detail = QStringLiteral("done");
            return r;
        });

        QTRY_VERIFY(!tasks.info(idOk)->active() && !tasks.info(idFail)->active() && !tasks.info(idNone)->active());

        // Prevent modal fallback details dialog from blocking the test.
        center.showTask(idOk);
        auto *reopenBtn = center.pane()->findChild<QPushButton *>(QStringLiteral("restoreTaskWindow"));
        QVERIFY(reopenBtn != nullptr);
        QVERIFY(reopenBtn->isEnabled());
        QCOMPARE(reopenBtn->text(), QStringLiteral("恢复任务窗口"));
        reopenBtn->click();
        QCOMPARE(restoredCount, 1);

        // Live dialog with keepFinished=true stays restorable even with empty originKind.
        QDialog liveDlg(&window);
        center.rememberDialog(idNone, liveDlg, true);
        center.showTask(idNone);
        QVERIFY(reopenBtn->isEnabled());
        QCOMPARE(reopenBtn->text(), QStringLiteral("恢复任务窗口"));

        // After dialog closes, unregistered originKind falls back to "查看详情".
        center.rememberOrigin(idNone, nullptr, true);
        center.showTask(idNone);
        QCOMPARE(reopenBtn->text(), QStringLiteral("查看详情"));
    }

    void paneSnapshotCaptureAndRestore() {
        QVector<ConnectionProfile> profiles{
            makeMemoryProfile(QStringLiteral("p1"), QStringLiteral("Conn1")),
            makeMemoryProfile(QStringLiteral("p2"), QStringLiteral("Conn2"))
        };
        auto auth = [&](const QString &id) -> std::optional<ConnectionProfile> {
            for (const auto &p : profiles) {
                if (p.id == id) return p;
            }
            return std::nullopt;
        };

        // SchemaComparePane round-trip
        {
            SchemaComparePane src(&profiles, auth);
            src.setSourceSelection(QStringLiteral("p1"), QStringLiteral("public"), QStringLiteral("appdb"));
            src.setTargetSelection(QStringLiteral("p2"), QStringLiteral("analytics"), QStringLiteral("dwh"));
            if (auto *cb = src.findChild<QCheckBox *>(QStringLiteral("schemaCompareIgnoreComments")))
                cb->setChecked(true);
            const auto spec = src.buildBackgroundTaskSpec(QStringLiteral("结构比对"), QStringLiteral("public ↔ analytics"));
            QCOMPARE(spec.originKind, QString::fromLatin1(kOriginSchemaCompare));
            QVERIFY(!spec.originPayloadJson.contains(QStringLiteral("super-secret")));
            const auto obj = parseOriginPayload(spec.originPayloadJson);
            QVERIFY(obj.has_value());

            SchemaComparePane dst(&profiles, auth);
            QVERIFY(dst.restoreFromTaskSnapshot(*obj));
            const auto dstSpec = dst.buildBackgroundTaskSpec(QStringLiteral("结构比对"), QStringLiteral("public ↔ analytics"));
            const auto dstSnap = schemaCompareSnapshotFromJson(*parseOriginPayload(dstSpec.originPayloadJson));
            QVERIFY(dstSnap.has_value());
            QCOMPARE(dstSnap->sourceProfileId, QStringLiteral("p1"));
            QCOMPARE(dstSnap->targetProfileId, QStringLiteral("p2"));
            QCOMPARE(dstSnap->sourceDatabase, QStringLiteral("appdb"));
            QCOMPARE(dstSnap->targetDatabase, QStringLiteral("dwh"));
            QCOMPARE(dstSnap->sourceSchema, QStringLiteral("public"));
            QCOMPARE(dstSnap->targetSchema, QStringLiteral("analytics"));

            // Editable database & schema dropdowns populated from cached namespaces + manual input + swap
            quesail::ConnectionProfile pgProf;
            pgProf.id = QStringLiteral("pg-cmp");
            pgProf.name = QStringLiteral("PG Compare");
            pgProf.driver = quesail::DatabaseKind::PostgreSQL;
            pgProf.database = QStringLiteral("appdb");
            quesail::ConnectionProfile myProf;
            myProf.id = QStringLiteral("my-cmp");
            myProf.name = QStringLiteral("My Compare");
            myProf.driver = quesail::DatabaseKind::MySQL;
            myProf.database = QStringLiteral("shop");
            QVector<quesail::ConnectionProfile> nsProfiles{pgProf, myProf};

            auto nsProvider = [](const QString &id) -> QVector<quesail::CatalogNode> {
                if (id == QLatin1String("pg-cmp")) {
                    return {
                        quesail::CatalogNode{QStringLiteral("database"), QStringLiteral("appdb"), QStringLiteral("appdb"), {}, {}},
                        quesail::CatalogNode{QStringLiteral("database"), QStringLiteral("analytics"), QStringLiteral("analytics"), {}, {}},
                        quesail::CatalogNode{QStringLiteral("schema"), QStringLiteral("public"), QStringLiteral("appdb"), QStringLiteral("public"), {}},
                        quesail::CatalogNode{QStringLiteral("schema"), QStringLiteral("billing"), QStringLiteral("appdb"), QStringLiteral("billing"), {}},
                    };
                }
                return {
                    quesail::CatalogNode{QStringLiteral("database"), QStringLiteral("shop"), QStringLiteral("shop"), {}, {}},
                    quesail::CatalogNode{QStringLiteral("database"), QStringLiteral("archive"), QStringLiteral("archive"), {}, {}},
                };
            };

            SchemaComparePane nsPane(&nsProfiles, {}, nsProvider);
            auto *scSql = nsPane.findChild<SqlReadOnlyView *>(QStringLiteral("schemaSyncSqlPreview"));
            auto *scRb = nsPane.findChild<SqlReadOnlyView *>(QStringLiteral("schemaRollbackSqlPreview"));
            QVERIFY(scSql && scRb);
            QVERIFY(nsPane.findChild<QToolButton *>(QStringLiteral("formatSqlPreview")) != nullptr);
            QVERIFY(nsPane.findChild<QToolButton *>(QStringLiteral("sqlPreviewFoldAll")) != nullptr);
            QVERIFY(nsPane.findChild<QToolButton *>(QStringLiteral("sqlPreviewUnfoldAll")) != nullptr);
            QVERIFY(nsPane.findChild<QToolButton *>(QStringLiteral("copySqlPreview")) != nullptr);
            auto *srcDb = nsPane.findChild<QComboBox *>(QStringLiteral("schemaSourceDatabase"));
            auto *srcSchema = nsPane.findChild<QComboBox *>(QStringLiteral("schemaSourceSchema"));
            auto *dstDb = nsPane.findChild<QComboBox *>(QStringLiteral("schemaTargetDatabase"));
            auto *dstSchema = nsPane.findChild<QComboBox *>(QStringLiteral("schemaTargetSchema"));
            auto *swapBtn = nsPane.findChild<QToolButton *>(QStringLiteral("swapSchemaSides"));
            QVERIFY(srcDb && srcSchema && dstDb && dstSchema && swapBtn);
            QVERIFY(srcDb->isEditable() && srcSchema->isEditable() && dstDb->isEditable() && dstSchema->isEditable());
            QVERIFY(srcDb->findText(QStringLiteral("analytics")) >= 0);
            QVERIFY(srcSchema->findText(QStringLiteral("billing")) >= 0);
            QVERIFY(srcSchema->isEnabled());
            QVERIFY(dstDb->isEnabled());
            QVERIFY(!dstSchema->isEnabled());

            srcDb->setCurrentText(QStringLiteral("custom_db"));
            srcSchema->setCurrentText(QStringLiteral("custom_schema"));
            dstDb->setCurrentText(QStringLiteral("archive"));
            swapBtn->click();
            QCOMPARE(srcDb->currentText(), QStringLiteral("archive"));
            QCOMPARE(dstDb->currentText(), QStringLiteral("custom_db"));
            QCOMPARE(dstSchema->currentText(), QStringLiteral("custom_schema"));
        }

        // DataComparePane round-trip (options + profiles + whole-scope fields)
        {
            DataComparePane src(&profiles, auth);
            const auto spec = src.buildBackgroundTaskSpec(QStringLiteral("数据比对"), QStringLiteral("a ↔ b"));
            QCOMPARE(spec.originKind, QString::fromLatin1(kOriginDataCompare));
            QVERIFY(!spec.originPayloadJson.contains(QStringLiteral("super-secret")));
            DataCompareSnapshot snap;
            snap.sourceProfileId = QStringLiteral("p1");
            snap.sourceDatabase = QStringLiteral("appdb");
            snap.sourceSchema = QStringLiteral("public");
            snap.targetProfileId = QStringLiteral("p2");
            snap.targetDatabase = QStringLiteral("dwh");
            snap.targetSchema = QStringLiteral("analytics");
            snap.keyColumns = QStringLiteral("id,code");
            snap.caseInsensitive = true;
            snap.nullEqualsEmpty = true;
            snap.trimStrings = true;
            snap.wholeScope = true;
            snap.tableFilter = QStringLiteral("ord*,usr*");
            snap.maxRowsPerTable = 2500;
            snap.skipNoPk = false;
            DataComparePane dst(&profiles, auth);
            QVERIFY(dst.restoreFromTaskSnapshot(dataCompareSnapshotToJson(snap)));
            const auto dstSpec = dst.buildBackgroundTaskSpec(QStringLiteral("数据比对"), QStringLiteral("a ↔ b"));
            const auto restored = dataCompareSnapshotFromJson(*parseOriginPayload(dstSpec.originPayloadJson));
            QVERIFY(restored.has_value());
            QCOMPARE(restored->sourceProfileId, QStringLiteral("p1"));
            QCOMPARE(restored->targetProfileId, QStringLiteral("p2"));
            QCOMPARE(restored->sourceDatabase, QStringLiteral("appdb"));
            QCOMPARE(restored->sourceSchema, QStringLiteral("public"));
            QCOMPARE(restored->targetDatabase, QStringLiteral("dwh"));
            QCOMPARE(restored->targetSchema, QStringLiteral("analytics"));
            QCOMPARE(restored->keyColumns, QStringLiteral("id,code"));
            QVERIFY(restored->caseInsensitive && restored->nullEqualsEmpty && restored->trimStrings);
            QVERIFY(restored->wholeScope);
            QCOMPARE(restored->tableFilter, QStringLiteral("ord*,usr*"));
            QCOMPARE(restored->maxRowsPerTable, 2500);
            QVERIFY(!restored->skipNoPk);

            // Editable dropdowns + MySQL schema disabled + whole-scope UI compare & drill-down
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            auto execInit = [](const QString &path, const QStringList &sqls) {
                QFile f(path);
                if (!f.exists()) {
                    QVERIFY(f.open(QIODevice::WriteOnly));
                    f.close();
                }
                ConnectionProfile p;
                p.driver = DatabaseKind::SQLite;
                p.database = path;
                auto db = connectDatabase(p);
                for (const QString &s : sqls) {
                    const auto r = db->execute(s, {}, cancellation());
                    QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
                }
            };
            const QString srcPath = QDir(dir.path()).filePath(QStringLiteral("ui_src.db"));
            const QString dstPath = QDir(dir.path()).filePath(QStringLiteral("ui_dst.db"));
            execInit(srcPath, {
                QStringLiteral("CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT)"),
                QStringLiteral("CREATE TABLE orders (id INTEGER PRIMARY KEY, user_id INTEGER, FOREIGN KEY (user_id) REFERENCES users(id))"),
                QStringLiteral("INSERT INTO users VALUES (1, 'Alice'), (2, 'Bob')"),
                QStringLiteral("INSERT INTO orders VALUES (10, 1), (20, 2)")
            });
            execInit(dstPath, {
                QStringLiteral("CREATE TABLE users (id INTEGER PRIMARY KEY, name TEXT)"),
                QStringLiteral("CREATE TABLE orders (id INTEGER PRIMARY KEY, user_id INTEGER, FOREIGN KEY (user_id) REFERENCES users(id))"),
                QStringLiteral("INSERT INTO users VALUES (1, 'Alice-Old')"),
                QStringLiteral("INSERT INTO orders VALUES (10, 1)")
            });

            ConnectionProfile sProf;
            sProf.id = QStringLiteral("s-ui");
            sProf.name = QStringLiteral("Src UI");
            sProf.driver = DatabaseKind::SQLite;
            sProf.database = srcPath;
            ConnectionProfile dProf;
            dProf.id = QStringLiteral("d-ui");
            dProf.name = QStringLiteral("Dst UI");
            dProf.driver = DatabaseKind::SQLite;
            dProf.database = dstPath;
            ConnectionProfile myProf;
            myProf.id = QStringLiteral("my-dc");
            myProf.name = QStringLiteral("My DC");
            myProf.driver = DatabaseKind::MySQL;
            myProf.database = QStringLiteral("shop");
            QVector<ConnectionProfile> dcProfiles{sProf, dProf, myProf};
            auto dcAuth = [&](const QString &id) -> std::optional<ConnectionProfile> {
                for (const auto &p : dcProfiles) {
                    if (p.id == id) return p;
                }
                return std::nullopt;
            };
            auto dcNs = [](const QString &id) -> QVector<CatalogNode> {
                if (id == QLatin1String("my-dc"))
                    return {CatalogNode{QStringLiteral("database"), QStringLiteral("shop"), QStringLiteral("shop"), {}, {}}};
                return {CatalogNode{QStringLiteral("schema"), QStringLiteral("main"), {}, QStringLiteral("main"), {}}};
            };

            DataComparePane dcPane(&dcProfiles, dcAuth, dcNs);
            dcPane.setTargetSelection(QStringLiteral("my-dc"), QStringLiteral("shop"));
            auto *dstSchema = dcPane.findChild<QComboBox *>(QStringLiteral("dataTargetSchema"));
            QVERIFY(dstSchema && dstSchema->isEditable() && !dstSchema->isEnabled());

            dcPane.setSourceSelection(QStringLiteral("s-ui"), {}, QStringLiteral("main"));
            dcPane.setTargetSelection(QStringLiteral("d-ui"), {}, QStringLiteral("main"));
            auto *wholeBtn = dcPane.findChild<QToolButton *>(QStringLiteral("dataCompareModeScope"));
            auto *startBtn = dcPane.findChild<QToolButton *>(QStringLiteral("startDataCompare"));
            auto *summaryTbl = dcPane.findChild<QTableView *>(QStringLiteral("dataCompareSchemaSummaryTable"));
            auto *genBtn = dcPane.findChild<QToolButton *>(QStringLiteral("generateSyncSql"));
            auto *sqlPreview = dcPane.findChild<SqlReadOnlyView *>(QStringLiteral("dataSyncSqlPreview"));
            auto *rbPreview = dcPane.findChild<SqlReadOnlyView *>(QStringLiteral("dataRollbackSqlPreview"));
            QVERIFY(wholeBtn && startBtn && summaryTbl && genBtn && sqlPreview && rbPreview);
            QVERIFY(dcPane.findChild<QToolButton *>(QStringLiteral("sqlPreviewFoldAll")) != nullptr);
            QVERIFY(dcPane.findChild<QToolButton *>(QStringLiteral("sqlPreviewUnfoldAll")) != nullptr);
            wholeBtn->click();
            startBtn->click();
            QTRY_VERIFY(summaryTbl->model() && summaryTbl->model()->rowCount() == 2);
            QTRY_VERIFY(genBtn->isEnabled());
            genBtn->click();
            QVERIFY(sqlPreview->toPlainText().contains(QStringLiteral("INSERT INTO")));
            QVERIFY(sqlPreview->toPlainText().contains(QStringLiteral("users")));
            QVERIFY(rbPreview->toPlainText().contains(QStringLiteral("DELETE FROM")));
        }

        // DataGeneratorPane snapshot capture
        {
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            QueryService service;
            DataGeneratorPane pane(&profiles, auth, service, dir.path(), {}, {}, {});
            const auto spec = pane.buildBackgroundTaskSpec(QStringLiteral("批量生成测试数据"), QStringLiteral("Conn1 · 2 张表"));
            QCOMPARE(spec.originKind, QString::fromLatin1(kOriginDataGenerator));
            QVERIFY(!spec.originPayloadJson.contains(QStringLiteral("super-secret")));
            QVERIFY(dataGeneratorSnapshotFromJson(*parseOriginPayload(spec.originPayloadJson)).has_value());
        }
    }

    void queryHistorySqlInspectorFeatures() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QueryHistoryStore store(queryHistoryPath(dir.path()));

        const qint64 now = QDateTime::currentMSecsSinceEpoch();
        const QString multiLineSql = QStringLiteral("select id,name from departments where active=1 order by id;");
        const QString invalidSql = QStringLiteral("SELECT FROM WHERE");

        QueryHistoryEntry okEntry;
        okEntry.executedAtUtcMs = now + 1000;
        okEntry.profileId = QStringLiteral("sqlite-test");
        okEntry.connectionName = QStringLiteral("LocalSQLite");
        okEntry.driver = DatabaseKind::SQLite;
        okEntry.database = QStringLiteral("main");
        okEntry.sql = multiLineSql;
        okEntry.status = QueryHistoryStatus::Succeeded;
        store.record(okEntry);

        QueryHistoryEntry badEntry;
        badEntry.executedAtUtcMs = now;
        badEntry.profileId = QStringLiteral("sqlite-test");
        badEntry.connectionName = QStringLiteral("LocalSQLite");
        badEntry.driver = DatabaseKind::SQLite;
        badEntry.database = QStringLiteral("main");
        badEntry.sql = invalidSql;
        badEntry.status = QueryHistoryStatus::Failed;
        badEntry.errorSummary = QStringLiteral("near \"FROM\": syntax error");
        store.record(badEntry);

        ConnectionProfile sqliteProfile;
        sqliteProfile.id = QStringLiteral("sqlite-test");
        sqliteProfile.name = QStringLiteral("LocalSQLite");
        sqliteProfile.driver = DatabaseKind::SQLite;
        sqliteProfile.database = QStringLiteral(":memory:");
        QVector<ConnectionProfile> profiles{sqliteProfile};
        bool recording = true;

        QueryHistoryPane pane(dir.path(), &profiles, &recording);
        auto *table = pane.findChild<QTableView *>(QStringLiteral("historyTableView"));
        auto *sqlView = pane.findChild<SqlEditor *>(QStringLiteral("historySqlView"));
        auto *formatBtn = pane.findChild<QToolButton *>(QStringLiteral("historyFormatSql"));
        auto *foldBtn = pane.findChild<QToolButton *>(QStringLiteral("historyFoldAll"));
        auto *unfoldBtn = pane.findChild<QToolButton *>(QStringLiteral("historyUnfoldAll"));
        auto *findBtn = pane.findChild<QToolButton *>(QStringLiteral("historyFindSql"));
        auto *diagStatus = pane.findChild<QLabel *>(QStringLiteral("historyDiagnosticStatus"));

        QVERIFY(table && sqlView && formatBtn && foldBtn && unfoldBtn && findBtn && diagStatus);
        QVERIFY(sqlView->isReadOnly());

        QTRY_VERIFY_WITH_TIMEOUT(table->model() && table->model()->rowCount() == 2, 3000);
        QVERIFY(formatBtn->isEnabled());
        QVERIFY(foldBtn->isEnabled());
        QVERIFY(unfoldBtn->isEnabled());
        QVERIFY(findBtn->isEnabled());
        QCOMPARE(sqlView->toPlainText(), multiLineSql);

        // Async format toggle and restore raw SQL
        formatBtn->setChecked(true);
        QTRY_VERIFY_WITH_TIMEOUT(sqlView->toPlainText() != multiLineSql, 5000);
        QVERIFY(sqlView->toPlainText().contains(QLatin1Char('\n')));
        formatBtn->setChecked(false);
        QCOMPARE(sqlView->toPlainText(), multiLineSql);

        // Fold / unfold actions work safely in read-only mode
        foldBtn->click();
        unfoldBtn->click();

        // Select invalid SQL entry and verify live syntax diagnostics
        table->selectRow(1);
        QCOMPARE(sqlView->toPlainText(), invalidSql);
        QTRY_VERIFY_WITH_TIMEOUT(!sqlView->diagnostics().isEmpty(), 5000);
        QVERIFY(!diagStatus->text().trimmed().isEmpty());
    }

    void autoReplaceSpaceTwoStepUndoCompletionAndManagerDialog() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const auto restoreStorage = qScopeGuard([] { setLiveTemplatesStoragePath({}); });
        const auto restoreCase = qScopeGuard([] { setLiveTemplateKeywordCase(LiveTemplateKeywordCase::Preserve); });
        setLiveTemplatesStoragePath(dir.filePath(QStringLiteral("live_templates.json")));
        resetAllCustomSqlLiveTemplates();
        setLiveTemplateKeywordCase(LiveTemplateKeywordCase::Upper);

        SqlEditor editor;
        auto *ctrl = SqlLiveTemplateController::install(&editor, [] {
            return SqlLiveTemplateController::EditorContext{
                DatabaseKind::Dameng, QStringLiteral("dm_db"), QStringLiteral("SYSDBA"), QStringLiteral("SYSDBA")};
        });
        QVERIFY(ctrl != nullptr);

        editor.setPlainText(QStringLiteral("sf"));
        QTextCursor tc = editor.textCursor();
        tc.movePosition(QTextCursor::End);
        editor.setTextCursor(tc);

        // Simulate Space key -> two-step undo expansion
        QKeyEvent spacePress(QEvent::KeyPress, Qt::Key_Space, Qt::NoModifier, QStringLiteral(" "));
        QCoreApplication::sendEvent(&editor, &spacePress);
        QCOMPARE(editor.toPlainText(), QStringLiteral("SELECT * FROM "));

        // First undo reverts to "sf " instead of deleting "sf"
        editor.undo();
        QCOMPARE(editor.toPlainText(), QStringLiteral("sf "));

        // Completion popup fusion
        editor.setPlainText(QStringLiteral("d"));
        tc = editor.textCursor();
        tc.movePosition(QTextCursor::End);
        editor.setTextCursor(tc);
        EditorCompletionResult comp;
        ctrl->augmentCompletions(comp);
        bool sawDual = false;
        bool sawDmSess = false;
        for (const auto &item : comp.items) {
            if (item.label == QLatin1String("dual")) sawDual = true;
            if (item.label == QLatin1String("dm_sess")) sawDmSess = true;
        }
        QVERIFY(sawDual);
        QVERIFY(sawDmSess);

        // Manager dialog smoke
        LiveTemplateManagerDialog dlg;
        auto *tree = dlg.findChild<QTreeWidget *>(QStringLiteral("liveTplTree"));
        auto *search = dlg.findChild<QLineEdit *>(QStringLiteral("liveTplSearch"));
        auto *scope = dlg.findChild<QComboBox *>(QStringLiteral("liveTplScopeFilter"));
        auto *bodyEd = dlg.findChild<SqlEditor *>(QStringLiteral("liveTplBodyEditor"));
        QVERIFY(tree && search && scope && bodyEd);
        QVERIFY(tree->topLevelItemCount() >= 30);
    }

    void namespaceRenameMenuAndDialogSmoke() {
        // User nodes expose RenameNamespace
        CatalogNode pgDb{QStringLiteral("database"), QStringLiteral("app_db"), QStringLiteral("app_db"), {}, {}};
        QVERIFY(scopedNodeActions(pgDb, true, DatabaseKind::PostgreSQL).contains(NodeAction::RenameNamespace));
        CatalogNode pgSchema{QStringLiteral("schema"), QStringLiteral("billing"), QStringLiteral("app_db"), QStringLiteral("billing"), {}};
        QVERIFY(scopedNodeActions(pgSchema, true, DatabaseKind::PostgreSQL).contains(NodeAction::RenameNamespace));
        CatalogNode mysqlDb{QStringLiteral("database"), QStringLiteral("shop"), QStringLiteral("shop"), {}, {}};
        QVERIFY(scopedNodeActions(mysqlDb, true, DatabaseKind::MySQL).contains(NodeAction::RenameNamespace));

        // Protected nodes hide RenameNamespace
        CatalogNode pgPublic{QStringLiteral("schema"), QStringLiteral("public"), QStringLiteral("app_db"), QStringLiteral("public"), {}};
        QVERIFY(!scopedNodeActions(pgPublic, true, DatabaseKind::PostgreSQL).contains(NodeAction::RenameNamespace));
        CatalogNode pgCatalog{QStringLiteral("schema"), QStringLiteral("pg_catalog"), QStringLiteral("app_db"), QStringLiteral("pg_catalog"), {}};
        QVERIFY(!scopedNodeActions(pgCatalog, true, DatabaseKind::PostgreSQL).contains(NodeAction::RenameNamespace));
        CatalogNode pgSysDb{QStringLiteral("database"), QStringLiteral("postgres"), QStringLiteral("postgres"), {}, {}};
        QVERIFY(!scopedNodeActions(pgSysDb, true, DatabaseKind::PostgreSQL).contains(NodeAction::RenameNamespace));
        CatalogNode ssDbo{QStringLiteral("schema"), QStringLiteral("dbo"), QStringLiteral("app_db"), QStringLiteral("dbo"), {}};
        QVERIFY(!scopedNodeActions(ssDbo, true, DatabaseKind::SQLServer).contains(NodeAction::RenameNamespace));

        // PG NativeDdl dialog smoke
        ConnectionProfile pgProf;
        pgProf.id = QStringLiteral("pg-ren");
        pgProf.name = QStringLiteral("PG Rename");
        pgProf.driver = DatabaseKind::PostgreSQL;
        pgProf.database = QStringLiteral("app_db");
        RenameNamespaceDialog pgDlg(pgProf, pgDb);
        pgDlg.setLivePreflightEnabled(false);
        QCOMPARE(pgDlg.selectedStrategy(), NamespaceRenameStrategy::NativeDdl);
        auto *pgNew = pgDlg.findChild<QLineEdit *>(QStringLiteral("renameNamespaceNewName"));
        auto *pgTerm = pgDlg.findChild<QCheckBox *>(QStringLiteral("renameTerminateSessions"));
        QVERIFY(pgNew && pgTerm);
        QVERIFY(!pgTerm->isHidden());

        // MySQL FastMove + CloneVerifyDrop dialog smoke
        ConnectionProfile myProf;
        myProf.id = QStringLiteral("my-ren");
        myProf.name = QStringLiteral("MySQL Rename");
        myProf.driver = DatabaseKind::MySQL;
        myProf.database = QStringLiteral("shop");
        RenameNamespaceDialog myDlg(myProf, mysqlDb);
        myDlg.setLivePreflightEnabled(false);
        QCOMPARE(myDlg.selectedStrategy(), NamespaceRenameStrategy::MysqlFastMove);
        auto *myStrat = myDlg.findChild<QComboBox *>(QStringLiteral("renameNamespaceStrategy"));
        auto *myRw = myDlg.findChild<QCheckBox *>(QStringLiteral("renameRewriteRefs"));
        auto *myDef = myDlg.findChild<QCheckBox *>(QStringLiteral("renameStripDefiner"));
        auto *myGr = myDlg.findChild<QCheckBox *>(QStringLiteral("renameMigrateGrants"));
        auto *myDrop = myDlg.findChild<QCheckBox *>(QStringLiteral("renameDropOld"));
        QVERIFY(myStrat && myRw && myDef && myGr && myDrop);
        QVERIFY(myStrat->count() == 2);
        QVERIFY(!myRw->isHidden());
        QVERIFY(!myDef->isHidden());
        QVERIFY(!myGr->isHidden());
        QVERIFY(!myDrop->isChecked());

        // Snapshot JSON round-trip (must NEVER persist password)
        NamespaceRenameTaskSnapshot snap;
        snap.profileId = QStringLiteral("my-ren");
        snap.profileName = QStringLiteral("MySQL Rename");
        snap.kind = int(NamespaceKind::Database);
        snap.oldName = QStringLiteral("shop");
        snap.newName = QStringLiteral("shop_v2");
        snap.strategy = int(NamespaceRenameStrategy::MysqlFastMove);
        snap.hasReport = true;
        snap.report.succeeded = true;
        snap.report.oldName = snap.oldName;
        snap.report.newName = snap.newName;
        snap.report.summary = QStringLiteral("done");
        snap.report.failedSqlExport = QStringLiteral("RENAME TABLE `shop_v2`.`t` TO `shop`.`t`;");
        const QJsonObject snapJson = namespaceRenameSnapshotToJson(snap);
        QVERIFY(!containsSecretKey(snapJson));
        const auto restored = namespaceRenameSnapshotFromJson(snapJson);
        QVERIFY(restored.has_value());
        QCOMPARE(restored->oldName, snap.oldName);
        QCOMPARE(restored->newName, snap.newName);
        QVERIFY(restored->hasReport && restored->report.succeeded);
        QCOMPARE(restored->report.failedSqlExport, snap.report.failedSqlExport);

        // SQLite browse button visible; Dameng default user schema disables chkDropOld_
        ConnectionProfile sqProf;
        sqProf.id = QStringLiteral("sq-ren");
        sqProf.driver = DatabaseKind::SQLite;
        sqProf.database = QStringLiteral("/tmp/demo.db");
        CatalogNode sqNode{QStringLiteral("database"), QStringLiteral("/tmp/demo.db"), QStringLiteral("/tmp/demo.db"), {}, {}};
        RenameNamespaceDialog sqDlg(sqProf, sqNode);
        sqDlg.setLivePreflightEnabled(false);
        auto *browseBtn = sqDlg.findChild<QPushButton *>(QStringLiteral("renameBrowsePathBtn"));
        QVERIFY(browseBtn && !browseBtn->isHidden());

        ConnectionProfile dmProf;
        dmProf.id = QStringLiteral("dm-ren");
        dmProf.driver = DatabaseKind::Dameng;
        CatalogNode dmNode{QStringLiteral("schema"), QStringLiteral("APPUSER"), {}, QStringLiteral("APPUSER"), {}};
        RenameNamespaceDialog dmDlg(dmProf, dmNode);
        dmDlg.setLivePreflightEnabled(false);
        QVERIFY(dmDlg.findChild<QLineEdit *>(QStringLiteral("renameTargetPassword")) != nullptr);
        NamespaceRenamePreflight dmPre;
        dmPre.canProceed = true;
        dmPre.isDefaultUserSchema = true;
        dmDlg.applyPreflightForTest(dmPre);
        auto *dmDrop = dmDlg.findChild<QCheckBox *>(QStringLiteral("renameDropOld"));
        QVERIFY(dmDrop && !dmDrop->isChecked() && !dmDrop->isEnabled());

        // Restored report view enables copy/export/open buttons
        dmDlg.setOpenSqlInEditorHandler([](const QString &) {});
        dmDlg.showRestoredReport(snap.report);
        auto *copyBtn = dmDlg.findChild<QPushButton *>(QStringLiteral("renameCopyRollbackBtn"));
        auto *openBtn = dmDlg.findChild<QPushButton *>(QStringLiteral("renameOpenRollbackBtn"));
        QVERIFY(copyBtn && copyBtn->isEnabled());
        QVERIFY(openBtn && openBtn->isEnabled());

        // Export change plan button & MySQL lock_wait_timeout spinbox
        QVERIFY(myDlg.findChild<QPushButton *>(QStringLiteral("renameExportPlanBtn")) != nullptr);
        auto *lockSpin = myDlg.findChild<QSpinBox *>(QStringLiteral("renameLockWaitTimeout"));
        QVERIFY(lockSpin && lockSpin->isVisibleTo(&myDlg));
        QCOMPARE(lockSpin->value(), 15);
        auto *pgLockSpin = pgDlg.findChild<QSpinBox *>(QStringLiteral("renameLockWaitTimeout"));
        QVERIFY(pgLockSpin && !pgLockSpin->isVisibleTo(&pgDlg));

        // Regression: form row label hiding, strategy description non-overlap, and scoped banner CSS
        myDlg.show();
        pgDlg.show();
        QCoreApplication::processEvents();

        auto *myForm = myDlg.findChild<QFormLayout *>(QStringLiteral("renameNamespaceForm"));
        auto *myOracleRow = myDlg.findChild<QWidget *>(QStringLiteral("renameOracleUserRow"));
        auto *myStrategyDesc = myDlg.findChild<QLabel *>(QStringLiteral("renameStrategyDesc"));
        auto *myBanner = myDlg.findChild<QFrame *>(QStringLiteral("renamePreflightBanner"));
        auto *myBannerDetail = myDlg.findChild<QLabel *>(QStringLiteral("renamePreflightDetail"));
        QVERIFY(myForm && myOracleRow && myStrategyDesc && myBanner && myBannerDetail);
        QVERIFY(!myOracleRow->isVisibleTo(&myDlg));
        QWidget *myOracleLabel = myForm->labelForField(myOracleRow);
        QVERIFY(myOracleLabel && !myOracleLabel->isVisibleTo(&myDlg));
        QVERIFY(myStrategyDesc->isVisibleTo(&myDlg));
        QVERIFY2(myStrategyDesc->width() >= 300,
                 qPrintable(QStringLiteral("strategyDesc width too narrow: %1").arg(myStrategyDesc->width())));
        QVERIFY(myStrategyDesc->height() > 0);
        const int descBottom = myStrategyDesc->mapTo(&myDlg, QPoint(0, myStrategyDesc->height() - 1)).y();
        const int lockTop = lockSpin->mapTo(&myDlg, QPoint(0, 0)).y();
        QVERIFY2(descBottom < lockTop,
                 qPrintable(QStringLiteral("strategyDesc overlaps lockSpin: descBottom=%1 lockTop=%2")
                                .arg(descBottom).arg(lockTop)));

        NamespaceRenamePreflight warnPre;
        warnPre.canProceed = true;
        warnPre.warnings.push_back(QStringLiteral("风险提示示例"));
        myDlg.applyPreflightForTest(warnPre);
        QCoreApplication::processEvents();
        const QString bannerCss = myBanner->styleSheet();
        QVERIFY(bannerCss.contains(QStringLiteral("QFrame#renamePreflightBanner")));
        QVERIFY(bannerCss.contains(QStringLiteral("border: none")));
        QVERIFY(myBannerDetail->isVisibleTo(&myDlg));
        QVERIFY(myBannerDetail->height() > 0);

        auto *pgForm = pgDlg.findChild<QFormLayout *>(QStringLiteral("renameNamespaceForm"));
        auto *pgStrat = pgDlg.findChild<QComboBox *>(QStringLiteral("renameNamespaceStrategy"));
        auto *pgStratDesc = pgDlg.findChild<QLabel *>(QStringLiteral("renameStrategyDesc"));
        auto *pgLockRow = pgDlg.findChild<QWidget *>(QStringLiteral("renameLockWaitRow"));
        QVERIFY(pgForm && pgStrat && pgStratDesc && pgLockRow);
        QVERIFY(!pgStrat->isVisibleTo(&pgDlg));
        QVERIFY(!pgStratDesc->isVisibleTo(&pgDlg));
        QWidget *pgStratLabel = pgForm->labelForField(pgStrat);
        QVERIFY(pgStratLabel && !pgStratLabel->isVisibleTo(&pgDlg));
        QVERIFY(!pgLockRow->isVisibleTo(&pgDlg));
        QWidget *pgLockLabel = pgForm->labelForField(pgLockRow);
        QVERIFY(pgLockLabel && !pgLockLabel->isVisibleTo(&pgDlg));

        // Execution error banner regression: failed report displays concrete error text
        NamespaceRenameReport failedReport;
        failedReport.oldName = QStringLiteral("shop");
        failedReport.newName = QStringLiteral("shop_v2");
        failedReport.strategyUsed = NamespaceRenameStrategy::MysqlFastMove;
        failedReport.succeeded = false;
        failedReport.failedSteps = 1;
        failedReport.summary = QStringLiteral("重命名未完全成功：shop → shop_v2 — 结果缓存限制无效");
        NamespaceRenameStepResult failStep;
        failStep.stage = QStringLiteral("执行");
        failStep.objectName = QStringLiteral("shop");
        failStep.succeeded = false;
        failStep.message = QStringLiteral("结果缓存限制无效");
        failedReport.steps.push_back(failStep);
        myDlg.showRestoredReport(failedReport);
        QCoreApplication::processEvents();
        auto *errBanner = myDlg.findChild<QFrame *>(QStringLiteral("renameExecErrorBanner"));
        auto *errDetail = myDlg.findChild<QLabel *>(QStringLiteral("renameExecErrorDetail"));
        auto *stopBtn = myDlg.findChild<QPushButton *>(QStringLiteral("renameStopBtn"));
        auto *closeBtn = myDlg.findChild<QPushButton *>(QStringLiteral("renameCloseBtn"));
        QVERIFY(errBanner && errDetail && stopBtn && closeBtn);
        QVERIFY(errBanner->isVisibleTo(&myDlg));
        QVERIFY(errDetail->isVisibleTo(&myDlg));
        QVERIFY(errDetail->text().contains(QStringLiteral("结果缓存限制无效")));
        const QString errCss = errBanner->styleSheet();
        QVERIFY(errCss.contains(QStringLiteral("QFrame#renameExecErrorBanner")));
        QVERIFY(errCss.contains(QStringLiteral("border: none")));
        QVERIFY(!stopBtn->isEnabled());
        QVERIFY(closeBtn->isEnabled());

        NamespaceRenameReport okReport;
        okReport.oldName = QStringLiteral("shop");
        okReport.newName = QStringLiteral("shop_v2");
        okReport.succeeded = true;
        okReport.summary = QStringLiteral("done");
        myDlg.applyRenameReport(okReport);
        QCoreApplication::processEvents();
        QVERIFY(!errBanner->isVisibleTo(&myDlg));

        myDlg.hide();
        pgDlg.hide();

        // Favorites / tableGroups key migration on database & schema rename
        QJsonObject ts;
        const QString sep = QString(QChar(0x1f));
        const QString oldDbKey = QStringLiteral("p1") + sep + QStringLiteral("shop") + sep;
        const QString oldSchemaKey = QStringLiteral("p2") + sep + QStringLiteral("app") + sep + QStringLiteral("billing");
        const QString otherKey = QStringLiteral("p3") + sep + QStringLiteral("shop") + sep;
        QJsonObject favObj{{QStringLiteral("favorites"), QJsonArray{QStringLiteral("orders")}}};
        ts.insert(oldDbKey, favObj);
        ts.insert(oldSchemaKey, favObj);
        ts.insert(otherKey, favObj);

        QVERIFY(migrateTableSettingsNamespaceKeys(ts, QStringLiteral("p1"), NamespaceKind::Database,
                                                  QStringLiteral("shop"), QStringLiteral("shop_v2")));
        QVERIFY(!ts.contains(oldDbKey));
        QVERIFY(ts.contains(QStringLiteral("p1") + sep + QStringLiteral("shop_v2") + sep));
        QVERIFY(ts.contains(otherKey)); // untouched

        QVERIFY(migrateTableSettingsNamespaceKeys(ts, QStringLiteral("p2"), NamespaceKind::Schema,
                                                  QStringLiteral("billing"), QStringLiteral("finance")));
        QVERIFY(!ts.contains(oldSchemaKey));
        QVERIFY(ts.contains(QStringLiteral("p2") + sep + QStringLiteral("app") + sep + QStringLiteral("finance")));
    }
};

QTEST_MAIN(TaskOriginRestoreTest)
#include "task_origin_restore_test.moc"
