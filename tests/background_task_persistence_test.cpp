// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/background_tasks.hpp"

#include <QFile>
#include <QTemporaryDir>
#include <QTest>
#include <sqlite3.h>

using namespace quesail;

class BackgroundTaskPersistenceTest final : public QObject {
    Q_OBJECT

private slots:
    void persistsAndReloadsTasksAcrossInstances() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = backgroundTaskStorePath(dir.path());
        const QString artifactPath = dir.filePath(QStringLiteral("out.csv"));
        {
            QFile f(artifactPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("a,b\n1,2\n");
        }

        QString okId, failId, cancelId;
        {
            BackgroundTasks tasks(nullptr, dbPath);
            okId = tasks.submit({QStringLiteral("导出 CSV"), QStringLiteral("shop.orders"), {}, artifactPath},
                [](const TaskContext&) {
                    TaskResult r;
                    r.detail = QStringLiteral("已导出 1 行");
                    return r;
                });
            failId = tasks.submit({QStringLiteral("失败任务"), QStringLiteral("db1"), {}, {}},
                [](const TaskContext&) {
                    TaskResult r;
                    r.error = QStringLiteral("boom");
                    return r;
                });
            cancelId = tasks.submit({QStringLiteral("取消任务"), QStringLiteral("db2"), {}, {}},
                [](const TaskContext&) {
                    TaskResult r;
                    r.cancelled = true;
                    r.detail = QStringLiteral("已取消");
                    return r;
                });
            QVERIFY(!okId.isEmpty() && !failId.isEmpty() && !cancelId.isEmpty());
            QTRY_VERIFY(tasks.activeCount() == 0);
        }

        // Reload in a brand new BackgroundTasks instance
        BackgroundTasks reloaded(nullptr, dbPath);
        const auto hist = reloaded.history();
        QCOMPARE(hist.size(), 3);
        QCOMPARE(reloaded.info(okId)->state, TaskState::Succeeded);
        QCOMPARE(reloaded.info(okId)->artifacts, QStringList{QFileInfo(artifactPath).absoluteFilePath()});
        QCOMPARE(reloaded.info(okId)->detail, QStringLiteral("已导出 1 行"));
        QCOMPARE(reloaded.info(failId)->state, TaskState::Failed);
        QCOMPARE(reloaded.info(failId)->error, QStringLiteral("boom"));
        QCOMPARE(reloaded.info(cancelId)->state, TaskState::Cancelled);

        // Delete one task and verify persisted
        QVERIFY(reloaded.removeTask(failId));
        QCOMPARE(reloaded.history().size(), 2);
        {
            BackgroundTasks check(nullptr, dbPath);
            QCOMPARE(check.history().size(), 2);
            QVERIFY(check.info(failId) == nullptr);
            check.clearFinished();
            QCOMPARE(check.history().size(), 0);
        }
        BackgroundTasks emptyCheck(nullptr, dbPath);
        QCOMPARE(emptyCheck.history().size(), 0);
    }

    void recoversRunningAndQueuedOnRestart() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = backgroundTaskStorePath(dir.path());
        {
            BackgroundTasks init(nullptr, dbPath);
            Q_UNUSED(init);
        }
        // Seed one Running row and one Queued row directly into SQLite
        sqlite3* db = nullptr;
        QCOMPARE(sqlite3_open(dbPath.toUtf8().constData(), &db), SQLITE_OK);
        const char* sql =
            "INSERT INTO background_tasks(id,title,scope,state,submitted_at_ms) VALUES "
            "('run-1','运行中','s1',1,1700000001000),"
            "('q-1','排队中','s2',0,1700000002000);";
        char* err = nullptr;
        QCOMPARE(sqlite3_exec(db, sql, nullptr, nullptr, &err), SQLITE_OK);
        sqlite3_free(err);
        sqlite3_close(db);

        BackgroundTasks recovered(nullptr, dbPath);
        QCOMPARE(recovered.history().size(), 2);
        QCOMPARE(recovered.activeCount(), 0);
        QCOMPARE(recovered.info(QStringLiteral("run-1"))->state, TaskState::Cancelled);
        QCOMPARE(recovered.info(QStringLiteral("run-1"))->detail, QStringLiteral("上次应用退出时未完成"));
        QCOMPARE(recovered.info(QStringLiteral("q-1"))->state, TaskState::Cancelled);
    }

    void tracksExternalTaskCancelAndRefusesDeleteWhileActive() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = backgroundTaskStorePath(dir.path());
        BackgroundTasks tasks(nullptr, dbPath);

        const auto cancelTok = cancellation();
        const QString extId = tasks.trackExternal(
            {QStringLiteral("数据迁移"), QStringLiteral("a → b"), {}, {}}, cancelTok);
        QVERIFY(!extId.isEmpty());
        QCOMPARE(tasks.activeCount(), 1);
        QVERIFY(!tasks.removeTask(extId)); // Cannot delete active task

        tasks.updateExternalProgress(extId, {3, 10, TaskUnit::Items, QStringLiteral("tables")});
        QCOMPARE(tasks.info(extId)->progress.done, qint64(3));
        QCOMPARE(tasks.info(extId)->progress.total, qint64(10));

        QVERIFY(tasks.cancel(extId));
        QVERIFY(cancelTok->load());
        QCOMPARE(tasks.info(extId)->state, TaskState::Cancelling);

        TaskResult res;
        res.cancelled = true;
        res.detail = QStringLiteral("已停止");
        tasks.finishExternal(extId, res);
        QCOMPARE(tasks.activeCount(), 0);
        QCOMPARE(tasks.info(extId)->state, TaskState::Cancelled);

        BackgroundTasks check(nullptr, dbPath);
        QVERIFY(check.info(extId) != nullptr);
        QCOMPARE(check.info(extId)->state, TaskState::Cancelled);
        QCOMPARE(check.info(extId)->detail, QStringLiteral("已停止"));
    }

    void persistsNewTaskUnitsAndPropagatesFailedSqlExport() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = backgroundTaskStorePath(dir.path());
        QString tablesId, stmtsId, filesId;
        {
            BackgroundTasks tasks(nullptr, dbPath);
            tablesId = tasks.trackExternal({QStringLiteral("转储表"), QStringLiteral("s"), {}, {}});
            tasks.updateExternalProgress(tablesId, {2, 5, TaskUnit::Tables, QStringLiteral("导数据"), 2, 4, 4096, TaskUnit::Bytes, 45});
            QCOMPARE(tasks.info(tablesId)->progress.stageIndex, 2);
            QCOMPARE(tasks.info(tablesId)->progress.stageCount, 4);
            QCOMPARE(tasks.info(tablesId)->progress.secondaryDone, qint64(4096));
            QCOMPARE(tasks.info(tablesId)->progress.percentOverride, 45);
            TaskResult failRes;
            failRes.error = QStringLiteral("syntax error");
            failRes.failedSqlExport = dir.filePath(QStringLiteral("failed.sql"));
            tasks.finishExternal(tablesId, failRes);
            QCOMPARE(tasks.info(tablesId)->failedSqlExport, failRes.failedSqlExport);

            stmtsId = tasks.trackExternal({QStringLiteral("SQL"), QStringLiteral("s"), {}, {}});
            tasks.updateExternalProgress(stmtsId, {1, 3, TaskUnit::Statements, {}});
            tasks.finishExternal(stmtsId, {QStringLiteral("ok"), {}, {}, {}, false, {}});

            filesId = tasks.trackExternal({QStringLiteral("Files"), QStringLiteral("s"), {}, {}});
            tasks.updateExternalProgress(filesId, {3, 4, TaskUnit::Files, {}});
            tasks.finishExternal(filesId, {QStringLiteral("ok"), {}, {}, {}, false, {}});
        }
        BackgroundTasks reloaded(nullptr, dbPath);
        QCOMPARE(reloaded.info(tablesId)->progress.unit, TaskUnit::Tables);
        QCOMPARE(reloaded.info(stmtsId)->progress.unit, TaskUnit::Statements);
        QCOMPARE(reloaded.info(filesId)->progress.unit, TaskUnit::Files);
    }

    void persistsOriginKindPayloadAndMigratesLegacySchema() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = backgroundTaskStorePath(dir.path());
        const QString artifactPath = dir.filePath(QStringLiteral("part1.sql"));
        {
            QFile f(artifactPath);
            QVERIFY(f.open(QIODevice::WriteOnly));
            f.write("SELECT 1;\n");
        }

        // 1. Seed a legacy SQLite schema without origin_kind / origin_payload_json
        sqlite3* db = nullptr;
        QCOMPARE(sqlite3_open(dbPath.toUtf8().constData(), &db), SQLITE_OK);
        const char* legacySql =
            "CREATE TABLE background_tasks ("
            "id TEXT PRIMARY KEY,"
            "title TEXT NOT NULL,"
            "scope TEXT NOT NULL DEFAULT '',"
            "resource TEXT NOT NULL DEFAULT '',"
            "output_path TEXT NOT NULL DEFAULT '',"
            "state INTEGER NOT NULL DEFAULT 0,"
            "progress_done INTEGER NOT NULL DEFAULT 0,"
            "progress_total INTEGER NOT NULL DEFAULT 0,"
            "progress_unit INTEGER NOT NULL DEFAULT 0,"
            "progress_phase TEXT NOT NULL DEFAULT '',"
            "detail TEXT NOT NULL DEFAULT '',"
            "error TEXT NOT NULL DEFAULT '',"
            "artifacts_json TEXT NOT NULL DEFAULT '[]',"
            "submitted_at_ms INTEGER NOT NULL,"
            "finished_at_ms INTEGER NOT NULL DEFAULT 0"
            ");"
            "INSERT INTO background_tasks(id,title,scope,state,submitted_at_ms) "
            "VALUES('legacy-1','旧任务','db',3,1700000000000);";
        char* err = nullptr;
        QCOMPARE(sqlite3_exec(db, legacySql, nullptr, nullptr, &err), SQLITE_OK);
        sqlite3_free(err);
        sqlite3_close(db);

        // 2. Opening BackgroundTasks migrates schema and preserves legacy rows
        QString dumpId;
        {
            BackgroundTasks tasks(nullptr, dbPath);
            QVERIFY(tasks.info(QStringLiteral("legacy-1")) != nullptr);
            QVERIFY(tasks.info(QStringLiteral("legacy-1"))->spec.originKind.isEmpty());

            TaskSpec spec;
            spec.title = QStringLiteral("多目标转储");
            spec.scope = dir.path();
            spec.originKind = QStringLiteral("dump_config");
            spec.originPayloadJson = QStringLiteral("{\"phase\":\"start\"}");
            dumpId = tasks.trackExternal(spec);
            QVERIFY(!dumpId.isEmpty());

            TaskResult res;
            res.error = QStringLiteral("1 个目标导出失败");
            res.artifacts = {artifactPath};
            res.originPayloadJson = QStringLiteral("{\"phase\":\"done\"}");
            tasks.finishExternal(dumpId, res);
            QCOMPARE(tasks.info(dumpId)->state, TaskState::Failed);
            QCOMPARE(tasks.info(dumpId)->artifacts, QStringList{artifactPath});
            QCOMPARE(tasks.info(dumpId)->spec.originPayloadJson, QStringLiteral("{\"phase\":\"done\"}"));
        }

        // 3. Reloading preserves updated payload and partial-failure artifacts
        BackgroundTasks reloaded(nullptr, dbPath);
        const auto* info = reloaded.info(dumpId);
        QVERIFY(info != nullptr);
        QCOMPARE(info->spec.originKind, QStringLiteral("dump_config"));
        QCOMPARE(info->spec.originPayloadJson, QStringLiteral("{\"phase\":\"done\"}"));
        QCOMPARE(info->artifacts, QStringList{artifactPath});
    }
};

QTEST_MAIN(BackgroundTaskPersistenceTest)
#include "background_task_persistence_test.moc"
