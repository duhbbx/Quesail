#pragma once
#include <QJsonObject>
#include <QStringList>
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
}
