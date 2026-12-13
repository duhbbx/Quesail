#include "agent_documents.hpp"
#include "agent_sample.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/database.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/redis_commands.hpp"
#include <QJsonDocument>
#include <algorithm>

namespace quesail {
namespace {
AgentToolResult fail(const QString &code, const QString &message) { return {{}, code, message}; }

QJsonObject str(int limit) { return {{"type", "string"}, {"maxLength", limit}}; }

QJsonObject define(const QString &name, const QString &description, QJsonObject properties, QJsonArray required, bool readOnly = true) {
    properties.insert("connection", str(256));
    properties.insert("database", str(256));
    if (readOnly)
        properties.insert("limit", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 100}});
    required.prepend("connection");
    return {{"name", name}, {"description", description}, {"annotations", QJsonObject{{"readOnlyHint", readOnly}, {"destructiveHint", !readOnly}}},
            {"inputSchema", QJsonObject{{"type", "object"}, {"properties", properties}, {"required", required},
                                        {"additionalProperties", false}}}};
}

QString textField(const QJsonObject &args, const QString &key, int size) {
    const auto value = args.value(key);
    if (!value.isString())
        return {};
    const auto text = value.toString();
    return text.size() <= size && !text.contains(QChar::Null) ? text : QString();
}

QString mongoCommand(const QString &name, const QJsonValue &value, const QJsonObject &options) {
    // MongoDB reads the command name from the first BSON field.
    const auto argument = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    const auto tail = QJsonDocument(options).toJson(QJsonDocument::Compact);
    return QStringLiteral("{\"%1\":%2%3").arg(name,
        QString::fromUtf8(argument.mid(1, argument.size() - 2)),
        options.isEmpty() ? QStringLiteral("}") : QStringLiteral(",") + QString::fromUtf8(tail.mid(1)));
}

QString redisWriteCommand(const QJsonObject &args, const QString &op) {
    if (op == "publish") {
        const auto channel = textField(args, "channel", 512);
        const auto value = args.value("value");
        if (channel.isEmpty() || !value.isString() || value.toString().size() > 8192 ||
            value.toString().contains(QChar::Null))
            return {};
        return "PUBLISH " + quoteRedisArgument(channel.toUtf8()) + ' ' +
               quoteRedisArgument(value.toString().toUtf8());
    }
    const auto key = textField(args, "key", 512);
    if (key.isEmpty())
        return {};
    const auto quoted = quoteRedisArgument(key.toUtf8());
    if (op == "delete")
        return args.contains("value") ? QString{} : "DEL " + quoted;
    if (op == "persist")
        return "PERSIST " + quoted;
    if (op == "expire") {
        const auto ttl = args.value("ttlSeconds");
        if (!ttl.isDouble() || ttl.toInt(-1) < 1 || ttl.toInt() != ttl.toDouble())
            return {};
        return "EXPIRE " + quoted + ' ' + QString::number(ttl.toInt());
    }
    if (op == "rename") {
        const auto next = textField(args, "newKey", 512);
        if (next.isEmpty())
            return {};
        return "RENAME " + quoted + ' ' + quoteRedisArgument(next.toUtf8());
    }
    if (op == "hdel") {
        const auto field = textField(args, "field", 512);
        if (field.isEmpty())
            return {};
        return "HDEL " + quoted + ' ' + quoteRedisArgument(field.toUtf8());
    }
    if (op == "hset") {
        const auto field = textField(args, "field", 512);
        const auto value = args.value("value");
        if (field.isEmpty() || !value.isString() || value.toString().size() > 8192 ||
            value.toString().contains(QChar::Null))
            return {};
        return "HSET " + quoted + ' ' + quoteRedisArgument(field.toUtf8()) + ' ' +
               quoteRedisArgument(value.toString().toUtf8());
    }
    if (op == "xadd") {
        const auto fields = args.value("fields").toObject();
        if (fields.isEmpty() || fields.size() > 32)
            return {};
        QStringList parts{"XADD", quoted, "*"};
        for (auto it = fields.constBegin(); it != fields.constEnd(); ++it) {
            if (it.key().isEmpty() || it.key().size() > 256 || it.key().contains(QChar::Null))
                return {};
            QString val;
            if (it.value().isString())
                val = it.value().toString();
            else if (it.value().isDouble())
                val = QString::number(it.value().toDouble(), 'g', 15);
            else if (it.value().isBool())
                val = it.value().toBool() ? QStringLiteral("true") : QStringLiteral("false");
            else
                return {};
            if (val.size() > 8192 || val.contains(QChar::Null))
                return {};
            parts << quoteRedisArgument(it.key().toUtf8()) << quoteRedisArgument(val.toUtf8());
        }
        return parts.join(' ');
    }
    const auto value = args.value("value");
    if (!value.isString() || value.toString().size() > 8192 || value.toString().contains(QChar::Null))
        return {};
    const auto quotedValue = quoteRedisArgument(value.toString().toUtf8());
    if (op == "set")
        return "SET " + quoted + ' ' + quotedValue;
    if (op == "lpush")
        return "LPUSH " + quoted + ' ' + quotedValue;
    if (op == "rpush")
        return "RPUSH " + quoted + ' ' + quotedValue;
    if (op == "lrem") {
        const auto count = args.value("count");
        int n = 0;
        if (!count.isUndefined()) {
            if (!count.isDouble() || count.toInt() != count.toDouble())
                return {};
            n = count.toInt();
        }
        return "LREM " + quoted + ' ' + QString::number(n) + ' ' + quotedValue;
    }
    if (op == "sadd")
        return "SADD " + quoted + ' ' + quotedValue;
    if (op == "srem")
        return "SREM " + quoted + ' ' + quotedValue;
    if (op == "zadd") {
        const auto score = args.value("score");
        if (!score.isDouble())
            return {};
        return "ZADD " + quoted + ' ' + QString::number(score.toDouble(), 'g', 15) + ' ' + quotedValue;
    }
    if (op == "zrem")
        return "ZREM " + quoted + ' ' + quotedValue;
    return {};
}

bool validMongoDocFields(const QJsonObject &fields, bool allowId = false) {
    if (fields.isEmpty() || fields.size() > 64)
        return false;
    for (auto it = fields.constBegin(); it != fields.constEnd(); ++it) {
        const auto &key = it.key();
        const auto value = it.value();
        if (key.isEmpty() || key.size() > 128 || (!allowId && key == "_id") || key.contains('.') ||
            key.contains('$') || key.contains(QChar::Null) ||
            (value.isString() && value.toString().size() > 8192))
            return false;
        if (!(value.isNull() || value.isBool() || value.isDouble() || value.isString() || value.isObject() || value.isArray()))
            return false;
    }
    return true;
}

QString mongoWriteCommand(const QJsonObject &args, const QString &op, const QString &collection) {
    const bool whole = op == "clear_collection" || op == "create_collection" || op == "drop_collection";
    if (whole) {
        if (args.contains("id") || args.contains("fields") || args.contains("documents") ||
            args.contains("filter") || args.contains("update") || args.contains("keys") ||
            args.contains("indexName") || args.contains("unique"))
            return {};
        if (op == "clear_collection")
            return mongoCommand("delete", collection, {{"deletes", QJsonArray{QJsonObject{
                {"q", QJsonObject{}}, {"limit", 0}}}}});
        return mongoCommand(op == "create_collection" ? "create" : "drop", collection, {});
    }
    if (op == "insert_many") {
        const auto docs = args.value("documents").toArray();
        if (docs.isEmpty() || docs.size() > 100)
            return {};
        for (const auto &entry : docs)
            if (!entry.isObject() || !validMongoDocFields(entry.toObject(), true))
                return {};
        return mongoCommand("insert", collection, {{"documents", docs}, {"ordered", true}});
    }
    if (op == "update_many") {
        const auto filter = args.value("filter").toObject();
        const auto update = args.value("update").toObject();
        if (filter.isEmpty() || update.isEmpty())
            return {};
        return mongoCommand("update", collection, {{"updates", QJsonArray{QJsonObject{
            {"q", filter}, {"u", update}, {"multi", true}, {"upsert", false}}}}});
    }
    if (op == "delete_many") {
        const auto filter = args.value("filter").toObject();
        if (filter.isEmpty())
            return {};
        return mongoCommand("delete", collection, {{"deletes", QJsonArray{QJsonObject{
            {"q", filter}, {"limit", 0}}}}});
    }
    if (op == "create_index") {
        const auto keys = args.value("keys").toObject();
        if (keys.isEmpty() || keys.size() > 16)
            return {};
        for (auto it = keys.constBegin(); it != keys.constEnd(); ++it)
            if (it.key().isEmpty() || it.key().size() > 128 || (!it.value().isDouble() && !it.value().isString()))
                return {};
        QString indexName = textField(args, "indexName", 128);
        if (indexName.isEmpty()) {
            QStringList parts;
            for (auto it = keys.constBegin(); it != keys.constEnd(); ++it)
                parts << it.key() + "_" + (it.value().isDouble() ? QString::number(it.value().toInt()) : it.value().toString());
            indexName = parts.join('_').left(120);
        }
        QJsonObject indexDef{{"key", keys}, {"name", indexName}};
        if (args.value("unique").toBool())
            indexDef.insert("unique", true);
        return mongoCommand("createIndexes", collection, {{"indexes", QJsonArray{indexDef}}});
    }
    if (op == "drop_index") {
        const auto indexName = textField(args, "indexName", 128);
        if (indexName.isEmpty() || indexName == "*")
            return {};
        return mongoCommand("dropIndexes", collection, {{"index", indexName}});
    }

    const auto id = args.value("id");
    const auto fields = args.value("fields").toObject();
    if (!(id.isDouble() || (id.isString() && !textField(args, "id", 512).isEmpty())))
        return {};
    const bool writeFields = op == "insert" || op == "update" || op == "replace" || op == "upsert";
    if ((writeFields && !validMongoDocFields(fields, false)) || (!writeFields && args.contains("fields")))
        return {};
    const QJsonObject target{{"_id", id}};
    if (op == "insert") {
        auto row = fields;
        row.insert("_id", id);
        return mongoCommand("insert", collection, {{"documents", QJsonArray{row}}, {"ordered", true}});
    }
    if (op == "update")
        return mongoCommand("update", collection, {{"updates", QJsonArray{QJsonObject{{"q", target},
            {"u", QJsonObject{{"$set", fields}}}, {"multi", false}, {"upsert", false}}}}});
    if (op == "replace" || op == "upsert") {
        auto row = fields;
        row.insert("_id", id);
        return mongoCommand("update", collection, {{"updates", QJsonArray{QJsonObject{{"q", target},
            {"u", row}, {"multi", false}, {"upsert", op == "upsert"}}}}});
    }
    if (op == "delete")
        return mongoCommand("delete", collection, {{"deletes", QJsonArray{QJsonObject{
            {"q", target}, {"limit", 1}}}}});
    return {};
}

bool pipelineHasWriteStage(const QJsonArray &pipeline) {
    for (const auto &stage : pipeline) {
        const auto obj = stage.toObject();
        if (obj.contains("$out") || obj.contains("$merge"))
            return true;
    }
    return false;
}
} // namespace

bool isAgentDocumentTool(const QString &name) {
    return isAgentDocumentWriteTool(name) ||
           QStringList{"quesail_redis_scan", "quesail_redis_read", "quesail_redis_info",
                       "quesail_mongo_collections", "quesail_mongo_find", "quesail_mongo_aggregate"}.contains(name);
}

bool isAgentDocumentWriteTool(const QString &name) {
    return name == "quesail_redis_write" || name == "quesail_mongo_write";
}

bool agentDocumentToolReadsData(const QString &name) {
    return name != "quesail_mongo_collections";
}

QJsonArray agentDocumentTools() {
    return {define("quesail_redis_scan", "Scan Redis keys in the authorized logical database. Use the returned cursor for another page.",
                   {{"pattern", str(256)}, {"cursor", str(128)}}, {}),
            define("quesail_redis_read", "Read a bounded preview, type and TTL for one Redis key.",
                   {{"key", str(512)}, {"keyBase64", str(1024)}}, {}),
            define("quesail_redis_info", "Inspect Redis server INFO, cluster topology, slow log, database properties, or keyspace analysis.",
                   {{"kind", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"info", "topology", "slowlog", "database_properties", "analyze"}}}},
                    {"pattern", str(256)}}, {}),
            define("quesail_mongo_collections", "List collections in the authorized MongoDB database.",
                   {}, {}),
            define("quesail_mongo_find", "Read documents or selected fields from one ordinary MongoDB collection with filters, sorting, and pagination.",
                   {{"object", str(256)}, {"equals", QJsonObject{{"type", "object"}}},
                    {"filter", QJsonObject{{"type", "object"}}}, {"sort", QJsonObject{{"type", "object"}}},
                    {"skip", QJsonObject{{"type", "integer"}, {"minimum", 0}, {"maximum", 100000}}},
                    {"includeId", QJsonObject{{"type", "boolean"}}},
                    {"fields", QJsonObject{{"type", "array"}, {"items", str(128)}, {"minItems", 1}, {"maxItems", 32}}}},
                   {"object"}),
            define("quesail_mongo_aggregate", "Run a read-only aggregation pipeline, count documents, list indexes, or read collection stats in MongoDB.",
                   {{"object", str(256)},
                    {"operation", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"aggregate", "count", "list_indexes", "coll_stats"}}}},
                    {"pipeline", QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "object"}}}, {"maxItems", 16}}},
                    {"filter", QJsonObject{{"type", "object"}}}},
                   {"object"}),
            define("quesail_redis_write", "Write, expire, rename, delete, or publish on Redis keys and structures (strings, hashes, lists, sets, sorted sets, streams). Full Access additionally allows clearing the logical database or instance.",
                   {{"operation", QJsonObject{{"type", "string"}, {"enum", QJsonArray{
                        "set", "delete", "expire", "persist", "rename",
                        "hset", "hdel", "lpush", "rpush", "lrem", "sadd", "srem", "zadd", "zrem", "xadd", "publish",
                        "clear_database", "clear_instance"}}}},
                    {"key", str(512)}, {"newKey", str(512)}, {"field", str(512)}, {"channel", str(512)},
                    {"value", str(8192)}, {"ttlSeconds", QJsonObject{{"type", "integer"}, {"minimum", 1}}},
                    {"score", QJsonObject{{"type", "number"}}}, {"count", QJsonObject{{"type", "integer"}}},
                    {"fields", QJsonObject{{"type", "object"}}}}, {"operation"}, false),
            define("quesail_mongo_write", "Insert, update, replace, upsert, or delete MongoDB documents. Full Access also allows creating/clearing/dropping collections and creating/dropping indexes.",
                   {{"operation", QJsonObject{{"type", "string"}, {"enum", QJsonArray{
                        "insert", "update", "replace", "upsert", "delete",
                        "insert_many", "update_many", "delete_many",
                        "create_collection", "clear_collection", "drop_collection",
                        "create_index", "drop_index"}}}},
                    {"object", str(256)}, {"id", QJsonObject{{"type", QJsonArray{"string", "number"}}}},
                    {"fields", QJsonObject{{"type", "object"}}},
                    {"documents", QJsonObject{{"type", "array"}, {"items", QJsonObject{{"type", "object"}}}, {"maxItems", 100}}},
                    {"filter", QJsonObject{{"type", "object"}}}, {"update", QJsonObject{{"type", "object"}}},
                    {"keys", QJsonObject{{"type", "object"}}}, {"indexName", str(128)},
                    {"unique", QJsonObject{{"type", "boolean"}}}}, {"operation", "object"}, false)};
}

AgentToolResult runAgentDocumentTool(const QString &workspace, const QString &name, const QJsonObject &arguments,
                                     const Cancellation &external, const ConnectionProfile *runtime, int timeoutSeconds) {
    const bool redis = name.startsWith("quesail_redis_");
    const bool scan = name == "quesail_redis_scan";
    const bool redisInfo = name == "quesail_redis_info";
    const bool listing = name == "quesail_mongo_collections";
    const bool mongoAgg = name == "quesail_mongo_aggregate";
    const bool writing = isAgentDocumentWriteTool(name);
    const auto operation = arguments.value("operation").toString();
    const auto collection = textField(arguments, "object", 256);
    QStringList allowed{"connection", "database"};
    if (writing) {
        if (redis)
            allowed << "operation" << "key" << "newKey" << "field" << "channel" << "value" << "ttlSeconds" << "score" << "count" << "fields";
        else
            allowed << "operation" << "object" << "id" << "fields" << "documents" << "filter" << "update" << "keys" << "indexName" << "unique";
    } else {
        allowed << "limit";
    }
    if (redisInfo)
        allowed << "kind" << "pattern";
    else if (!writing && redis)
        allowed << (scan ? QStringList{"pattern", "cursor"} : QStringList{"key", "keyBase64"});
    else if (mongoAgg)
        allowed << "object" << "operation" << "pipeline" << "filter";
    else if (!writing && !listing)
        allowed << "object" << "equals" << "filter" << "sort" << "skip" << "includeId" << "fields";
    for (auto it = arguments.constBegin(); it != arguments.constEnd(); ++it)
        if (!allowed.contains(it.key()))
            return fail("INVALID_ARGUMENTS", "This document tool does not support one of the supplied options.");
    const int rowLimit = arguments.value("limit").toInt(30);
    if (rowLimit < 1 || rowLimit > 100)
        return fail("INVALID_ARGUMENTS", "Use a row limit between 1 and 100.");
    const auto id = textField(arguments, "connection", 256);
    if (id.isEmpty())
        return fail("INVALID_ARGUMENTS", "Choose a connection from quesail_connections.");
    const auto policy = loadAgentPolicy(workspace);
    if (policy.isEmpty())
        return fail("ACCESS_DENIED", "Authorize the database connection in Quesail.");
    const auto profiles = ProfileStore(workspace).load();
    const auto selected = std::find_if(profiles.cbegin(), profiles.cend(), [&id](const auto &profile) {
        return profile.id == id;
    });
    if (selected == profiles.cend() || agentPermission(policy, *selected) == AgentPermission::Disabled ||
        (redis ? !isRedisFamily(selected->driver) : !isMongoFamily(selected->driver)))
        return fail("ACCESS_DENIED", "The workspace did not authorize this database connection.");
    auto database = arguments.value("database").toString(selected->database);
    if (redis) {
        if (database.isEmpty()) database = "0";
        bool numeric = false;
        const int index = database.toInt(&numeric);
        if (!numeric || index < 0 || QString::number(index) != database ||
            (index != 0 && selected->driver == DatabaseKind::Redis && selected->redis.mode == RedisMode::Cluster))
            return fail("DATABASE_OUT_OF_SCOPE", "Choose a valid logical database for the Redis connection.");
    } else if (database.isEmpty() || isSystemMongoDatabase(database)) {
        return fail("DATABASE_OUT_OF_SCOPE", "Use the connection's configured user database.");
    }
    const auto permission = agentDatabasePermission(policy, *selected, database);
    if (permission == AgentPermission::Disabled)
        return fail("DATABASE_OUT_OF_SCOPE", "Choose a database shared by the connection's MCP permissions.");
    if (agentDocumentToolReadsData(name) && !agentAllowsRead(permission))
        return fail("QUERY_NOT_ALLOWED", "An explicit read grant is required for keys and documents.");
    QString command;
    if (writing) {
        const bool highRisk = operation == "clear_database" || operation == "clear_instance" ||
            operation == "clear_collection" || operation == "create_collection" || operation == "drop_collection" ||
            operation == "create_index" || operation == "drop_index";
        if (permission < (highRisk ? AgentPermission::FullAccess : AgentPermission::DataWrite))
            return fail("WRITE_NOT_ALLOWED", "This operation needs a higher effective MCP permission.");
        if (redis) {
            if ((operation == "clear_database" || operation == "clear_instance") && selected->redis.mode == RedisMode::Cluster)
                return fail("OPERATION_UNSUPPORTED", "Cluster-wide clearing is outside the logical database tool.");
            if (operation == "clear_database" || operation == "clear_instance") {
                if (arguments.contains("key") || arguments.contains("value"))
                    return fail("INVALID_ARGUMENTS", "Clear applies to the configured logical database or instance.");
            } else {
                command = redisWriteCommand(arguments, operation);
            }
        } else {
            if (collection.isEmpty() || collection.startsWith("system.") || collection.contains('$'))
                return fail("INVALID_COLLECTION", "Choose an ordinary MongoDB collection.");
            command = mongoWriteCommand(arguments, operation, collection);
        }
        if (command.isEmpty() && !(redis && (operation == "clear_database" || operation == "clear_instance")))
            return fail("INVALID_ARGUMENTS", "Provide the operation's exact target and required values.");
    }
    const bool runtimeReady = runtime && runtime->id == selected->id &&
        agentProfileIdentity(*runtime) == agentProfileIdentity(*selected);
    if (selected->ssh.enabled && !selected->ssh.jumpIds.isEmpty() && !runtimeReady)
        return fail("SSH_RUNTIME_REQUIRED", "Open the jump-host connection in Quesail's desktop Agent first.");
    if (!runtimeReady && selected->credentialSource != CredentialSource::Passwordless &&
        (selected->credentialSource != CredentialSource::LocalEncrypted || !selected->savePassword))
        return fail("CREDENTIALS_REQUIRED", "Save connection credentials or configure explicit passwordless access in Quesail.");
    auto profile = runtimeReady ? *runtime : *selected;
    profile.database = database;
    profile.advanced.initialSql.clear();
    profile.advanced.connectTimeout = qMin(5, timeoutSeconds);
    profile.advanced.readTimeout = timeoutSeconds;
    profile.advanced.writeTimeout = timeoutSeconds;
    if (writing && (profile.readOnly || profile.ssh.environment == SshEnvironment::Production))
        return fail("WRITE_NOT_ALLOWED", "The active connection is read-only or protected.");
    if (redis && !writing)
        profile.readOnly = true;
    const auto cancel = external ? external : std::make_shared<std::atomic_bool>(false);
    try {
        auto db = connectDatabase(profile);
        if (writing && redis) {
            const QueryLimits limits{1, 4096, 256};
            QueryResult result;
            if (operation == "clear_database" || operation == "clear_instance") {
                RedisOperationRequest request;
                request.operation = operation == "clear_instance" ? RedisOperation::FlushInstance : RedisOperation::FlushDatabase;
                request.value = "SYNC";
                result = db->redisOperation(request, limits, cancel, {});
            } else {
                result = db->execute(command, limits, cancel);
            }
            if (result.cancelled || cancel->load())
                return fail("WRITE_OUTCOME_UNKNOWN", "The connection stopped before the write outcome was confirmed. Check the exact target before retrying.");
            if (!result.error.isEmpty())
                return fail("REDIS_WRITE_FAILED", "Redis rejected the operation. Check the target and account permissions.");
            return {agentResultData(result), {}, {}};
        }
        if (redisInfo) {
            const auto kind = arguments.value("kind").toString("info");
            RedisOperationRequest request;
            if (kind == "info") request.operation = RedisOperation::Info;
            else if (kind == "topology") request.operation = RedisOperation::Topology;
            else if (kind == "slowlog") request.operation = RedisOperation::SlowLog;
            else if (kind == "database_properties") request.operation = RedisOperation::DatabaseProperties;
            else if (kind == "analyze") {
                request.operation = RedisOperation::Analyze;
                request.pattern = textField(arguments, "pattern", 256).toUtf8();
            } else {
                return fail("INVALID_ARGUMENTS", "Choose a valid Redis info kind.");
            }
            const auto result = db->redisOperation(request, {rowLimit, 128 * 1024, 4096}, cancel, {});
            if (result.cancelled || !result.error.isEmpty())
                return fail("REDIS_READ_FAILED", result.error.isEmpty() ? QStringLiteral("Redis info read failed.") : result.error.left(600));
            return {agentResultData(result), {}, {}};
        }
        if (redis) {
            QueryResult result;
            if (scan) {
                RedisScanRequest request;
                request.cursor = arguments.value("cursor").toString("0").toLatin1();
                request.pattern = textField(arguments, "pattern", 256).toUtf8();
                request.includeMetadata = true;
                result = db->redisScan(request, {rowLimit, 128 * 1024, 4096}, cancel);
            } else {
                auto key = textField(arguments, "key", 512).toUtf8();
                const auto encoded = textField(arguments, "keyBase64", 1024).toLatin1();
                if (!encoded.isEmpty() && key.isEmpty())
                    key = QByteArray::fromBase64(encoded, QByteArray::AbortOnBase64DecodingErrors);
                if (key.isEmpty() || (!encoded.isEmpty() && arguments.contains("key")))
                    return fail("INVALID_KEY", "Supply either a key or its exact base64 representation.");
                RedisValuePage page;
                page.stringPreviewBytes = 4096;
                result = db->redisPreview(key, {rowLimit, 128 * 1024, 4096}, cancel, page);
            }
            if (result.cancelled || !result.error.isEmpty())
                return fail("REDIS_READ_FAILED", "Redis read failed. Check the key, cursor and permissions.");
            auto data = agentResultData(result);
            data.insert("nextCursor", QString::fromLatin1(result.redisNextCursor));
            if (!result.redisType.isEmpty())
                data.insert("type", result.redisType);
            if (result.redisTtlMs)
                data.insert("ttlMs", double(*result.redisTtlMs));
            return {data, {}, {}};
        }

        QJsonObject options{{"nameOnly", true}, {"maxTimeMS", timeoutSeconds * 1000}};
        if (!listing) {
            if (collection.isEmpty() || collection.startsWith("system.") || collection.contains('$'))
                return fail("INVALID_COLLECTION", "Choose an ordinary MongoDB collection.");
            options.insert("filter", QJsonObject{{"name", collection}, {"type", "collection"}});
        }
        const auto listed = db->execute(mongoCommand("listCollections", 1, options),
                                        {rowLimit, 128 * 1024, 4096}, cancel);
        if (listed.cancelled || !listed.error.isEmpty())
            return fail("MONGO_READ_FAILED", "MongoDB could not read the collection catalog.");
        if (listing)
            return {agentResultData(listed), {}, {}};
        if (listed.rows.isEmpty() && operation != "create_collection")
            return fail("INVALID_COLLECTION", "The name did not identify an authorized ordinary collection.");
        if (writing) {
            const auto result = db->execute(command, {1, 4096, 256}, cancel);
            if (result.cancelled || cancel->load())
                return fail("WRITE_OUTCOME_UNKNOWN", "The connection stopped before the write outcome was confirmed. Check the exact target before retrying.");
            if (!result.error.isEmpty())
                return fail("MONGO_WRITE_FAILED", "MongoDB rejected the operation. Check the target and account permissions.");
            auto data = agentResultData(result);
            data.insert("affectedRows", double(result.affectedRows));
            return {data, {}, {}};
        }
        if (mongoAgg) {
            const auto op = arguments.value("operation").toString("aggregate");
            QString aggCmd;
            if (op == "list_indexes") {
                aggCmd = mongoCommand("listIndexes", collection, {});
            } else if (op == "coll_stats") {
                aggCmd = mongoCommand("collStats", collection, {});
            } else if (op == "count") {
                QJsonObject countOpts;
                if (arguments.contains("filter")) {
                    if (!arguments.value("filter").isObject())
                        return fail("INVALID_FILTER", "filter must be a JSON object.");
                    countOpts.insert("query", arguments.value("filter").toObject());
                }
                countOpts.insert("maxTimeMS", timeoutSeconds * 1000);
                aggCmd = mongoCommand("count", collection, countOpts);
            } else if (op == "aggregate") {
                const auto pipeline = arguments.value("pipeline").toArray();
                if (pipeline.isEmpty() || pipeline.size() > 16)
                    return fail("INVALID_ARGUMENTS", "Provide an aggregation pipeline of 1 to 16 stages.");
                if (pipelineHasWriteStage(pipeline))
                    return fail("QUERY_NOT_ALLOWED", "Aggregation pipelines in read tools cannot contain $out or $merge.");
                aggCmd = mongoCommand("aggregate", collection, {
                    {"pipeline", pipeline},
                    {"cursor", QJsonObject{{"batchSize", rowLimit}}},
                    {"maxTimeMS", timeoutSeconds * 1000}
                });
            } else {
                return fail("INVALID_ARGUMENTS", "Choose aggregate, count, list_indexes, or coll_stats.");
            }
            const auto result = db->execute(aggCmd, {rowLimit, 128 * 1024, 4096}, cancel);
            if (result.cancelled || !result.error.isEmpty())
                return fail("MONGO_READ_FAILED", result.error.isEmpty() ? QStringLiteral("MongoDB aggregation failed.") : result.error.left(600));
            return {agentResultData(result), {}, {}};
        }

        const auto equals = arguments.value("equals").toObject();
        const auto filter = arguments.value("filter").toObject();
        const auto fields = arguments.value("fields").toArray();
        if ((arguments.contains("equals") && !arguments.value("equals").isObject()) ||
            (arguments.contains("filter") && !arguments.value("filter").isObject()) ||
            (arguments.contains("sort") && !arguments.value("sort").isObject()) ||
            equals.size() > 16 || fields.size() > 32)
            return fail("INVALID_FILTER", "Specify valid filter, sort, and up to 32 field names.");
        const auto valid = [](const QString &field) { return !field.isEmpty() && field.size() <= 128 &&
            !field.contains('$') && !field.contains(QChar::Null); };
        QJsonObject projection;
        if (!fields.isEmpty()) {
            if (!arguments.value("includeId").toBool(false))
                projection.insert("_id", 0);
            for (const auto &field : fields) {
                if (!valid(field.toString()))
                    return fail("INVALID_FIELD", "Select exact MongoDB document field names.");
                projection.insert(field.toString(), 1);
            }
        }
        for (auto it = equals.constBegin(); it != equals.constEnd(); ++it)
            if (!valid(it.key()) || it.value().isObject() || it.value().isArray() ||
                (it.value().isString() && it.value().toString().size() > 1024))
                return fail("INVALID_FILTER", "Only scalar equality filters are supported in equals.");
        const QJsonObject effectiveFilter = !filter.isEmpty() ? filter : equals;
        QJsonObject find{{"filter", effectiveFilter},
            {"limit", rowLimit + 1}, {"batchSize", rowLimit + 1}, {"singleBatch", true}, {"maxTimeMS", timeoutSeconds * 1000}};
        if (!projection.isEmpty())
            find.insert("projection", projection);
        if (arguments.contains("sort"))
            find.insert("sort", arguments.value("sort").toObject());
        if (arguments.contains("skip"))
            find.insert("skip", std::max(0, arguments.value("skip").toInt()));
        const auto result = db->execute(mongoCommand("find", collection, find),
                                        {rowLimit, 128 * 1024, 4096}, cancel);
        if (result.cancelled || !result.error.isEmpty())
            return fail("MONGO_READ_FAILED", "MongoDB could not read the selected collection fields.");
        return {agentResultData(result), {}, {}};
    } catch (const std::exception &) {
        return fail("DATABASE_ERROR", "Test the saved connection, local drivers and read privileges in Quesail.");
    }
}
}
