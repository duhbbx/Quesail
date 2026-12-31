// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "catalog.hpp"
#include "database_types.hpp"
#include "table_design.hpp"
#include "types.hpp"

#include <QHash>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>
#include <functional>

namespace quesail {

enum class DataTransferMode { SchemaAndData, SchemaOnly, DataOnly };
enum class DataTransferConflict { Fail, DropAndRecreate, Truncate, Append };

struct ColumnTypeMapping {
    QString columnName;
    QString targetColumnName;
    QString sourceType;
    QString targetType;
    bool nullable = true;
    int primaryKey = 0;

    QString effectiveTargetColumnName() const {
        const QString trimmed = targetColumnName.trimmed();
        return trimmed.isEmpty() ? columnName : trimmed;
    }
};

struct DataTransferTablePlan {
    CatalogNode sourceTable;
    CatalogNode targetTable;
    TableDefinition targetDefinition;
    QVector<ColumnTypeMapping> columnMappings;
    QString createTableDdl;
    QStringList foreignKeyTargets;
    bool selected = true;
};

struct DataTransferPlan {
    QString sourceSchema, targetSchema;
    DataTransferMode mode = DataTransferMode::SchemaAndData;
    DataTransferConflict conflict = DataTransferConflict::Fail;
    QVector<DataTransferTablePlan> tables;
    QStringList warnings;
    bool cancelled = false;
};

struct DataTransferTableReport {
    QString tableName;
    qint64 sourceRows = 0;
    qint64 transferredRows = 0;
    qint64 targetRows = 0;
    bool schemaApplied = false;
    bool verified = false;
    QString error;
};

struct DataTransferReport {
    QVector<DataTransferTableReport> tables;
    qint64 totalTransferredRows = 0;
    bool cancelled = false;
    QString error;
};

struct DataTransferMigrationHooks {
    void (*reconcileColumnTypeAndDefault)(TableColumn &col,
                                          DatabaseKind sourceKind,
                                          DatabaseKind targetKind,
                                          const QString &columnLabel,
                                          QStringList &warnings) = nullptr;
    void (*evaluateAndRewriteIndex)(TableObject &obj,
                                    DatabaseKind sourceKind,
                                    DatabaseKind targetKind,
                                    const QVector<TableColumn> &targetColumns,
                                    const QString &tableName,
                                    QStringList &warnings) = nullptr;
    bool (*rewriteRenamedIndexKeys)(TableObject &tobj,
                                    DatabaseKind targetKind,
                                    const QHash<QString, QString> &renamedIndexColumns) = nullptr;
};

void registerDataTransferMigrationHooks(const DataTransferMigrationHooks &hooks);
DataTransferMigrationHooks dataTransferMigrationHooks();

/** Maps a SQL column type string from sourceKind to an equivalent targetKind type. */
QString mapColumnTypeBetweenDialects(const QString &sourceType, DatabaseKind sourceKind, DatabaseKind targetKind);

/** Inspects source tables, maps column types to target dialect, sorts by FK dependencies, and builds a transfer plan. */
DataTransferPlan planDataTransfer(const ConnectionProfile &source, const QString &sourceSchema,
                                  const ConnectionProfile &target, const QString &targetSchema,
                                  const QStringList &tableFilter = {},
                                  DataTransferMode mode = DataTransferMode::SchemaAndData,
                                  DataTransferConflict conflict = DataTransferConflict::Fail,
                                  const Cancellation &cancel = cancellation());

/** Executes schema preparation, batched transactional data copy, and per-table row count verification. */
DataTransferReport runDataTransfer(const ConnectionProfile &source, const ConnectionProfile &target,
                                   const DataTransferPlan &plan, int batchSize = 500,
                                   const Cancellation &cancel = cancellation(),
                                   const std::function<void(int, int, const QString &)> &progress = {});

struct DatabaseCopyPlan {
    QString sourceProfileId;
    QString sourceDatabase;
    QString sourceSchema;
    QString targetProfileId;
    QString targetDatabase;
    QString targetSchema;
    bool includeData = true;
    bool includeSchema = true;
    QString error;
};

DatabaseCopyPlan validateDatabaseCopyPlan(const DatabaseCopyPlan &plan);

} // namespace quesail

Q_DECLARE_METATYPE(quesail::DataTransferMode)
Q_DECLARE_METATYPE(quesail::DataTransferConflict)
Q_DECLARE_METATYPE(quesail::ColumnTypeMapping)
Q_DECLARE_METATYPE(quesail::DataTransferTablePlan)
Q_DECLARE_METATYPE(quesail::DataTransferPlan)
Q_DECLARE_METATYPE(quesail::DataTransferTableReport)
Q_DECLARE_METATYPE(quesail::DataTransferReport)
