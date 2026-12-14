#pragma once

#include "types.hpp"
#include "quesail/sql.hpp"

namespace quesail {

enum class DdlGuardMode { Allow, Confirm, Block };

struct QuerySafetyPolicy {
    bool enabled = true, confirm = true, warnings = true;
    bool previewBeforeRun = true, previewWhileEditing = false;
    bool confirmUnmeasured = false;
    int rowThreshold = 1000, percentThreshold = 90, timeoutMs = 2500;
    DdlGuardMode ddlGuard = DdlGuardMode::Allow;
};

enum class QueryRisk { None, NoFilter, AlwaysTrue, Destructive, Unverified, DdlRestricted };
enum class ImpactStatus { NotRequested, Pending, Unavailable, Measured };

struct QueryImpact {
    ImpactStatus status = ImpactStatus::NotRequested;
    int matched = 0, total = -1;
    bool atLeast = false;
    QString detail;
};

struct QuerySafetyFinding {
    int index = 0, line = 1, begin = 0, end = 0; // Editor positions in UTF-16.
    QString operation, target;
    QueryRisk risk = QueryRisk::None;
    bool syntaxError = false;
    QueryImpact impact;
    QByteArray table, predicate;
    int predicateOffset = 0; // Relative to the original statement, in UTF-8.
    std::optional<qint64> writeLimit;
    QString matchCommand, totalCommand; // Native command adapters.
};

QVector<QuerySafetyFinding> inspectQuerySafety(DatabaseKind, const QString&,
    const QuerySafetyPolicy&, const Cancellation& = {},
    std::optional<sql::Dialect> lexicalDialect = {});
bool mightNeedQuerySafety(DatabaseKind, const QString&);
void measureQueryImpact(const ConnectionProfile&, const QString& schema,
    const QuerySafetyPolicy&, const QVector<BoundQueryStatement>&,
    QVector<QuerySafetyFinding>&, const Cancellation&, const ImpactQueryTrace& = {});
QString queryRiskMessage(QueryRisk);
QString queryImpactMessage(const QueryImpact&);
bool largeQueryImpact(const QueryImpact&, const QuerySafetyPolicy&);
bool requiresQueryConfirmation(const QuerySafetyFinding&, const QuerySafetyPolicy&);
struct DmlDryRunPreview {
    bool supported = false;
    QString operation;
    QString countSql;
    QString sampleRowsSql;
    QString reason;
};
DmlDryRunPreview buildDmlDryRunSelectSql(DatabaseKind kind, const QString& dmlSql, int previewLimit = 100);
struct TransactionAbortAnalysis {
    bool transactionAborted = false;
    bool shouldRetryStatement = false;
    bool requiresRollback = false;
    QString sqlState;
    QString recoverySql;
    QString userGuidance;
};
TransactionAbortAnalysis analyzeTransactionAbortError(DatabaseKind kind,
                                                      const QString& sqlState,
                                                      const QString& errorMessage);

struct DynamicSqlExecutionPlan {
    bool valid = false;
    QStringList statements;
    int skippedEmptyCells = 0;
    bool truncated = false;
    bool hasDestructiveOrDdl = false;
    QString warning;
};
DynamicSqlExecutionPlan buildDynamicSqlExecutionPlan(DatabaseKind kind,
                                                     const QVector<QStringList>& resultRows,
                                                     int sqlColumnIndex = 0,
                                                     int maxStatements = 500,
                                                     int maxTotalBytes = 4 * 1024 * 1024);

struct ServerDiagnosticNotice {
    QString severity;
    QString sqlState;
    QString message;
    QString detail;
    QString hint;
    QString context;
    QString whereClause;
    QString position;
};

QString formatServerDiagnosticNotice(const ServerDiagnosticNotice& notice);

struct MultiTargetSqlTarget {
    QString connectionId;
    QString databaseName;
    bool readOnly = false;
    bool isProduction = false;
};

struct MultiTargetSqlPlan {
    bool allowed = false;
    int targetCount = 0;
    int blockedTargets = 0;
    bool requiresConfirmation = false;
    QStringList blockedReasons;
    QVector<MultiTargetSqlTarget> runnableTargets;
};

MultiTargetSqlPlan planMultiDatabaseSqlExecution(DatabaseKind kind,
                                                  const QString& sql,
                                                  const QVector<MultiTargetSqlTarget>& targets,
                                                  bool allowProductionWrites = false,
                                                  int maxTargets = 100);

struct PgDoBlockTransactionCheck {
    int doBlockCount = 0;
    bool containsInternalTransactionControl = false;
    bool requiresAutocommitPerBlock = false;
    QString warning;
};

PgDoBlockTransactionCheck inspectPostgresDoBlockTransactions(const QString& sql);

enum class TransactionCommitMode {
    AutoCommit = 0,
    ManualCommit
};

struct SessionTransactionState {
    TransactionCommitMode configuredMode = TransactionCommitMode::AutoCommit;
    bool inActiveTransaction = false;
    int uncommittedWriteCount = 0;
    QString statusLabel;
};

QString buildTransactionCommitModeSql(DatabaseKind kind, TransactionCommitMode mode);
SessionTransactionState resolveDisplayedTransactionState(TransactionCommitMode configuredMode,
                                                        bool serverReportedAutocommit,
                                                        bool inActiveTransaction,
                                                        int uncommittedWriteCount);

QString buildPostgresMetadataLockSafePrefix(int lockTimeoutMs = 2000,
                                            int statementTimeoutMs = 5000);
}
