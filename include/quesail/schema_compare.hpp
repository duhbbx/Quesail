#pragma once

#include "er_model.hpp"
#include "table_design.hpp"
#include "types.hpp"
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

namespace quesail {

struct SchemaCompareOptions {
    bool ignoreComments = false;
    bool ignoreTableOptions = true;
    bool ignoreAutoIncrement = true;
    bool caseInsensitiveNames = true;
    bool detectRenames = true;
    bool includeTables = true;
    bool includeViews = true;
    QString nameFilter;
};

enum class SchemaDiffKind { Identical, OnlyInSource, OnlyInTarget, Modified };

struct SchemaPropertyDiff {
    QString property, sourceValue, targetValue;
};

struct SchemaObjectDiff {
    QString objectKind; // "table", "view", etc.
    QString objectName, sourceSchema, targetSchema;
    QString sourceMatchedName; // non-empty when detected as rename
    SchemaDiffKind kind = SchemaDiffKind::Identical;
    QVector<SchemaPropertyDiff> properties;
    std::optional<TableDefinition> sourceTable, targetTable;
    QStringList foreignKeyTargets;
};

struct SchemaCompareResult {
    QString sourceSchema, targetSchema;
    QVector<SchemaObjectDiff> diffs;
    QStringList warnings;
    int identicalCount = 0, onlyInSourceCount = 0, onlyInTargetCount = 0, modifiedCount = 0;
    bool cancelled = false;
};

struct SchemaSyncStatementError {
    int index = 0;
    QString statement;
    QString error;
};

struct SchemaSyncApplyResult {
    int appliedStatements = 0;
    int failedStatements = 0;
    QVector<SchemaSyncStatementError> statementErrors;
    QString error;
    bool cancelled = false, rolledBack = false;
};

SchemaCompareResult compareSchemaProjects(const er::Project &source, const er::Project &target,
                                          const SchemaCompareOptions &options = {},
                                          const Cancellation &cancel = cancellation());

bool matchesSchemaCompareFilter(const TableDefinition &table, const SchemaCompareOptions &options);
QString adaptDdlForTargetVersion(const QString &ddl, DatabaseKind targetKind,
                                 DatabaseVersion targetVersion, QStringList *notes = nullptr);

SchemaCompareResult compareSchemas(const ConnectionProfile &source, const QString &sourceSchema,
                                   const ConnectionProfile &target, const QString &targetSchema,
                                   const SchemaCompareOptions &options = {},
                                   const Cancellation &cancel = cancellation());

QStringList generateSchemaSyncSql(const ConnectionProfile &target, const SchemaCompareResult &result,
                                  const QStringList &selectedObjects, bool reverseDirection = false);

SchemaSyncApplyResult applySchemaSyncSql(const ConnectionProfile &target, const QStringList &statements,
                                         const Cancellation &cancel = cancellation(),
                                         bool continueOnError = false);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::SchemaCompareResult)
Q_DECLARE_METATYPE(quesail::SchemaSyncApplyResult)
