#pragma once

#include "migration_memory.hpp"
#include "ai_completion.hpp"
#include "pii_masking.hpp"

#include <QJsonArray>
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

/** Parses AI JSON response into AiConversionSuggestion plus optional reusable L2 rewrite rule. */
bool parseMigrationAgentFixResponse(const QString &rawText,
                                    AiConversionSuggestion &suggestionOut,
                                    std::optional<MigrationVerifiedRule> *reusableRuleOut = nullptr);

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
