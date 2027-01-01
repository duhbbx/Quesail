// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QTemporaryDir>
#include <QtTest>

#include "quesail/ai_skills.hpp"
#include "quesail/change_plan_audit.hpp"
#include "quesail/local_store.hpp"

using namespace quesail;

class AiModuleBoundaryTest final : public QObject {
    Q_OBJECT

private slots:
    void aiSkillsAndChangePlanAuditLinkFromStandaloneTarget() {
        QVector<AiSkill> emptySkills;
        QCOMPARE(aiSkillCatalog(emptySkills).size(), 0);
        const QStringList roots = defaultAiSkillRoots();
        QVERIFY(roots.size() >= 0);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        LocalStore store(localStorePath(dir.path()));

        ChangePlanAuditEntry entry;
        entry.entryId = QStringLiteral("ai-boundary-audit-1");
        entry.timestampMs = 1700000000000LL;
        entry.profileId = QStringLiteral("og-boundary");
        entry.driver = DatabaseKind::OpenGauss;
        entry.verdict = ChangePlanVerdict::Ready;
        entry.outcome = ChangePlanAuditOutcome::ApprovedAndExecuted;
        entry.sql = QStringLiteral("SELECT 1;");
        entry.summary = QStringLiteral("Boundary link check");

        QString err;
        QVERIFY2(appendChangePlanAuditEntry(store, entry, &err), qPrintable(err));

        const auto loaded = loadChangePlanAuditEntries(store, entry.profileId, 10);
        QCOMPARE(int(loaded.size()), 1);
        QCOMPARE(loaded.at(0).entryId, entry.entryId);
        QVERIFY(verifyChangePlanAuditChain(loaded));
    }
};

QTEST_MAIN(AiModuleBoundaryTest)
#include "ai_module_boundary_test.moc"
