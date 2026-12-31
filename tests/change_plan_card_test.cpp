// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include <QtTest>

#include "ai_change_plan_bridge.hpp"
#include "change_plan_card.hpp"
#include "chrome_buttons.hpp"
#include "quesail/change_plan.hpp"
#include "quesail/database_storage_usage.hpp"
#include "quesail/i18n.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/pii_compliance_scanner.hpp"
#include "quesail/ui_theme.hpp"
#include "theme_style.hpp"

#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSignalSpy>
#include <QToolButton>
#include <QVBoxLayout>

using namespace quesail;
using namespace quesail::ui;

class ChangePlanCardTest final : public QObject {
    Q_OBJECT

private:
    static void populateSampleGraph(SemanticGraph &graph) {
        MetadataSnapshot snap;
        snap.key = QStringLiteral("cpc:p1");
        snap.profileId = QStringLiteral("p1");
        snap.database = QStringLiteral("app_db");
        snap.schema = QStringLiteral("public");
        snap.driver = DatabaseKind::PostgreSQL;

        MetadataObject users;
        users.kind = QStringLiteral("table");
        users.name = QStringLiteral("users");
        users.primaryKey = QStringList{QStringLiteral("id")};
        MetadataColumn uId;
        uId.name = QStringLiteral("id");
        uId.type = QStringLiteral("bigint");
        MetadataColumn uEmail;
        uEmail.name = QStringLiteral("email");
        uEmail.type = QStringLiteral("text");
        users.columns = QVector<MetadataColumn>{uId, uEmail};
        snap.objects.append(users);

        MetadataObject orders;
        orders.kind = QStringLiteral("table");
        orders.name = QStringLiteral("orders");
        MetadataColumn oId;
        oId.name = QStringLiteral("id");
        oId.type = QStringLiteral("bigint");
        MetadataColumn oUid;
        oUid.name = QStringLiteral("user_id");
        oUid.type = QStringLiteral("bigint");
        orders.columns = QVector<MetadataColumn>{oId, oUid};
        MetadataForeignKey fk;
        fk.name = QStringLiteral("fk_orders_user");
        fk.columns = QStringList{QStringLiteral("user_id")};
        fk.refTable = QStringLiteral("users");
        fk.refColumns = QStringList{QStringLiteral("id")};
        orders.foreignKeys.append(fk);
        snap.objects.append(orders);

        MetadataObject view;
        view.kind = QStringLiteral("view");
        view.name = QStringLiteral("v_users");
        view.definition = QStringLiteral("SELECT id, email FROM users");
        snap.objects.append(view);

        graph.ingestMetadataSnapshot(snap);
        graph.ingestSnapshotViewLineage(snap);

        DatabaseStorageSnapshot storage;
        storage.profileId = QStringLiteral("p1");
        storage.databaseScope = QStringLiteral("app_db");
        storage.schemaScope = QStringLiteral("public");
        StorageUsageItem item;
        item.database = QStringLiteral("app_db");
        item.schema = QStringLiteral("public");
        item.name = QStringLiteral("users");
        item.totalBytes = 120LL * 1024 * 1024;
        item.estimatedRows = 2000000;
        storage.tables.append(item);
        graph.attachStorageSnapshot(storage);

        ComplianceScanReport pii;
        pii.database = QStringLiteral("app_db");
        pii.schema = QStringLiteral("public");
        ComplianceFinding f;
        f.schema = QStringLiteral("public");
        f.table = QStringLiteral("users");
        f.column = QStringLiteral("email");
        f.kind = ComplianceFindingKind::Email;
        f.risk = ComplianceRiskLevel::High;
        f.matchedRows = 42;
        pii.findings.append(f);
        graph.attachComplianceReport(QStringLiteral("p1"), pii);
    }

private slots:
    void blockedPlanDisablesExecuteAndShowsDiagnostics() {
        ChangePlanCard card;

        // Case 1: syntax error
        ChangePlanRequest syntaxReq;
        syntaxReq.profileId = QStringLiteral("p1");
        syntaxReq.driver = DatabaseKind::PostgreSQL;
        syntaxReq.database = QStringLiteral("app_db");
        syntaxReq.schema = QStringLiteral("public");
        syntaxReq.sql = QStringLiteral("SELECT FROM WHERE;");
        syntaxReq.permission = AgentPermission::FullAccess;

        const ChangePlan syntaxPlan = verifyChangePlan(syntaxReq);
        QCOMPARE(syntaxPlan.verdict, ChangePlanVerdict::Blocked);
        card.setChangePlan(syntaxPlan);

        auto *verdictBadge = card.findChild<QLabel *>(QStringLiteral("changePlanVerdictBadge"));
        auto *approveBtn = card.findChild<QPushButton *>(QStringLiteral("changePlanApproveBtn"));
        auto *diagView = card.findChild<QPlainTextEdit *>(QStringLiteral("changePlanDiagView"));
        QVERIFY(verdictBadge);
        QVERIFY(approveBtn);
        QVERIFY(diagView);

        QCOMPARE(verdictBadge->text(), quesail::trText("禁止执行"));
        QCOMPARE(verdictBadge->property("badgeKind").toString(), QStringLiteral("danger"));
        QVERIFY(!approveBtn->isEnabled());
        QVERIFY(!diagView->isHidden());
        QVERIFY(!diagView->toPlainText().trimmed().isEmpty());

        QSignalSpy approveSpy(&card, &ChangePlanCard::approveAndExecuteRequested);
        approveBtn->click();
        QCOMPARE(approveSpy.count(), 0);

        // Case 2: ReadOnly policy denied
        ChangePlanRequest policyReq;
        policyReq.profileId = QStringLiteral("p1");
        policyReq.driver = DatabaseKind::PostgreSQL;
        policyReq.database = QStringLiteral("app_db");
        policyReq.schema = QStringLiteral("public");
        policyReq.sql = QStringLiteral("DELETE FROM users WHERE id = 1;");
        policyReq.permission = AgentPermission::ReadOnly;

        const ChangePlan policyPlan = verifyChangePlan(policyReq);
        QCOMPARE(policyPlan.verdict, ChangePlanVerdict::Blocked);
        card.setChangePlan(policyPlan);

        QCOMPARE(verdictBadge->text(), quesail::trText("禁止执行"));
        QCOMPARE(verdictBadge->property("badgeKind").toString(), QStringLiteral("danger"));
        QVERIFY(!approveBtn->isEnabled());
    }

    void needsApprovalDestructivePlanShowsImpactPiiLockAndEmitsApprove() {
        SemanticGraph graph;
        populateSampleGraph(graph);

        ChangePlanRequest req;
        req.profileId = QStringLiteral("p1");
        req.driver = DatabaseKind::PostgreSQL;
        req.database = QStringLiteral("app_db");
        req.schema = QStringLiteral("public");
        req.sql = QStringLiteral("DROP TABLE users;");
        req.permission = AgentPermission::FullAccess;
        req.requireWriteConfirmation = false;
        req.semanticGraph = &graph;

        const ChangePlan plan = verifyChangePlan(req);
        QCOMPARE(plan.verdict, ChangePlanVerdict::NeedsApproval);
        QCOMPARE(plan.riskTier, CapabilityRiskTier::Destructive);
        QVERIFY(plan.touchesSensitiveData);
        QVERIFY(plan.largeTableLockRisk);

        ChangePlanCard card;
        card.setChangePlan(plan);

        auto *verdictBadge = card.findChild<QLabel *>(QStringLiteral("changePlanVerdictBadge"));
        auto *riskBadge = card.findChild<QLabel *>(QStringLiteral("changePlanRiskBadge"));
        auto *piiBadge = card.findChild<QLabel *>(QStringLiteral("changePlanPiiBadge"));
        auto *largeTableBadge = card.findChild<QLabel *>(QStringLiteral("changePlanLargeTableBadge"));
        auto *impactLabel = card.findChild<QLabel *>(QStringLiteral("changePlanImpact"));
        auto *approveBtn = card.findChild<QPushButton *>(QStringLiteral("changePlanApproveBtn"));
        auto *copyRollbackBtn = card.findChild<QToolButton *>(QStringLiteral("changePlanCopyRollbackBtn"));

        QVERIFY(verdictBadge && riskBadge && piiBadge && largeTableBadge && impactLabel && approveBtn && copyRollbackBtn);

        QCOMPARE(verdictBadge->text(), quesail::trText("需要确认"));
        QCOMPARE(verdictBadge->property("badgeKind").toString(), QStringLiteral("warning"));
        QCOMPARE(riskBadge->text(), quesail::trText("高风险"));
        QCOMPARE(riskBadge->property("badgeKind").toString(), QStringLiteral("danger"));
        QVERIFY(!piiBadge->isHidden());
        QVERIFY(!largeTableBadge->isHidden());
        QVERIFY(!impactLabel->isHidden());
        QVERIFY(impactLabel->text().contains(QStringLiteral("v_users")) ||
                impactLabel->text().contains(QStringLiteral("orders")));
        QVERIFY(copyRollbackBtn->isHidden());
        QVERIFY(approveBtn->isEnabled());

        QSignalSpy approveSpy(&card, &ChangePlanCard::approveAndExecuteRequested);
        approveBtn->click();
        QCOMPARE(approveSpy.count(), 1);
        QCOMPARE(approveSpy.at(0).at(0).toString(), plan.sql);
    }

    void reversibleDdlPlanShowsRollbackRepairInfoAndEmitsCopySignals() {
        ChangePlanRequest req;
        req.profileId = QStringLiteral("p1");
        req.driver = DatabaseKind::PostgreSQL;
        req.database = QStringLiteral("app_db");
        req.schema = QStringLiteral("public");
        req.sql = QStringLiteral("CREATE TABLE audit_events (id INT);");
        req.permission = AgentPermission::FullAccess;
        req.requireWriteConfirmation = false;

        const ChangePlan plan = verifyChangePlan(req);
        QCOMPARE(plan.verdict, ChangePlanVerdict::NeedsApproval);
        QVERIFY(plan.rollbackReversible);
        QVERIFY(plan.rollbackSql.contains(QStringLiteral("DROP TABLE IF EXISTS audit_events"), Qt::CaseInsensitive));

        ChangePlanCard card;
        card.setChangePlan(plan);
        card.setRepairInfo(1, true);

        auto *verdictBadge = card.findChild<QLabel *>(QStringLiteral("changePlanVerdictBadge"));
        auto *rollbackBadge = card.findChild<QLabel *>(QStringLiteral("changePlanRollbackBadge"));
        auto *repairBadge = card.findChild<QLabel *>(QStringLiteral("changePlanRepairBadge"));
        auto *rollbackView = card.findChild<QPlainTextEdit *>(QStringLiteral("changePlanRollbackView"));
        auto *previewBtn = card.findChild<QToolButton *>(QStringLiteral("changePlanPreviewBtn"));
        auto *copySqlBtn = card.findChild<QToolButton *>(QStringLiteral("changePlanCopySqlBtn"));
        auto *copyRollbackBtn = card.findChild<QToolButton *>(QStringLiteral("changePlanCopyRollbackBtn"));
        auto *cancelBtn = card.findChild<QToolButton *>(QStringLiteral("changePlanCancelBtn"));

        QVERIFY(verdictBadge && rollbackBadge && repairBadge && rollbackView);
        QVERIFY(previewBtn && copySqlBtn && copyRollbackBtn && cancelBtn);

        QCOMPARE(verdictBadge->text(), quesail::trText("需要确认"));
        QCOMPARE(verdictBadge->property("badgeKind").toString(), QStringLiteral("warning"));
        QVERIFY(!rollbackBadge->isHidden());
        QCOMPARE(rollbackBadge->text(), quesail::trText("可回滚"));
        QVERIFY(!repairBadge->isHidden());
        QVERIFY(rollbackView->toPlainText().contains(QStringLiteral("DROP TABLE IF EXISTS audit_events"),
                                                     Qt::CaseInsensitive));
        QVERIFY(!copyRollbackBtn->isHidden());
        QVERIFY(copyRollbackBtn->isEnabled());

        QSignalSpy previewSpy(&card, &ChangePlanCard::previewSqlRequested);
        QSignalSpy copySqlSpy(&card, &ChangePlanCard::copySqlRequested);
        QSignalSpy copyRollbackSpy(&card, &ChangePlanCard::copyRollbackSqlRequested);
        QSignalSpy cancelSpy(&card, &ChangePlanCard::cancelled);

        previewBtn->click();
        copySqlBtn->click();
        copyRollbackBtn->click();
        cancelBtn->click();

        QCOMPARE(previewSpy.count(), 1);
        QCOMPARE(previewSpy.at(0).at(0).toString(), plan.sql);
        QCOMPARE(copySqlSpy.count(), 1);
        QCOMPARE(copySqlSpy.at(0).at(0).toString(), plan.sql);
        QCOMPARE(copyRollbackSpy.count(), 1);
        QCOMPARE(copyRollbackSpy.at(0).at(0).toString(), plan.rollbackSql);
        QCOMPARE(cancelSpy.count(), 1);

        // Also verify a read-only SELECT renders Ready / 允许执行
        ChangePlanRequest readReq = req;
        readReq.sql = QStringLiteral("SELECT 1;");
        readReq.permission = AgentPermission::ReadOnly;
        const ChangePlan readPlan = verifyChangePlan(readReq);
        QCOMPARE(readPlan.verdict, ChangePlanVerdict::Ready);
        card.setRepairInfo(0, false);
        card.setChangePlan(readPlan);
        QCOMPARE(verdictBadge->text(), quesail::trText("允许执行"));
        QCOMPARE(verdictBadge->property("badgeKind").toString(), QStringLiteral("success"));
        QVERIFY(repairBadge->isHidden());
    }

    void themeSwitchRefreshesAcrossAllBuiltinThemes() {
        ChangePlanCard card;
        ChangePlanRequest req;
        req.profileId = QStringLiteral("p1");
        req.driver = DatabaseKind::PostgreSQL;
        req.database = QStringLiteral("app_db");
        req.schema = QStringLiteral("public");
        req.sql = QStringLiteral("SELECT id FROM theme_probe;");
        req.permission = AgentPermission::ReadOnly;
        card.setChangePlan(verifyChangePlan(req));

        const QString originalTheme = quesail::currentThemeId();
        const QStringList themes = quesail::builtinThemeIds();
        QVERIFY(themes.size() >= 4);
        for (int i = 0; i < int(themes.size()); ++i) {
            quesail::setCurrentThemeId(themes.at(i));
            quesail::ui::applyTheme(&card, quesail::activeThemeSpec());
            quesail::ui::notifyThemeRefreshes();
            QCOMPARE(quesail::currentThemeId(), themes.at(i));
            QVERIFY(card.changePlan().verdict == ChangePlanVerdict::Ready);
        }
        quesail::setCurrentThemeId(originalTheme);
    }

    void aiChangePlanBridgeAutoShowsDdlAndTogglesReadOnly() {
        SemanticGraph graph;
        populateSampleGraph(graph);

        AiChangePlanInput selectInput;
        selectInput.profileId = QStringLiteral("p1");
        selectInput.driver = DatabaseKind::PostgreSQL;
        selectInput.database = QStringLiteral("app_db");
        selectInput.schema = QStringLiteral("public");
        selectInput.sql = QStringLiteral("SELECT 1;");
        selectInput.semanticGraph = &graph;

        const ChangePlan selectPlan = evaluateAiSqlChangePlan(selectInput);
        QVERIFY(!shouldAutoShowChangePlanCard(selectPlan));

        // A query touching a large/PII table in SemanticGraph auto-shows the card
        AiChangePlanInput piiSelectInput = selectInput;
        piiSelectInput.sql = QStringLiteral("SELECT id FROM users;");
        QVERIFY(shouldAutoShowChangePlanCard(evaluateAiSqlChangePlan(piiSelectInput)));

        QWidget selectContainer;
        auto *selectLayout = new QVBoxLayout(&selectContainer);
        auto *selectActions = new QHBoxLayout();
        selectLayout->addLayout(selectActions);
        attachAiChangePlanUi(selectLayout, selectActions, selectInput, {}, &selectContainer);

        auto *inspectBtn = selectContainer.findChild<QPushButton *>(QStringLiteral("aiChangePlanInspect"));
        QVERIFY(inspectBtn);
        QVERIFY(!selectContainer.findChild<ChangePlanCard *>());
        inspectBtn->setChecked(true);
        auto *toggledCard = selectContainer.findChild<ChangePlanCard *>();
        QVERIFY(toggledCard);
        QVERIFY(!toggledCard->isHidden());

        // DDL auto-shows card with impact and fires approve/preview callbacks
        AiChangePlanInput ddlInput = selectInput;
        ddlInput.sql = QStringLiteral("DROP TABLE users;");
        const ChangePlan ddlPlan = evaluateAiSqlChangePlan(ddlInput);
        QVERIFY(shouldAutoShowChangePlanCard(ddlPlan));

        QString approvedSql;
        QString previewedSql;
        AiChangePlanCardCallbacks callbacks;
        callbacks.approveAndExecute = [&approvedSql](const QString &s) { approvedSql = s; };
        callbacks.previewSql = [&previewedSql](const QString &s) { previewedSql = s; };

        QWidget ddlContainer;
        auto *ddlLayout = new QVBoxLayout(&ddlContainer);
        attachAiChangePlanUi(ddlLayout, nullptr, ddlInput, callbacks, &ddlContainer);

        auto *ddlCard = ddlContainer.findChild<ChangePlanCard *>();
        QVERIFY(ddlCard);
        auto *impactLabel = ddlCard->findChild<QLabel *>(QStringLiteral("changePlanImpact"));
        QVERIFY(impactLabel && !impactLabel->isHidden());
        auto *approveBtn = ddlCard->findChild<QPushButton *>(QStringLiteral("changePlanApproveBtn"));
        auto *previewBtn = ddlCard->findChild<QToolButton *>(QStringLiteral("changePlanPreviewBtn"));
        QVERIFY(approveBtn && previewBtn);
        approveBtn->click();
        previewBtn->click();
        QCOMPARE(approvedSql, ddlInput.sql);
        QCOMPARE(previewedSql, ddlInput.sql);
    }

    void aiReviewCardEmbedsChangePlanWhilePreservingLegacyButtons() {
        QFrame reviewFrame;
        auto *layout = new QVBoxLayout(&reviewFrame);
        auto *legacyRow = new QHBoxLayout();
        auto *rejectBtn = new QPushButton(QStringLiteral("reject"), &reviewFrame);
        rejectBtn->setObjectName(QStringLiteral("aiSqlReject"));
        auto *confirmBtn = new QPushButton(QStringLiteral("confirm"), &reviewFrame);
        confirmBtn->setObjectName(QStringLiteral("aiSqlConfirm"));
        legacyRow->addWidget(rejectBtn);
        legacyRow->addWidget(confirmBtn);
        layout->addLayout(legacyRow);

        QSignalSpy confirmSpy(confirmBtn, &QPushButton::clicked);
        QSignalSpy rejectSpy(rejectBtn, &QPushButton::clicked);

        AiChangePlanInput input;
        input.profileId = QStringLiteral("p1");
        input.driver = DatabaseKind::PostgreSQL;
        input.database = QStringLiteral("app_db");
        input.schema = QStringLiteral("public");
        input.sql = QStringLiteral("CREATE TABLE review_probe (id INT);");

        AiChangePlanCardCallbacks callbacks;
        callbacks.approveAndExecute = [confirmBtn](const QString &) { confirmBtn->click(); };
        callbacks.cancelled = [rejectBtn]() { rejectBtn->click(); };

        embedReviewChangePlanCard(&reviewFrame, input, callbacks);

        auto *embedded = reviewFrame.findChild<ChangePlanCard *>();
        QVERIFY(embedded);
        QVERIFY(reviewFrame.findChild<QPushButton *>(QStringLiteral("aiSqlConfirm")) == confirmBtn);
        QVERIFY(reviewFrame.findChild<QPushButton *>(QStringLiteral("aiSqlReject")) == rejectBtn);

        embedded->findChild<QPushButton *>(QStringLiteral("changePlanApproveBtn"))->click();
        embedded->findChild<QToolButton *>(QStringLiteral("changePlanCancelBtn"))->click();
        QCOMPARE(confirmSpy.count(), 1);
        QCOMPARE(rejectSpy.count(), 1);
    }

    void aiSemanticGraphRagExtractsBoundedSubgraphForSql() {
        SemanticGraph graph;
        populateSampleGraph(graph);

        const QJsonObject rag = buildAiSemanticGraphRagJson(
            &graph, QStringLiteral("p1"), DatabaseKind::PostgreSQL,
            QStringLiteral("app_db"), QStringLiteral("public"),
            QStringLiteral("SELECT id, email FROM users;"), {}, {});
        QVERIFY(!rag.isEmpty());
        QVERIFY(rag.contains(QStringLiteral("nodes")));
        QVERIFY(rag.value(QStringLiteral("nodes")).toArray().size() >= 1);

        // Null graph safely yields empty JSON
        const QJsonObject empty = buildAiSemanticGraphRagJson(
            nullptr, QStringLiteral("p1"), DatabaseKind::PostgreSQL,
            QStringLiteral("app_db"), QStringLiteral("public"),
            QStringLiteral("SELECT id FROM users;"), {}, {});
        QVERIFY(empty.isEmpty());
    }
};

QTEST_MAIN(ChangePlanCardTest)
#include "change_plan_card_test.moc"
