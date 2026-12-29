// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "query_preview_dispatcher.hpp"
#include "quesail/database.hpp"
#include "quesail/query_service.hpp"

#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

using namespace quesail;

namespace {

QueryResult makeRows(int count, qint64 bytesPerRow = 128) {
    QueryResult res;
    res.columns = QStringList{QStringLiteral("id"), QStringLiteral("name")};
    res.columnTypes = QStringList{QStringLiteral("BIGINT"), QStringLiteral("VARCHAR")};
    for (int i = 1; i <= count; ++i)
        res.rows.push_back(QVector<QVariant>{i, QStringLiteral("row_%1").arg(i)});
    res.cachedBytes = qint64(count) * bytesPerRow;
    return res;
}

} // namespace

class QueryPreviewStreamTest final : public QObject {
    Q_OBJECT

private slots:
    void dispatcherEmitsFirstRowThrottlesAndFlushesRemainder() {
        auto token = cancellation();
        QVector<QueryResult> emitted;
        QueryPreviewDispatcher dispatcher(token,
            [&](QueryResult &&batch, std::shared_ptr<QSemaphore> deliverySlots) {
                emitted.push_back(std::move(batch));
                deliverySlots->release();
            });

        // Simulate rapid 5-row read within 30ms: row 1 emits immediately, rows 2..5 are throttled.
        for (int n = 1; n <= 5; ++n)
            dispatcher.onRow(makeRows(n));

        QCOMPARE(emitted.size(), 1);
        QCOMPARE(emitted.first().rows.size(), 1);
        QCOMPARE(dispatcher.sentRows(), 1);

        // Flushing right after statement completion delivers rows 2..5 immediately.
        dispatcher.flush(makeRows(5));
        QCOMPARE(emitted.size(), 2);
        QCOMPARE(emitted[1].rows.size(), 4);
        QCOMPARE(emitted[1].rows.first().first().toInt(), 2);
        QCOMPARE(emitted[1].rows.last().first().toInt(), 5);
        QCOMPARE(dispatcher.sentRows(), 5);

        // Calling flush again is a no-op.
        dispatcher.flush(makeRows(5));
        QCOMPARE(emitted.size(), 2);
    }

    void dispatcherSkipsFlushOnErrorOrCancel() {
        {
            auto token = cancellation();
            int count = 0;
            QueryPreviewDispatcher dispatcher(token,
                [&](QueryResult &&, std::shared_ptr<QSemaphore> deliverySlots) {
                    ++count;
                    deliverySlots->release();
                });
            dispatcher.onRow(makeRows(1));
            QCOMPARE(count, 1);
            QueryResult failed = makeRows(5);
            failed.error = QStringLiteral("boom");
            dispatcher.flush(failed);
            QCOMPARE(count, 1);
        }
        {
            auto token = cancellation();
            int count = 0;
            QueryPreviewDispatcher dispatcher(token,
                [&](QueryResult &&, std::shared_ptr<QSemaphore> deliverySlots) {
                    ++count;
                    deliverySlots->release();
                });
            dispatcher.onRow(makeRows(1));
            QCOMPARE(count, 1);
            QueryResult cancelled = makeRows(5);
            cancelled.cancelled = true;
            dispatcher.flush(cancelled);
            QCOMPARE(count, 1);
        }
    }

    void dispatcherFlushesLargeRemainderInBoundedChunks() {
        auto token = cancellation();
        QVector<int> sizes;
        QueryPreviewDispatcher dispatcher(token,
            [&](QueryResult &&batch, std::shared_ptr<QSemaphore> deliverySlots) {
                sizes.push_back(int(batch.rows.size()));
                deliverySlots->release();
            }, 128, 30, 512);

        dispatcher.onRow(makeRows(1));
        dispatcher.flush(makeRows(1200));

        int total = 0;
        for (int s : sizes) {
            QVERIFY(s > 0 && s <= 512);
            total += s;
        }
        QCOMPARE(total, 1200);
        QCOMPARE(sizes.first(), 1);
    }

    void queryServiceFlushesAllFivePreviewRowsBeforeCompletion() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConnectionProfile profile;
        profile.id = QStringLiteral("preview-sqlite");
        profile.name = QStringLiteral("Preview Test");
        profile.driver = DatabaseKind::SQLite;
        profile.database = QDir(dir.path()).filePath(QStringLiteral("preview.sqlite"));
        {
            QFile touch(profile.database);
            QVERIFY(touch.open(QIODevice::WriteOnly));
            touch.close();
        }

        {
            auto db = connectDatabase(profile);
            auto cancel = cancellation();
            QVERIFY(db->execute(QStringLiteral("CREATE TABLE t_coupon(id INTEGER PRIMARY KEY, name TEXT)"), {}, cancel).error.isEmpty());
            QVERIFY(db->execute(QStringLiteral(
                "INSERT INTO t_coupon VALUES (15,'c1'),(16,'c2'),(21,'c3'),(22,'c4'),(23,'c5')"), {}, cancel).error.isEmpty());
        }

        QueryService service;
        QSignalSpy previews(&service, &QueryService::previewReady);
        QSignalSpy completed(&service, &QueryService::completed);
        QueryExecutionOptions options;
        options.sessionId = QStringLiteral("five-row-preview");

        QVERIFY(service.run(profile, QStringLiteral("SELECT * FROM t_coupon"), {}, options));
        QTRY_COMPARE_WITH_TIMEOUT(completed.count(), 1, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!previews.isEmpty(), 1000);

        int previewRows = 0;
        for (const auto &sig : previews)
            previewRows += int(qvariant_cast<QueryResult>(sig.at(1)).rows.size());
        QCOMPARE(previewRows, 5);

        const auto outcome = qvariant_cast<QueryOutcome>(completed.first().at(0));
        QVERIFY2(outcome.result.error.isEmpty(), qPrintable(outcome.result.error));
        QCOMPARE(outcome.result.rows.size(), 5);
    }

    void deferredResultSourceEmitsAfterCompletedAndCachesSecondRun() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConnectionProfile profile;
        profile.id = QStringLiteral("defer-sqlite");
        profile.name = QStringLiteral("Defer Test");
        profile.driver = DatabaseKind::SQLite;
        profile.database = QDir(dir.path()).filePath(QStringLiteral("defer.sqlite"));
        {
            QFile touch(profile.database);
            QVERIFY(touch.open(QIODevice::WriteOnly));
            touch.close();
            auto db = connectDatabase(profile);
            auto cancel = cancellation();
            QVERIFY(db->execute(QStringLiteral("CREATE TABLE t_coupon(id INTEGER PRIMARY KEY, name TEXT)"), {}, cancel).error.isEmpty());
            QVERIFY(db->execute(QStringLiteral("INSERT INTO t_coupon VALUES (15,'c1'),(16,'c2')"), {}, cancel).error.isEmpty());
        }

        QueryService service;
        QSignalSpy completed(&service, &QueryService::completed);
        QSignalSpy deferred(&service, &QueryService::resultSourcesReady);

        // Run 1: cold cache -> completed returns immediately without blocking on queryDataSource;
        // resultSourcesReady follows with editableSnapshot.
        QueryExecutionOptions opts;
        opts.sessionId = QStringLiteral("defer-session");
        opts.trackResultSource = true;
        opts.deferResultSource = true;
        opts.executionId = 42;
        QVERIFY(service.run(profile, QStringLiteral("SELECT * FROM t_coupon"), {}, opts));
        QTRY_COMPARE_WITH_TIMEOUT(completed.count(), 1, 5000);
        const auto out1 = qvariant_cast<QueryOutcome>(completed.takeFirst().at(0));
        QVERIFY2(out1.result.error.isEmpty(), qPrintable(out1.result.error));
        QCOMPARE(out1.executionId, quint64(42));
        QCOMPARE(out1.result.rows.size(), 2);
        QVERIFY(out1.resultDataSources.isEmpty() || !out1.resultDataSources.first().has_value());

        QTRY_COMPARE_WITH_TIMEOUT(deferred.count(), 1, 5000);
        const auto upd1 = qvariant_cast<QueryResultSourcesUpdate>(deferred.takeFirst().at(0));
        QCOMPARE(upd1.sessionId, opts.sessionId);
        QCOMPARE(upd1.executionId, quint64(42));
        QVERIFY(upd1.dataSource.has_value());
        QVERIFY(upd1.dataSource->editableSnapshot != nullptr);
        QCOMPARE(upd1.dataSource->editableSnapshot->table.columns.size(), 2);

        // Run 2: warm cache -> completed already carries editableSnapshot and emits 0 extra signals.
        opts.executionId = 43;
        QVERIFY(service.run(profile, QStringLiteral("SELECT * FROM t_coupon"), {}, opts));
        QTRY_COMPARE_WITH_TIMEOUT(completed.count(), 1, 5000);
        const auto out2 = qvariant_cast<QueryOutcome>(completed.takeFirst().at(0));
        QVERIFY2(out2.result.error.isEmpty(), qPrintable(out2.result.error));
        QCOMPARE(out2.executionId, quint64(43));
        QVERIFY(!out2.resultDataSources.isEmpty() && out2.resultDataSources.first().has_value());
        QVERIFY(out2.resultDataSources.first()->editableSnapshot != nullptr);
        QTest::qWait(80);
        QCOMPARE(deferred.count(), 0);

        // Run 3: DDL invalidates session cache; next SELECT re-resolves updated schema.
        opts.executionId = 44;
        QVERIFY(service.run(profile, QStringLiteral("ALTER TABLE t_coupon ADD COLUMN extra TEXT"), {}, opts));
        QTRY_COMPARE_WITH_TIMEOUT(completed.count(), 1, 5000);
        completed.clear();
        deferred.clear();

        opts.executionId = 45;
        QVERIFY(service.run(profile, QStringLiteral("SELECT * FROM t_coupon"), {}, opts));
        QTRY_COMPARE_WITH_TIMEOUT(completed.count(), 1, 5000);
        const auto out3 = qvariant_cast<QueryOutcome>(completed.takeFirst().at(0));
        QVERIFY(out3.resultDataSources.isEmpty() || !out3.resultDataSources.first().has_value());
        QTRY_COMPARE_WITH_TIMEOUT(deferred.count(), 1, 5000);
        const auto upd3 = qvariant_cast<QueryResultSourcesUpdate>(deferred.takeFirst().at(0));
        QCOMPARE(upd3.executionId, quint64(45));
        QVERIFY(upd3.dataSource.has_value());
        QVERIFY(upd3.dataSource->editableSnapshot != nullptr);
        QCOMPARE(upd3.dataSource->editableSnapshot->table.columns.size(), 3);
    }
};

QTEST_MAIN(QueryPreviewStreamTest)
#include "query_preview_stream_test.moc"
