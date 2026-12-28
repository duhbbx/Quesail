// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/migration_engine.hpp"
#include "quesail/migration_ir.hpp"
#include "quesail/table_design.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct PartitionSpecIR {
    bool parsed = false;
    DatabaseKind sourceKind = DatabaseKind::Unknown;
    TablePartitionSpec spec;
    QString rawClause;
};

struct PartitionMigrationDecision {
    PartitionSpecIR ir;
    PartitionMigrationPolicy appliedPolicy = PartitionMigrationPolicy::PreserveEquivalent;
    ConversionDisposition disposition = ConversionDisposition::Equivalent;
    DdlConversionStatus conversionStatus = DdlConversionStatus::AutoSuccess;
    TablePartitionSpec targetSpec;
    QStringList preTableSqls;
    QString createTablePartitionClause;
    QStringList postTableSqls;
    QStringList missingPrimaryKeyColumns;
    QStringList alignedPrimaryKeyColumns;
    bool downgradedToPlainTable = false;
    QString summary;
    QStringList notes;
};

struct PartitionedReadSplit {
    QString partitionName;
    QString selectSql;
};

PartitionSpecIR parseTablePartitionToIr(const TableDefinition &table, DatabaseKind sourceKind);

PartitionSpecIR parsePartitionDdlToIr(const QString &createTableDdl, DatabaseKind sourceKind);

PartitionMigrationDecision evaluatePartitionMigration(
    const PartitionSpecIR &ir,
    DatabaseKind sourceKind,
    DatabaseKind targetKind,
    const QString &targetSchema,
    const QString &targetTable,
    const QVector<TableColumn> &targetColumns,
    PartitionMigrationPolicy policy = PartitionMigrationPolicy::PreserveEquivalent);

QVector<PartitionedReadSplit> planPartitionedReadSplits(
    DatabaseKind sourceKind,
    const QString &qualifiedTable,
    const QString &selectColumnsExpr,
    const TablePartitionSpec &spec,
    int maxSplits = 16);

void populateSplitTablePartitionDdl(const ConnectionProfile &target,
                                    const TableDefinition &workDef,
                                    TableSplitDdl &split);

} // namespace quesail
