// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "cancellation.hpp"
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
    bool comparePartitions = true;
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
    // SQL generation must honour the same exclusions in either direction.
    SchemaCompareOptions options;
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

struct DumpTableDdlEntry {
    QString tableName;
    QString createTableSql;
};
QVector<DumpTableDdlEntry> extractCreateTableDdlsFromMysqlDump(const QString &dumpSql,
                                                               int maxTables = 5000);

enum class TextDiffOp {
    Equal = 0,
    Insert,
    Delete
};

struct TextDiffLine {
    TextDiffOp op = TextDiffOp::Equal;
    int leftLine = 0;
    int rightLine = 0;
    QString text;
};

struct TextDiffResult {
    int addedLines = 0;
    int removedLines = 0;
    int unchangedLines = 0;
    bool truncated = false;
    QString unifiedText;
    QVector<TextDiffLine> lines;
};

TextDiffResult computeUnifiedTextDiff(const QString &leftText,
                                      const QString &rightText,
                                      const QString &leftLabel = QStringLiteral("left"),
                                      const QString &rightLabel = QStringLiteral("right"),
                                      int contextLines = 3,
                                      int maxLines = 4000);

struct SchemaCompareRegexFilter {
    QStringList includeTablePatterns;
    QStringList excludeTablePatterns;
    QStringList includeColumnPatterns;
    QStringList excludeColumnPatterns;
    bool caseSensitive = false;
};

bool schemaCompareMatchesTable(const SchemaCompareRegexFilter &filter,
                               const QString &tableName,
                               QStringList *invalidPatterns = nullptr);
bool schemaCompareMatchesColumn(const SchemaCompareRegexFilter &filter,
                                const QString &columnName,
                                QStringList *invalidPatterns = nullptr);

struct SchemaExportObjectBundle {
    QStringList tableDdls;
    QStringList indexDdls;
    QStringList viewDdls;
    QStringList triggerDdls;
};

QString assembleOrderedSchemaExportScript(const SchemaExportObjectBundle &bundle,
                                          bool includeTables = true,
                                          bool includeIndexes = true,
                                          bool includeViews = true,
                                          bool includeTriggers = true);

bool postgresRoutineChangeRequiresDropAndRecreate(const QString &oldReturnType,
                                                  const QString &newReturnType,
                                                  const QStringList &oldOutParams,
                                                  const QStringList &newOutParams);

struct SchemaDiffCliSpec {
    QString sourceProfile;
    QString targetProfile;
    QString sourceSchema;
    QString targetSchema;
    QString outputSqlPath;
    bool ignoreWhitespace = true;
    bool includeDrops = false;
};

QStringList buildSchemaDiffCliArgs(const SchemaDiffCliSpec &spec);

QString normalizePostgresSerialEquivalentType(const QString &typeName,
                                              const QString &defaultExpr = {});
QStringList buildPostgresSchemaEnsureAndOwnerDdl(const QString &schemaName,
                                                 const QString &ownerName = {});
bool isSchemaCompareCancellationRequested(const Cancellation &cancel);
void appendTablePartitionDiffs(const TableDefinition &src, const TableDefinition &dst,
                               DatabaseKind srcDialect, DatabaseKind dstDialect,
                               const SchemaCompareOptions &options,
                               QVector<SchemaPropertyDiff> &out);
QStringList generateTablePartitionCreateExtras(const ConnectionProfile &target,
                                               const TableDefinition &tbl,
                                               bool preTable,
                                               const SchemaCompareOptions &options);
enum class DdlDiffLineKind { Equal = 0, Added, Removed };
struct DdlDiffHunkLine {
    DdlDiffLineKind kind = DdlDiffLineKind::Equal;
    QString text;
};
QVector<DdlDiffHunkLine> computeDdlLineDiffHunks(const QString &sourceDdl, const QString &targetDdl);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::SchemaCompareResult)
Q_DECLARE_METATYPE(quesail::SchemaSyncApplyResult)
