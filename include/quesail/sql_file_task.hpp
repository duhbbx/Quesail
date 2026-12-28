// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "background_tasks.hpp"
#include "script_document.hpp"
#include "sql.hpp"

#include <QVariant>
#include <QVector>

namespace quesail {

inline constexpr int maxSqlTaskFileBytes = 16 * 1024 * 1024;
inline constexpr qint64 maxSqlTaskStreamFileBytes = 2LL * 1024 * 1024 * 1024;
inline constexpr int maxSqlTaskFiles = 32;
inline constexpr int defaultSqlFileStatements = 100000;
inline constexpr int maxSqlFileStatements = 1000000;

struct SqlFileTask {
    QStringList files;
    QString schema;
    std::optional<ScriptEncoding> encoding;
    bool transaction = false;
    bool continueOnError = false;
    bool disableForeignKeys = false;
    bool expandIncludes = false;
    std::function<QString(const QString&)> expandReferences;
    int statementLimit = defaultSqlFileStatements;
};

// Offline preflight for one execution span. Throws before the task connects
// if it finds unsupported client commands or conflicting transaction control.
void validateSqlFileStatement(std::string_view statement, sql::Dialect dialect, bool transaction);

struct FailedSqlStatement {
    QString file;
    int line = 0;
    QString sql;
    QString error;
};

QString formatFailedSqlExport(const QVector<FailedSqlStatement>& failures,
                              const QString& startedAt = {},
                              const QString& finishedAt = {});
QString formatSqlFileErrorEntry(const QString& file, const QString& error,
                                int statementLine = 0, const QString& failedSql = {},
                                int spanStartLine = 0);
QString diagnosePartitionSqlError(const QString& error);
bool requiresNonTransactionalSqlFileDdl(std::string_view statement, sql::Dialect dialect);
QString stripOracleSqlPlusDirectives(const QString& script, QStringList* promptMessages = nullptr,
                                      sql::Dialect dialect = sql::Dialect::Oracle);

inline bool supportsSqlFileTasks(DatabaseKind kind) {
    return kind != DatabaseKind::Unknown && !isNonDatabaseConnection(kind) && !isCommandDatabase(kind) && !usesRemoteSqliteDialect(kind);
}
struct SqlFileIncludeOptions {
    int maxDepth = 16;
    int maxIncludedFiles = 64;
    qint64 maxTotalBytes = 16 * 1024 * 1024;
    sql::Dialect dialect = sql::Dialect::Oracle;
    bool sqlPlusDirectives = false;
};

struct SqlFileExpansionResult {
    QString sql;
    QStringList includedFiles;
    QStringList warnings;
};

SqlFileExpansionResult expandSqlFileIncludes(const QString& rootFilePath,
                                             std::optional<ScriptEncoding> encoding = std::nullopt,
                                             const SqlFileIncludeOptions& options = {});

struct MultiTargetScriptTask {
    QString sql;
    QStringList targetDatabases;
    bool transaction = false;
    bool continueOnError = true;
    bool expandReferences = false;
    int statementLimit = defaultSqlFileStatements;
};

struct MultiTargetDatabaseOutcome {
    QString database;
    bool succeeded = false;
    int statementsAttempted = 0;
    int statementsSucceeded = 0;
    qint64 elapsedMs = 0;
    QString error;
};

struct MultiTargetScriptReport {
    QVector<MultiTargetDatabaseOutcome> outcomes;
    int totalTargets = 0;
    int succeededTargets = 0;
    int failedTargets = 0;
    bool cancelled = false;
};

MultiTargetScriptReport executeMultiTargetSqlScript(const ConnectionProfile& baseProfile,
                                                    const MultiTargetScriptTask& task,
                                                    const TaskContext& context);

struct ParallelQueryBatchPlan {
    QStringList statements;
    bool eligibleForParallel = false;
    int recommendedWorkers = 1;
    QString fallbackReason;
};
ParallelQueryBatchPlan planParallelReadOnlyBatch(DatabaseKind kind,
                                                 const QString& script,
                                                 int maxConcurrency = 4);

struct SqlFilePreflightSummary {
    QString filePath;
    qint64 byteSize = 0;
    ScriptEncoding encoding = ScriptEncoding::Utf8;
    int statementCount = 0;
    bool hasWriteOrDdl = false;
    bool hasClientDirectives = false;
    QStringList previewStatements;
    QString error;
};
SqlFilePreflightSummary inspectSqlFilePreflight(const QString& filePath,
                                                DatabaseKind kind,
                                                int maxPreviewStatements = 5);

struct SqlFileScanStats {
    qint64 totalBytes = 0;
    qint64 lineCount = 0;
    qint64 statementCount = 0;
    bool cancelled = false;
    QString error;
};
SqlFileScanStats scanSqlFileStats(const QString& filePath,
                                  const Cancellation& cancel = cancellation());

bool supportsSqlFileTransaction(const ConnectionProfile&);
bool supportsSqlFileForeignKeys(const ConnectionProfile&);
bool isBatchableSqlFileDml(std::string_view statement, sql::Dialect dialect);
bool supportsSqlFileBatchCommit(const ConnectionProfile& profile);
bool supportsMultiRowValuesInsert(DatabaseKind kind);
bool prefersPreparedBatchInsert(DatabaseKind kind);
QStringList coalesceSingleRowInserts(const QStringList& statements,
                                     sql::Dialect dialect,
                                     int maxRowsPerStmt = 100,
                                     int maxBytesPerStmt = 64 * 1024);

struct PreparedInsertBatchGroup {
    QString sqlTemplate;
    QVector<QVector<QVariant>> paramRows;
    int startIndex = 0;
    int count = 0;
};
QVector<PreparedInsertBatchGroup> buildPreparedInsertBatches(
    const QStringList& statements,
    sql::Dialect dialect,
    int maxRowsPerBatch = 500,
    int maxBytesPerBatch = 1024 * 1024);

struct SqlFileBatchRunSummary {
    int attempted = 0;
    int succeeded = 0;
    bool cancelled = false;
    bool stoppedOnError = false;
};
using SqlFileStatementFailureCallback =
    std::function<void(int statementLine, const QString& statementSql, int spanStartLine, const QString& error)>;
using SqlFileStatementProgressCallback =
    std::function<void(std::size_t byteOffset, int attemptedSoFar, int totalStatements)>;

class Database;

SqlFileBatchRunSummary executeSqlFileStatementsBatched(
    Database& db,
    const ConnectionProfile& profile,
    std::string_view source,
    const std::vector<sql::StatementSpan>& statements,
    sql::Dialect dialect,
    const QueryLimits& resultLimits,
    bool inOuterTransaction,
    bool continueOnError,
    const Cancellation& cancel,
    const SqlFileStatementFailureCallback& onFailure,
    const SqlFileStatementProgressCallback& onProgress = {});

bool canStreamSqlFileExecution(const ConnectionProfile& profile, const SqlFileTask& request);

struct SqlFileStreamOptions {
    qint64 maxFileBytes = maxSqlTaskStreamFileBytes;
    int chunkBytes = 2 * 1024 * 1024;
    int queueCapacity = 3;
    int statementLimit = defaultSqlFileStatements;
    bool stripSqlPlusDirectives = false;
    std::optional<ScriptEncoding> encoding;
};

SqlFileBatchRunSummary executeSqlFileStreamedDoubleBuffered(
    const std::function<Database&()>& ensureDb,
    const ConnectionProfile& profile,
    const QString& filePath,
    sql::Dialect dialect,
    const QueryLimits& resultLimits,
    bool inOuterTransaction,
    bool continueOnError,
    const SqlFileStreamOptions& options,
    const Cancellation& cancel,
    const SqlFileStatementFailureCallback& onFailure,
    const SqlFileStatementProgressCallback& onProgress = {});

TaskResult executeSqlFileTask(const ConnectionProfile&, const SqlFileTask&, const TaskContext&);

struct QueryPreflightWarning {
    bool hasRisk = false;
    QString code;
    QString message;
};
QueryPreflightWarning inspectSelectPerformanceRisk(const QString& sql);

struct SqlFileBootstrapPlan {
    bool valid = false;
    DatabaseKind kind = DatabaseKind::Unknown;
    QString databaseName;
    QString sqliteFilePath;
    QString createDatabaseSql;
    QString sqlFilePath;
    QString error;
};
SqlFileBootstrapPlan planSqlFileDatabaseBootstrap(DatabaseKind kind,
                                                  const QString& sqlFilePath,
                                                  const QString& targetNameOrDir = {});

enum class SqlFileExecutionTarget {
    BackgroundTask,
    NewQueryTab
};
struct SqlFileLaunchDecision {
    SqlFileExecutionTarget target = SqlFileExecutionTarget::BackgroundTask;
    bool openInNewTabAllowed = false;
    QString reason;
};
SqlFileLaunchDecision decideSqlFileExecutionTarget(bool userRequestedNewTab,
                                                   qint64 fileSizeBytes,
                                                   int fileCount = 1,
                                                   qint64 maxInteractiveTabBytes = 4LL * 1024 * 1024);

struct SqlScriptProgressState {
    int completedStatements = 0;
    int totalStatements = 0;
    double percent = 0.0;
    int currentLine = 0;
    QString currentPreview;
};

SqlScriptProgressState computeSqlScriptProgress(int completedStatements,
                                                  int totalStatements,
                                                  int currentLine,
                                                  const QString& currentStatement);

bool shouldBypassStandardSplitForRoutineScript(DatabaseKind kind,
                                               const QString& scriptSql);

struct DroppedSqlImportQueue {
    QStringList sqlFiles;
    QStringList zipArchives;
    QStringList ignoredFiles;
};

DroppedSqlImportQueue classifyDroppedSqlImportPaths(const QStringList& droppedPaths,
                                                    int maxFiles = 64);

struct LargeSqlScriptExecutionPlan {
    int batchStatementCount = 50;
    bool disablePerStatementUiEcho = false;
    bool disableLiveEditorFolding = false;
    qint64 maxBufferedResultBytes = 16LL * 1024 * 1024;
};

LargeSqlScriptExecutionPlan planLargeSqlScriptExecution(qint64 scriptBytes,
                                                        int estimatedStatements);

struct StatementSpan {
    int start = -1;
    int length = 0;
    bool valid = false;
};

StatementSpan resolveCurrentStatementSpanWithTrailingSemicolon(const QString& sql,
                                                                 int cursorOffset);
QStringList splitDelimitedImportLine(const QString& line,
                                     const QString& multiCharDelimiter,
                                     QChar quoteChar = QLatin1Char('"'));
QVector<QStringList> parseTsvImportRows(const QString& content);
QString buildImportUpsertSql(DatabaseKind kind,
                             const QString& tableSql,
                             const QStringList& columns,
                             const QStringList& keyColumns,
                             const QStringList& valueLiterals);
QString formatSqlServerUnicodeImportLiteral(const QString& value, bool isUnicodeColumn = true);
struct StreamingJsonImportPlan {
    qint64 totalBytes = 0;
    qint64 chunkBytes = 0;
    int estimatedChunks = 0;
    bool requiresStreaming = false;
};
StreamingJsonImportPlan planStreamingJsonImport(qint64 fileBytes,
                                                qint64 memoryBudgetBytes = 32 * 1024 * 1024);
QString stripTrailingCommentsAfterSemicolon(const QString& sql);
QStringList splitSqlScriptByBlankLines(const QString& sql);
struct CsvImportValidationIssue {
    int lineNumber = 0;
    int expectedColumns = 0;
    int actualColumns = 0;
    QString message;
};
QVector<CsvImportValidationIssue> validateCsvImportRowWidths(
    const QString& csvContent,
    const QString& delimiter = QStringLiteral(","));
QStringList splitSqliteStatementsPreservingEscapedQuotes(const QString& sql);
QStringList splitResilientDumpSqlStatements(const QString& rawScript);

}
