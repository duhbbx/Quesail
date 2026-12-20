// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "migration_memory.hpp"
#include "ai_completion.hpp"
#include "pii_masking.hpp"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>
#include <optional>

namespace quesail {

struct MigrationErrorCluster {
    QString signature;
    QString phase; // "S4", "S5", "S6"
    MigrationErrorCategory category = MigrationErrorCategory::Other;
    QString errorCode;
    QString sampleMessage;
    QString representativeObjectKey;
    QStringList memberObjectKeys;
    bool autoHealEligible = false;
    QString ineligibleReason;
};

struct MigrationSafetyGuardResult {
    bool allowed = false;
    bool syntaxChecked = false;
    bool duplicateAttempt = false;
    QStringList blockedReasons;
    QStringList warnings;
};

struct MigrationAiFixProposal {
    QString objectKey;
    QString clusterSignature;
    AiConversionSuggestion suggestion;
    std::optional<MigrationVerifiedRule> suggestedRule;
    QStringList referencedMemoryIds;
    bool usedL2Rule = false;
    bool usedRemoteLlm = false;
    MigrationSafetyGuardResult guard;
    bool autoExecuteEligible = false;
    QString failureCategory;   // "unconfigured" / "llm_error" / "budget_exhausted" / "parse_error" / "empty_or_comment_only" / "guard_blocked"
    QString failureDetail;
    bool degradedRewrite = false;
    QStringList semanticTradeoffs;
};

struct MigrationAutoHealEvent {
    QString timestamp;
    QString objectKey;
    QString clusterSignature;
    QString status; // "rule_hit" / "llm_called" / "guard_blocked" / "healed" / "batch_healed" / "failed" / "skipped_mode" / "skipped_ineligible"
    QString detail;
};

struct MigrationAutoHealSummary {
    int clustersTotal = 0;
    int clustersEligible = 0;
    int llmCallsMade = 0;
    int ruleHits = 0;
    int autoHealedCount = 0;
    int batchRuleHealedCount = 0;
    int guardBlockedCount = 0;
    int manualQueueCount = 0;
    QStringList healedObjectKeys;
    QStringList failedObjectKeys;
    QVector<MigrationAutoHealEvent> events;
};

using MigrationLlmInvoker = std::function<bool(const QJsonArray &messages, QString &responseOut, QString &errorOut)>;
using MigrationObjectExecutor = std::function<SingleObjectExecutionResult(
    const QString &objectKey, const QString &targetDdl, MigrationObjectKind kind, const QString &targetName)>;
using MigrationAutoHealProgress = std::function<void(const MigrationAutoHealEvent &event)>;

/** Computes a normalized error cluster signature by stripping line numbers, coordinates, and object names. */
QString normalizeMigrationErrorSignature(const QString &errorCode,
                                         const QString &rawMessage,
                                         MigrationPhase phase,
                                         MigrationErrorCategory category);

/** Checks whether a failure record falls within the L2 Guarded Auto-Heal allowlist and IR disposition policy. */
bool isErrorEligibleForGuardedAutoHeal(const MigrationErrorRecord &err,
                                       ConversionDisposition disposition,
                                       bool allowAiSuggestion,
                                       QString *reasonOut = nullptr);

/** Groups unresolved failed objects with identical error patterns so each cluster hits the LLM at most once per round. */
QVector<MigrationErrorCluster> clusterMigrationErrors(const QVector<MigrationErrorRecord> &errors,
                                                      const MigrationTaskPlan *plan = nullptr);

/** Static safety guard + zero-cost local compiler syntax pre-check + duplicate attempt rejection. */
MigrationSafetyGuardResult validateMigrationAiCandidate(const QString &candidateDdl,
                                                        DatabaseKind targetKind,
                                                        MigrationObjectKind objectKind,
                                                        const QString &expectedTargetName,
                                                        ConversionDisposition disposition,
                                                        bool allowAiSuggestion,
                                                        const MigrationTaskMemory *memory = nullptr,
                                                        const QString &objectKey = {});

/** Builds LLM messages enriched with L1-L3 shared memory and SchemaRagIndex context within tokenBudget. */
QJsonArray buildMigrationAgentFixMessages(const MigrationTaskMemory &memory,
                                          const MigrationTaskPlan &plan,
                                          const QString &objectKey,
                                          DatabaseKind sourceKind,
                                          const QString &sourceVersion,
                                          DatabaseKind targetKind,
                                          const QString &targetVersion,
                                          const MigrationErrorRecord *errorOpt = nullptr,
                                          QStringList *referencedMemoryIdsOut = nullptr,
                                          int tokenBudget = 4096);

/** Parses AI JSON response into AiConversionSuggestion plus optional reusable L2 rewrite rule and degraded-rewrite metadata. */
bool parseMigrationAgentFixResponse(const QString &rawText,
                                    AiConversionSuggestion &suggestionOut,
                                    std::optional<MigrationVerifiedRule> *reusableRuleOut = nullptr,
                                    bool *degradedRewriteOut = nullptr,
                                    QStringList *semanticTradeoffsOut = nullptr);

/** Generates a single object fix proposal (preferring matching L2 rules before invoking LLM/offline rules). */
MigrationAiFixProposal proposeMigrationObjectFix(MigrationTaskMemory &memory,
                                                 const MigrationTaskPlan &plan,
                                                 DatabaseKind sourceKind,
                                                 const QString &sourceVersion,
                                                 DatabaseKind targetKind,
                                                 const QString &targetVersion,
                                                 const QString &objectKey,
                                                 const MigrationErrorRecord *errorOpt = nullptr,
                                                 const MigrationLlmInvoker &llmInvoker = {});

/**
 * Runs bounded L2 Guarded Auto-Heal over clustered failures:
 * - Honors memory.autonomyMode (only executes automatically in GuardedAutoHeal).
 * - Invokes LLM at most once per cluster round on the representative object.
 * - Enforces static safety guard & local compiler syntax pre-check before touching the target database.
 * - Promotes verified fixes to L2 and batch-applies them to sibling members of the same error cluster.
 * - Persists L1-L3 memory atomically after each state transition for seamless pause/resume continuity.
 */
MigrationAutoHealSummary runMigrationGuardedAutoHeal(MigrationTaskMemory &memory,
                                                     const QString &taskDir,
                                                     MigrationTaskPlan &plan,
                                                     DatabaseKind sourceKind,
                                                     const QString &sourceVersion,
                                                     DatabaseKind targetKind,
                                                     const QString &targetVersion,
                                                     const QVector<MigrationErrorRecord> &errors,
                                                     const MigrationObjectExecutor &executor,
                                                     const MigrationLlmInvoker &llmInvoker = {},
                                                     const MigrationAutoHealProgress &onEvent = {},
                                                     const Cancellation &cancel = cancellation());

/** Answers an arbitrary migration question using L1-L3 shared memory, updates chatHistory, and persists memory. */
QString answerMigrationTaskQuestion(MigrationTaskMemory &memory,
                                    const QString &taskDir,
                                    const MigrationTaskPlan &plan,
                                    const MigrationTaskReport *reportOpt,
                                    const QString &stage,
                                    const QString &activeObjectKey,
                                    const QString &question,
                                    const MigrationLlmInvoker &llmInvoker = {});

/** Creates a synchronous worker-thread invoker around AiCompletion with bounded timeout (never call on GUI thread). */
MigrationLlmInvoker makeBlockingRemoteAiInvoker(const AiModelRequest &request, int timeoutMs = 45000);

// ============================================================================
// Phase 2: Full-Lifecycle Migration AI Capabilities (S1-S3, S7, S8, Sampling)
// ============================================================================

struct MigrationStrategyPatch {
    std::optional<double> charLengthMultiplier;
    std::optional<bool> promoteOverLimitToText;
    std::optional<bool> widenCharToVarchar;
    std::optional<int> workerThreads;
    std::optional<int> batchSize;
    std::optional<bool> splitTableConstraints;
    std::optional<bool> disableTriggersDuringDataLoad;
    QString rationale;
};

struct MigrationAssessmentAiAdvice {
    QString riskSummary;
    QStringList highRiskHighlights;
    QStringList preCheckFixCommands;
    MigrationStrategyPatch strategyPatch;
    QVector<MigrationMemoryDecision> suggestedDecisions;
    bool usedRemoteLlm = false;
};

struct SampleDiffAttribution {
    QString schema;
    QString tableName;
    QString pkCondition;
    QString columnName;
    QString classification; // "precision_trailing_zero" / "whitespace_padding" / "null_empty_compat" / "missing_row" / "real_data_mismatch" / "query_error"
    bool isFalsePositive = false;
    QString explanation;
    QString sourceLookupSql;
    QString targetLookupSql;
};

struct MigrationVerificationAiAnalysis {
    QString summary;
    int falsePositiveCount = 0;
    int realMismatchCount = 0;
    QVector<SampleDiffAttribution> attributions;
    QStringList postMigrationActions;
    bool usedRemoteLlm = false;
};

struct MigrationReportAiSummary {
    QString healthConclusion;
    QStringList residualRisks;
    QStringList preGoLiveChecklist;
    QStringList postMigrationIndexAdvice;
    bool usedRemoteLlm = false;
};

struct SanitizedSampleResult {
    bool allowed = false;
    QString error;
    QueryResult maskedRows;
    int maskedCellCount = 0;
};

/** S1-S3 Intelligent Assessment & Strategy Patch generator (deterministic baseline + optional LLM). */
MigrationAssessmentAiAdvice analyzeMigrationAssessmentWithAi(MigrationTaskMemory &memory,
                                                             const QString &taskDir,
                                                             const SourceDatabasePortrait &sourcePortrait,
                                                             const TargetDatabasePortrait &targetPortrait,
                                                             const QVector<PreCheckItem> &preChecks,
                                                             const ColumnLengthPolicy &lengthPolicy,
                                                             const MigrationExecutionOptions &options,
                                                             const MigrationLlmInvoker &llmInvoker = {});

/** Applies a MigrationStrategyPatch onto lengthPolicy/options, confirms L1 decisions, and saves memory. */
void applyMigrationStrategyPatch(ColumnLengthPolicy &lengthPolicy,
                                 MigrationExecutionOptions &options,
                                 MigrationTaskMemory &memory,
                                 const QString &taskDir,
                                 const MigrationStrategyPatch &patch,
                                 const QVector<MigrationMemoryDecision> &decisions = {});

/** S7 Post-Migration Verification diff attribution: separates precision/padding false positives from real diffs. */
MigrationVerificationAiAnalysis analyzeMigrationVerificationDiffsWithAi(MigrationTaskMemory &memory,
                                                                        const QString &taskDir,
                                                                        const MigrationTaskPlan &plan,
                                                                        const PostMigrationVerification &verification,
                                                                        const MigrationLlmInvoker &llmInvoker = {});

/** S8 Generates AI health conclusion, residual risks, pre-go-live checklist, and post-migration index advice. */
MigrationReportAiSummary generateMigrationReportAiSummary(MigrationTaskMemory &memory,
                                                          const QString &taskDir,
                                                          const MigrationTaskReport &report,
                                                          const MigrationReportAnalysis &analysis,
                                                          const MigrationLlmInvoker &llmInvoker = {});

/** Attaches a MigrationReportAiSummary onto MigrationTaskReport for HTML, PDF, Word, and Dashboard output. */
void attachAiSummaryToReport(MigrationTaskReport &report,
                             const MigrationReportAiSummary &summary);

/** Enforces opt-in policy, 5-row hard cap, and PII masking over a QueryResult sample. */
SanitizedSampleResult sanitizeMigrationSampleRows(const MigrationTaskMemory &memory,
                                                  const QueryResult &rawRows,
                                                  int maxRows = 5,
                                                  const PiiMaskingConfig *piiConfig = nullptr);

/** Opt-in worker-thread source row inspector (refuses unless memory.allowSampleInspect == true; caps at 5 rows). */
SanitizedSampleResult inspectMigrationSourceSample(const MigrationTaskMemory &memory,
                                                   const ConnectionProfile &sourceProfile,
                                                   const QString &schema,
                                                   const QString &tableName,
                                                   int maxRows = 5,
                                                   const PiiMaskingConfig *piiConfig = nullptr,
                                                   const Cancellation &cancel = cancellation());

// ============================================================================
// Phase 3: Cross-Task L4 Dialect Knowledge Base Application
// ============================================================================

struct L4PlanApplicationResult {
    int mountedRuleCount = 0;
    int objectsUpdated = 0;
    int rulesAppliedCount = 0;
    QStringList appliedRuleIds;
    QStringList updatedObjectKeys;
};

/** Mounts matching enabled L4 rules into task memory and pre-applies dialect rewrites to a new plan (0 retries). */
L4PlanApplicationResult applyKnowledgeBaseToMigrationPlan(MigrationTaskPlan &plan,
                                                          MigrationTaskMemory &memory,
                                                          const MigrationDialectKnowledgeBase &kb,
                                                          DatabaseKind sourceDriver,
                                                          DatabaseKind targetDriver,
                                                          const QString &taskDir = {});

// ============================================================================
// Multi-Agent Collaboration, Bounded Tool-Calling ReAct & Dependency-Aware Waves
// ============================================================================

/** Synchronous worker-thread tool-calling invoker returning assistant message JSON (content + optional tool_calls). */
using MigrationToolLlmInvoker = std::function<bool(
    const QJsonArray &messages, const QJsonArray &tools, QJsonObject &assistantMsgOut, QString &errorOut)>;

/** Creates a blocking worker-thread tool-calling invoker around AiCompletion::send(model, messages, tools). */
MigrationToolLlmInvoker makeBlockingRemoteToolAiInvoker(const AiModelRequest &request, int timeoutMs = 45000);

struct MigrationReActToolTrace {
    int step = 0;
    QString toolName;
    QString argumentsSummary;
    QString resultSummary;
    bool ok = true;
};

struct MigrationReActResult {
    bool completed = false;
    QString finalAssistantText;
    int toolStepsExecuted = 0;
    int llmCallsMade = 0;
    QVector<MigrationReActToolTrace> trace;
    QString error;
};

/** Returns MCP/AiCompletion tool definitions for bounded read-only & local-check Migration ReAct tools. */
QJsonArray migrationAgentToolDefinitions();

/** Executes a single strictly read-only or local-check Migration ReAct tool. */
QJsonObject executeMigrationReActTool(const QString &toolName,
                                      const QJsonObject &arguments,
                                      const MigrationTaskMemory &memory,
                                      const MigrationTaskPlan &plan,
                                      DatabaseKind targetKind,
                                      const MigrationDialectKnowledgeBase *kbOpt = nullptr,
                                      const ConnectionProfile *sourceProfileOpt = nullptr);

/** Runs a bounded Tool-Calling ReAct loop (maxToolSteps 1..10, deduped tool calls, zero direct DB writes). */
MigrationReActResult runMigrationReActLoop(const QJsonArray &initialMessages,
                                           const MigrationTaskMemory &memory,
                                           const MigrationTaskPlan &plan,
                                           DatabaseKind targetKind,
                                           const MigrationToolLlmInvoker &toolInvoker,
                                           const MigrationDialectKnowledgeBase *kbOpt = nullptr,
                                           const ConnectionProfile *sourceProfileOpt = nullptr,
                                           int maxToolSteps = 6,
                                           const Cancellation &cancel = cancellation());

struct PlSqlSubprogramUnit {
    QString kind; // "PROCEDURE" / "FUNCTION"
    QString name;
    QString signature;
    QString sourceCode;
    int startLine = 0;
    int endLine = 0;
};

struct PlSqlPackageDecomposition {
    QString packageName;
    QString specDdl;
    QString bodyHeaderDdl;
    QString sharedSymbolSummary;
    QVector<PlSqlSubprogramUnit> subprograms;
    bool isLargeOrComplex = false;
};

/** Splits large/complex PL/SQL PACKAGE / PACKAGE BODY definitions into shared symbol summary and subprogram units. */
PlSqlPackageDecomposition decomposePlSqlPackage(const QString &sourceDdl);

struct CriticIssue {
    QString severity; // "blocker" / "warning"
    QString category; // "syntax" / "semantic" / "dialect" / "transaction" / "exception" / "guard"
    QString message;
    QString requiredFix;
};

struct MigrationCriticReview {
    bool approved = false;
    int semanticScore = 100;
    QVector<CriticIssue> blockerIssues;
    QVector<CriticIssue> warningIssues;
    bool usedRemoteCriticLlm = false;
    QString summary;
};

struct AdversarialRefinementRound {
    int round = 1;
    QString candidateDdl;
    MigrationSafetyGuardResult guard;
    MigrationCriticReview criticReview;
    std::optional<SingleObjectExecutionResult> targetExec;
    QString converterFailureCategory;
    QString converterFailureDetail;
};

struct AdversarialRefinementResult {
    QString objectKey;
    bool approved = false;
    bool targetCompiled = false;
    bool stoppedByOscillation = false;
    int roundsExecuted = 0;
    int llmCallsMade = 0;
    int reactToolSteps = 0;
    QString finalDdl;
    AiConversionSuggestion finalSuggestion;
    std::optional<MigrationVerifiedRule> suggestedRule;
    PlSqlPackageDecomposition packageOutline;
    QVector<AdversarialRefinementRound> rounds;
    QString failureCategory;
    QString failureDetail;
    bool degradedRewrite = false;
    QStringList semanticTradeoffs;
};

/** Grounded Compiler + Semantic Critic Agent review (local compiler + static guard + semantic lint + optional Critic LLM). */
MigrationCriticReview reviewMigrationCandidateAsCritic(const QString &sourceDdl,
                                                       const QString &candidateDdl,
                                                       DatabaseKind sourceKind,
                                                       DatabaseKind targetKind,
                                                       MigrationObjectKind objectKind,
                                                       const QString &targetName,
                                                       ConversionDisposition disposition,
                                                       bool allowAiSuggestion,
                                                       const MigrationTaskMemory *memory = nullptr,
                                                       const QString &objectKey = {},
                                                       const SingleObjectExecutionResult *targetExecOpt = nullptr,
                                                       const MigrationLlmInvoker &criticLlmInvoker = {});

/** Dual-Agent Converter + Critic adversarial refinement loop for complex PL/SQL packages, procedures, functions, triggers. */
AdversarialRefinementResult runAdversarialPackageOrRoutineMigration(MigrationTaskMemory &memory,
                                                                    const MigrationTaskPlan &plan,
                                                                    const QString &objectKey,
                                                                    DatabaseKind sourceKind,
                                                                    const QString &sourceVersion,
                                                                    DatabaseKind targetKind,
                                                                    const QString &targetVersion,
                                                                    const MigrationErrorRecord *errorOpt = nullptr,
                                                                    const MigrationObjectExecutor &optionalTestExecutor = {},
                                                                    const MigrationLlmInvoker &converterLlm = {},
                                                                    const MigrationLlmInvoker &criticLlm = {},
                                                                    const MigrationToolLlmInvoker &toolInvoker = {},
                                                                    const MigrationDialectKnowledgeBase *kbOpt = nullptr,
                                                                    int maxAdversarialRounds = 2,
                                                                    const Cancellation &cancel = cancellation());

struct MultiAgentRepairOptions {
    int maxParallelAgents = 3;           // clamped 1..6
    int maxTotalLlmCalls = 40;           // cost/rate-limit governance
    int maxReActToolSteps = 6;           // clamped 1..10
    int maxAdversarialRounds = 2;        // clamped 1..3
    bool enableDependencyReplay = true;  // heal upstream first, then zero-LLM replay MissingDependency downstream
    bool enableAdversarialCritic = true; // use Converter+Critic for routines/packages
    bool enableToolReAct = true;         // use tool-calling ReAct when toolInvoker is provided
};

struct MultiAgentWavePlan {
    int waveIndex = 0;
    QString stageLabel;
    QVector<MigrationErrorCluster> clusters;
};

struct MultiAgentRepairSummary {
    MigrationAutoHealSummary healSummary;
    int wavesExecuted = 0;
    int peakParallelWorkers = 0;
    int dependencyReplayedCount = 0;
    int adversarialRefinedCount = 0;
    int reactToolStepsTotal = 0;
    bool stoppedByLlmBudget = false;
    QStringList replayedObjectKeys;
    QHash<QString, QString> bestCandidateDdls;   // objKey -> best AI candidate DDL even when exec failed
    QHash<QString, QString> aiStatusByObjectKey; // objKey -> human-readable AI intervention status
};

struct MigrationAiPreConvertSummary {
    int totalManualFound = 0;
    int preConvertedCount = 0;
    int draftOnlyCount = 0;
    int skippedCount = 0;
    int llmCallsMade = 0;
    QStringList convertedKeys;
    QStringList draftKeys;
    QHash<QString, QString> aiStatusByObjectKey;
};

/** Computes dependency-aware topological waves across unresolved errors (upstream objects before downstream dependents). */
QVector<MultiAgentWavePlan> planDependencyAwareErrorWaves(const QVector<MigrationErrorRecord> &errors,
                                                          const MigrationTaskPlan &plan);

/**
 * Coordinates multi-agent parallel deep repair with:
 * - Topological wave scheduling (upstream tables/sequences before views/routines)
 * - Automatic zero-LLM downstream replay on MissingDependency once upstream heals
 * - Bounded parallel worker threads (8 MB stack) for LLM/ReAct/Converter+Critic reasoning
 * - Mutex-serialized target DDL execution and thread-safe L2/L3 memory merge & atomic persistence
 */
MultiAgentRepairSummary runMultiAgentParallelRepair(MigrationTaskMemory &memory,
                                                    const QString &taskDir,
                                                    MigrationTaskPlan &plan,
                                                    DatabaseKind sourceKind,
                                                    const QString &sourceVersion,
                                                    DatabaseKind targetKind,
                                                    const QString &targetVersion,
                                                    const QVector<MigrationErrorRecord> &errors,
                                                    const MigrationObjectExecutor &executor,
                                                    const MultiAgentRepairOptions &options = {},
                                                    const MigrationLlmInvoker &llmInvoker = {},
                                                    const MigrationToolLlmInvoker &toolInvoker = {},
                                                    const MigrationDialectKnowledgeBase *kbOpt = nullptr,
                                                    const MigrationAutoHealProgress &onEvent = {},
                                                    const Cancellation &cancel = cancellation());

/**
 * Proactively converts un-edited ManualRequired objects with AI (Converter+Critic / ReAct + local compiler pre-check)
 * prior to or concurrently with S4 execution, downgrading verified candidates to Warning ("AI 已等价转换") and preserving drafts on failure.
 */
MigrationAiPreConvertSummary preConvertManualObjectsWithAi(MigrationTaskMemory &memory,
                                                           const QString &taskDir,
                                                           MigrationTaskPlan &plan,
                                                           DatabaseKind sourceKind,
                                                           const QString &sourceVersion,
                                                           DatabaseKind targetKind,
                                                           const QString &targetVersion,
                                                           const MultiAgentRepairOptions &options = {},
                                                           const MigrationLlmInvoker &llmInvoker = {},
                                                           const MigrationToolLlmInvoker &toolInvoker = {},
                                                           const MigrationDialectKnowledgeBase *kbOpt = nullptr,
                                                           const MigrationAutoHealProgress &onEvent = {},
                                                           const Cancellation &cancel = cancellation(),
                                                           const std::function<void(const MigrationObjectPlan &, const QString &aiStatus)> &onObjectCompleted = {});

} // namespace quesail

Q_DECLARE_METATYPE(quesail::MigrationAutoHealEvent)
Q_DECLARE_METATYPE(quesail::MigrationAutoHealSummary)
Q_DECLARE_METATYPE(quesail::MigrationStrategyPatch)
Q_DECLARE_METATYPE(quesail::MigrationAssessmentAiAdvice)
Q_DECLARE_METATYPE(quesail::SampleDiffAttribution)
Q_DECLARE_METATYPE(quesail::MigrationVerificationAiAnalysis)
Q_DECLARE_METATYPE(quesail::MigrationReportAiSummary)
Q_DECLARE_METATYPE(quesail::SanitizedSampleResult)
Q_DECLARE_METATYPE(quesail::L4PlanApplicationResult)
Q_DECLARE_METATYPE(quesail::MigrationCriticReview)
Q_DECLARE_METATYPE(quesail::AdversarialRefinementResult)
Q_DECLARE_METATYPE(quesail::MultiAgentRepairSummary)
