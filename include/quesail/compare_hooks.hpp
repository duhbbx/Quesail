// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/data_compare.hpp"
#include "quesail/schema_compare.hpp"

namespace quesail {

struct CompareRuntimeHooks {
    using CompareSchemasFn = SchemaCompareResult (*)(
        const ConnectionProfile &,
        const QString &,
        const ConnectionProfile &,
        const QString &,
        const SchemaCompareOptions &,
        const Cancellation &);
    using GenerateSchemaSyncSqlFn = QStringList (*)(
        const ConnectionProfile &,
        const SchemaCompareResult &,
        const QStringList &,
        bool);
    using CompareTableDataFn = DataCompareResult (*)(
        const ConnectionProfile &,
        const CatalogNode &,
        const ConnectionProfile &,
        const CatalogNode &,
        const DataCompareOptions &,
        const Cancellation &);
    using GenerateDataSyncSqlFn = QStringList (*)(
        const ConnectionProfile &,
        const CatalogNode &,
        const DataCompareResult &,
        const QVector<int> &,
        bool);

    CompareSchemasFn compareSchemas = nullptr;
    GenerateSchemaSyncSqlFn generateSchemaSyncSql = nullptr;
    CompareTableDataFn compareTableData = nullptr;
    GenerateDataSyncSqlFn generateDataSyncSql = nullptr;
};

void registerCompareRuntimeHooks(const CompareRuntimeHooks &hooks);
CompareRuntimeHooks compareRuntimeHooks();

} // namespace quesail
