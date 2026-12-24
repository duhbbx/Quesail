// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/cancellation.hpp"
#include "quesail/types.hpp"

#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

// ---------------------------------------------------------------------------
// Validation & Shell Helpers
// ---------------------------------------------------------------------------

QString dynamoDbaValidateTableName(const QString &tableName);
QString dynamoDbaValidateAttributeName(const QString &attrName);
QString dynamoDbaValidateKeyType(const QString &type);
QString dynamoDbaValidateRegion(const QString &region);
QString dynamoDbaShellQuoteArg(const QString &value);

// ---------------------------------------------------------------------------
// 1. Table Description & GSI / LSI Designer
// ---------------------------------------------------------------------------

struct DynamoDbaKeyAttr {
    QString name;
    QString type; // "S", "N", "B"
};

struct DynamoDbaIndexSpec {
    QString indexName;
    QString partitionKey;
    QString partitionType = QStringLiteral("S");
    QString sortKey;
    QString sortType = QStringLiteral("S");
    QString projectionType = QStringLiteral("ALL"); // "ALL", "KEYS_ONLY", "INCLUDE"
    QStringList nonKeyAttributes;
    bool isLocal = false;
    qint64 readCapacityUnits = 5;
    qint64 writeCapacityUnits = 5;
    QString status;
    qint64 itemCount = 0;
    qint64 sizeBytes = 0;
};

struct DynamoDbaCreateTableSpec {
    QString tableName;
    QString partitionKey;
    QString partitionType = QStringLiteral("S");
    QString sortKey;
    QString sortType = QStringLiteral("S");
    QString billingMode = QStringLiteral("PAY_PER_REQUEST"); // or "PROVISIONED"
    qint64 readCapacityUnits = 5;
    qint64 writeCapacityUnits = 5;
    bool deletionProtection = false;
    QVector<DynamoDbaIndexSpec> gsis;
    QVector<DynamoDbaIndexSpec> lsis;
};

struct DynamoDbaTableDescription {
    QString tableName;
    QString tableId;
    QString tableArn;
    QString status;
    QString billingMode;
    qint64 itemCount = 0;
    qint64 sizeBytes = 0;
    qint64 readCapacityUnits = 0;
    qint64 writeCapacityUnits = 0;
    bool deletionProtection = false;
    bool streamEnabled = false;
    QString streamViewType;
    QString latestStreamArn;
    QString creationDateTime;
    QVector<DynamoDbaKeyAttr> keySchema;
    QVector<DynamoDbaIndexSpec> gsis;
    QVector<DynamoDbaIndexSpec> lsis;
    bool valid = false;
};

QString dynamoDbaBuildListTablesCommand(int limit = 100, const QString &after = {});
QString dynamoDbaBuildDescribeTableCommand(const QString &tableName);
QString dynamoDbaBuildCreateTableCommand(const DynamoDbaCreateTableSpec &spec);
QString dynamoDbaBuildUpdateTableProtectionCommand(const QString &tableName,
                                                   const QString &tableId,
                                                   bool protectDeletion);
QString dynamoDbaBuildDeleteTableCommand(const QString &tableName,
                                         const QString &tableId,
                                         const QString &confirmTableName);

QString dynamoDbaBuildCreateTableAwsPayload(const DynamoDbaCreateTableSpec &spec);
QString dynamoDbaBuildCreateTableCli(const DynamoDbaCreateTableSpec &spec,
                                     const QString &region = {});

QStringList dynamoDbaParseTableList(const QueryResult &result);
DynamoDbaTableDescription dynamoDbaParseTableDescription(const QueryResult &result);
DynamoDbaTableDescription dynamoDbaParseTableDescriptionJson(const QString &jsonText);

// ---------------------------------------------------------------------------
// 2. Visual Query / Scan & PartiQL Builders
// ---------------------------------------------------------------------------

enum class DynamoDbaKeyOp {
    Eq,
    Lt,
    Le,
    Gt,
    Ge,
    Between,
    BeginsWith
};

struct DynamoDbaQuerySpec {
    QString tableName;
    QString indexName;
    QString partitionKey;
    QString partitionType = QStringLiteral("S");
    QString partitionValue;
    QString sortKey;
    QString sortType = QStringLiteral("S");
    DynamoDbaKeyOp sortOp = DynamoDbaKeyOp::Eq;
    QString sortValue;
    QString sortValueEnd;
    QString filterExpression;
    QString projectionExpression;
    QString extraNamesJson;
    QString extraValuesJson;
    bool consistentRead = false;
    bool scanIndexForward = true;
    int limit = 100;
    QString cursorJson;
};

struct DynamoDbaScanSpec {
    QString tableName;
    QString indexName;
    QString filterExpression;
    QString projectionExpression;
    QString extraNamesJson;
    QString extraValuesJson;
    bool consistentRead = false;
    int limit = 100;
    QString cursorJson;
};

QString dynamoDbaKeyOpName(DynamoDbaKeyOp op);
DynamoDbaKeyOp dynamoDbaKeyOpFromName(const QString &name);

QString dynamoDbaBuildQueryCommand(const DynamoDbaQuerySpec &spec);
QString dynamoDbaBuildScanCommand(const DynamoDbaScanSpec &spec);
QString dynamoDbaBuildQueryCli(const DynamoDbaQuerySpec &spec, const QString &region = {});
QString dynamoDbaBuildScanCli(const DynamoDbaScanSpec &spec, const QString &region = {});

QString dynamoDbaBuildPartiqlCommand(const QString &statement,
                                     int limit = 100,
                                     const QString &parametersJson = {},
                                     const QString &nextToken = {});
QString dynamoDbaBuildPartiqlTemplate(const QString &templateId,
                                      const QString &tableName,
                                      const QString &partitionKey = QStringLiteral("pk"),
                                      const QString &sortKey = {});

// ---------------------------------------------------------------------------
// 3. Item CRUD & JSONL Export / Import
// ---------------------------------------------------------------------------

struct DynamoDbaItemEntry {
    QString keyJson;
    QString documentJson;
    QString attributeJson;
};

struct DynamoDbaJsonlParseResult {
    QVector<QString> itemsJson;
    QStringList errors;
    int skippedEmpty = 0;
};

QString dynamoDbaBuildGetItemCommand(const QString &tableName, const QString &keyJson);
QString dynamoDbaBuildInsertItemCommand(const QString &tableName,
                                        const QString &tableId,
                                        const QString &itemJson);
QString dynamoDbaBuildUpdateItemCommand(const QString &tableName,
                                        const QString &tableId,
                                        const QString &keyJson,
                                        const QString &originalJson,
                                        const QString &itemJson);
QString dynamoDbaBuildDeleteItemCommand(const QString &tableName,
                                        const QString &tableId,
                                        const QString &keyJson,
                                        const QString &originalJson,
                                        const QString &confirmTableName);

QVector<DynamoDbaItemEntry> dynamoDbaParseItems(const QueryResult &result);
QString dynamoDbaExportItemsJsonl(const QVector<DynamoDbaItemEntry> &items,
                                  bool typedAttributes = true);
DynamoDbaJsonlParseResult dynamoDbaParseItemsJsonl(const QString &jsonlText,
                                                   int maxItems = 1000);

// ---------------------------------------------------------------------------
// 4. DBA: Billing Mode, Capacity Advisor & AWS CLI Generators
// ---------------------------------------------------------------------------

struct DynamoDbaBillingSwitchSpec {
    QString tableName;
    QString targetMode = QStringLiteral("PAY_PER_REQUEST"); // or "PROVISIONED"
    qint64 readCapacityUnits = 5;
    qint64 writeCapacityUnits = 5;
    QVector<DynamoDbaIndexSpec> gsiUpdates;
};

struct DynamoDbaCapacityInput {
    QString tableName;
    QString billingMode = QStringLiteral("PAY_PER_REQUEST");
    qint64 itemCount = 0;
    qint64 sizeBytes = 0;
    qint64 readCapacityUnits = 0;
    qint64 writeCapacityUnits = 0;
    int gsiCount = 0;
    int lsiCount = 0;
    double readThrottleCount = 0.0;
    double writeThrottleCount = 0.0;
    double peakReadUtilization = 0.0;
    double peakWriteUtilization = 0.0;
};

struct DynamoDbaAdvisorFinding {
    QString severity; // "info", "warning", "critical"
    QString title;
    QString detail;
    QString recommendation;
};

QString dynamoDbaBuildBillingModePayload(const DynamoDbaBillingSwitchSpec &spec);
QString dynamoDbaBuildBillingModeCli(const DynamoDbaBillingSwitchSpec &spec,
                                     const QString &region = {});

QVector<DynamoDbaAdvisorFinding> dynamoDbaAdviseCapacity(const DynamoDbaCapacityInput &input);

QString dynamoDbaBuildTtlCli(const QString &tableName,
                             const QString &attributeName,
                             bool enabled,
                             const QString &region = {});
QString dynamoDbaBuildStreamsCli(const QString &tableName,
                                 bool enabled,
                                 const QString &viewType = QStringLiteral("NEW_AND_OLD_IMAGES"),
                                 const QString &region = {});
QString dynamoDbaBuildPitrCli(const QString &tableName,
                              bool enabled,
                              const QString &region = {});
QString dynamoDbaBuildCreateBackupCli(const QString &tableName,
                                      const QString &backupName,
                                      const QString &region = {});
QString dynamoDbaBuildRestoreBackupCli(const QString &targetTableName,
                                       const QString &backupArn,
                                       const QString &region = {});
QString dynamoDbaBuildGlobalTableReplicaCli(const QString &tableName,
                                            const QString &replicaRegion,
                                            bool addReplica = true,
                                            const QString &region = {});
QStringList dynamoDbaGlobalTableTips();

// ---------------------------------------------------------------------------
// 5. Bounded Live Command Execution
// ---------------------------------------------------------------------------

QueryResult dynamoDbaExecuteCommand(
    const ConnectionProfile &profile,
    const QString &commandJson,
    const Cancellation &cancel = {},
    QueryLimits limits = QueryLimits{200, 4 * 1024 * 1024, 32768});

} // namespace quesail
