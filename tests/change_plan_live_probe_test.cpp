// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>
#include <QFile>
#include <QTemporaryDir>

#include "quesail/change_plan.hpp"
#include "quesail/change_plan_audit.hpp"
#include "quesail/database.hpp"
#include "quesail/local_store.hpp"

using namespace quesail;

class ChangePlanLiveProbeTest final : public QObject {
    Q_OBJECT

private slots:
    void liveExplainProbeDetectsFullTableScanOnSqlite() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ConnectionProfile profile;
        profile.id = QStringLiteral("sqlite-explain");
        profile.driver = DatabaseKind::SQLite;
        profile.database = dir.filePath(QStringLiteral("probe.db"));
        {
            QFile seed(profile.database);
            QVERIFY(seed.open(QIODevice::WriteOnly));
        }

        auto db = connectDatabase(profile);
        QVERIFY(db != nullptr);
        QueryLimits limits;
        limits.maxRows = 100;
        const auto createRes = db->execute(
            QStringLiteral("CREATE TABLE items(id INTEGER PRIMARY KEY, name TEXT, qty INTEGER)"),
            limits, cancellation());
        QVERIFY(createRes.error.isEmpty());

        ChangePlanRequest req;
        req.profileId = profile.id;
        req.driver = DatabaseKind::SQLite;
        req.database = profile.database;
        req.sql = QStringLiteral("SELECT id, name FROM items WHERE name = 'foo'");
        req.permission = AgentPermission::ReadOnly;
        req.liveExplainProbe = [&db](DatabaseKind driver, const QString &stmtSql) {
            return runLiveExplainProbe(*db, driver, stmtSql);
        };

        const ChangePlan plan = verifyChangePlan(req);
        QVERIFY(plan.compilerPassed);
        QVERIFY(plan.explainProbe.attempted);
        QVERIFY(plan.explainProbe.succeeded);
        QVERIFY(plan.explainProbe.fullTableScan);
        QVERIFY(!plan.explainProbe.explainSql.isEmpty());
        QVERIFY(plan.toJson().contains(QStringLiteral("explainProbe")));
        QVERIFY(plan.warningCount() >= 1);

        // Using primary key lookup should avoid full table scan.
        req.sql = QStringLiteral("SELECT id, name FROM items WHERE id = 1");
        const ChangePlan indexedPlan = verifyChangePlan(req);
        QVERIFY(indexedPlan.explainProbe.attempted);
        QVERIFY(indexedPlan.explainProbe.succeeded);
        QVERIFY(!indexedPlan.explainProbe.fullTableScan);
    }

    void repairFeedbackAndSelfCorrectionLoop() {
        ChangePlanRequest req;
        req.profileId = QStringLiteral("p1");
        req.driver = DatabaseKind::PostgreSQL;
        req.sql = QStringLiteral("SELEC * FORM users");
        req.permission = AgentPermission::ReadOnly;

        const ChangePlanRepairResult result = verifyAndRepairChangePlan(
            req,
            [](const ChangePlan &failed, int attempt) -> std::optional<QString> {
                const QString fb = formatChangePlanRepairFeedback(failed);
                if (!fb.contains(QLatin1String("Original SQL")))
                    return std::nullopt;
                if (attempt == 1)
                    return QStringLiteral("SELECT * FROM users");
                return std::nullopt;
            },
            2);
        QCOMPARE(result.repairAttempts, 1);
        QVERIFY(result.repaired);
        QVERIFY(result.finalPlan.compilerPassed);
        QCOMPARE(result.finalPlan.verdict, ChangePlanVerdict::Ready);
    }

    void hashChainedAuditLedgerPersistsRedactsAndDetectsTamper() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        LocalStore store(localStorePath(dir.path()));

        ChangePlanAuditEntry e1;
        e1.profileId = QStringLiteral("prod-1");
        e1.database = QStringLiteral("app");
        e1.driver = DatabaseKind::MySQL;
        e1.actor = QStringLiteral("desktop-ai");
        e1.verdict = ChangePlanVerdict::NeedsApproval;
        e1.riskTier = CapabilityRiskTier::Destructive;
        e1.outcome = ChangePlanAuditOutcome::ApprovedAndExecuted;
        e1.sql = QStringLiteral("ALTER USER 'bob'@'%' IDENTIFIED BY 'SuperSecret123!'");
        e1.rollbackSql = QStringLiteral("-- manual");
        e1.summary = QStringLiteral("User credential rotation");
        QVERIFY(appendChangePlanAuditEntry(store, e1));

        ChangePlanAuditEntry e2;
        e2.profileId = QStringLiteral("prod-1");
        e2.database = QStringLiteral("app");
        e2.driver = DatabaseKind::MySQL;
        e2.actor = QStringLiteral("desktop-ai");
        e2.verdict = ChangePlanVerdict::Ready;
        e2.riskTier = CapabilityRiskTier::ReadOnly;
        e2.outcome = ChangePlanAuditOutcome::ApprovedAndExecuted;
        e2.sql = QStringLiteral("SELECT 1");
        QVERIFY(appendChangePlanAuditEntry(store, e2));

        QVector<ChangePlanAuditEntry> loaded = loadChangePlanAuditEntries(store);
        QCOMPARE(int(loaded.size()), 2);
        QVERIFY(!loaded.at(0).sql.contains(QLatin1String("SuperSecret123!")));
        QVERIFY(loaded.at(0).sql.contains(QLatin1String("***REDACTED***")));
        QCOMPARE(loaded.at(0).prevHash, QStringLiteral("GENESIS"));
        QCOMPARE(loaded.at(1).prevHash, loaded.at(0).entryHash);

        int broken = -1;
        QVERIFY(verifyChangePlanAuditChain(loaded, &broken));
        QCOMPARE(broken, -1);

        // Tamper with first entry SQL and verify chain breaks at index 0.
        loaded[0].sql = QStringLiteral("DROP DATABASE app");
        QVERIFY(!verifyChangePlanAuditChain(loaded, &broken));
        QCOMPARE(broken, 0);
    }
};

QTEST_MAIN(ChangePlanLiveProbeTest)
#include "change_plan_live_probe_test.moc"
