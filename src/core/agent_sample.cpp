#include "agent_sample.hpp"
#include "quesail/catalog.hpp"
#include "quesail/pii_masking.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/query_context.hpp"
#include <QJsonArray>
#include <QSet>
#include <stdexcept>

namespace quesail {
namespace {
AgentToolResult error(const QString &code, const QString &message) { return {{}, code, message}; }

QStringList mysqlColumns(Database &db, const QString &database, const QString &table,
                         const Cancellation &cancel) {
    const auto result = db.executeBound(
        "SELECT c.column_name FROM information_schema.tables t "
        "INNER JOIN information_schema.columns c ON c.table_schema=t.table_schema AND c.table_name=t.table_name "
        "WHERE BINARY t.table_schema=BINARY ? AND BINARY t.table_name=BINARY ? "
        "AND t.table_type='BASE TABLE' AND t.engine='InnoDB' "
        "AND (c.generation_expression IS NULL OR c.generation_expression='') "
        "ORDER BY c.ordinal_position",
        {database, table}, {1024, 256 * 1024, 512}, cancel);
    if (result.cancelled || !result.error.isEmpty())
        throw std::runtime_error("Could not read table columns.");
    QStringList columns;
    for (const auto &row : result.rows)
        columns.append(row.value(0).toString());
    return columns;
}

QStringList postgresColumns(Database &db, const QString &schema, const QString &table,
                            const Cancellation &cancel) {
    const auto result = db.executeBound(
        "SELECT a.attname FROM pg_catalog.pg_class c "
        "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
        "JOIN pg_catalog.pg_attribute a ON a.attrelid=c.oid "
        "JOIN pg_catalog.pg_type t ON t.oid=a.atttypid "
        "JOIN pg_catalog.pg_namespace tn ON tn.oid=t.typnamespace "
        "WHERE n.nspname=$1 AND c.relname=$2 AND c.relkind IN ('r','p') AND NOT c.relhasrules "
        "AND NOT c.relrowsecurity AND a.attnum>0 AND NOT a.attisdropped "
        "AND (pg_catalog.to_jsonb(a)->>'attgenerated' IS DISTINCT FROM 'v') "
        "AND tn.nspname='pg_catalog' AND t.typtype='b' "
        "AND pg_catalog.has_column_privilege(c.oid,a.attnum,'SELECT') "
        "ORDER BY a.attnum",
        {schema, table}, {1024, 256 * 1024, 512}, cancel);
    if (result.cancelled || !result.error.isEmpty())
        throw std::runtime_error("Could not read table columns.");
    QStringList columns;
    for (const auto &row : result.rows)
        columns.append(row.value(0).toString());
    return columns;
}
struct TableSelect {
    QStringList columns;
    QStringList select, grouping, predicates, order;
    QVector<QVariant> values;
    QJsonArray parameters;
};

bool identifier(const QJsonValue &value) {
    return value.isString() && !value.toString().trimmed().isEmpty() &&
           value.toString().size() <= 256 && !value.toString().contains(QChar::Null);
}

bool validArray(const QJsonObject &args, const QString &key, int maximum) {
    return !args.contains(key) || (args.value(key).isArray() && args.value(key).toArray().size() <= maximum);
}

bool fields(const QJsonObject &entry, const QStringList &allowed) {
    for (auto field = entry.begin(); field != entry.end(); ++field)
        if (!allowed.contains(field.key()))
            return false;
    return true;
}

QString marker(DatabaseKind kind, int index) {
    if (usesNativePostgres(kind) || isStreamingSql(kind) || kind == DatabaseKind::DuckDb ||
        kind == DatabaseKind::QuestDb || kind == DatabaseKind::KwDb || agentUsesPostgresSql(kind))
        return QString("$%1").arg(index);
    if (kind == DatabaseKind::Oracle)
        return QString(":%1").arg(index);
    return QString("?");
}

QString sqlLiteralFallback(const QVariant &value, DatabaseKind kind) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");
    if (value.userType() == QMetaType::Bool)
        return value.toBool() ? (kind == DatabaseKind::SQLServer ? QStringLiteral("1") : QStringLiteral("TRUE"))
                              : (kind == DatabaseKind::SQLServer ? QStringLiteral("0") : QStringLiteral("FALSE"));
    if (value.userType() == QMetaType::Int || value.userType() == QMetaType::LongLong ||
        value.userType() == QMetaType::UInt || value.userType() == QMetaType::ULongLong ||
        value.userType() == QMetaType::Double)
        return value.toString();
    auto text = value.toString();
    text.replace('\'', QStringLiteral("''"));
    if (kind == DatabaseKind::SQLServer)
        return QStringLiteral("N'%1'").arg(text);
    return QStringLiteral("'%1'").arg(text);
}

QString inlineBoundValues(QString sql, const QVector<QVariant> &values, DatabaseKind kind) {
    if (values.isEmpty())
        return sql;
    if (usesNativePostgres(kind) || isStreamingSql(kind) || kind == DatabaseKind::DuckDb ||
        kind == DatabaseKind::QuestDb || kind == DatabaseKind::KwDb || agentUsesPostgresSql(kind) ||
        kind == DatabaseKind::Oracle) {
        const QString prefix = kind == DatabaseKind::Oracle ? QStringLiteral(":") : QStringLiteral("$");
        for (int i = values.size(); i >= 1; --i)
            sql.replace(prefix + QString::number(i), sqlLiteralFallback(values.at(i - 1), kind));
        return sql;
    }
    int idx = 0;
    QString out;
    out.reserve(sql.size() + values.size() * 8);
    bool inQuote = false;
    for (int i = 0; i < sql.size(); ++i) {
        const QChar ch = sql.at(i);
        if (ch == '\'') {
            inQuote = !inQuote;
            out.append(ch);
        } else if (!inQuote && ch == '?' && idx < values.size()) {
            out.append(sqlLiteralFallback(values.at(idx++), kind));
        } else {
            out.append(ch);
        }
    }
    return out;
}

bool usesTopLimit(DatabaseKind kind) {
    return kind == DatabaseKind::SQLServer || kind == DatabaseKind::Access;
}

bool usesFirstLimit(DatabaseKind kind) {
    return kind == DatabaseKind::Firebird;
}

bool usesFetchFirstLimit(DatabaseKind kind) {
    return usesOracleSql(kind) || kind == DatabaseKind::Db2 || kind == DatabaseKind::Dameng ||
           kind == DatabaseKind::Derby || kind == DatabaseKind::Informix || kind == DatabaseKind::GBase8s ||
           kind == DatabaseKind::Teradata || kind == DatabaseKind::YashanDb;
}

bool usesCastDate(DatabaseKind kind) {
    return agentUsesPostgresSql(kind) || usesPostgresCompatibleSql(kind) || isStreamingSql(kind) ||
           isDistributedPostgres(kind) || kind == DatabaseKind::CustomPostgres || kind == DatabaseKind::DuckDb ||
           kind == DatabaseKind::SQLServer || usesOracleSql(kind) || kind == DatabaseKind::Dameng ||
           kind == DatabaseKind::Db2 || kind == DatabaseKind::Snowflake || kind == DatabaseKind::Trino ||
           kind == DatabaseKind::PrestoSql || kind == DatabaseKind::ClickHouse || kind == DatabaseKind::QuestDb ||
           kind == DatabaseKind::H2 || kind == DatabaseKind::H2Legacy || kind == DatabaseKind::HsqlDb ||
           kind == DatabaseKind::Derby || kind == DatabaseKind::Firebird || kind == DatabaseKind::Databend;
}

bool buildSelect(const QJsonObject &args, DatabaseKind kind, TableSelect &out) {
    const bool aggregate = !args.value("metrics").toArray().isEmpty();
    if (!validArray(args, "columns", 32) || !validArray(args, "metrics", 8) ||
        !validArray(args, "groupBy", 8) || !validArray(args, "where", 16) || !validArray(args, "orderBy", 8) ||
        (!args.value("groupBy").toArray().isEmpty() && !aggregate) ||
        (aggregate && !args.value("columns").toArray().isEmpty()))
        return false;
    auto column = [&](const QJsonValue &value) -> QString {
        if (!identifier(value))
            return {};
        const auto name = value.toString();
        if (!out.columns.contains(name))
            out.columns.append(name);
        return quoteAgentCatalogIdentifier(name, kind);
    };
    auto addKey = [&](const QString &value) {
        if (value.isEmpty() || out.select.contains(value))
            return false;
        out.select.append(value);
        return true;
    };
    for (const auto &key : args.value("columns").toArray())
        if (!addKey(column(key)))
            return false;

    QSet<QString> aliases;
    for (const auto &entry : args.value("groupBy").toArray()) {
        const auto spec = entry.toObject();
        const auto col = column(spec.value("column"));
        const auto transform = spec.value("transform").toString("identity");
        if (col.isEmpty() || !fields(spec, {"column", "transform", "alias"}) ||
            (transform != "identity" && transform != "date"))
            return false;
        const auto name = spec.value("alias").toString(transform == "date" ? "day" : spec.value("column").toString());
        if (!identifier(name) || aliases.contains(name))
            return false;
        const auto expression = transform == "identity" ? col :
            usesCastDate(kind) ? "CAST(" + col + " AS DATE)" : "DATE(" + col + ")";
        aliases.insert(name);
        out.select.append(expression + " AS " + quoteAgentCatalogIdentifier(name, kind));
        out.grouping.append(expression);
    }
    static const QSet<QString> functions{"count", "sum", "avg", "min", "max"};
    for (const auto &entry : args.value("metrics").toArray()) {
        const auto spec = entry.toObject();
        const auto function = spec.value("function").toString();
        const auto col = !spec.contains("column") && function == "count" ? QString("*") : column(spec.value("column"));
        if (!functions.contains(function) || col.isEmpty() || !fields(spec, {"function", "column", "alias"}))
            return false;
        const auto name = spec.value("alias").toString(function);
        if (!identifier(name) || aliases.contains(name))
            return false;
        aliases.insert(name);
        const auto qualifier = agentUsesPostgresSql(kind) ? QString("pg_catalog.") : QString();
        out.select.append(qualifier + function.toUpper() + "(" + col + ") AS " + quoteAgentCatalogIdentifier(name, kind));
    }
    if (out.select.isEmpty())
        return false;
    if (!aggregate)
        for (const auto &name : args.value("columns").toArray())
            aliases.insert(name.toString());

    static const QHash<QString, QString> comparisons{
        {"eq", "="}, {"ne", "<>"}, {"gt", ">"}, {"gte", ">="}, {"lt", "<"}, {"lte", "<="},
        {"like", "LIKE"}};
    for (const auto &entry : args.value("where").toArray()) {
        const auto spec = entry.toObject();
        const auto col = column(spec.value("column"));
        const auto op = spec.value("op").toString();
        if (col.isEmpty() || !fields(spec, {"column", "op", "value"}))
            return false;
        if (op == "is_null" || op == "not_null") {
            if (spec.contains("value"))
                return false;
            out.predicates.append(col + (op == "is_null" ? " IS NULL" : " IS NOT NULL"));
            continue;
        }
        const auto value = spec.value("value");
        if (!comparisons.contains(op) || !(value.isString() || value.isDouble() || value.isBool()) ||
            value.toString().size() > 1024 || value.toString().contains(QChar::Null))
            return false;
        out.values.append(value.isBool() && kind != DatabaseKind::SQLite ?
                          QVariant(value.toBool() ? "true" : "false") : value.toVariant());
        out.parameters.append(value);
        out.predicates.append(col + " " + comparisons.value(op) + " " + marker(kind, out.values.size()));
    }
    for (const auto &entry : args.value("orderBy").toArray()) {
        const auto spec = entry.toObject();
        const auto name = spec.value("key").toString();
        const auto direction = spec.value("direction").toString("asc");
        if (!aliases.contains(name) || !fields(spec, {"key", "direction"}) ||
            (direction != "asc" && direction != "desc"))
            return false;
        out.order.append(quoteAgentCatalogIdentifier(name, kind) + " " + direction.toUpper());
    }
    return true;
}

}

bool agentPostgresUserSchema(DatabaseKind kind, const QString &schema) {
    return !schema.isEmpty() && !schema.startsWith("pg_") && schema != "information_schema" &&
        (kind != DatabaseKind::HighGo || !isSystemCatalogNode(kind, {"schema", schema, {}, schema}));
}

QString quoteAgentCatalogIdentifier(const QString &name, DatabaseKind kind) {
    // Unicode-delimited identifiers keep exact catalog spelling under HighGo's Oracle case rules.
    return quoteIdentifier(name, kind);
}

bool agentSupportsSample(DatabaseKind kind) {
    return agentIsSqlDriver(kind);
}

AgentToolResult readAgentGenericSchemaCatalog(Database &db, const ConnectionProfile &profile, const QString &schema,
                                              const QString &filter, int limit, const Cancellation &cancel) {
    CatalogNode root;
    root.kind = "connection";
    root.database = profile.database;
    const auto top = loadCatalog(db, profile, root, cancel);
    if (cancel->load() || top.cancelled)
        return {{}, "TIMEOUT", "Schema catalog inspection timed out."};
    if (!top.error.isEmpty())
        return {{}, "CATALOG_ERROR", top.error.left(600)};

    QStringList collected;
    QStringList databases;
    auto pushUnique = [](QStringList &target, const QString &value) {
        if (!value.isEmpty() && !target.contains(value))
            target.append(value);
    };

    for (const auto &node : top.nodes) {
        if (node.kind == "schema" || node.kind == "keyspace" || node.kind == "dataset") {
            pushUnique(collected, node.name);
        } else if (node.kind == "database") {
            pushUnique(databases, node.name);
        } else if (node.kind == "schemas" || node.kind == "databases") {
            const auto nested = loadCatalog(db, profile, node, cancel);
            if (!nested.cancelled && nested.error.isEmpty()) {
                for (const auto &child : nested.nodes) {
                    if (child.kind == "schema" || child.kind == "keyspace" || child.kind == "dataset")
                        pushUnique(collected, child.name);
                    else if (child.kind == "database")
                        pushUnique(databases, child.name);
                }
            }
        }
    }

    if (collected.isEmpty() && !databases.isEmpty()) {
        const QString targetDb = !profile.database.isEmpty() ? profile.database : databases.front();
        const auto dbIt = std::find_if(top.nodes.cbegin(), top.nodes.cend(), [&targetDb](const CatalogNode &node) {
            return node.kind == "database" && node.name == targetDb;
        });
        if (dbIt != top.nodes.cend()) {
            const auto dbChildren = loadCatalog(db, profile, *dbIt, cancel);
            if (!dbChildren.cancelled && dbChildren.error.isEmpty()) {
                for (const auto &child : dbChildren.nodes) {
                    if (child.kind == "schema" || child.kind == "keyspace" || child.kind == "dataset")
                        pushUnique(collected, child.name);
                    else if (child.kind == "schemas") {
                        const auto nested = loadCatalog(db, profile, child, cancel);
                        if (!nested.cancelled && nested.error.isEmpty())
                            for (const auto &s : nested.nodes)
                                if (s.kind == "schema" || s.kind == "keyspace" || s.kind == "dataset")
                                    pushUnique(collected, s.name);
                    }
                }
            }
        }
    }

    const QStringList &source = collected.isEmpty() ? databases : collected;
    QJsonArray names;
    bool truncated = top.truncated;
    for (const auto &name : source) {
        if (!schema.isEmpty() && name.compare(schema, Qt::CaseInsensitive) != 0)
            continue;
        if (!filter.isEmpty() && !name.contains(filter, Qt::CaseInsensitive))
            continue;
        if (names.size() == limit) {
            truncated = true;
            break;
        }
        names.append(name);
    }
    QJsonObject result{
        {"database", profile.database},
        {"schemas", names},
        {"truncated", truncated},
        {"currentSchema", schema.isEmpty() ? (collected.isEmpty() ? QJsonValue(profile.database) : QJsonValue(collected.front()))
                                           : QJsonValue(schema)}
    };
    if (!databases.isEmpty())
        result.insert("databases", QJsonArray::fromStringList(databases.mid(0, limit)));
    if (!schema.isEmpty())
        result.insert("requestedSchema", schema);
    return {result, {}, {}};
}

AgentToolResult readAgentSchemaCatalog(Database &db, DatabaseKind driver, const QString &schema,
                                       const QString &filter, int limit, const Cancellation &cancel) {
    const auto context = db.executeBound(
        "SELECT pg_catalog.current_database(), CASE WHEN pg_catalog.length($1::text) > 0 "
        "THEN (SELECT n.nspname FROM pg_catalog.pg_namespace n WHERE n.nspname::text = $1::text "
        "AND pg_catalog.has_schema_privilege(n.oid, 'USAGE')) ELSE pg_catalog.current_schema() END",
        {schema}, {1, 8192, 1024}, cancel);
    if (context.cancelled || cancel->load())
        return {{}, "TIMEOUT", "Schema catalog inspection timed out."};
    if (!context.error.isEmpty() || context.truncated || context.cellTruncated || context.rows.size() != 1)
        return {{}, "CATALOG_ERROR", "Could not read the database and schema context."};
    const auto database = context.rows.front().value(0).toString();
    const auto currentSchema = context.rows.front().value(1).toString();

    // Allow room for HighGo compatibility schemas excluded by the shared system-schema filter.
    const auto scanLimit = limit + 32;
    const auto catalog = db.executeBound(
        "SELECT n.nspname FROM pg_catalog.pg_namespace n "
        "WHERE pg_catalog.has_schema_privilege(n.oid, 'USAGE') AND n.nspname <> 'information_schema' "
        "AND pg_catalog.left(n.nspname::text, 3) <> 'pg_' "
        "AND (COALESCE(pg_catalog.length($1::text), 0) = 0 OR pg_catalog.lower(n.nspname::text) = pg_catalog.lower($1::text)) "
        "AND (COALESCE(pg_catalog.length($2::text), 0) = 0 OR pg_catalog.strpos(pg_catalog.lower(n.nspname::text), pg_catalog.lower($2::text)) > 0) "
        "ORDER BY (n.nspname::text = $1::text) DESC, n.nspname LIMIT $3::int",
        {schema, filter, scanLimit + 1}, {scanLimit, 64 * 1024, 1024}, cancel);
    if (catalog.cancelled || cancel->load())
        return {{}, "TIMEOUT", "Schema catalog inspection timed out."};
    if (database.isEmpty() || !catalog.error.isEmpty() || catalog.cellTruncated)
        return {{}, "CATALOG_ERROR", "Could not read schema names from the system catalog."};
    QJsonArray names;
    bool truncated = catalog.truncated;
    for (const auto &row : catalog.rows) {
        const auto name = row.value(0).toString();
        if (!agentPostgresUserSchema(driver, name))
            continue;
        if (names.size() == limit) {
            truncated = true;
            break;
        }
        names.append(name);
    }
    QJsonObject result{{"database", database}, {"schemas", names}, {"truncated", truncated},
        {"currentSchema", agentPostgresUserSchema(driver, currentSchema) ? QJsonValue(currentSchema) : QJsonValue::Null}};
    if (!schema.isEmpty())
        result.insert("requestedSchema", schema);
    return {result, {}, {}};
}

bool verifyAgentBaseTable(Database &db, const ConnectionProfile &profile, const QString &schema,
                          const QString &table, const Cancellation &cancel) {
    const bool postgres = agentUsesPostgresSql(profile.driver);
    const auto eligible = postgres ? postgresColumns(db, schema, table, cancel) : mysqlColumns(db, schema, table, cancel);
    if (eligible.isEmpty())
        return false;
    const auto total = db.executeBound(postgres ?
        "SELECT count(*) FROM pg_catalog.pg_attribute a JOIN pg_catalog.pg_class c ON c.oid=a.attrelid "
        "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
        "WHERE n.nspname=$1 AND c.relname=$2 AND a.attnum>0 AND NOT a.attisdropped" :
        "SELECT COUNT(*) FROM information_schema.columns WHERE BINARY table_schema=BINARY ? AND BINARY table_name=BINARY ?",
        {schema, table}, {1, 4096, 256}, cancel);
    return !total.cancelled && total.error.isEmpty() &&
           total.rows.value(0).value(0).toInt() == eligible.size();
}

QJsonObject agentSelectProperties() {
    const QJsonObject identifier{{"type", "string"}, {"maxLength", 256}};
    const auto makeObject = [](const QJsonObject &properties, const QJsonArray &required) {
        return QJsonObject{{"type", "object"}, {"properties", properties}, {"required", required},
                           {"additionalProperties", false}};
    };
    const auto array = [](const QJsonObject &items, int maximum) {
        return QJsonObject{{"type", "array"}, {"items", items}, {"maxItems", maximum}};
    };
    const auto choices = [](const QJsonArray &values) {
        return QJsonObject{{"type", "string"}, {"enum", values}};
    };
    return {
        {"columns", array(identifier, 32)},
        {"metrics", array(makeObject({{"function", choices({"count", "sum", "avg", "min", "max"})},
                                      {"column", identifier}, {"alias", identifier}}, {"function"}), 8)},
        {"groupBy", array(makeObject({{"column", identifier}, {"transform", choices({"identity", "date"})},
                                      {"alias", identifier}}, {"column"}), 8)},
        {"where", array(makeObject({{"column", identifier},
                                    {"op", choices({"eq", "ne", "gt", "gte", "lt", "lte", "like", "is_null", "not_null"})},
                                    {"value", QJsonObject{{"type", QJsonArray{"string", "number", "boolean"}}}}},
                                    {"column", "op"}), 16)},
        {"orderBy", array(makeObject({{"key", identifier}, {"direction", choices({"asc", "desc"})}}, {"key"}), 8)}
    };
}

AgentToolResult sampleAgentTableWithMasking(Database &db, const ConnectionProfile &profile,
                                            const QJsonObject &args, const Cancellation &cancel,
                                            bool inSession, const PiiMaskingConfig *masking) {
    const auto kind = profile.driver;
    const bool strict = agentUsesStrictServerSelect(kind) || kind == DatabaseKind::SQLite;
    const bool sqlite = kind == DatabaseKind::SQLite;
    const bool postgres = agentUsesPostgresSql(kind);
    const QString table = args.value("object").toString();
    QString schema = args.value("schema").toString();
    if (strict) {
        if (schema.isEmpty())
            schema = sqlite ? QString("main") : postgres ? QString("public") : profile.database;
        if ((sqlite && schema != "main") || (!sqlite && !postgres && schema != profile.database) ||
            (postgres && !agentPostgresUserSchema(kind, schema)))
            return error("SCOPE_DENIED", "Select a user schema in the authorized database.");
    }

    TableSelect select;
    if (!buildSelect(args, kind, select))
        return error("INVALID_SELECT", "Provide named columns or metrics and valid filters, grouping, and order options.");

    if (strict && !sqlite) {
        if (!inSession) {
            const auto transaction = db.execute(postgres ? "BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY" :
                                                          "START TRANSACTION READ ONLY", {}, cancel);
            if (transaction.cancelled || !transaction.error.isEmpty())
                return error("READ_ONLY_REQUIRED", "Could not start a server-side read-only transaction.");
            if (postgres) {
                const auto scope = db.execute("SET LOCAL search_path = pg_catalog", {}, cancel);
                if (scope.cancelled || !scope.error.isEmpty())
                    return error("SCOPE_DENIED", "Could not isolate the PostgreSQL function search path.");
            }
        }
        const auto available = postgres ? postgresColumns(db, schema, table, cancel) :
                                         mysqlColumns(db, profile.database, table, cancel);
        if (available.isEmpty())
            return error("TABLE_NOT_SAMPLEABLE", "The table is not available for sampling. Select a supported base table and review column access.");
        for (const auto &column : std::as_const(select.columns))
            if (!available.contains(column))
                return error("COLUMN_NOT_SAMPLEABLE", "One of the requested columns is unavailable for sampling.");
    } else if (!strict) {
        if (!schema.isEmpty()) {
            try {
                applyQuerySchema(db, profile, schema, cancel);
            } catch (const std::exception &) {
                // Drivers without independent session schema switching qualify object names directly.
            }
        }
        if (schema.isEmpty()) {
            try {
                const auto snapshot = collectMetadata(db, profile, schema, cancel);
                for (const auto &obj : snapshot.objects) {
                    if (obj.name == table && (obj.kind == "table" || obj.kind == "view" ||
                                              obj.kind == "materializedView" || obj.kind == "materialized_view" ||
                                              obj.kind == "foreignTable")) {
                        schema = obj.schema;
                        break;
                    }
                }
            } catch (const std::exception &) {
                // Metadata catalog optional; fall back to unqualified or connection database name.
            }
        }
    }

    const auto rowLimit = args.value("limit").toInt(20);
    const QString targetName = schema.isEmpty()
        ? quoteAgentCatalogIdentifier(table, kind)
        : (postgres ? QStringLiteral("ONLY ") : QString()) + quoteAgentCatalogIdentifier(schema, kind) + '.' +
              quoteAgentCatalogIdentifier(table, kind);
    const int fetchLimit = rowLimit + 1;
    QString sql;
    if (usesTopLimit(kind))
        sql = QStringLiteral("SELECT TOP %1 %2 FROM %3").arg(QString::number(fetchLimit), select.select.join(", "), targetName);
    else if (usesFirstLimit(kind))
        sql = QStringLiteral("SELECT FIRST %1 %2 FROM %3").arg(QString::number(fetchLimit), select.select.join(", "), targetName);
    else
        sql = QStringLiteral("SELECT %1 FROM %2").arg(select.select.join(", "), targetName);
    if (!select.predicates.isEmpty())
        sql += " WHERE " + select.predicates.join(" AND ");
    if (!select.grouping.isEmpty())
        sql += " GROUP BY " + select.grouping.join(", ");
    if (!select.order.isEmpty())
        sql += " ORDER BY " + select.order.join(", ");
    if (usesFetchFirstLimit(kind))
        sql += QStringLiteral(" FETCH FIRST %1 ROWS ONLY").arg(fetchLimit);
    else if (!usesTopLimit(kind) && !usesFirstLimit(kind))
        sql += QStringLiteral(" LIMIT %1").arg(fetchLimit);

    const QueryLimits limits{rowLimit, 128 * 1024, 4096};
    QueryResult result;
    if (sqlite) {
        result = db.executeAgentRead(sql, limits, cancel, select.values);
    } else if (select.values.isEmpty()) {
        result = db.execute(sql, limits, cancel);
    } else {
        try {
            result = db.executeBound(sql, select.values, limits, cancel);
        } catch (const std::exception &) {
            result = db.execute(inlineBoundValues(sql, select.values, kind), limits, cancel);
        }
    }
    // The caller owns a short-lived connection. Its destruction closes the read-only transaction.
    if (result.cancelled || cancel->load())
        return error("TIMEOUT", "Table sampling exceeded its time limit.");
    if (!result.error.isEmpty())
        return error("SAMPLE_FAILED", strict ? QStringLiteral("Table sampling failed. Check the exact names and SELECT privileges.")
                                             : result.error.left(600));
    auto data = agentResultData(result, masking);
    data.insert("sql", sql);
    data.insert("parameters", select.parameters);
    return {data, {}, {}};
}

AgentToolResult sampleAgentTable(Database &db, const ConnectionProfile &profile,
                                 const QJsonObject &args, const Cancellation &cancel, bool inSession) {
    return sampleAgentTableWithMasking(db, profile, args, cancel, inSession, nullptr);
}
}
