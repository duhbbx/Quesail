// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "background_tasks.hpp"
#include "database_types.hpp"
#include "types.hpp"

#include <QHash>
#include <QMetaType>
#include <QPair>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class DatabaseCloneMode {
    SchemaAndData = 0,
    SchemaOnly = 1,
    DataOnly = 2
};

enum class DatabaseCloneConflictPolicy {
    Abort = 0,
    Merge = 1,
    DropAndRecreate = 2
};

enum class DatabaseCloneStrategy {
    SameConnectionNative = 0,
    SameConnectionPgTemplate = 1,
    LocalFileBackup = 2,
    CrossConnectionNativeStream = 3,
    FallbackCrossDialectMigration = 4
};

enum class DatabaseCloneObjectKind {
    DatabaseOrSchema = 0,
    Type = 1,
    Sequence = 2,
    Table = 3,
    Data = 4,
    ForeignKey = 5,
    View = 6,
    Routine = 7,
    Trigger = 8,
    Event = 9
};

enum class DatabaseCloneItemStatus {
    Succeeded = 0,
    Skipped = 1,
    Warning = 2,
    Failed = 3
};

struct DatabaseCloneScope {
    bool includeTables = true;
    bool includeViews = true;
    bool includeRoutines = true;
    bool includeTriggers = true;
    bool includeEvents = true;
    bool includeSequences = true;
    bool includeTypes = true;
    QStringList tableFilter; // Empty means all tables.
    QHash<QString, QString> tableRenames; // source table name -> target table name

    bool isFullScope() const {
        return includeTables && includeViews && includeRoutines && includeTriggers &&
               includeEvents && includeSequences && includeTypes &&
               tableFilter.isEmpty() && tableRenames.isEmpty();
    }
};

struct DatabaseCloneOptions {
    bool stripDefiner = true;
    bool syncSequences = true;
    bool tryPgTemplateFirst = true;
    bool continueOnError = false;
    bool preserveTargetScopeOnDrop = false; // Table-level copy: never drop/recreate the target database or schema.
    bool stripExternalForeignKeys = false;
    QSet<QString> allowedForeignKeyTargets; // Lowercased unqualified target table names allowed when stripExternalForeignKeys is true.
    bool truncateTargetBeforeDataCopy = false;
    int batchSize = 500;
    int concurrency = 1;
    QString charset;
    QString collation;
};

struct DatabaseCloneRequest {
    ConnectionProfile source;
    ConnectionProfile target;
    QString sourceDatabase;
    QString sourceSchema;
    QString targetDatabase;
    QString targetSchema;
    bool isSchemaScope = false;
    DatabaseCloneMode mode = DatabaseCloneMode::SchemaAndData;
    DatabaseCloneConflictPolicy conflictPolicy = DatabaseCloneConflictPolicy::Abort;
    DatabaseCloneScope scope;
    DatabaseCloneOptions options;
    QStringList retryObjectKeys; // Optional "<kind>:<name>" subset for retry.

    QString sourceScopeName() const {
        if (isSchemaScope)
            return sourceSchema.trimmed().isEmpty() ? sourceDatabase.trimmed() : sourceSchema.trimmed();
        return sourceDatabase.trimmed().isEmpty() ? sourceSchema.trimmed() : sourceDatabase.trimmed();
    }
    QString targetScopeName() const {
        if (isSchemaScope)
            return targetSchema.trimmed().isEmpty() ? targetDatabase.trimmed() : targetSchema.trimmed();
        return targetDatabase.trimmed().isEmpty() ? targetSchema.trimmed() : targetDatabase.trimmed();
    }
};

struct DatabaseClonePlan {
    bool valid = false;
    bool sameEngineFamily = false;
    bool sameConnection = false;
    bool canRunDirectClone = false;
    DatabaseCloneStrategy strategy = DatabaseCloneStrategy::FallbackCrossDialectMigration;
    QString strategyLabel;
    QString strategyDetail;
    QString warning;
    QString error;
};

struct DatabaseCloneObjectReport {
    DatabaseCloneObjectKind kind = DatabaseCloneObjectKind::Table;
    QString name;
    DatabaseCloneItemStatus status = DatabaseCloneItemStatus::Succeeded;
    qint64 rowsCopied = 0;
    qint64 elapsedMs = 0;
    QString message;
    QString failedSql;

    QString objectKey() const;
};

struct DatabaseCloneReport {
    bool succeeded = false;
    bool partial = false;
    bool cancelled = false;
    DatabaseCloneStrategy strategyUsed = DatabaseCloneStrategy::SameConnectionNative;
    bool fellBackFromPgTemplate = false;
    QString fallbackNote;
    qint64 totalElapsedMs = 0;
    qint64 totalRowsCopied = 0;
    int tablesCopied = 0;
    int objectsSucceeded = 0;
    int objectsSkipped = 0;
    int objectsWarned = 0;
    int objectsFailed = 0;
    QVector<DatabaseCloneObjectReport> items;
    QString failedSqlExport;
    QString summary;
};

struct SplitTableForeignKeysResult {
    QString skeletonDdl;
    QStringList deferredForeignKeySqls;
};

bool areSameCloneEngineFamily(DatabaseKind source, DatabaseKind target);
bool supportsPostgresTemplateClone(DatabaseKind kind);
QString selectPostgresAdminDatabase(const QString &configuredDatabase,
                                    const QStringList &avoidDatabases);
QString databaseCloneStrategyLabel(DatabaseCloneStrategy strategy);
QString databaseCloneObjectKindLabel(DatabaseCloneObjectKind kind);
QString databaseCloneItemStatusLabel(DatabaseCloneItemStatus status);

DatabaseClonePlan planDatabaseClone(const DatabaseCloneRequest &request);

SplitTableForeignKeysResult splitTableForeignKeysFromDdl(
    const QString &createTableSql,
    DatabaseKind kind,
    const QString &sourceScope,
    const QString &targetScope,
    const QString &tableName = {});

QString rewriteObjectDdlScope(
    const QString &ddl,
    DatabaseKind kind,
    const QString &sourceScope,
    const QString &targetScope,
    bool stripDefiner = true);

QString resolveTargetTableName(
    const DatabaseCloneScope &scope,
    const QString &sourceTable);

QString rewriteObjectDdlTableRenames(
    const QString &ddl,
    DatabaseKind kind,
    const QHash<QString, QString> &tableRenames);

QString stripCqlTableIdOption(const QString &ddl);

QString rewriteCqlKeyspaceCreateDdl(
    const QString &ddl,
    DatabaseKind kind,
    const QString &sourceKeyspace,
    const QString &targetKeyspace);

QStringList orderViewsByReference(
    const QVector<QPair<QString, QString>> &viewNameAndDdl,
    DatabaseKind kind);

int computeWeightedClonePercent(DatabaseCloneMode mode,
                                int stageIndex,
                                double stageFraction);

bool checkTargetScopeExists(const ConnectionProfile &target,
                            const QString &database,
                            const QString &schema,
                            bool isSchemaScope,
                            const Cancellation &cancel,
                            QString *errorOut = nullptr);

QStringList listCloneableSourceTables(const ConnectionProfile &source,
                                      const QString &database,
                                      const QString &schema,
                                      bool isSchemaScope,
                                      const Cancellation &cancel,
                                      QString *errorOut = nullptr);

DatabaseCloneReport executeDatabaseClone(const DatabaseCloneRequest &request,
                                         const TaskContext &task);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::DatabaseCloneMode)
Q_DECLARE_METATYPE(quesail::DatabaseCloneConflictPolicy)
Q_DECLARE_METATYPE(quesail::DatabaseCloneStrategy)
Q_DECLARE_METATYPE(quesail::DatabaseCloneObjectKind)
Q_DECLARE_METATYPE(quesail::DatabaseCloneItemStatus)
Q_DECLARE_METATYPE(quesail::DatabaseCloneObjectReport)
Q_DECLARE_METATYPE(quesail::DatabaseCloneReport)
