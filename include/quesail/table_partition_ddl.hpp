// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "partition_spec.hpp"
#include "table_design.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

enum class PartitionValidationSeverity {
    Info,
    Warning,
    Error
};

struct PartitionValidationIssue {
    PartitionValidationSeverity severity = PartitionValidationSeverity::Warning;
    QString message;
    QStringList missingPartitionKeyColumns;
};

QStringList extractPartitionKeyColumns(DatabaseKind driver, const TablePartitionSpec& spec);

QVector<PartitionValidationIssue> validateTablePartitionDesign(DatabaseKind driver,
                                                               const TableDefinition& draft);

QString buildCreateTablePartitionClause(const ConnectionProfile& p,
                                        const TableDefinition& after);

QStringList buildPreCreateTablePartitionSql(const ConnectionProfile& p,
                                            const TableDefinition& after);

QStringList buildPostCreateTablePartitionSql(const ConnectionProfile& p,
                                             const TableDefinition& after);

QStringList buildAlterTablePartitionSql(const ConnectionProfile& p,
                                        const TableDefinition& before,
                                        const TableDefinition& after);

} // namespace quesail
