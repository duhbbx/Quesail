// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "catalog.hpp"
#include "data_compare.hpp"
#include <QHash>
#include <QMetaType>
#include <QPair>
#include <QStringList>
#include <QVector>
#include <functional>

namespace quesail {

class Database;

enum class SchemaDataTableStatus {
    Identical,
    Different,
    OnlyInSource,
    OnlyInTarget,
    NoPrimaryKey,
    Truncated,
    Error,
    Skipped
};

struct SchemaDataTablePair {
    CatalogNode sourceTable;
    CatalogNode targetTable;
    QString displayName;
    QStringList customKeyColumns;
    bool enabled = true;
};

struct SchemaDataCompareOptions {
    DataCompareOptions tableOptions;
    int maxRowsPerTable = 10000;
    int maxTotalDiffRows = 100000;
    qint64 maxTotalBytes = 64 * 1024 * 1024;
    bool caseInsensitiveTableNames = true;
    bool skipTablesWithoutPrimaryKey = true;
    bool includeOnlyInSourceTables = true;
    bool includeOnlyInTargetTables = true;
    QStringList includedTables;
    QStringList excludedTables;
    QVector<QPair<QString, QString>> tableMappings;
};

struct SchemaDataTableResult {
    CatalogNode sourceTable;
    CatalogNode targetTable;
    QString tableName;
    SchemaDataTableStatus status = SchemaDataTableStatus::Identical;
    QString message;
    QStringList foreignKeyTargets;
    DataCompareResult detail;
    int sourceRowCount = 0;
    int targetRowCount = 0;
    qint64 elapsedMs = 0;
};

struct SchemaDataCompareProgress {
    int completedTables = 0;
    int totalTables = 0;
    QString currentTable;
    QString phase;
};

struct SchemaDataCompareResult {
    QVector<SchemaDataTableResult> tables;
    QStringList warnings;
    QStringList circularFkTables;
    int identicalTables = 0;
    int differentTables = 0;
    int onlyInSourceTables = 0;
    int onlyInTargetTables = 0;
    int skippedTables = 0;
    int errorTables = 0;
    int totalOnlyInSourceRows = 0;
    int totalOnlyInTargetRows = 0;
    int totalDifferentRows = 0;
    int totalIdenticalRows = 0;
    bool truncated = false;
    bool budgetExceeded = false;
    bool cancelled = false;
    qint64 elapsedMs = 0;
};

struct SchemaDataSyncSelection {
    int tableIndex = -1;
    QVector<int> diffIndexes; // Empty means all non-identical rows in the table.
};

struct SchemaDataSyncBundle {
    QStringList forwardStatements;
    QStringList rollbackStatements;
    QStringList preChangeBackupStatements;
    QStringList warnings;
    QString rollbackScript;
    QStringList tableOrder;
    int syncedTableCount = 0;
    int insertCount = 0;
    int updateCount = 0;
    int deleteCount = 0;
};

QVector<CatalogNode> collectScopeTables(Database &db,
                                        const ConnectionProfile &profile,
                                        const CatalogNode &scopeNode,
                                        const Cancellation &cancel = cancellation());

QVector<SchemaDataTablePair> pairSchemaTables(const QVector<CatalogNode> &sourceTables,
                                              const QVector<CatalogNode> &targetTables,
                                              const SchemaDataCompareOptions &options = {});

QStringList orderTablesByForeignKeys(const QStringList &tableNames,
                                     const QHash<QString, QStringList> &referencesMap,
                                     QStringList *cycleTablesOut = nullptr);

SchemaDataCompareResult compareSchemaData(
    const ConnectionProfile &source, const CatalogNode &sourceScope,
    const ConnectionProfile &target, const CatalogNode &targetScope,
    const SchemaDataCompareOptions &options = {},
    const std::function<void(const SchemaDataCompareProgress &)> &progress = {},
    const Cancellation &cancel = cancellation());

SchemaDataSyncBundle generateSchemaDataSyncBundle(const ConnectionProfile &target,
                                                    const SchemaDataCompareResult &result,
                                                    const QVector<SchemaDataSyncSelection> &selections);

QString formatSchemaDataCompareReportMarkdown(const SchemaDataCompareResult &result,
                                              const QString &sourceLabel,
                                              const QString &targetLabel,
                                              const SchemaDataSyncBundle *bundle = nullptr);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::SchemaDataTableStatus)
Q_DECLARE_METATYPE(quesail::SchemaDataTableResult)
Q_DECLARE_METATYPE(quesail::SchemaDataCompareResult)
Q_DECLARE_METATYPE(quesail::SchemaDataCompareProgress)
