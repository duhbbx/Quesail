// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/background_tasks.hpp"
#include "quesail/database_clone.hpp"
#include "quesail/namespace_rename.hpp"
#include "quesail/table_actions.hpp"
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <optional>

namespace quesail::ui {

inline constexpr int kTaskOriginSnapshotVersion = 1;
inline constexpr int kMaxTaskOriginPayloadBytes = 64 * 1024;
inline constexpr int kMaxTaskOriginFileEntries = 64;

inline constexpr const char *kOriginSqlFile = "sql_file";
inline constexpr const char *kOriginTableTask = "table_task";
inline constexpr const char *kOriginImportWizard = "import_wizard";
inline constexpr const char *kOriginDataGenerator = "data_generator";
inline constexpr const char *kOriginDataTransfer = "data_transfer";
inline constexpr const char *kOriginSchemaCompare = "schema_compare";
inline constexpr const char *kOriginDataCompare = "data_compare";
inline constexpr const char *kOriginDatabaseClone = "database_clone";
inline constexpr const char *kOriginNamespaceRename = "namespace_rename";

QString serializeOriginPayload(const QJsonObject &obj);
std::optional<QJsonObject> parseOriginPayload(const QString &json);

struct SqlFileTaskSnapshot {
    QString profileId;
    QString database;
    QString schema;
    QStringList files;
    int encoding = -1; // -1 = auto detect
    bool transaction = false;
    bool continueOnError = false;
    bool expandReferences = false;
    bool disableForeignKeys = false;
    bool autoClose = false;
};
QJsonObject sqlFileSnapshotToJson(const SqlFileTaskSnapshot &snapshot);
std::optional<SqlFileTaskSnapshot> sqlFileSnapshotFromJson(const QJsonObject &obj);

struct TableTaskSnapshot {
    QString profileId;
    quesail::CatalogNode node;
    int action = int(quesail::TableAction::CountRows);
    QString targetName;
    QString path;
    QString option;
    QString grantee;
    QString granteeHost = QStringLiteral("%");
    QString dimension;
    QStringList privileges;
    QJsonObject generationRules;
    int generationSizeMode = int(quesail::GenerationSizeMode::Rows);
    QString generationSize;
    qint64 generationSeed = 1;
    bool revoke = false;
    bool withData = true;
    bool cascade = false;
    int maxRows = 100000;

    quesail::TableTask toTableTask() const;
};
QJsonObject tableTaskSnapshotToJson(const QString &profileId, const quesail::TableTask &task);
std::optional<TableTaskSnapshot> tableTaskSnapshotFromJson(const QJsonObject &obj);

struct ImportWizardSnapshot {
    QString profileId;
    quesail::CatalogNode tableNode;
    QStringList files;
    int sheetIndex = 0;
    QString delimiterKey = QStringLiteral("auto");
    bool firstRowHeader = true;
    bool emptyAsNull = true;
    bool commaDecimal = false;
    bool useTransaction = true;
    bool stopOnError = false;
    int conflictMode = 0;
};
QJsonObject importWizardSnapshotToJson(const ImportWizardSnapshot &snapshot);
std::optional<ImportWizardSnapshot> importWizardSnapshotFromJson(const QJsonObject &obj);

struct DataGeneratorSnapshot {
    QString profileId;
    QJsonObject state;
};
QJsonObject dataGeneratorSnapshotToJson(const DataGeneratorSnapshot &snapshot);
std::optional<DataGeneratorSnapshot> dataGeneratorSnapshotFromJson(const QJsonObject &obj);

struct DataTransferSnapshot {
    QString migrationTaskId;
    QString sourceProfileId;
    QString targetProfileId;
    QString sourceDatabase;
    QString targetDatabase;
    QString sourceSchema;
    QString targetSchema;
    int pageIndex = 0;
};
QJsonObject dataTransferSnapshotToJson(const DataTransferSnapshot &snapshot);
std::optional<DataTransferSnapshot> dataTransferSnapshotFromJson(const QJsonObject &obj);

struct SchemaCompareSnapshot {
    QString sourceProfileId;
    QString sourceDatabase;
    QString sourceSchema;
    QString targetProfileId;
    QString targetDatabase;
    QString targetSchema;
    bool ignoreComments = false;
    bool ignoreTableOptions = false;
    bool caseInsensitive = false;
    bool detectRenames = false;
};
QJsonObject schemaCompareSnapshotToJson(const SchemaCompareSnapshot &snapshot);
std::optional<SchemaCompareSnapshot> schemaCompareSnapshotFromJson(const QJsonObject &obj);

struct DataCompareSnapshot {
    QString sourceProfileId;
    QString sourceDatabase;
    QString sourceSchema;
    QString sourceTable;
    QString targetProfileId;
    QString targetDatabase;
    QString targetSchema;
    QString targetTable;
    QString keyColumns;
    bool caseInsensitive = false;
    bool nullEqualsEmpty = false;
    bool trimStrings = false;
    bool wholeScope = false;
    QString tableFilter;
    int maxRowsPerTable = 10000;
    bool skipNoPk = true;
};
QJsonObject dataCompareSnapshotToJson(const DataCompareSnapshot &snapshot);
std::optional<DataCompareSnapshot> dataCompareSnapshotFromJson(const QJsonObject &obj);

struct DatabaseCloneTaskSnapshot {
    QString sourceProfileId;
    QString sourceProfileName;
    QString targetProfileId;
    QString targetProfileName;
    QString sourceDatabase;
    QString sourceSchema;
    QString targetDatabase;
    QString targetSchema;
    bool isSchemaScope = false;
    int mode = int(quesail::DatabaseCloneMode::SchemaAndData);
    int conflictPolicy = int(quesail::DatabaseCloneConflictPolicy::Abort);
    quesail::DatabaseCloneScope scope;
    quesail::DatabaseCloneOptions options;
    QString strategyLabel;
    bool hasReport = false;
    quesail::DatabaseCloneReport report;
};
QJsonObject databaseCloneSnapshotToJson(const DatabaseCloneTaskSnapshot &snapshot);
std::optional<DatabaseCloneTaskSnapshot> databaseCloneSnapshotFromJson(const QJsonObject &obj);

struct NamespaceRenameTaskSnapshot {
    QString profileId;
    QString profileName;
    int kind = int(quesail::NamespaceKind::Database);
    QString oldName;
    QString newName;
    int strategy = int(quesail::NamespaceRenameStrategy::Unsupported);
    bool terminateSessions = false;
    bool rewriteReferences = true;
    bool stripDefiner = true;
    bool migrateGrants = true;
    bool dropOldAfterVerify = false;
    bool updateProfileReference = true;
    bool hasReport = false;
    quesail::NamespaceRenameReport report;
};
QJsonObject namespaceRenameSnapshotToJson(const NamespaceRenameTaskSnapshot &snapshot);
std::optional<NamespaceRenameTaskSnapshot> namespaceRenameSnapshotFromJson(const QJsonObject &obj);

} // namespace quesail::ui
