// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "data_transfer.hpp"
#include "migration_assessment.hpp"
#include "migration_scale.hpp"
#include "quesail/migration_ir.hpp"

#include <QJsonArray>
#include <QJsonObject>
#include <QMetaType>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVector>
#include <atomic>
#include <functional>
#include <memory>

namespace quesail {

enum class ObjectSelectionMode { AllLive, Snapshot, Custom };
enum class ObjectConflictPolicy { Skip, Overwrite, Rename };
enum class DataConflictPolicy { TruncateAndInsert, Append, UpsertByPrimaryKey };
enum class IdentifierCasePolicy { TargetDefault, Preserve, LowerCase, UpperCase };
enum class DdlDiffKind { Unchanged, Added, Removed, Modified };
enum class MigrationErrorCategory {
    Syntax,
    Permission,
    DataTypeIncompatible,
    MissingDependency,
    UniqueOrPkConflict,
    Timeout,
    Charset,
    Other
};
enum class MigrationPhase { SchemaCreate, DataInsert, RoutineCompile, ConstraintAdd, IndexCreate, Verification };

struct DdlDiffLine {
    int sourceLine = -1;
    int targetLine = -1;
    DdlDiffKind kind = DdlDiffKind::Unchanged;
    QString sourceText;
    QString targetText;
};

struct ColumnLengthPolicy {
    double charLengthMultiplier = 1.0; // e.g. 1.0, 1.5, 2.0, 3.0 (handles UTF-8/UTF8MB4/GBK byte/char expansion)
    int minVarcharLength = 0;
    int maxVarcharBeforeText = 4000;
    bool promoteOverLimitToText = true;
    bool widenCharToVarchar = false;
    bool widenUnsignedAndNumber = false;
    QHash<QString, int> perColumnLengthOverrides; // "table.column" -> explicit character/byte length
};

struct TableSplitDdl {
    QStringList preTableSqls;    // S4-pre: SQL Server PARTITION FUNCTION / SCHEME
    QString baseTableSql;        // S4-a: columns + types + defaults (inline PK on SQLite)
    QStringList postTableSqls;   // S4-post: PostgreSQL child PARTITION OF tables
    QString primaryKeySql;       // S4-b: ALTER TABLE ADD PRIMARY KEY (before S5, empty when inline)
    QStringList uniqueIndexSqls; // S6: UNIQUE indexes
    QStringList normalIndexSqls; // S6: non-unique indexes
    QStringList constraintSqls;  // S6: CHECK / UNIQUE constraints
    QStringList foreignKeySqls;  // S6: FOREIGN KEY constraints (applied last to break cycles)
};

struct TableSubObjectPlan {
    QString objectKey;
    QString parentTableKey;
    std::optional<IndexIR> expectedIndex;
    QString schema;
    QString tableName;
    QString name;
    QString targetName;
    MigrationObjectKind kind = MigrationObjectKind::Index; // Index / Constraint / ForeignKey
    bool selected = true;
    bool unique = false;
    QString sourceDdl;
    QString convertedDdl;
    QString editedDdl;
    bool manuallyEdited = false;
    DdlConversionStatus conversionStatus = DdlConversionStatus::AutoSuccess;
    SemanticAudit semanticAudit;
    ConversionDisposition disposition = ConversionDisposition::Equivalent;
    IndexStorageType indexStorageKind = IndexStorageType::BTree;
    bool indexClustered = false;
    QString storageTypeLabel;
    QString incompatibilityCategory;
    QString incompatibilityReason;
    QString migrationImpact;
    QString migrationRecommendation;
    QString degradedDdl;
    bool allowAiSuggestion = true;
    bool aiPreConverted = false;
    QStringList conversionNotes;

    QString activeTargetDdl() const {
        return manuallyEdited && !editedDdl.trimmed().isEmpty() ? editedDdl : convertedDdl;
    }
};

struct MigrationObjectPlan {
    QString objectKey;
    QString schema;
    QString name;
    QString targetName;
    MigrationObjectKind kind = MigrationObjectKind::Table;
    bool selected = true;
    bool migrateData = true;
    qint64 rowCount = 0;
    qint64 sizeBytes = 0;
    bool hasPrimaryKey = false;
    QStringList primaryKeyColumns;
    QStringList dependsOn;
    QStringList referencedBy;
    QString sourceDdl;
    QString convertedDdl;
    QString editedDdl;
    bool manuallyEdited = false;
    DdlConversionStatus conversionStatus = DdlConversionStatus::AutoSuccess;
    SemanticAudit semanticAudit;
    ConversionDisposition disposition = ConversionDisposition::Equivalent;
    IndexStorageType indexStorageKind = IndexStorageType::BTree;
    bool indexClustered = false;
    QString storageTypeLabel;
    QString incompatibilityCategory;
    QString incompatibilityReason;
    QString migrationImpact;
    QString migrationRecommendation;
    QString degradedDdl;
    bool allowAiSuggestion = true;
    bool aiPreConverted = false;
    QStringList conversionNotes;
    DataTransferTablePlan tablePlan;
    TableSplitDdl splitDdl;
    QVector<TableSubObjectPlan> subObjects;
    QString whereFilter;
    QString splitColumn;
    QString splitRangeStart;
    QString splitRangeEnd;
    int splitChunkCount = 1;
    QString previewSelectSql;
    QString previewInsertSql;

    QString activeTargetDdl() const {
        return manuallyEdited && !editedDdl.trimmed().isEmpty() ? editedDdl : convertedDdl;
    }
};

struct MigrationTaskPlan {
    QString taskId;
    QString sourceProfileId;
    QString targetProfileId;
    QString sourceDatabase;
    QString targetDatabase;
    QStringList sourceSchemas;
    QString targetSchema;
    ObjectSelectionMode selectionMode = ObjectSelectionMode::AllLive;
    ObjectConflictPolicy objectConflict = ObjectConflictPolicy::Overwrite;
    DataConflictPolicy dataConflict = DataConflictPolicy::TruncateAndInsert;
    IdentifierCasePolicy identifierCasePolicy = IdentifierCasePolicy::Preserve;
    bool caseSensitiveMatching = false;
    bool emulateSequencesWithTable = false;
    QVector<MigrationObjectPlan> objects;
    QStringList warnings;
    bool cancelled = false;
};

struct MigrationExecutionOptions {
    int batchSize = 5000;
    int workerThreads = 4;
    double indexOverheadFactor = 1.3;
    bool transactionPerChunk = true;
    bool continueOnError = true;
    bool splitTableConstraints = true;
    bool disableTriggersDuringDataLoad = true;
    IdentifierCasePolicy identifierCasePolicy = IdentifierCasePolicy::Preserve;
    bool caseSensitiveMatching = false;
    qint64 maxRowsPerSecond = 0;
    qint64 maxBytesPerSecond = 0;
    bool autoCreateTargetSchema = true;
    int sampleVerifyRows = 20;
    ColumnLengthPolicy lengthPolicy;
    QString checkpointDir;
    QString notifyWebhookUrl;
    bool notifyOnComplete = false;
    bool notifyOnFailure = false;
    bool notifyOnPause = false;
    bool enableAiAssist = false;
    bool emulateSequencesWithTable = false;
    PartitionMigrationPolicy partitionPolicy = PartitionMigrationPolicy::PreserveEquivalent;
    ScaleMigrationOptions scale;

    /** Optional hook invoked right before S4 executes a ManualRequired object, allowing background AI conversion to run concurrently with Stages 1-5 and join just-in-time. */
    std::function<void(MigrationObjectPlan &)> prepareObjectBeforeExecute;
};

struct TableCheckpoint {
    QString schema;
    QString tableName;
    qint64 migratedRows = 0;
    QVariantList lastPkValues;
    int lastBatchIndex = 0;
    QString status; // "in_progress" / "completed" / "failed" / "paused"
    QString updatedAt;
};

struct MigrationCheckpoint {
    QString taskId;
    QString sourceProfileId;
    QString targetProfileId;
    QString sourceDatabase;
    QString targetDatabase;
    QStringList sourceSchemas;
    QString targetSchema;
    QString updatedAt;
    QHash<QString, TableCheckpoint> tables;
    QSet<QString> completedObjects;
    QSet<QString> dataCompletedTables;
};

struct MigrationErrorRecord {
    QString taskId;
    QString stepId;
    QString objectKey;
    QString schema;
    QString objectName;
    MigrationObjectKind kind = MigrationObjectKind::Table;
    MigrationPhase phase = MigrationPhase::SchemaCreate;
    MigrationErrorCategory category = MigrationErrorCategory::Other;
    QString failedSql;
    QString errorCode;
    QString rawMessage;
    QString occurredAt;
    int retryCount = 0;
    int failedBatch = -1;
    qint64 failedRowOffset = -1;
    QString suggestedAction;
    bool resolvedManually = false;
};

struct MigrationObjectResult {
    QString objectKey;
    QString parentObjectKey;
    QString schema;
    QString objectName;
    QString targetName;
    MigrationObjectKind kind = MigrationObjectKind::Table;
    int stageOrder = 0;
    QString status; // "success" / "warning" / "failed" / "skipped" / "resolved" / "pending" / "running" / "paused" / "cancelled"
    qint64 sourceRows = 0;
    qint64 migratedRows = 0;
    qint64 targetRows = 0;
    qint64 elapsedMs = 0;
    bool schemaApplied = false;
    QString sourceDdl;
    QString targetDdl;
    QString errorSummary;
    SemanticAudit semanticAudit;
    ConversionDisposition disposition = ConversionDisposition::Equivalent;
    QString storageTypeLabel;
    QString incompatibilityCategory;
    QString incompatibilityReason;
    QString migrationImpact;
    QString migrationRecommendation;
};

struct ObjectCountCheck {
    MigrationObjectKind kind = MigrationObjectKind::Table;
    int sourceCount = 0;
    int targetCount = 0;
};

struct TableRowCountCheck {
    QString schema;
    QString tableName;
    qint64 sourceRows = 0;
    qint64 targetRows = 0;
    bool matched = false;
};

struct RoutineCompileCheck {
    QString schema;
    QString objectName;
    MigrationObjectKind kind = MigrationObjectKind::Function;
    bool valid = true;
    QString statusText;
};

struct SampledColumnTypeInfo {
    int columnIndex = 0;
    QString sourceColumnName;
    QString sourceColumnType;
    QString targetColumnName;
    QString targetColumnType;
};

struct SampledDiffDetail {
    QString pkCondition;
    int columnIndex = -1;
    QString sourceColumnName;
    QString sourceColumnType;
    QString targetColumnName;
    QString targetColumnType;
    QString sourceValue;
    QString targetValue;
    QString reason; // "value_mismatch" / "missing_in_target" / "target_query_error"
    QString sourceLookupSql;
    QString targetLookupSql;
};

struct SampledDataDiff {
    QString schema;
    QString tableName;
    QString sourceTableName;
    QString targetSchema;
    QString sourceSampleSql;
    QVector<SampledColumnTypeInfo> columnTypes;
    int sampledRows = 0;
    int mismatchedRows = 0;
    QStringList mismatchExamples;
    QVector<SampledDiffDetail> details;
};

struct ForeignKeyIntegrityCheck {
    QString schema;
    QString tableName;
    QString constraintName;
    QString referenceTable;
    bool existsInTarget = false;
    QString detail;
};

struct PostMigrationVerification {
    QVector<ObjectCountCheck> objectCounts;
    QVector<TableRowCountCheck> rowCounts;
    QVector<RoutineCompileCheck> routineChecks;
    QHash<QString, SemanticAudit> semanticChecks;
    QVector<SampledDataDiff> sampledDiffs;
    QVector<ForeignKeyIntegrityCheck> foreignKeyChecks;
    QStringList warnings;
};

struct MigrationTaskReport {
    QString taskId;
    QString sourceName;
    QString targetName;
    DatabaseKind sourceDriver = DatabaseKind::Unknown;
    DatabaseKind targetDriver = DatabaseKind::Unknown;
    QString sourceVersion;
    QString targetVersion;
    QString startedAt;
    QString finishedAt;
    qint64 elapsedMs = 0;
    QString modeSummary;
    bool paused = false;
    bool cancelled = false;
    qint64 totalMigratedRows = 0;
    qint64 totalFailedRows = 0;
    qint64 sourceTotalBytes = 0;
    qint64 targetTotalBytes = 0;
    QMap<QString, qint64> stepElapsedMs;
    QMap<MigrationErrorCategory, int> errorCategoryCounts;
    QVector<MigrationObjectResult> objects;
    QVector<MigrationErrorRecord> errors;
    QVector<PreCheckItem> preChecks;
    SourceDatabasePortrait sourcePortrait;
    TargetDatabasePortrait targetPortrait;
    PostMigrationVerification verification;
    QString aiHealthSummary;
    QStringList aiResidualRisks;
    QStringList aiPreGoLiveChecklist;
    QStringList aiIndexRecommendations;
};

struct MigrationPhaseTimingStat {
    QString key;          // "S4", "S5", "S6_INDEX", "S6_CONSTRAINT", "S6_FK", "S7"
    QString label;
    qint64 elapsedMs = 0;
    double sharePercent = 0.0;
};

struct MigrationObjectKindStat {
    MigrationObjectKind kind = MigrationObjectKind::Table;
    int total = 0;
    int success = 0;
    int warning = 0;
    int failed = 0;
    int skipped = 0;
    int resolved = 0;
    qint64 totalElapsedMs = 0;
};

struct MigrationIssueItem {
    QString severity; // "high" / "medium" / "info"
    QString category;
    QString title;
    QString detail;
    QString suggestion;
};

struct MigrationReportAnalysis {
    int totalItems = 0;
    int schemaObjectCount = 0;
    int createdObjectCount = 0;
    int dataTableCount = 0;
    int successCount = 0;
    int warningCount = 0;
    int failedCount = 0;
    int skippedCount = 0;
    int resolvedCount = 0;
    int unresolvedErrorCount = 0;
    qint64 migratedRows = 0;
    qint64 failedRows = 0;
    double objectSuccessRatePercent = 100.0;
    double throughputRowsPerSec = 0.0;

    qint64 totalElapsedMs = 0;
    qint64 schemaElapsedMs = 0;
    qint64 dataElapsedMs = 0;
    qint64 indexElapsedMs = 0;
    qint64 constraintElapsedMs = 0;
    qint64 foreignKeyElapsedMs = 0;
    qint64 postConstraintsElapsedMs = 0;
    qint64 verifyElapsedMs = 0;

    qint64 sourceTotalBytes = 0;
    qint64 targetTotalBytes = 0;
    double storageRatio = 0.0;

    int healthScore = 100;
    QString healthGrade;
    QString executiveSummary;

    QVector<MigrationPhaseTimingStat> phaseTimings;
    QVector<MigrationObjectKindStat> kindStats;
    QVector<MigrationObjectResult> slowestObjects;
    QVector<MigrationIssueItem> issues;
};

struct MigrationProgressUpdate {
    QString currentStep;
    int overallWeightedPercent = 0;
    int activeThreads = 0;
    int completedObjects = 0;
    int totalObjects = 0;
    int completedTables = 0;
    int totalTables = 0;
    int completedViews = 0;
    int totalViews = 0;
    int completedRoutines = 0;
    int totalRoutines = 0;
    int completedOther = 0;
    int totalOther = 0;
    int s4Done = 0;
    int s4Total = 0;
    int s5TablesDone = 0;
    int s5TablesTotal = 0;
    int s6Done = 0;
    int s6Total = 0;
    qint64 migratedRows = 0;
    qint64 estimatedTotalRows = 0;
    double rowsPerSecond = 0.0;
    double mbPerSecond = 0.0;
    qint64 elapsedMs = 0;
    qint64 estimatedRemainingSeconds = -1;
    int errorCount = 0;
    QString currentObject;
    QString logLine;
    bool hasObjectUpdate = false;
    MigrationObjectResult objectUpdate;
};

using MigrationProgressCallback = std::function<void(const MigrationProgressUpdate &)>;

struct AiConversionContext {
    QString schema;
    QString objectName;
    MigrationObjectKind kind = MigrationObjectKind::Function;
    DatabaseKind sourceKind = DatabaseKind::Unknown;
    QString sourceVersion;
    DatabaseKind targetKind = DatabaseKind::Unknown;
    QString targetVersion;
    QString sourceDdl;
    QStringList callsObjects;
    QStringList calledByObjects;
    QStringList knownRuleNotes;
    QString previousCompileError;
    QString previousAttemptDdl;
};

struct AiConversionChange {
    QString sourceSnippet;
    QString targetSnippet;
    QString reason;
    bool accepted = true;
};

struct AiConversionSuggestion {
    QString convertedCode;
    QVector<AiConversionChange> changes;
    QStringList risks;
    QString confidence; // "高" / "中" / "低"
    QString rawResponse;
};

struct SingleObjectExecutionResult {
    bool ok = false;
    QString executedSql;
    QString errorCode;
    QString errorMessage;
};

QString migrationErrorCategoryLabel(MigrationErrorCategory category);
QString migrationPhaseLabel(MigrationPhase phase);
QString ddlConversionStatusLabel(DdlConversionStatus status);
QString identifierCasePolicyKey(IdentifierCasePolicy policy);
QString identifierCasePolicyLabel(IdentifierCasePolicy policy);
IdentifierCasePolicy identifierCasePolicyFromKey(const QString &key);

/** Applies IdentifierCasePolicy to a SQL identifier given the target database family. */
QString transformIdentifierCase(const QString &identifier, IdentifierCasePolicy policy, DatabaseKind targetKind);

/** Rewrites source schema/database qualifiers inside SQL DDL strings (preserving string literals/comments) to targetQualifier. */
QString rewriteSchemaAndDatabaseReferences(const QString &ddl,
                                           const QStringList &sourceQualifiers,
                                           const QString &targetQualifier,
                                           DatabaseKind sourceKind,
                                           DatabaseKind targetKind,
                                           bool caseSensitive = false);

/** Applies target identifier casing + source-to-target database/schema rewriting across all objects in plan. */
void applyIdentifierCaseAndSchemaPolicy(const ConnectionProfile &source,
                                        const ConnectionProfile &target,
                                        MigrationTaskPlan &plan,
                                        IdentifierCasePolicy casePolicy,
                                        bool caseSensitiveMatching);

/** Aligns identifiers, schema references, and casing for a single object using read-only context from contextPlan. */
void alignSingleObjectIdentifierCaseAndSchema(const ConnectionProfile &source,
                                              const ConnectionProfile &target,
                                              const MigrationTaskPlan &contextPlan,
                                              MigrationObjectPlan &obj);

/** Classifies a raw DB error into a structured category and extracts SQLSTATE/vendor error code if present. */
MigrationErrorCategory classifyMigrationError(const QString &rawError);
QString extractMigrationErrorCode(const QString &rawError);

/** Plans a full heterogeneous migration across selected schemas (tables, views, MVs, routines, triggers, sequences, types, packages, dblinks). */
MigrationTaskPlan planMigrationTask(const ConnectionProfile &source, const QStringList &sourceSchemas,
                                    const ConnectionProfile &target, const QString &targetSchema,
                                    ObjectSelectionMode selectionMode = ObjectSelectionMode::AllLive,
                                    ObjectConflictPolicy objectConflict = ObjectConflictPolicy::Overwrite,
                                    DataConflictPolicy dataConflict = DataConflictPolicy::TruncateAndInsert,
                                    const Cancellation &cancel = cancellation());

/** Lowers source DDL to migration IR and renders a definition for the target dialect. */
QString convertObjectDdl(const QString &sourceDdl, MigrationObjectKind kind,
                         DatabaseKind sourceKind, DatabaseKind targetKind,
                         QStringList &notes, DdlConversionStatus &status);

/** Applies configurable column-length expansion, CHAR->VARCHAR widening, and over-limit TEXT/CLOB promotion to a target SQL type. */
QString applyColumnLengthPolicy(const QString &mappedType, DatabaseKind targetKind,
                                const ColumnLengthPolicy &policy,
                                const QString &tableColKey = {},
                                QString *adjustmentNote = nullptr);

/** Re-applies ColumnLengthPolicy across all selected table objects in plan and regenerates createTableDdl/convertedDdl/splitDdl. */
void reapplyColumnLengthPolicy(const ConnectionProfile &target, MigrationTaskPlan &plan,
                               const ColumnLengthPolicy &policy);

/** Splits a table definition into S4-a base structure, S4-b primary key, and S6 indexes/constraints/FKs. */
TableSplitDdl buildSplitTableDdl(const ConnectionProfile &target, const TableDefinition &def);

/** Returns SQL statements to disable or re-enable triggers on a target table/trigger where supported by target engine. */
QStringList buildTriggerToggleSql(DatabaseKind driver, const QString &schema, const QString &tableName,
                                  const QString &triggerName, bool enable);

/** Clears target table rows (without dropping table) and re-migrates one table from scratch without affecting others. */
MigrationTaskReport remigrateSingleTable(const ConnectionProfile &source, const ConnectionProfile &target,
                                         MigrationTaskPlan &plan, const QString &objectKey,
                                         const MigrationExecutionOptions &options,
                                         MigrationCheckpoint *checkpoint = nullptr,
                                         const Cancellation &cancel = cancellation(),
                                         const MigrationProgressCallback &progress = {});

/** Computes a line-by-line LCS diff between source and target DDL for side-by-side editor highlighting. */
QVector<DdlDiffLine> computeDdlLineDiff(const QString &sourceDdl, const QString &targetDdl);

/** Generates Navicat-style SELECT and INSERT/UPSERT preview SQL templates for a table object. */
QPair<QString, QString> buildTableDataSqlPreview(const ConnectionProfile &source,
                                                 const ConnectionProfile &target,
                                                 const MigrationObjectPlan &obj,
                                                 DataConflictPolicy dataConflict);

/** Builds the recordset chunk predicates (e.g. col >= a AND col < b) for big-table slicing. */
QStringList buildRecordsetChunkPredicates(const MigrationObjectPlan &obj, DatabaseKind sourceDriver);

/** Saves and loads credential-free migration checkpoints for pause/resume & error-recovery continuation. */
bool saveMigrationCheckpoint(const QString &checkpointDir, const MigrationCheckpoint &checkpoint, QString *errorOut = nullptr);
bool loadMigrationCheckpoint(const QString &checkpointDir, const QString &taskId, MigrationCheckpoint &out);
QVector<MigrationCheckpoint> listMigrationCheckpoints(const QString &checkpointDir);
bool deleteMigrationCheckpoint(const QString &checkpointDir, const QString &taskId);

/** Runs the full migration task with optional checkpoint resumption, pause control, rate throttling, and structured error tracking. */
MigrationTaskReport runMigrationTask(const ConnectionProfile &source, const ConnectionProfile &target,
                                     MigrationTaskPlan &plan, const MigrationExecutionOptions &options = {},
                                     MigrationCheckpoint *checkpoint = nullptr,
                                     const Cancellation &cancel = cancellation(),
                                     const std::shared_ptr<std::atomic_bool> &pauseFlag = {},
                                     const MigrationProgressCallback &progress = {});

/** Retries only the selected failed objects using Yashan-style recovery (rebuild DDL on metadata failure; clear data on data failure). */
MigrationTaskReport retryFailedMigrationObjects(const ConnectionProfile &source, const ConnectionProfile &target,
                                                MigrationTaskPlan &plan, const MigrationExecutionOptions &options,
                                                const QSet<QString> &objectKeys,
                                                const QVector<MigrationErrorRecord> &previousErrors,
                                                MigrationCheckpoint *checkpoint = nullptr,
                                                const Cancellation &cancel = cancellation(),
                                                const MigrationProgressCallback &progress = {});

struct FailedObjectExportContext {
    DatabaseKind sourceDriver = DatabaseKind::Unknown;
    QString sourceVersion;
    DatabaseKind targetDriver = DatabaseKind::Unknown;
    QString targetVersion;
    QVector<MigrationObjectResult> objectResults;
};

/** Exports all converted DDLs of selected failed objects into one self-contained diagnostic SQL script. */
QString exportFailedObjectsSql(const MigrationTaskPlan &plan, const QVector<MigrationErrorRecord> &errors,
                               const QSet<QString> &selectedKeys = {},
                               const FailedObjectExportContext &context = {});

/** Builds LLM chat messages carrying source DDL, dialects, versions, callers/callees, rule notes, and optional compile error. */
QJsonArray buildAiRoutineConversionMessages(const AiConversionContext &ctx);

/** Parses structured JSON (or fenced code fallback) returned by AI into converted code, changes, risks, and confidence. */
bool parseAiRoutineConversionResponse(const QString &rawText, AiConversionSuggestion &out);

/** Deterministic offline/rule-based routine conversion producing structured change items when no remote LLM is configured. */
AiConversionSuggestion runRuleBasedRoutineConversion(const AiConversionContext &ctx);

/** Splits multi-statement DDL scripts (and strips standalone Oracle/Dameng '/' lines) into executable statements. */
QStringList splitExecutableStatements(const QString &ddl, MigrationObjectKind kind, DatabaseKind targetKind);

/** Applies inline edited target code or accepted AI changes and tests execution against target connection. */
SingleObjectExecutionResult executeSingleObjectDdl(const ConnectionProfile &target, const QString &targetSchema,
                                                   const QString &ddl, MigrationObjectKind kind,
                                                   const QString &objectName, ObjectConflictPolicy conflict,
                                                   const Cancellation &cancel = cancellation());

/** Verifies object counts, per-table row counts, routine compilation status, and optional primary-key sampled data diffs. */
PostMigrationVerification runPostMigrationVerification(const ConnectionProfile &source,
                                                       const ConnectionProfile &target,
                                                       const MigrationTaskPlan &plan,
                                                       int sampleRows = 20,
                                                       const Cancellation &cancel = cancellation());

/** Exports sampled data verification diffs (including source/target column types and query SQLs) into a diagnostic report. */
QString exportSampledDataDiffReport(const MigrationTaskPlan &plan,
                                    const QVector<SampledDataDiff> &diffs,
                                    int filterDiffIndex = -1,
                                    const FailedObjectExportContext &context = {});

/** Computes structured timing, object/row counts, storage footprint, potential issues, and health score for a migration report. */
MigrationReportAnalysis analyzeMigrationReport(const MigrationTaskReport &report);

/** Renders the complete migration report as HTML (for preview and PDF export) and exports CSV. */
QString renderMigrationReportHtml(const MigrationTaskReport &report);
bool exportMigrationReportCsv(const MigrationTaskReport &report, const QString &filePath, QString *errorOut = nullptr);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::ObjectSelectionMode)
Q_DECLARE_METATYPE(quesail::ObjectConflictPolicy)
Q_DECLARE_METATYPE(quesail::DataConflictPolicy)
Q_DECLARE_METATYPE(quesail::IdentifierCasePolicy)
Q_DECLARE_METATYPE(quesail::DdlConversionStatus)
Q_DECLARE_METATYPE(quesail::DdlDiffKind)
Q_DECLARE_METATYPE(quesail::MigrationErrorCategory)
Q_DECLARE_METATYPE(quesail::MigrationPhase)
Q_DECLARE_METATYPE(quesail::ColumnLengthPolicy)
Q_DECLARE_METATYPE(quesail::TableSplitDdl)
Q_DECLARE_METATYPE(quesail::MigrationObjectPlan)
Q_DECLARE_METATYPE(quesail::MigrationTaskPlan)
Q_DECLARE_METATYPE(quesail::ForeignKeyIntegrityCheck)
Q_DECLARE_METATYPE(quesail::MigrationErrorRecord)
Q_DECLARE_METATYPE(quesail::MigrationObjectResult)
Q_DECLARE_METATYPE(quesail::SampledColumnTypeInfo)
Q_DECLARE_METATYPE(quesail::SampledDiffDetail)
Q_DECLARE_METATYPE(quesail::SampledDataDiff)
Q_DECLARE_METATYPE(quesail::PostMigrationVerification)
Q_DECLARE_METATYPE(quesail::MigrationPhaseTimingStat)
Q_DECLARE_METATYPE(quesail::MigrationObjectKindStat)
Q_DECLARE_METATYPE(quesail::MigrationIssueItem)
Q_DECLARE_METATYPE(quesail::MigrationReportAnalysis)
Q_DECLARE_METATYPE(quesail::MigrationTaskReport)
Q_DECLARE_METATYPE(quesail::MigrationProgressUpdate)
Q_DECLARE_METATYPE(quesail::AiConversionSuggestion)
