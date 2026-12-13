#include "quesail/migration_agent.hpp"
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
#include <QLineEdit>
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
};

QTEST_MAIN(MigrationAgentTest)
#include "migration_agent_test.moc"
