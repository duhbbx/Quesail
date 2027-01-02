#include "quesail/intersystems.hpp"
#include "quesail/i18n.hpp"
#include "dremio.hpp"
#include "quesail/kyuubi_backend.hpp"
#include "quesail/olap_external_catalog.hpp"
#include "quesail/query_context.hpp"
#include "quesail/catalog.hpp"
#include "quesail/spark_catalog.hpp"
#include <QRegularExpression>
namespace quesail {
QString postgresSchemaSearchPathSql(DatabaseKind driver, const QString& schema) {
    // HighGo Oracle mode can change the case of an ordinary quoted name.
    const auto identifierKind = driver == DatabaseKind::HighGo ? DatabaseKind::IvorySql : driver;
    // Never append ", pg_catalog" after the selected schema: PostgreSQL/Greenplum search
    // pg_catalog implicitly first, whereas placing it after the user schema allows user objects
    // such as dev.date to shadow built-in types like DATE during ::DATE casts.
    return QStringLiteral("SET search_path TO ") + quoteIdentifier(schema, identifierKind);
}

QString formatSessionSchemaSwitchSql(DatabaseKind driver, const QString& schema, const QString& database) {
    const QString s = schema.trimmed();
    const QString db = database.trimmed();
    if (s.isEmpty() || s.size() > 512 || s.contains(QChar(0)))
        return {};
    if (isMySqlFamily(driver))
        return QStringLiteral("USE ") + quoteIdentifier(s, driver);
    if (isAnalyticalMySql(driver)) {
        const auto ref = parseOlapCatalogDatabase(s);
        if (!ref.catalog.isEmpty() && ref.database.isEmpty())
            return buildOlapSwitchCatalogSql(driver, ref.catalog);
        const QString cat = !ref.catalog.isEmpty() ? ref.catalog : parseOlapCatalogDatabase(db).catalog;
        const QString targetDb = !ref.database.isEmpty() ? ref.database : s;
        return buildOlapUseDatabaseSql(driver, cat, targetDb);
    }
    if (driver == DatabaseKind::Cache || isSpanner(driver) || driver == DatabaseKind::SQLite ||
        usesRemoteSqliteDialect(driver) || driver == DatabaseKind::SQLServer ||
        driver == DatabaseKind::Firebird || driver == DatabaseKind::Unknown)
        return {};
    if (driver == DatabaseKind::Iris) {
        QString name = s;
        name.replace(QLatin1Char('\''), QStringLiteral("''"));
        return QStringLiteral("SET OPTION DEFAULT_SCHEMA = '") + name + QLatin1Char('\'');
    }
    if (driver == DatabaseKind::DuckDb) {
        if (db.isEmpty())
            return QStringLiteral("SET schema = ") + quoteIdentifier(s, driver);
        return QStringLiteral("USE ") + quoteIdentifier(db, driver) + QLatin1Char('.') + quoteIdentifier(s, driver);
    }
    if (isTrinoFamily(driver)) {
        if (db.isEmpty())
            return {};
        return QStringLiteral("USE ") + quoteIdentifier(db, driver) + QLatin1Char('.') + quoteIdentifier(s, driver);
    }
    if (driver == DatabaseKind::Snowflake || driver == DatabaseKind::DatabricksSql) {
        if (db.isEmpty())
            return QStringLiteral("USE SCHEMA ") + quoteIdentifier(s, driver);
        return QStringLiteral("USE SCHEMA ") + quoteIdentifier(db, driver) + QLatin1Char('.') + quoteIdentifier(s, driver);
    }
    if (isHiveThrift(driver) || usesTranswarpWarehouse(driver) || driver == DatabaseKind::Impala ||
        driver == DatabaseKind::Phoenix)
        return QStringLiteral("USE ") + quoteIdentifier(s, driver);
    if (driver == DatabaseKind::Exasol)
        return QStringLiteral("OPEN SCHEMA ") + quoteIdentifier(s, driver);
    if (driver == DatabaseKind::Vertica)
        return QStringLiteral("SET SEARCH_PATH TO ") + quoteIdentifier(s, driver);
    if (driver == DatabaseKind::Oscar) {
        QString sql = QStringLiteral("SET search_path TO ") + quoteIdentifier(s, driver);
        if (s != QLatin1String("PUBLIC"))
            sql += QStringLiteral(", \"PUBLIC\"");
        return sql;
    }
    if (usesPostgresCompatibleSql(driver) || isStreamingSql(driver) || isDistributedPostgres(driver) ||
        usesPostgresCatalogDdl(driver) || driver == DatabaseKind::Doltgres || driver == DatabaseKind::Redshift)
        return postgresSchemaSearchPathSql(driver, s);
    if (usesJdbcCatalog(driver) || driver == DatabaseKind::Dameng || driver == DatabaseKind::SunDb ||
        driver == DatabaseKind::XuguDb || driver == DatabaseKind::SapHana || driver == DatabaseKind::Db2 ||
        driver == DatabaseKind::Derby || isH2Family(driver) || driver == DatabaseKind::HsqlDb)
        return QStringLiteral("SET SCHEMA ") + quoteIdentifier(s, driver);
    if (usesOracleSql(driver) || driver == DatabaseKind::YashanDb)
        return QStringLiteral("ALTER SESSION SET CURRENT_SCHEMA = ") + quoteIdentifier(s, driver);
    return {};
}

void applyQuerySchema(Database& db,const ConnectionProfile& profile,const QString& schema,const Cancellation& token){
    if(schema.isEmpty())return;
    if (isGenericJdbc(profile.driver)) {
        if (schema.size()>512 || schema.contains(QChar::Null))
            throw std::runtime_error("Schema 名称无效。");
        auto current=db.jdbcMetadata(JdbcMetadata::CurrentSchema,{}, {},{1,4096,1024},token);
        if (current.cancelled || token->load()) throw std::runtime_error("Schema 切换已停止。");
        if (!current.error.isEmpty()) throw std::runtime_error(current.error.toStdString());
        if (current.rows.value(0).value(0).toString()!=schema)
            db.setQuerySchema(schema,token);
        current=db.jdbcMetadata(JdbcMetadata::CurrentSchema,{}, {},{1,4096,1024},token);
        if (current.cancelled || token->load()) throw std::runtime_error("Schema 切换已停止。");
        if (current.truncated || current.cellTruncated || !current.error.isEmpty() ||
            current.rows.value(0).value(0).toString()!=schema)
            throw std::runtime_error("JDBC 未确认所选 Schema。请在查询中使用完整限定名。");
        return;
    }
    if (profile.driver==DatabaseKind::BigQuery) {
        db.setQuerySchema(schema,token);
        return;
    }
    if (isSpanner(profile.driver))
        throw std::runtime_error("请在 SQL 中使用 Schema 限定名称");
    if(schema.size()>512 || schema.contains(QChar(0)))throw std::runtime_error("Schema 名称无效");
    if(profile.http.enabled)throw std::runtime_error("HTTP 隧道不保留会话，不能切换默认 Schema；请使用 Schema 限定名称");
    QString sql;
    if (profile.driver==DatabaseKind::Cache) {
        // Caché only exposes instance and namespace default-schema settings.
        // SQL generated for this driver qualifies its object names explicitly.
        return;
    }
    if (profile.driver==DatabaseKind::Iris) {
        auto name=schema;
        name.replace("'","''");
        sql="SET OPTION DEFAULT_SCHEMA = '"+name+"'";
    } else if (isStreamingSql(profile.driver)) {
        const auto command=profile.driver==DatabaseKind::RisingWave ?
            "SELECT 1 FROM rw_catalog.rw_schemas WHERE name=$1" :
            "SELECT 1 FROM mz_catalog.mz_schemas s LEFT JOIN mz_catalog.mz_databases d ON s.database_id=d.id"
            " WHERE (d.name=current_database() OR s.database_id IS NULL) AND s.name=$1";
        const auto found=db.executeBound(command,{schema},{2,8192,1024},token);
        if (found.cancelled || token->load()) throw std::runtime_error("Schema 切换已停止");
        if (!found.error.isEmpty()) throw std::runtime_error(found.error.toStdString());
        if (found.rows.size()!=1) throw std::runtime_error("Schema 不存在或不可见");
        sql=postgresSchemaSearchPathSql(profile.driver,schema);
    } else if(usesNativePostgres(profile.driver)){
        auto checked=db.executeBound("SELECT 1 FROM pg_namespace WHERE nspname=$1 AND has_schema_privilege(oid,'USAGE')",{schema},{},token);
        if(!checked.error.isEmpty())throw std::runtime_error(checked.error.toStdString());
        if(checked.cancelled || token->load())throw std::runtime_error("Schema 切换已停止");
        if(checked.rows.isEmpty())throw std::runtime_error("Schema 不存在或没有 USAGE 权限");
        sql=postgresSchemaSearchPathSql(profile.driver,schema);
    }else if(profile.driver==DatabaseKind::DuckDb) {
        const auto database = db.execute("SELECT current_database()", {}, token);
        if(!database.error.isEmpty())throw std::runtime_error(database.error.toStdString());
        if(database.cancelled || token->load())throw std::runtime_error("Schema 切换已停止");
        const auto catalog = database.rows.value(0).value(0).toString();
        if(catalog.isEmpty())throw std::runtime_error("无法读取 DuckDB Catalog");
        sql="USE "+quoteIdentifier(catalog,profile.driver)+'.'+quoteIdentifier(schema,profile.driver);
    }else if(profile.driver==DatabaseKind::Ignite2 || profile.driver==DatabaseKind::Ignite3 || isCqlFamily(profile.driver)) {
        if (profile.driver==DatabaseKind::Ignite2) {
            const auto exists=db.executeBound("SELECT SCHEMA_NAME FROM SYS.SCHEMAS WHERE SCHEMA_NAME=?",
                {schema},{1,8192,512},token);
            if (exists.cancelled || token->load()) throw std::runtime_error("Ignite 2 Schema 切换已停止。");
            if (!exists.error.isEmpty()) throw std::runtime_error(exists.error.toStdString());
            if (exists.rows.isEmpty()) throw std::runtime_error("Ignite 2 Schema 不存在。");
        }
        db.setQuerySchema(schema,token);
        return;
    }else if(profile.driver==DatabaseKind::Dremio) {
        CatalogNode scope;
        scope.schema=schema;
        sql="USE "+dremioObjectName(scope);
    }else if(isTrinoFamily(profile.driver)) {
        if(profile.database.isEmpty())throw std::runtime_error("请先选择 Catalog，再切换 Schema");
        sql="USE "+quoteIdentifier(profile.database,profile.driver)+'.'+quoteIdentifier(schema,profile.driver);
    }else if(profile.driver==DatabaseKind::Snowflake || profile.driver==DatabaseKind::DatabricksSql) {
        if (profile.database.isEmpty()) throw std::runtime_error("请先选择数据库或 Catalog。");
        sql="USE SCHEMA "+quoteIdentifier(profile.database,profile.driver)+'.'+quoteIdentifier(schema,profile.driver);
    }else if(usesSparkObjectDialect(profile.driver)) {
        if (!kyuubiSparkSession(db,profile,token))
            throw std::runtime_error("当前 Kyuubi 后端不支持 Spark Schema 切换。");
        CatalogNode context;
        context.kind="schema";
        context.schema=schema;
        sql="USE "+sparkNamespaceSql(profile,context);
    }else if(isAnalyticalMySql(profile.driver)) {
        const auto ref = parseOlapCatalogDatabase(schema);
        if (!ref.catalog.isEmpty() && ref.database.isEmpty())
            sql = buildOlapSwitchCatalogSql(profile.driver, ref.catalog);
        else {
            const QString cat = !ref.catalog.isEmpty() ? ref.catalog : parseOlapCatalogDatabase(profile.database).catalog;
            sql = buildOlapUseDatabaseSql(profile.driver, cat, !ref.database.isEmpty() ? ref.database : schema);
        }
    }else if(isHiveThrift(profile.driver) || usesTranswarpWarehouse(profile.driver) || profile.driver==DatabaseKind::Impala || profile.driver==DatabaseKind::Phoenix) {
        sql="USE "+quoteIdentifier(schema,profile.driver);
    }else if(profile.driver==DatabaseKind::Exasol) {
        sql="OPEN SCHEMA "+quoteIdentifier(schema,profile.driver);
    }else if(profile.driver==DatabaseKind::Vertica) {
        sql="SET SEARCH_PATH TO "+quoteIdentifier(schema,profile.driver);
    }else if(profile.driver==DatabaseKind::Oscar) {
        sql="SET search_path TO "+quoteIdentifier(schema,profile.driver);
        // OSCAR maintenance DDL resolves DBMS_JOB through the current search path.
        if (schema!="PUBLIC") sql+=", \"PUBLIC\"";
    }else if(usesPostgresCompatibleSql(profile.driver) || profile.driver==DatabaseKind::Redshift)sql=postgresSchemaSearchPathSql(profile.driver,schema);
    else if(usesJdbcCatalog(profile.driver) || profile.driver==DatabaseKind::Dameng || profile.driver==DatabaseKind::SunDb || profile.driver==DatabaseKind::XuguDb || profile.driver==DatabaseKind::SapHana)sql="SET SCHEMA "+quoteIdentifier(schema,profile.driver);
    else if(usesOracleSql(profile.driver) || profile.driver==DatabaseKind::YashanDb)sql="ALTER SESSION SET CURRENT_SCHEMA = "+quoteIdentifier(schema,profile.driver);
    else throw std::runtime_error("此数据库不支持独立的会话 Schema 切换");
    auto result=db.execute(sql,{},token);
    if(!result.error.isEmpty())throw std::runtime_error(result.error.toStdString());
    if(result.cancelled || token->load())throw std::runtime_error("Schema 切换已停止");
}

SessionContextDrift detectSessionContextDrift(const SessionContextState &expected,
                                              const SessionContextState &actual,
                                              DatabaseKind kind) {
    SessionContextDrift drift;
    const bool caseInsensitive = isMySqlFamily(kind) || kind == DatabaseKind::SQLServer ||
                                 kind == DatabaseKind::SQLite || usesRemoteSqliteDialect(kind);
    const Qt::CaseSensitivity cs = caseInsensitive ? Qt::CaseInsensitive : Qt::CaseSensitive;

    const QString expDb = expected.database.trimmed();
    const QString actDb = actual.database.trimmed();
    if (!expDb.isEmpty() && !actDb.isEmpty() && expDb.compare(actDb, cs) != 0)
        drift.databaseChanged = true;

    const QString expSchema = expected.schema.trimmed();
    const QString actSchema = actual.schema.trimmed();
    if (!expSchema.isEmpty() && !actSchema.isEmpty() && expSchema.compare(actSchema, cs) != 0)
        drift.schemaChanged = true;

    QStringList parts;
    if (drift.databaseChanged)
        parts << quesail::trText(QStringLiteral("当前库已从 %1 变更为 %2")).arg(expDb, actDb);
    if (drift.schemaChanged)
        parts << quesail::trText(QStringLiteral("当前 Schema 已从 %1 变更为 %2")).arg(expSchema, actSchema);
    drift.summary = parts.join(QStringLiteral("；"));
    return drift;
}

QString expandSqlMacroTemplate(const QString &templateSql,
                               const SqlMacroContext &ctx,
                               QString *error) {
    if (templateSql.trimmed().isEmpty()) {
        if (error)
            *error = QStringLiteral("宏模板不能为空。");
        return {};
    }

    static const QRegularExpression placeholderRe(
        QStringLiteral(R"(\$\{(selection|database|schema|table)\}|\$SELECTION\$)"),
        QRegularExpression::CaseInsensitiveOption);

    QString out;
    out.reserve(templateSql.size() + 64);
    int lastPos = 0;
    auto it = placeholderRe.globalMatch(templateSql);
    while (it.hasNext()) {
        const QRegularExpressionMatch match = it.next();
        out.append(templateSql.mid(lastPos, match.capturedStart() - lastPos));
        const QString captured = match.captured(1).trimmed().toLower();
        const QString key = captured.isEmpty() ? QStringLiteral("selection") : captured;

        QString val;
        QString label;
        if (key == QLatin1String("selection")) {
            val = ctx.selection.trimmed();
            label = QStringLiteral("${selection}");
        } else if (key == QLatin1String("database")) {
            val = ctx.database.trimmed();
            label = QStringLiteral("${database}");
        } else if (key == QLatin1String("schema")) {
            val = ctx.schema.trimmed();
            label = QStringLiteral("${schema}");
        } else if (key == QLatin1String("table")) {
            val = ctx.table.trimmed();
            label = QStringLiteral("${table}");
        }

        if (val.isEmpty()) {
            if (error)
                *error = quesail::trText(QStringLiteral("宏模板缺少必需上下文参数：%1。")).arg(label);
            return {};
        }
        out.append(val);
        lastPos = match.capturedEnd();
    }
    out.append(templateSql.mid(lastPos));
    return out;
}

ContextTransferResult resolveContextAfterDataSourceSwitch(
    const SessionContextState &previousContext,
    const QStringList &targetAvailableDatabases,
    const QStringList &targetAvailableSchemas,
    const SessionContextState &targetDefaults) {
    ContextTransferResult res;
    auto findMatch = [](const QString &wanted, const QStringList &choices) -> QString {
        const QString w = wanted.trimmed();
        if (w.isEmpty())
            return {};
        for (const QString &c : choices) {
            if (c.trimmed().compare(w, Qt::CaseInsensitive) == 0)
                return c.trimmed();
        }
        return {};
    };

    const QString matchedDb = findMatch(previousContext.database, targetAvailableDatabases);
    if (!matchedDb.isEmpty()) {
        res.database = matchedDb;
        res.preservedDatabase = true;
    } else {
        res.database = targetDefaults.database.trimmed();
    }

    const QString matchedSchema = findMatch(previousContext.schema, targetAvailableSchemas);
    if (!matchedSchema.isEmpty()) {
        res.schema = matchedSchema;
        res.preservedSchema = true;
    } else {
        res.schema = targetDefaults.schema.trimmed();
    }
    return res;
}
}
