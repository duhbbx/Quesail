#include "agent_commands.hpp"
#include "quesail/database.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/redis_commands.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>

namespace quesail {
namespace {
AgentToolResult fail(const QString &code, const QString &message) { return {{}, code, message}; }

QJsonObject defineCommandTool(const QString &name, const QString &description, bool readOnly) {
    QJsonObject properties{
        {"connection", QJsonObject{{"type", "string"}, {"description", "Authorized command/service connection ID"}, {"maxLength", 256}}},
        {"database", QJsonObject{{"type", "string"}, {"description", "Optional target database, keyspace, namespace, vhost, or index"}, {"maxLength", 256}}},
        {"command", QJsonObject{{"type", QJsonArray{"string", "object"}},
                                {"description", "Native command string or JSON command object for the target driver"}}},
        {"limit", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 200}, {"default", 50}}}
    };
    return {
        {"name", name},
        {"description", description},
        {"annotations", QJsonObject{{"readOnlyHint", readOnly}, {"destructiveHint", !readOnly}, {"openWorldHint", true}}},
        {"inputSchema", QJsonObject{{"type", "object"}, {"properties", properties},
                                    {"required", QJsonArray{"connection", "command"}},
                                    {"additionalProperties", false}}}
    };
}

QString extractCommandString(const QJsonValue &value, int maxBytes) {
    QString text;
    if (value.isString()) {
        text = value.toString();
    } else if (value.isObject()) {
        text = QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
    } else {
        return {};
    }
    const auto trimmed = text.trimmed();
    if (trimmed.isEmpty() || trimmed.toUtf8().size() > maxBytes || trimmed.contains(QChar::Null))
        return {};
    return trimmed;
}

bool pipelineHasWriteStage(const QJsonArray &pipeline) {
    for (const auto &stage : pipeline) {
        const auto obj = stage.toObject();
        if (obj.contains("$out") || obj.contains("$merge"))
            return true;
    }
    return false;
}

QString firstWordUpper(const QString &text) {
    static const QRegularExpression wordRe(R"(^\s*([A-Za-z_][A-Za-z0-9_.-]*))");
    const auto match = wordRe.match(text);
    return match.hasMatch() ? match.captured(1).toUpper() : QString();
}

bool containsAnyKeyword(const QString &text, const QStringList &keywords) {
    const auto pattern = QStringLiteral("\\b(?:%1)\\b").arg(keywords.join('|'));
    const QRegularExpression re(pattern, QRegularExpression::CaseInsensitiveOption);
    return re.match(text).hasMatch();
}
} // namespace

bool isAgentCommandTool(const QString &name) {
    return name == "quesail_command_read" || name == "quesail_command_execute";
}

bool isAgentCommandWriteTool(const QString &name) {
    return name == "quesail_command_execute";
}

bool isReadOnlyAgentCommand(DatabaseKind kind, const QString &commandText) {
    const auto trimmed = commandText.trimmed();
    if (trimmed.isEmpty())
        return false;

    if (isRedisFamily(kind)) {
        const auto parsed = parseRedisCommand(trimmed);
        return parsed.error.isEmpty() && !parsed.arguments.isEmpty() && isRedisReadCommand(parsed.arguments);
    }

    if (isMongoFamily(kind)) {
        const auto parsed = parseDocumentCommand(trimmed);
        if (!parsed.error.isEmpty() || parsed.name.isEmpty())
            return false;
        if (parsed.name == "aggregate")
            return !pipelineHasWriteStage(parsed.options.value("pipeline").toArray());
        static const QSet<QString> readMongo{
            "find", "count", "distinct", "listCollections", "listIndexes", "collStats", "dbStats",
            "serverStatus", "ping", "buildInfo", "hostInfo", "listDatabases", "explain", "usersInfo", "rolesInfo"
        };
        return readMongo.contains(parsed.name);
    }

    if (isGraphDatabase(kind)) {
        if (containsAnyKeyword(trimmed, {"CREATE", "MERGE", "SET", "DELETE", "DETACH", "REMOVE", "DROP", "ALTER",
                                         "INSERT", "UPDATE", "UPSERT", "CLEAR", "REBUILD", "ADD", "GRANT", "REVOKE",
                                         "KILL", "FOREACH", "LOAD"}))
            return false;
        static const QRegularExpression dbmsWrite(R"(\bCALL\s+dbms\.security\b)", QRegularExpression::CaseInsensitiveOption);
        if (dbmsWrite.match(trimmed).hasMatch())
            return false;
        return containsAnyKeyword(trimmed, {"MATCH", "OPTIONAL", "RETURN", "SHOW", "CALL", "EXPLAIN", "PROFILE",
                                            "GO", "FETCH", "LOOKUP", "FIND", "SUBGRAPH", "GET", "DESCRIBE", "DESC", "YIELD"});
    }

    if (kind == DatabaseKind::InfluxDb || kind == DatabaseKind::InfluxDb3 || kind == DatabaseKind::VictoriaMetrics) {
        if (containsAnyKeyword(trimmed, {"INSERT", "DELETE", "DROP", "CREATE", "ALTER", "GRANT", "REVOKE", "KILL", "WRITE"}))
            return false;
        static const QRegularExpression fluxWrite(R"((?:\||^)\s*(?:experimental\.)?to\s*\()", QRegularExpression::CaseInsensitiveOption);
        if (fluxWrite.match(trimmed).hasMatch())
            return false;
        const auto json = QJsonDocument::fromJson(trimmed.toUtf8());
        if (json.isObject()) {
            const auto obj = json.object();
            const auto op = obj.value("operation").toString().toLower();
            const auto method = obj.value("method").toString().toUpper();
            if (!method.isEmpty() && method != "GET" && method != "HEAD" && op != "query" && op != "flux")
                return false;
            static const QSet<QString> badOps{"write", "delete", "create", "drop", "create_bucket", "delete_bucket"};
            return !badOps.contains(op);
        }
        return true;
    }

    const auto doc = QJsonDocument::fromJson(trimmed.toUtf8());
    if (doc.isObject()) {
        const auto obj = doc.object();
        const auto op = obj.value("operation").toString(obj.value("action").toString(obj.value("op").toString())).trimmed().toLower();
        const auto method = obj.value("method").toString().trimmed().toUpper();
        if (!method.isEmpty()) {
            if (method == "GET" || method == "HEAD")
                return true;
            if (method == "DELETE" || method == "PUT" || method == "PATCH")
                return false;
        }
        static const QSet<QString> readOps{
            "search", "msearch", "count", "get", "mget", "read", "list", "describe", "status", "info", "health",
            "ping", "stats", "nodes", "indices", "aliases", "mappings", "settings", "collections", "databases",
            "namespaces", "services", "configs", "history", "ls", "stat", "getacl", "acls", "roles", "users",
            "leases", "tables", "buckets", "measurements", "metrics", "labels", "series", "vhosts", "queues",
            "exchanges", "bindings", "streams", "consumers", "subscriptions", "topics", "partitions", "groups",
            "lag", "preview", "scan", "scroll", "query", "find", "distinct", "explain", "readdocument",
            "getdocument", "listdocuments", "listobjects", "inspect", "browse", "prefix", "keys", "range",
            "get_point", "get_points", "retrieve", "schema", "version", "clusters", "brokers", "instances",
            "environments", "properties", "snapshot", "peek", "limits", "versions", "soql"
        };
        if (!op.isEmpty())
            return readOps.contains(op);
        return false;
    }

    const auto head = firstWordUpper(trimmed);
    if (kind == DatabaseKind::ZooKeeper) {
        static const QSet<QString> zkRead{"LS", "LS2", "GET", "STAT", "GETACL", "STATUS", "RUOK", "MNTR", "SRVR", "CONF", "CONS", "ENVI"};
        return zkRead.contains(head);
    }
    if (kind == DatabaseKind::Kafka) {
        static const QSet<QString> kafkaRead{"STATUS", "TOPICS", "PARTITIONS", "GROUPS", "LAG", "PREVIEW", "DESCRIBE"};
        return kafkaRead.contains(head);
    }
    if (kind == DatabaseKind::Salesforce) {
        static const QSet<QString> sfRead{"SELECT", "FIND", "DESCRIBE", "LIMITS", "VERSIONS", "QUERY"};
        return sfRead.contains(head);
    }
    static const QSet<QString> genericRead{"SELECT", "SHOW", "DESCRIBE", "DESC", "EXPLAIN", "STATUS", "INFO", "PING", "GET", "LIST", "LS", "STAT"};
    return genericRead.contains(head) && !containsAnyKeyword(trimmed, {"INSERT", "UPDATE", "DELETE", "DROP", "CREATE", "ALTER", "TRUNCATE", "SET", "PUT", "PUBLISH"});
}

bool isHighRiskAgentCommand(DatabaseKind kind, const QString &commandText) {
    const auto trimmed = commandText.trimmed();
    if (trimmed.isEmpty())
        return false;

    if (isRedisFamily(kind)) {
        const auto parsed = parseRedisCommand(trimmed);
        if (!parsed.error.isEmpty() || parsed.arguments.isEmpty())
            return true;
        const auto cmd = QString::fromLatin1(parsed.arguments.front()).toUpper();
        static const QSet<QString> highRisk{
            "FLUSHDB", "FLUSHALL", "SHUTDOWN", "CONFIG", "SCRIPT", "EVAL", "EVALSHA", "EVAL_RO",
            "ACL", "SLAVEOF", "REPLICAOF", "DEBUG", "BGSAVE", "BGREWRITEAOF", "MIGRATE", "RESTORE",
            "MODULE", "SWAPDB", "CLUSTER", "FAILOVER"
        };
        return highRisk.contains(cmd);
    }

    if (isMongoFamily(kind)) {
        const auto parsed = parseDocumentCommand(trimmed);
        if (!parsed.error.isEmpty())
            return true;
        static const QSet<QString> highRisk{
            "drop", "dropDatabase", "create", "createIndexes", "dropIndexes", "collMod", "renameCollection",
            "createUser", "updateUser", "dropUser", "createRole", "dropRole", "grantRolesToUser",
            "revokeRolesFromUser", "grantRolesToRole", "revokeRolesFromRole", "grantPrivilegesToRole",
            "revokePrivilegesFromRole"
        };
        if (highRisk.contains(parsed.name))
            return true;
        if (parsed.name == "delete") {
            const auto deletes = parsed.options.value("deletes").toArray();
            for (const auto &entry : deletes)
                if (entry.toObject().value("q").toObject().isEmpty())
                    return true;
        }
        return false;
    }

    if (isGraphDatabase(kind)) {
        return containsAnyKeyword(trimmed, {"DROP", "CLEAR", "DETACH", "GRANT", "REVOKE", "REBUILD", "KILL"}) ||
               QRegularExpression(R"(\b(?:CREATE|ALTER|DROP)\s+(?:USER|SPACE|TAG|EDGE|INDEX|CONSTRAINT|DATABASE)\b)",
                                  QRegularExpression::CaseInsensitiveOption).match(trimmed).hasMatch();
    }

    const auto doc = QJsonDocument::fromJson(trimmed.toUtf8());
    if (doc.isObject()) {
        const auto obj = doc.object();
        const auto op = obj.value("operation").toString(obj.value("action").toString(obj.value("op").toString())).trimmed().toLower();
        const auto method = obj.value("method").toString().trimmed().toUpper();
        static const QSet<QString> highRiskOps{
            "drop", "flush", "clear", "purge", "reset", "truncate", "delete_index", "deleteindex", "drop_index",
            "delete_collection", "deletecollection", "drop_collection", "delete_table", "deletetable", "drop_table",
            "delete_database", "drop_database", "delete_bucket", "delete_vhost", "delete_queue", "purge_queue",
            "delete_exchange", "delete_topic", "delete_stream", "delete_namespace", "delete_user", "delete_role",
            "delete_acl", "create_index", "createindex", "create_collection", "createcollection", "create_table",
            "createtable", "create_database", "create_namespace", "create_user", "create_role", "grant", "revoke",
            "put_acl", "delete_prefix", "prefix_delete", "delete_all", "close_index", "reindex", "compact"
        };
        if (highRiskOps.contains(op) || op.startsWith("drop_") || op.startsWith("flush_") || op.startsWith("purge_"))
            return true;
        if (method == "DELETE" && !obj.contains("id") && !obj.contains("key") && !obj.contains("documentId"))
            return true;
        return false;
    }

    const auto head = firstWordUpper(trimmed);
    if (kind == DatabaseKind::ZooKeeper)
        return head == "RMR" || head == "DELETEALL" || head == "SETACL";
    if (kind == DatabaseKind::Kafka)
        return head == "DELETE_TOPIC" || head == "CREATE_TOPIC" || head == "ALTER_TOPIC";
    return containsAnyKeyword(trimmed, {"DROP", "TRUNCATE", "FLUSH", "PURGE", "RESET", "GRANT", "REVOKE", "ALTER", "CREATE"});
}

QJsonArray agentCommandTools() {
    return {
        defineCommandTool(
            "quesail_command_read",
            "Run a read-only native command or query on any command/service connection (Redis, MongoDB, Elasticsearch, OpenSearch, Solr, Meilisearch, Qdrant, Milvus, Weaviate, ChromaDB, Neo4j, NebulaGraph, InfluxDB, VictoriaMetrics, Kafka, RabbitMQ, RocketMQ, Pulsar, MQTT, NATS, Artemis, SQS, ServiceBus, Pub/Sub, etcd, ZooKeeper, Nacos, Consul, DynamoDB, CouchDB, Couchbase, Firestore, CosmosDB, RavenDB, HBase, Salesforce). Accepts string or JSON command.",
            true),
        defineCommandTool(
            "quesail_command_execute",
            "Execute a native command or mutation on any command/service connection. Data Write allows scoped/non-destructive mutations; Full Access allows all administrative, schema, index, topic, ACL, and destructive commands.",
            false)
    };
}

AgentToolResult runAgentCommandTool(const QString &workspace, const QString &name, const QJsonObject &arguments,
                                    const Cancellation &external, const ConnectionProfile *runtime, int timeoutSeconds) {
    const bool writing = isAgentCommandWriteTool(name);
    if (!isAgentCommandTool(name))
        return fail("UNKNOWN_TOOL", "Unknown command tool.");
    for (auto it = arguments.constBegin(); it != arguments.constEnd(); ++it) {
        if (!QStringList{"connection", "database", "command", "limit"}.contains(it.key()))
            return fail("INVALID_ARGUMENTS", "Unrecognized argument supplied to command tool.");
    }
    const auto id = arguments.value("connection").toString();
    if (id.isEmpty() || id.size() > 256 || id.contains(QChar::Null))
        return fail("INVALID_ARGUMENTS", "Choose a connection from quesail_connections.");
    const int limit = arguments.value("limit").toInt(50);
    if (limit < 1 || limit > 200)
        return fail("INVALID_ARGUMENTS", "Use a row limit between 1 and 200.");
    const auto commandText = extractCommandString(arguments.value("command"), writing ? 65536 : 32768);
    if (commandText.isEmpty())
        return fail("INVALID_ARGUMENTS", "Supply a non-empty command string or JSON object.");

    const auto policy = loadAgentPolicy(workspace);
    if (policy.isEmpty())
        return fail("ACCESS_DENIED", "Authorize the connection in Quesail.");
    const auto profiles = ProfileStore(workspace).load();
    const auto selected = std::find_if(profiles.cbegin(), profiles.cend(), [&id](const auto &p) { return p.id == id; });
    if (selected == profiles.cend() || agentPermission(policy, *selected) == AgentPermission::Disabled ||
        !agentIsCommandDriver(selected->driver))
        return fail("ACCESS_DENIED", "The workspace did not authorize this command/service connection.");

    auto database = arguments.value("database").toString(selected->database);
    if (isRedisFamily(selected->driver) && database.isEmpty())
        database = "0";
    const auto permission = agentDatabasePermission(policy, *selected, database);
    if (permission == AgentPermission::Disabled)
        return fail("DATABASE_OUT_OF_SCOPE", "Choose a database or namespace within the connection's MCP scope.");
    if (!agentAllowsRead(permission))
        return fail("QUERY_NOT_ALLOWED", "An explicit Read-Only or higher grant is required.");

    if (!writing) {
        if (!isReadOnlyAgentCommand(selected->driver, commandText))
            return fail("QUERY_NOT_ALLOWED", "Only read-only commands are permitted in quesail_command_read. Use quesail_command_execute for mutations.");
    } else {
        if (selected->readOnly || selected->ssh.environment == SshEnvironment::Production)
            return fail("WRITE_NOT_ALLOWED", "The active connection is read-only or protected by production mode.");
        if (permission < AgentPermission::DataWrite)
            return fail("WRITE_NOT_ALLOWED", "Data Write or Full Access permission is required to execute mutating commands.");
        if (permission == AgentPermission::DataWrite && isHighRiskAgentCommand(selected->driver, commandText))
            return fail("WRITE_NOT_ALLOWED", "Full Access permission is required for destructive or administrative commands.");
    }

    const bool runtimeReady = runtime && runtime->id == selected->id &&
        agentProfileIdentity(*runtime) == agentProfileIdentity(*selected);
    if (selected->ssh.enabled && !selected->ssh.jumpIds.isEmpty() && !runtimeReady)
        return fail("SSH_RUNTIME_REQUIRED", "Open the jump-host connection in Quesail's desktop Agent first.");
    const bool passwordlessDriver = selected->driver == DatabaseKind::RocketMq;
    if (!runtimeReady && !passwordlessDriver &&
        selected->credentialSource != CredentialSource::Passwordless &&
        (selected->credentialSource != CredentialSource::LocalEncrypted || !selected->savePassword))
        return fail("CREDENTIALS_REQUIRED", "Save connection credentials or configure explicit passwordless access in Quesail.");

    auto profile = runtimeReady ? *runtime : *selected;
    if (agentSupportsDatabaseScopes(profile.driver) && !database.isEmpty())
        profile.database = database;
    profile.advanced.initialSql.clear();
    profile.advanced.connectTimeout = qMin(5, timeoutSeconds);
    profile.advanced.readTimeout = timeoutSeconds;
    profile.advanced.writeTimeout = timeoutSeconds;
    if (!writing && agentSupportsDriverReadOnlyFlag(profile.driver))
        profile.readOnly = true;

    const auto cancel = external ? external : std::make_shared<std::atomic_bool>(false);
    try {
        auto db = connectDatabase(profile);
        const QueryLimits limits{limit, 256 * 1024, 8192};
        const auto result = db->execute(commandText, limits, cancel);
        if (result.cancelled || cancel->load())
            return fail(writing ? QStringLiteral("WRITE_OUTCOME_UNKNOWN") : QStringLiteral("TIMEOUT"),
                        "The command stopped or timed out before completion.");
        if (!result.error.isEmpty())
            return fail(writing ? QStringLiteral("COMMAND_EXECUTE_FAILED") : QStringLiteral("COMMAND_READ_FAILED"),
                        result.error.left(600));
        auto data = agentResultData(result);
        data.insert("affectedRows", double(result.affectedRows));
        data.insert("elapsedMs", double(result.elapsedMs));
        if (!result.vectorReadToken.isEmpty())
            data.insert("vectorReadToken", result.vectorReadToken);
        return {data, {}, {}};
    } catch (const std::exception &err) {
        return fail("DATABASE_ERROR", QString::fromUtf8(err.what()).left(600));
    }
}
} // namespace quesail
