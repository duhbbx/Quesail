// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/local_history_store.hpp"

#include <QTemporaryDir>
#include <QtTest>

class LocalHistoryStoreTest final : public QObject {
    Q_OBJECT

private slots:
    void persistsDeduplicatesAndCapsSnapshots() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        quesail::LocalHistoryStore store(tmp.path());

        const QString docKey = QStringLiteral("tab:p1:orders");
        QVERIFY(store.recordSnapshot(docKey, QStringLiteral("SELECT 1;"), quesail::LocalHistoryTrigger::AutoEdit, {}, 1000));
        // Duplicate consecutive hash without checkpoint label should be skipped.
        QVERIFY(!store.recordSnapshot(docKey, QStringLiteral("SELECT 1;"), quesail::LocalHistoryTrigger::AutoEdit, {}, 2000));
        // Named checkpoint with same content IS allowed.
        QVERIFY(store.recordSnapshot(docKey, QStringLiteral("SELECT 1;"), quesail::LocalHistoryTrigger::NamedCheckpoint, QStringLiteral("基线"), 3000));
        QVERIFY(store.recordSnapshot(docKey, QStringLiteral("SELECT 1;\nSELECT 2;"), quesail::LocalHistoryTrigger::BeforeRun, {}, 4000));

        const auto list = store.listSnapshots(docKey);
        QCOMPARE(list.size(), 3);
        QCOMPARE(list.at(0).content, QStringLiteral("SELECT 1;\nSELECT 2;"));
        QCOMPARE(list.at(1).label, QStringLiteral("基线"));

        QVERIFY(store.deleteSnapshot(docKey, list.at(1).id));
        QCOMPARE(store.listSnapshots(docKey).size(), 2);

        // Enforce 60-entry cap
        for (int i = 0; i < 65; ++i) {
            store.recordSnapshot(docKey, QStringLiteral("SELECT %1;").arg(i + 10),
                                 quesail::LocalHistoryTrigger::AutoEdit, {}, 5000 + i);
        }
        QCOMPARE(store.listSnapshots(docKey).size(), quesail::LocalHistoryStore::kMaxSnapshotsPerDocument);
    }

    void computesAccurateLineDiff() {
        const auto diff = quesail::computeLocalHistoryDiff(
            QStringLiteral("SELECT id\nFROM orders\nWHERE status = 'old';"),
            QStringLiteral("SELECT id, total\nFROM orders\nWHERE status = 'new';\nLIMIT 10;"));
        QVERIFY(!diff.truncated);
        QVERIFY(diff.addedCount >= 2);
        QVERIFY(diff.removedCount >= 1);
    }
};

QTEST_MAIN(LocalHistoryStoreTest)
#include "local_history_store_test.moc"
