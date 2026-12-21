#pragma once

#include "quesail/migration_engine.hpp"
#include "quesail/i18n.hpp"

#include "quesail/catalog.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/data_transfer.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/extended_objects.hpp"
#include "quesail/migration_assessment.hpp"
#include "quesail/object_dependencies.hpp"
#include "quesail/package_design.hpp"
#include "quesail/routine_design.hpp"
#include "quesail/sequence_design.hpp"
#include "quesail/source_design.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/worker_stack.hpp"
#include "quesail/table_design.hpp"
#include "quesail/trigger_design.hpp"

#include <QDate>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMutex>
#include <QMutexLocker>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QTextStream>
#include <QThread>
#include <QTime>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>
#include <stdexcept>
#include <utility>


namespace quesail {
namespace migration_proc {
struct ProceduralConversionContext;
}

QString convertObjectDdlWithContext(const QString &sourceDdl,
                                    MigrationObjectKind kind,
                                    DatabaseKind sourceKind,
                                    DatabaseKind targetKind,
                                    const migration_proc::ProceduralConversionContext *procCtx,
                                    QStringList &notes,
                                    DdlConversionStatus &status);

void populateTableSubObjects(const ConnectionProfile &source,
                             const ConnectionProfile &target,
                             MigrationObjectPlan &tableObj,
                             const QStringList &srcQualifiers,
                             const QString &targetSchema,
                             bool caseSensitive,
                             const TableDefinition *sourceDefOpt);

namespace migration_detail {

using K = DatabaseKind;

struct SqlIdentToken {
    QString raw;
    QString unquoted;
    bool wasQuoted = false;
};

struct ResolvedTransferColumns {
    QVector<TableColumn> transferCols;
    QStringList srcQuotedCols;
    QStringList dstQuotedCols;
    QStringList srcColNames;
    QStringList srcColTypes;
    QStringList dstColNames;
    QStringList dstColTypes;
    QVector<int> pkColIndices;
    QStringList srcPkQuoted;
    QStringList dstPkQuoted;
    TableDefinition srcOrderDef;
};

bool isPostgresFamily(DatabaseKind kind);
bool isSqliteFamily(DatabaseKind kind);
bool isOracleFamily(DatabaseKind kind);
QString effectiveSchemaName(const ConnectionProfile &profile, const QString &schema);
ConnectionProfile scopedProfileForSchema(const ConnectionProfile &profile, const QString &schema);
QString sqlStringLiteral(QString text, DatabaseKind driver);
QString formatSqlLiteralValue(const QVariant &value, DatabaseKind driver);
QVariant normalizeValueForTarget(const QVariant &value, const TableColumn &targetCol, DatabaseKind targetKind);
bool supportsMultiRowInsert(DatabaseKind kind);
bool supportsOnConflictUpsert(DatabaseKind kind);
QString makeObjectKey(MigrationObjectKind kind, const QString &schema, const QString &name, const QString &detail = {});
int objectKindOrderRank(MigrationObjectKind kind);
QString suggestedActionForError(MigrationErrorCategory category, const QString &rawError);
void addUniqueNote(QStringList &notes, const QString &note);
bool matchesAnyQualifier(const QString &value, const QStringList &qualifiers, Qt::CaseSensitivity cs);
QStringList collectSourceQualifiers(const ConnectionProfile &source, const QStringList &sourceSchemas,
                                    const QString &extraSchema = {});
bool isSqlIdentStart(QChar ch);
bool isSqlIdentChar(QChar ch);
bool parseSqlIdentAt(const QString &sql, int pos, int &endPos, SqlIdentToken &out);
void rewriteSplitDdlQualifiers(TableSplitDdl &split, const QStringList &sourceQualifiers,
                               const QString &targetQualifier, DatabaseKind sourceKind,
                               DatabaseKind targetKind, bool caseSensitive);
QString composeStage2TableDdl(const TableSplitDdl &split);
bool manualTableDdlContainsSubObject(const QString &tableDdl, const TableSubObjectPlan &sub);
void normalizeForeignKeyReferenceTarget(TableObject &tobj, DatabaseKind targetKind,
                                        const QString &effTargetSchema, const QString &effTargetDatabase,
                                        const QStringList &sourceQualifiers, Qt::CaseSensitivity cs);
bool syncTableDefinitionFromMappings(MigrationObjectPlan &obj, DatabaseKind targetKind);
ResolvedTransferColumns resolveTransferColumns(const MigrationObjectPlan &obj, const TableDefinition &targetDef,
                                               DatabaseKind sourceKind, DatabaseKind targetKind,
                                               bool caseSensitive);
void escalateStatus(DdlConversionStatus &status, DdlConversionStatus next);
QString replaceOutsideStrings(const QString &sql, const QRegularExpression &rx,
                              const std::function<QString(const QRegularExpressionMatch &)> &replacer,
                              bool *changed = nullptr);
QVector<CatalogNode> loadSqliteMasterNodes(Database &db, const QString &schema, const QString &type,
                                           const QString &nodeKind, const Cancellation &cancel);
QString readSourceObjectDdl(Database &srcDb, const ConnectionProfile &scopedSrc, const CatalogNode &node,
                            MigrationObjectKind kind, const Cancellation &cancel);
qint64 queryTableRowCountSafe(Database &db, const ConnectionProfile &profile, const CatalogNode &node,
                              const QString &whereFilter, const Cancellation &cancel);
bool targetObjectExists(Database &dstDb, const ConnectionProfile &scopedDst, MigrationObjectKind kind,
                        const QString &schema, const QString &name, const Cancellation &cancel,
                        bool caseSensitive = false);
QString buildDropObjectSql(const ConnectionProfile &scopedDst, MigrationObjectKind kind,
                           const QString &schema, const QString &name);
QString rewriteObjectNameInDdl(const QString &ddl, MigrationObjectKind kind, const QString &oldName,
                               const QString &newName, DatabaseKind targetKind);
QStringList renderPlannedTableObjects(const ConnectionProfile &target, TableDefinition def);
bool hasExecutableSqlTokens(const QString &ddl, DatabaseKind targetKind);
QStringList splitExecutableStatementsImpl(const QString &ddl, MigrationObjectKind kind, DatabaseKind targetKind);
MigrationPhase phaseForStatement(MigrationObjectKind kind, const QString &stmt);
std::optional<int> findColumnLengthOverride(const ColumnLengthPolicy &policy, const QString &tableColKey,
                                            bool caseSensitive = false);
int engineMaxInlineVarchar(DatabaseKind targetKind, bool isNational);
QString targetLargeTextType(DatabaseKind targetKind);
QString resolveBaseMappedTypeForPolicy(const ColumnTypeMapping &cm, const TableColumn &col, DatabaseKind targetKind);
QString fallbackSplitObjectSql(const ConnectionProfile &target, const TableDefinition &def, const TableObject &obj);
bool isEngineReservedConstraintName(DatabaseKind kind, const QString &name);
QString formatAddPrimaryKeySql(DatabaseKind kind, const QString &qualTable, const QString &rawPkName,
                               bool pkSystemGenerated, const QString &tableObjectName, const QStringList &pkCols);
QString formatSplitConstraintFallbackSql(const ConnectionProfile &target, const TableDefinition &def,
                                         const TableObject &obj);
QString qualifyUnqualifiedCreateObjectHeader(const QString &ddl, MigrationObjectKind kind,
                                             const QString &targetSchema, DatabaseKind targetKind);
struct ScopedTargetConnection {
    std::unique_ptr<Database> db;
    QString schemaSwitchWarning;
};
ScopedTargetConnection openScopedTargetDatabase(const ConnectionProfile &target,
                                                const QString &targetSchema,
                                                const Cancellation &cancel);
QString buildExportSessionContextSql(DatabaseKind targetDriver,
                                     const QString &targetSchema,
                                     const QString &targetDatabase = {});
bool planHasCaseCollidingObjects(const MigrationTaskPlan &plan);
struct KnownMigratedObjects {
    QHash<QString, QString> exactRelations;
    QHash<QString, QString> foldedRelations;
    QHash<QString, QString> exactSequences;
    QHash<QString, QString> foldedSequences;
};
QString rewriteNonTableBodyKnownReferences(const QString &ddl,
                                           MigrationObjectKind kind,
                                           const QString &effTargetSchema,
                                           const QStringList &sourceQualifiers,
                                           DatabaseKind sourceKind,
                                           DatabaseKind targetKind,
                                           bool caseSensitiveMatching,
                                           const KnownMigratedObjects &known);
QString renderSourceIndexFallbackSql(const ConnectionProfile &source, const TableDefinition &def, const TableObject &obj);
QString normalizeTimestampLikeString(const QString &raw);
qint64 measureSchemaStorageBytes(const ConnectionProfile &profile, const QString &schemaName,
                                 const Cancellation &cancel);
bool compareNormalizedVariants(const QVariant &a, const QVariant &b);
void executeBoundOrLiteral(Database &dstDb, const QString &boundSql, const QVector<QVariant> &args,
                           const QString &literalSql, const Cancellation &cancel);
QStringList buildOrderByColumns(const TableDefinition &def, DatabaseKind kind);
QString buildKeysetPredicate(const QStringList &quotedPkCols, const QVariantList &lastValues, DatabaseKind driver);
QString buildFilteredPagedSelectSql(const ConnectionProfile &source, const CatalogNode &node,
                                    const QStringList &quotedColumns, const QStringList &orderColumns,
                                    const QStringList &wherePredicates, qint64 offset, int limit);
void writeBatchRowsWithPolicy(Database &dstDb, const ConnectionProfile &target, const TableDefinition &targetDef,
                              const QVector<TableColumn> &transferCols, const QStringList &dstQuotedCols,
                              const QVector<int> &pkColIndices, const QVector<QVector<QVariant>> &rows,
                              DataConflictPolicy dataConflict, bool transactionPerChunk, QString &lastExecutedSql,
                              const Cancellation &cancel);
qint64 estimateRowPayloadBytes(const QVector<QVector<QVariant>> &rows);
QString sanitizeCheckpointTaskId(const QString &taskId);
QString checkpointFilePath(const QString &checkpointDir, const QString &taskId);
QJsonValue variantToCheckpointJson(const QVariant &v);
QVariant checkpointJsonToVariant(const QJsonValue &val);
QString formatDbTypeAndVersion(DatabaseKind kind, const QString &version);
MigrationTaskReport runMigrationTaskInternal(const ConnectionProfile &source, const ConnectionProfile &target,
                                             const MigrationTaskPlan &inputPlan, const MigrationExecutionOptions &options,
                                             const MigrationProgressCallback &progressCb, const Cancellation &cancel);

} // namespace migration_detail
} // namespace quesail
