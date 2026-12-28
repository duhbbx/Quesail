// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "catalog.hpp"
#include <QMetaType>
#include <QPair>
#include <QStringList>
#include <QVariant>
#include <QVector>

namespace quesail {

class Database;
struct TableDefinition;

struct DataCompareOptions {
    QStringList keyColumns; // If empty, auto-detect from primary key
    int maxRows = 50000;
    double floatEpsilon = 1e-9;
    bool trimStrings = false;
    bool nullEqualsEmpty = false;
    bool caseInsensitiveStrings = false;
};

enum class DataRowDiffKind {
    Identical,
    OnlyInSource,
    OnlyInTarget,
    Different
};

struct DataRowDiff {
    DataRowDiffKind kind = DataRowDiffKind::Identical;
    QVector<QVariant> keyValues;
    QVector<QVariant> sourceValues;
    QVector<QVariant> targetValues;
    QVector<int> changedColumns;
};

struct DataCompareResult {
    QStringList columns;
    QStringList keyColumns;
    QVector<DataRowDiff> diffs;
    QStringList warnings;
    int identicalCount = 0;
    int onlyInSourceCount = 0;
    int onlyInTargetCount = 0;
    int differentCount = 0;
    bool truncated = false;
    bool cancelled = false;
    bool missingPrimaryKey = false;
};

struct DataSyncApplyResult {
    int appliedStatements = 0;
    QString error;
    bool cancelled = false;
    bool rolledBack = false;
};

bool tableHasPrimaryKey(const TableDefinition &def);

DataCompareResult compareTableDataWithConnections(
    Database &srcDb, const ConnectionProfile &scopedSource, const CatalogNode &sourceTable,
    Database &dstDb, const ConnectionProfile &scopedTarget, const CatalogNode &targetTable,
    const DataCompareOptions &options = {},
    const Cancellation &cancel = cancellation(),
    TableDefinition *targetDefOut = nullptr,
    bool allowMissingPrimaryKeyResult = false,
    const TableDefinition *prefetchedSource = nullptr,
    const TableDefinition *prefetchedTarget = nullptr);

DataCompareResult compareTableData(const ConnectionProfile &source, const CatalogNode &sourceTable,
                                   const ConnectionProfile &target, const CatalogNode &targetTable,
                                   const DataCompareOptions &options = {},
                                   const Cancellation &cancel = cancellation());

QStringList generateDataSyncSql(const ConnectionProfile &target, const CatalogNode &targetTable,
                                const DataCompareResult &result,
                                const QVector<int> &selectedDiffIndexes,
                                bool reverseDirection = false);

DataSyncApplyResult applyDataSyncSql(const ConnectionProfile &target, const QStringList &statements,
                                     int batchSize = 200, const Cancellation &cancel = cancellation());

QString formatDataCompareReportMarkdown(const DataCompareResult &result,
                                        const QString &sourceLabel = {},
                                        const QString &targetLabel = {},
                                        int maxDiffRows = 200);

QString formatDataCompareBatchSql(DatabaseKind kind,
                                    const QStringList &statements,
                                    bool wrapInTransaction = true);

bool dataCompareValuesEqual(const QVariant &left,
                            const QVariant &right,
                            const DataCompareOptions &options);
QVector<QPair<int, int>> mapColumnsByNameForTableCopy(const QStringList &sourceColumns,
                                                      const QStringList &targetColumns);
QString buildCrossDialectDataCompareSelectSql(DatabaseKind kind,
                                              const QString &schema,
                                              const QString &tableName,
                                              const QStringList &keyColumns,
                                              const QStringList &compareColumns);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::DataCompareOptions)
Q_DECLARE_METATYPE(quesail::DataRowDiffKind)
Q_DECLARE_METATYPE(quesail::DataRowDiff)
Q_DECLARE_METATYPE(quesail::DataCompareResult)
Q_DECLARE_METATYPE(quesail::DataSyncApplyResult)
