// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "table_design.hpp"
#include "background_tasks.hpp"
#include <optional>

namespace quesail {
bool hasOlapWorkbench(DatabaseKind);
QString olapName(const ConnectionProfile&,const CatalogNode&);
QString olapString(QString);
QString olapValue(const QVariant&,const QString& type);
TableDefinition readOlapTable(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&,bool details);
QStringList olapTableChanges(const ConnectionProfile&,const TableDefinition&,const TableDefinition&);
bool isOlapColumnChange(const ConnectionProfile&,const CatalogNode&,const QString&);
QString latestOlapColumnJob(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
void waitForOlapColumnChange(Database&,const ConnectionProfile&,const CatalogNode&,const QString& previousJob,
                            const QString& previousDefinition,const Cancellation&);
QString exportOlapDatabase(const ConnectionProfile&,const CatalogNode&,const QString& destination,const TaskContext&);
QString dorisTableSizesCatalogSql(const QString& database);
std::optional<qint64> parseDorisTableSizeBytes(const QString& humanSizeText);
struct ClickHouseNestedField {
    QString fullName;
    QString arrayType;
};
QVector<ClickHouseNestedField> expandClickHouseNestedColumn(const QString& columnName,
                                                            const QString& columnType);
QString formatClickHouseMapPreview(const QVector<QPair<QString, QString>>& entries, int maxEntries = 200);
bool isClickHouseExternalMetadataEngine(const QString& engineName);
struct ClickHouseFetchLimitResult {
    QString sql;
    bool limitApplied = false;
    QString skipReason;
};
ClickHouseFetchLimitResult applyClickHouseFetchLimit(const QString& sql, int fetchSize);
struct DorisIndexDefinition {
    QString name;
    QStringList columns;
    QString indexType;
    QString comment;
};
QVector<DorisIndexDefinition> parseDorisShowCreateTableIndexes(const QString& showCreateTableDdl);
QString ensureClickHouseCatalogSafeSettings(const QString& catalogSql);
QString buildClickHouseDictionariesCatalogSql(const QString& database = {});
QString buildClickHouseShowCreateDictionarySql(const QString& database, const QString& dictionaryName);
QString buildClickHouseReloadDictionarySql(const QString& database, const QString& dictionaryName);
QString extractClickHouseHttpErrorMessage(int httpStatusCode,
                                          const QString& responseBody,
                                          const QString& exceptionCodeHeader = {});

struct UnwrappedColumnType {
    QString baseType;
    bool nullable = false;
    bool lowCardinality = false;
};
UnwrappedColumnType unwrapOlapColumnType(const QString& rawType);

struct ClickHouseTypeInfo {
    QString baseType;
    bool isArray = false;
    bool isMap = false;
    bool isNullable = false;
    bool isSimpleAggregate = false;
    bool isBigInt256 = false;
    bool isJsonOrDynamic = false;
    QString aggregateFunction;
};

ClickHouseTypeInfo inspectClickHouseColumnType(const QString& rawType);
bool shouldSkipDefaultOrderByForPreview(DatabaseKind kind,
                                        qint64 estimatedRows = -1,
                                        bool userRequestedSort = false);
QString buildDorisAlterTableCommentSql(const QString& database,
                                       const QString& tableName,
                                       const QString& comment);
QString buildDorisCatalogTablesSql(const QString& catalogName, const QString& databaseName);
struct OlapMysqlCompatProfile {
    bool disableCompression = false;
    bool disablePreparedStatements = false;
    bool legacyHandshake = false;
    QString recommendedConnectNote;
};
OlapMysqlCompatProfile olapMysqlCompatProfile(DatabaseKind kind, const QString& serverVersion);
QString buildDorisUsersAndGrantsCatalogSql();
QString formatDorisExternalCatalogTableRef(const QString& catalogName,
                                           const QString& databaseName,
                                           const QString& tableName);
}
