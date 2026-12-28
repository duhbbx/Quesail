// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/automation_pipeline.hpp"
#include "quesail/database.hpp"

#include <QFile>
#include <QTemporaryDir>
#include <QtTest>

class AutomationOrchestrationTest final : public QObject {
    Q_OBJECT

private slots:
    void substitutesVariablesAndSerializesNewFields() {
        QMap<QString, QString> vars;
        vars.insert(QStringLiteral("env"), QStringLiteral("staging"));
        vars.insert(QStringLiteral("limit"), QStringLiteral("50"));
        const QString expanded = quesail::substitutePipelineVariables(
            QStringLiteral("SELECT * FROM {{env}}_orders LIMIT {{limit}} -- keep {{unknown}}"), vars);
        QCOMPARE(expanded, QStringLiteral("SELECT * FROM staging_orders LIMIT 50 -- keep {{unknown}}"));

        quesail::AutomationPipeline p;
        p.id = QStringLiteral("p-demo");
        p.name = QStringLiteral("Nightly Check");
        p.scheduleCron = QStringLiteral("0 2 * * *");
        p.variables.insert(QStringLiteral("env"), QStringLiteral("prod"));

        quesail::AutomationStep s1;
        s1.id = QStringLiteral("s1");
        s1.name = QStringLiteral("Verify");
        s1.kind = quesail::AutomationStepKind::RunSqlScript;
        s1.connectionId = QStringLiteral("conn1");
        s1.sqlOrPath = QStringLiteral("SELECT 1;");

        quesail::AutomationStep s2;
        s2.id = QStringLiteral("s2");
        s2.name = QStringLiteral("Alert");
        s2.kind = quesail::AutomationStepKind::WebhookNotify;
        s2.dependsOnStepId = QStringLiteral("s1");
        s2.runCondition = quesail::AutomationStepCondition::OnFailure;
        s2.webhookUrl = QStringLiteral("https://hooks.example.com/notify");
        s2.sqlOrPath = QStringLiteral("Step s1 status={{step.s1.status}}");
        p.steps = QVector<quesail::AutomationStep>{s1, s2};

        const auto json = quesail::serializeAutomationPipeline(p);
        const auto parsed = quesail::parseAutomationPipeline(json);
        QCOMPARE(parsed, p);

        const QString cli = quesail::buildAutomationCliCommand(QStringLiteral("nightly.json"), p, true);
        QVERIFY(cli.contains(QStringLiteral("quesail-cli pipeline --file \"nightly.json\"")));
        QVERIFY(cli.contains(QStringLiteral("--var \"env=prod\"")));

        const QString gha = quesail::buildAutomationGithubActionsYaml(QStringLiteral("nightly.json"), p);
        QVERIFY(gha.contains(QStringLiteral("cron: \"0 2 * * *\"")));
        QVERIFY(gha.contains(QStringLiteral("--validate")));
    }

    void validatesDependenciesAndWebhookUrl() {
        quesail::AutomationPipeline p;
        p.name = QStringLiteral("Invalid");

        quesail::AutomationStep s1;
        s1.id = QStringLiteral("s1");
        s1.kind = quesail::AutomationStepKind::RunSqlScript;
        s1.connectionId = QStringLiteral("db1");
        s1.sqlOrPath = QStringLiteral("SELECT 1;");
        s1.dependsOnStepId = QStringLiteral("s2"); // Forward dependency!

        quesail::AutomationStep s2;
        s2.id = QStringLiteral("s2");
        s2.kind = quesail::AutomationStepKind::WebhookNotify;
        s2.webhookUrl = QStringLiteral("ftp://bad.example.com");

        p.steps = QVector<quesail::AutomationStep>{s1, s2};
        const auto res = quesail::validateAutomationPipeline(p);
        QVERIFY(!res.valid);
        QVERIFY(res.issues.size() >= 2);
    }

    void dryRunAndConditionalSqliteChain() {
        QTemporaryDir tmp;
        QVERIFY(tmp.isValid());
        quesail::ConnectionProfile profile;
        profile.id = QStringLiteral("sqlite-auto");
        profile.name = QStringLiteral("Local SQLite");
        profile.driver = quesail::DatabaseKind::SQLite;
        profile.database = tmp.filePath(QStringLiteral("auto.db"));
        { QFile seed(profile.database); QVERIFY(seed.open(QIODevice::WriteOnly)); }

        auto resolver = [&](const QString &id, quesail::ConnectionProfile &out) -> bool {
            if (id == profile.id) { out = profile; return true; }
            return false;
        };

        quesail::AutomationPipeline p;
        p.name = QStringLiteral("SQLite Conditional");
        p.stopOnError = true;

        quesail::AutomationStep okStep;
        okStep.id = QStringLiteral("init");
        okStep.name = QStringLiteral("Init");
        okStep.kind = quesail::AutomationStepKind::RunSqlScript;
        okStep.connectionId = profile.id;
        okStep.sqlOrPath = QStringLiteral("CREATE TABLE {{tbl}}(id INTEGER PRIMARY KEY);");

        quesail::AutomationStep failStep;
        failStep.id = QStringLiteral("bad");
        failStep.name = QStringLiteral("Bad");
        failStep.kind = quesail::AutomationStepKind::RunSqlScript;
        failStep.connectionId = profile.id;
        failStep.sqlOrPath = QStringLiteral("SELECT * FROM missing_table_xyz;");

        quesail::AutomationStep onFailDry;
        onFailDry.id = QStringLiteral("recover");
        onFailDry.name = QStringLiteral("Recover");
        onFailDry.kind = quesail::AutomationStepKind::RunSqlScript;
        onFailDry.connectionId = profile.id;
        onFailDry.dependsOnStepId = QStringLiteral("bad");
        onFailDry.runCondition = quesail::AutomationStepCondition::OnFailure;
        onFailDry.sqlOrPath = QStringLiteral("INSERT INTO {{tbl}} VALUES (1);");

        p.steps = QVector<quesail::AutomationStep>{okStep, failStep, onFailDry};

        QMap<QString, QString> overrides;
        overrides.insert(QStringLiteral("tbl"), QStringLiteral("items"));

        const auto dry = quesail::runAutomationPipelineWithOptions(p, resolver, overrides, true);
        QVERIFY(dry.success);
        QCOMPARE(dry.stepReports.size(), 3);
        QVERIFY(!dry.stepReports.at(0).skipped);
        QVERIFY(dry.stepReports.at(2).skipped); // OnFailure skipped when dry-run upstream succeeds

        const auto real = quesail::runAutomationPipelineWithOptions(p, resolver, overrides, false);
        QVERIFY(!real.success);
        QCOMPARE(real.stepReports.size(), 3);
        QVERIFY(real.stepReports.at(0).success);
        QVERIFY(!real.stepReports.at(1).success);
        QVERIFY(real.stepReports.at(2).success); // Failure handler ran!
        QVERIFY(!real.stepReports.at(2).skipped);
    }
};

QTEST_MAIN(AutomationOrchestrationTest)
#include "automation_orchestration_test.moc"
