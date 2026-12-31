// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "catalog.hpp"
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <functional>
namespace quesail {
enum class SourceObjectKind {
    Unknown,
    View,
    MaterializedView,
    Procedure,
    Function,
    Trigger,
    Package,
    PackageBody,
    Sequence
};
struct SourceCompileError {
    QString objectName;
    QString objectType;
    int line = 0;
    int position = 0;
    QString attribute;
    QString text;
};
struct SourceDefinition {
    CatalogNode node;
    QString sql,sqlMode,debugSql;
    QVector<CatalogNode> parameters;
    QJsonObject creationContext;
    bool exists=false;
};
struct SourceDesignResult {
    SourceDefinition definition;
    // Recovery snapshots if replacing another part removes a definition or
    // leaves an uncertain outcome. Keep their source as reviewable drafts.
    QVector<SourceDefinition> dependentDrafts;
    QList<SourceCompileError> compileErrors;
    QString error,refreshError,warning;
    bool applied=false,deleted=false,rolledBack=false,restored=false,partial=false,cancelled=false;
};
inline bool isRoutineObject(const QString& kind) {return kind=="function" || kind=="procedure";}
inline bool isPackageMember(const CatalogNode& n) {return isRoutineObject(n.kind) && !n.tableProperties.value("packageName").toString().isEmpty();}
inline bool isSourceRelation(const QString& kind) {return kind=="view" || kind=="materializedView";}
constexpr bool supportsMaterializedViewRevision(DatabaseKind kind) {
    return kind==DatabaseKind::PrestoSql || kind==DatabaseKind::H2 || kind==DatabaseKind::GBase8a || kind==DatabaseKind::Oscar;
}
bool supportsSourceDesign(DatabaseKind,const QString& kind);
bool supportsSourceDesign(DatabaseKind,const CatalogNode&);
DatabaseKind genericJdbcViewDialect(const CatalogNode&);
bool genericJdbcPostgresObject(const CatalogNode&);
QString genericJdbcViewSaveSql(const CatalogNode&,const QString&,bool existing);
SourceDefinition materializedViewRevisionDraft(const ConnectionProfile&, const SourceDefinition&, const QString& newName);
// Databases without a native rename statement recreate the object under the
// new name and remove the old one only after the new object verifies.
SourceDesignResult renameSourceObject(const ConnectionProfile&, const CatalogNode&, const QString& newName,
                                      const Cancellation&);
QString sourceTemplate(const ConnectionProfile&,const CatalogNode&);
QString normalizeOceanBaseTriggerDefiner(QString sql);
QString rewriteSourceTarget(const QString&,const ConnectionProfile&,const CatalogNode&);
QString sourceCallSql(const ConnectionProfile&,const SourceDefinition&);
bool oracleRoutineInput(const CatalogNode& parameter);
// Keys are indices in SourceDefinition::parameters. Empty input is SQL NULL.
QString oracleRoutineCallSql(const ConnectionProfile&, const SourceDefinition&, const QHash<int, QString>& inputs);
QString sourceDropSql(const ConnectionProfile&,const CatalogNode&);
bool supportsOracleCompileErrors(DatabaseKind kind);
SourceObjectKind sourceObjectKind(const QString &kind);
QString oracleErrorObjectType(SourceObjectKind kind);
QList<SourceCompileError> readOracleCompileErrors(Database &db, DatabaseKind kind,
                                                  const QString &schema, const QString &name,
                                                  const QString &objectType);
QString formatCompileErrors(const QList<SourceCompileError> &errors);
QString normalizeSqlServerSourceLineEndings(const QString &sql);
bool sqlSourceEquivalentIgnoringLineEndings(const QString &a, const QString &b);
struct InvalidObjectEntry {
    QString schema;
    QString name;
    QString objectType;
    QString status;
};
struct BatchCompileResult {
    int attempted = 0;
    int succeeded = 0;
    int failed = 0;
    QStringList errors;
    bool cancelled = false;
};
QString invalidObjectsQuerySql(DatabaseKind kind, const QString &schema);
QString buildCompileObjectSql(DatabaseKind kind, const InvalidObjectEntry &entry);
BatchCompileResult batchCompileInvalidObjects(Database &db, const ConnectionProfile &profile,
                                              const QVector<InvalidObjectEntry> &entries,
                                              const Cancellation &cancel = cancellation());
bool supportsBatchCompile(DatabaseKind kind);
bool supportsNativeInvalidObjectQuery(DatabaseKind kind);
struct CompilableObjectEntry {
    CatalogNode node;
    QString status;
    QString objectType;
};
struct CompilableObjectListResult {
    QVector<CompilableObjectEntry> objects;
    QString error;
    bool truncated = false;
    bool cancelled = false;
};
CompilableObjectListResult loadCompilableObjects(Database &db, const ConnectionProfile &profile,
                                                 const QString &database, const QString &schema,
                                                 const QString &folderKind = {}, bool onlyInvalid = false,
                                                 bool includeSystem = false,
                                                 const Cancellation &cancel = cancellation());
CompilableObjectListResult loadCompilableObjectsInScope(
    const ConnectionProfile &profile,
    const QString &database,
    const QStringList &schemas,
    const QString &folderKind = {},
    bool onlyInvalid = false,
    bool includeSystem = false,
    const Cancellation &cancel = cancellation());
struct BatchCompileItemResult {
    CatalogNode node;
    QString sql;
    QString statusBefore;
    QString statusAfter;
    bool attempted = false;
    bool succeeded = false;
    QString error;
    QString diagnostics;
    qint64 elapsedMs = 0;
};
struct BatchCompileObjectsResult {
    QVector<BatchCompileItemResult> items;
    int attempted = 0;
    int succeeded = 0;
    int failed = 0;
    bool cancelled = false;
};
struct BatchCompileDependencyEdge {
    QString dependentSchema;
    QString dependentName;
    QString dependentKind;
    QString referencedSchema;
    QString referencedName;
    QString referencedKind;
};
struct BatchCompileSchedulePlan {
    QVector<int> orderedIndices;
    QHash<int, QStringList> cyclePeers;
};
BatchCompileSchedulePlan planBatchCompileOrder(
    const QVector<CatalogNode> &nodes,
    const QVector<BatchCompileDependencyEdge> &edges);
int runBatchCompileFixedPoint(
    int itemCount,
    int maxPasses,
    const std::function<QVector<int>(const QVector<int> &indices, int passIndex)> &compilePass,
    const Cancellation &cancel = cancellation());
BatchCompileObjectsResult compileCatalogObjects(
    const ConnectionProfile &profile, const QVector<CatalogNode> &nodes,
    const Cancellation &cancel = cancellation(),
    const std::function<void(int done, int total, const BatchCompileItemResult &)> &onProgress = {},
    bool retryFailedPass = true);
SourceDefinition readSourceDefinition(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
SourceDesignResult applySourceChanges(const ConnectionProfile&,const SourceDefinition&,const CatalogNode&,const QString&,bool remove,const Cancellation&);
QString sqlServerRoutineDefinitionSql(const QString &schema, const QString &routineName);
enum class PgRoutineCategory { Function, Procedure, TriggerFunction, Aggregate, Window };
PgRoutineCategory classifyPostgresRoutine(const QString &prokind, const QString &returnTypeName);
QString postgresRoutinesByCategorySql(const QString &schema, PgRoutineCategory category);
QString wrapMysqlRoutineWithDelimiter(const QString &ddl,
                                      const QString &preferredDelimiter = QStringLiteral("$$"));
bool hasBalancedSqlServerCaseBlocks(const QString &procSql);
QString normalizeSqlServerCreateOrAlterProcDdl(const QString &procSql);
QString buildSqlServerSpatialWktSelectExpr(const QString &columnName, const QString &columnType);
QString formatSqlServerGeographyWktLiteral(const QString &wkt, int srid = 4326);
int findSqlServerBeginEndBlockEndOffset(const QString &sql, int beginOffset);
bool hasCompletePostgresDollarQuotedBlock(const QString &sql);
QString formatStoredProcedureCallSql(DatabaseKind kind,
                                     const QString &schema,
                                     const QString &procName,
                                     const QStringList &argExpressions);
QString buildGBase8aProceduresCatalogSql(const QString &schema);
qsizetype firstSqlTokenOffset(const QString &sql);
bool sqlStartsWithKeyword(const QString &sql, QLatin1String keyword);
QString ensureCreateDdlPrefix(QString sql, const QString &prefix = QStringLiteral("CREATE OR REPLACE "));
}
Q_DECLARE_METATYPE(quesail::SourceCompileError)
Q_DECLARE_METATYPE(quesail::SourceDesignResult)
