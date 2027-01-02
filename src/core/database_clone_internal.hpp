// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_clone.hpp"
#include "quesail/database.hpp"
#include "quesail/sql.hpp"

#include <QElapsedTimer>
#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>
#include <memory>

namespace quesail::clone_internal {

enum class CloneFamily {
    Other,
    MySql,
    AnalyticalMySql,
    Postgres,
    SQLite,
    DuckDb,
    Oracle,
    Dameng,
    SqlServer,
    ClickHouse,
    Db2,
    Firebird,
    SapHana,
    H2Family,
    AnsiSql,
    RemoteSqlite,
    AccessFile,
    Cql
};

CloneFamily classifyCloneFamily(DatabaseKind kind);
sql::Dialect lexicalDialectFor(DatabaseKind kind);
QString stripIdentifierQuotes(const QString &raw);
QString quoteIdent(const QString &ident, DatabaseKind kind);
QString qualifyObject(const QString &scope, const QString &name, DatabaseKind kind);
QString escapeSqlLiteral(const QString &raw);

bool isCancelled(const Cancellation &cancel);
void throwIfCancelled(const Cancellation &cancel);

bool shouldIncludeTable(const DatabaseCloneScope &scope, const QString &tableName);
bool shouldIncludeObjectKey(const DatabaseCloneRequest &request,
                            DatabaseCloneObjectKind kind,
                            const QString &name);

ConnectionProfile scopedProfile(const ConnectionProfile &base,
                                const QString &database,
                                const QString &schema,
                                bool isSchemaScope);

QString formatErrorMessage(const std::exception &e);

class CloneProgressTracker {
public:
    CloneProgressTracker(DatabaseCloneMode mode, const TaskContext &task);

    void setStage(int stageIndex,
                  int stageCount,
                  const QString &phase,
                  qint64 done,
                  qint64 total,
                  TaskUnit unit,
                  qint64 secondaryDone = 0,
                  TaskUnit secondaryUnit = TaskUnit::Rows,
                  bool force = false);

    void reportFraction(int stageIndex,
                        int stageCount,
                        double stageFraction,
                        const QString &phase,
                        qint64 done,
                        qint64 total,
                        TaskUnit unit,
                        qint64 secondaryDone = 0,
                        TaskUnit secondaryUnit = TaskUnit::Rows,
                        bool force = false);

    void reportRaw(const TaskProgress &tp, bool force = false);

    int lastPercent() const { return lastPercent_; }

private:
    DatabaseCloneMode mode_;
    TaskContext task_;
    QElapsedTimer throttle_;
    int lastStage_ = -1;
    int lastPercent_ = 0;
};

void recordItem(DatabaseCloneReport &report,
                DatabaseCloneObjectKind kind,
                const QString &name,
                DatabaseCloneItemStatus status,
                qint64 rowsCopied,
                qint64 elapsedMs,
                const QString &message = {},
                const QString &failedSql = {});

void finalizeReport(DatabaseCloneReport &report,
                    const DatabaseCloneRequest &request,
                    qint64 elapsedMs);

// Metadata & native DDL helpers shared by Tier 1 and Tier 2.
struct CloneTableInfo {
    QString name;
    qint64 estimatedRows = 0;
    qint64 autoIncrement = 0;
    QString createDdl;
    QStringList insertColumns;
    bool hasIdentityColumn = false;
    bool isPartitioned = false;
    QStringList postCreatePartitionDdls;
};

struct CloneObjectDdl {
    DatabaseCloneObjectKind kind = DatabaseCloneObjectKind::View;
    QString name;
    QString ddl;
    bool isPackageBody = false;
    bool isMaterializedView = false;
};

struct CloneSequenceInfo {
    QString name;
    QString createDdl;
    qint64 lastValue = 1;
    bool isCalled = false;
};

struct CloneSourceBundle {
    QString charset;
    QString collation;
    QVector<CloneObjectDdl> preTableDdls;
    QVector<CloneObjectDdl> types;
    QVector<CloneSequenceInfo> sequences;
    QVector<CloneTableInfo> tables;
    QVector<CloneObjectDdl> views;
    QVector<CloneObjectDdl> routines;
    QVector<CloneObjectDdl> triggers;
    QVector<CloneObjectDdl> events;
    QStringList extraIndexes;
    qint64 totalEstimatedRows() const;
};

bool isTableExistsInTarget(Database &db,
                           DatabaseKind kind,
                           const QString &scope,
                           const QString &tableName,
                           const Cancellation &cancel);

bool queryScopeExistsOnDb(Database &db,
                          DatabaseKind kind,
                          const QString &database,
                          const QString &schema,
                          bool isSchemaScope,
                          const Cancellation &cancel);

QStringList queryTablesOnDb(Database &db,
                            DatabaseKind kind,
                            const QString &database,
                            const QString &schema,
                            bool isSchemaScope,
                            const Cancellation &cancel);

CloneSourceBundle inspectSourceBundle(Database &sourceDb,
                                      const DatabaseCloneRequest &request,
                                      const Cancellation &cancel,
                                      const std::function<void(const QString &, int, int)> &onProgress = {});

void inspectPostgresSchemaBundle(Database &db,
                                 const DatabaseCloneRequest &req,
                                 const QString &srcSchema,
                                 const QString &dstSchema,
                                 CloneSourceBundle &bundle,
                                 const Cancellation &cancel,
                                 const std::function<void(const QString &, int, int)> &onProgress = {});

qint64 streamQualifiedTableRows(Database &sourceDb,
                                Database &targetDb,
                                DatabaseKind srcKind,
                                DatabaseKind dstKind,
                                const QString &srcRef,
                                const QString &dstRef,
                                const CloneTableInfo &tbl,
                                int batchSize,
                                const Cancellation &cancel,
                                const std::function<void(qint64)> &onRowsChunk);

QString createTargetScopeSql(const DatabaseCloneRequest &request,
                             const CloneSourceBundle &bundle,
                             bool dropFirst);

QString buildCreateTableFromColumnsFallback(Database &db,
                                            DatabaseKind kind,
                                            const QString &scope,
                                            const QString &tableName,
                                            const Cancellation &cancel,
                                            QStringList *deferredFksOut,
                                            QStringList *insertColsOut,
                                            bool *hasIdentityOut);

QString extractForeignKeyReferencedTable(const QString &fkSql, DatabaseKind kind);

void executeDeferredForeignKeys(Database &targetDb,
                                const DatabaseCloneRequest &request,
                                const QVector<QPair<QString, QString>> &fks,
                                DatabaseCloneReport &report,
                                CloneProgressTracker &progress,
                                int stageIndex,
                                int stageCount,
                                const Cancellation &cancel);

void executeViewsMultiPass(Database &targetDb,
                           const DatabaseCloneRequest &request,
                           const QVector<CloneObjectDdl> &views,
                           DatabaseCloneReport &report,
                           CloneProgressTracker &progress,
                           int stageIndex,
                           int stageCount,
                           const Cancellation &cancel);

void executeRoutinesAndTriggers(Database &targetDb,
                                const DatabaseCloneRequest &request,
                                const QVector<CloneObjectDdl> &routines,
                                const QVector<CloneObjectDdl> &triggers,
                                const QVector<CloneObjectDdl> &events,
                                DatabaseCloneReport &report,
                                CloneProgressTracker &progress,
                                int stageIndex,
                                int stageCount,
                                const Cancellation &cancel);

void syncTargetSequences(Database &targetDb,
                         const DatabaseCloneRequest &request,
                         const QVector<CloneSequenceInfo> &sequences,
                         const QVector<CloneTableInfo> &tables,
                         DatabaseCloneReport &report,
                         const Cancellation &cancel);

void toggleForeignKeyChecks(Database &db,
                            DatabaseKind kind,
                            bool enable,
                            const Cancellation &cancel);

DatabaseCloneReport executeSameConnectionClone(const DatabaseCloneRequest &request,
                                               const DatabaseClonePlan &plan,
                                               const TaskContext &task);

DatabaseCloneReport executeCrossConnectionStreamClone(const DatabaseCloneRequest &request,
                                                      const DatabaseClonePlan &plan,
                                                      const TaskContext &task);

// Extended relational database metadata extractors (Db2, Firebird, SAP HANA,
// H2/HSQLDB/Derby, Remote SQLite, and ANSI/JDBC relational & DW engines).
bool isExtendedTableExistsInTarget(Database &db,
                                   DatabaseKind kind,
                                   const QString &scope,
                                   const QString &tableName,
                                   const Cancellation &cancel);

bool queryExtendedScopeExists(Database &db,
                              DatabaseKind kind,
                              const QString &database,
                              const QString &schema,
                              bool isSchemaScope,
                              const Cancellation &cancel);

QStringList queryExtendedTables(Database &db,
                                DatabaseKind kind,
                                const QString &database,
                                const QString &schema,
                                bool isSchemaScope,
                                const Cancellation &cancel);

void inspectExtendedSourceBundle(Database &db,
                                 const DatabaseCloneRequest &req,
                                 CloneSourceBundle &bundle,
                                 const Cancellation &cancel,
                                 const std::function<void(const QString &, int, int)> &onProgress = {});

QString createExtendedTargetScopeSql(const DatabaseCloneRequest &request,
                                     const CloneSourceBundle &bundle);

// Cassandra / ScyllaDB keyspace clone metadata & executor helpers.
bool queryCqlScopeExists(Database &db,
                         const QString &keyspace,
                         const Cancellation &cancel);
QStringList queryCqlTables(Database &db,
                           const QString &keyspace,
                           const Cancellation &cancel);
bool isCqlTableExistsInTarget(Database &db,
                              const QString &keyspace,
                              const QString &tableName,
                              const Cancellation &cancel);
DatabaseCloneReport executeCqlKeyspaceClone(const DatabaseCloneRequest &request,
                                            const DatabaseClonePlan &plan,
                                            const TaskContext &task);

// PostgreSQL multi-schema database clone & maintenance-DB helpers.
ConnectionProfile pgAdminProfile(const ConnectionProfile &base,
                                   const QStringList &avoidDatabases);
std::unique_ptr<Database> connectPgAdminDatabase(const ConnectionProfile &base,
                                                 const QStringList &avoidDatabases);
void dropPostgresDatabaseIfExists(Database &adminDb,
                                  DatabaseKind kind,
                                  const QString &dstDatabase,
                                  const Cancellation &cancel);
bool matchPgDatabaseTableFilter(const DatabaseCloneScope &scope,
                                const QString &schema,
                                const QString &table);
QString resolvePgDatabaseTargetTable(const DatabaseCloneScope &scope,
                                     const QString &schema,
                                     const QString &table);
QHash<QString, QString> pgSchemaTableRenames(const DatabaseCloneScope &scope,
                                             const QString &schema);
DatabaseCloneReport executePostgresDatabaseClone(const DatabaseCloneRequest &request,
                                                 const DatabaseClonePlan &plan,
                                                 const TaskContext &task);

// Partitioned table clone helpers (PostgreSQL 10+ & SQL Server PF/PS).
QString buildPostgresPartitionBySuffix(Database &db,
                                       const QString &schema,
                                       const QString &tableName,
                                       const Cancellation &cancel);
QStringList collectPostgresChildPartitionDdls(Database &db,
                                              DatabaseKind kind,
                                              const QString &srcSchema,
                                              const QString &parentTable,
                                              const Cancellation &cancel);
QString rewritePostgresPartitionChildDdl(const QString &ddl,
                                         DatabaseKind kind,
                                         const QString &srcSchema,
                                         const QString &dstSchema,
                                         const QString &oldParent,
                                         const QString &newParent,
                                         bool ifNotExists);
void collectSqlServerPartitionObjects(Database &db,
                                      const QString &srcSchema,
                                      CloneSourceBundle &bundle,
                                      const Cancellation &cancel);
void executeClonePreTableDdls(Database &targetDb,
                              const DatabaseCloneRequest &request,
                              const QVector<CloneObjectDdl> &preTableDdls,
                              DatabaseCloneReport &report,
                              const Cancellation &cancel);
void executeClonePostCreatePartitions(Database &targetDb,
                                      DatabaseKind kind,
                                      const DatabaseCloneRequest &request,
                                      const QString &srcSchema,
                                      const QString &dstSchema,
                                      const QString &srcTable,
                                      const QString &dstTable,
                                      const QStringList &childDdls,
                                      DatabaseCloneReport &report,
                                      const Cancellation &cancel);

} // namespace quesail::clone_internal
