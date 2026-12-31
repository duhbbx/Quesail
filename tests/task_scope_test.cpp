// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "database_storage_pane.hpp"
#include "task_scope.hpp"
#include "quesail/database_storage_usage.hpp"

#include <QApplication>
#include <QDir>
#include <QLabel>
#include <QTemporaryDir>
#include <QThread>
#include <QVector>

#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <stdexcept>

using namespace quesail::ui;

namespace {

struct Latch {
    std::mutex mutex;
    std::condition_variable cv;
    bool open = false;

    void release() {
        {
            std::lock_guard<std::mutex> lock(mutex);
            open = true;
        }
        cv.notify_all();
    }

    bool wait(int timeoutMs = 4000) {
        std::unique_lock<std::mutex> lock(mutex);
        return cv.wait_for(lock, std::chrono::milliseconds(timeoutMs), [this] { return open; });
    }
};

} // namespace

class TaskScopeTest final : public QObject {
    Q_OBJECT

private slots:
    void cleanup() {
        QVERIFY(waitForTaskLaneForTesting(TaskLane::Metadata, 4000));
        QVERIFY(waitForTaskLaneForTesting(TaskLane::QueryAux, 4000));
        QVERIFY(waitForTaskLaneForTesting(TaskLane::BackgroundProbe, 4000));
    }

    void runsOffGuiThreadAndDeliversToGui() {
        TaskScope scope;
        QThread *guiThread = QThread::currentThread();
        QThread *workerThread = nullptr;
        QThread *uiThread = nullptr;
        bool runningDuringUi = true;
        bool done = false;
        int result = 0;

        scope.runLatest<int>(
            QStringLiteral("basic"),
            TaskLane::Metadata,
            "task_scope_test",
            [&](const TaskContext &) {
                workerThread = QThread::currentThread();
                return 42;
            },
            [&](int value) {
                uiThread = QThread::currentThread();
                runningDuringUi = scope.isRunning(QStringLiteral("basic"));
                result = value;
                done = true;
            });

        QVERIFY(scope.isRunning(QStringLiteral("basic")));
        QCOMPARE(scope.activeCount(), 1);
        QTRY_VERIFY_WITH_TIMEOUT(done, 4000);
        QVERIFY(workerThread != nullptr);
        QVERIFY(workerThread != guiThread);
        QCOMPARE(uiThread, guiThread);
        QVERIFY(!runningDuringUi);
        QCOMPARE(result, 42);
        QVERIFY(!scope.isRunning(QStringLiteral("basic")));
        QCOMPARE(scope.activeCount(), 0);
    }

    void runLatestSupersedesStaleResultAndCancelsFirst() {
        TaskScope scope;
        auto firstStarted = std::make_shared<Latch>();
        auto releaseFirst = std::make_shared<Latch>();
        quesail::Cancellation firstCancel;
        QVector<int> delivered;

        scope.runLatest<int>(
            QStringLiteral("k"),
            TaskLane::QueryAux,
            "task_scope_test",
            [firstStarted, releaseFirst, &firstCancel](const TaskContext &ctx) {
                firstCancel = ctx.cancel;
                firstStarted->release();
                releaseFirst->wait();
                return 1;
            },
            [&](int value) { delivered.append(value); });

        QVERIFY(firstStarted->wait());

        bool secondDone = false;
        scope.runLatest<int>(
            QStringLiteral("k"),
            TaskLane::QueryAux,
            "task_scope_test",
            [](const TaskContext &) { return 2; },
            [&](int value) {
                delivered.append(value);
                secondDone = true;
            });

        QVERIFY(firstCancel != nullptr);
        QVERIFY(firstCancel->load());
        releaseFirst->release();

        QTRY_VERIFY_WITH_TIMEOUT(secondDone, 4000);
        QVERIFY(waitForTaskLaneForTesting(TaskLane::QueryAux, 4000));
        QCoreApplication::processEvents();

        QCOMPARE(delivered, (QVector<int>{2}));
        QCOMPARE(scope.activeCount(), 0);
    }

    void progressIgnoredAfterCancelOrSupersede() {
        TaskScope scope;
        auto firstStarted = std::make_shared<Latch>();
        auto releaseFirst = std::make_shared<Latch>();
        auto firstFinished = std::make_shared<Latch>();
        QStringList events;

        scope.runLatest<int>(
            QStringLiteral("progress"),
            TaskLane::QueryAux,
            "task_scope_test",
            [firstStarted, releaseFirst, firstFinished, &events](const TaskContext &ctx) {
                ctx.postProgress([&events] { events.append(QStringLiteral("first-before")); });
                firstStarted->release();
                releaseFirst->wait();
                ctx.postProgress([&events] { events.append(QStringLiteral("first-after")); });
                firstFinished->release();
                return 1;
            },
            [&events](int) { events.append(QStringLiteral("first-ui")); });

        QVERIFY(firstStarted->wait());
        QCoreApplication::processEvents();

        bool secondDone = false;
        scope.runLatest<int>(
            QStringLiteral("progress"),
            TaskLane::QueryAux,
            "task_scope_test",
            [&events](const TaskContext &ctx) {
                ctx.postProgress([&events] { events.append(QStringLiteral("second-progress")); });
                return 2;
            },
            [&events, &secondDone](int) {
                events.append(QStringLiteral("second-ui"));
                secondDone = true;
            });

        releaseFirst->release();
        QVERIFY(firstFinished->wait());
        QTRY_VERIFY_WITH_TIMEOUT(secondDone, 4000);
        QVERIFY(waitForTaskLaneForTesting(TaskLane::QueryAux, 4000));
        QCoreApplication::processEvents();

        QVERIFY(!events.contains(QStringLiteral("first-after")));
        QVERIFY(!events.contains(QStringLiteral("first-ui")));
        QVERIFY(events.contains(QStringLiteral("second-progress")));
        QVERIFY(events.contains(QStringLiteral("second-ui")));
    }

    void destroyScopeCancelsAndNeverInvokesCallback() {
        auto *scope = new TaskScope();
        auto started = std::make_shared<Latch>();
        auto release = std::make_shared<Latch>();
        quesail::Cancellation token;
        std::atomic_bool uiCalled{false};

        scope->runLatest<int>(
            QStringLiteral("destroy"),
            TaskLane::BackgroundProbe,
            "task_scope_test",
            [started, release, &token](const TaskContext &ctx) {
                token = ctx.cancel;
                started->release();
                release->wait();
                return 99;
            },
            [&uiCalled](int) { uiCalled.store(true); });

        QVERIFY(started->wait());
        delete scope;
        QVERIFY(token != nullptr);
        QVERIFY(token->load());
        release->release();

        QVERIFY(waitForTaskLaneForTesting(TaskLane::BackgroundProbe, 4000));
        QCoreApplication::processEvents();
        QVERIFY(!uiCalled.load());
    }

    void uncaughtExceptionRoutedToOnError() {
        TaskScope scope;
        QThread *guiThread = QThread::currentThread();
        QThread *errThread = nullptr;
        bool uiCalled = false;
        bool errCalled = false;
        QString errMsg;

        scope.runLatest<int>(
            QStringLiteral("boom"),
            TaskLane::Metadata,
            "task_scope_test",
            [](const TaskContext &) -> int {
                throw std::runtime_error("boom");
            },
            [&](int) { uiCalled = true; },
            [&](const QString &msg) {
                errThread = QThread::currentThread();
                errMsg = msg;
                errCalled = true;
            });

        QTRY_VERIFY_WITH_TIMEOUT(errCalled, 4000);
        QVERIFY(!uiCalled);
        QCOMPARE(errThread, guiThread);
        QCOMPARE(errMsg, QStringLiteral("boom"));
        QVERIFY(!scope.isRunning(QStringLiteral("boom")));
        QCOMPARE(scope.activeCount(), 0);
    }

    void independentKeysAndCancelAll() {
        TaskScope scope;
        auto aStarted = std::make_shared<Latch>();
        auto aRelease = std::make_shared<Latch>();
        quesail::Cancellation aToken;
        bool bDone = false;

        scope.runLatest<int>(
            QStringLiteral("a"),
            TaskLane::Metadata,
            "task_scope_test",
            [aStarted, aRelease, &aToken](const TaskContext &ctx) {
                aToken = ctx.cancel;
                aStarted->release();
                aRelease->wait();
                return 1;
            },
            [](int) {});

        scope.runLatest<int>(
            QStringLiteral("b"),
            TaskLane::Metadata,
            "task_scope_test",
            [](const TaskContext &) { return 2; },
            [&bDone](int) { bDone = true; });

        QCOMPARE(scope.activeCount(), 2);
        QVERIFY(aStarted->wait());
        scope.cancel(QStringLiteral("a"));
        QVERIFY(aToken->load());
        QCOMPARE(scope.activeCount(), 1);
        QVERIFY(!scope.isRunning(QStringLiteral("a")));
        QVERIFY(scope.isRunning(QStringLiteral("b")));

        QTRY_VERIFY_WITH_TIMEOUT(bDone, 4000);
        aRelease->release();
        QVERIFY(waitForTaskLaneForTesting(TaskLane::Metadata, 4000));

        auto cStarted = std::make_shared<Latch>();
        auto dStarted = std::make_shared<Latch>();
        auto cdRelease = std::make_shared<Latch>();
        quesail::Cancellation cToken;
        quesail::Cancellation dToken;

        scope.runLatest<int>(
            QStringLiteral("c"),
            TaskLane::BackgroundProbe,
            "task_scope_test",
            [cStarted, cdRelease, &cToken](const TaskContext &ctx) {
                cToken = ctx.cancel;
                cStarted->release();
                cdRelease->wait();
                return 3;
            },
            [](int) {});
        scope.runLatest<int>(
            QStringLiteral("d"),
            TaskLane::BackgroundProbe,
            "task_scope_test",
            [dStarted, cdRelease, &dToken](const TaskContext &ctx) {
                dToken = ctx.cancel;
                dStarted->release();
                cdRelease->wait();
                return 4;
            },
            [](int) {});

        QCOMPARE(scope.activeCount(), 2);
        QVERIFY(cStarted->wait());
        QVERIFY(dStarted->wait());
        scope.cancelAll();
        QVERIFY(cToken->load());
        QVERIFY(dToken->load());
        QCOMPARE(scope.activeCount(), 0);
        cdRelease->release();
    }

    void databaseStoragePaneUsesTaskScopeCleanly() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString dbPath = dir.filePath(QStringLiteral("storage_pilot.sqlite"));
        {
            QFile file(dbPath);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(QByteArray(128, '\0'));
            file.close();
        }
        const QString storePath = dir.filePath(QStringLiteral("local_store.sqlite"));

        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("sqlite-pilot");
        profile.name = QStringLiteral("Pilot SQLite");
        profile.driver = quesail::DatabaseKind::SQLite;
        profile.database = dbPath;

        bool snapshotSeen = false;
        qint64 observedBytes = -1;
        {
            DatabaseStoragePane pane(
                QVector<quesail::ConnectionProfile>{profile},
                storePath,
                {},
                [] { return quesail::StorageAlertPolicy{}; },
                [](const quesail::StorageAlertPolicy &) {},
                [&](const quesail::DatabaseStorageSnapshot &snap) {
                    snapshotSeen = true;
                    observedBytes = snap.totalBytes;
                },
                profile.id);
            QTRY_VERIFY_WITH_TIMEOUT(snapshotSeen, 5000);
            QVERIFY(observedBytes > 0);
        }
        QVERIFY(waitForTaskLaneForTesting(TaskLane::BackgroundProbe, 4000));
    }
};

QTEST_MAIN(TaskScopeTest)
#include "task_scope_test.moc"
