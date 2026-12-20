// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "table_design.hpp"
#include "background_tasks.hpp"
#include <QJsonObject>
#include <QJsonValue>

namespace quesail {
QString bigQueryIdentifier(QString);
QString bigQueryString(QString);
QString bigQueryDatasetName(const QString& project,const QString& dataset);
QString bigQueryRelationName(const ConnectionProfile&,const CatalogNode&);
QString bigQueryInfo(const ConnectionProfile&,const CatalogNode&,const QString& view);
struct MetadataSnapshot;
MetadataSnapshot collectBigQueryMetadata(Database&,const ConnectionProfile&,const QString&,const Cancellation&,
                                         bool fields,bool code,bool indexes);
QString exportBigQueryDataset(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);
QString bigQueryValueSql(const QVariant&,const QString& type);
QVector<TableObject> readBigQueryIndexes(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
QString bigQueryFieldType(const QJsonObject&);
bool bigQueryReadOnlySql(const QString&);
bool bigQueryTransactionScript(const QString&);
CatalogNode readBigQueryMetadata(Database&,const CatalogNode&,const Cancellation&);
TableDefinition readBigQueryTable(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&,bool details);
QStringList bigQueryTableChanges(const ConnectionProfile&,const TableDefinition&,const TableDefinition&);
bool bigQueryScalarColumn(const TableColumn&);
QString bigQueryDataValue(const TableColumn&);

struct BigQuerySavedQueryInspectOptions {
    QString projectId;
    QString region = QStringLiteral("region-us");
    QString dataset;
    bool scheduledOnly = true;
    int lookbackDays = 7;
    int limit = 200;
};
QString buildBigQueryScheduledJobsSql(const BigQuerySavedQueryInspectOptions& options);
QString buildBigQueryDatasetRoutinesSql(const QString& projectId, const QString& dataset);
QString buildBigQueryTableDetailsSql(const QString& projectId,
                                     const QString& dataset,
                                     const QString& tableName);
QString formatBigQueryNestedValuePreview(const QJsonValue& val,
                                         int maxDepth = 8,
                                         int maxChars = 4096);
QStringList bigQueryRequiredOAuthScopes(bool includesGoogleDriveExternalTables);
struct BigQuerySessionConfig {
    bool createSession = false;
    QString sessionId;
};
QJsonObject buildBigQuerySessionJobProperties(const BigQuerySessionConfig& config);
}
