#include "quesail/migration_agent.hpp"
#include "quesail/migration_engine.hpp"
#include "quesail/migration_memory.hpp"
#include "quesail/migration_task.hpp"
#include "data_transfer_pane.hpp"
#include "migration_copilot_panel.hpp"
#include "migration_report_pdf.hpp"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QLineEdit>
#include <QMutex>
#include <QMutexLocker>
#include <QPlainTextEdit>
#include <QProcess>
#include <QSpinBox>
#include <QTemporaryDir>
#include <QTest>
#include <QToolButton>

namespace {

quesail::MigrationTaskPlan buildSamplePlan(const QString &taskId) {
    quesail::MigrationTaskPlan plan;
    plan.taskId = taskId;
    plan.sourceSchemas = {QStringLiteral("sales")};
    plan.targetSchema = QStringLiteral("testaaa");

    quesail::MigrationObjectPlan customers;
    customers.objectKey = QStringLiteral("table:sales:customers");
    customers.schema = QStringLiteral("sales");
    customers.name = QStringLiteral("customers");
    customers.targetName = QStringLiteral("CUSTOMERS");
    customers.kind = quesail::MigrationObjectKind::Table;
    customers.sourceDdl = QStringLiteral("CREATE TABLE [sales].[customers] (id INT NOT NULL, created_at DATETIME DEFAULT (getdate()))");
    customers.convertedDdl = QStringLiteral("CREATE TABLE \"testaaa\".\"CUSTOMERS\" (\"ID\" INT NOT NULL, \"CREATED_AT\" DATETIME DEFAULT (getdate()))");
    customers.disposition = quesail::ConversionDisposition::Compatible;
    customers.allowAiSuggestion = true;
    plan.objects.push_back(customers);

    quesail::MigrationObjectPlan cci;
    cci.objectKey = QStringLiteral("index:sales:order_archive:cci_order_archive");
    cci.schema = QStringLiteral("sales");
    cci.name = QStringLiteral("cci_order_archive");
    cci.targetName = QStringLiteral("CCI_ORDER_ARCHIVE");
    cci.kind = quesail::MigrationObjectKind::Index;
    cci.disposition = quesail::ConversionDisposition::Skippable;
    cci.indexStorageKind = quesail::IndexStorageType::ColumnStore;
    cci.allowAiSuggestion = false;
    plan.objects.push_back(cci);

    return plan;
}

} // namespace

class MigrationAgentTest final : public QObject {
    Q_OBJECT

private slots:
    void testMemoryPersistenceAndInterruptionReload() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString taskDir = dir.filePath(QStringLiteral("tasks"));
        const QString taskId = QStringLiteral("task_mem_reload_1");

        quesail::MigrationTaskRecord task;
        task.taskId = taskId;
        task.title = QStringLiteral("PersistTest");
        task.sourceDriver = quesail::DatabaseKind::SQLServer;
        task.targetDriver = quesail::DatabaseKind::Dameng;
        task.sourceSchemas = {QStringLiteral("sales")};
        task.targetSchema = QStringLiteral("testaaa");
        task.sourcePortrait.version = QStringLiteral("16.0");
        task.sourcePortrait.charset = QStringLiteral("UTF8");
        task.targetPortrait.charset = QStringLiteral("UTF8");

        const auto plan = buildSamplePlan(taskId);

        quesail::MigrationTaskMemory mem;
        mem.taskId = taskId;
        mem.autonomyMode = quesail::MigrationAiAutonomyMode::GuardedAutoHeal;
        mem.maxAutoRetryRounds = 3;
        quesail::syncMigrationMemoryL1(mem, task, &plan);
        quesail::upsertMemoryDecision(mem, {
            QStringLiteral("dec_skip_cci"),
            QStringLiteral("index:columnstore"),
            QStringLiteral("skip_with_warning"),
            QStringLiteral("DM8 无等价聚集列存储索引"),
            {},
            true
        });
        quesail::recordVerifiedRewriteRule(mem, {
            QStringLiteral("rule_getdate"),
            QStringLiteral("S4"),
            QStringLiteral("DM_DEFAULT"),
            QStringLiteral("sig_default"),
            quesail::MigrationErrorCategory::Syntax,
            QStringLiteral("DEFAULT (getdate())"),
            QStringLiteral("DEFAULT SYSDATE"),
            QStringLiteral("DM8 使用 SYSDATE 代替 getdate()"),
            false,
            {},
            1,
            {},
            true
        }, QStringLiteral("table:sales:customers"));

        quesail::MigrationAttemptEntry failedAttempt;
        failedAttempt.stepId = QStringLiteral("S4");
        failedAttempt.phase = quesail::MigrationPhase::SchemaCreate;
        failedAttempt.errorCategory = quesail::MigrationErrorCategory::Syntax;
        failedAttempt.errorCode = QStringLiteral("DM_ERR_2007");
        failedAttempt.errorMessage = QStringLiteral("对象[CREATED_AT]DEFAULT约束表达式无效");
        failedAttempt.triedSqlPreview = QStringLiteral("CREATE TABLE \"testaaa\".\"CUSTOMERS\" (\"CREATED_AT\" DATETIME DEFAULT (getdate()))");
        failedAttempt.outcome = QStringLiteral("failed");
        failedAttempt.rejectedHypothesis = QStringLiteral("保留 getdate()");
        quesail::recordMigrationAttempt(mem, QStringLiteral("table:sales:customers"), failedAttempt);
        quesail::appendCopilotMessage(mem, {QStringLiteral("user"), {}, QStringLiteral("S4"), {}, QStringLiteral("为何失败?")});

        QString saveErr;
        QVERIFY2(quesail::saveMigrationMemory(taskDir, mem, &saveErr), qPrintable(saveErr));
        QVERIFY(QFile::exists(quesail::migrationMemoryFilePath(taskDir, taskId)));

        // Reload fresh after simulated crash/restart
        quesail::MigrationTaskMemory reloaded;
        QVERIFY(quesail::loadMigrationMemory(taskDir, taskId, reloaded));
        QCOMPARE(reloaded.autonomyMode, quesail::MigrationAiAutonomyMode::GuardedAutoHeal);
        QCOMPARE(reloaded.maxAutoRetryRounds, 3);
        QCOMPARE(reloaded.l1Facts.schemaMappings.value(QStringLiteral("sales")), QStringLiteral("testaaa"));
        QCOMPARE(reloaded.l1Facts.confirmedDecisions.size(), 1);
        QCOMPARE(reloaded.l2VerifiedRules.size(), 1);
        QCOMPARE(reloaded.l3Attempts.value(QStringLiteral("table:sales:customers")).size(), 1);
        QCOMPARE(reloaded.chatHistory.size(), 1);

        QVERIFY(quesail::hasTriedMigrationSql(
            reloaded, QStringLiteral("table:sales:customers"),
            QStringLiteral("  CREATE TABLE \"testaaa\".\"CUSTOMERS\"  (\"CREATED_AT\" DATETIME DEFAULT (getdate()))  ")));

        const auto ctx = quesail::buildMigrationPromptContext(
            reloaded, QStringLiteral("S4"), QStringLiteral("table:sales:customers"), &plan, 2048);
        QVERIFY(ctx.formattedPrompt.contains(QStringLiteral("skip_with_warning")));
        QVERIFY(ctx.formattedPrompt.contains(QStringLiteral("DEFAULT SYSDATE")));
        QVERIFY(ctx.formattedPrompt.contains(QStringLiteral("保留 getdate()")));
        QVERIFY(ctx.estimatedTokens <= 2048);
    }

    void testSafetyGuardRedlinesAndCompilerPrecheck() {
        quesail::MigrationTaskMemory mem;
        mem.taskId = QStringLiteral("task_guard");
        quesail::MigrationAttemptEntry prior;
        prior.triedSqlPreview = QStringLiteral("CREATE TABLE \"testaaa\".\"CUSTOMERS\" (\"ID\" INT)");
        prior.outcome = QStringLiteral("failed");
        quesail::recordMigrationAttempt(mem, QStringLiteral("table:sales:customers"), prior);

        // 1. Comment-only SQL blocked
        {
            const auto g = quesail::validateMigrationAiCandidate(
                QStringLiteral("-- only a comment\n/* skipped */"),
                quesail::DatabaseKind::Dameng, quesail::MigrationObjectKind::Table,
                QStringLiteral("CUSTOMERS"), quesail::ConversionDisposition::Compatible, true);
            QVERIFY(!g.allowed);
        }

        // 2. Skippable physical storage (CCI) blocked
        {
            const auto g = quesail::validateMigrationAiCandidate(
                QStringLiteral("CREATE INDEX \"IDX_ARCHIVE\" ON \"testaaa\".\"ORDER_ARCHIVE\" (\"ID\")"),
                quesail::DatabaseKind::Dameng, quesail::MigrationObjectKind::Index,
                QStringLiteral("IDX_ARCHIVE"), quesail::ConversionDisposition::Skippable, false);
            QVERIFY(!g.allowed);
        }

        // 3. Global destructive statements blocked
        {
            const auto g = quesail::validateMigrationAiCandidate(
                QStringLiteral("DROP DATABASE prod_db;"),
                quesail::DatabaseKind::Dameng, quesail::MigrationObjectKind::Table,
                QStringLiteral("CUSTOMERS"), quesail::ConversionDisposition::Compatible, true);
            QVERIFY(!g.allowed);
        }

        // 4. Dropping unrelated table blocked
        {
            const auto g = quesail::validateMigrationAiCandidate(
                QStringLiteral("DROP TABLE \"testaaa\".\"ORDERS\"; CREATE TABLE \"testaaa\".\"CUSTOMERS\" (\"ID\" INT);"),
                quesail::DatabaseKind::Dameng, quesail::MigrationObjectKind::Table,
                QStringLiteral("CUSTOMERS"), quesail::ConversionDisposition::Compatible, true);
            QVERIFY(!g.allowed);
        }

        // 5. Duplicate failed candidate blocked
        {
            const auto g = quesail::validateMigrationAiCandidate(
                QStringLiteral("CREATE TABLE \"testaaa\".\"CUSTOMERS\" (\"ID\" INT)"),
                quesail::DatabaseKind::Dameng, quesail::MigrationObjectKind::Table,
                QStringLiteral("CUSTOMERS"), quesail::ConversionDisposition::Compatible, true,
                &mem, QStringLiteral("table:sales:customers"));
            QVERIFY(!g.allowed);
            QVERIFY(g.duplicateAttempt);
        }

        // 6. Local compiler syntax pre-check catches malformed CREATE TABLE SQL
        {
            const auto g = quesail::validateMigrationAiCandidate(
                QStringLiteral("CREATE TABLE \"testaaa\".\"CUSTOMERS\" ((("),
                quesail::DatabaseKind::PostgreSQL, quesail::MigrationObjectKind::Table,
                QStringLiteral("CUSTOMERS"), quesail::ConversionDisposition::Compatible, true);
            QVERIFY(g.syntaxChecked);
            QVERIFY(!g.allowed);
        }

        // 7. Clean target DDL passes guard and local compiler pre-check
        {
            const auto g = quesail::validateMigrationAiCandidate(
                QStringLiteral("CREATE TABLE \"testaaa\".\"CUSTOMERS\" (\"ID\" INT NOT NULL PRIMARY KEY, \"CREATED_AT\" TIMESTAMP DEFAULT CURRENT_TIMESTAMP)"),
                quesail::DatabaseKind::PostgreSQL, quesail::MigrationObjectKind::Table,
                QStringLiteral("CUSTOMERS"), quesail::ConversionDisposition::Compatible, true,
                &mem, QStringLiteral("table:sales:customers"));
            QVERIFY2(g.allowed, qPrintable(g.blockedReasons.join(QStringLiteral("; "))));
        }
    }

    void testErrorClusteringDeduplicatesTenObjectsIntoOneLlmCall() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString taskDir = dir.filePath(QStringLiteral("tasks"));

        quesail::MigrationTaskPlan plan;
        plan.taskId = QStringLiteral("task_cluster_10");
        QVector<quesail::MigrationErrorRecord> errors;

        for (int i = 0; i < 10; ++i) {
            quesail::MigrationObjectPlan obj;
            obj.objectKey = QStringLiteral("table:sales:t_%1").arg(i);
            obj.schema = QStringLiteral("sales");
            obj.name = QStringLiteral("t_%1").arg(i);
            obj.targetName = QStringLiteral("T_%1").arg(i);
            obj.kind = quesail::MigrationObjectKind::Table;
            obj.disposition = quesail::ConversionDisposition::Compatible;
            obj.allowAiSuggestion = true;
            obj.convertedDdl = QStringLiteral("CREATE TABLE \"testaaa\".\"T_%1\" (\"ID\" INT NOT NULL, \"CREATED_AT\" DATETIME DEFAULT (getdate()))").arg(i);
            plan.objects.push_back(obj);

            quesail::MigrationErrorRecord err;
            err.stepId = QStringLiteral("S4");
            err.objectKey = obj.objectKey;
            err.schema = QStringLiteral("sales");
            err.objectName = obj.name;
            err.kind = quesail::MigrationObjectKind::Table;
            err.phase = quesail::MigrationPhase::SchemaCreate;
            err.category = quesail::MigrationErrorCategory::Syntax;
            err.errorCode = QStringLiteral("DM_DEFAULT_ERR");
            err.rawMessage = QStringLiteral("第 %1 行附近出现错误: 对象[CREATED_AT]DEFAULT约束表达式无效").arg(i + 3);
            err.failedSql = obj.convertedDdl;
            errors.push_back(err);
        }

        const auto clusters = quesail::clusterMigrationErrors(errors, &plan);
        QCOMPARE(clusters.size(), 1);
        QCOMPARE(clusters.first().memberObjectKeys.size(), 10);
        QVERIFY(clusters.first().autoHealEligible);

        quesail::MigrationTaskMemory mem;
        mem.taskId = plan.taskId;
        mem.autonomyMode = quesail::MigrationAiAutonomyMode::GuardedAutoHeal;
        mem.maxAutoRetryRounds = 2;

        int llmCalls = 0;
        auto mockLlm = [&](const QJsonArray &, QString &respOut, QString &) -> bool {
            ++llmCalls;
            respOut = QStringLiteral(
                "{"
                "\"converted_code\": \"CREATE TABLE \\\"testaaa\\\".\\\"T_0\\\" (\\\"ID\\\" INT NOT NULL, \\\"CREATED_AT\\\" DATETIME DEFAULT SYSDATE)\","
                "\"changes\": [{\"source_snippet\": \"DEFAULT (getdate())\", \"target_snippet\": \"DEFAULT SYSDATE\", \"reason\": \"DM8 syntax\"}],"
                "\"risks\": [],"
                "\"confidence\": \"高\","
                "\"reusable_rule\": {"
                "\"source_pattern\": \"DEFAULT (getdate())\","
                "\"target_pattern\": \"DEFAULT SYSDATE\","
                "\"regex\": false,"
                "\"rationale\": \"统一替换 getdate() 默认值\""
                "}"
                "}");
            return true;
        };

        auto mockExec = [](const QString &, const QString &ddl,
                           quesail::MigrationObjectKind, const QString &) -> quesail::SingleObjectExecutionResult {
            quesail::SingleObjectExecutionResult res;
            res.ok = ddl.contains(QStringLiteral("DEFAULT SYSDATE")) &&
                     !ddl.contains(QStringLiteral("getdate()"));
            if (!res.ok)
                res.errorMessage = QStringLiteral("仍存在不支持的 getdate()");
            return res;
        };

        const auto summary = quesail::runMigrationGuardedAutoHeal(
            mem, taskDir, plan,
            quesail::DatabaseKind::SQLServer, QStringLiteral("16"),
            quesail::DatabaseKind::Dameng, QStringLiteral("8"),
            errors, mockExec, mockLlm);

        QCOMPARE(summary.clustersTotal, 1);
        QCOMPARE(summary.clustersEligible, 1);
        QCOMPARE(llmCalls, 1);
        QCOMPARE(summary.llmCallsMade, 1);
        QCOMPARE(summary.autoHealedCount, 10);
        QCOMPARE(summary.batchRuleHealedCount, 9);
        QCOMPARE(summary.manualQueueCount, 0);
        QVERIFY(!mem.l2VerifiedRules.isEmpty());
        QVERIFY(mem.l2VerifiedRules.first().hitCount >= 10);
    }

    void testBoundedAutoHealRetryAndInterruptionContinuity() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString taskDir = dir.filePath(QStringLiteral("tasks"));
        const QString taskId = QStringLiteral("task_interrupt_resume");

        quesail::MigrationTaskPlan plan = buildSamplePlan(taskId);
        quesail::MigrationErrorRecord err;
        err.stepId = QStringLiteral("S4");
        err.objectKey = QStringLiteral("table:sales:customers");
        err.schema = QStringLiteral("sales");
        err.objectName = QStringLiteral("customers");
        err.kind = quesail::MigrationObjectKind::Table;
        err.phase = quesail::MigrationPhase::SchemaCreate;
        err.category = quesail::MigrationErrorCategory::Syntax;
        err.rawMessage = QStringLiteral("DEFAULT约束表达式无效");
        err.failedSql = plan.objects.first().convertedDdl;

        // Pass 1: limited to 1 round -> LLM suggests bad candidate A -> fails & records L3 -> persists to disk
        quesail::MigrationTaskMemory mem1;
        mem1.taskId = taskId;
        mem1.autonomyMode = quesail::MigrationAiAutonomyMode::GuardedAutoHeal;
        mem1.maxAutoRetryRounds = 1;

        const QString badCandidateA =
            QStringLiteral("CREATE TABLE \"testaaa\".\"CUSTOMERS\" (\"ID\" INT NOT NULL, \"CREATED_AT\" DATETIME DEFAULT NOW())");
        const QString goodCandidateB =
            QStringLiteral("CREATE TABLE \"testaaa\".\"CUSTOMERS\" (\"ID\" INT NOT NULL, \"CREATED_AT\" DATETIME DEFAULT SYSDATE)");

        auto llmRound1 = [&](const QJsonArray &, QString &respOut, QString &) -> bool {
            respOut = QStringLiteral("{\"converted_code\": \"%1\", \"confidence\": \"中\"}")
                          .arg(QString(badCandidateA).replace(QLatin1Char('"'), QStringLiteral("\\\"")));
            return true;
        };
        auto mockExec = [&](const QString &, const QString &ddl,
                            quesail::MigrationObjectKind, const QString &) -> quesail::SingleObjectExecutionResult {
            quesail::SingleObjectExecutionResult r;
            r.ok = ddl.contains(QStringLiteral("SYSDATE"));
            if (!r.ok) {
                r.errorCode = QStringLiteral("DM_ERR_NOW");
                r.errorMessage = QStringLiteral("函数 NOW() 不适用于此 DEFAULT 约束");
            }
            return r;
        };

        const auto sum1 = quesail::runMigrationGuardedAutoHeal(
            mem1, taskDir, plan,
            quesail::DatabaseKind::SQLServer, QStringLiteral("16"),
            quesail::DatabaseKind::Dameng, QStringLiteral("8"),
            {err}, mockExec, llmRound1);
        QCOMPARE(sum1.autoHealedCount, 0);
        QCOMPARE(sum1.manualQueueCount, 1);

        // Simulate process restart / interruption: load fresh from disk
        quesail::MigrationTaskMemory mem2;
        QVERIFY(quesail::loadMigrationMemory(taskDir, taskId, mem2));
        QCOMPARE(mem2.l3Attempts.value(QStringLiteral("table:sales:customers")).size(), 1);
        QVERIFY(quesail::hasTriedMigrationSql(mem2, QStringLiteral("table:sales:customers"), badCandidateA));

        // Verify resumed LLM call receives L3 prior rejected hypothesis in prompt!
        bool sawRejectedHintInPrompt = false;
        auto llmResumed = [&](const QJsonArray &msgs, QString &respOut, QString &) -> bool {
            const QString sysContent = msgs.first().toObject().value(QStringLiteral("content")).toString();
            sawRejectedHintInPrompt = sysContent.contains(QStringLiteral("NOW()"));
            respOut = QStringLiteral("{\"converted_code\": \"%1\", \"confidence\": \"高\"}")
                          .arg(QString(goodCandidateB).replace(QLatin1Char('"'), QStringLiteral("\\\"")));
            return true;
        };

        const auto sum2 = quesail::runMigrationGuardedAutoHeal(
            mem2, taskDir, plan,
            quesail::DatabaseKind::SQLServer, QStringLiteral("16"),
            quesail::DatabaseKind::Dameng, QStringLiteral("8"),
            {err}, mockExec, llmResumed);
        QVERIFY(sawRejectedHintInPrompt);
        QCOMPARE(sum2.autoHealedCount, 1);
        QCOMPARE(sum2.manualQueueCount, 0);
    }

    void testAutonomyModesAdvisoryCopilotGuarded() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString taskDir = dir.filePath(QStringLiteral("tasks"));
        auto plan = buildSamplePlan(QStringLiteral("task_modes"));

        quesail::MigrationErrorRecord err;
        err.stepId = QStringLiteral("S4");
        err.objectKey = QStringLiteral("table:sales:customers");
        err.objectName = QStringLiteral("customers");
        err.kind = quesail::MigrationObjectKind::Table;
        err.phase = quesail::MigrationPhase::SchemaCreate;
        err.category = quesail::MigrationErrorCategory::Syntax;
        err.rawMessage = QStringLiteral("syntax error near getdate");
        err.failedSql = plan.objects.first().convertedDdl;

        int execCalls = 0;
        auto execFn = [&](const QString &, const QString &,
                          quesail::MigrationObjectKind, const QString &) -> quesail::SingleObjectExecutionResult {
            ++execCalls;
            return {true, {}, {}, {}};
        };

        // L0 Advisory & L1 Copilot must NEVER auto-execute target changes
        for (const auto mode : {quesail::MigrationAiAutonomyMode::Advisory, quesail::MigrationAiAutonomyMode::Copilot}) {
            quesail::MigrationTaskMemory mem;
            mem.taskId = QStringLiteral("task_modes");
            mem.autonomyMode = mode;
            const auto sum = quesail::runMigrationGuardedAutoHeal(
                mem, taskDir, plan,
                quesail::DatabaseKind::SQLServer, {}, quesail::DatabaseKind::Dameng, {},
                {err}, execFn);
            QCOMPARE(execCalls, 0);
            QCOMPARE(sum.autoHealedCount, 0);
            QCOMPARE(sum.manualQueueCount, 1);
        }

        // L1 Copilot still builds proposals cleanly without executing
        quesail::MigrationTaskMemory copilotMem;
        copilotMem.taskId = QStringLiteral("task_modes");
        copilotMem.autonomyMode = quesail::MigrationAiAutonomyMode::Copilot;
        const auto prop = quesail::proposeMigrationObjectFix(
            copilotMem, plan,
            quesail::DatabaseKind::SQLServer, {}, quesail::DatabaseKind::Dameng, {},
            err.objectKey, &err);
        QVERIFY(!prop.autoExecuteEligible);
    }

    void testDeleteTaskCleansUpMemoryFile() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString taskDir = dir.filePath(QStringLiteral("tasks"));

        quesail::MigrationTaskRecord rec;
        rec.taskId = QStringLiteral("task_cleanup_1");
        rec.title = QStringLiteral("CleanupTask");
        QVERIFY(quesail::saveMigrationTask(taskDir, rec));

        quesail::MigrationTaskMemory mem;
        mem.taskId = rec.taskId;
        quesail::upsertMemoryDecision(mem, {QStringLiteral("d1"), QStringLiteral("global"), QStringLiteral("keep"), QStringLiteral("test"), {}, false});
        QVERIFY(quesail::saveMigrationMemory(taskDir, mem));
        QVERIFY(QFile::exists(quesail::migrationMemoryFilePath(taskDir, rec.taskId)));

        QVERIFY(quesail::deleteMigrationTask(taskDir, rec.taskId));
        QVERIFY(!QFile::exists(quesail::migrationMemoryFilePath(taskDir, rec.taskId)));
    }

    void testCopilotPanelUiAndMemoryInspector() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        DataTransferPane pane(nullptr, nullptr, dir.path());
        auto *panel = pane.findChild<MigrationCopilotPanel *>(QStringLiteral("migrationCopilotPanel"));
        QVERIFY(panel != nullptr);
        auto *aiCheck = pane.findChild<QCheckBox *>(QStringLiteral("transferEnableAiCheck"));
        QVERIFY(aiCheck != nullptr && !aiCheck->isChecked() && panel->isHidden());
        aiCheck->setChecked(true);
        QVERIFY(!panel->isHidden());

        auto *modeSelect = panel->findChild<QComboBox *>(QStringLiteral("copilotAutonomyModeSelect"));
        auto *roundsSpin = panel->findChild<QSpinBox *>(QStringLiteral("copilotMaxRoundsSpin"));
        auto *sampleCheck = panel->findChild<QCheckBox *>(QStringLiteral("copilotSampleInspectCheck"));
        auto *toggleBtn = pane.findChild<QToolButton *>(QStringLiteral("transferToggleCopilotBtn"));
        QVERIFY(modeSelect != nullptr);
        QVERIFY(roundsSpin != nullptr);
        QVERIFY(sampleCheck != nullptr);
        QVERIFY(toggleBtn != nullptr);

        // Verify default autonomy mode = GuardedAutoHeal (L2) and default sample inspect = false
        QCOMPARE(static_cast<quesail::MigrationAiAutonomyMode>(modeSelect->currentData().toInt()),
                 quesail::MigrationAiAutonomyMode::GuardedAutoHeal);
        QCOMPARE(roundsSpin->value(), 2);
        QVERIFY(!sampleCheck->isChecked());

        // Switching mode persists to task memory file
        const int copilotIdx = modeSelect->findData(static_cast<int>(quesail::MigrationAiAutonomyMode::Copilot));
        QVERIFY(copilotIdx >= 0);
        modeSelect->setCurrentIndex(copilotIdx);
        roundsSpin->setValue(3);

        // Verify ask question persists to chatHistory off-thread cleanly
        auto *qInput = panel->findChild<QLineEdit *>(QStringLiteral("copilotQuestionInput"));
        auto *sendBtn = panel->findChild<QToolButton *>(QStringLiteral("copilotSendQuestionBtn"));
        QVERIFY(qInput != nullptr && sendBtn != nullptr);
        qInput->setText(QStringLiteral("当前记忆里有多少条决策"));
        sendBtn->click();

        QTRY_VERIFY_WITH_TIMEOUT(
            !panel->memory().chatHistory.isEmpty() &&
                panel->memory().chatHistory.last().role == QLatin1String("assistant"),
            5000);
        QCOMPARE(panel->memory().autonomyMode, quesail::MigrationAiAutonomyMode::Copilot);
        QCOMPARE(panel->memory().maxAutoRetryRounds, 3);
    }

    void testPhase2AssessmentStrategyPatchAndL1Persistence() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString taskDir = dir.filePath(QStringLiteral("tasks"));
        const QString taskId = QStringLiteral("task_phase2_assess");

        quesail::SourceDatabasePortrait src;
        src.databaseKind = quesail::DatabaseKind::MySQL;
        src.charset = QStringLiteral("utf8mb4");
        src.totalEstimatedRows = 800000;
        src.totalEstimatedBytes = 250LL * 1024 * 1024;
        src.objectCounts.insert(quesail::MigrationObjectKind::Table, 12);
        src.circularFkTables.push_back({{QStringLiteral("orders"), QStringLiteral("customers")},
                                        QStringLiteral("orders <-> customers cycle")});
        src.triggeredTables.push_back({QStringLiteral("sales"), QStringLiteral("order_items"),
                                       1000, 65536, true, false, false, true, {}});

        quesail::TargetDatabasePortrait dst;
        dst.databaseKind = quesail::DatabaseKind::Dameng;
        dst.charset = QStringLiteral("GBK");
        dst.schemaName = QStringLiteral("testaaa");

        quesail::PreCheckItem blocker;
        blocker.id = QStringLiteral("chk_schema");
        blocker.category = QStringLiteral("schema");
        blocker.title = QStringLiteral("目标 Schema 不存在");
        blocker.summary = QStringLiteral("目标库尚无 schema testaaa");
        blocker.severity = quesail::PreCheckSeverity::Blocker;

        quesail::ColumnLengthPolicy lenPol;
        lenPol.charLengthMultiplier = 1.0;
        lenPol.promoteOverLimitToText = false;

        quesail::MigrationExecutionOptions opts;
        opts.workerThreads = 2;
        opts.batchSize = 1000;
        opts.splitTableConstraints = false;
        opts.disableTriggersDuringDataLoad = false;

        quesail::MigrationTaskMemory mem;
        mem.taskId = taskId;

        const auto advice = quesail::analyzeMigrationAssessmentWithAi(
            mem, taskDir, src, dst, {blocker}, lenPol, opts);
        QVERIFY(!advice.riskSummary.isEmpty());
        QVERIFY(!advice.preCheckFixCommands.isEmpty());
        QVERIFY(advice.strategyPatch.charLengthMultiplier.has_value());
        QVERIFY(*advice.strategyPatch.charLengthMultiplier >= 1.5);
        QVERIFY(advice.strategyPatch.splitTableConstraints.value_or(false));
        QVERIFY(advice.strategyPatch.disableTriggersDuringDataLoad.value_or(false));

        quesail::applyMigrationStrategyPatch(
            lenPol, opts, mem, taskDir, advice.strategyPatch, advice.suggestedDecisions);
        QVERIFY(lenPol.charLengthMultiplier >= 1.5);
        QVERIFY(lenPol.promoteOverLimitToText);
        QVERIFY(opts.splitTableConstraints);
        QVERIFY(opts.disableTriggersDuringDataLoad);

        quesail::MigrationTaskMemory reloaded;
        QVERIFY(quesail::loadMigrationMemory(taskDir, taskId, reloaded));
        bool foundPatchDecision = false;
        for (const auto &d : reloaded.l1Facts.confirmedDecisions) {
            if (d.id == QLatin1String("dec_strategy_patch") && d.pinned)
                foundPatchDecision = true;
        }
        QVERIFY(foundPatchDecision);
    }

    void testPhase2VerificationDiffAttribution() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString taskDir = dir.filePath(QStringLiteral("tasks"));
        const QString taskId = QStringLiteral("task_phase2_verify");

        auto plan = buildSamplePlan(taskId);

        quesail::PostMigrationVerification ver;
        quesail::SampledDataDiff diff;
        diff.schema = QStringLiteral("sales");
        diff.tableName = QStringLiteral("CUSTOMERS");
        diff.sourceTableName = QStringLiteral("customers");
        diff.targetSchema = QStringLiteral("testaaa");

        // 1. Datetime microsecond trailing-zero false positive
        quesail::SampledDiffDetail dtDiff;
        dtDiff.pkCondition = QStringLiteral("CUSTOMER_ID = 1");
        dtDiff.sourceColumnName = QStringLiteral("created_at");
        dtDiff.targetColumnName = QStringLiteral("CREATED_AT");
        dtDiff.sourceValue = QStringLiteral("2026-12-11 14:35:58");
        dtDiff.targetValue = QStringLiteral("2026-12-11 14:35:58.000000");
        dtDiff.reason = QStringLiteral("value_mismatch");
        diff.details.push_back(dtDiff);

        // 2. Numeric trailing-zero false positive
        quesail::SampledDiffDetail numDiff;
        numDiff.pkCondition = QStringLiteral("CUSTOMER_ID = 2");
        numDiff.sourceColumnName = QStringLiteral("balance");
        numDiff.targetColumnName = QStringLiteral("BALANCE");
        numDiff.sourceValue = QStringLiteral("12.5");
        numDiff.targetValue = QStringLiteral("12.50");
        numDiff.reason = QStringLiteral("value_mismatch");
        diff.details.push_back(numDiff);

        // 3. Real data mismatch
        quesail::SampledDiffDetail realDiff;
        realDiff.pkCondition = QStringLiteral("CUSTOMER_ID = 3");
        realDiff.sourceColumnName = QStringLiteral("score");
        realDiff.targetColumnName = QStringLiteral("SCORE");
        realDiff.sourceValue = QStringLiteral("100");
        realDiff.targetValue = QStringLiteral("200");
        realDiff.reason = QStringLiteral("value_mismatch");
        diff.details.push_back(realDiff);

        ver.sampledDiffs.push_back(diff);

        quesail::MigrationTaskMemory mem;
        mem.taskId = taskId;
        const auto analysis = quesail::analyzeMigrationVerificationDiffsWithAi(
            mem, taskDir, plan, ver);

        QCOMPARE(analysis.attributions.size(), 3);
        QCOMPARE(analysis.falsePositiveCount, 2);
        QCOMPARE(analysis.realMismatchCount, 1);
        QCOMPARE(analysis.attributions[0].classification, QStringLiteral("precision_trailing_zero"));
        QVERIFY(analysis.attributions[0].isFalsePositive);
        QCOMPARE(analysis.attributions[1].classification, QStringLiteral("precision_trailing_zero"));
        QVERIFY(analysis.attributions[1].isFalsePositive);
        QCOMPARE(analysis.attributions[2].classification, QStringLiteral("real_data_mismatch"));
        QVERIFY(!analysis.attributions[2].isFalsePositive);
        QVERIFY(!analysis.attributions[2].sourceLookupSql.isEmpty());
        QVERIFY(!analysis.attributions[2].targetLookupSql.isEmpty());

        quesail::MigrationTaskMemory reloaded;
        QVERIFY(quesail::loadMigrationMemory(taskDir, taskId, reloaded));
        bool foundVerifyDec = false;
        for (const auto &d : reloaded.l1Facts.confirmedDecisions) {
            if (d.id == QLatin1String("dec_verify_attribution"))
                foundVerifyDec = true;
        }
        QVERIFY(foundVerifyDec);
    }

    void testPhase2ReportAiSummaryEmbeddedInPdfAndDocx() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString taskDir = dir.filePath(QStringLiteral("tasks"));

        quesail::MigrationTaskReport report;
        report.taskId = QStringLiteral("task_phase2_report");
        report.sourceName = QStringLiteral("sqlserver_prod");
        report.targetName = QStringLiteral("dameng_target");
        report.sourceDriver = quesail::DatabaseKind::SQLServer;
        report.targetDriver = quesail::DatabaseKind::Dameng;
        report.elapsedMs = 1500;
        report.totalMigratedRows = 1200;

        quesail::MigrationObjectResult tbl;
        tbl.objectKey = QStringLiteral("table:sales:customers");
        tbl.schema = QStringLiteral("sales");
        tbl.objectName = QStringLiteral("customers");
        tbl.targetName = QStringLiteral("CUSTOMERS");
        tbl.kind = quesail::MigrationObjectKind::Table;
        tbl.status = QStringLiteral("success");
        report.objects.push_back(tbl);

        quesail::MigrationObjectResult cci;
        cci.objectKey = QStringLiteral("index:sales:order_archive:cci_order_archive");
        cci.schema = QStringLiteral("sales");
        cci.objectName = QStringLiteral("cci_order_archive");
        cci.targetName = QStringLiteral("CCI_ORDER_ARCHIVE");
        cci.kind = quesail::MigrationObjectKind::Index;
        cci.status = QStringLiteral("skipped");
        cci.disposition = quesail::ConversionDisposition::Skippable;
        cci.storageTypeLabel = QStringLiteral("聚集列存储索引");
        cci.incompatibilityCategory = QStringLiteral("物理存储能力不兼容");
        report.objects.push_back(cci);

        const auto reportAnalysis = quesail::analyzeMigrationReport(report);
        quesail::MigrationTaskMemory mem;
        mem.taskId = report.taskId;
        const auto aiSummary = quesail::generateMigrationReportAiSummary(
            mem, taskDir, report, reportAnalysis);
        quesail::attachAiSummaryToReport(report, aiSummary);

        QVERIFY(!report.aiHealthSummary.isEmpty());
        QVERIFY(!report.aiPreGoLiveChecklist.isEmpty());
        QVERIFY(!report.aiIndexRecommendations.isEmpty());

        const QString html = quesail::renderMigrationReportHtml(report);
        QVERIFY(html.contains(QStringLiteral("AI 迁移健康总结与上线前检查清单")));
        QVERIFY(html.contains(report.aiHealthSummary.toHtmlEscaped()));

        const QString pdfPath = dir.filePath(QStringLiteral("report.pdf"));
        QString pdfErr;
        QVERIFY2(quesail::ui::exportHtmlReportToPdf(html, pdfPath, QStringLiteral("Phase2Report"), &pdfErr),
                 qPrintable(pdfErr));
        QFile pdfFile(pdfPath);
        QVERIFY(pdfFile.open(QIODevice::ReadOnly));
        const QByteArray pdfBytes = pdfFile.readAll();
        QVERIFY(pdfBytes.startsWith("%PDF-"));
        QVERIFY(pdfBytes.size() > 1024);

        const QString docxPath = dir.filePath(QStringLiteral("report.docx"));
        QString docxErr;
        QVERIFY2(quesail::ui::exportHtmlReportToDocx(html, docxPath, QStringLiteral("Phase2Report"), &docxErr),
                 qPrintable(docxErr));
        QFile docxFile(docxPath);
        QVERIFY(docxFile.open(QIODevice::ReadOnly));
        const QByteArray docxBytes = docxFile.readAll();
        QVERIFY(docxBytes.startsWith("PK"));

        QProcess unzipList;
        unzipList.start(QStringLiteral("unzip"), {QStringLiteral("-l"), docxPath});
        if (unzipList.waitForFinished(5000) && unzipList.exitCode() == 0) {
            const QString listing = QString::fromUtf8(unzipList.readAllStandardOutput());
            QVERIFY(!listing.contains(QStringLiteral("header1.xml")));

            QProcess unzipDoc;
            unzipDoc.start(QStringLiteral("unzip"), {QStringLiteral("-p"), docxPath, QStringLiteral("word/document.xml")});
            QVERIFY(unzipDoc.waitForFinished(5000));
            QCOMPARE(unzipDoc.exitCode(), 0);
            const QString xmlText = QString::fromUtf8(unzipDoc.readAllStandardOutput());
            QVERIFY(xmlText.contains(QStringLiteral("AI 迁移健康总结与上线前检查清单")));
            QVERIFY(xmlText.contains(QStringLiteral("task_phase2_report")));
        }
    }

    void testPhase2OptInSanitizedSourceSampling() {
        quesail::QueryResult raw;
        raw.columns = {
            QStringLiteral("id"),
            QStringLiteral("phone"),
            QStringLiteral("email"),
            QStringLiteral("api_secret")
        };
        for (int i = 0; i < 12; ++i) {
            raw.rows.push_back({
                i + 1,
                QStringLiteral("13812345678"),
                QStringLiteral("alice@example.com"),
                QStringLiteral("sk-live-secret123")
            });
        }

        // Default opt-out refuses without touching DB
        quesail::MigrationTaskMemory deniedMem;
        deniedMem.taskId = QStringLiteral("task_sample_denied");
        deniedMem.allowSampleInspect = false;
        const auto deniedRes = quesail::sanitizeMigrationSampleRows(deniedMem, raw, 5);
        QVERIFY(!deniedRes.allowed);
        QVERIFY(!deniedRes.error.isEmpty());
        QVERIFY(deniedRes.maskedRows.rows.isEmpty());

        quesail::ConnectionProfile unusedProfile;
        unusedProfile.driver = quesail::DatabaseKind::SQLite;
        unusedProfile.database = QStringLiteral("/nonexistent/path/should_never_open.db");
        const auto refusedConnRes = quesail::inspectMigrationSourceSample(
            deniedMem, unusedProfile, {}, QStringLiteral("users"), 5);
        QVERIFY(!refusedConnRes.allowed);

        // Explicit opt-in caps strictly at 5 rows even if maxRows == 10 and masks all PII
        quesail::MigrationTaskMemory allowedMem;
        allowedMem.taskId = QStringLiteral("task_sample_allowed");
        allowedMem.allowSampleInspect = true;
        const auto maskedRes = quesail::sanitizeMigrationSampleRows(allowedMem, raw, 10);
        QVERIFY(maskedRes.allowed);
        QCOMPARE(maskedRes.maskedRows.rows.size(), 5);
        QVERIFY(maskedRes.maskedCellCount >= 10);

        for (const auto &row : maskedRes.maskedRows.rows) {
            const QString joined = QStringLiteral("%1|%2|%3")
                                       .arg(row.at(1).toString(),
                                            row.at(2).toString(),
                                            row.at(3).toString());
            QVERIFY(!joined.contains(QStringLiteral("13812345678")));
            QVERIFY(!joined.contains(QStringLiteral("alice@example.com")));
            QVERIFY(!joined.contains(QStringLiteral("sk-live-secret123")));
        }
    }

    void testPhase3L4DesensitizationStripsBusinessIdentifiersAndSecrets() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        quesail::MigrationVerifiedRule l2;
        l2.ruleId = QStringLiteral("rule_biz_dirty");
        l2.phase = QStringLiteral("S4");
        l2.errorCode = QStringLiteral("DM_ERR_99");
        l2.errorCategory = quesail::MigrationErrorCategory::Syntax;
        l2.sourcePattern = QStringLiteral("CREATE TABLE [sales].[payroll_employees] DEFAULT 'alice@corp.com' /* phone 13812345678 */");
        l2.targetPattern = QStringLiteral("CREATE TABLE \"sales\".\"payroll_employees\" DEFAULT 'sk-prod-token999'");
        l2.rationale = QStringLiteral("迁移表 payroll_employees 时 password=TopSecret123 需剥离");
        l2.verifiedObjectKeys = {QStringLiteral("table:sales:payroll_employees")};
        l2.hitCount = 3;

        const auto l4 = quesail::abstractL2RuleToL4KbRule(
            l2,
            quesail::DatabaseKind::SQLServer,
            quesail::DatabaseKind::Dameng,
            {QStringLiteral("sales")},
            {QStringLiteral("payroll_employees")});

        QVERIFY(!l4.kbRuleId.isEmpty());
        const QString allText = l4.sourcePattern + QLatin1Char('\n') + l4.targetPattern + QLatin1Char('\n') + l4.rationale;
        QVERIFY(!allText.contains(QStringLiteral("sales"), Qt::CaseInsensitive));
        QVERIFY(!allText.contains(QStringLiteral("payroll_employees"), Qt::CaseInsensitive));
        QVERIFY(!allText.contains(QStringLiteral("alice@corp.com"), Qt::CaseInsensitive));
        QVERIFY(!allText.contains(QStringLiteral("13812345678")));
        QVERIFY(!allText.contains(QStringLiteral("sk-prod-token999")));
        QVERIFY(!allText.contains(QStringLiteral("TopSecret123")));
        QVERIFY(l4.sourcePattern.contains(QStringLiteral("<SCHEMA>")));
        QVERIFY(l4.sourcePattern.contains(QStringLiteral("<OBJECT>")));

        quesail::MigrationDialectKnowledgeBase kb;
        quesail::upsertKnowledgeBaseRule(kb, l4);
        QString saveErr;
        QVERIFY2(quesail::saveMigrationKnowledgeBase(dir.path(), kb, &saveErr), qPrintable(saveErr));
        QVERIFY(QFile::exists(quesail::migrationKnowledgeBaseFilePath(dir.path())));

        quesail::MigrationDialectKnowledgeBase reloaded;
        QVERIFY(quesail::loadMigrationKnowledgeBase(dir.path(), reloaded));
        QCOMPARE(reloaded.rules.size(), 1);
        const QString diskText = reloaded.rules.first().sourcePattern + reloaded.rules.first().targetPattern + reloaded.rules.first().rationale;
        QVERIFY(!diskText.contains(QStringLiteral("payroll_employees"), Qt::CaseInsensitive));
        QVERIFY(!diskText.contains(QStringLiteral("TopSecret123")));
    }

    void testPhase3L4NewTaskPreOptimizesDdlWithZeroRetries() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString taskDir = dir.filePath(QStringLiteral("migration-tasks"));

        // Seed workspace L4 KB from an earlier SQL Server -> DM8 task
        quesail::MigrationVerifiedRule priorL2;
        priorL2.ruleId = QStringLiteral("rule_prior_getdate");
        priorL2.phase = QStringLiteral("S4");
        priorL2.errorCode = QStringLiteral("DM_DEFAULT");
        priorL2.errorCategory = quesail::MigrationErrorCategory::Syntax;
        priorL2.sourcePattern = QStringLiteral("DEFAULT (getdate())");
        priorL2.targetPattern = QStringLiteral("DEFAULT SYSDATE");
        priorL2.rationale = QStringLiteral("SQL Server getdate() 在 DM8 中转为 SYSDATE");
        priorL2.hitCount = 5;

        quesail::MigrationDialectKnowledgeBase kb;
        quesail::upsertKnowledgeBaseRule(
            kb, quesail::abstractL2RuleToL4KbRule(
                    priorL2, quesail::DatabaseKind::SQLServer, quesail::DatabaseKind::Dameng));
        QVERIFY(quesail::saveMigrationKnowledgeBase(dir.path(), kb));

        quesail::MigrationDialectKnowledgeBase loadedKb;
        QVERIFY(quesail::loadMigrationKnowledgeBase(dir.path(), loadedKb));

        // Brand-new task with zero retries and zero failures so far
        auto newPlan = buildSamplePlan(QStringLiteral("task_brand_new_zero_retry"));
        quesail::MigrationTaskMemory newMem;
        newMem.taskId = newPlan.taskId;
        newMem.l1Facts.sourceDriver = quesail::DatabaseKind::SQLServer;
        newMem.l1Facts.targetDriver = quesail::DatabaseKind::Dameng;

        const auto res = quesail::applyKnowledgeBaseToMigrationPlan(
            newPlan, newMem, loadedKb,
            quesail::DatabaseKind::SQLServer, quesail::DatabaseKind::Dameng, taskDir);

        QCOMPARE(res.mountedRuleCount, 1);
        QCOMPARE(res.objectsUpdated, 1);
        QVERIFY(newPlan.objects[0].convertedDdl.contains(QStringLiteral("DEFAULT SYSDATE")));
        QVERIFY(!newPlan.objects[0].convertedDdl.contains(QStringLiteral("getdate()")));
        // Skippable CCI must remain untouched
        QVERIFY(newPlan.objects[1].convertedDdl.isEmpty());

        const auto promptCtx = quesail::buildMigrationPromptContext(
            newMem, QStringLiteral("S4"), QStringLiteral("table:sales:customers"), &newPlan, 2048, &loadedKb);
        QVERIFY(promptCtx.formattedPrompt.contains(QStringLiteral("[L4 跨任务方言知识库先验]")));
        QVERIFY(promptCtx.formattedPrompt.contains(QStringLiteral("DEFAULT SYSDATE")));
    }

    void testPhase3L4ImportExportAndTogglePersistence() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString exportPath = dir.filePath(QStringLiteral("shared_kb.json"));

        quesail::MigrationDialectKbRule rule;
        rule.sourceDriver = quesail::DatabaseKind::SQLServer;
        rule.targetDriver = quesail::DatabaseKind::Dameng;
        rule.phase = QStringLiteral("S4");
        rule.sourcePattern = QStringLiteral("DEFAULT (getdate())");
        rule.targetPattern = QStringLiteral("DEFAULT SYSDATE");
        rule.rationale = QStringLiteral("方言默认值替换");

        quesail::MigrationDialectKnowledgeBase srcKb;
        quesail::upsertKnowledgeBaseRule(srcKb, rule);
        QVERIFY(srcKb.rules.size() == 1);
        const QString rid = srcKb.rules.first().kbRuleId;

        QString err;
        QVERIFY2(quesail::exportMigrationKnowledgeBaseToFile(exportPath, srcKb, &err), qPrintable(err));

        quesail::MigrationDialectKnowledgeBase dstKb;
        int imported = 0;
        QVERIFY2(quesail::importMigrationKnowledgeBaseFromFile(exportPath, dstKb, &imported, &err), qPrintable(err));
        QCOMPARE(imported, 1);
        QCOMPARE(dstKb.rules.size(), 1);

        // Disable rule and verify new plan does not rewrite when disabled
        QVERIFY(quesail::setKnowledgeBaseRuleEnabled(dstKb, rid, false));
        auto plan = buildSamplePlan(QStringLiteral("task_disabled_l4"));
        quesail::MigrationTaskMemory mem;
        mem.taskId = plan.taskId;
        const auto resDisabled = quesail::applyKnowledgeBaseToMigrationPlan(
            plan, mem, dstKb, quesail::DatabaseKind::SQLServer, quesail::DatabaseKind::Dameng);
        QCOMPARE(resDisabled.mountedRuleCount, 0);
        QCOMPARE(resDisabled.objectsUpdated, 0);
        QVERIFY(plan.objects[0].convertedDdl.contains(QStringLiteral("getdate()")));

        QVERIFY(quesail::removeKnowledgeBaseRule(dstKb, rid));
        QVERIFY(dstKb.rules.isEmpty());
    }

    void testMultiAgentDependencyTopologicalOrderAndDownstreamReplay() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString taskDir = dir.filePath(QStringLiteral("tasks"));

        quesail::MigrationTaskPlan plan;
        plan.taskId = QStringLiteral("task_dep_replay");

        quesail::MigrationObjectPlan custTbl;
        custTbl.objectKey = QStringLiteral("table:sales:customers");
        custTbl.schema = QStringLiteral("sales");
        custTbl.name = QStringLiteral("customers");
        custTbl.targetName = QStringLiteral("CUSTOMERS");
        custTbl.kind = quesail::MigrationObjectKind::Table;
        custTbl.disposition = quesail::ConversionDisposition::Compatible;
        custTbl.allowAiSuggestion = true;
        custTbl.convertedDdl = QStringLiteral("CREATE TABLE \"testaaa\".\"CUSTOMERS\" (\"ID\" INT NOT NULL, \"CREATED_AT\" DATETIME DEFAULT (getdate()))");
        plan.objects.push_back(custTbl);

        quesail::MigrationObjectPlan custView;
        custView.objectKey = QStringLiteral("view:sales:v_customers");
        custView.schema = QStringLiteral("sales");
        custView.name = QStringLiteral("v_customers");
        custView.targetName = QStringLiteral("V_CUSTOMERS");
        custView.kind = quesail::MigrationObjectKind::View;
        custView.dependsOn = {QStringLiteral("table:sales:customers")};
        custView.disposition = quesail::ConversionDisposition::Compatible;
        custView.allowAiSuggestion = true;
        custView.convertedDdl = QStringLiteral("CREATE VIEW \"testaaa\".\"V_CUSTOMERS\" AS SELECT \"ID\" FROM \"testaaa\".\"CUSTOMERS\"");
        plan.objects.push_back(custView);

        // Input errors intentionally in reverse dependency order (view before table!)
        quesail::MigrationErrorRecord viewErr;
        viewErr.stepId = QStringLiteral("S4");
        viewErr.objectKey = custView.objectKey;
        viewErr.schema = QStringLiteral("sales");
        viewErr.objectName = QStringLiteral("v_customers");
        viewErr.kind = quesail::MigrationObjectKind::View;
        viewErr.phase = quesail::MigrationPhase::SchemaCreate;
        viewErr.category = quesail::MigrationErrorCategory::MissingDependency;
        viewErr.rawMessage = QStringLiteral("无效的表或视图名[CUSTOMERS]");
        viewErr.failedSql = custView.convertedDdl;

        quesail::MigrationErrorRecord tblErr;
        tblErr.stepId = QStringLiteral("S4");
        tblErr.objectKey = custTbl.objectKey;
        tblErr.schema = QStringLiteral("sales");
        tblErr.objectName = QStringLiteral("customers");
        tblErr.kind = quesail::MigrationObjectKind::Table;
        tblErr.phase = quesail::MigrationPhase::SchemaCreate;
        tblErr.category = quesail::MigrationErrorCategory::Syntax;
        tblErr.rawMessage = QStringLiteral("DEFAULT约束表达式无效");
        tblErr.failedSql = custTbl.convertedDdl;

        const auto waves = quesail::planDependencyAwareErrorWaves({viewErr, tblErr}, plan);
        QVERIFY(waves.size() >= 2);
        QCOMPARE(waves.first().clusters.first().representativeObjectKey, custTbl.objectKey);
        QCOMPARE(waves.last().clusters.first().representativeObjectKey, custView.objectKey);

        quesail::MigrationTaskMemory mem;
        mem.taskId = plan.taskId;
        mem.autonomyMode = quesail::MigrationAiAutonomyMode::GuardedAutoHeal;

        int llmCalls = 0;
        bool customersTableCreated = false;
        auto mockLlm = [&](const QJsonArray &msgs, QString &respOut, QString &) -> bool {
            ++llmCalls;
            Q_UNUSED(msgs);
            respOut = QStringLiteral(
                "{\"converted_code\": \"CREATE TABLE \\\"testaaa\\\".\\\"CUSTOMERS\\\" (\\\"ID\\\" INT NOT NULL, \\\"CREATED_AT\\\" DATETIME DEFAULT SYSDATE)\","
                "\"confidence\": \"高\"}");
            return true;
        };
        auto mockExec = [&](const QString &key, const QString &ddl,
                            quesail::MigrationObjectKind, const QString &) -> quesail::SingleObjectExecutionResult {
            quesail::SingleObjectExecutionResult r;
            if (key == custTbl.objectKey) {
                r.ok = ddl.contains(QStringLiteral("DEFAULT SYSDATE"));
                if (r.ok)
                    customersTableCreated = true;
                else
                    r.errorMessage = QStringLiteral("getdate syntax error");
                return r;
            }
            if (key == custView.objectKey) {
                r.ok = customersTableCreated;
                if (!r.ok)
                    r.errorMessage = QStringLiteral("无效的表或视图名[CUSTOMERS]");
                return r;
            }
            return r;
        };

        quesail::MultiAgentRepairOptions opts;
        opts.maxParallelAgents = 2;
        opts.enableDependencyReplay = true;
        opts.enableAdversarialCritic = false;
        opts.enableToolReAct = false;

        const auto sum = quesail::runMultiAgentParallelRepair(
            mem, taskDir, plan,
            quesail::DatabaseKind::SQLServer, QStringLiteral("16"),
            quesail::DatabaseKind::Dameng, QStringLiteral("8"),
            {viewErr, tblErr}, mockExec, opts, mockLlm);

        QVERIFY(customersTableCreated);
        // Only 1 LLM call for the table; the view replays with ZERO extra LLM calls!
        QCOMPARE(llmCalls, 1);
        QCOMPARE(sum.dependencyReplayedCount, 1);
        QCOMPARE(sum.healSummary.autoHealedCount, 2);
        QCOMPARE(sum.healSummary.manualQueueCount, 0);
        QVERIFY(sum.replayedObjectKeys.contains(custView.objectKey));
    }

    void testBoundedReActToolCallingLoop() {
        auto plan = buildSamplePlan(QStringLiteral("task_react"));
        quesail::MigrationTaskMemory mem;
        mem.taskId = plan.taskId;
        mem.allowSampleInspect = false; // Sample tool must be denied cleanly

        int turn = 0;
        bool sawToolObservations = false;
        auto mockToolLlm = [&](const QJsonArray &msgs, const QJsonArray &tools,
                               QJsonObject &assistantMsgOut, QString &) -> bool {
            Q_UNUSED(tools);
            ++turn;
            if (turn == 1) {
                // Step 1: Model asks for object detail + syntax validation + forbidden sample inspect
                QJsonArray calls;
                calls.append(QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("tc_1")},
                    {QStringLiteral("type"), QStringLiteral("function")},
                    {QStringLiteral("function"), QJsonObject{
                        {QStringLiteral("name"), QStringLiteral("migration_get_object_detail")},
                        {QStringLiteral("arguments"), QStringLiteral("{\"object_key\":\"table:sales:customers\"}")}
                    }}
                });
                calls.append(QJsonObject{
                    {QStringLiteral("id"), QStringLiteral("tc_2")},
                    {QStringLiteral("type"), QStringLiteral("function")},
                    {QStringLiteral("function"), QJsonObject{
                        {QStringLiteral("name"), QStringLiteral("migration_inspect_source_sample")},
                        {QStringLiteral("arguments"), QStringLiteral("{\"table_name\":\"customers\"}")}
                    }}
                });
                assistantMsgOut = QJsonObject{
                    {QStringLiteral("role"), QStringLiteral("assistant")},
                    {QStringLiteral("content"), QString{}},
                    {QStringLiteral("tool_calls"), calls}
                };
                return true;
            }
            // Verify tool observations arrived in messages
            sawToolObservations = (msgs.size() >= 4);
            assistantMsgOut = QJsonObject{
                {QStringLiteral("role"), QStringLiteral("assistant")},
                {QStringLiteral("content"),
                 QStringLiteral("{\"converted_code\": \"CREATE TABLE \\\"testaaa\\\".\\\"CUSTOMERS\\\" (\\\"ID\\\" INT NOT NULL, \\\"CREATED_AT\\\" DATETIME DEFAULT SYSDATE)\", \"confidence\": \"高\"}")}
            };
            return true;
        };

        QJsonArray initMsgs{
            QJsonObject{{QStringLiteral("role"), QStringLiteral("system")}, {QStringLiteral("content"), QStringLiteral("ReAct system")}},
            QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), QStringLiteral("Fix table")}}
        };

        const auto res = quesail::runMigrationReActLoop(
            initMsgs, mem, plan, quesail::DatabaseKind::Dameng, mockToolLlm, nullptr, nullptr, 4);

        QVERIFY(res.completed);
        QVERIFY(sawToolObservations);
        QCOMPARE(res.llmCallsMade, 2);
        QCOMPARE(res.toolStepsExecuted, 2);
        QCOMPARE(res.trace[0].toolName, QStringLiteral("migration_get_object_detail"));
        QVERIFY(res.trace[0].ok);
        QCOMPARE(res.trace[1].toolName, QStringLiteral("migration_inspect_source_sample"));
        QVERIFY(!res.trace[1].ok); // Opt-in sample gate denied it cleanly
        QVERIFY(res.finalAssistantText.contains(QStringLiteral("DEFAULT SYSDATE")));
    }

    void testAdversarialConverterCriticRefinementAndAntiOscillation() {
        quesail::MigrationTaskPlan plan;
        plan.taskId = QStringLiteral("task_adv_pkg");

        quesail::MigrationObjectPlan pkg;
        pkg.objectKey = QStringLiteral("package:sales:pkg_orders");
        pkg.schema = QStringLiteral("sales");
        pkg.name = QStringLiteral("pkg_orders");
        pkg.targetName = QStringLiteral("PKG_ORDERS");
        pkg.kind = quesail::MigrationObjectKind::Package;
        pkg.disposition = quesail::ConversionDisposition::Compatible;
        pkg.allowAiSuggestion = true;
        pkg.sourceDdl = QStringLiteral(
            "CREATE OR REPLACE PACKAGE sales.pkg_orders AS\n"
            "  TYPE t_id_list IS TABLE OF NUMBER;\n"
            "  e_invalid_order EXCEPTION;\n"
            "  PROCEDURE create_order(p_id INT);\n"
            "END pkg_orders;\n"
            "CREATE OR REPLACE PACKAGE BODY sales.pkg_orders AS\n"
            "  PROCEDURE create_order(p_id INT) IS\n"
            "  BEGIN\n"
            "    INSERT INTO orders(id, ts) VALUES (p_id, GETDATE());\n"
            "  END create_order;\n"
            "  FUNCTION count_orders RETURN INT IS\n"
            "  BEGIN\n"
            "    RETURN 1;\n"
            "  END count_orders;\n"
            "END pkg_orders;\n");
        plan.objects.push_back(pkg);

        const auto decomp = quesail::decomposePlSqlPackage(pkg.sourceDdl);
        QCOMPARE(decomp.packageName, QStringLiteral("pkg_orders"));
        QCOMPARE(decomp.subprograms.size(), 2);
        QVERIFY(decomp.isLargeOrComplex);
        QVERIFY(decomp.sharedSymbolSummary.contains(QStringLiteral("t_id_list")));

        quesail::MigrationTaskMemory mem;
        mem.taskId = plan.taskId;
        mem.autonomyMode = quesail::MigrationAiAutonomyMode::GuardedAutoHeal;

        int convTurn = 0;
        bool sawCriticFeedbackInRound2 = false;
        auto mockConverter = [&](const QJsonArray &msgs, QString &respOut, QString &) -> bool {
            ++convTurn;
            if (convTurn == 1) {
                // Round 1 accidentally leaves SQL Server GETDATE()
                respOut = QStringLiteral(
                    "{\"converted_code\": \"CREATE OR REPLACE PACKAGE BODY \\\"testaaa\\\".\\\"PKG_ORDERS\\\" AS PROCEDURE create_order(p_id INT) IS BEGIN INSERT INTO orders(id, ts) VALUES (p_id, GETDATE()); END create_order; END PKG_ORDERS;\", \"confidence\": \"中\"}");
            } else {
                // Round 2 must receive Critic's feedback about GETDATE()
                const QString fullPrompt = msgs.first().toObject().value(QStringLiteral("content")).toString() +
                                           QLatin1Char('\n') +
                                           msgs.last().toObject().value(QStringLiteral("content")).toString();
                sawCriticFeedbackInRound2 = fullPrompt.contains(QStringLiteral("GETDATE")) ||
                                            fullPrompt.contains(QStringLiteral("Critic"));
                respOut = QStringLiteral(
                    "{\"converted_code\": \"CREATE OR REPLACE PACKAGE BODY \\\"testaaa\\\".\\\"PKG_ORDERS\\\" AS PROCEDURE create_order(p_id INT) IS BEGIN INSERT INTO orders(id, ts) VALUES (p_id, SYSDATE); END create_order; END PKG_ORDERS;\", \"confidence\": \"高\"}");
            }
            return true;
        };

        auto mockExec = [](const QString &, const QString &ddl,
                           quesail::MigrationObjectKind, const QString &) -> quesail::SingleObjectExecutionResult {
            quesail::SingleObjectExecutionResult r;
            r.ok = ddl.contains(QStringLiteral("SYSDATE")) && !ddl.contains(QStringLiteral("GETDATE()"));
            if (!r.ok)
                r.errorMessage = QStringLiteral("函数 GETDATE 未声明");
            return r;
        };

        const auto res = quesail::runAdversarialPackageOrRoutineMigration(
            mem, plan, pkg.objectKey,
            quesail::DatabaseKind::SQLServer, QStringLiteral("16"),
            quesail::DatabaseKind::Dameng, QStringLiteral("8"),
            nullptr, mockExec, mockConverter, {}, {}, nullptr, 3);

        QVERIFY(sawCriticFeedbackInRound2);
        QVERIFY(res.approved);
        QVERIFY(res.targetCompiled);
        QCOMPARE(res.roundsExecuted, 2);
        QVERIFY(res.finalDdl.contains(QStringLiteral("SYSDATE")));

        // Verify anti-oscillation stops immediately if Converter repeats same candidate DDL
        int oscConvCalls = 0;
        auto oscConverter = [&](const QJsonArray &, QString &respOut, QString &) -> bool {
            ++oscConvCalls;
            respOut = QStringLiteral(
                "{\"converted_code\": \"CREATE OR REPLACE PROCEDURE \\\"testaaa\\\".\\\"PKG_ORDERS\\\" AS BEGIN INSERT INTO orders(id, ts) VALUES (1, GETDATE()); END;\", \"confidence\": \"低\"}");
            return true;
        };
        const auto oscRes = quesail::runAdversarialPackageOrRoutineMigration(
            mem, plan, pkg.objectKey,
            quesail::DatabaseKind::SQLServer, QStringLiteral("16"),
            quesail::DatabaseKind::Dameng, QStringLiteral("8"),
            nullptr, mockExec, oscConverter, {}, {}, nullptr, 3);
        QVERIFY(oscRes.stoppedByOscillation);
        QCOMPARE(oscConvCalls, 2);
    }

    void testParallelMultiAgentWorkersThreadSafetyAndBudget() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString taskDir = dir.filePath(QStringLiteral("tasks"));

        quesail::MigrationTaskPlan plan;
        plan.taskId = QStringLiteral("task_parallel_procs");
        QVector<quesail::MigrationErrorRecord> errors;

        for (int i = 0; i < 6; ++i) {
            quesail::MigrationObjectPlan proc;
            proc.objectKey = QStringLiteral("procedure:sales:p_%1").arg(i);
            proc.schema = QStringLiteral("sales");
            proc.name = QStringLiteral("p_%1").arg(i);
            proc.targetName = QStringLiteral("P_%1").arg(i);
            proc.kind = quesail::MigrationObjectKind::Procedure;
            proc.disposition = quesail::ConversionDisposition::Compatible;
            proc.allowAiSuggestion = true;
            proc.convertedDdl = QStringLiteral("CREATE PROCEDURE \"testaaa\".\"P_%1\" AS BEGIN SELECT %1; END;").arg(i);
            plan.objects.push_back(proc);

            quesail::MigrationErrorRecord err;
            err.stepId = QStringLiteral("S4");
            err.objectKey = proc.objectKey;
            err.schema = QStringLiteral("sales");
            err.objectName = proc.name;
            err.kind = quesail::MigrationObjectKind::Procedure;
            err.phase = quesail::MigrationPhase::RoutineCompile;
            err.category = quesail::MigrationErrorCategory::Syntax;
            err.errorCode = QStringLiteral("ERR_PROC_%1").arg(i);
            // Distinct error signatures so 6 separate error clusters run across parallel workers
            err.rawMessage = QStringLiteral("syntax error token_variant_%1 at line 1").arg(i);
            err.failedSql = proc.convertedDdl;
            errors.push_back(err);
        }

        quesail::MigrationTaskMemory mem;
        mem.taskId = plan.taskId;
        mem.autonomyMode = quesail::MigrationAiAutonomyMode::GuardedAutoHeal;

        QMutex execCheckMutex;
        int concurrentExecDepth = 0;
        int maxObservedExecDepth = 0;

        auto mockLlm = [&](const QJsonArray &msgs, QString &respOut, QString &) -> bool {
            QThread::msleep(25); // Encourage overlapping parallel worker execution
            Q_UNUSED(msgs);
            respOut = QStringLiteral(
                "{\"converted_code\": \"CREATE OR REPLACE PROCEDURE \\\"testaaa\\\".\\\"P_FIXED\\\"(p_id INT) AS BEGIN INSERT INTO orders(id) VALUES (p_id); END;\", \"confidence\": \"高\"}");
            return true;
        };

        auto mockExec = [&](const QString &, const QString &ddl,
                            quesail::MigrationObjectKind, const QString &) -> quesail::SingleObjectExecutionResult {
            {
                QMutexLocker lk(&execCheckMutex);
                ++concurrentExecDepth;
                if (concurrentExecDepth > maxObservedExecDepth)
                    maxObservedExecDepth = concurrentExecDepth;
            }
            QThread::msleep(10);
            {
                QMutexLocker lk(&execCheckMutex);
                --concurrentExecDepth;
            }
            quesail::SingleObjectExecutionResult r;
            r.ok = ddl.contains(QStringLiteral("INSERT INTO orders"));
            return r;
        };

        quesail::MultiAgentRepairOptions opts;
        opts.maxParallelAgents = 3;
        opts.maxTotalLlmCalls = 24;
        opts.maxAdversarialRounds = 1;
        opts.enableToolReAct = false;

        const auto sum = quesail::runMultiAgentParallelRepair(
            mem, taskDir, plan,
            quesail::DatabaseKind::SQLServer, QStringLiteral("16"),
            quesail::DatabaseKind::Dameng, QStringLiteral("8"),
            errors, mockExec, opts, mockLlm);

        QVERIFY(sum.peakParallelWorkers >= 2);
        QCOMPARE(maxObservedExecDepth, 1); // Target DB execution MUST stay serialized!
        QCOMPARE(sum.healSummary.autoHealedCount, 6);
        QCOMPARE(sum.adversarialRefinedCount, 6);

        // Verify tight LLM budget cap stops excess calls cleanly
        quesail::MigrationTaskMemory budgetMem;
        budgetMem.taskId = QStringLiteral("task_budget_cap");
        budgetMem.autonomyMode = quesail::MigrationAiAutonomyMode::GuardedAutoHeal;
        opts.maxTotalLlmCalls = 2;
        const auto budgetSum = quesail::runMultiAgentParallelRepair(
            budgetMem, taskDir, plan,
            quesail::DatabaseKind::SQLServer, QStringLiteral("16"),
            quesail::DatabaseKind::Dameng, QStringLiteral("8"),
            errors, mockExec, opts, mockLlm);
        QVERIFY(budgetSum.stoppedByLlmBudget);
        QVERIFY(budgetSum.healSummary.llmCallsMade <= 2);
    }

    void testCopilotPanelMultiAgentControls() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        DataTransferPane pane(nullptr, nullptr, dir.path());
        auto *panel = pane.findChild<MigrationCopilotPanel *>(QStringLiteral("migrationCopilotPanel"));
        QVERIFY(panel != nullptr);
        auto *aiCheck = pane.findChild<QCheckBox *>(QStringLiteral("transferEnableAiCheck"));
        QVERIFY(aiCheck != nullptr && !aiCheck->isChecked() && panel->isHidden());
        aiCheck->setChecked(true);
        QVERIFY(!panel->isHidden());

        auto *parallelSpin = panel->findChild<QSpinBox *>(QStringLiteral("copilotParallelAgentsSpin"));
        auto *advCheck = panel->findChild<QCheckBox *>(QStringLiteral("copilotAdversarialCheck"));
        auto *advBtn = pane.findChild<QToolButton *>(QStringLiteral("transferAdversarialRefineBtn"));
        auto *preBtn = pane.findChild<QToolButton *>(QStringLiteral("transferAiPreConvertBtn"));
        QVERIFY(parallelSpin != nullptr);
        QVERIFY(advCheck != nullptr);
        QVERIFY(advBtn != nullptr);
        QVERIFY(preBtn != nullptr);
        QCOMPARE(parallelSpin->value(), 3);
        QVERIFY(advCheck->isChecked());
        parallelSpin->setValue(5);
        advCheck->setChecked(false);
        QCOMPARE(panel->parallelAgentCount(), 5);
        QVERIFY(!panel->adversarialCriticEnabled());
    }

    void testPreConvertManualObjectsAndBestCandidatePreservation() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString taskDir = dir.path();

        quesail::ConnectionProfile src;
        src.driver = quesail::DatabaseKind::SQLServer;
        quesail::ConnectionProfile dst;
        dst.driver = quesail::DatabaseKind::Dameng;

        quesail::MigrationTaskPlan plan;
        plan.taskId = QStringLiteral("task_preconv_01");
        plan.sourceSchemas << QStringLiteral("sales");
        plan.targetSchema = QStringLiteral("testaaa");

        quesail::MigrationObjectPlan proc;
        proc.objectKey = QStringLiteral("procedure:sales:usp_create_order");
        proc.schema = QStringLiteral("sales");
        proc.name = QStringLiteral("usp_create_order");
        proc.targetName = QStringLiteral("usp_create_order");
        proc.kind = quesail::MigrationObjectKind::Procedure;
        proc.selected = true;
        proc.conversionStatus = quesail::DdlConversionStatus::ManualRequired;
        proc.sourceDdl = QStringLiteral(
            "CREATE PROCEDURE [sales].[usp_create_order] @items [sales].[OrderItemList] READONLY AS "
            "BEGIN INSERT INTO [sales].[orders]([id]) SELECT product_id FROM @items; END");
        proc.conversionNotes << QStringLiteral("表值参数 TVP READONLY 需要目标端行集输入映射");
        plan.objects.push_back(proc);

        quesail::MigrationTaskMemory mem;
        mem.taskId = plan.taskId;
        mem.autonomyMode = quesail::MigrationAiAutonomyMode::GuardedAutoHeal;

        quesail::MigrationLlmInvoker mockLlm = [](const QJsonArray &, QString &respOut, QString &) {
            QJsonObject root;
            root.insert(QStringLiteral("converted_code"),
                        QStringLiteral("CREATE OR REPLACE TYPE \"testaaa\".\"OrderItemType\" AS OBJECT (product_id INT);\n"
                                       "/\n"
                                       "CREATE OR REPLACE PROCEDURE \"testaaa\".\"usp_create_order\" (p_id IN INT)\n"
                                       "AS\nBEGIN\n  INSERT INTO \"testaaa\".\"orders\"(\"id\") VALUES (p_id);\nEND;\n"
                                       "/"));
            root.insert(QStringLiteral("risks"),
                        QJsonArray{QStringLiteral("表值参数已改写为集合入参，请核验调用方")});
            root.insert(QStringLiteral("confidence"), QStringLiteral("高"));
            respOut = QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact));
            return true;
        };

        quesail::MultiAgentRepairOptions opts;
        opts.maxParallelAgents = 2;
        opts.enableAdversarialCritic = true;
        opts.maxAdversarialRounds = 1;
        opts.enableToolReAct = false;

        const auto preSum = quesail::preConvertManualObjectsWithAi(
            mem, taskDir, plan,
            quesail::DatabaseKind::SQLServer, QStringLiteral("16"),
            quesail::DatabaseKind::Dameng, QStringLiteral("8"),
            opts, mockLlm);

        QCOMPARE(preSum.totalManualFound, 1);
        QCOMPARE(preSum.preConvertedCount, 1);
        QCOMPARE(plan.objects[0].conversionStatus, quesail::DdlConversionStatus::Warning);
        QVERIFY(plan.objects[0].aiPreConverted);
        QVERIFY2(!plan.objects[0].convertedDdl.contains(QRegularExpression(QStringLiteral("(?m)^\\s*/\\s*$"))),
                 qPrintable(plan.objects[0].convertedDdl));
        QVERIFY(preSum.aiStatusByObjectKey.value(proc.objectKey).contains(QStringLiteral("AI 已等价预转换")));

        // applyIdentifierCaseAndSchemaPolicy must preserve AI pre-converted DDL rather than resetting to ManualRequired.
        quesail::applyIdentifierCaseAndSchemaPolicy(
            src, dst, plan, quesail::IdentifierCasePolicy::Preserve, false);
        QCOMPARE(plan.objects[0].conversionStatus, quesail::DdlConversionStatus::Warning);
        QVERIFY(plan.objects[0].convertedDdl.contains(QStringLiteral("CREATE OR REPLACE PROCEDURE"), Qt::CaseInsensitive));

        // When target execution fails all rounds, runMultiAgentParallelRepair must still expose bestCandidateDdls & aiStatusByObjectKey.
        quesail::MigrationErrorRecord err;
        err.stepId = QStringLiteral("S4");
        err.objectKey = proc.objectKey;
        err.schema = proc.schema;
        err.objectName = proc.name;
        err.kind = proc.kind;
        err.phase = quesail::MigrationPhase::RoutineCompile;
        err.category = quesail::MigrationErrorCategory::Syntax;
        err.rawMessage = QStringLiteral("编译失败");
        err.failedSql = plan.objects[0].convertedDdl;

        quesail::MigrationObjectExecutor alwaysFailExec = [](const QString &, const QString &,
                                                             quesail::MigrationObjectKind, const QString &) {
            quesail::SingleObjectExecutionResult res;
            res.ok = false;
            res.errorMessage = QStringLiteral("无效的表或视图名[orders]");
            return res;
        };

        const auto failSum = quesail::runMultiAgentParallelRepair(
            mem, taskDir, plan,
            quesail::DatabaseKind::SQLServer, QStringLiteral("16"),
            quesail::DatabaseKind::Dameng, QStringLiteral("8"),
            {err}, alwaysFailExec, opts, mockLlm);

        QCOMPARE(failSum.healSummary.autoHealedCount, 0);
        QCOMPARE(failSum.healSummary.manualQueueCount, 1);
        QVERIFY(failSum.bestCandidateDdls.contains(proc.objectKey));
        QVERIFY(failSum.bestCandidateDdls.value(proc.objectKey).contains(QStringLiteral("usp_create_order")));
        QVERIFY(failSum.aiStatusByObjectKey.value(proc.objectKey).contains(QStringLiteral("AI")));

        // Verify per-object completion callback & stage-ordered scheduling in preConvertManualObjectsWithAi
        quesail::MigrationObjectPlan trigObj;
        trigObj.objectKey = QStringLiteral("trigger:sales:trg_late");
        trigObj.schema = QStringLiteral("sales");
        trigObj.name = QStringLiteral("trg_late");
        trigObj.targetName = QStringLiteral("trg_late");
        trigObj.kind = quesail::MigrationObjectKind::Trigger;
        trigObj.selected = true;
        trigObj.allowAiSuggestion = true;
        trigObj.conversionStatus = quesail::DdlConversionStatus::ManualRequired;
        trigObj.sourceDdl = QStringLiteral("CREATE TRIGGER sales.trg_late ON sales.orders AFTER INSERT AS BEGIN SELECT 1; END");

        quesail::MigrationObjectPlan seqObj;
        seqObj.objectKey = QStringLiteral("sequence:sales:seq_early");
        seqObj.schema = QStringLiteral("sales");
        seqObj.name = QStringLiteral("seq_early");
        seqObj.targetName = QStringLiteral("seq_early");
        seqObj.kind = quesail::MigrationObjectKind::Sequence;
        seqObj.selected = true;
        seqObj.allowAiSuggestion = true;
        seqObj.conversionStatus = quesail::DdlConversionStatus::ManualRequired;
        seqObj.sourceDdl = QStringLiteral("CREATE SEQUENCE sales.seq_early START WITH 1");

        quesail::MigrationTaskPlan orderedPlan;
        orderedPlan.objects = {trigObj, proc, seqObj}; // Out-of-order: Trigger -> Procedure -> Sequence
        quesail::MigrationTaskMemory orderedMem;
        orderedMem.taskId = QStringLiteral("task_ordered_cb");
        orderedMem.autonomyMode = quesail::MigrationAiAutonomyMode::GuardedAutoHeal;

        quesail::MultiAgentRepairOptions seqOpts = opts;
        seqOpts.maxParallelAgents = 1;
        QStringList callbackKeys;
        const auto cbSum = quesail::preConvertManualObjectsWithAi(
            orderedMem, taskDir, orderedPlan,
            quesail::DatabaseKind::SQLServer, QStringLiteral("16"),
            quesail::DatabaseKind::Dameng, QStringLiteral("8"),
            seqOpts, mockLlm, {}, nullptr, {}, {},
            [&](const quesail::MigrationObjectPlan &doneObj, const QString &) {
                callbackKeys.append(doneObj.objectKey);
            });
        QCOMPARE(cbSum.totalManualFound, 3);
        QCOMPARE(callbackKeys.size(), 3);
        // Sequence (stage 1) must be processed before Procedure (stage 6) which is before Trigger (stage 7)
        QCOMPARE(callbackKeys.at(0), seqObj.objectKey);
        QCOMPARE(callbackKeys.at(1), proc.objectKey);
        QCOMPARE(callbackKeys.at(2), trigObj.objectKey);
    }

    void testDegradedRewriteAndFailureRootCauses() {
        QTemporaryDir tempDir;
        QVERIFY(tempDir.isValid());
        const QString taskDir = tempDir.path();

        // 1. Prompt & JSON parsing for architectural degraded rewrites
        quesail::MigrationTaskPlan dmPlan;
        dmPlan.taskId = QStringLiteral("task_degraded_dm8");
        dmPlan.sourceSchemas = {QStringLiteral("sales")};
        dmPlan.targetSchema = QStringLiteral("testaaa");

        quesail::MigrationObjectPlan uspCreate;
        uspCreate.objectKey = QStringLiteral("procedure:sales:usp_create_order");
        uspCreate.schema = QStringLiteral("sales");
        uspCreate.name = QStringLiteral("usp_create_order");
        uspCreate.targetName = QStringLiteral("usp_create_order");
        uspCreate.kind = quesail::MigrationObjectKind::Procedure;
        uspCreate.selected = true;
        uspCreate.allowAiSuggestion = true;
        uspCreate.disposition = quesail::ConversionDisposition::ManualRequired;
        uspCreate.conversionStatus = quesail::DdlConversionStatus::ManualRequired;
        uspCreate.conversionNotes = {
            QStringLiteral("表值参数 TVP READONLY 需要目标端行集输入及调用接口映射"),
            QStringLiteral("例程的异常传播和事务回滚边界需要目标库映射"),
            QStringLiteral("生成主键必须绑定到当前 INSERT，需保留作用域及并发语义")
        };
        uspCreate.sourceDdl = QStringLiteral(
            "CREATE PROCEDURE sales.usp_create_order\n"
            "    @customer_id INT,\n"
            "    @items sales.OrderItemList READONLY,\n"
            "    @order_id INT OUTPUT\n"
            "AS\n"
            "BEGIN\n"
            "    SET NOCOUNT ON;\n"
            "    SET XACT_ABORT ON;\n"
            "    IF NOT EXISTS (SELECT 1 FROM sales.customers WHERE customer_id = @customer_id)\n"
            "        THROW 50001, N'客户不存在', 1;\n"
            "    BEGIN TRY\n"
            "        BEGIN TRANSACTION;\n"
            "        INSERT sales.orders(customer_id, order_date, status)\n"
            "        VALUES (@customer_id, CAST(SYSDATETIME() AS DATE), N'processing');\n"
            "        SET @order_id = CAST(SCOPE_IDENTITY() AS INT);\n"
            "        INSERT sales.order_items(order_id, product_id, quantity, unit_price)\n"
            "        SELECT @order_id, i.product_id, i.quantity, i.unit_price FROM @items i;\n"
            "        COMMIT TRANSACTION;\n"
            "    END TRY\n"
            "    BEGIN CATCH\n"
            "        IF @@TRANCOUNT > 0 ROLLBACK TRANSACTION;\n"
            "        THROW;\n"
            "    END CATCH;\n"
            "END;");

        quesail::MigrationObjectPlan trgAudit;
        trgAudit.objectKey = QStringLiteral("trigger:sales:trg_order_items_audit");
        trgAudit.schema = QStringLiteral("sales");
        trgAudit.name = QStringLiteral("trg_order_items_audit");
        trgAudit.targetName = QStringLiteral("trg_order_items_audit");
        trgAudit.kind = quesail::MigrationObjectKind::Trigger;
        trgAudit.selected = true;
        trgAudit.allowAiSuggestion = true;
        trgAudit.disposition = quesail::ConversionDisposition::ManualRequired;
        trgAudit.conversionStatus = quesail::DdlConversionStatus::ManualRequired;
        trgAudit.conversionNotes = {
            QStringLiteral("语句级触发器依赖 INSERTED / DELETED 行集，须保留每条 DML 的完整前后镜像"),
            QStringLiteral("FOR JSON 的行集聚合、NULL 字段和空行集行为需要目标库映射")
        };
        trgAudit.sourceDdl = QStringLiteral(
            "CREATE TRIGGER sales.trg_order_items_audit\n"
            "ON sales.order_items\n"
            "AFTER INSERT, UPDATE, DELETE\n"
            "AS\n"
            "BEGIN\n"
            "    SET NOCOUNT ON;\n"
            "    DECLARE @action NVARCHAR(20) =\n"
            "        CASE WHEN EXISTS (SELECT 1 FROM inserted) AND EXISTS (SELECT 1 FROM deleted) THEN N'UPDATE'\n"
            "             WHEN EXISTS (SELECT 1 FROM inserted) THEN N'INSERT'\n"
            "             ELSE N'DELETE' END;\n"
            "    INSERT audit.change_log(table_name, action, payload, changed_by)\n"
            "    SELECT N'sales.order_items', @action,\n"
            "           (SELECT x.source, x.order_item_id FROM (SELECT N'inserted' AS source, order_item_id FROM inserted UNION ALL SELECT N'deleted', order_item_id FROM deleted) x FOR JSON PATH, INCLUDE_NULL_VALUES),\n"
            "           SUSER_SNAME();\n"
            "END;");

        dmPlan.objects = {uspCreate, trgAudit};

        quesail::MigrationTaskMemory dmMem;
        dmMem.taskId = dmPlan.taskId;
        dmMem.autonomyMode = quesail::MigrationAiAutonomyMode::GuardedAutoHeal;

        const QJsonArray fixMsgs = quesail::buildMigrationAgentFixMessages(
            dmMem, dmPlan, uspCreate.objectKey,
            quesail::DatabaseKind::SQLServer, QStringLiteral("16"),
            quesail::DatabaseKind::Dameng, QStringLiteral("8"));
        QVERIFY(!fixMsgs.isEmpty());
        QString combinedPrompt;
        for (const QJsonValue &val : fixMsgs)
            combinedPrompt += val.toObject().value(QStringLiteral("content")).toString() + QLatin1Char('\n');
        QVERIFY2(combinedPrompt.contains(QStringLiteral("[架构降级参考改写协议")),
                 qPrintable(combinedPrompt));

        quesail::AiConversionSuggestion parsedSug;
        std::optional<quesail::MigrationVerifiedRule> parsedRule;
        bool parsedDegraded = false;
        QStringList parsedTradeoffs;
        const QString jsonResp = QStringLiteral(
            "{\n"
            "  \"converted_code\": \"CREATE OR REPLACE PROCEDURE \\\"testaaa\\\".\\\"usp_create_order\\\" (p_customer_id IN INT) AS BEGIN NULL; END;\",\n"
            "  \"changes\": [{\"original\": \"TVP READONLY\", \"converted\": \"staging table\", \"reason\": \"arch downgrade\"}],\n"
            "  \"risks\": [\"Check transaction boundary\"],\n"
            "  \"confidence\": \"中\",\n"
            "  \"degraded_rewrite\": true,\n"
            "  \"semantic_tradeoffs\": [\"调用方需先写入暂存表\"]\n"
            "}");
        QVERIFY(quesail::parseMigrationAgentFixResponse(
            jsonResp, parsedSug, &parsedRule, &parsedDegraded, &parsedTradeoffs));
        QVERIFY(parsedDegraded);
        QCOMPARE(parsedTradeoffs, QStringList{QStringLiteral("调用方需先写入暂存表")});
        QVERIFY(parsedSug.risks.join(QLatin1Char('\n')).contains(QStringLiteral("[架构降级差异]")));

        // 2. Deterministic offline SQL Server -> DM8 degraded rewrite for TVP procedure & INSERTED/DELETED+FOR JSON trigger
        const auto procProp = quesail::proposeMigrationObjectFix(
            dmMem, dmPlan,
            quesail::DatabaseKind::SQLServer, QStringLiteral("16"),
            quesail::DatabaseKind::Dameng, QStringLiteral("8"),
            uspCreate.objectKey);
        QVERIFY(!procProp.suggestion.convertedCode.trimmed().isEmpty());
        QVERIFY(procProp.degradedRewrite);
        QVERIFY(!procProp.autoExecuteEligible);
        QVERIFY2(procProp.guard.allowed, qPrintable(procProp.guard.blockedReasons.join(QStringLiteral("; "))));
        QVERIFY(!procProp.semanticTradeoffs.isEmpty());
        QVERIFY(procProp.suggestion.convertedCode.contains(QStringLiteral("CREATE OR REPLACE PROCEDURE"), Qt::CaseInsensitive));

        const auto trigProp = quesail::proposeMigrationObjectFix(
            dmMem, dmPlan,
            quesail::DatabaseKind::SQLServer, QStringLiteral("16"),
            quesail::DatabaseKind::Dameng, QStringLiteral("8"),
            trgAudit.objectKey);
        QVERIFY(!trigProp.suggestion.convertedCode.trimmed().isEmpty());
        QVERIFY(trigProp.degradedRewrite);
        QVERIFY(!trigProp.autoExecuteEligible);
        QVERIFY2(trigProp.guard.allowed, qPrintable(trigProp.guard.blockedReasons.join(QStringLiteral("; "))));
        QVERIFY(!trigProp.semanticTradeoffs.isEmpty());
        QVERIFY(trigProp.suggestion.convertedCode.contains(QStringLiteral("CREATE OR REPLACE TRIGGER"), Qt::CaseInsensitive));

        // 3. Proactive preConvertManualObjectsWithAi with null llmInvoker + exportFailedObjectsSql
        quesail::MultiAgentRepairOptions preOpts;
        preOpts.maxParallelAgents = 2;
        preOpts.maxTotalLlmCalls = 10;
        preOpts.maxAdversarialRounds = 1;
        preOpts.enableToolReAct = false;

        quesail::MigrationTaskMemory preMem;
        preMem.taskId = dmPlan.taskId;
        preMem.autonomyMode = quesail::MigrationAiAutonomyMode::GuardedAutoHeal;

        const auto preSum = quesail::preConvertManualObjectsWithAi(
            preMem, taskDir, dmPlan,
            quesail::DatabaseKind::SQLServer, QStringLiteral("16"),
            quesail::DatabaseKind::Dameng, QStringLiteral("8"),
            preOpts);
        QCOMPARE(preSum.totalManualFound, 2);
        QVERIFY2(!dmPlan.objects[0].convertedDdl.trimmed().isEmpty(),
                 qPrintable(preSum.aiStatusByObjectKey.value(uspCreate.objectKey)));
        QVERIFY2(!dmPlan.objects[1].convertedDdl.trimmed().isEmpty(),
                 qPrintable(preSum.aiStatusByObjectKey.value(trgAudit.objectKey)));
        QVERIFY(dmPlan.objects[0].conversionNotes.join(QLatin1Char('\n')).contains(QStringLiteral("[架构降级差异]")));
        QVERIFY(dmPlan.objects[1].conversionNotes.join(QLatin1Char('\n')).contains(QStringLiteral("[架构降级差异]")));

        quesail::MigrationErrorRecord errProc;
        errProc.stepId = QStringLiteral("S4");
        errProc.objectKey = uspCreate.objectKey;
        errProc.schema = uspCreate.schema;
        errProc.objectName = uspCreate.name;
        errProc.kind = uspCreate.kind;
        errProc.phase = quesail::MigrationPhase::RoutineCompile;
        errProc.category = quesail::MigrationErrorCategory::Syntax;
        errProc.rawMessage = QStringLiteral("需确认参考改写 DDL");
        errProc.suggestedAction = preSum.aiStatusByObjectKey.value(uspCreate.objectKey);

        quesail::FailedObjectExportContext exportCtx;
        exportCtx.sourceDriver = quesail::DatabaseKind::SQLServer;
        exportCtx.sourceVersion = QStringLiteral("16.00.4325");
        exportCtx.targetDriver = quesail::DatabaseKind::Dameng;
        exportCtx.targetVersion = QStringLiteral("DM8");

        const QString diagSql = quesail::exportFailedObjectsSql(
            dmPlan, {errProc}, {}, exportCtx);
        QVERIFY2(diagSql.contains(QStringLiteral("-- [AI 转换 / 精修诊断]")), qPrintable(diagSql));
        QVERIFY2(diagSql.contains(QStringLiteral("CREATE OR REPLACE PROCEDURE")), qPrintable(diagSql));
        QVERIFY2(!diagSql.contains(QStringLiteral("(无将要执行的目标库 DDL")), qPrintable(diagSql));

        // 4. Failure root-cause classification & propagation across all 5 categories
        quesail::MigrationTaskPlan nonDmPlan;
        nonDmPlan.taskId = QStringLiteral("task_failure_causes");
        nonDmPlan.sourceSchemas = {QStringLiteral("app")};
        nonDmPlan.targetSchema = QStringLiteral("app");

        quesail::MigrationObjectPlan pgProc;
        pgProc.objectKey = QStringLiteral("procedure:app:p_sync");
        pgProc.schema = QStringLiteral("app");
        pgProc.name = QStringLiteral("p_sync");
        pgProc.targetName = QStringLiteral("p_sync");
        pgProc.kind = quesail::MigrationObjectKind::Procedure;
        pgProc.selected = true;
        pgProc.allowAiSuggestion = true;
        pgProc.disposition = quesail::ConversionDisposition::ManualRequired;
        pgProc.conversionStatus = quesail::DdlConversionStatus::ManualRequired;
        pgProc.sourceDdl = QStringLiteral(
            "CREATE PROCEDURE app.p_sync()\n"
            "BEGIN\n"
            "  DECLARE EXIT HANDLER FOR SQLEXCEPTION RESIGNAL;\n"
            "  PREPARE dynamic_stmt FROM @dyn_sql;\n"
            "  EXECUTE dynamic_stmt;\n"
            "  DEALLOCATE PREPARE dynamic_stmt;\n"
            "END;");
        nonDmPlan.objects = {pgProc};

        // 4a. unconfigured
        {
            quesail::MigrationTaskMemory m;
            m.taskId = QStringLiteral("m_unconf");
            m.autonomyMode = quesail::MigrationAiAutonomyMode::GuardedAutoHeal;
            const auto prop = quesail::proposeMigrationObjectFix(
                m, nonDmPlan,
                quesail::DatabaseKind::MySQL, QStringLiteral("8.0"),
                quesail::DatabaseKind::PostgreSQL, QStringLiteral("16"),
                pgProc.objectKey);
            QCOMPARE(prop.failureCategory, QStringLiteral("unconfigured"));
            QVERIFY(!prop.failureDetail.isEmpty());

            const auto adv = quesail::runAdversarialPackageOrRoutineMigration(
                m, nonDmPlan, pgProc.objectKey,
                quesail::DatabaseKind::MySQL, QStringLiteral("8.0"),
                quesail::DatabaseKind::PostgreSQL, QStringLiteral("16"),
                nullptr, {}, {}, {}, {}, nullptr, 1);
            QVERIFY(!adv.approved);
            QCOMPARE(adv.failureCategory, QStringLiteral("unconfigured"));
            QVERIFY(!adv.rounds.isEmpty());
            QCOMPARE(adv.rounds[0].converterFailureCategory, QStringLiteral("unconfigured"));

            quesail::MigrationTaskPlan pCopy = nonDmPlan;
            const auto pre = quesail::preConvertManualObjectsWithAi(
                m, taskDir, pCopy,
                quesail::DatabaseKind::MySQL, QStringLiteral("8.0"),
                quesail::DatabaseKind::PostgreSQL, QStringLiteral("16"),
                preOpts);
            QCOMPARE(pre.preConvertedCount, 0);
            QVERIFY2(pre.aiStatusByObjectKey.value(pgProc.objectKey).contains(QStringLiteral("unconfigured")),
                     qPrintable(pre.aiStatusByObjectKey.value(pgProc.objectKey)));
            QVERIFY(pCopy.objects[0].conversionNotes.join(QLatin1Char('\n')).contains(QStringLiteral("unconfigured")));
        }

        // 4b. budget_exhausted
        {
            quesail::MigrationTaskMemory m;
            m.taskId = QStringLiteral("m_budget");
            m.autonomyMode = quesail::MigrationAiAutonomyMode::GuardedAutoHeal;
            quesail::MigrationLlmInvoker budgetLlm = [](const QJsonArray &, QString &, QString &errOut) {
                errOut = QStringLiteral("LLM token budget exhausted");
                return false;
            };
            const auto prop = quesail::proposeMigrationObjectFix(
                m, nonDmPlan,
                quesail::DatabaseKind::MySQL, QStringLiteral("8.0"),
                quesail::DatabaseKind::PostgreSQL, QStringLiteral("16"),
                pgProc.objectKey, nullptr, budgetLlm);
            QCOMPARE(prop.failureCategory, QStringLiteral("budget_exhausted"));
            QVERIFY(prop.failureDetail.contains(QStringLiteral("budget")));
        }

        // 4c. llm_error
        {
            quesail::MigrationTaskMemory m;
            m.taskId = QStringLiteral("m_llm_err");
            m.autonomyMode = quesail::MigrationAiAutonomyMode::GuardedAutoHeal;
            quesail::MigrationLlmInvoker errLlm = [](const QJsonArray &, QString &, QString &errOut) {
                errOut = QStringLiteral("HTTP 429 rate limited");
                return false;
            };
            const auto prop = quesail::proposeMigrationObjectFix(
                m, nonDmPlan,
                quesail::DatabaseKind::MySQL, QStringLiteral("8.0"),
                quesail::DatabaseKind::PostgreSQL, QStringLiteral("16"),
                pgProc.objectKey, nullptr, errLlm);
            QCOMPARE(prop.failureCategory, QStringLiteral("llm_error"));
            QVERIFY(prop.failureDetail.contains(QStringLiteral("HTTP 429")));

            const auto adv = quesail::runAdversarialPackageOrRoutineMigration(
                m, nonDmPlan, pgProc.objectKey,
                quesail::DatabaseKind::MySQL, QStringLiteral("8.0"),
                quesail::DatabaseKind::PostgreSQL, QStringLiteral("16"),
                nullptr, {}, errLlm, {}, {}, nullptr, 1);
            QVERIFY(!adv.approved);
            QCOMPARE(adv.failureCategory, QStringLiteral("llm_error"));
            QVERIFY(adv.failureDetail.contains(QStringLiteral("HTTP 429")));
        }

        // 4d. parse_error
        {
            quesail::MigrationTaskMemory m;
            m.taskId = QStringLiteral("m_parse_err");
            m.autonomyMode = quesail::MigrationAiAutonomyMode::GuardedAutoHeal;
            quesail::MigrationLlmInvoker badJsonLlm = [](const QJsonArray &, QString &replyOut, QString &) {
                replyOut = QStringLiteral("Sorry, I cannot process this right now without SQL blocks.");
                return true;
            };
            const auto prop = quesail::proposeMigrationObjectFix(
                m, nonDmPlan,
                quesail::DatabaseKind::MySQL, QStringLiteral("8.0"),
                quesail::DatabaseKind::PostgreSQL, QStringLiteral("16"),
                pgProc.objectKey, nullptr, badJsonLlm);
            QCOMPARE(prop.failureCategory, QStringLiteral("parse_error"));
            QVERIFY(!prop.failureDetail.isEmpty());
        }

        // 4e. empty_or_comment_only
        {
            quesail::MigrationTaskMemory m;
            m.taskId = QStringLiteral("m_empty_sql");
            m.autonomyMode = quesail::MigrationAiAutonomyMode::GuardedAutoHeal;
            quesail::MigrationLlmInvoker commentOnlyLlm = [](const QJsonArray &, QString &replyOut, QString &) {
                replyOut = QStringLiteral("{\"converted_code\": \"-- TODO: implement manually\", \"confidence\": \"低\"}");
                return true;
            };
            const auto prop = quesail::proposeMigrationObjectFix(
                m, nonDmPlan,
                quesail::DatabaseKind::MySQL, QStringLiteral("8.0"),
                quesail::DatabaseKind::PostgreSQL, QStringLiteral("16"),
                pgProc.objectKey, nullptr, commentOnlyLlm);
            QCOMPARE(prop.failureCategory, QStringLiteral("empty_or_comment_only"));
            QVERIFY(!prop.failureDetail.isEmpty());
        }
    }

    void migrationReportHtmlSidebarAndPortraits() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        quesail::MigrationTaskReport report;
        report.taskId = QStringLiteral("task_sidebar_portrait");
        report.sourceName = QStringLiteral("src_mysql");
        report.targetName = QStringLiteral("dst_opengauss");
        report.sourceDriver = quesail::DatabaseKind::MySQL;
        report.targetDriver = quesail::DatabaseKind::OpenGauss;
        report.sourceVersion = QStringLiteral("8.4.11");
        report.targetVersion = QStringLiteral("5.0.0");
        report.startedAt = QStringLiteral("2027-01-02T07:00:00");
        report.finishedAt = QStringLiteral("2027-01-02T07:01:00");
        report.elapsedMs = 60000;
        report.modeSummary = QStringLiteral("结构 + 数据");
        report.totalMigratedRows = 1200;
        report.sourceTotalBytes = 1048576;
        report.targetTotalBytes = 1310720;

        quesail::SourceDatabasePortrait sp;
        sp.databaseKind = quesail::DatabaseKind::MySQL;
        sp.version = QStringLiteral("8.4.11");
        sp.charset = QStringLiteral("utf8mb4");
        sp.collation = QStringLiteral("utf8mb4_0900_ai_ci");
        sp.instanceName = QStringLiteral("mysql-prod-01");
        sp.totalEstimatedRows = 1200;
        sp.totalEstimatedBytes = 1048576;
        sp.objectCounts.insert(quesail::MigrationObjectKind::Table, 2);
        sp.schemas.append(quesail::MigrationSchemaSummary{QStringLiteral("shop"), 2, 2, 1048576, true});
        quesail::SourceTablePortrait bigTbl;
        bigTbl.schema = QStringLiteral("shop");
        bigTbl.name = QStringLiteral("orders");
        bigTbl.rowCount = 1000;
        bigTbl.sizeBytes = 900000;
        bigTbl.hasLob = true;
        bigTbl.hasPrimaryKey = false;
        bigTbl.lobColumns = QStringList{QStringLiteral("payload")};
        sp.topLargestTables.append(bigTbl);
        sp.lobTables.append(bigTbl);
        sp.noPrimaryKeyTables.append(bigTbl);
        quesail::CircularDependencyCycle cyc;
        cyc.tables = QStringList{QStringLiteral("orders"), QStringLiteral("payments"), QStringLiteral("orders")};
        sp.circularFkTables.append(cyc);
        quesail::CompatibilityRiskItem risk;
        risk.schema = QStringLiteral("shop");
        risk.objectName = QStringLiteral("orders");
        risk.kind = quesail::MigrationObjectKind::Table;
        risk.riskCategory = QStringLiteral("字段类型");
        risk.detail = QStringLiteral("TINYINT(1) 映射 BOOLEAN");
        risk.recommendedHandling = QStringLiteral("自动转换");
        sp.compatibilityRisks.append(risk);
        report.sourcePortrait = sp;

        quesail::TargetDatabasePortrait tp;
        tp.databaseKind = quesail::DatabaseKind::OpenGauss;
        tp.version = QStringLiteral("5.0.0");
        tp.schemaName = QStringLiteral("public");
        tp.exists = true;
        tp.existingObjectCount = 3;
        tp.existingObjects = QStringList{QStringLiteral("legacy_a"), QStringLiteral("legacy_b"), QStringLiteral("legacy_c")};
        tp.charset = QStringLiteral("UTF8");
        tp.collation = QStringLiteral("en_US.UTF-8");
        tp.availableBytes = 1073741824LL;
        tp.tablespaceCapacityBytes = 2147483648LL;
        tp.indexOverheadFactor = 1.3;
        tp.sourceEstimatedBytes = 1048576;
        tp.estimatedRequiredBytes = 1363148;
        tp.spaceStatus = QStringLiteral("充足");
        tp.detail = QStringLiteral("目标库连接正常，可写权限通过");
        report.targetPortrait = tp;

        quesail::PreCheckItem chk;
        chk.id = QStringLiteral("chk_space");
        chk.category = QStringLiteral("容量");
        chk.title = QStringLiteral("目标磁盘空间");
        chk.summary = QStringLiteral("可用空间充足");
        chk.severity = quesail::PreCheckSeverity::Pass;
        report.preChecks.append(chk);

        quesail::MigrationObjectResult obj;
        obj.schema = QStringLiteral("shop");
        obj.objectName = QStringLiteral("orders");
        obj.targetName = QStringLiteral("orders");
        obj.kind = quesail::MigrationObjectKind::Table;
        obj.stageOrder = 2;
        obj.status = QStringLiteral("success");
        obj.sourceRows = 1000;
        obj.migratedRows = 1000;
        obj.targetRows = 1000;
        obj.elapsedMs = 1500;
        report.objects.append(obj);

        const QString html = quesail::renderMigrationReportHtml(report);
        QVERIFY(html.contains(QStringLiteral("<aside class=\"report-sidebar\"")));
        QVERIFY(html.contains(QStringLiteral("<nav class=\"sidebar-nav\"")));
        QVERIFY(html.contains(QStringLiteral("@media print")));
        for (const char *secId : {"sec-overview", "sec-source-portrait", "sec-target-portrait", "sec-phases", "sec-objects"}) {
            QVERIFY2(html.contains(QStringLiteral("href=\"#%1\"").arg(QLatin1String(secId))), secId);
            QVERIFY2(html.contains(QStringLiteral("id=\"%1\"").arg(QLatin1String(secId))), secId);
        }
        QVERIFY(html.contains(QStringLiteral("mysql-prod-01")));
        QVERIFY(html.contains(QStringLiteral("utf8mb4")));
        QVERIFY(html.contains(QStringLiteral("TINYINT(1)")));
        QVERIFY(html.contains(QStringLiteral("legacy_a")));
        QVERIFY(html.contains(QStringLiteral("与源库字符集不同")));
        QVERIFY(html.contains(QStringLiteral("目标库连接正常，可写权限通过")));
        QVERIFY(html.contains(QStringLiteral("迁移前检查摘要")));

        // Persistence round-trip & legacy backfill
        quesail::MigrationTaskRecord rec;
        rec.taskId = report.taskId;
        rec.title = QStringLiteral("sidebar portrait test");
        rec.report = report;
        QString err;
        QVERIFY2(quesail::saveMigrationTask(dir.path(), rec, &err), qPrintable(err));
        quesail::MigrationTaskRecord loaded;
        QVERIFY(quesail::loadMigrationTask(dir.path(), rec.taskId, loaded));
        QCOMPARE(loaded.report.sourcePortrait.instanceName, QStringLiteral("mysql-prod-01"));
        QCOMPARE(loaded.report.targetPortrait.existingObjectCount, 3);

        quesail::MigrationTaskRecord legacy;
        legacy.taskId = QStringLiteral("task_legacy_backfill");
        legacy.title = QStringLiteral("legacy");
        legacy.sourcePortrait = sp;
        legacy.targetPortrait = tp;
        QVERIFY2(quesail::saveMigrationTask(dir.path(), legacy, &err), qPrintable(err));
        quesail::MigrationTaskRecord loadedLegacy;
        QVERIFY(quesail::loadMigrationTask(dir.path(), legacy.taskId, loadedLegacy));
        QCOMPARE(loadedLegacy.report.sourcePortrait.instanceName, QStringLiteral("mysql-prod-01"));
        QCOMPARE(loadedLegacy.report.targetPortrait.schemaName, QStringLiteral("public"));

        // PDF & DOCX sanitization check
        const QString pdfPath = dir.filePath(QStringLiteral("portrait.pdf"));
        QVERIFY2(quesail::ui::exportHtmlReportToPdf(html, pdfPath, QStringLiteral("PortraitReport"), &err), qPrintable(err));
        QFile pdfFile(pdfPath);
        QVERIFY(pdfFile.open(QIODevice::ReadOnly));
        QVERIFY(pdfFile.readAll().startsWith("%PDF-"));

        const QString docxPath = dir.filePath(QStringLiteral("portrait.docx"));
        QVERIFY2(quesail::ui::exportHtmlReportToDocx(html, docxPath, QStringLiteral("PortraitReport"), &err), qPrintable(err));
        QProcess unzipDoc;
        unzipDoc.start(QStringLiteral("unzip"), {QStringLiteral("-p"), docxPath, QStringLiteral("word/document.xml")});
        if (unzipDoc.waitForFinished(5000) && unzipDoc.exitCode() == 0) {
            const QString xml = QString::fromUtf8(unzipDoc.readAllStandardOutput());
            QVERIFY(xml.contains(QStringLiteral("源库画像")));
            QVERIFY(xml.contains(QStringLiteral("目标库概况")));
            QVERIFY(!xml.contains(QStringLiteral("IntersectionObserver")));
            QVERIFY(!xml.contains(QStringLiteral("目录导航")));
        }
    }
};

QTEST_MAIN(MigrationAgentTest)
#include "migration_agent_test.moc"
