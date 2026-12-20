// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include "quesail/database_types.hpp"
#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QStringList>
#include <QVector>
#include <optional>
namespace quesail {
struct CatalogNode;
struct QueryResult;
struct DocumentCommand {
    QString name, error;
    QJsonObject options;
    int position = 0;
};
enum class MongoJsonFormat {
    RelaxedIndented,
    RelaxedCompact,
    CanonicalIndented,
    ShellStyle,
    Ndjson
};
DocumentCommand parseDocumentCommand(const QString&);
bool isSystemMongoDatabase(const QString& name);
bool isMongoAccountCommand(const QString& command);
bool supportsDocumentDbCommand(const QString& command);
QString mongoDatabaseLookupCommand(const QString& name);
QStringList mongoCommandNames();
QStringList mongoCommandOptions(const QString& command);
CatalogNode mongoIndexNode(const CatalogNode& collection, const QJsonObject& definition);
QString mongoCatalogCommand(const QString& command, const QString& collection = {});
QString mongoCommandDraft(const QString& command, const QString& collection,
                          const QString& index = {}, const QJsonObject& indexOptions = {});
QString formatMongoResultJson(const QueryResult& result,
                              MongoJsonFormat format = MongoJsonFormat::RelaxedIndented,
                              int maxBytes = 4 * 1024 * 1024,
                              bool* truncated = nullptr);
QueryResult flattenMongoResultTable(const QueryResult& result, int maxColumns = 256);
bool isValidMongoCollectionName(const QString& name);
QJsonObject mongoListCollectionsCommand(bool nameOnly = true, bool excludeSystem = true);

struct MongoReplicaSetConfig {
    bool srv = false;
    bool tls = false;
    QStringList hosts;
    QString username;
    QString database;
    QString authSource;
    QString replicaSet;
    bool hadEmbeddedPassword = false;
    QString error;
};
MongoReplicaSetConfig parseMongoConnectionUri(const QString& uri);

struct MongoFormAuthOptions {
    QString authSource;
    QString authMechanism;
    QString replicaSet;
    bool directConnection = false;
    bool tls = false;
};
QString buildMongoAuthQueryString(const MongoFormAuthOptions& options);

struct MongoEditedCellValue {
    bool valid = false;
    bool isStructuredJson = false;
    QJsonValue value;
    QString error;
};
MongoEditedCellValue parseMongoEditedCellValue(const QString& rawText,
                                               bool expectStructured = false);

struct MongoTunnelRewriteResult {
    bool valid = false;
    QString rewrittenUri;
    bool forcedDirectConnection = false;
    QString warning;
};
MongoTunnelRewriteResult rewriteMongoUriForSshTunnel(const QString& rawUri,
                                                     const QString& localTunnelHost,
                                                     int localTunnelPort,
                                                     bool forceDirectConnection = true);

struct DocumentDbIamOptions {
    bool tlsEnabled = true;
    bool retryWrites = false;
    QString tlsCaFile;
    QString awsRegion;
    bool useSessionToken = false;
};
struct DocumentDbIamValidation {
    bool valid = false;
    QString queryString;
    QString error;
};
DocumentDbIamValidation buildDocumentDbIamQuery(const DocumentDbIamOptions& options);

std::optional<QString> decodeMongoBinaryUuidBase64(const QString& base64Data,
                                                   int binarySubtype = 4);
QString formatMongoExtendedJsonForDisplay(const QJsonValue& val,
                                          bool pretty = true,
                                          int maxOutputBytes = 262144);

QString chooseMongoCollectionCountStrategy(const QString& filterJson,
                                           qint64 estimatedDocs,
                                           bool legacyMongo3x = false);
QString normalizeMongoShellQueryToExtendedJson(const QString& shellExpr);

int computeBoundedMongoSchemaSampleSize(qint64 collectionDocs,
                                        int requestedSample = 100);
QString formatMongoDocumentAsInsertOneSql(const QString& collectionName,
                                          const QString& canonicalJsonDoc);
struct CliNoSqlUriLaunch {
    bool valid = false;
    DatabaseKind kind = DatabaseKind::Unknown;
    QString sanitizedDisplayUri;
    QString host;
    int port = 0;
    QString database;
};
CliNoSqlUriLaunch parseCliNoSqlConnectionUri(const QString& rawUri);
QJsonObject buildMongoInsertCommand(const QString& collection,
                                    const QJsonArray& documents,
                                    bool legacyMongo34Compat = false);
QJsonObject buildMongoArrayFieldUpdateDoc(const QString& fieldPath,
                                          const QJsonArray& newElements,
                                          const QString& mode = QStringLiteral("set"));
QString formatMongoDocumentAsInsertOneSnippet(const QString& collection,
                                              const QJsonObject& doc,
                                              bool includeId = false);
QJsonArray parseCsvToMongoDocuments(const QString& csvContent,
                                    bool inferScalarTypes = true);
QString formatMongoLegacyUuidBinarySubtype3(const QByteArray& raw16Bytes);
struct ParsedMongoConnectionUri {
    bool valid = false;
    bool srv = false;
    QStringList hosts;
    QString database;
    QString replicaSet;
    QString authSource;
    bool tls = false;
    QString error;
};
ParsedMongoConnectionUri parseDetailedMongoConnectionUri(const QString& uri);
struct MongoShellStatementInfo {
    bool recognized = false;
    QString collection;
    QString operation;
    bool mutates = false;
    bool usesLegacyCount = false;
    QString normalizedCommand;
};
MongoShellStatementInfo analyzeMongoShellStatement(const QString& script,
                                                   int serverMajorVersion = 5,
                                                   int serverMinorVersion = 0);
QVector<QJsonObject> projectMongoDocumentFieldsForExport(const QVector<QJsonObject>& docs,
                                                         const QStringList& selectedFields);
struct MongoVersionCompatProfile {
    bool legacyWireMode = false;
    bool supportsCountDocuments = true;
    bool supportsTransactions = true;
    int maxWireVersion = 13;
};
MongoVersionCompatProfile mongoCompatibilityProfileForVersion(int majorVersion, int minorVersion);

struct MongoExplainSummary {
    bool valid = false;
    QString winningStage;
    QString indexName;
    QStringList stages;
    qint64 docsExamined = -1;
    qint64 keysExamined = -1;
    qint64 nReturned = -1;
    qint64 executionTimeMillis = -1;
    bool isCollectionScan = false;
    QString error;
};

QJsonObject mongoFindCommand(const QString& collection,
                             const QString& filterJson = {},
                             const QString& projectionJson = {},
                             const QString& sortJson = {},
                             int limit = 50,
                             int skip = 0,
                             QString* error = nullptr);
QJsonObject mongoAggregateCommand(const QString& collection,
                                  const QJsonArray& stagesArray,
                                  bool explain = false,
                                  int maxDocs = 500,
                                  QString* error = nullptr);
QJsonObject mongoCreateIndexCommand(const QString& collection,
                                    const QString& keysJson,
                                    const QString& name = {},
                                    bool unique = false,
                                    bool sparse = false,
                                    int ttlSeconds = -1,
                                    const QString& partialFilterJson = {},
                                    QString* error = nullptr);
QJsonObject mongoDropIndexCommand(const QString& collection,
                                  const QString& indexName,
                                  QString* error = nullptr);
QJsonObject mongoInsertDocumentCommand(const QString& collection,
                                       const QString& docJson,
                                       QString* error = nullptr);
QJsonObject mongoReplaceDocumentCommand(const QString& collection,
                                        const QJsonValue& idValue,
                                        const QString& docJson,
                                        QString* error = nullptr);
QJsonObject mongoDeleteDocumentCommand(const QString& collection,
                                       const QJsonValue& idValue,
                                       QString* error = nullptr);
QJsonObject mongoExplainCommand(const QString& innerCommandJson,
                                const QString& verbosity = QStringLiteral("executionStats"),
                                QString* error = nullptr);
QString serializeMongoCommandJson(const QJsonObject& command, bool indented = false);
MongoExplainSummary summarizeMongoExplainReply(const QString& replyJson);
}
