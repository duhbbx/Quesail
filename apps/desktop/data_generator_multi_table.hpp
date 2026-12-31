// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database.hpp"
#include "quesail/database_types.hpp"
#include "quesail/document_data_generation.hpp"
#include "quesail/table_design.hpp"
#include "quesail/types.hpp"

#include <QJsonObject>
#include <QString>
#include <QVector>
#include <functional>

class QComboBox;
class QTableWidget;
class QTreeWidgetItem;

namespace quesail::ui {

struct GeneratorNavigationContext {
    QString profileId;
    quesail::CatalogNode node;
};

// True for relational engines that expose both a database and a schema level
// (PostgreSQL family, openGauss, Kingbase, SQL Server, DuckDB, Snowflake, etc.).
bool driverHasDatabaseAndSchema(quesail::DatabaseKind driver);

// True for schema-only engines where scopeSelect_ represents schema directly
// (Oracle, Dameng, DB2, SAP HANA, etc.).
bool driverIsSchemaOnlyScope(quesail::DatabaseKind driver);

// Computes a concise dynamic tab title reflecting the active target.
QString formatDataGeneratorTabTitle(bool multiMode,
                                    int checkedCount,
                                    const quesail::CatalogNode &activeNode,
                                    const QString &fallbackScope,
                                    const QString &fallbackObject);

// Canonical key for per-table rule state & caches in multi-table mode.
QString multiTableCanonicalKey(const quesail::CatalogNode &node);

// Resolves connection/database/schema/table context from the currently selected
// navigation tree item, walking parent items as needed.
GeneratorNavigationContext resolveNavigationGeneratorContext(
    QTreeWidgetItem *item,
    const QVector<quesail::ConnectionProfile> &profiles);

// Collects relational table nodes under the given database or schema scope.
QVector<quesail::CatalogNode> collectRelationalTablesInScope(
    quesail::Database &db,
    const quesail::ConnectionProfile &profile,
    const quesail::CatalogNode &scopeNode,
    const quesail::Cancellation &cancel);

// Extracts relational generation rules JSON from the fields table widget.
QJsonObject collectRelationalRulesFromTable(const QTableWidget *tableWidget);

// Populates the fields table widget using either saved per-table rules or
// suggested defaults, and returns the applied rule JSON.
QJsonObject populateRelationalFieldsTable(
    QTableWidget *tableWidget,
    const quesail::TableDefinition &def,
    quesail::DatabaseKind driver,
    const QJsonObject &rulesOverride,
    const std::function<QString(const QString &)> &ruleLabelForKey,
    const std::function<QString(const QString &)> &distLabelForKey);

// Returns a concise list of unique-key badges/descriptions for a column (PK / UK).
QString describeUniqueKeyForColumn(const quesail::TableDefinition &def,
                                   int columnIndex,
                                   quesail::DatabaseKind driver);

// Counts enabled triggers on the target table for informational hints.
int countEnabledTriggersOnTable(const quesail::TableDefinition &def);

// Formats per-table execution summary line including conflict retries and skips.
QString formatMultiTableExecutionLine(int stepNumber,
                                      int totalTables,
                                      const QString &tableName,
                                      qint64 writtenRows,
                                      qint64 retries,
                                      qint64 skippedRows);

// Formats relational preview rows into INSERT SQL statements, filtering omitted default columns.
QString formatGenerationPreviewSql(quesail::DatabaseKind driver,
                                   const quesail::CatalogNode &node,
                                   const quesail::TableDefinition &def,
                                   const quesail::QueryResult &rawResult,
                                   int maxRows);

// Computes dependency/cycle hint text and status summary for the multi-table table widget.
struct MultiTableDependencyHintResult {
    QString hintText;
    QString statusSummary;
};
MultiTableDependencyHintResult computeMultiTableDependencyHint(
    const QTableWidget *multiTableList,
    const QHash<QString, quesail::TableDefinition> &cachedDefs,
    bool caseSensitive,
    bool hasCycles,
    const QStringList &cycleTables);

quesail::TableDefinition buildSyntheticRelationalTable(const QString &tableName,
                                                       const QVector<quesail::DocumentFieldSpec> &fields);

quesail::QueryResult documentsToQueryResult(const QVector<quesail::DocumentFieldSpec> &fields,
                                            const QVector<QJsonObject> &docs);

// Populates scopeSelect_ matching desiredScope exactly or case-insensitively;
// if desiredScope is non-empty and absent from scopes, inserts a fallback entry
// so selection never silently reverts to index 0.
void populateScopeSelectWithFallback(
    QComboBox *scopeSelect,
    const QVector<quesail::CatalogNode> &scopes,
    const QString &desiredScope,
    bool schemaOnly,
    const std::function<QString(const quesail::CatalogNode &)> &labelFn);

// Populates schemaSelect_ matching desiredSchema across schema/name/label and
// keeping parent database metadata; inserts a fallback entry if absent instead
// of reverting to "All Schemas".
void populateSchemaSelectWithFallback(
    QComboBox *schemaSelect,
    const QVector<quesail::CatalogNode> &schemas,
    const quesail::CatalogNode &dbNode,
    const QString &desiredSchema);

// Returns true when the currently selected scope/schema matches activeNode,
// preventing async cascade refills from cancelling an in-flight table schema load.
bool generatorScopeMatchesActiveNode(
    const quesail::CatalogNode &activeNode,
    const quesail::CatalogNode &selectedDb,
    const quesail::CatalogNode &selectedSchema,
    bool twoLevel,
    bool schemaOnly);

} // namespace quesail::ui
