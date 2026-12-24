// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/database_types.hpp"
#include "quesail/types.hpp"

#include <QJsonArray>
#include <QJsonObject>
#include <QPair>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Engine & Validation Helpers
// ---------------------------------------------------------------------------

enum class VectorDbaEngine {
    Milvus,
    Qdrant
};

VectorDbaEngine milvusDbaEngineForKind(DatabaseKind kind);
QString milvusDbaEngineLabel(VectorDbaEngine engine);

QString milvusDbaValidateName(const QString &name, const QString &fieldLabel);
QString milvusDbaValidateDatabaseName(const QString &dbName);
QString milvusDbaValidateCollectionName(const QString &collectionName);
QString milvusDbaValidatePartitionName(const QString &partitionName);
QString milvusDbaValidateIndexName(const QString &indexName);

QString milvusDbaConfirmationTarget(const QString &dbName,
                                    const QString &collectionName = {},
                                    const QString &partitionName = {},
                                    const QString &indexName = {});

QVector<double> milvusDbaParseVector(const QString &text, int expectedDim = 0);
QStringList milvusDbaParseCsvNames(const QString &text);
QStringList supportedMilvusIndexTypes();
QStringList supportedMilvusScalarFieldTypes();
QStringList supportedMilvusMetricTypes();
QString defaultMilvusIndexParamsJson(const QString &indexType);

// ---------------------------------------------------------------------------
// Options & Parsed Models
// ---------------------------------------------------------------------------

struct MilvusCollectionCreateOptions {
    QString dbName = QStringLiteral("default");
    QString collectionName;
    int dimension = 128;
    QString idType = QStringLiteral("Int64");
    bool autoId = true;
    QString primaryFieldName = QStringLiteral("id");
    QString vectorFieldName = QStringLiteral("vector");
    QString metricType = QStringLiteral("COSINE");
    QString description;
};

struct MilvusAddFieldOptions {
    QString dbName = QStringLiteral("default");
    QString collectionName;
    QString fieldName;
    QString dataType = QStringLiteral("VarChar");
    int maxLength = 256;
    QString description;
    QString defaultValueJson;
};

struct MilvusSearchOptions {
    QString dbName = QStringLiteral("default");
    QString collectionName;
    QString vectorText;
    QString annsField;
    QString filter;
    QStringList outputFields;
    QStringList partitionNames;
    int limit = 10;
    int offset = 0;
    QString consistencyLevel;
    QString searchParamsJson;
};

struct MilvusQueryOptions {
    QString dbName = QStringLiteral("default");
    QString collectionName;
    QString filter;
    QStringList outputFields;
    QStringList partitionNames;
    int limit = 100;
    int offset = 0;
    QString consistencyLevel;
};

struct MilvusEntityWriteOptions {
    QString dbName = QStringLiteral("default");
    QString collectionName;
    QString partitionName;
    bool partialUpdate = false;
    QString confirm;
};

struct MilvusIndexOptions {
    QString dbName = QStringLiteral("default");
    QString collectionName;
    QString fieldName;
    QString indexName;
    QString indexType = QStringLiteral("HNSW");
    QString metricType = QStringLiteral("COSINE");
    QString paramsJson;
};

struct MilvusRbacGrantOptions {
    QString userName;
    QString roleName;
    QString dbName = QStringLiteral("default");
    QString collectionName = QStringLiteral("*");
    QString privilege;
    bool revoke = false;
};

struct MilvusCollectionStats {
    qint64 rowCount = 0;
    bool hasRowCount = false;
    QVector<QPair<QString, QString>> properties;
};

struct MilvusLoadStateInfo {
    QString loadState;
    QString loadProgress;
    bool loaded = false;
    QString rawSummary;
};

struct MilvusFieldInfo {
    QString name;
    QString type;
    bool primaryKey = false;
};

struct MilvusIndexInfo {
    QString indexName;
    QString fieldName;
    QString indexType;
    QString metricType;
};

struct MilvusSearchHit {
    QString id;
    double distance = 0.0;
    bool hasDistance = false;
    QString fieldsJson;
};

struct MilvusJsonlParseResult {
    QJsonArray entities;
    QStringList errors;
    int skippedEmptyLines = 0;
};

struct QdrantCollectionTemplateOptions {
    QString collectionName;
    int vectorSize = 128;
    QString distance = QStringLiteral("Cosine");
    bool onDiskPayload = false;
};

struct QdrantSearchTemplateOptions {
    QString collectionName;
    QString vectorText;
    int limit = 10;
    QString filterJson;
    bool withPayload = true;
    bool withVector = false;
};

// ---------------------------------------------------------------------------
// 1. Database & Collection / Schema REST v2 Command Builders
// ---------------------------------------------------------------------------

QString buildMilvusListDatabasesCommand();
QString buildMilvusDatabasePropertiesCommand(const QString &dbName);
QString buildMilvusCreateDatabaseCommand(const QString &dbName, const QJsonObject &properties = {});
QString buildMilvusAlterDatabaseCommand(const QString &dbName, const QJsonObject &properties);
QString buildMilvusDropDatabaseCommand(const QString &dbName, const QString &confirm = {});

QString buildMilvusListCollectionsCommand(const QString &dbName = QStringLiteral("default"));
QString buildMilvusDescribeCollectionCommand(const QString &dbName, const QString &collectionName);
QString buildMilvusListFieldsCommand(const QString &dbName, const QString &collectionName);
QString buildMilvusCreateCollectionCommand(const MilvusCollectionCreateOptions &options);
QString buildMilvusAddFieldCommand(const MilvusAddFieldOptions &options);
QString buildMilvusAlterFieldCommand(const QString &dbName,
                                     const QString &collectionName,
                                     const QString &fieldName,
                                     const QJsonObject &fieldParams);
QString buildMilvusAlterCollectionCommand(const QString &dbName,
                                          const QString &collectionName,
                                          const QJsonObject &properties);
QString buildMilvusRenameCollectionCommand(const QString &dbName,
                                           const QString &collectionName,
                                           const QString &newCollectionName,
                                           const QString &newDbName = {},
                                           const QString &confirm = {});
QString buildMilvusDropCollectionCommand(const QString &dbName,
                                         const QString &collectionName,
                                         const QString &confirm = {});

// ---------------------------------------------------------------------------
// 2. Load/Release, Stats & Partition REST v2 Command Builders
// ---------------------------------------------------------------------------

QString buildMilvusCollectionStatsCommand(const QString &dbName, const QString &collectionName);
QString buildMilvusLoadStateCommand(const QString &dbName,
                                    const QString &collectionName,
                                    const QStringList &partitionNames = {});
QString buildMilvusLoadCollectionCommand(const QString &dbName, const QString &collectionName);
QString buildMilvusReleaseCollectionCommand(const QString &dbName,
                                            const QString &collectionName,
                                            const QString &confirm = {});

QString buildMilvusListPartitionsCommand(const QString &dbName, const QString &collectionName);
QString buildMilvusPartitionStatsCommand(const QString &dbName,
                                         const QString &collectionName,
                                         const QString &partitionName);
QString buildMilvusCreatePartitionCommand(const QString &dbName,
                                          const QString &collectionName,
                                          const QString &partitionName);
QString buildMilvusDropPartitionCommand(const QString &dbName,
                                        const QString &collectionName,
                                        const QString &partitionName,
                                        const QString &confirm = {});

// ---------------------------------------------------------------------------
// 3. Index REST v2 Command Builders
// ---------------------------------------------------------------------------

QString buildMilvusListIndexesCommand(const QString &dbName, const QString &collectionName);
QString buildMilvusDescribeIndexCommand(const QString &dbName,
                                        const QString &collectionName,
                                        const QString &indexName);
QString buildMilvusCreateIndexCommand(const MilvusIndexOptions &options);
QString buildMilvusAlterIndexCommand(const QString &dbName,
                                     const QString &collectionName,
                                     const QString &indexName,
                                     const QJsonObject &properties);
QString buildMilvusDropIndexCommand(const QString &dbName,
                                    const QString &collectionName,
                                    const QString &indexName,
                                    const QString &confirm = {});

// ---------------------------------------------------------------------------
// 4. Vector Search, Entity CRUD & JSONL Import/Export
// ---------------------------------------------------------------------------

QString buildMilvusSearchCommand(const MilvusSearchOptions &options);
QString buildMilvusQueryCommand(const MilvusQueryOptions &options);
QString buildMilvusGetCommand(const QString &dbName,
                              const QString &collectionName,
                              const QStringList &ids,
                              const QStringList &outputFields = {},
                              const QStringList &partitionNames = {},
                              const QString &consistencyLevel = {});
QString buildMilvusInsertCommand(const MilvusEntityWriteOptions &options, const QJsonArray &entities);
QString buildMilvusUpsertCommand(const MilvusEntityWriteOptions &options, const QJsonArray &entities);
QString buildMilvusDeleteCommand(const QString &dbName,
                                 const QString &collectionName,
                                 const QString &filter,
                                 const QString &partitionName = {},
                                 const QString &confirm = {});

MilvusJsonlParseResult parseMilvusEntitiesJsonl(const QString &jsonlText, int maxEntities = 1000);
QString exportMilvusEntitiesJsonl(const QJsonArray &entities);
QString exportMilvusEntitiesJsonl(const QueryResult &result);

// ---------------------------------------------------------------------------
// 5. RBAC REST v2 Commands
// ---------------------------------------------------------------------------

QString buildMilvusListUsersCommand();
QString buildMilvusListRolesCommand();
QString buildMilvusGrantRoleCommand(const QString &userName, const QString &roleName);
QString buildMilvusGrantPrivilegeCommand(const QString &roleName,
                                         const QString &dbName,
                                         const QString &collectionName,
                                         const QString &privilege);

// ---------------------------------------------------------------------------
// 6. QueryResult Parsers
// ---------------------------------------------------------------------------

QStringList parseMilvusNameList(const QueryResult &result);
QVector<QPair<QString, QString>> parseMilvusKeyValueProperties(const QueryResult &result);
MilvusCollectionStats parseMilvusCollectionStats(const QueryResult &result);
MilvusLoadStateInfo parseMilvusLoadState(const QueryResult &result);
QVector<MilvusFieldInfo> parseMilvusFields(const QueryResult &result);
QVector<MilvusIndexInfo> parseMilvusIndexes(const QueryResult &result);
QVector<MilvusSearchHit> parseMilvusSearchHits(const QueryResult &result);

// ---------------------------------------------------------------------------
// 7. PyMilvus / REST Maintenance Script Builders
// ---------------------------------------------------------------------------

QString buildMilvusFlushScript(const QString &dbName,
                               const QString &collectionName,
                               const QString &uri = QStringLiteral("http://localhost:19530"));
QString buildMilvusCompactionScript(const QString &dbName,
                                    const QString &collectionName,
                                    bool waitForComplete = true,
                                    const QString &uri = QStringLiteral("http://localhost:19530"));
QString buildMilvusAliasSwitchScript(const QString &dbName,
                                     const QString &aliasName,
                                     const QString &targetCollection,
                                     const QString &uri = QStringLiteral("http://localhost:19530"));
QString buildMilvusRbacScript(const MilvusRbacGrantOptions &options,
                              const QString &uri = QStringLiteral("http://localhost:19530"));

// ---------------------------------------------------------------------------
// 8. Qdrant JSON Template Builders
// ---------------------------------------------------------------------------

QString buildQdrantListCollectionsCommand();
QString buildQdrantCreateCollectionCommand(const QdrantCollectionTemplateOptions &options);
QString buildQdrantSearchCommand(const QdrantSearchTemplateOptions &options);
QString buildQdrantSnapshotTemplate(const QString &collectionName,
                                    const QString &host = QStringLiteral("http://localhost:6333"));

// ---------------------------------------------------------------------------
// 9. Bounded Live Command Execution
// ---------------------------------------------------------------------------

QueryResult milvusDbaExecuteCommand(
    const ConnectionProfile &profile,
    const QString &commandJson,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

} // namespace quesail
