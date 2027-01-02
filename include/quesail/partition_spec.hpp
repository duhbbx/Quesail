// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "catalog.hpp"
#include "database_types.hpp"
#include "table_design.hpp"

#include <QDate>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

class Database;

enum class TimePartitionGranularity {
    Daily,
    Monthly,
    Yearly
};

enum class PartitionOpKind {
    Add,
    BatchAddByTime,
    Drop,
    Truncate,
    Split,
    Merge,
    Reorganize,
    Coalesce,
    Attach,
    Detach,
    Exchange,
    Analyze,
    Rebuild,
    Optimize,
    MoveTablespace,
    Check,
    Repair,
    RemovePartitioning,
    Freeze,
    ModifyStorage
};

struct PartitionCapabilities {
    bool supportsPartitions = false;
    bool supportsSubpartitions = false;
    bool supportsDefaultPartition = false;
    bool supportsInterval = false;
    bool supportsStandalonePartitionObjects = false;
    bool usesChildTablePartitions = false;
    bool requiresPartitionKeyInUniqueIndexes = false;
    bool supportsUpdateGlobalIndexes = false;
    bool supportsDetachConcurrently = false;
    bool supportsPartitionComments = false;
    bool supportsMultiPartitionQuery = false;
    bool supportsBatchDrop = false;
    bool supportsSubpartitionQuery = false;
    bool isOlapPartitionEngine = false;
    bool usesPartitionIdFilter = false;
    bool usesKeyValueSpecFilter = false;
    QVector<PartitionStrategy> supportedStrategies;
    QVector<PartitionOpKind> supportedOps;
};

struct PartitionOpRequest {
    PartitionOpKind op = PartitionOpKind::Add;
    QString schema;
    QString tableName;
    QString partitionName;
    QStringList partitionNames;
    QString secondPartitionName;
    QString targetTableName;
    QString targetSchema;
    PartitionBoundKind boundKind = PartitionBoundKind::None;
    QString lowerBound;
    QString upperBound;
    QString listValues;
    int modulus = 0;
    int remainder = 0;
    int hashCount = 1;
    QString tablespace;
    QString comment;
    QString sqlServerFunctionName;
    QString sqlServerSchemeName;
    QString sqlServerFilegroup;
    QString serverVersion;
    QString storageTarget;
    bool isSubpartition = false;
    bool updateGlobalIndexes = true;
    bool detachConcurrently = false;
    bool withoutValidation = false;
    QString rawClause;
    QVector<TablePartitionItem> currentPartitions;
};

struct TimePartitionBatchSpec {
    QString prefix;
    QString dateFormat = QStringLiteral("YYYY-MM-DD");
    TimePartitionGranularity granularity = TimePartitionGranularity::Monthly;
    QDate startDate;
    int count = 12;
    bool includeCatchAll = false;
    QString tablespace;
};

PartitionCapabilities partitionCapabilitiesFor(DatabaseKind driver);
bool supportsRelationalTablePartitions(DatabaseKind driver);

QString partitionStrategyKey(PartitionStrategy strategy);
PartitionStrategy partitionStrategyFromKey(const QString& key);
QString partitionStrategyLabel(PartitionStrategy strategy);
QString partitionBoundKindKey(PartitionBoundKind kind);
PartitionBoundKind partitionBoundKindFromKey(const QString& key);
QString partitionOpLabel(PartitionOpKind op);
QString formatPartitionBoundDisplay(const TablePartitionItem& item);

QJsonObject partitionSpecToJson(const TablePartitionSpec& spec);
TablePartitionSpec partitionSpecFromJson(const QJsonObject& obj);

QVector<TablePartitionItem> generateTimePartitionItems(DatabaseKind driver, const TimePartitionBatchSpec& spec);
QStringList buildPartitionOpSql(DatabaseKind driver, const PartitionOpRequest& req, QString* errorOut = nullptr);
QStringList buildBatchPartitionOpSql(DatabaseKind driver, const PartitionOpRequest& req, QString* errorOut = nullptr);
QStringList buildSmartMySqlMergeSql(DatabaseKind driver, const PartitionOpRequest& req, QString* errorOut = nullptr);
QStringList buildSmartMySqlSplitSql(DatabaseKind driver, const PartitionOpRequest& req, QString* errorOut = nullptr);
QStringList buildSmartMySqlAddBeforeMaxValueSql(DatabaseKind driver,
                                                 const QString& schema,
                                                 const QString& tableName,
                                                 const TablePartitionItem& maxPart,
                                                 const QVector<TablePartitionItem>& newItems,
                                                 QString* errorOut = nullptr);
QStringList buildPgSplitOrMergeSql(DatabaseKind driver, const PartitionOpRequest& req, QString* errorOut = nullptr);
QString parseHivePartitionSpecToWhere(DatabaseKind driver, const QString& spec);
bool isClickHousePartitionEngine(DatabaseKind driver);
bool isDorisStarRocksPartitionEngine(DatabaseKind driver);
bool isHiveLakehousePartitionEngine(DatabaseKind driver);
bool populateOlapPartitionCapabilities(DatabaseKind driver, PartitionCapabilities& caps);
bool buildOlapPartitionOpSql(DatabaseKind driver, const PartitionOpRequest& req, QStringList& out, QString* errorOut);
bool readOlapOrExtendedPartitionSpec(Database& db,
                                     const ConnectionProfile& profile,
                                     const CatalogNode& tableNode,
                                     const Cancellation& cancel,
                                     TablePartitionSpec& out);

QString buildPartitionDataPreviewSql(DatabaseKind driver,
                                     const CatalogNode& tableNode,
                                     const QString& partitionName,
                                     const QString& partitionSchema = {},
                                     const QString& sqlServerPf = {},
                                     const QString& sqlServerKeyCol = {},
                                     int partitionNumber = 0,
                                     int limit = 200,
                                     bool isSubpartition = false,
                                     const QStringList& partitionNames = {});

void applyPartitionScopeToDataPage(const ConnectionProfile& profile,
                                   const CatalogNode& tableNode,
                                   const QString& partitionName,
                                   const QString& partitionSchema,
                                   const QString& sqlServerPf,
                                   const QString& sqlServerKeyCol,
                                   int partitionNumber,
                                   QString& fromClause,
                                   QStringList& predicates,
                                   bool isSubpartition = false,
                                   const QStringList& partitionNames = {});

TablePartitionSpec readTablePartitionSpec(Database& db,
                                          const ConnectionProfile& profile,
                                          const CatalogNode& tableNode,
                                          const Cancellation& cancel);

CatalogResult loadRelationalTablePartitions(Database& db,
                                            const ConnectionProfile& profile,
                                            const CatalogNode& parent,
                                            const Cancellation& cancel);

CatalogResult loadSqlServerPartitionObjects(Database& db,
                                            const ConnectionProfile& profile,
                                            const CatalogNode& parent,
                                            const Cancellation& cancel);

bool tryLoadPartitionCatalogNode(Database& db,
                                 const ConnectionProfile& profile,
                                 const CatalogNode& node,
                                 const Cancellation& cancel,
                                 CatalogResult& out);

} // namespace quesail
