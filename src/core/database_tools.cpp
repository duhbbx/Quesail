#include "dameng_utils.hpp"
#include "quesail/intersystems.hpp"
#include "quesail/i18n.hpp"
#include "quesail/materialize.hpp"
#include "dremio.hpp"
#include "hsql_objects.hpp"
#include "quesail/kwdb.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/olap_external_catalog.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/spanner.hpp"
#include "quesail/risingwave.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/kylin_catalog.hpp"
#include "quesail/transwarp_catalog.hpp"
#include "quesail/kyuubi_backend.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/source_design.hpp"
#include "quesail/query_context.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql_editor_helpers.hpp"
#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include "quesail/tdengine.hpp"
#include "quesail/iotdb.hpp"
#include "quesail/cnosdb.hpp"
#include "quesail/er_model.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include "quesail/hive_catalog.hpp"
#include "quesail/spark_catalog.hpp"
#include "quesail/impala_catalog.hpp"
#include "quesail/manticore.hpp"
#include "quesail/access.hpp"
#include "table_design_internal.hpp"
#include "database_search_internal.hpp"
#include "quesail/vector_service.hpp"
#include "jdbc_catalog.hpp"

#include <QRegularExpression>
#include <QMap>
#include <QJsonDocument>
#include <QSet>
#include <algorithm>

namespace quesail {
namespace {
using K = DatabaseKind;
constexpr int maxRelations = 20000;

QRegularExpression searchRegex(const QString& pattern, bool caseSensitive = false) {
    // Bound the work per value during a scan, including on engines with JIT support.
    QRegularExpression::PatternOptions options = QRegularExpression::UseUnicodePropertiesOption;
    if (!caseSensitive)
        options |= QRegularExpression::CaseInsensitiveOption;
    return QRegularExpression("(*NO_JIT)(*LIMIT_MATCH=10000)(*LIMIT_DEPTH=1000)" + pattern, options);
}

void require(bool condition, const QString& message) {
    if (!condition) design::fail(message);
}

QueryResult read(Database& db, const QString& sql, const Cancellation& cancel, int maxRows = 1) {
    QueryLimits limits;
    limits.maxRows = maxRows;
    auto result = db.execute(sql, limits, cancel);
    require(!result.cancelled && !cancel->load(), "操作已停止");
    require(result.error.isEmpty(), result.error);
    require(!result.truncated && !result.cellTruncated, "数据库目录结果超过读取上限");
    return result;
}

QStringList databaseSchemas(Database& db, const ConnectionProfile& profile, QString schema,
                            const Cancellation& cancel) {
    if (!schema.isEmpty()) return {schema};
    if (profile.driver==K::Hive) return {profile.database.isEmpty() ? QString("default") : profile.database};
    if (profile.driver==K::Snowflake || profile.driver==K::DatabricksSql || usesSparkObjectDialect(profile.driver)) {
        CatalogNode scope;
        scope.kind="database";
        scope.database=usesSparkObjectDialect(profile.driver) && profile.sparkJdbcSchema.isNull() ? QString("spark_catalog") : profile.database;
        const auto result=loadCatalog(db,profile,scope,cancel);
        require(result.error.isEmpty(),result.error);
        require(!result.truncated,"请选择一个 Schema。");
        QStringList schemas;
        for (const auto& node:result.nodes)
            if (!isSystemCatalogNode(profile.driver,node)) schemas<<node.name;
        return schemas;
    }
    if (!usesNativePostgres(profile.driver) && profile.driver != K::SQLServer)
        return {QString{}};

    const auto query = usesNativePostgres(profile.driver)
        ? "SELECT schema_name FROM information_schema.schemata WHERE schema_name <> 'information_schema' "
          "AND left(schema_name, 3) <> 'pg_' ORDER BY schema_name"
        : "SELECT name FROM sys.schemas WHERE name NOT IN ('sys','INFORMATION_SCHEMA') "
          "AND schema_id < 16384 ORDER BY name";
    QStringList names;
    for (const auto& row : read(db, query, cancel, 4096).rows)
        names << row.value(0).toString();
    return names;
}

QVector<TableDefinition> inventory(Database& db, const ConnectionProfile& profile,
                                   const QString& schema, bool views, const Cancellation& cancel) {
    QVector<TableDefinition> relations;
    for (const auto& name : databaseSchemas(db, profile, schema, cancel)) {
        er::ImportOptions options;
        options.schema = name;
        options.includeViews = views;
        auto imported = er::reverse(db, profile, options, cancel);
        require(relations.size() + imported.project.entities.size() <= maxRelations,
                        "对象超过 20000 个，请选择单个 Schema 或缩小范围");
        for (auto& entity : imported.project.entities)
            relations.push_back(std::move(entity.table));
    }
    return relations;
}

QString qualified(const CatalogNode& node, K driver) {
    if (driver==K::ManticoreSearch) return manticoreTableName(node);
    if (driver==K::Tdengine) return tdengineName(node);
    if (driver==K::CnosDb) return cnosDbName(node);
    if (driver==K::KwDb) return kwdbQualifiedName(node);
    if (driver==K::Access) return accessTableName(node);
    if (driver==K::BigQuery) {
        ConnectionProfile profile;
        profile.database=node.database;
        return bigQueryRelationName(profile,node);
    }
    if (driver==K::Kylin) return kylinQualifiedName(node);
    if (usesTranswarpWarehouse(driver)) return transwarpQualifiedName({},node);
    if (driver==K::Snowflake) return snowflakeQualifiedName({},node);
    if (driver==K::DatabricksSql) return databricksQualifiedName({},node);
    if (usesSparkObjectDialect(driver)) return sparkQualifiedName({},node);
    if (driver==K::Impala) return impalaQualifiedName({},node);
    const auto prefix = isMySqlFamily(driver) || isAnalyticalMySql(driver) || driver == K::ClickHouse ? node.database : node.schema;
    return (prefix.isEmpty() ? QString{} : quoteIdentifier(prefix, driver) + ".") +
           quoteIdentifier(node.object, driver);
}

bool searchable(const QString& declaredType, K driver) {
    const auto type = declaredType.toUpper();
    if (isSpanner(driver)) {
        TableColumn column;
        column.type=declaredType;
        return driver==K::SpannerPostgres ? spannerPostgresScalarColumn(column) && type!="BYTEA" :
            spannerScalarColumn(column) && !type.startsWith("BYTES");
    }
    if (driver==K::BigQuery) return !type.startsWith("ARRAY<") && !type.startsWith("STRUCT<") && type!="BYTES";
    if (driver==K::Access) return !QStringList{"OLE","BLOB","COMPLEX_TYPE","ATTACHMENT","OTHER"}.contains(type.section('(',0,0));
    if (driver==K::ManticoreSearch) return !QStringList{"MULTI","MULTI64","FLOAT_VECTOR"}.contains(type);
    if (driver==K::Snowflake) return !QStringList{"BINARY","VARBINARY","VECTOR"}.contains(type.section('(',0,0));
    if (isCqlFamily(driver) && QStringList{"ASCII","COUNTER","VARINT","TIMEUUID","DURATION"}.contains(type)) return true;
    if (driver == K::SQLite) return !type.contains("BLOB");
    if (driver == K::ClickHouse) return !type.contains("AGGREGATEFUNCTION");
    if (driver == K::DuckDb) return !type.contains("BLOB") && !type.contains("BITSTRING");
    static const QRegularExpression scalar(
        R"(^(?:[N]?CHAR\w*|[N]?VARCHAR\w*|TINYTEXT|MEDIUMTEXT|LONGTEXT|[N]?TEXT|CLOB|NCLOB|STRING|VARCHAR2|NVARCHAR2|HUGEINT|UHUGEINT|UBIGINT|UINTEGER|USMALLINT|UTINYINT|INT8|INT16|INT32|INT64|INT128|UINT8|UINT16|UINT32|UINT64|UINT128|FLOAT32|FLOAT64|DECIMAL32|DECIMAL64|DECIMAL128|INET|INTERVAL|UUID|UNIQUEIDENTIFIER|CITEXT|ENUM|SET|UROWID|ROWID|JSONB?|DATE|TIME\w*|SMALLDATETIME|DATETIME\w*|INT\w*|BIGINT|MEDIUMINT|SMALLINT|TINYINT|DECIMAL|NUMERIC|NUMBER|FLOAT|REAL|DOUBLE\w*|BINARY_FLOAT|BINARY_DOUBLE|MONEY|SMALLMONEY|BOOL\w*|BIT)(?:\b|\())");
    return scalar.match(type).hasMatch();
}

QString dataPredicate(const TableColumn& column, K driver, const DatabaseSearchRequest& request) {
    const auto name = quoteIdentifier(column.name, driver);
    const auto type = driver == K::SQLServer ? "NVARCHAR(MAX)" :
                      isMySqlFamily(driver) ? "CHAR CHARACTER SET utf8mb4" :
                      (isAnalyticalMySql(driver) || driver==K::DatabricksSql || driver==K::Hive || usesSparkObjectDialect(driver) || driver==K::Impala) ? "STRING" : driver == K::ClickHouse ? "String" :
                      usesOracleSql(driver) || usesSchemaOnlyJdbc(driver) ? "VARCHAR2(4000)" :
                      (driver == K::Db2 || driver==K::Derby) ? "VARCHAR(32672)" : driver==K::HsqlDb ? "VARCHAR(32768)" : isH2Family(driver) ? "VARCHAR" : "TEXT";
    const bool lob = usesOracleSql(driver) &&
        (column.type.compare("CLOB", Qt::CaseInsensitive) == 0 ||
         column.type.compare("NCLOB", Qt::CaseInsensitive) == 0);
    const QString rawValue = lob ? name : "CAST(" + name + " AS " + type + ")";
    const QString rawLiteral = (driver==K::Hive || usesSparkObjectDialect(driver) || driver==K::Impala) ? hiveSqlLiteral(request.text)
        : driver==K::DatabricksSql ? databricksLiteral(request.text)
        : driver==K::Snowflake ? snowflakeLiteral(request.text)
        : search_detail::literal(request.text, driver);
    QString value;
    QString needle;
    if (!request.caseSensitive) {
        value = "LOWER(" + rawValue + ")";
        needle = "LOWER(" + rawLiteral + ")";
    } else if (isMySqlFamily(driver)) {
        value = rawValue + " COLLATE utf8mb4_bin";
        needle = "CAST(" + rawLiteral + " AS CHAR CHARACTER SET utf8mb4) COLLATE utf8mb4_bin";
    } else if (driver == K::SQLServer) {
        value = rawValue + " COLLATE Latin1_General_BIN2";
        needle = "CAST(" + rawLiteral + " AS NVARCHAR(MAX)) COLLATE Latin1_General_BIN2";
    } else {
        value = rawValue;
        needle = rawLiteral;
    }
    QString predicate;
    if (request.mode == DatabaseSearchMode::Exact) {
        predicate = lob ? "DBMS_LOB.COMPARE(" + value + ", TO_CLOB(" + needle + ")) = 0"
                        : value + " = " + needle;
    } else {
        const auto position = (isMySqlFamily(driver) || isAnalyticalMySql(driver) ? "LOCATE(" + needle + "," + value
            : driver == K::SQLServer ? "CHARINDEX(" + needle + "," + value
            : driver==K::RisingWave ? "POSITION("+needle+" IN "+value
            : (driver==K::Materialize || usesPostgresCompatibleSql(driver)) ? "STRPOS(" + value + "," + needle
            : driver == K::ClickHouse ? "position(" + value + "," + needle
            : driver==K::Snowflake ? "POSITION("+needle+","+value
            : "INSTR(" + value + "," + needle) + ")";
        predicate = position + (request.mode == DatabaseSearchMode::StartsWith ? " = 1" : " > 0");
    }
    if (driver == K::SQLite)
        return "(typeof(" + name + ") <> 'blob' AND " + predicate + ")";
    return predicate;
}

QString optionName(const QString& value) {
    static const QRegularExpression valid(QStringLiteral("\\A[A-Za-z0-9_]+\\z"));
    require(valid.match(value).hasMatch(), "字符集或排序规则名称无效");
    return value;
}

bool isOceanBaseSystemNamespace(const QString& name) {
    static const QSet<QString> known{"oceanbase", "__recyclebin", "sys", "lbacsys",
        "oraauditor", "sys_external_tbs", "ocs", "information_schema", "mysql", "performance_schema", "__public"};
    return known.contains(name.toCaseFolded());
}

bool isSystemSchema(K driver, const QString& schema) {
    if (isGenericJdbc(driver)) {
        const auto name=schema.toLower();
        return name.startsWith("pg_") || QStringList{"information_schema","sys","syscat","sysfun",
            "sysibm","sysibmadm","sysproc","sysstat","syscs_diag","syscs_util","sysibmadmin"}.contains(name);
    }
    if (isInterSystems(driver)) return interSystemsSystemSchema(schema);
    if (driver==K::Ignite3) return QStringList{"SYSTEM","DEFINITION_SCHEMA","INFORMATION_SCHEMA"}.contains(schema);
    if (driver==K::Ignite2) return schema=="SYS" || schema=="INFORMATION_SCHEMA";
    if (driver == K::OceanBaseOracle && isOceanBaseSystemNamespace(schema))
        return true;
    if (driver==K::KwDb) return schema=="pg_catalog" || schema=="information_schema" || schema=="kwdb_internal" || schema.startsWith("pg_temp");
    if (isCqlFamily(driver)) return schema=="system" || schema.startsWith("system_");
    if (driver==K::UxDb) {
        const auto name=schema.toLower();
        if (name=="information_schema" || name=="sys" || name=="ux_catalog" || name=="uxaudit" ||
            name.startsWith("ux_toast") || name.startsWith("ux_temp_") || name.startsWith("plsql_debug"))
            return true;
    }
    if (driver == K::HighGo) {
        // Names created by HighGo's Oracle and MySQL compatibility features.
        static const QSet<QString> compatibilitySchemas{
            "dbms_alert", "dbms_assert", "dbms_output", "dbms_pipe", "dbms_random", "dbms_utility",
            "mysql", "oracle", "oracle_catalog", "plunit", "plvchr", "plvdate", "plvlex",
            "plvstr", "plvsubst", "utl_file", "wmsys"
        };
        if (compatibilitySchemas.contains(schema))
            return true;
    }
    if (usesPostgresCompatibleSql(driver)) {
        return schema == "information_schema" || schema == "pg_catalog" || schema == "pg_toast" ||
            schema.startsWith("pg_temp_") || schema.startsWith("pg_toast_temp_") ||
            (driver == K::CockroachDb && (schema == "crdb_internal" || schema == "pg_extension")) ||
            (driver == K::Cloudberry && (schema=="gp_toolkit" || schema=="gp_internal" || schema.startsWith("pg_aoseg"))) ||
            (driver == K::IvorySql && schema == "sys") || (driver==K::Doltgres && schema=="dolt") ||
            (driver == K::HighGo && QStringList{"sys","hg_catalog","hg_security","hg_audit"}.contains(schema.toLower())) ||
            (driver == K::Kingbase && (schema == "sys" || schema == "sys_catalog" ||
                schema == "plsql_debug" || schema == "sysaudit" || schema == "sysmac" ||
                schema == "xlog_record_read" || schema == "src_restrict" ||
                schema.startsWith("sys_temp_") || schema.startsWith("sys_toast"))) ||
            (usesGaussCatalog(driver) && (schema == "db4ai" || schema == "snapshot" || schema == "sys" ||
                schema == "sqladvisor" || schema == "blockchain" || schema == "cstore" ||
                schema == "pkg_service" || schema.startsWith("dbe_") ||
                schema.startsWith("pg_") || schema.startsWith("gs_"))) ||
            (driver == K::PolarDbPostgres && QStringList{"sys","polar_catalog","polar_ivm",
                "polar_matview","polar_matview_monitor","polar_autonest_dimv","polar_feature_utils","wmsys"}.contains(schema.toLower())) ||
            (driver == K::TimescaleDb && (schema.startsWith("_timescaledb_") ||
              schema == "timescaledb_information" || schema == "timescaledb_experimental"));
    }
    if (usesOracleSql(driver)) {
        static const QSet<QString> owners{"SYS", "SYSTEM", "OUTLN", "XDB", "MDSYS", "CTXSYS",
            "ORDSYS", "DBSNMP", "AUDSYS", "GSMADMIN_INTERNAL", "OJVMSYS", "WMSYS", "LBACSYS",
            "APPQOSSYS", "DVSYS", "DVF", "GGSYS", "ORDDATA", "ORDPLUGINS", "OLAPSYS", "ANONYMOUS",
            "SYSBACKUP", "SYSDG", "SYSKM", "SYSRAC", "SYS$UMF", "DIP", "XS$NULL", "GSMCATUSER",
            "GSMUSER", "GSMROOTUSER", "REMOTE_SCHEDULER_AGENT", "DBSFWUSER", "SI_INFORMTN_SCHEMA",
            "SPATIAL_CSW_ADMIN_USR", "SPATIAL_WFS_ADMIN_USR", "MDDATA", "EXFSYS", "SYSMAN",
            "MGMT_VIEW", "TSMSYS", "OWBSYS", "OWBSYS_AUDIT", "APEX_PUBLIC_USER", "FLOWS_FILES",
            "VECSYS", "GGSHAREDCAP", "DGPDB_INT"};
        return owners.contains(schema.toUpper());
    }
    const auto name = schema.toCaseFolded();
    if (driver == K::Hologres)
        return name == "information_schema" || name == "pg_catalog" || name == "pg_toast" ||
            name.startsWith("pg_temp_") || name.startsWith("pg_toast_temp_") ||
            name == "hologres" || name == "hologres_statistic" ||
            name == "hologres_streaming_mv" || name == "hg_recyclebin";
    if (driver==K::Redshift) return name=="pg_catalog" || name=="information_schema" ||
        name.startsWith("pg_temp_") || name.startsWith("pg_toast");
    if (driver==K::Oscar) return QStringList{"info_schem","information_schema","sys","sys_catalog","sys_toast",
        "pg_catalog","pg_toast"}.contains(name) || name.startsWith("sys_temp_") || name.startsWith("pg_temp_");
    if (driver==K::SunDb) return QStringList{"definition_schema", "dictionary_schema", "fixed_table_schema",
        "information_schema", "performance_view_schema", "sys", "system"}.contains(name);
    if (driver==K::BigQuery) return name=="information_schema" || name.startsWith("_script") || name.startsWith("_session");
    if (isSpanner(driver)) return name=="information_schema" || name=="spanner_sys" || (driver==K::SpannerPostgres && name=="pg_catalog");
    if (driver==K::Materialize) return name=="pg_catalog" || name=="information_schema" || name.startsWith("mz_");
    if (driver==K::RisingWave) return name=="information_schema" || name=="rw_catalog" || name=="pg_catalog";
    if (driver==K::Phoenix) return name=="system" || name=="hbase" || name=="information_schema";
    if (driver==K::Exasol) return name=="sys" || name=="exa_statistics" || name=="information_schema";
    if (driver==K::Vertica) return name=="v_catalog" || name=="v_monitor" || name=="v_internal" || name=="information_schema";
    if (driver==K::SapHana) return name=="sys" || name=="information_schema" || name.startsWith("_sys_");
    if (usesTranswarpWarehouse(driver)) return name=="system" || name=="information_schema";
    if (driver == K::SQLServer)
        return name == "sys" || name == "information_schema" || name == "guest" ||
            name == "db_owner" || name == "db_accessadmin" || name == "db_securityadmin" ||
            name == "db_ddladmin" || name == "db_backupoperator" || name == "db_datareader" ||
            name == "db_datawriter" || name == "db_denydatareader" || name == "db_denydatawriter";
    if (driver==K::Snowflake || driver==K::DatabricksSql || driver==K::Hive) return name=="information_schema";
    if (driver == K::YashanDb) return name == "sys" || name == "sysauditor" || name == "syssso" || name == "sysbackup";
    if (driver == K::XuguDb) return name == "syssso" || name == "sysauditor";
    if (driver == K::Dameng)
        return name == "sys" || name == "sysdba" || name == "sysauditor" || name == "syssso" ||
            name == "sysdbo" || name == "ctisys" || name == "sysgeo" || name == "sysgeo2" ||
            name == "sysjob" || name == "sysbm" || name == "sysmail" || name == "sysresource";
    if (driver == K::Db2) {
        return name == "syscat" || name == "sysstat" || name == "sysibm" ||
            name == "sysibmadm" || name == "sysibmts" || name == "sysproc" || name == "sysfun" ||
            name == "syspublic" || name == "systools" || name == "db2qp" ||
            name == "sysibminternal" || name == "nullid" || name == "sqlj";
    }
    if (driver == K::DuckDb) return name == "information_schema" || name == "pg_catalog";
    if (driver==K::Dremio) {
        const auto root=name.startsWith('"') ? name.section('"',1,1) : name.section('.',0,0);
        return root=="sys" || root=="information_schema";
    }
    if (isTrinoFamily(driver)) return name=="system" || name=="information_schema";
    if (driver==K::Derby)
        return name.startsWith("sys") || QStringList{"sqlj","nullid","session"}.contains(name);
    if (driver==K::HsqlDb)
        return QStringList{"information_schema","system_schema","system_lobs","definition_schema","session","sqlj"}.contains(name);
    return isH2Family(driver) && name=="information_schema";
}
}

bool isSystemCatalogNode(DatabaseKind driver, const CatalogNode &node) {
    if (driver==K::PrestoSql && !node.object.isEmpty() && isPrestoSqlMaterializedStorage(node.object))
        return true;
    if (driver==K::Firebird) {
        if (node.kind=="characterSet" || (node.kind=="collation" && node.key.startsWith(QLatin1String("system:")))) return true;
        for (const auto &s : {node.object, node.name}) { const auto u = s.toUpper(); if (u.startsWith("RDB$") || u.startsWith("MON$") || u.startsWith("SEC$")) return true; } }
    if ((driver==K::Informix || driver==K::GBase8s) && node.tableProperties.value("informixSystemObject").toBool()) return true;
    if (driver==K::XuguDb && node.tableProperties.value("xuguSystemObject").toBool()) return true;
    if (isInterSystems(driver) && (node.database.compare("%SYS",Qt::CaseInsensitive)==0 ||
        interSystemsSystemSchema(node.schema) || (node.kind=="schema" && interSystemsSystemSchema(node.name))))
        return true;
    if (driver==K::Access) return accessSystemName(node.object.isEmpty() ? node.name : node.object);
    if (driver==K::ManticoreSearch)
        return node.object.startsWith("system.",Qt::CaseInsensitive);
    const auto database = node.kind == "database" && node.database.isEmpty() ? node.name : node.database;
    const auto schema = node.kind == "schema" && node.schema.isEmpty() ? node.name : node.schema;
    if (search_detail::isSystemDatabase(driver, database) || isSystemSchema(driver, schema))
        return true;
    if ((driver == K::Dolt || driver==K::Doltgres) && node.kind != "database" &&
        node.object.startsWith("dolt_", Qt::CaseInsensitive))
        return true;
    if (driver == K::Dameng) {
        const auto objectName = node.object.isEmpty() ? node.name : node.object;
        return objectName.startsWith("MTAB$_", Qt::CaseInsensitive) ||
            objectName.startsWith("MLOG$_", Qt::CaseInsensitive) ||
            (node.kind == "index" && node.name.startsWith("SYS_C", Qt::CaseInsensitive));
    }
    if (driver == K::SQLite) {
        return node.object.startsWith("sqlite_", Qt::CaseInsensitive) ||
            (node.kind == "index" && node.name.startsWith("sqlite_", Qt::CaseInsensitive)) ||
            (node.kind == "builtin" && node.tableProperties.value("builtin",node.key=="1").toBool());
    }
    if (isMongoFamily(driver))
        return node.kind == "mongoCollection" && node.name.startsWith("system.");
    if (isCqlFamily(driver))
        return node.schema == "system" || node.schema.startsWith("system_");
    return false;
}

namespace search_detail {
bool isSystemDatabase(K driver, const QString& database) {
    const auto name = (driver == K::Dolt ? database.section('/',0,0) : database).toCaseFolded();
    if (driver==K::Informix || driver==K::GBase8s) return name=="sysmaster" || name=="sysadmin" || name=="sysutils" || name=="sysuser";
    if (isInterSystems(driver)) return name=="%sys";
    if (driver==K::KwDb) return name=="system" || name=="postgres" || name=="template0" || name=="template1";
    if (driver==K::CnosDb) return name=="information_schema" || name=="cluster_schema" || name=="usage_schema";
    if (driver==K::IoTDb) return name=="information_schema" || name=="root.__system" || name.startsWith("root.__system.");
    if (driver==K::Tdengine) return name=="information_schema" || name=="performance_schema" || name=="log";
    if (driver==K::GBase8a) return name=="gbase" || name=="gclusterdb" || name=="gctmpdb" || name=="performance_schema" || name=="information_schema" || name=="sys";
    if (driver==K::Teradata) return name=="dbc" || name=="sys_calendar" || name=="sysadmin" || name=="syslib" ||
        name=="td_sysfnlib" || name=="td_sysxml" || name.startsWith("td_sys");
    if (driver == K::Dolt && name == "dolt_cluster") return true;
    if (driver == K::Snowflake) return name=="snowflake" || name=="snowflake_sample_data";
    if (driver==K::DatabricksSql) return name=="system" || name=="samples";
    if (driver==K::Impala) return name=="_impala_builtins" || name=="information_schema";
    if (driver == K::GoldenDb && QStringList{"sys","system","outln","xdb","dbsnmp","audsys"}.contains(name))
        return true;
    if (driver == K::TdSql && (name == "sysdb" || name == "__tencentdb__" || name == "__recyclebin" || name == "tdsqlsys")) return true;
    if (driver == K::TiDB && (name == "metrics_schema" || name == "inspection_schema"))
        return true;
    if ((driver == K::OceanBase || driver == K::OceanBaseOracle) && isOceanBaseSystemNamespace(name))
        return true;
    if (driver == K::PolarDbMySql && name == "__recycle_bin__")
        return true;
    if (driver == K::PolarDbX && (name == "__cdc__" || name == "__meta_db__" || name == "__recycle_bin__"))
        return true;
    if (driver == K::SingleStore)
        return name == "information_schema" || name == "memsql" || name == "cluster" || name == "performance_schema";
    if (isMySqlFamily(driver) || isAnalyticalMySql(driver))
        return name == "mysql" || name == "sys" || name == "information_schema" || name == "performance_schema";
    if (driver == K::SQLServer)
        return name == "master" || name == "model" || name == "msdb" || name == "tempdb";
    if (driver == K::Hologres)
        return name == "template0" || name == "template1";
    if (usesNativePostgres(driver) || usesGaussJdbc(driver) || usesRenamedPostgresCatalog(driver))
        return database == "template0" || database == "template1" ||
            (driver == K::CockroachDb && database == "system") ||
            (driver == K::YugabyteDb && database == "system_platform") ||
            (driver == K::Kingbase && name == "security");
    if (driver == K::ClickHouse || driver==K::Databend) return name == "system" || name == "information_schema";
    if (isTrinoFamily(driver)) return name == "system";
    if (isMongoFamily(driver)) return name == "admin" || name == "config" || name == "local";
    return false;
}

TextMatcher::TextMatcher(const DatabaseSearchRequest& request) : request_(request) {
    if (request_.mode == DatabaseSearchMode::WholeWord) {
        const auto word = QStringLiteral(R"([\p{L}\p{M}\p{N}_])");
        QRegularExpression::PatternOptions options = QRegularExpression::UseUnicodePropertiesOption;
        if (!request_.caseSensitive)
            options |= QRegularExpression::CaseInsensitiveOption;
        expression_ = QRegularExpression("(?<!" + word + ")" + QRegularExpression::escape(request_.text) +
                                        "(?!" + word + ")", options);
    } else if (request_.mode == DatabaseSearchMode::Regex) {
        expression_ = searchRegex(request_.text, request_.caseSensitive);
    }
}

QPair<int, int> TextMatcher::next(const QString& value, int from) const {
    if (request_.text.isEmpty()) return {-1, 0};
    const auto length = int(request_.text.size());
    const Qt::CaseSensitivity cs = request_.caseSensitive ? Qt::CaseSensitive : Qt::CaseInsensitive;
    switch (request_.mode) {
    case DatabaseSearchMode::Exact:
        return {from == 0 && value.compare(request_.text, cs) == 0 ? 0 : -1, length};
    case DatabaseSearchMode::StartsWith:
        return {from == 0 && value.startsWith(request_.text, cs) ? 0 : -1, length};
    case DatabaseSearchMode::Contains:
        return {int(value.indexOf(request_.text, from, cs)), length};
    case DatabaseSearchMode::WholeWord:
    case DatabaseSearchMode::Regex: {
        const auto match = expression_.match(value, from);
        return {int(match.capturedStart()), int(match.capturedLength())};
    }
    }
    return {-1, 0};
}

bool TextMatcher::matches(const QString& value) const { return next(value, 0).first >= 0; }

SearchHighlightRanges TextMatcher::ranges(const QString& value, int from) const {
    SearchHighlightRanges hits;
    if (request_.mode == DatabaseSearchMode::WholeWord || request_.mode == DatabaseSearchMode::Regex) {
        auto matches = expression_.globalMatch(value, from);
        while (hits.size() < 32 && matches.hasNext()) {
            const auto match = matches.next();
            hits.append({int(match.capturedStart()), int(match.capturedLength())});
        }
        return hits;
    }
    while (from < value.size() && hits.size() < 32) {
        const auto hit = next(value, from);
        if (hit.first < 0) break;
        hits.append(hit);
        from = hit.first + hit.second;
    }
    return hits;
}

DatabaseSearchSnippet TextMatcher::snippet(const QString& value, const QString& title) const {
    const auto [position, length] = next(value, 0);
    if (position < 0) return {};
    int begin = qMax(0, position - 24);
    int end = qMin(int(value.size()), qMax(begin + 160, position + length + 32));
    if (begin > 0 && value.at(begin).isLowSurrogate()) --begin;
    if (end < value.size() && value.at(end).isLowSurrogate()) ++end;
    auto prefix = title + " · ";
    if (begin > 0) prefix += "…";
    auto text = value.mid(begin, end - begin);
    text.replace('\n', ' ').replace('\r', ' ').replace('\t', ' ');
    DatabaseSearchSnippet snippet{prefix + text, {}};
    if (end < value.size()) snippet.text += "…";
    for (const auto& [start, size] : ranges(value, position)) {
        if (start >= end) break;
        if (size > 0) snippet.highlights.append({int(prefix.size()) + start - begin, qMin(size, end - start)});
    }
    return snippet;
}

QString literal(QString text, DatabaseKind kind) {
    if (isAnalyticalMySql(kind) || kind == K::ClickHouse)
        return "unhex('"+QString::fromLatin1(text.toUtf8().toHex())+"')";
    if (usesPostgresCompatibleSql(kind)) {
        text.replace("\\","\\\\"); text.replace("'","''");
        return "E'"+text+"'";
    }
    return design::lit(text,kind);
}
}

bool supportsDatabaseEdit(DatabaseKind kind) {
    return (isMySqlFamily(kind) && kind != K::Dolt) || kind==K::GBase8a || kind==K::PostgreSQL || kind==K::CustomPostgres || kind==K::PolarDbPostgres || kind==K::IvorySql ||
        kind==K::SQLServer || kind==K::SQLite || kind==K::DatabricksSql;
}

bool supportsDatabaseSqlDump(DatabaseKind kind, bool schema, bool withData) {
    if (kind==K::Materialize || isInterSystems(kind)) return !withData;
    if (kind==K::RisingWave) return schema && !withData;
    if (kind==K::HsqlDb || kind==K::Derby || kind==K::Ignite3 || kind==K::Ignite2) return schema && !withData;
    if (kind==K::Tdengine || kind==K::IoTDb || kind==K::CnosDb || kind==K::Firebird) return !schema;
    if (kind==K::Neo4j || kind==K::Teradata || kind==K::GBase8a || hasOlapWorkbench(kind)) return !schema && !withData;
    if (isTrinoFamily(kind) || kind==K::Vertica || kind==K::Exasol || kind==K::Phoenix || kind==K::BigQuery || isSpanner(kind) || kind==K::SapHana) return schema && !withData;
    if (kind==K::Snowflake || kind==K::DatabricksSql) return !withData;
    if (kind==K::Hive || usesTranswarpWarehouse(kind) || usesSparkObjectDialect(kind)) return schema && !withData;
    if (kind==K::Impala) return !schema && !withData;
    if (isMongoFamily(kind)) return !schema && withData;
    if (usesPostgresDatabaseCatalogJdbc(kind)) return true;
    if (usesGaussJdbc(kind)) return schema;
    if (withData)
        return kind == K::SQLServer || usesTypedPgwireValues(kind) || (schema ? kind == K::Oracle || kind == K::Dameng || kind == K::DuckDb : kind == K::SQLite || isMySqlFamily(kind));
    return kind == K::SQLServer || usesTypedPgwireValues(kind) ||
           (schema ? kind == K::Oracle || kind == K::Dameng || kind == K::DuckDb || kind == K::Db2 || isCqlFamily(kind)
                   : kind == K::SQLite || kind == K::Firebird || kind == K::ClickHouse || isMySqlFamily(kind));
}

QString exportHsqlSchema(const ConnectionProfile& profile,const CatalogNode& node,
                         const QString& path,const TaskContext& task) {
    try {
        require(profile.driver==K::HsqlDb && !profile.http.enabled && node.kind=="schema" &&
            !node.schema.isEmpty() && !path.isEmpty() && !isSystemCatalogNode(profile.driver,node),
            "请选择 HyperSQL 用户 Schema。");
        auto scoped=profile;
        scoped.advanced.initialSql.clear();
        auto db=connectDatabase(scoped);
        const auto script=readHsqlStructure(*db,node,task.cancel);
        QSaveFile file(path);
        require(file.open(QIODevice::WriteOnly),file.errorString());
        const auto write=[&](const QByteArray& bytes) {
            require(!task.cancel->load(),"已停止导出。");
            require(file.write(bytes)==bytes.size(),file.errorString());
        };
        write("-- HyperSQL schema structure. Create referenced schemas and owners before replay.\n"
              "-- This export does not contain account statements, grants, or data.\n");
        qint64 index=0;
        for (auto statement:script) {
            if (!statement.endsWith(';')) statement+=';';
            write((statement+"\n\n").toUtf8());
            if (task.report) task.report({++index,script.size(),TaskUnit::Items,"正在写入 HyperSQL Schema 结构"});
        }
        require(!task.cancel->load(),"已停止导出。");
        require(file.commit(),file.errorString());
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

QString exportTrinoSchema(const ConnectionProfile& profile,const CatalogNode& node,
                          const QString& path,const TaskContext& task) {
    try {
        const auto kind=profile.driver;
        const auto& cancel=task.cancel;
        require(isTrinoFamily(kind) && !profile.http.enabled && node.kind=="schema" &&
            !node.database.isEmpty() && !node.schema.isEmpty() && !path.isEmpty() &&
            !isSystemCatalogNode(kind,node),"请选择要导出的 Trino 用户 Schema。");
        auto target=scopeDatabase(profile,node);
        target.advanced.initialSql.clear();
        auto db=connectDatabase(target);
        applyQuerySchema(*db,target,node.schema,cancel);
        QSaveFile file(path);
        require(file.open(QIODevice::WriteOnly),file.errorString());
        const auto write=[&](QString sql) {
            require(!cancel->load(),"导出已停止。");
            sql=sql.trimmed();
            require(!sql.isEmpty(),"对象定义为空，未写入不完整的导出。");
            if (!sql.endsWith(';')) sql+=';';
            const auto bytes=(sql+"\n\n").toUtf8();
            require(file.write(bytes)==bytes.size(),file.errorString());
        };
        const auto readDefinition=[&](const CatalogNode& object) {
            const auto result=db->execute(definitionSql(target,object),{2,4*1024*1024,1048576},cancel);
            require(!cancel->load() && !result.cancelled,"导出已停止。");
            require(result.error.isEmpty(),result.error);
            require(result.rows.size()==1 && !result.truncated && !result.cellTruncated,
                quesail::trText(QStringLiteral("对象定义未完整返回：%1")).arg(object.name));
            return result.rows.front().value(0).toString();
        };
        write(readDefinition(node));
        const auto use="USE "+quoteIdentifier(node.database,kind)+"."+quoteIdentifier(node.schema,kind);
        if (kind==K::PrestoSql)
            write("-- PrestoSQL 350 returns the logical materialized view without its storage properties.\n"+use);
        else write(use);
        QMap<QString,QString> views;
        qint64 count=0;
        const auto groups=kind==K::Trino ? QStringList{"tables","functions","views","materializedViews"} :
            QStringList{"tables","views","materializedViews"};
        for (const auto& group : groups) {
            auto folder=node;
            folder.kind=group;
            const auto catalog=loadCatalog(*db,target,folder,cancel);
            require(!catalog.cancelled && !catalog.truncated && catalog.error.isEmpty(),
                quesail::trText(QStringLiteral("对象目录未完整返回：%1 %2")).arg(folder.kind, catalog.error));
            for (const auto& object : catalog.nodes) {
                const auto sql=object.kind=="function" ? readSourceDefinition(*db,target,object,cancel).sql :
                    readDefinition(object);
                if (object.kind=="view" || object.kind=="materializedView")
                    views.insert(object.object.toCaseFolded(),sql);
                else write(sql);
                if (task.report) task.report({++count,0,TaskUnit::Items,"正在读取 Trino 定义"});
            }
        }
        const auto dependencies=[&](const QString& source) {
            QSet<QString> names;
            const auto bytes=source.toUtf8();
            const auto result=sql::lex(bytes.toStdString(),sql::Dialect::Trino);
            require(result.diagnostics.empty(),"无法读取视图依赖。");
            QVector<sql::Token> tokens;
            for (const auto& token : result.tokens)
                if (token.kind!=sql::TokenKind::Comment) tokens << token;
            const auto part=[&](qsizetype index) {
                const auto& token=tokens[index];
                auto value=QString::fromUtf8(bytes.mid(token.begin,token.end-token.begin));
                if (token.kind==sql::TokenKind::Identifier && value.startsWith('"') && value.endsWith('"'))
                    value=value.mid(1,value.size()-2).replace("\"\"","\"");
                return value.toCaseFolded();
            };
            for (qsizetype i=0;i+1<tokens.size();++i) {
                if (tokens[i].kind!=sql::TokenKind::Word || (part(i)!="from" && part(i)!="join")) continue;
                QStringList pathParts;
                auto j=i+1;
                while (j<tokens.size() && (tokens[j].kind==sql::TokenKind::Word || tokens[j].kind==sql::TokenKind::Identifier)) {
                    pathParts << part(j++);
                    if (j>=tokens.size() || part(j)!=".") break;
                    ++j;
                }
                if (pathParts.isEmpty() || pathParts.size()>3 ||
                    (pathParts.size()==3 && pathParts.front()!=node.database.toCaseFolded()) ||
                    (pathParts.size()>=2 && pathParts[pathParts.size()-2]!=node.schema.toCaseFolded()))
                    continue;
                names.insert(pathParts.back());
            }
            return names;
        };
        QMap<QString,QSet<QString>> edges;
        for (auto it=views.cbegin();it!=views.cend();++it) {
            auto refs=dependencies(it.value());
            refs.remove(it.key());
            edges.insert(it.key(),refs);
        }
        while (!views.isEmpty()) {
            QStringList ready;
            for (auto it=views.cbegin();it!=views.cend();++it) {
                const auto& refs=edges[it.key()];
                if (std::none_of(refs.cbegin(),refs.cend(),[&](const auto& name) { return views.contains(name); }))
                    ready << it.key();
            }
            require(!ready.isEmpty(),"无法确认视图依赖顺序，原导出文件未覆盖。");
            for (const auto& name : ready) write(views.take(name));
        }
        require(!cancel->load(),"导出已停止。");
        require(file.commit(),file.errorString());
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

ConnectionProfile scopeDatabase(ConnectionProfile profile, const CatalogNode& node) {
    if (isSpanner(profile.driver) || profile.driver==K::SapHana) return profile;
    if (hasOlapWorkbench(profile.driver)) return scopeOlapCatalogDatabase(std::move(profile), node);
    if (profile.driver==K::BigQuery) {
        if (!node.schema.isEmpty()) {
            const auto project=profile.database.section('.',0,0);
            if (!node.database.isEmpty() && node.database!=project)
                throw std::runtime_error("请选择此连接项目下的 BigQuery 数据集。");
            profile.database=project+"."+node.schema;
        }
        return profile;
    }
    if (profile.driver==K::Kylin) return scopeKylinProject(std::move(profile),node.database);
    if (usesTranswarpWarehouse(profile.driver)) {
        profile.database = !node.schema.isEmpty() ? node.schema : (!node.database.isEmpty() ? node.database : profile.database);
        return profile;
    }
    if (profile.driver==K::SparkSql || (canUseSparkObjectDialect(profile) &&
        (node.tableProperties.value("kyuubiSparkCatalog").toBool() || !profile.sparkJdbcSchema.isNull())))
        return scopeSparkCatalog(std::move(profile),node.database);
    if (profile.driver==K::Kyuubi) return profile;
    if (profile.driver==K::Doltgres && profile.database.contains('/') &&
        profile.database.section('/',0,0)==node.database) return profile;
    if (profile.driver != K::SQLite && profile.driver != K::DuckDb && !usesSchemaOnlyJdbc(profile.driver) &&
        !usesOracleSql(profile.driver) && !node.database.isEmpty()) profile.database = node.database;
    return profile;
}

DatabaseProperties loadDatabaseProperties(const ConnectionProfile& profile, const CatalogNode& node,
                                          const Cancellation& cancel) {
    auto target = scopeDatabase(profile, node);
    target.advanced.initialSql.clear();
    auto db = connectDatabase(target);
    DatabaseProperties properties;
    if (target.driver == K::SQLite) {
        properties.userVersion = read(*db, "PRAGMA main.user_version", cancel).rows.value(0).value(0).toInt();
        properties.charset = read(*db, "PRAGMA main.encoding", cancel).rows.value(0).value(0).toString();
        return properties;
    }

    if (target.driver==K::DatabricksSql) {
        const auto schema=readDatabricksObject(*db,target,node,cancel);
        properties.charset="UTF-8";
        properties.collation=schema.tableProperties.value("default collation","UTF8_BINARY").toString();
        const auto choices=db->execute("SELECT NAME FROM collations() ORDER BY NAME",{10000,4*1024*1024,1024},cancel);
        if (choices.error.isEmpty() && !choices.truncated && !choices.cellTruncated && !choices.cancelled)
            for (const auto& row:choices.rows) properties.options.collations<<row.value(0).toString();
        else properties.options.error=choices.error;
        return properties;
    }
    const auto rows = read(*db, definitionSql(target, node), cancel).rows;
    require(!rows.isEmpty(), "未找到所选数据库的属性");
    const auto& row = rows.front();
    if (isMySqlFamily(target.driver) || target.driver==K::GBase8a) {
        properties.charset = row.value(1).toString();
        properties.collation = row.value(2).toString();
    } else if (usesPostgresCatalogDdl(target.driver) || target.driver==K::Doltgres || isStreamingSql(target.driver)) {
        properties.owner = row.value(1).toString();
        properties.charset = row.value(2).toString();
        properties.collation = row.value(3).toString();
    } else if (target.driver == K::SQLServer) {
        properties.collation = row.value(2).toString();
    }
    if (!target.readOnly)
        properties.options = loadNamespaceOptions(target, NamespaceKind::Database, cancel);
    return properties;
}

QString alterDatabaseSql(const ConnectionProfile& profile, const CatalogNode& node,
                         const DatabaseProperties& properties) {
    require(!profile.readOnly && supportsDatabaseEdit(profile.driver), "此连接不能修改数据库属性");
    if (profile.driver==K::DatabricksSql) {
        require(node.kind=="schema" && node.database!="hive_metastore" && !isSystemCatalogNode(profile.driver,node),
            "请选择 Unity Catalog 下的用户 Schema。");
        return "ALTER SCHEMA "+databricksQualifiedName(profile,node)+" DEFAULT COLLATION "+optionName(properties.collation)+";";
    }
    require(node.kind == "database", "请选择数据库节点");
    if (profile.driver==K::TdSql || profile.driver==K::GBase8a)
        require(!isSystemCatalogNode(profile.driver,node), "此入口只修改用户数据库。");
    if (profile.driver == K::SQLite) {
        require(properties.userVersion >= 0, "用户版本必须是非负整数");
        return "PRAGMA main.user_version = " + QString::number(properties.userVersion) + ";";
    }
    require(!node.database.isEmpty() && !node.database.contains(QChar::Null), "数据库名称无效");
    const auto root = "ALTER DATABASE " + quoteIdentifier(node.database, profile.driver);
    if (isMySqlFamily(profile.driver) || profile.driver==K::GBase8a)
        return root + " DEFAULT CHARACTER SET " + optionName(properties.charset) +
               " COLLATE " + optionName(properties.collation) + ";";
    if (profile.driver == K::SQLServer)
        return root + " COLLATE " + optionName(properties.collation) + ";";
    require(!properties.owner.isEmpty() && !properties.owner.contains(QChar::Null),
                    "所有者名称无效");
    return root + " OWNER TO " + quoteIdentifier(properties.owner, profile.driver) + ";";
}

void applyDatabaseProperties(const ConnectionProfile& profile, const CatalogNode& node,
                             const DatabaseProperties& properties, const Cancellation& cancel) {
    const auto sql = alterDatabaseSql(profile, node, properties);
    auto target = scopeDatabase(profile, node);
    target.advanced.initialSql.clear();
    if (target.driver == K::SQLServer)
        target.database = "master";
    auto db = connectDatabase(target);
    read(*db, sql, cancel);
}

DatabaseSearchResult searchDatabase(const ConnectionProfile& profile, const DatabaseSearchRequest& request,
                                    const Cancellation& cancel, const DatabaseProgress& progress) {
    auto result = searchDatabaseObjects(profile, profile.database, request, {}, true, cancel);
    if (progress) progress(result.scanned, result.scanned);
    return result;
}

QString databaseSearchRegexError(const QString& pattern, bool caseSensitive) {
    const auto expression = searchRegex(pattern, caseSensitive);
    return expression.isValid() ? QString{} : expression.errorString();
}

bool databaseSearchKindHasCode(const QString& kind) {
    return kind == "function" || kind == "procedure" || kind == "trigger" ||
           kind == "package" || kind == "event";
}

DatabaseSearchResult searchDatabaseObjects(const ConnectionProfile& profile, const QString& database,
                                           const DatabaseSearchRequest& request, const QString& cachePath,
                                           bool canRefresh, const Cancellation& cancel,
                                           const DatabaseSearchHitSink& onHit) {
    const OperationTimer timing(TimedOperation::LoadCatalog);
    const bool listAll = request.text.isEmpty();
    require(request.text.size() <= 512 && !request.text.contains(QChar::Null),
            "请输入长度不超过 512 的对象查找内容");
    if (cancel->load() || (!listAll && !request.scope)) return {};
    if (!listAll && request.mode == DatabaseSearchMode::Regex) {
        const auto error = databaseSearchRegexError(request.text, request.caseSensitive);
        require(error.isEmpty(), quesail::trText(QStringLiteral("正则表达式无效：%1")).arg(error));
    }
    if (isEtcd(profile.driver) || profile.driver==DatabaseKind::ZooKeeper || profile.driver==DatabaseKind::Consul || profile.driver==DatabaseKind::Nacos) {
        DatabaseSearchResult unavailable;
        if (!canRefresh) {
            unavailable.skipped=1;
            unavailable.warnings << "需要连接认证以搜索当前目录。";
            return unavailable;
        }
        auto target=profile;
        target.readOnly=true;
        target.advanced.initialSql.clear();
        target.advanced.readTimeout=qBound(1,target.advanced.readTimeout>0 ? target.advanced.readTimeout : 10,15);
        try {
            auto service=connectDatabase(target);
            if (target.driver==DatabaseKind::ZooKeeper)
                return search_detail::zooKeeperObjects(*service,target,request,cancel,onHit);
            if (target.driver==DatabaseKind::Nacos)
                return search_detail::nacosObjects(*service,target,database,request,cancel,onHit);
            if (target.driver==DatabaseKind::Consul)
                return search_detail::consulObjects(*service,target,request,cancel,onHit);
            return search_detail::etcdObjects(*service,target,request,cancel,onHit);
        } catch (const std::exception& error) {
            if (!cancel->load()) {
                unavailable.skipped=1;
                unavailable.warnings << QString::fromUtf8(error.what()).left(500);
            }
            return unavailable;
        }
    }
    if (supportsVectorService(profile.driver))
        return search_detail::vectorObjects(profile, database, request, cachePath, canRefresh, cancel, onHit);
    if (isCommandDatabase(profile.driver)) {
        if (!isRedisFamily(profile.driver) && !isMongoFamily(profile.driver)) {
            DatabaseSearchResult unavailable;
            unavailable.warnings << "此连接类型暂不支持对象搜索";
            return unavailable;
        }
        if (canRefresh) return search_detail::commands(profile, database, request, cancel, onHit);
        DatabaseSearchResult unavailable; unavailable.skipped=1;
        unavailable.warnings << "此数据库的搜索需要连接认证";
        return unavailable;
    }
    const bool dataSearch = !listAll && request.scope.testFlag(DatabaseSearchScope::Data);
    const bool namesSearch = !listAll && request.scope.testFlag(DatabaseSearchScope::ObjectNames);
    const bool codeSearch = !listAll && request.scope.testFlag(DatabaseSearchScope::ObjectDefinitions);
    const bool commentsSearch = !listAll && request.scope.testFlag(DatabaseSearchScope::Comments);
    const bool codeOnly = !listAll && codeSearch && !namesSearch && !commentsSearch && !dataSearch;
    const bool manticore=profile.driver==K::ManticoreSearch;
    const bool quest=profile.driver==K::QuestDb;
    const bool tdengine=profile.driver==K::Tdengine;
    const bool iotdb=profile.driver==K::IoTDb;
    const bool cnos=profile.driver==K::CnosDb;
    const bool ignite=profile.driver==K::Ignite3 || profile.driver==K::Ignite2;
    const bool kwdb=profile.driver==K::KwDb;
    const bool streaming=isStreamingSql(profile.driver);
    const bool interSystems=isInterSystems(profile.driver);
    QSet<QString> globalObjects;
    const bool flatServer=manticore || quest;
    const bool access=profile.driver==K::Access;
    const bool bigquery=profile.driver==K::BigQuery;
    const bool spanner=isSpanner(profile.driver);
    const auto project=bigquery ? profile.database.section('.',0,0) : QString{};
    const auto kindHasCode=[&](const QString& kind) {
        if (access) return kind=="view" || kind=="accessSavedQuery";
        if (tdengine) return kind=="tdStream";
        if (iotdb || cnos || ignite) return false;
        return manticore ? kind=="materializedView" : databaseSearchKindHasCode(kind);
    };
    if (codeOnly && !request.objectKinds.isEmpty() &&
        std::none_of(request.objectKinds.cbegin(), request.objectKinds.cend(), kindHasCode))
        return {};
    const bool fieldsSearch = request.separateFields && request.objectKinds.contains("column") &&
        (listAll || namesSearch || commentsSearch);
    const bool needsSeparateComments = request.separateFields && (listAll || commentsSearch);
    const search_detail::TextMatcher matcher(request);
    DatabaseSearchResult out;
    const auto warn = [&](const QString& message) {
        ++out.skipped;
        if (out.warnings.size() < 10) out.warnings.push_back(message.left(500));
    };
    std::unique_ptr<MetadataStore> cache;
    try {
        if (!cachePath.isEmpty()) cache = std::make_unique<MetadataStore>(cachePath);
    } catch (const std::exception&) { warn("本地元数据缓存暂不可用"); }
    auto target = profile;
    // Only request a driver-enforced read-only session where one is supported.
    // Other adapters execute the fixed catalog/SELECT queries with the account's permissions.
    target.readOnly = profile.readOnly || isFileDatabase(profile.driver) ||
        (isMySqlFamily(profile.driver) && profile.driver != K::Dolt && profile.driver != K::TdSql && profile.driver != K::GoldenDb) ||
        usesNativePostgres(profile.driver);
    target.advanced.initialSql.clear();
    target.advanced.connectTimeout = qBound(1, target.advanced.connectTimeout, 5);
    const bool ownerCatalog = usesOracleSql(profile.driver) || profile.driver == K::YashanDb;
    const bool hiveSchema=profile.driver==K::Hive || usesTranswarpWarehouse(profile.driver);
    const bool cql=isCqlFamily(profile.driver);
    const bool igniteFields=ignite && (fieldsSearch || dataSearch || (!request.separateFields && namesSearch));
    const bool igniteIndexes=ignite && (request.objectKinds.isEmpty() || request.objectKinds.contains("index"));
    const auto igniteSuffix=QString(profile.driver==K::Ignite2?"-ignite2":"-ignite3")+
        (igniteIndexes?"-indexes":"")+(igniteFields?"-fields":"");
    const bool cnosFields=cnos && (fieldsSearch || dataSearch || (!request.separateFields && namesSearch));
    const bool kwdbFields=kwdb && (fieldsSearch || dataSearch || (!request.separateFields && namesSearch));
    const auto kwdbSuffix=QString("-kwdb-search")+(kwdbFields?"-fields":"")+
        (codeSearch?"-code":"")+(request.excludeSystemObjects?"":"-system");
    const auto cnosSuffix=QString("-cnosdb")+(cnosFields?"-fields":"");
    const bool iotdbFields=iotdb && (fieldsSearch || dataSearch || (!request.separateFields && (namesSearch || commentsSearch)));
    const auto iotdbSuffix=QString(profile.iotdbTable?"-iotdb-table":"-iotdb-tree")+(iotdbFields?"-fields":"");
    const bool tdengineFields=tdengine && (fieldsSearch || dataSearch || (!request.separateFields && namesSearch));
    const auto tdengineSuffix=QString("-tdengine")+(codeSearch?"-code":"")+(tdengineFields?"-fields":"");
    const bool questFields=quest && (fieldsSearch || dataSearch || (!request.separateFields && namesSearch));
    const bool questIndexes=quest && (request.objectKinds.isEmpty() || request.objectKinds.contains("index"));
    const auto questSuffix = QString("-questdb-search") + (questFields ? "-fields" : "") + (questIndexes ? "-indexes" : "");
    const bool manticoreFields=manticore && (fieldsSearch || dataSearch || (!request.separateFields && namesSearch));
    const bool manticoreIndexes=manticore && (request.objectKinds.isEmpty() || request.objectKinds.contains("index"));
    const bool accessIndexes=access && (request.objectKinds.isEmpty() || request.objectKinds.contains("index"));
    const QString accessSuffix=QString("-access-search")+(accessIndexes ? "-indexes" : "")+(codeSearch ? "-code" : "");
    const auto interSystemsSuffix=QString("-intersystems-search")+(codeSearch?"-code":"")+
        ((request.objectKinds.isEmpty() || request.objectKinds.contains("index"))?"-indexes":"")+
        (request.excludeSystemObjects?"":"-system");
    const bool bigQueryFields=bigquery && (fieldsSearch || dataSearch || (!request.separateFields && namesSearch));
    const bool bigQueryIndexes=bigquery && (request.objectKinds.isEmpty() || request.objectKinds.contains("index"));
    const auto spannerSuffix=QString("-spanner-search")+(codeSearch?"-code":"");
    const auto bigQuerySuffix=QString("-bigquery-search")+(bigQueryFields?"-fields":"")+
        (bigQueryIndexes?"-indexes":"")+(codeSearch?"-code":"");
    if (bigquery) {
        target.database=project;
        target.readOnly=true;
    }
    const auto manticoreSearchSuffix=QString("-manticore-search") +
        (manticoreFields ? "-columns" : "") + (manticoreIndexes ? "-indexes" : "") +
        (codeSearch ? "-code" : "") + (dataSearch ? "-data" : "");
    if (profile.driver==K::Dremio) target.database.clear();
    if (manticore) {
        target.database.clear();
        target.readOnly=true;
    }
    const bool spark=canUseSparkObjectDialect(profile);
    if (profile.driver==K::Kyuubi && !spark) {
        warn("对象搜索适用于 Kyuubi 的 Spark SQL 引擎。");
        return out;
    }
    const bool dremio=profile.driver==K::Dremio;
    const bool scopedCatalog=ownerCatalog || hiveSchema || spark || cql || bigquery || spanner || dremio || ignite || streaming || interSystems;
    const bool sqlite = isFileDatabase(profile.driver);
    const bool service = usesSchemaAtConnection(profile.driver) && !spark;
    const auto schemaFilter = flatServer || isMySqlFamily(profile.driver) || isAnalyticalMySql(profile.driver) || profile.driver == K::SQLite ? QString{} : request.schema;
    if (request.excludeSystemObjects &&
        (search_detail::isSystemDatabase(profile.driver, database) || isSystemSchema(profile.driver, schemaFilter)))
        return out;
    // Older snapshots for these drivers omit system objects during collection.
    // Keep them usable with the default filter and use a distinct snapshot for the expanded inventory.
    const bool includeSystemCatalog = !request.excludeSystemObjects &&
        (profile.driver == K::SQLite || profile.driver == K::DuckDb || isDistributedPostgres(profile.driver));
    using Scope = QPair<QString, QString>;
    QMap<Scope, QStringList> candidates;
    const auto addScope = [&](const QString& db, const QString& schema) {
        auto& variants = candidates[{db, scopedCatalog ? schema : QString{}}];
        if (!variants.contains(schema)) variants << schema;
    };
    if (flatServer) addScope(quest ? profile.database : QString{},{});
    else if (cache) try {
        for (const auto& scope : cache->searchScopes(profile)) {
            if ((service || sqlite) && scope.first != (bigquery ? project : profile.database)) continue;
            if (!service && !sqlite && !database.isEmpty() && scope.first != database) continue;
            if (scopedCatalog && !schemaFilter.isEmpty() && scope.second != schemaFilter) continue;
            // The default Oracle snapshot represents one implicit owner, not the whole service.
            addScope(scope.first, ownerCatalog && scope.second.isEmpty() ? profile.user.toUpper() : scope.second);
            if (ownerCatalog && scope.second.isEmpty()) candidates[{scope.first, profile.user.toUpper()}] << QString{};
        }
    } catch (const std::exception&) { warn("无法读取本地对象索引"); }
    const bool wholeConnection = (streaming || interSystems) ? database.isEmpty() :
        scopedCatalog ? schemaFilter.isEmpty() : !service && !sqlite && database.isEmpty();
    std::unique_ptr<Database> discovery;
    if (!flatServer && !wholeConnection) {
        const auto db = bigquery ? project : usesTranswarpWarehouse(profile.driver) ? schemaFilter : service || sqlite ? profile.database : database;
        auto& variants = candidates[{db, scopedCatalog ? schemaFilter : QString{}}];
        if (variants.isEmpty()) variants << (scopedCatalog ? schemaFilter : QString{});
    } else if (!flatServer && canRefresh && !cancel->load()) {
        try {
            discovery = connectDatabase(target);
            if (ownerCatalog) {
                for (const auto& row : read(*discovery, "SELECT DISTINCT owner FROM all_objects WHERE object_type "
                    "IN('TABLE','VIEW','MATERIALIZED VIEW','FUNCTION','PROCEDURE','UDF','INDEX','SEQUENCE','TRIGGER','TYPE','SYNONYM','PACKAGE') "
                    "ORDER BY owner", cancel, 4096).rows) {
                    const auto owner = row.value(0).toString();
                    if (!candidates.contains({profile.database, owner})) addScope(profile.database, owner);
                }
            } else {
                CatalogNode root; root.kind = "connection";
                if (spark && !kyuubiSparkSession(*discovery,target,cancel)) {
                    warn("当前 Kyuubi 后端不支持 Spark 对象搜索。");
                    return out;
                }
                const auto namespaces = spark ? loadSparkCatalog(*discovery,target,root,cancel)
                    : loadCatalog(*discovery,target,root,cancel);
                require(namespaces.error.isEmpty(), namespaces.error);
                if (namespaces.truncated) warn("连接目录已达到读取上限");
                for (const auto& node : namespaces.nodes) {
                    if ((hiveSchema || cql || bigquery || spanner || dremio || ignite) && node.kind=="schema") {
                        addScope(bigquery ? project : usesTranswarpWarehouse(profile.driver) ? node.schema : profile.database,node.schema);
                        continue;
                    }
                    if (node.kind != "database") continue;
                    if (interSystems && !database.isEmpty() && node.database.compare(database,Qt::CaseInsensitive)) continue;
                    if (spark) {
                        if (!database.isEmpty() && node.database!=database) continue;
                        const auto scopes=loadSparkCatalog(*discovery,target,node,cancel);
                        if (!scopes.error.isEmpty()) { warn(scopes.error); continue; }
                        if (scopes.nodes.isEmpty()) addScope(node.database,{});
                        for (const auto& item:scopes.nodes) addScope(node.database,item.schema);
                        continue;
                    }
                    if (!candidates.contains({node.database, (streaming || interSystems) ? schemaFilter : QString{}}))
                        addScope(node.database, (streaming || interSystems) ? schemaFilter : QString{});
                }
            }
        } catch (const std::exception& e) { warn(quesail::trText(QStringLiteral("无法读取连接目录：%1")).arg(QString::fromUtf8(e.what()))); }
    }
    if (candidates.isEmpty() && canRefresh && !cancel->load() && !cql && !bigquery) addScope(profile.database, ownerCatalog ? profile.user.toUpper() : QString{});
    discovery.reset();
    auto scopes = candidates.keys();
    const Scope preferred{profile.database, ownerCatalog ? profile.user.toUpper() : QString{}};
    if (scopes.removeAll(preferred)) scopes.prepend(preferred);
    qint64 resultBytes = 0;
    if (dataSearch && !canRefresh) warn("数据搜索需要连接认证，当前仅搜索已缓存的对象");
    constexpr int hitLimit = 2000;
    const auto publish = [&](DatabaseSearchHit hit) {
        const auto& node = hit.node;
        resultBytes += 2LL * (hit.definition.size() + hit.previewSql.size() + hit.excerpt.size() + node.name.size() +
            node.object.size() + node.schema.size() + node.database.size() + hit.matchPreview.text.size()) +
            qsizetype(sizeof(QPair<int, int>)) * (hit.nameHighlights.size() + hit.matchPreview.highlights.size());
        if (out.hits.size() >= hitLimit || resultBytes > 8*1024*1024) {
            warn("结果达到显示上限，请缩小搜索范围");
            return false;
        }
        out.hits.push_back(std::move(hit));
        if (onHit) onHit(out.hits.back());
        return true;
    };
    const auto matchComment = [&](const QString& comments) -> DatabaseSearchSnippet {
        if (comments.isEmpty()) return {};
        auto snippet = matcher.snippet(comments, "注释");
        if (snippet.text.isEmpty() && comments.contains('\n')) {
            for (const auto& line : comments.split('\n')) {
                snippet = matcher.snippet(line, "注释");
                if (!snippet.text.isEmpty()) break;
            }
        }
        return snippet;
    };
    for (const auto& scope : scopes) {
        if (cancel->load()) break;
        if (request.excludeSystemObjects &&
            (search_detail::isSystemDatabase(profile.driver, scope.first) || isSystemSchema(profile.driver, scope.second)))
            continue;
        const auto name = flatServer ? profile.name : scopedCatalog && !scope.second.isEmpty() ? scope.second : sqlite ? profile.name : scope.first;
        MetadataSnapshotPtr snapshot;
        MetadataSnapshotPtr namesOnlySnapshot;
        if (spark) target=scopeSparkCatalog(std::move(target),scope.first);
        else if (profile.driver==K::Kylin) {
            target.jdbcConnectionUrl=profile.jdbcConnectionUrl;
            target=scopeKylinProject(std::move(target),scope.first);
        }
        else target.database = usesTranswarpWarehouse(profile.driver) && !scope.second.isEmpty() ? scope.second : scope.first;
        if (cache) try {
            for (const auto& variant : candidates.value(scope)) {
                const auto key = metadataKey(target, target.database, variant);
                QStringList keys{key + "-search-system-fields"};
                if (!includeSystemCatalog) keys << key + "-search-fields";
                keys << key + "-search-system";
                if (!includeSystemCatalog) keys << key << key + "-search";
                if (access) {
                    keys= QStringList{key+accessSuffix};
                    if (!accessIndexes && !codeSearch) keys<<key;
                }
                if (bigquery) keys= QStringList{key+bigQuerySuffix};
                if (spanner) keys= QStringList{key+spannerSuffix};
                if (interSystems) keys=QStringList{key+interSystemsSuffix};
                if (quest) keys=QStringList{key+questSuffix,key};
                if (tdengine) keys=QStringList{key+tdengineSuffix};
                if (iotdb) keys=QStringList{key+iotdbSuffix};
                if (cnos) keys=QStringList{key+cnosSuffix};
                if (ignite) keys=QStringList{key+igniteSuffix};
                if (kwdb) keys=QStringList{key+kwdbSuffix};
                if (manticore) {
                    keys= QStringList{key+manticoreSearchSuffix};
                    if (!manticoreIndexes && !codeSearch && !dataSearch) keys<<key;
                }
                for (const auto& candidate : keys) {
                    auto read = cache->load(candidate);
                    const auto now = QDateTime::currentMSecsSinceEpoch();
                    if (!read || ((!access || codeSearch) && !read->definitionsRead) || read->invalidated || read->refreshedMs > now ||
                        now - read->refreshedMs >= MetadataSnapshot::ttlMs) continue;
                    if (!flatServer && !tdengine && !iotdb && !cnos && !kwdb && !access && !bigquery && !spanner && !ignite && !streaming && !interSystems && needsSeparateComments && !candidate.endsWith("-fields")) {
                        if (namesSearch && (!namesOnlySnapshot || read->refreshedMs > namesOnlySnapshot->refreshedMs))
                            namesOnlySnapshot = std::move(read);
                        continue;
                    }
                    if (commentsSearch && !read->commentsRead && canRefresh) continue;
                    if (!snapshot || read->refreshedMs > snapshot->refreshedMs) snapshot = std::move(read);
                }
            }
        } catch (const std::exception&) { warn(quesail::trText(QStringLiteral("%1 · 无法读取缓存")).arg(name)); }
        if (snapshot) ++out.cachedScopes;
        else if (canRefresh) {
            try {
                const auto generation = cache ? cache->generation(profile.id) : -1;
                auto db = connectDatabase(target);
                auto fresh = kwdb ? search_detail::collectKwDb(*db,target,cancel,kwdbFields,codeSearch,!request.excludeSystemObjects) : spark ? collectSparkMetadata(*db,target,scope.first,scope.second,cancel,true) :
                    manticore ? search_detail::collectManticore(*db,target,cancel,manticoreFields,manticoreIndexes,codeSearch,dataSearch) :
                    cnos ? search_detail::collectCnosDb(*db,target,cancel,cnosFields) :
                    ignite ? search_detail::collectIgnite(*db,target,scope.second,cancel,igniteFields,igniteIndexes) :
                    iotdb ? search_detail::collectIoTDb(*db,target,cancel,iotdbFields) :
                    tdengine ? search_detail::collectTdengine(*db,target,cancel,tdengineFields,codeSearch) :
                    quest ? search_detail::collectQuestDb(*db,target,cancel,questFields,questIndexes) :
                    access ? collectAccessMetadata(*db,target,cancel,true,codeSearch,accessIndexes) :
                    bigquery ? collectBigQueryMetadata(*db,target,scope.second,cancel,bigQueryFields,codeSearch,bigQueryIndexes) :
                    spanner ? collectSpannerMetadata(*db,target,scope.second,cancel,codeSearch) :
                    profile.driver==K::Materialize ? collectMaterializeMetadata(*db,target,scope.second,cancel,true) :
                    profile.driver==K::RisingWave ? collectRisingWaveMetadata(*db,target,scope.second,cancel,true) :
                    interSystems ? collectInterSystemsSearch(*db,target,scope.second,codeSearch,
                        request.objectKinds.isEmpty() || request.objectKinds.contains("index"),!request.excludeSystemObjects,cancel) :
                    dremio ? collectDremioMetadata(*db,target,scope.second,cancel,request.separateFields,codeSearch) :
                    search_detail::collect(*db, target, scope.second, cancel, includeSystemCatalog);
                if (manticore) fresh.key += manticoreSearchSuffix;
                else if (quest) fresh.key += questSuffix;
                else if (tdengine) fresh.key += tdengineSuffix;
                else if (iotdb) fresh.key += iotdbSuffix;
                else if (cnos) fresh.key += cnosSuffix;
                else if (ignite) fresh.key += igniteSuffix;
                else if (kwdb) fresh.key += kwdbSuffix;
                else if (access) fresh.key += accessSuffix;
                else if (bigquery) fresh.key += bigQuerySuffix;
                else if (spanner) fresh.key += spannerSuffix;
                else if (interSystems) fresh.key += interSystemsSuffix;
                else {
                    fresh.key += includeSystemCatalog ? "-search-system" : "-search";
                    if (request.separateFields) fresh.key += "-fields";
                }
                snapshot = std::make_shared<const MetadataSnapshot>(std::move(fresh));
                ++out.refreshedScopes;
                if (cache) try { cache->replace(*snapshot, generation); }
                    catch (const std::exception&) { warn(quesail::trText(QStringLiteral("%1 · 缓存未保存")).arg(name)); }
            } catch (const std::exception& e) { warn(name + " · " + QString::fromUtf8(e.what())); }
        }
        const bool namesOnly = !snapshot && bool(namesOnlySnapshot);
        if (namesOnly) {
            snapshot = std::move(namesOnlySnapshot);
            ++out.cachedScopes;
            warn(quesail::trText(QStringLiteral("%1 · 本地缓存需要更新注释，当前按名称查找")).arg(name));
        }
        if (!snapshot) continue;
        if (!snapshot->tablesComplete || !snapshot->routinesComplete || (((!flatServer && !tdengine) || manticoreFields || questFields || tdengineFields) && !snapshot->columnsComplete) ||
            (codeSearch && !snapshot->definitionsComplete) || (commentsSearch && !snapshot->commentsComplete) ||
            (namesSearch && !snapshot->objectWarning.isEmpty()))
            warn(quesail::trText(QStringLiteral("%1 · 部分元数据超过读取限制或服务器未返回定义")).arg(name));
        std::unique_ptr<Database> dataDb;
        bool dataUnavailable = !canRefresh;
        for (const auto& object : snapshot->objects) {
            if (cancel->load()) break;
            if (((tdengine || iotdb) && (object.kind=="function" || object.kind=="trigger")) || (kwdb && object.kind=="function")) {
                const auto identity=object.kind+':'+object.name;
                if (globalObjects.contains(identity)) continue;
                globalObjects.insert(identity);
            }
            const bool hasCode = codeSearch && kindHasCode(object.kind);
            if (codeOnly && !hasCode) continue;
            const bool relation = object.kind == "table" || object.kind == "view" || object.kind == "materializedView" ||
                (iotdb && object.kind=="iotdbDevice") || (cnos && object.kind=="cnosStream");
            const bool routine = object.kind == "function" || object.kind == "procedure";
            if (!listAll && request.scope == DatabaseSearchScopes{DatabaseSearchScope::Data} && !relation) continue;
            const bool matchObject = request.objectKinds.isEmpty() || request.objectKinds.contains(object.kind);
            if (!matchObject && !(fieldsSearch && relation)) continue;
            if (!spark && object.kind == "database" && object.name != scope.first) continue;
            const auto owner = object.kind == "schema" ? object.name : object.schema;
            if (!schemaFilter.isEmpty() && owner != schemaFilter) continue;
            if (scopedCatalog && !scope.second.isEmpty() && owner != scope.second) continue;
            if (profile.driver == K::SQLite && routine) continue; // Built-in SQLite functions have no database object identity.
            const bool cdcLog = profile.driver==K::ScyllaDb && relation && object.definition=="-- ScyllaDB CDC log";
            const bool manticoreSystem=manticore &&
                (object.name.startsWith("system.",Qt::CaseInsensitive) ||
                 object.packageName.startsWith("system.",Qt::CaseInsensitive));
            if (request.excludeSystemObjects && (cdcLog || manticoreSystem || search_detail::isSystemDatabase(profile.driver,object.database) || isSystemSchema(profile.driver, owner) ||
                (profile.driver == K::SQLite && object.name.startsWith("sqlite_", Qt::CaseInsensitive)))) continue;
            CatalogNode node;
            node.kind = object.kind;
            node.name = node.object = object.name;
            node.database = (sqlite || service) && !bigquery ? QString{} : object.database;
            if (cnos) node.detail=object.type;
            if (interSystems) {
                node.key=object.key;
                if (object.kind=="schema" || object.kind=="database") node.object.clear();
                if (object.kind=="index") node.object=object.packageName;
            }
            if (streaming) {
                node.key=object.key;
                if (object.kind=="schema" || object.kind=="database") node.object.clear();
                else if (object.kind=="index" && profile.driver==K::RisingWave) {
                    node.key.clear();
                    node.object=object.packageName;
                }
            }
            if (ignite) {
                node.key=object.key;
                node.detail=object.type;
                if (object.kind=="index") node.object=object.packageName;
            }
            if (kwdb) {
                node.detail=object.type;
                if (object.kind=="trigger") node.tableProperties["triggerTable"]=object.packageName;
                if (object.kind=="index") node.object=object.type;
                if (object.type.contains("TIME SERIES") || object.type=="TEMPLATE TABLE")
                    node.tableProperties["kwdbEngine"]="TIME SERIES";
            }
            if (iotdb) {
                node.tableProperties["iotdbTable"]=profile.iotdbTable;
                node.tableProperties["iotdbAligned"]=object.type=="ALIGNED";
                node.tableProperties["iotdbRelation"]=object.kind;
            }
            if (tdengine && node.kind=="table") node.tableProperties["tdengineTableKind"]=object.type;
            if (bigquery && relation) node.detail=object.type;
            if (bigquery && routine) node.tableProperties["routineType"]=object.type;
            if ((bigquery || spanner) && object.kind=="index") node.object=object.packageName;
            if (spanner && relation) node.detail=object.type;
            node.schema = isMySqlFamily(profile.driver) || isAnalyticalMySql(profile.driver) ? QString{} : owner;
            if (spark && profile.driver==K::Kyuubi) node.tableProperties["kyuubiSparkCatalog"]=true;
            if ((profile.driver==K::Snowflake || profile.driver==K::DatabricksSql) && routine) node.key=object.type;
            if (usesTranswarpWarehouse(profile.driver) && routine) node.key=object.type;
            if (profile.driver==K::ArgoDb && object.type=="argoMaterializedV2")
                node.tableProperties["argoMaterializedV2"]=true;
            if (profile.driver==K::Impala && routine) {
                node.key=object.type.section(':',1);
                node.tableProperties["impalaAggregate"]=object.type.startsWith("aggregate:");
                if (node.key=="java") node.tableProperties["impalaBinary"]="JAVA";
            }
            if (!relation && !routine) node.detail = object.type;
            if (cql && relation) node.key=object.type;
            if (cdcLog) node.tableProperties["scyllaCdcLog"]=true;
            if (manticore && object.kind=="table") node.tableProperties["manticoreType"]=object.type.toLower();
            if (manticore && object.kind=="function") node.tableProperties["library"]=object.packageName;
            if (access) {
                node.key=object.packageName;
                if (object.kind=="table") node.tableProperties["accessLinked"]=object.type=="链接表";
                if (object.kind=="index") {
                    node.object=object.packageName;
                    node.key.clear();
                }
            }
            if (flatServer && object.kind=="index") {
                node.key=object.name;
                node.object=object.packageName;
            }
            if (cql && object.kind=="index") {
                node.key=object.name;
                node.object=object.packageName;
                node.tableProperties["options"]=QJsonDocument::fromJson(object.definition.toUtf8()).toVariant();
            }
            if (fieldsSearch && relation) {
                for (const auto& field : object.columns) {
                    if (cancel->load()) break;
                    ++out.scanned;
                    if (listAll) {
                        auto column = node;
                        column.kind = "column";
                        column.name = field.name;
                        column.detail = field.type;
                        column.expandable = false;
                        column.tableProperties.insert("parentKind", object.kind);
                        const QString summary = field.comments.isEmpty() ? field.type : field.comments.left(160).simplified();
                        if (!publish({column, 1, {}, {}, "对象", field.comments.left(4096), {}, {},
                                      DatabaseSearchSnippet{summary, {}}})) return out;
                        continue;
                    }
                    auto nameRanges = namesSearch ? matcher.ranges(field.name) : SearchHighlightRanges{};
                    auto comment = commentsSearch && !namesOnly ? matchComment(field.comments) : DatabaseSearchSnippet{};
                    const bool nameMatched = !nameRanges.isEmpty();
                    const bool commentMatched = !comment.text.isEmpty();
                    if (!nameMatched && !commentMatched) continue;
                    auto column = node;
                    column.kind = "column";
                    column.name = field.name;
                    column.detail = field.type;
                    column.expandable = false;
                    column.tableProperties.insert("parentKind", object.kind);
                    QStringList reasons;
                    if (nameMatched) reasons << "名称";
                    if (commentMatched) reasons << "注释";
                    if (!publish({column, reasons.size(), {}, {}, reasons.join("、"),
                                  commentMatched ? field.comments.left(4096) : QString{}, {},
                                  std::move(nameRanges), std::move(comment)})) return out;
                }
            }
            if (!matchObject || cancel->load()) continue;
            ++out.scanned;
            if (listAll) {
                const QString summary = !object.comments.isEmpty() ? object.comments.left(160).simplified() : object.type;
                if (!publish({node, 1, {}, object.definition, "对象", object.comments.left(4096), object.key,
                              {}, DatabaseSearchSnippet{summary, {}}})) return out;
                continue;
            }
            QStringList matched;
            qint64 matches = 0;
            SearchHighlightRanges nameHighlights;
            DatabaseSearchSnippet matchPreview;
            if (namesSearch) {
                nameHighlights = matcher.ranges(object.name);
                qint64 names = nameHighlights.isEmpty() ? 0 : 1;
                if (relation && !request.separateFields) {
                    for (const auto& column : object.columns) {
                        if (!matcher.matches(column.name)) continue;
                        ++names;
                        if (matchPreview.text.isEmpty()) matchPreview = matcher.snippet(column.name, "字段");
                    }
                }
                if (names) { matches += names; matched << (request.separateFields ? "名称" : "名称 / 字段"); }
            }
            if (hasCode && !object.definition.isEmpty() && matcher.matches(object.definition)) {
                ++matches; matched << "定义";
                if (matchPreview.text.isEmpty()) matchPreview = matcher.snippet(object.definition, "定义");
            }
            QString comments;
            if (commentsSearch && !namesOnly) {
                comments = object.comments;
                if (relation && !request.separateFields) {
                    for (const auto& field : object.columns) {
                        if (field.comments.isEmpty() || comments.size() + field.comments.size() >= 65536) continue;
                        if (!comments.isEmpty()) comments += '\n';
                        comments += field.comments;
                    }
                }
                auto comment = matchComment(comments);
                if (!comment.text.isEmpty()) {
                    ++matches; matched << "注释";
                    if (matchPreview.text.isEmpty()) matchPreview = std::move(comment);
                }
            }
            QString preview;
            if (dataSearch && relation && !dataUnavailable && !cancel->load()) {
                try {
                    if (!dataDb) {
                        dataDb = connectDatabase(target);
                        if (bigquery) dataDb->setQuerySchema(scope.second,cancel);
                    }
                    QStringList predicates, fields;
                    const bool matchLocally = interSystems || flatServer || tdengine || iotdb || cnos || access || cql || bigquery || spanner || ignite || request.mode == DatabaseSearchMode::WholeWord ||
                                              request.mode == DatabaseSearchMode::Regex;
                    const auto viewTarget=manticore && object.kind=="materializedView";
                    auto source=node;
                    if (viewTarget) source.object=object.packageName;
                    const auto viewTable=viewTarget ? std::find_if(snapshot->objects.cbegin(),snapshot->objects.cend(),
                        [&](const auto& entry){return entry.kind=="table" && entry.name==source.object;}) : snapshot->objects.cend();
                    const auto& columns=viewTable==snapshot->objects.cend() ? object.columns : viewTable->columns;
                    for (const auto& column : columns) {
                        if (!searchable(column.type, target.driver) || (manticore && column.hidden)) continue;
                        if (matchLocally) {
                            fields << (manticore ? manticoreName(column.name,true) :
                                bigquery ? bigQueryIdentifier(column.name) : quoteIdentifier(column.name,target.driver));
                        } else {
                            TableColumn field;
                            field.name = column.name;
                            field.type = column.type;
                            predicates << dataPredicate(field, target.driver, request);
                        }
                    }
                    if (!fields.isEmpty()) {
                        const auto nativeIoTDb=iotdb ?
                            (profile.iotdbTable ? "SELECT "+fields.join(", ")+" FROM "+iotdbObjectName(profile,source)+" LIMIT 10001" :
                             iotdbPreviewSql(profile,source).replace(" LIMIT 100"," LIMIT 10001")) : QString{};
                        const auto rows = dataDb->execute(iotdb?nativeIoTDb:QString((access || interSystems) ? "SELECT TOP 10001 " : "SELECT ") + fields.join(", ") + " FROM " +
                            qualified(source, target.driver) + (manticore ? " LIMIT 10001 OPTION max_matches=10001" :
                            (bigquery || spanner || quest || tdengine || cnos || ignite) ? " LIMIT 10001" : target.driver==K::ScyllaDb ? " BYPASS CACHE" : ""),
                            {10000, 8 * 1024 * 1024, 65536}, cancel);
                        if (!rows.error.isEmpty()) warn(name + " / " + object.name + " · " + rows.error);
                        if (rows.truncated || rows.cellTruncated)
                            warn(quesail::trText(QStringLiteral("%1 / %2 · 数据搜索达到读取上限，请缩小范围")).arg(name, object.name));
                        qint64 records = 0;
                        for (const auto& row : rows.rows) {
                            if (cancel->load()) break;
                            const auto match = std::find_if(row.cbegin(), row.cend(), [&](const QVariant& value) {
                                return !value.isNull() && value.userType() != QMetaType::QByteArray &&
                                       matcher.matches(value.toString());
                            });
                            if (match != row.cend()) {
                                ++records;
                                if (matchPreview.text.isEmpty()) matchPreview = matcher.snippet(match->toString(), "数据");
                            }
                        }
                        if (records) {
                            matches += records;
                            matched << "数据";
                        }
                    } else if (!predicates.isEmpty()) {
                        const auto from = " FROM " + qualified(node,target.driver) + " WHERE " + predicates.join(" OR ");
                        const auto count = dataDb->execute((target.driver == K::SQLServer ? "SELECT COUNT_BIG(*)" : "SELECT COUNT(*)")+from,
                            {1,4096,1024},cancel);
                        if (!count.error.isEmpty()) warn(name+" / "+object.name+" · "+count.error);
                        else if (!count.cancelled && !cancel->load()) {
                            const auto records = count.rows.value(0).value(0).toLongLong();
                            if (records > 0) {
                                matches += records; matched << "数据";
                                preview = (target.driver == K::SQLServer ? "SELECT TOP (100) *" : "SELECT *")+from;
                                if ((usesOracleSql(target.driver) || usesSchemaOnlyJdbc(target.driver)) &&
                                    !shouldBypassOracleRownumWrapper(target.driver, preview))
                                    preview = "SELECT * FROM ("+preview+") WHERE ROWNUM <= 100";
                                else if (target.driver == K::Db2) preview += " FETCH FIRST 100 ROWS ONLY";
                                else if (target.driver != K::SQLServer) preview += " LIMIT 100";
                                preview += ";";
                                if (matchPreview.text.isEmpty()) {
                                    const auto example = dataDb->execute(preview, {4, 256 * 1024, 4096}, cancel);
                                    for (const auto& row : example.rows) {
                                        for (const auto& value : row) {
                                            if (value.isNull() || value.userType() == QMetaType::QByteArray) continue;
                                            matchPreview = matcher.snippet(value.toString(), "数据");
                                            if (!matchPreview.text.isEmpty()) break;
                                        }
                                        if (!matchPreview.text.isEmpty()) break;
                                    }
                                }
                            }
                        }
                    }
                } catch (const std::exception& e) {
                    warn(name+" / "+object.name+" · "+QString::fromUtf8(e.what()));
                    if (!dataDb) dataUnavailable = true;
                }
            }
            if (!matches || cancel->load()) continue;
            const auto excerpt = matched.contains("注释") ? comments.left(4096) : QString{};
            const auto definition = preview.isEmpty() ? object.definition : QString{};
            if (!publish({node,matches,preview,definition,matched.join("、"),excerpt,object.key,
                          std::move(nameHighlights),std::move(matchPreview)})) return out;
        }
    }
    if (!out.cachedScopes && !out.refreshedScopes && !cancel->load() && !canRefresh)
        warn("此范围暂无对象缓存，请完成连接认证后再查找");
    else if (wholeConnection && !canRefresh && !cancel->load())
        warn("当前仅查找已有缓存的范围，认证连接后可查找其余对象");
    return out;
}

DatabaseDictionary loadDatabaseDictionary(const ConnectionProfile& profile, const QString& schema,
                                          const Cancellation& cancel) {
    auto target = profile;
    target.readOnly = profile.readOnly || (profile.driver != K::Dolt && profile.driver != K::TdSql && profile.driver != K::GoldenDb && profile.driver != K::Dameng);
    target.advanced.initialSql.clear();
    auto db = connectDatabase(target);
    auto tables = inventory(*db, target, schema, true, cancel);
    DatabaseDictionary dictionary;
    dictionary.serverVersion = db->serverVersion();
    dictionary.scope = target.driver == K::SQLite ? target.name : target.database;
    if (!schema.isEmpty() && target.driver != K::SQLite && !isMySqlFamily(target.driver)) {
        if (!dictionary.scope.isEmpty()) dictionary.scope += " / ";
        dictionary.scope += schema;
    }
    dictionary.tables.reserve(tables.size());
    for (auto& table : tables) {
        require(!cancel->load(), "操作已停止");
        dictionary.tables.push_back({qualified(table.node, target.driver), std::move(table.comment),
                                     std::move(table.columns), table.node.kind, table.node.object,
                                     std::move(table.objects), std::move(table.partitionSpec)});
    }
    return dictionary;
}

QString databaseDictionaryHtml(const DatabaseDictionary& dictionary, const Cancellation& cancel) {
    const auto& tables = dictionary.tables;
    const auto formattedComment = [](QString text) {
        return text.replace("\r\n", "\n").replace('\r', '\n').toHtmlEscaped().replace("\n", "<br>");
    };
    QString html = QStringLiteral("<!doctype html><html><head><meta charset='utf-8'>"
        "<title>%1</title><style>body{font:15px system-ui;margin:2rem;color:#253548}"
        "table{border-collapse:collapse;margin-bottom:2rem;width:100%}td,th{border:1px solid #d6e0ea;padding:6px 10px}"
        "th{background:#edf3f8;text-align:left}</style></head><body>").arg(quesail::trText(QStringLiteral("数据库字典")).toHtmlEscaped());
    html += QStringLiteral("<h1>%1</h1><p>").arg(quesail::trText(QStringLiteral("数据库字典")).toHtmlEscaped()) + dictionary.scope.toHtmlEscaped() + "</p><ol>";
    for (int i = 0; i < tables.size(); ++i)
        html += "<li><a href='#object-" + QString::number(i) + "'>" +
                tables[i].name.toHtmlEscaped() + "</a></li>";
    html += "</ol>";
    for (int i = 0; i < tables.size(); ++i) {
        require(!cancel->load(), "操作已停止");
        const auto& table = tables[i];
        html += "<h2 id='object-" + QString::number(i) + "'>" +
                table.name.toHtmlEscaped() + "</h2>";
        if (!table.comment.isEmpty()) html += "<p>" + formattedComment(table.comment) + "</p>";
        html += QStringLiteral("<table><thead><tr><th>%1</th><th>%2</th><th>%3</th>"
                "<th>%4</th><th>%5</th><th>%6</th></tr></thead><tbody>")
                .arg(quesail::trText(QStringLiteral("字段")).toHtmlEscaped(),
                     quesail::trText(QStringLiteral("类型")).toHtmlEscaped(),
                     quesail::trText(QStringLiteral("允许空值")).toHtmlEscaped(),
                     quesail::trText(QStringLiteral("主键")).toHtmlEscaped(),
                     quesail::trText(QStringLiteral("默认值")).toHtmlEscaped(),
                     quesail::trText(QStringLiteral("注释")).toHtmlEscaped());
        for (const auto& column : table.columns)
            html += QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td>%4</td><td>%5</td><td>%6</td></tr>")
                    .arg(column.name.toHtmlEscaped(),
                         column.type.toHtmlEscaped(),
                         (column.nullable ? quesail::trText(QStringLiteral("是")) : quesail::trText(QStringLiteral("否"))).toHtmlEscaped(),
                         (column.primaryKey ? quesail::trText(QStringLiteral("是")) : QString()).toHtmlEscaped(),
                         column.defaultExpression.toHtmlEscaped(),
                         formattedComment(column.comment));
        html += "</tbody></table>";
        require(html.size() <= 8 * 1024 * 1024, "字典超过 8 MiB，请按 Schema 导出");
    }
    return html + "</body></html>";
}

QString diagnoseDatabaseDumpError(DatabaseKind kind, const QString& rawStderr) {
    const QString trimmed = rawStderr.trimmed();
    if (trimmed.contains(QStringLiteral("KEY_PROVIDER_UNAVAILABLE"), Qt::CaseInsensitive) ||
        (trimmed.contains(QStringLiteral("encryption"), Qt::CaseInsensitive) &&
         trimmed.contains(QStringLiteral("plugin"), Qt::CaseInsensitive))) {
        return QStringLiteral("检测到 MariaDB/MySQL 表空间加密插件不可用 (KEY_PROVIDER_UNAVAILABLE)："
                              "请确认目标实例已加载 keyring/file_key_management 插件，或改用逻辑 SQL INSERT 导出。");
    }
    if (trimmed.contains(QStringLiteral("COLUMN_STATISTICS"), Qt::CaseInsensitive)) {
        return QStringLiteral("目标实例不支持 MySQL 8 COLUMN_STATISTICS 查询，请在导出参数中添加 --column-statistics=0。");
    }
    if (trimmed.contains(QStringLiteral("GTID_PURGED"), Qt::CaseInsensitive) ||
        (trimmed.contains(QStringLiteral("Access denied"), Qt::CaseInsensitive) &&
         trimmed.contains(QStringLiteral("TABLESPACE"), Qt::CaseInsensitive))) {
        return QStringLiteral("当前备份账号权限受限，建议关闭 GTID_PURGED 写入 (--set-gtid-purged=OFF) 或跳过表空间定义 (--no-tablespaces)。");
    }
    Q_UNUSED(kind);
    return trimmed;
}

QStringList sanitizeMysqlDumpArguments(DatabaseKind kind, const QStringList& args) {
    if (kind != DatabaseKind::MariaDB)
        return args;
    QStringList out;
    out.reserve(args.size());
    for (const QString& arg : args) {
        const QString lower = arg.trimmed().toLower();
        if (lower.startsWith(QStringLiteral("--column-statistics")) ||
            lower.startsWith(QStringLiteral("--set-gtid-purged"))) {
            continue;
        }
        out.append(arg);
    }
    return out;
}

QStringList buildMySqlBatchedColumnsIntrospectionSql(const QString& schema,
                                                     const QStringList& tableNames,
                                                     int batchSize) {
    QString escSchema = schema.trimmed();
    if (escSchema.isEmpty())
        return {};
    escSchema.replace(QLatin1Char('\''), QStringLiteral("''"));

    QStringList uniqueTables;
    QSet<QString> seen;
    for (const QString& raw : tableNames) {
        const QString t = raw.trimmed();
        if (t.isEmpty() || seen.contains(t))
            continue;
        seen.insert(t);
        QString esc = t;
        esc.replace(QLatin1Char('\''), QStringLiteral("''"));
        uniqueTables.append(QLatin1Char('\'') + esc + QLatin1Char('\''));
    }
    if (uniqueTables.isEmpty())
        return {};

    const int step = qBound(1, batchSize, 500);
    QStringList queries;
    for (int i = 0; i < uniqueTables.size(); i += step) {
        const QStringList slice = uniqueTables.mid(i, step);
        queries.append(
            QStringLiteral("SELECT TABLE_NAME, COLUMN_NAME, COLUMN_TYPE, IS_NULLABLE, COLUMN_DEFAULT, "
                           "COLUMN_KEY, EXTRA, COLUMN_COMMENT "
                           "FROM INFORMATION_SCHEMA.COLUMNS "
                           "WHERE TABLE_SCHEMA = '%1' AND TABLE_NAME IN (%2) "
                           "ORDER BY TABLE_NAME, ORDINAL_POSITION")
                .arg(escSchema, slice.join(QStringLiteral(", "))));
    }
    return queries;
}

RowCountEstimateQuery buildFastRowCountQuerySql(DatabaseKind kind, const CatalogNode& table) {
    RowCountEstimateQuery out;
    const QString tbl = table.object.trimmed();
    if (tbl.isEmpty())
        return out;
    const auto escapeLit = [](const QString& s) {
        return QString(s).replace(QLatin1Char('\''), QStringLiteral("''"));
    };

    if (isMySqlFamily(kind)) {
        const QString schemaName =
            !table.schema.trimmed().isEmpty() ? table.schema.trimmed() : table.database.trimmed();
        const QString schemaExpr = schemaName.isEmpty()
            ? QStringLiteral("DATABASE()")
            : (QLatin1Char('\'') + escapeLit(schemaName) + QLatin1Char('\''));
        out.approximate = true;
        out.sql = QStringLiteral(
                      "SELECT TABLE_ROWS AS estimated_rows FROM information_schema.TABLES "
                      "WHERE TABLE_SCHEMA = %1 AND TABLE_NAME = '%2'")
                      .arg(schemaExpr, escapeLit(tbl));
        return out;
    }
    if (usesPostgresCompatibleSql(kind)) {
        const QString schemaName =
            table.schema.trimmed().isEmpty() ? QStringLiteral("public") : table.schema.trimmed();
        out.approximate = true;
        out.sql = QStringLiteral(
                      "SELECT GREATEST(c.reltuples::bigint, 0) AS estimated_rows "
                      "FROM pg_class c JOIN pg_namespace n ON n.oid = c.relnamespace "
                      "WHERE n.nspname = '%1' AND c.relname = '%2'")
                      .arg(escapeLit(schemaName), escapeLit(tbl));
        return out;
    }
    if (kind == DatabaseKind::SQLServer) {
        const QString schemaName =
            table.schema.trimmed().isEmpty() ? QStringLiteral("dbo") : table.schema.trimmed();
        out.approximate = true;
        out.sql = QStringLiteral(
                      "SELECT SUM(p.rows) AS estimated_rows "
                      "FROM sys.partitions p "
                      "JOIN sys.objects o ON o.object_id = p.object_id "
                      "JOIN sys.schemas s ON s.schema_id = o.schema_id "
                      "WHERE s.name = N'%1' AND o.name = N'%2' AND p.index_id IN (0, 1)")
                      .arg(escapeLit(schemaName), escapeLit(tbl));
        return out;
    }
    if (usesOracleSql(kind)) {
        out.approximate = true;
        const QString owner = table.schema.trimmed();
        if (owner.isEmpty()) {
            out.sql = QStringLiteral("SELECT num_rows AS estimated_rows FROM USER_TABLES WHERE table_name = '%1'")
                          .arg(escapeLit(tbl.toUpper()));
        } else {
            out.sql = QStringLiteral(
                          "SELECT num_rows AS estimated_rows FROM ALL_TABLES "
                          "WHERE UPPER(owner) = UPPER('%1') AND UPPER(table_name) = UPPER('%2')")
                          .arg(escapeLit(owner), escapeLit(tbl));
        }
        return out;
    }
    if (kind == DatabaseKind::SQLite) {
        out.approximate = false;
        const QString escapedId = QString(tbl).replace(QLatin1Char('"'), QStringLiteral("\"\""));
        out.sql = QStringLiteral("SELECT COUNT(*) AS estimated_rows FROM \"%1\"").arg(escapedId);
        return out;
    }
    if (kind == DatabaseKind::ClickHouse) {
        out.approximate = false;
        const QString dbName =
            !table.database.trimmed().isEmpty() ? table.database.trimmed() : table.schema.trimmed();
        const QString dbExpr = dbName.isEmpty()
            ? QStringLiteral("currentDatabase()")
            : (QLatin1Char('\'') + escapeLit(dbName) + QLatin1Char('\''));
        out.sql = QStringLiteral(
                      "SELECT COALESCE(SUM(rows), 0) AS estimated_rows FROM system.parts "
                      "WHERE active = 1 AND database = %1 AND table = '%2'")
                      .arg(dbExpr, escapeLit(tbl));
        return out;
    }
    return out;
}

QString diagnoseCliSharedLibraryError(const QString& stderrText) {
    const QString trimmed = stderrText.trimmed();
    if (trimmed.isEmpty())
        return {};

    static const QRegularExpression linuxLibRe(
        QStringLiteral("error while loading shared libraries:\\s*([^:\\s]+)"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = linuxLibRe.match(trimmed); m.hasMatch()) {
        return QStringLiteral(
                   "Native CLI tool cannot start because shared library '%1' is missing; "
                   "install the runtime dependency or switch to a non-sandboxed native binary.")
            .arg(m.captured(1));
    }
    static const QRegularExpression macLibRe(
        QStringLiteral("Library not loaded:\\s*([^\\r\\n]+)"),
        QRegularExpression::CaseInsensitiveOption);
    if (const auto m = macLibRe.match(trimmed); m.hasMatch()) {
        return QStringLiteral(
                   "Native CLI tool cannot start because dynamic library '%1' failed to load; "
                   "check library installation paths or switch to a matching local binary.")
            .arg(m.captured(1).trimmed());
    }
    if (trimmed.contains(QStringLiteral("cannot open shared object file"), Qt::CaseInsensitive)) {
        return QStringLiteral(
            "Native CLI tool failed to load a required shared object dependency; verify LD_LIBRARY_PATH or native package installation.");
    }
    return {};
}

QString buildTableLastModifiedQuerySql(DatabaseKind kind, const CatalogNode& table) {
    const QString tbl = table.object.trimmed();
    if (tbl.isEmpty())
        return {};
    const auto escapeLit = [](const QString& s) {
        return QString(s).replace(QLatin1Char('\''), QStringLiteral("''"));
    };

    if (isMySqlFamily(kind)) {
        const QString schemaName =
            !table.schema.trimmed().isEmpty() ? table.schema.trimmed() : table.database.trimmed();
        const QString schemaExpr = schemaName.isEmpty()
            ? QStringLiteral("DATABASE()")
            : (QLatin1Char('\'') + escapeLit(schemaName) + QLatin1Char('\''));
        return QStringLiteral(
                   "SELECT UPDATE_TIME AS last_modified "
                   "FROM information_schema.TABLES WHERE TABLE_SCHEMA = %1 AND TABLE_NAME = '%2'")
            .arg(schemaExpr, escapeLit(tbl));
    }
    if (usesPostgresCompatibleSql(kind)) {
        const QString schemaName =
            table.schema.trimmed().isEmpty() ? QStringLiteral("public") : table.schema.trimmed();
        return QStringLiteral(
                   "SELECT GREATEST(last_vacuum, last_autovacuum, last_analyze, last_autoanalyze) AS last_stat_time, "
                   "(n_tup_ins + n_tup_upd + n_tup_del) AS total_writes "
                   "FROM pg_stat_user_tables WHERE schemaname = '%1' AND relname = '%2'")
            .arg(escapeLit(schemaName), escapeLit(tbl));
    }
    if (kind == DatabaseKind::SQLServer) {
        const QString schemaName =
            table.schema.trimmed().isEmpty() ? QStringLiteral("dbo") : table.schema.trimmed();
        return QStringLiteral(
                   "SELECT t.modify_date AS last_modified FROM sys.tables t "
                   "JOIN sys.schemas s ON s.schema_id = t.schema_id "
                   "WHERE s.name = N'%1' AND t.name = N'%2'")
            .arg(escapeLit(schemaName), escapeLit(tbl));
    }
    if (usesOracleSql(kind)) {
        const QString owner = table.schema.trimmed();
        if (owner.isEmpty()) {
            return QStringLiteral(
                       "SELECT timestamp AS last_modified FROM USER_TAB_MODIFICATIONS "
                       "WHERE table_name = '%1'")
                .arg(escapeLit(tbl.toUpper()));
        }
        return QStringLiteral(
                   "SELECT timestamp AS last_modified FROM ALL_TAB_MODIFICATIONS "
                   "WHERE UPPER(table_owner) = UPPER('%1') AND UPPER(table_name) = UPPER('%2')")
            .arg(escapeLit(owner), escapeLit(tbl));
    }
    return {};
}

QString buildTableQuickQuerySql(DatabaseKind kind,
                                const QString& selectedObject,
                                TableQuickQueryKind queryKind,
                                int rowLimit) {
    const QString trimmed = selectedObject.trimmed();
    if (trimmed.isEmpty() ||
        trimmed.contains(QLatin1Char(';')) ||
        trimmed.contains(QLatin1Char('\n')) ||
        trimmed.contains(QLatin1Char('\r')) ||
        trimmed.contains(QStringLiteral("--")) ||
        trimmed.contains(QStringLiteral("/*")) ||
        trimmed.contains(QStringLiteral("*/"))) {
        return {};
    }

    QStringList parts;
    const int n = trimmed.size();
    int i = 0;
    while (i < n) {
        while (i < n && trimmed.at(i).isSpace())
            ++i;
        if (i >= n)
            return {};
        const QChar lead = trimmed.at(i);
        QString segment;
        if (lead == QLatin1Char('"') || lead == QLatin1Char('`') || lead == QLatin1Char('[')) {
            const QChar closeChar = (lead == QLatin1Char('[')) ? QLatin1Char(']') : lead;
            ++i;
            while (i < n) {
                const QChar ch = trimmed.at(i);
                if (ch == closeChar) {
                    if (closeChar != QLatin1Char(']') && i + 1 < n && trimmed.at(i + 1) == closeChar) {
                        segment.append(closeChar);
                        i += 2;
                        continue;
                    }
                    ++i;
                    break;
                }
                segment.append(ch);
                ++i;
                if (i >= n)
                    return {}; // Unclosed quoted identifier.
            }
            if (trimmed.at(i - 1) != closeChar && segment.isEmpty())
                return {};
            while (i < n && trimmed.at(i).isSpace())
                ++i;
        } else {
            const int start = i;
            while (i < n && trimmed.at(i) != QLatin1Char('.')) {
                const QChar ch = trimmed.at(i);
                if (ch.isSpace() || ch == QLatin1Char('"') || ch == QLatin1Char('`') ||
                    ch == QLatin1Char('[') || ch == QLatin1Char(']') || ch == QLatin1Char('\'')) {
                    return {};
                }
                if (!(ch.isLetterOrNumber() || ch == QLatin1Char('_') || ch == QLatin1Char('$') || ch == QLatin1Char('#')))
                    return {};
                ++i;
            }
            segment = trimmed.mid(start, i - start);
        }
        if (segment.isEmpty())
            return {};
        parts.append(segment);
        if (parts.size() > 3)
            return {};
        if (i < n) {
            if (trimmed.at(i) != QLatin1Char('.'))
                return {};
            ++i;
            if (i >= n)
                return {}; // Trailing dot.
        }
    }

    if (parts.isEmpty())
        return {};

    QStringList quotedParts;
    quotedParts.reserve(parts.size());
    for (const QString& part : parts)
        quotedParts.append(quoteIdentifier(part, kind));
    const QString qualified = quotedParts.join(QLatin1Char('.'));

    if (queryKind == TableQuickQueryKind::CountRows)
        return QStringLiteral("SELECT COUNT(*) AS row_count FROM %1;").arg(qualified);

    if (queryKind == TableQuickQueryKind::SelectTopRows) {
        const int cap = qBound(1, rowLimit, 10000);
        if (kind == DatabaseKind::SQLServer)
            return QStringLiteral("SELECT TOP (%1) * FROM %2;").arg(cap).arg(qualified);
        if (usesOracleSql(kind) || kind == DatabaseKind::Db2 || kind == DatabaseKind::Firebird)
            return QStringLiteral("SELECT * FROM %1 FETCH FIRST %2 ROWS ONLY;").arg(qualified).arg(cap);
        return QStringLiteral("SELECT * FROM %1 LIMIT %2;").arg(qualified).arg(cap);
    }
    return {};
}

QString buildOracleColumnMetadataSearchSql(const QString& columnPattern,
                                           const QString& ownerSchema,
                                           bool caseSensitive,
                                           int maxRows) {
    const QString pat = columnPattern.trimmed();
    if (pat.isEmpty())
        return {};

    auto escapeSqlLit = [](QString s) {
        s.replace(QLatin1Char('\''), QStringLiteral("''"));
        return s;
    };
    auto escapeLike = [&](QString s) {
        s.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
        s.replace(QLatin1Char('%'), QStringLiteral("\\%"));
        s.replace(QLatin1Char('_'), QStringLiteral("\\_"));
        return escapeSqlLit(std::move(s));
    };

    const int cap = qBound(1, maxRows, 10000);
    const QString escapedPat = escapeLike(pat);
    const QString colCond = caseSensitive
        ? QStringLiteral("column_name LIKE '%%1%' ESCAPE '\\'").arg(escapedPat)
        : QStringLiteral("UPPER(column_name) LIKE UPPER('%%1%') ESCAPE '\\'").arg(escapedPat);

    const QString owner = ownerSchema.trimmed();
    if (owner.isEmpty()) {
        return QStringLiteral(
                   "SELECT * FROM ("
                   "SELECT USER AS owner, table_name, column_name, data_type "
                   "FROM USER_TAB_COLUMNS "
                   "WHERE %1 "
                   "ORDER BY table_name, column_id"
                   ") WHERE ROWNUM <= %2")
            .arg(colCond)
            .arg(cap);
    }

    const QString escapedOwner = escapeSqlLit(owner);
    const QString ownerCond = caseSensitive
        ? QStringLiteral("owner = '%1'").arg(escapedOwner)
        : QStringLiteral("owner = UPPER('%1')").arg(escapedOwner);
    return QStringLiteral(
               "SELECT * FROM ("
               "SELECT owner, table_name, column_name, data_type "
               "FROM ALL_TAB_COLUMNS "
               "WHERE %1 AND %2 "
               "ORDER BY table_name, column_id"
               ") WHERE ROWNUM <= %3")
        .arg(ownerCond, colCond)
        .arg(cap);
}

BatchDropDatabasesPlan buildBatchDropDatabasesSql(DatabaseKind kind,
                                                  const QStringList& databaseNames,
                                                  bool ifExists) {
    BatchDropDatabasesPlan plan;
    QSet<QString> protectedNames;
    if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::PostgreSQL) {
        protectedNames = {QStringLiteral("postgres"), QStringLiteral("template0"), QStringLiteral("template1")};
    } else if (isMySqlFamily(kind) || kind == DatabaseKind::Doris || kind == DatabaseKind::StarRocks) {
        protectedNames = {QStringLiteral("mysql"), QStringLiteral("information_schema"),
                          QStringLiteral("performance_schema"), QStringLiteral("sys")};
    } else if (kind == DatabaseKind::SQLServer) {
        protectedNames = {QStringLiteral("master"), QStringLiteral("model"),
                          QStringLiteral("msdb"), QStringLiteral("tempdb")};
    } else if (kind == DatabaseKind::ClickHouse) {
        protectedNames = {QStringLiteral("system"), QStringLiteral("information_schema")};
    }

    QSet<QString> seenLower;
    for (const QString& rawName : databaseNames) {
        const QString name = rawName.trimmed();
        if (name.isEmpty())
            continue;
        const QString lower = name.toLower();
        if (seenLower.contains(lower))
            continue;
        seenLower.insert(lower);
        if (protectedNames.contains(lower)) {
            plan.skippedSystemDatabases << name;
            continue;
        }
        const QString quoted = quoteIdentifier(name, kind);
        const bool supportsIfExists = ifExists && kind != DatabaseKind::Firebird;
        plan.dropStatements << (supportsIfExists
                                    ? QStringLiteral("DROP DATABASE IF EXISTS %1;").arg(quoted)
                                    : QStringLiteral("DROP DATABASE %1;").arg(quoted));
    }
    return plan;
}

QString buildPostgresPartitionedTableStatsSql(const QString& schema, const QString& tableName) {
    const QString trimmedSchema = schema.trimmed();
    const QString trimmedTable = tableName.trimmed();
    if (trimmedSchema.isEmpty() || trimmedTable.isEmpty())
        return {};
    auto escapeLit = [](QString s) {
        s.replace(QLatin1Char('\''), QStringLiteral("''"));
        return s;
    };
    return QStringLiteral(
               "SELECT\n"
               "    COALESCE(SUM(GREATEST(child.reltuples, 0))::bigint, 0) AS estimated_rows,\n"
               "    COALESCE(SUM(pg_catalog.pg_total_relation_size(child.oid))::bigint, 0) AS total_bytes,\n"
               "    COUNT(child.oid)::bigint AS partition_count\n"
               "FROM pg_catalog.pg_class parent\n"
               "JOIN pg_catalog.pg_namespace n ON n.oid = parent.relnamespace\n"
               "JOIN LATERAL pg_catalog.pg_partition_tree(parent.oid) pt ON pt.isleaf\n"
               "JOIN pg_catalog.pg_class child ON child.oid = pt.relid\n"
               "WHERE n.nspname = '%1' AND parent.relname = '%2';")
        .arg(escapeLit(trimmedSchema), escapeLit(trimmedTable));
}

QString buildPostgresDatabaseSizesSql(bool includeTemplates) {
    const QString whereClause = includeTemplates
        ? QString()
        : QStringLiteral("\nWHERE NOT d.datistemplate");
    return QStringLiteral(
               "SELECT d.datname, pg_catalog.pg_database_size(d.oid)::bigint AS size_bytes\n"
               "FROM pg_catalog.pg_database d%1\n"
               "ORDER BY size_bytes DESC, d.datname;")
        .arg(whereClause);
}

QString buildPostgresSchemaSizesSql(bool excludeSystemSchemas) {
    const QString whereClause = excludeSystemSchemas
        ? QStringLiteral(
              "\nWHERE n.nspname NOT IN ('pg_catalog', 'information_schema')\n"
              "  AND n.nspname NOT LIKE 'pg_toast%'\n"
              "  AND n.nspname NOT LIKE 'pg_temp_%'")
        : QString();
    return QStringLiteral(
               "SELECT n.nspname AS schema_name,\n"
               "       COALESCE(SUM(pg_catalog.pg_total_relation_size(c.oid)), 0)::bigint AS size_bytes\n"
               "FROM pg_catalog.pg_namespace n\n"
               "LEFT JOIN pg_catalog.pg_class c\n"
               "  ON c.relnamespace = n.oid AND c.relkind IN ('r', 'p', 'm', 't')%1\n"
               "GROUP BY n.nspname\n"
               "ORDER BY size_bytes DESC, n.nspname;")
        .arg(whereClause);
}

QString assembleChunkedObjectSource(const QStringList& chunks,
                                    int maxTotalBytes,
                                    bool* truncated) {
    if (truncated)
        *truncated = false;
    const int cap = qBound(1024, maxTotalBytes, 64 * 1024 * 1024);
    QString assembled;
    int totalBytes = 0;
    for (const QString& chunk : chunks) {
        const int chunkBytes = chunk.toUtf8().size();
        if (totalBytes + chunkBytes > cap) {
            const int remainingBytes = cap - totalBytes;
            if (remainingBytes > 0) {
                QByteArray utf8 = chunk.toUtf8();
                int cut = qMin(remainingBytes, utf8.size());
                while (cut > 0 && (static_cast<unsigned char>(utf8.at(cut - 1)) & 0xC0) == 0x80)
                    --cut;
                assembled.append(QString::fromUtf8(utf8.constData(), cut));
            }
            if (truncated)
                *truncated = true;
            break;
        }
        assembled.append(chunk);
        totalBytes += chunkBytes;
    }
    return assembled;
}

FormattedTableStats formatTableStatsCell(qint64 rowCount,
                                         qint64 dataBytes,
                                         qint64 indexBytes) {
    auto groupInt = [](qint64 v) {
        const QString s = QString::number(qMax<qint64>(0, v));
        QString out;
        int count = 0;
        for (int i = s.size() - 1; i >= 0; --i) {
            if (count > 0 && (count % 3) == 0)
                out.prepend(QLatin1Char(','));
            out.prepend(s.at(i));
            ++count;
        }
        return out;
    };

    auto compactCount = [](qint64 v) {
        if (v < 0)
            return QStringLiteral("-");
        if (v >= 1000000000LL)
            return QStringLiteral("%1B").arg(QString::number(double(v) / 1e9, 'f', 2));
        if (v >= 1000000LL)
            return QStringLiteral("%1M").arg(QString::number(double(v) / 1e6, 'f', 2));
        if (v >= 1000LL)
            return QStringLiteral("%1K").arg(QString::number(double(v) / 1e3, 'f', 1));
        return QString::number(v);
    };

    auto compactBytes = [](qint64 bytes) {
        if (bytes < 0)
            return QStringLiteral("-");
        const char* units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
        double v = double(bytes);
        int u = 0;
        while (v >= 1024.0 && u < 4) {
            v /= 1024.0;
            ++u;
        }
        return u == 0
            ? QStringLiteral("%1 B").arg(bytes)
            : QStringLiteral("%1 %2").arg(QString::number(v, 'f', 2), QString::fromLatin1(units[u]));
    };

    const qint64 safeData = qMax<qint64>(0, dataBytes);
    const qint64 safeIdx = qMax<qint64>(0, indexBytes);
    const qint64 totalBytes = (indexBytes >= 0) ? (safeData + safeIdx) : safeData;

    FormattedTableStats out;
    out.compactText = quesail::trText(QStringLiteral("%1 行 / %2")).arg(compactCount(rowCount), compactBytes(totalBytes));

    QStringList parts;
    parts << (rowCount >= 0
                  ? quesail::trText(QStringLiteral("精确行数：%1")).arg(groupInt(rowCount))
                  : QStringLiteral("精确行数：未知"));
    if (dataBytes >= 0)
        parts << quesail::trText(QStringLiteral("数据：%1 B")).arg(groupInt(safeData));
    if (indexBytes >= 0)
        parts << quesail::trText(QStringLiteral("索引：%1 B")).arg(groupInt(safeIdx));
    if (dataBytes >= 0 || indexBytes >= 0)
        parts << quesail::trText(QStringLiteral("合计：%1 B")).arg(groupInt(totalBytes));
    out.exactTooltip = parts.join(QStringLiteral(" | "));
    return out;
}

QString buildOracleDbLinksCatalogSql(const QString& ownerSchema,
                                     bool includePublicLinks) {
    const QString owner = ownerSchema.trimmed();
    if (owner.isEmpty())
        return {};
    QString escOwner = owner;
    escOwner.replace(QLatin1Char('\''), QStringLiteral("''"));
    const QString ownerFilter = includePublicLinks
        ? QStringLiteral("UPPER(OWNER) IN (UPPER('%1'), 'PUBLIC')").arg(escOwner)
        : QStringLiteral("UPPER(OWNER) = UPPER('%1')").arg(escOwner);
    return QStringLiteral(
               "SELECT OWNER, DB_LINK, USERNAME, HOST, CREATED\n"
               "FROM ALL_DB_LINKS\n"
               "WHERE %1\n"
               "ORDER BY OWNER, DB_LINK;")
        .arg(ownerFilter);
}

QString buildQuickObjectDdlPreviewSql(DatabaseKind kind,
                                      const QString& schema,
                                      const QString& objectName,
                                      const QString& objectKind) {
    const QString obj = objectName.trimmed();
    if (obj.isEmpty())
        return {};
    const QString sch = schema.trimmed();
    const QString objKind = objectKind.trimmed().toLower();
    const QString qualified = sch.isEmpty()
        ? quoteIdentifier(obj, kind)
        : (quoteIdentifier(sch, kind) + QLatin1Char('.') + quoteIdentifier(obj, kind));
    auto escLit = [](QString v) {
        v.replace(QLatin1Char('\''), QStringLiteral("''"));
        return v;
    };

    if (isMySqlFamily(kind) || kind == DatabaseKind::Doris || kind == DatabaseKind::StarRocks ||
        kind == DatabaseKind::ClickHouse || kind == DatabaseKind::GBase8a) {
        QString typeKw = QStringLiteral("TABLE");
        if (objKind == QLatin1String("view")) typeKw = QStringLiteral("VIEW");
        else if (objKind == QLatin1String("procedure")) typeKw = QStringLiteral("PROCEDURE");
        else if (objKind == QLatin1String("function")) typeKw = QStringLiteral("FUNCTION");
        return QStringLiteral("SHOW CREATE %1 %2;").arg(typeKw, qualified);
    }
    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng) {
        if (kind == DatabaseKind::Dameng && objKind == QLatin1String("type")) return damengTypeDefinitionSql(QStringLiteral("'%1'").arg(escLit(sch)), QStringLiteral("'%1'").arg(escLit(obj)));
        QString metaType = QStringLiteral("TABLE");
        if (objKind == QLatin1String("view")) metaType = QStringLiteral("VIEW");
        else if (objKind == QLatin1String("procedure")) metaType = QStringLiteral("PROCEDURE");
        else if (objKind == QLatin1String("function")) metaType = QStringLiteral("FUNCTION");
        else if (objKind == QLatin1String("package")) metaType = QStringLiteral("PACKAGE");
        return sch.isEmpty()
            ? QStringLiteral("SELECT DBMS_METADATA.GET_DDL('%1', '%2') FROM DUAL;").arg(metaType, escLit(obj))
            : QStringLiteral("SELECT DBMS_METADATA.GET_DDL('%1', '%2', '%3') FROM DUAL;").arg(metaType, escLit(obj), escLit(sch));
    }
    if (kind == DatabaseKind::SQLite) {
        const QString sqliteType = (objKind == QLatin1String("view") || objKind == QLatin1String("index") ||
                                    objKind == QLatin1String("trigger"))
            ? objKind
            : QStringLiteral("table");
        return QStringLiteral("SELECT sql FROM sqlite_master WHERE type = '%1' AND name = '%2';")
            .arg(sqliteType, escLit(obj));
    }
    if (kind == DatabaseKind::DuckDb) {
        if (objKind == QLatin1String("view")) {
            return QStringLiteral("SELECT sql FROM duckdb_views() WHERE view_name = '%1';")
                .arg(escLit(obj));
        }
        return QStringLiteral("SELECT sql FROM duckdb_tables() WHERE table_name = '%1';")
            .arg(escLit(obj));
    }
    if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::PostgreSQL) {
        if (objKind == QLatin1String("view")) {
            return QStringLiteral("SELECT pg_catalog.pg_get_viewdef('%1'::regclass, true);")
                .arg(escLit(qualified));
        }
        if (objKind == QLatin1String("function") || objKind == QLatin1String("procedure")) {
            return QStringLiteral("SELECT pg_catalog.pg_get_functiondef(p.oid) FROM pg_catalog.pg_proc p WHERE p.proname = '%1';")
                .arg(escLit(obj));
        }
    }
    return {};
}

QStringList buildMysqlDumpTransactionFlags(MysqlDumpConsistencyMode mode,
                                           const QString& dominantTableEngine,
                                           bool flushLogs,
                                           int gtidPurgedMode) {
    MysqlDumpConsistencyMode resolved = mode;
    if (resolved == MysqlDumpConsistencyMode::Auto) {
        const QString engine = dominantTableEngine.trimmed().toUpper();
        if (engine == QLatin1String("MYISAM") || engine == QLatin1String("ARIA") ||
            engine == QLatin1String("CSV") || engine == QLatin1String("MEMORY")) {
            resolved = MysqlDumpConsistencyMode::LockTables;
        } else {
            resolved = MysqlDumpConsistencyMode::SingleTransaction;
        }
    }

    QStringList flags;
    switch (resolved) {
    case MysqlDumpConsistencyMode::SingleTransaction:
        flags << QStringLiteral("--single-transaction") << QStringLiteral("--quick");
        break;
    case MysqlDumpConsistencyMode::LockTables:
        flags << QStringLiteral("--lock-tables");
        break;
    case MysqlDumpConsistencyMode::None:
        flags << QStringLiteral("--skip-lock-tables");
        break;
    case MysqlDumpConsistencyMode::Auto:
        break;
    }

    if (flushLogs)
        flags << QStringLiteral("--flush-logs");

    if (gtidPurgedMode == 1)
        flags << QStringLiteral("--set-gtid-purged=OFF");
    else if (gtidPurgedMode == 2)
        flags << QStringLiteral("--set-gtid-purged=ON");
    else if (gtidPurgedMode == 3)
        flags << QStringLiteral("--set-gtid-purged=AUTO");

    return flags;
}

namespace {
QString pgCronEscapeLiteral(QString value) {
    if (value.contains(QChar::Null))
        throw std::runtime_error("SQL 字面量包含非法空字符。");
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}
} // namespace

QString buildPgCronListJobsSql(bool includeRecentRuns) {
    if (!includeRecentRuns) {
        return QStringLiteral(
            "SELECT jobid, schedule, command, nodename, nodeport, database, username, active, jobname "
            "FROM cron.job ORDER BY jobid;");
    }
    return QStringLiteral(
        "SELECT j.jobid, j.schedule, j.command, j.nodename, j.nodeport, j.database, j.username, j.active, j.jobname, "
        "r.status AS last_status, r.return_message AS last_message, r.start_time AS last_run_start, r.end_time AS last_run_end "
        "FROM cron.job j "
        "LEFT JOIN LATERAL ("
        "SELECT status, return_message, start_time, end_time FROM cron.job_run_details d "
        "WHERE d.jobid = j.jobid ORDER BY d.start_time DESC LIMIT 1"
        ") r ON true "
        "ORDER BY j.jobid;");
}

QString buildPgCronScheduleJobSql(const QString& jobName,
                                  const QString& cronSchedule,
                                  const QString& commandSql,
                                  const QString& databaseName) {
    const QString name = jobName.trimmed();
    const QString sched = cronSchedule.trimmed();
    const QString cmd = commandSql.trimmed();
    if (name.isEmpty() || sched.isEmpty() || cmd.isEmpty() ||
        name.contains(QChar::Null) || sched.contains(QChar::Null) || cmd.contains(QChar::Null)) {
        throw std::runtime_error("pg_cron 任务名称、调度表达式与 SQL 命令均不能为空。");
    }

    static const QRegularExpression kMacroRe(
        QStringLiteral("^@(?:yearly|annually|monthly|weekly|daily|midnight|hourly|reboot)$"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kIntervalRe(
        QStringLiteral("^\\d{1,4}\\s+seconds?$"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kCronFieldRe(QStringLiteral("^[0-9A-Za-z*/,-]+$"));
    const QStringList fields = sched.split(QRegularExpression(QStringLiteral("\\s+")), Qt::SkipEmptyParts);
    bool validSched = kMacroRe.match(sched).hasMatch() || kIntervalRe.match(sched).hasMatch();
    if (!validSched && (fields.size() == 5 || fields.size() == 6)) {
        validSched = std::all_of(fields.cbegin(), fields.cend(), [](const QString& f) {
            return kCronFieldRe.match(f).hasMatch();
        });
    }
    if (!validSched)
        throw std::runtime_error("pg_cron 调度表达式格式无效。");

    const QString db = databaseName.trimmed();
    if (db.isEmpty()) {
        return QStringLiteral("SELECT cron.schedule(%1, %2, %3);")
            .arg(pgCronEscapeLiteral(name), pgCronEscapeLiteral(sched), pgCronEscapeLiteral(cmd));
    }
    return QStringLiteral("SELECT cron.schedule_in_database(%1, %2, %3, %4);")
        .arg(pgCronEscapeLiteral(name), pgCronEscapeLiteral(sched), pgCronEscapeLiteral(cmd), pgCronEscapeLiteral(db));
}

QString buildPgCronUnscheduleSql(const QString& jobNameOrId, bool byJobId) {
    const QString trimmed = jobNameOrId.trimmed();
    if (trimmed.isEmpty() || trimmed.contains(QChar::Null))
        throw std::runtime_error("pg_cron 任务标识不能为空。");
    if (byJobId) {
        bool ok = false;
        const qint64 jobId = trimmed.toLongLong(&ok);
        if (!ok || jobId <= 0)
            throw std::runtime_error("pg_cron 任务 ID 必须为正整数。");
        return QStringLiteral("SELECT cron.unschedule(%1);").arg(jobId);
    }
    return QStringLiteral("SELECT cron.unschedule(%1);").arg(pgCronEscapeLiteral(trimmed));
}

QStringList buildDuckDbExtensionSql(const QString& extensionName,
                                    bool installIfMissing,
                                    const QString& repository) {
    const QString ext = extensionName.trimmed();
    static const QRegularExpression kExtRe(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]{0,63}$"));
    if (!kExtRe.match(ext).hasMatch())
        throw std::runtime_error("DuckDB 扩展名称无效。");

    const QString repo = repository.trimmed();
    static const QRegularExpression kRepoRe(QStringLiteral("^[A-Za-z0-9_/-]{1,64}$"));
    if (!repo.isEmpty() && !kRepoRe.match(repo).hasMatch())
        throw std::runtime_error("DuckDB 扩展仓库名称无效。");

    QStringList stmts;
    if (installIfMissing) {
        if (repo.isEmpty())
            stmts << QStringLiteral("INSTALL %1;").arg(ext);
        else
            stmts << QStringLiteral("INSTALL %1 FROM %2;").arg(ext, repo);
    }
    stmts << QStringLiteral("LOAD %1;").arg(ext);
    return stmts;
}

QStringList buildMultiDatabaseBackupFlags(DatabaseKind kind,
                                          const QStringList& databases,
                                          bool allDatabases) {
    auto safeDbName = [](const QString& raw) -> QString {
        const QString trimmed = raw.trimmed();
        if (trimmed.isEmpty() || trimmed.contains(QChar::Null) ||
            trimmed.contains(QLatin1Char(';')) || trimmed.contains(QLatin1Char('\n')) ||
            trimmed.contains(QLatin1Char('\r'))) {
            throw std::runtime_error("备份数据库名称包含非法字符。");
        }
        return trimmed;
    };

    if (isMySqlFamily(kind)) {
        if (allDatabases)
            return QStringList{QStringLiteral("--all-databases")};
        QStringList args;
        QStringList validDbs;
        for (const QString& db : databases) {
            if (!db.trimmed().isEmpty())
                validDbs << safeDbName(db);
        }
        if (validDbs.isEmpty())
            throw std::runtime_error("多库备份至少需要指定一个有效数据库。");
        args << QStringLiteral("--databases");
        args << validDbs;
        return args;
    }

    if (allDatabases)
        return QStringList{QStringLiteral("--all")};

    QStringList args;
    for (const QString& db : databases) {
        if (!db.trimmed().isEmpty())
            args << (QStringLiteral("--dbname=") + safeDbName(db));
    }
    if (args.isEmpty())
        throw std::runtime_error("多库备份至少需要指定一个有效数据库。");
    return args;
}

RestoreProgressSnapshot computeRestoreProgressSnapshot(qint64 processedBytes,
                                                       qint64 totalBytes,
                                                       qint64 executedStatements,
                                                       qint64 elapsedMs) {
    RestoreProgressSnapshot snap;
    snap.processedBytes = qMax<qint64>(0, processedBytes);
    snap.totalBytes = qMax<qint64>(0, totalBytes);
    snap.executedStatements = qMax<qint64>(0, executedStatements);

    if (snap.totalBytes > 0) {
        const double rawPct = (double(snap.processedBytes) * 100.0) / double(snap.totalBytes);
        snap.percent = qBound(0.0, rawPct, 100.0);
        if (elapsedMs > 0 && snap.processedBytes > 0 && snap.processedBytes < snap.totalBytes) {
            const double bytesPerMs = double(snap.processedBytes) / double(elapsedMs);
            if (bytesPerMs > 0.0) {
                const double remainingMs = double(snap.totalBytes - snap.processedBytes) / bytesPerMs;
                snap.etaSeconds = qMax<qint64>(0, qint64(remainingMs / 1000.0));
            }
        } else if (snap.processedBytes >= snap.totalBytes) {
            snap.etaSeconds = 0;
        }
    }

    snap.formattedSummary = QStringLiteral("%1% (%2/%3 bytes, %4 statements)")
                                .arg(QString::number(snap.percent, 'f', 1))
                                .arg(snap.processedBytes)
                                .arg(snap.totalBytes)
                                .arg(snap.executedStatements);
    return snap;
}

SqliteExtensionValidationSpec validateSqliteExtensionSpec(const QString& extensionPath,
                                                            const QString& entryPoint) {
    SqliteExtensionValidationSpec spec;
    const QString trimmedPath = extensionPath.trimmed();
    if (trimmedPath.isEmpty() || trimmedPath.contains(QChar::Null) ||
        trimmedPath.contains(QLatin1Char('\n')) || trimmedPath.contains(QLatin1Char('\r'))) {
        spec.error = QStringLiteral("SQLite 扩展路径不能为空或包含控制字符。");
        return spec;
    }
    if (trimmedPath.contains(QLatin1String(".."))) {
        spec.error = QStringLiteral("SQLite 扩展路径不允许包含上级目录跳转。");
        return spec;
    }

    const QString lowerPath = trimmedPath.toLower();
    if (!lowerPath.endsWith(QLatin1String(".so")) &&
        !lowerPath.endsWith(QLatin1String(".dylib")) &&
        !lowerPath.endsWith(QLatin1String(".dll"))) {
        spec.error = QStringLiteral("SQLite 扩展文件必须为 .so / .dylib / .dll 动态库。");
        return spec;
    }

    const QString ep = entryPoint.trimmed();
    static const QRegularExpression kEntryRe(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]{0,127}$"));
    if (!ep.isEmpty() && !kEntryRe.match(ep).hasMatch()) {
        spec.error = QStringLiteral("SQLite 扩展入口函数名格式无效。");
        return spec;
    }

    spec.valid = true;
    spec.normalizedPath = QDir::cleanPath(trimmedPath);
    spec.entryPoint = ep;
    return spec;
}

QStringList buildSqlCipherSessionPragmaPlan(int kdfIter,
                                            int cipherPageSize,
                                            int cipherCompatibility) {
    const int compat = qBound(1, cipherCompatibility, 4);
    const int boundedIter = qBound(1000, kdfIter, 2000000);
    int pageSize = 4096;
    if (cipherPageSize >= 512 && cipherPageSize <= 65536 &&
        (cipherPageSize & (cipherPageSize - 1)) == 0) {
        pageSize = cipherPageSize;
    }
    return QStringList{
        QStringLiteral("PRAGMA cipher_compatibility = %1;").arg(compat),
        QStringLiteral("PRAGMA kdf_iter = %1;").arg(boundedIter),
        QStringLiteral("PRAGMA cipher_page_size = %1;").arg(pageSize)
    };
}

QString buildTdengineAllTablesCatalogSql(const QString& databaseName) {
    const QString db = databaseName.trimmed();
    static const QRegularExpression kDbRe(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]{0,63}$"));
    if (!kDbRe.match(db).hasMatch())
        throw std::runtime_error("TDengine 数据库名称无效。");
    QString lit = db;
    lit.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
        "SELECT table_name, stable_name, type AS table_kind "
        "FROM information_schema.ins_tables WHERE db_name = '%1' "
        "UNION ALL "
        "SELECT stable_name AS table_name, stable_name, 'SUPER_TABLE' AS table_kind "
        "FROM information_schema.ins_stables WHERE db_name = '%1' "
        "ORDER BY table_kind, table_name;")
        .arg(lit);
}

QString buildMysqlCollationsForCharsetSql(const QString& charsetName, bool mysql8OrNewer) {
    const QString cs = charsetName.trimmed();
    static const QRegularExpression kCsRe(QStringLiteral("^[A-Za-z0-9_]{1,32}$"));
    if (!kCsRe.match(cs).hasMatch())
        throw std::runtime_error("MySQL 字符集名称格式无效。");

    if (mysql8OrNewer) {
        return QStringLiteral(
            "SELECT COLLATION_NAME, CHARACTER_SET_NAME, IS_DEFAULT, IS_COMPILED, SORTLEN "
            "FROM information_schema.COLLATIONS "
            "WHERE CHARACTER_SET_NAME = '%1' "
            "ORDER BY IS_DEFAULT DESC, COLLATION_NAME ASC;")
            .arg(cs);
    }
    return QStringLiteral("SHOW COLLATION WHERE Charset = '%1';").arg(cs);
}

QString buildMysqlDuplicateDatabasePlanSql(const QString& sourceDb,
                                           const QString& targetDb,
                                           const QStringList& tableNames,
                                           bool copyData) {
    const QString src = sourceDb.trimmed();
    const QString dst = targetDb.trimmed();
    if (src.isEmpty() || dst.isEmpty() || src.contains(QChar::Null) || dst.contains(QChar::Null))
        throw std::runtime_error("MySQL 复制源库或目标库名称不能为空。");
    if (QString::compare(src, dst, Qt::CaseInsensitive) == 0)
        throw std::runtime_error("MySQL 目标库名称不能与源库相同。");

    const QString qSrcDb = quoteIdentifier(src, DatabaseKind::MySQL);
    const QString qDstDb = quoteIdentifier(dst, DatabaseKind::MySQL);
    QStringList stmts;
    stmts << QStringLiteral("CREATE DATABASE IF NOT EXISTS %1;").arg(qDstDb);

    for (const QString& rawTbl : tableNames) {
        const QString tbl = rawTbl.trimmed();
        if (tbl.isEmpty() || tbl.contains(QChar::Null))
            continue;
        const QString qTbl = quoteIdentifier(tbl, DatabaseKind::MySQL);
        stmts << QStringLiteral("CREATE TABLE %1.%2 LIKE %3.%2;").arg(qDstDb, qTbl, qSrcDb);
        if (copyData)
            stmts << QStringLiteral("INSERT INTO %1.%2 SELECT * FROM %3.%2;").arg(qDstDb, qTbl, qSrcDb);
    }
    return stmts.join(QLatin1Char('\n'));
}

QString formatSqlServerIdentityClause(qint64 seed, qint64 increment) {
    if (increment == 0)
        throw std::runtime_error("SQL Server IDENTITY 步长不能为零。");
    return QStringLiteral("IDENTITY(%1, %2)").arg(seed).arg(increment);
}

QString buildSqlServerAllSchemasMetadataSql(const QString& columnNameFilter) {
    QString filterClause;
    QString f = columnNameFilter.trimmed();
    if (!f.isEmpty()) {
        f.replace(QLatin1Char('\''), QStringLiteral("''"));
        f.replace(QLatin1Char('%'), QStringLiteral("[%]"));
        f.replace(QLatin1Char('_'), QStringLiteral("[_]"));
        filterClause = QStringLiteral(" AND c.name LIKE N'%%1%'").arg(f);
    }
    return QStringLiteral(
        "SELECT s.name AS schema_name, t.name AS table_name, c.name AS column_name, "
        "ty.name AS data_type, c.max_length, c.precision, c.scale, c.is_nullable "
        "FROM sys.columns c "
        "JOIN sys.tables t ON t.object_id = c.object_id "
        "JOIN sys.schemas s ON s.schema_id = t.schema_id "
        "JOIN sys.types ty ON ty.user_type_id = c.user_type_id "
        "WHERE t.is_ms_shipped = 0%1 "
        "ORDER BY s.name, t.name, c.column_id;")
        .arg(filterClause);
}

QString buildSqlServerBackupDatabaseSql(const QString& databaseName,
                                        const QString& backupDiskPath,
                                        bool differential,
                                        bool compression,
                                        bool copyOnly) {
    const QString db = databaseName.trimmed();
    QString disk = backupDiskPath.trimmed();
    if (db.isEmpty() || disk.isEmpty() || db.contains(QChar::Null) ||
        disk.contains(QChar::Null) || disk.contains(QLatin1Char('\n')) ||
        disk.contains(QLatin1Char('\r'))) {
        throw std::runtime_error("SQL Server 备份库名与目标文件路径不能为空。");
    }

    QStringList withOpts;
    if (differential) withOpts << QStringLiteral("DIFFERENTIAL");
    if (copyOnly) withOpts << QStringLiteral("COPY_ONLY");
    if (compression) withOpts << QStringLiteral("COMPRESSION");
    withOpts << QStringLiteral("STATS = 5");

    disk.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("BACKUP DATABASE %1 TO DISK = N'%2' WITH %3;")
        .arg(quoteIdentifier(db, DatabaseKind::SQLServer), disk, withOpts.join(QStringLiteral(", ")));
}

QString buildAzureSqlDatabasesCatalogSql(bool includeOffline) {
    return QStringLiteral(
        "SELECT name, database_id, state_desc, collation_name "
        "FROM sys.databases "
        "WHERE database_id > 0%1 "
        "ORDER BY name;")
        .arg(includeOffline ? QString() : QStringLiteral(" AND state = 0"));
}

QString buildViewColumnsCatalogSql(DatabaseKind kind,
                                   const QString& schema,
                                   const QString& viewName) {
    QString s = schema.trimmed();
    QString v = viewName.trimmed();
    if (v.isEmpty() || s.contains(QChar::Null) || v.contains(QChar::Null))
        return {};

    auto sqLit = [](QString val) {
        val.replace(QLatin1Char('\''), QStringLiteral("''"));
        return QLatin1Char('\'') + val + QLatin1Char('\'');
    };

    if (kind == DatabaseKind::PostgreSQL || usesPostgresCompatibleSql(kind) ||
        isDistributedPostgres(kind)) {
        return QStringLiteral(
            "SELECT a.attname AS column_name, "
            "pg_catalog.format_type(a.atttypid, a.atttypmod) AS data_type, "
            "NOT a.attnotnull AS is_nullable, a.attnum AS ordinal_position "
            "FROM pg_catalog.pg_attribute a "
            "JOIN pg_catalog.pg_class c ON c.oid = a.attrelid "
            "JOIN pg_catalog.pg_namespace ns ON ns.oid = c.relnamespace "
            "WHERE ns.nspname = %1 AND c.relname = %2 "
            "AND c.relkind IN ('v', 'm') AND a.attnum > 0 AND NOT a.attisdropped "
            "ORDER BY a.attnum;")
            .arg(sqLit(s.isEmpty() ? QStringLiteral("public") : s), sqLit(v));
    }

    if (kind == DatabaseKind::Oracle || kind == DatabaseKind::Dameng ||
        kind == DatabaseKind::OceanBaseOracle) {
        return QStringLiteral(
            "SELECT COLUMN_NAME, DATA_TYPE, NULLABLE, COLUMN_ID "
            "FROM ALL_TAB_COLUMNS "
            "WHERE OWNER = %1 AND TABLE_NAME = %2 "
            "ORDER BY COLUMN_ID;")
            .arg(sqLit(s.toUpper()), sqLit(v.toUpper()));
    }

    if (kind == DatabaseKind::SQLServer) {
        return QStringLiteral(
            "SELECT COLUMN_NAME, DATA_TYPE, IS_NULLABLE, ORDINAL_POSITION "
            "FROM INFORMATION_SCHEMA.COLUMNS "
            "WHERE TABLE_SCHEMA = N%1 AND TABLE_NAME = N%2 "
            "ORDER BY ORDINAL_POSITION;")
            .arg(sqLit(s.isEmpty() ? QStringLiteral("dbo") : s), sqLit(v));
    }

    return QStringLiteral(
        "SELECT COLUMN_NAME, COLUMN_TYPE, IS_NULLABLE, ORDINAL_POSITION "
        "FROM INFORMATION_SCHEMA.COLUMNS "
        "WHERE TABLE_SCHEMA = %1 AND TABLE_NAME = %2 "
        "ORDER BY ORDINAL_POSITION;")
        .arg(sqLit(s), sqLit(v));
}

QString stripTrailingSemicolonsForOracleRpc(const QString& sql) {
    return QString::fromStdString(sql::oracleRpcStatement(sql.toStdString())).trimmed();
}

QString escapeLikePatternForDialect(DatabaseKind kind, const QString& rawLiteral) {
    QString out;
    out.reserve(rawLiteral.size() + 8);
    if (kind == DatabaseKind::SQLServer) {
        for (const QChar ch : rawLiteral) {
            if (ch == QLatin1Char('[') || ch == QLatin1Char('%') || ch == QLatin1Char('_'))
                out.append(QLatin1Char('[')).append(ch).append(QLatin1Char(']'));
            else
                out.append(ch);
        }
        return out;
    }
    for (const QChar ch : rawLiteral) {
        if (ch == QLatin1Char('\\') || ch == QLatin1Char('%') || ch == QLatin1Char('_'))
            out.append(QLatin1Char('\\'));
        out.append(ch);
    }
    return out;
}

bool isProxySqlAdminEndpoint(DatabaseKind kind,
                             int port,
                             const QString& serverVersionHint) {
    if (!isMySqlFamily(kind))
        return false;
    return port == 6032 || serverVersionHint.contains(QLatin1String("proxysql"), Qt::CaseInsensitive);
}

QString buildProxySqlAdminTablesCatalogSql(const QString& schema) {
    const QString s = schema.trimmed().isEmpty() ? QStringLiteral("main") : schema.trimmed();
    static const QRegularExpression kSchemaRe(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]{0,63}$"));
    if (!kSchemaRe.match(s).hasMatch())
        return {};
    return QStringLiteral("SHOW TABLES FROM %1;").arg(quoteIdentifier(s, DatabaseKind::MySQL));
}

int defaultPortForOceanBaseMode(DatabaseKind kind, bool viaObProxy) {
    if (kind == DatabaseKind::OceanBase || kind == DatabaseKind::OceanBaseOracle)
        return viaObProxy ? 2883 : 2881;
    if (kind == DatabaseKind::Oracle)
        return 1521;
    return 3306;
}

int adaptOceanBasePortOnModeSwitch(int currentPort,
                                   DatabaseKind oldKind,
                                   DatabaseKind newKind,
                                   bool viaObProxy) {
    const int newDefault = defaultPortForOceanBaseMode(newKind, viaObProxy);
    if (currentPort <= 0)
        return newDefault;

    const bool isKnownDefault =
        (currentPort == defaultPortForOceanBaseMode(oldKind, viaObProxy) ||
         currentPort == 3306 || currentPort == 1521 ||
         currentPort == 2881 || currentPort == 2883);
    return isKnownDefault ? newDefault : currentPort;
}

QString wrapSqlServerExecProcWithNocount(const QString& execSql) {
    const QString trimmed = execSql.trimmed();
    if (trimmed.isEmpty())
        return {};
    static const QRegularExpression kNocountRe(
        QStringLiteral("\\bSET\\s+NOCOUNT\\s+ON\\b"),
        QRegularExpression::CaseInsensitiveOption);
    if (kNocountRe.match(trimmed).hasMatch())
        return trimmed;
    return QStringLiteral("SET NOCOUNT ON;\n") + trimmed;
}

QStringList postgresFallbackMaintenanceDatabases(const QString& configuredDatabase,
                                               const QString& username) {
    QStringList out;
    auto appendUnique = [&out](const QString& name) {
        const QString t = name.trimmed();
        if (!t.isEmpty() && !out.contains(t))
            out.append(t);
    };
    appendUnique(configuredDatabase);
    appendUnique(QStringLiteral("postgres"));
    appendUnique(QStringLiteral("template1"));
    appendUnique(username);
    return out;
}

SqlServerDatabaseState classifySqlServerDatabaseState(const QString& stateDesc) {
    const QString s = stateDesc.trimmed().toUpper();
    if (s == QLatin1String("ONLINE"))     return SqlServerDatabaseState::Online;
    if (s == QLatin1String("OFFLINE"))    return SqlServerDatabaseState::Offline;
    if (s == QLatin1String("RESTORING"))  return SqlServerDatabaseState::Restoring;
    if (s == QLatin1String("RECOVERING")) return SqlServerDatabaseState::Recovering;
    if (s == QLatin1String("SUSPECT"))    return SqlServerDatabaseState::Suspect;
    if (s == QLatin1String("EMERGENCY"))  return SqlServerDatabaseState::Emergency;
    return SqlServerDatabaseState::Unknown;
}

bool isSqlServerDatabaseBrowsable(SqlServerDatabaseState state) {
    return state == SqlServerDatabaseState::Online;
}

bool isZeroDatePlaceholder(const QString& rawDateText) {
    static const QRegularExpression kZeroDateRe(
        QStringLiteral("^0000-00-00(?:[T ]00:00:00(?:\\.0+)?)?$"));
    return kZeroDateRe.match(rawDateText.trimmed()).hasMatch();
}

bool canSwitchDatabaseInCurrentSession(DatabaseKind kind,
                                       bool inActiveTransaction,
                                       QString* reason) {
    if (kind == DatabaseKind::SQLServer && inActiveTransaction) {
        if (reason)
            *reason = QStringLiteral("SQL Server 活动事务中无法切换数据库，请先提交或回滚事务。");
        return false;
    }
    return true;
}

QStringList buildPostgresForceDropDatabaseSql(const QString& databaseName,
                                              int pgMajorVersion) {
    const QString db = databaseName.trimmed();
    if (db.isEmpty() || db.contains(QChar::Null) ||
        db.contains(QLatin1Char('\r')) || db.contains(QLatin1Char('\n'))) {
        return {};
    }

    const QString quotedDb = quoteIdentifier(db, DatabaseKind::PostgreSQL);
    if (pgMajorVersion >= 13) {
        return {QStringLiteral("DROP DATABASE %1 WITH (FORCE);").arg(quotedDb)};
    }

    QString escapedLiteral = db;
    escapedLiteral.replace(QLatin1Char('\''), QStringLiteral("''"));
    return {
        QStringLiteral(
            "SELECT pg_terminate_backend(pid) FROM pg_stat_activity "
            "WHERE datname = '%1' AND pid <> pg_backend_pid();")
            .arg(escapedLiteral),
        QStringLiteral("DROP DATABASE %1;").arg(quotedDb)
    };
}

QString resolveDatabaseNameOnReconnect(const QString& lastActiveDatabase,
                                       const QString& configuredDefaultDatabase) {
    const QString active = lastActiveDatabase.trimmed();
    if (!active.isEmpty())
        return active;
    return configuredDefaultDatabase.trimmed();
}

QString buildPostgresDatabasesCatalogSql(bool showAllDatabases, bool showTemplates) {
    QString sql = QStringLiteral("SELECT datname FROM pg_database WHERE datallowconn = true ");
    if (!showTemplates)
        sql += QStringLiteral("AND datistemplate = false ");
    if (!showAllDatabases)
        sql += QStringLiteral("AND datname <> 'postgres' ");
    sql += QStringLiteral("ORDER BY datname;");
    return sql;
}

QString resolveColumnKeyBadgeRole(bool isPrimaryKey,
                                  bool isForeignKey,
                                  bool isUnique) {
    if (isPrimaryKey && isForeignKey)
        return QStringLiteral("PK+FK");
    if (isPrimaryKey)
        return QStringLiteral("PK");
    if (isForeignKey)
        return QStringLiteral("FK");
    if (isUnique)
        return QStringLiteral("UQ");
    return {};
}

bool isProxySqlHostgroupLockError(const QString& serverError) {
    const QString err = serverError.trimmed();
    return err.contains(QLatin1String("9006")) ||
           err.contains(QLatin1String("locked to hostgroup"), Qt::CaseInsensitive);
}

QString buildPostgresSafePreviewCastExpr(const QString& quotedColumn,
                                         const QString& columnType,
                                         int maxChars) {
    const QString col = quotedColumn.trimmed();
    if (col.isEmpty())
        return {};
    const int cap = qBound(32, maxChars, 65536);
    const QString t = columnType.trimmed().toLower();
    if (t == QLatin1String("xml") || t == QLatin1String("json") || t == QLatin1String("jsonb") ||
        t == QLatin1String("geometry") || t == QLatin1String("geography") ||
        t == QLatin1String("bytea") || t == QLatin1String("tsvector") || t == QLatin1String("uuid")) {
        return QStringLiteral("left((%1)::text, %2)").arg(col).arg(cap);
    }
    return QStringLiteral("left(%1::text, %2)").arg(col).arg(cap);
}

QStringList kingbaseFallbackDefaultDatabases(const QString& configuredDb) {
    QStringList out;
    auto addUnique = [&out](const QString& name) {
        const QString t = name.trimmed();
        if (!t.isEmpty() && !out.contains(t))
            out.append(t);
    };
    addUnique(configuredDb);
    addUnique(QStringLiteral("test"));
    addUnique(QStringLiteral("kingbase"));
    addUnique(QStringLiteral("security"));
    addUnique(QStringLiteral("template1"));
    return out;
}

QString buildStarRocksDropViewOrMViewSql(const QString& database,
                                         const QString& name,
                                         bool isMaterializedView) {
    const QString obj = name.trimmed();
    if (obj.isEmpty())
        return {};
    const QString db = database.trimmed();
    const QString target = db.isEmpty()
                               ? quoteIdentifier(obj, DatabaseKind::StarRocks)
                               : (quoteIdentifier(db, DatabaseKind::StarRocks) + QLatin1Char('.') +
                                  quoteIdentifier(obj, DatabaseKind::StarRocks));
    return QStringLiteral("DROP %1 IF EXISTS %2;")
        .arg(isMaterializedView ? QStringLiteral("MATERIALIZED VIEW") : QStringLiteral("VIEW"),
             target);
}

bool starRocksTableSupportsRowUpdate(const QString& tableModel) {
    const QString m = tableModel.trimmed().toUpper();
    return m == QLatin1String("PRIMARY_KEYS") ||
           m == QLatin1String("PRIMARY KEY") ||
           m == QLatin1String("UNIQUE_KEYS") ||
           m == QLatin1String("UNIQUE KEY");
}

QString quoteDamengObjectPreservingCase(const QString& schema,
                                        const QString& tableName) {
    const QString tbl = tableName.trimmed();
    if (tbl.isEmpty())
        return {};
    auto qDm = [](const QString& id) {
        QString s = id.trimmed();
        s.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + s + QLatin1Char('"');
    };
    const QString sch = schema.trimmed();
    if (sch.isEmpty())
        return qDm(tbl);
    return qDm(sch) + QLatin1Char('.') + qDm(tbl);
}

QString appendSqlServerTableHint(const QString& tableRefSql, const QString& hint) {
    const QString ref = tableRefSql.trimmed();
    if (ref.isEmpty())
        return {};
    const QString h = hint.trimmed().toUpper();
    if (h != QLatin1String("NOLOCK") && h != QLatin1String("READUNCOMMITTED") &&
        h != QLatin1String("READCOMMITTED") && h != QLatin1String("READPAST") &&
        h != QLatin1String("UPDLOCK") && h != QLatin1String("HOLDLOCK") &&
        h != QLatin1String("ROWLOCK") && h != QLatin1String("TABLOCK")) {
        return ref;
    }
    return QStringLiteral("%1 WITH (%2)").arg(ref, h);
}

bool canApplyClickHouseSessionSetting(bool readOnlySession, const QString& settingName) {
    if (readOnlySession && !settingName.trimmed().isEmpty())
        return false;
    return !settingName.trimmed().isEmpty();
}

bool postgresColumnTypeNeedsTextCastForLeft(const QString& columnType) {
    const QString t = columnType.trimmed().toLower();
    if (t.isEmpty())
        return false;
    if (t.endsWith(QStringLiteral("[]")) || t.startsWith(QLatin1Char('_')))
        return true;
    return t == QLatin1String("xml") || t == QLatin1String("json") ||
           t == QLatin1String("jsonb") || t == QLatin1String("geometry") ||
           t == QLatin1String("geography") || t == QLatin1String("bytea") ||
           t == QLatin1String("tsvector") || t == QLatin1String("uuid") ||
           t == QLatin1String("inet") || t == QLatin1String("cidr");
}

QString diagnoseMysqlCachingSha2PasswordError(const QString& serverError) {
    const QString e = serverError.trimmed().toLower();
    if (e.contains(QLatin1String("caching_sha2_password")) ||
        e.contains(QLatin1String("public key retrieval is not allowed")) ||
        e.contains(QLatin1String("rsa public key is not available"))) {
        return QStringLiteral("MySQL 服务端使用 caching_sha2_password 认证插件：请启用 SSL/TLS 加密连接，或在高级驱动参数中开启 allowPublicKeyRetrieval=true。");
    }
    return {};
}

bool isPgDumpVersionCompatible(int toolMajorVersion, int serverMajorVersion) {
    if (toolMajorVersion <= 0 || serverMajorVersion <= 0)
        return false;
    return toolMajorVersion >= serverMajorVersion && serverMajorVersion >= 10;
}

int parsePgToolMajorVersion(const QString& versionOutput) {
    static const QRegularExpression pgVerRe(QStringLiteral("(?:PostgreSQL\\)?\\s*|pg_dump\\s+)(\\d+)(?:\\.\\d+)?"));
    const auto m = pgVerRe.match(versionOutput);
    if (!m.hasMatch())
        return 0;
    bool ok = false;
    const int ver = m.captured(1).toInt(&ok);
    return ok ? ver : 0;
}

QString resolveRestoreTargetDatabase(const QString& selectedDatabase,
                                     const QString& profileDefaultDatabase,
                                     const QStringList& availableDatabases) {
    const QString sel = selectedDatabase.trimmed();
    if (!sel.isEmpty())
        return sel;
    const QString prof = profileDefaultDatabase.trimmed();
    if (!prof.isEmpty())
        return prof;
    for (const QString& db : availableDatabases) {
        const QString trimmed = db.trimmed();
        if (!trimmed.isEmpty() &&
            trimmed != QLatin1String("template0") &&
            trimmed != QLatin1String("template1"))
            return trimmed;
    }
    return {};
}

QStringList filterExportScopeDatabases(const QStringList& allDatabases,
                                       const QString& activeDatabase,
                                       bool exportAllDatabases) {
    if (exportAllDatabases)
        return allDatabases;
    const QString active = activeDatabase.trimmed();
    if (active.isEmpty())
        return allDatabases;
    QStringList filtered;
    for (const QString& db : allDatabases) {
        if (db.compare(active, Qt::CaseInsensitive) == 0)
            filtered << db;
    }
    if (filtered.isEmpty())
        filtered << active;
    return filtered;
}

QStringList normalizeBackupFileExtensions(const QStringList& rawExtensions) {
    QStringList out;
    QSet<QString> seen;
    for (const QString& raw : rawExtensions) {
        QString ext = raw.trimmed().toLower();
        if (ext.isEmpty())
            continue;
        if (!ext.startsWith(QLatin1Char('.')))
            ext.prepend(QLatin1Char('.'));
        if (!seen.contains(ext)) {
            seen.insert(ext);
            out.append(ext);
        }
    }
    if (out.isEmpty()) {
        out << QStringLiteral(".sql") << QStringLiteral(".dump")
            << QStringLiteral(".backup") << QStringLiteral(".tar")
            << QStringLiteral(".gz");
    }
    return out;
}

bool validateLocalDumpOutputPath(const QString& localFilePath, QString* errorOut) {
    const QString path = localFilePath.trimmed();
    if (path.isEmpty() || path.contains(QChar::Null)) {
        if (errorOut) *errorOut = QStringLiteral("请指定有效的本地导出文件路径。");
        return false;
    }
    const QFileInfo fi(path);
    if (fi.isDir() || path.endsWith(QLatin1Char('/')) || path.endsWith(QLatin1Char('\\'))) {
        if (errorOut) *errorOut = QStringLiteral("导出输出路径不能仅是目录，请包含文件名。");
        return false;
    }
    if (fi.fileName().trimmed().isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("本地导出文件名无效。");
        return false;
    }
    return true;
}

BackupPreflightReport validateAndPrepareBackupTarget(DatabaseKind kind,
                                                     const QString& outputFilePath,
                                                     const QString& binaryPath,
                                                     bool ensureParentDir) {
    BackupPreflightReport report;
    const QString outPath = outputFilePath.trimmed();
    QString pathErr;
    if (!validateLocalDumpOutputPath(outPath, &pathErr)) {
        report.error = pathErr;
        return report;
    }
    const QFileInfo fi(outPath);
    QDir parentDir = fi.dir();
    if (!parentDir.exists()) {
        if (!ensureParentDir || !parentDir.mkpath(QStringLiteral("."))) {
            report.error = quesail::trText(QStringLiteral("备份输出目录不存在且无法创建：%1")).arg(parentDir.absolutePath());
            return report;
        }
        report.createdMissingDirectory = true;
    }
    if (fi.exists())
        report.warnings << quesail::trText(QStringLiteral("目标备份文件已存在，将被安全覆盖：%1")).arg(fi.fileName());
    const QString bin = binaryPath.trimmed();
    if (bin.isEmpty()) {
        report.warnings << QStringLiteral("未指定原生备份可执行文件，将回退至内置 SQL 转储引擎。");
    } else if (!QFileInfo::exists(bin) && bin.contains(QLatin1Char('/'))) {
        report.error = quesail::trText(QStringLiteral("指定的备份工具路径不存在：%1")).arg(bin);
        return report;
    }
    const QString toolLabel = bin.isEmpty()
        ? QStringLiteral("internal-sql-dump")
        : QFileInfo(bin).fileName();
    report.readableCommandSummary = QStringLiteral("[%1] %2 -> %3")
        .arg(databaseKindName(kind), toolLabel, fi.fileName());
    report.ready = true;
    return report;
}

bool isBackupProcessPotentiallyStuck(qint64 idleSecondsWithoutOutput,
                                     qint64 stallThresholdSeconds) {
    const qint64 threshold = qMax<qint64>(30, stallThresholdSeconds);
    return idleSecondsWithoutOutput >= threshold;
}

QStringList buildOptimizedMySqlDumpArgs(const QString& database,
                                        const QStringList& tables,
                                        bool singleTransaction,
                                        bool quick,
                                        bool skipColumnStatistics,
                                        bool extendedInsert) {
    const QString db = database.trimmed();
    if (db.isEmpty() || db.contains(QChar::Null))
        return {};
    QStringList args;
    if (singleTransaction)
        args << QStringLiteral("--single-transaction");
    if (quick)
        args << QStringLiteral("--quick");
    if (skipColumnStatistics)
        args << QStringLiteral("--column-statistics=0");
    if (extendedInsert)
        args << QStringLiteral("--extended-insert");
    args << QStringLiteral("--hex-blob")
         << QStringLiteral("--default-character-set=utf8mb4")
         << db;
    for (const QString& t : tables) {
        const QString clean = t.trimmed();
        if (!clean.isEmpty() && !clean.contains(QChar::Null))
            args << clean;
    }
    return args;
}

bool didDamengNativeExportSucceed(int exitCode,
                                  const QString& stdoutText,
                                  const QString& stderrText) {
    if (exitCode != 0)
        return false;
    const QString combined = stdoutText + QLatin1Char('\n') + stderrText;
    const QString upper = combined.toUpper();
    if (combined.contains(QStringLiteral("成功终止导出")) ||
        combined.contains(QStringLiteral("成功终止导入")) ||
        combined.contains(QStringLiteral("导出成功")) ||
        combined.contains(QStringLiteral("导入成功")) ||
        upper.contains(QLatin1String("EXPORT TERMINATED SUCCESSFULLY")) ||
        upper.contains(QLatin1String("IMPORT TERMINATED SUCCESSFULLY")) ||
        upper.contains(QLatin1String("TERMINATE EXPORT WITH WARNING"))) {
        return true;
    }
    return !upper.contains(QLatin1String("FAIL")) && !combined.contains(QStringLiteral("失败"));
}

bool shouldSkipSlowResultMetadataLookup(DatabaseKind kind,
                                        int columnCount,
                                        bool fastExecuteMode) {
    if (!fastExecuteMode)
        return false;
    if (columnCount > 32)
        return true;
    return isMySqlFamily(kind) || kind == DatabaseKind::StarRocks || kind == DatabaseKind::Doris;
}

QString buildVitessSafeTablesCatalogSql(const QString& keyspace) {
    QString ks = keyspace.trimmed();
    ks.replace(QLatin1Char('\''), QStringLiteral("''"));
    if (ks.isEmpty())
        return QStringLiteral("SHOW FULL TABLES;");
    return QStringLiteral(
        "SELECT TABLE_NAME, TABLE_TYPE "
        "FROM information_schema.TABLES "
        "WHERE TABLE_SCHEMA = '%1' "
        "ORDER BY TABLE_NAME;")
        .arg(ks);
}

QString formatAccurateTableSizeAndRows(qint64 exactRowCount,
                                       qint64 estimatedRowCount,
                                       qint64 dataBytes) {
    const qint64 rows = (exactRowCount >= 0) ? exactRowCount : qMax<qint64>(0, estimatedRowCount);
    const QString rowTag = (exactRowCount >= 0)
        ? QStringLiteral("%1 rows").arg(rows)
        : QStringLiteral("~%1 rows").arg(rows);
    if (dataBytes < 0)
        return rowTag;
    if (dataBytes < 1024)
        return QStringLiteral("%1 (%2 B)").arg(rowTag).arg(dataBytes);
    if (dataBytes < 1024 * 1024)
        return QStringLiteral("%1 (%2 KiB)").arg(rowTag).arg(static_cast<double>(dataBytes) / 1024.0, 0, 'f', 1);
    return QStringLiteral("%1 (%2 MiB)").arg(rowTag).arg(static_cast<double>(dataBytes) / (1024.0 * 1024.0), 0, 'f', 2);
}

QString diagnoseMySqlRestoreExitCode(int exitCode, const QString& stderrText) {
    if (exitCode == 0)
        return {};
    const QString err = stderrText.trimmed();
    if (exitCode == 12) {
        return quesail::trText(QStringLiteral("MySQL/MariaDB 恢复进程返回退出码 12（客户端中断或内存/数据包超限）：请检查 max_allowed_packet 与目标字符集设置。%1"))
            .arg(err.isEmpty() ? QString() : (QLatin1Char(' ') + err));
    }
    return quesail::trText(QStringLiteral("数据库恢复进程异常退出（退出码 %1）：%2")).arg(exitCode).arg(err);
}

bool validateCrossDialectBackupOptions(DatabaseKind kind,
                                       const QString& format,
                                       bool includeSchema,
                                       bool includeData,
                                       QString* errorOut) {
    if (!includeSchema && !includeData) {
        if (errorOut) *errorOut = QStringLiteral("请至少勾选“导出结构”或“导出数据”中的一项。");
        return false;
    }
    const QString fmt = format.trimmed().toLower();
    if ((kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::MySQL ||
         kind == DatabaseKind::MariaDB || kind == DatabaseKind::Db2) &&
        fmt.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("请指定有效的备份输出格式。");
        return false;
    }
    return true;
}

CrossDbExportBatchPlan planChunkedCrossDbExportBatches(qint64 totalRows, int requestedBatchSize) {
    CrossDbExportBatchPlan plan;
    plan.batchSize = (requestedBatchSize <= 0) ? 1000 : qBound(100, requestedBatchSize, 50000);
    if (totalRows <= 0) {
        plan.totalBatches = 0;
        plan.useExplicitCheckpoint = false;
        return plan;
    }
    plan.totalBatches = static_cast<int>((totalRows + plan.batchSize - 1) / plan.batchSize);
    plan.useExplicitCheckpoint = (plan.totalBatches > 1);
    return plan;
}

namespace {

QString stripIdentifierQuotes(QString token) {
    token = token.trimmed();
    while (token.size() >= 2) {
        const QChar first = token.front();
        const QChar last = token.back();
        const bool paired = (first == QLatin1Char('[') && last == QLatin1Char(']')) ||
                            (first == QLatin1Char('"') && last == QLatin1Char('"')) ||
                            (first == QLatin1Char('`') && last == QLatin1Char('`')) ||
                            (first == QLatin1Char('\'') && last == QLatin1Char('\''));
        if (!paired)
            break;
        token = token.mid(1, token.size() - 2).trimmed();
    }
    return token;
}

QString inferObjectKindFromName(const QString& objectName) {
    const QString lower = objectName.trimmed().toLower();
    if (lower.startsWith(QLatin1String("trg_")) || lower.startsWith(QLatin1String("tri_")) ||
        lower.startsWith(QLatin1String("trigger_")))
        return QStringLiteral("trigger");
    if (lower.startsWith(QLatin1String("v_")) || lower.startsWith(QLatin1String("vw_")))
        return QStringLiteral("view");
    if (lower.startsWith(QLatin1String("fn_")) || lower.startsWith(QLatin1String("func_")))
        return QStringLiteral("function");
    if (lower.startsWith(QLatin1String("sp_")) || lower.startsWith(QLatin1String("proc_")))
        return QStringLiteral("procedure");
    if (lower.startsWith(QLatin1String("pkg_")))
        return QStringLiteral("packageSpec");
    return {};
}

ErrorObjectReference buildErrorObjectReference(const QString& rawToken, const QString& explicitKind) {
    ErrorObjectReference out;
    const QString clean = stripIdentifierQuotes(rawToken);
    if (clean.isEmpty())
        return out;
    const int dotIdx = clean.lastIndexOf(QLatin1Char('.'));
    if (dotIdx > 0 && dotIdx + 1 < clean.size()) {
        out.schema = stripIdentifierQuotes(clean.left(dotIdx));
        out.object = stripIdentifierQuotes(clean.mid(dotIdx + 1));
    } else {
        out.object = clean;
    }
    if (out.object.isEmpty())
        return {};
    out.kindHint = explicitKind.isEmpty() ? inferObjectKindFromName(out.object) : explicitKind;
    return out;
}

} // namespace

ErrorObjectReference extractErrorObjectReference(const QString& errorMessage) {
    if (errorMessage.trimmed().isEmpty())
        return {};
    struct Rule {
        QRegularExpression re;
        const char* kindHint;
    };
    static const QString quotedId = QStringLiteral(R"re((?:'([^'\r\n]+)'|"([^"\r\n]+)"|`([^`\r\n]+)`|\[([^\[\]\r\n]+)\]))re");
    static const QString qualifiedQuoted = QStringLiteral(R"re((?:)re") + quotedId + QStringLiteral(R"re(\s*\.\s*)?)re") + quotedId;
    static const QString pgId = QStringLiteral(R"re((?:"([^"\r\n]+)"|([^\s()."',;:\[\]]+)))re");
    static const QString pgQualified = QStringLiteral(R"re((?:)re") + pgId + QStringLiteral(R"re(\s*\.\s*)?)re") + pgId;
    static const auto ci = QRegularExpression::CaseInsensitiveOption;
    static const QVector<Rule> rules{
        {QRegularExpression(QStringLiteral(R"(触发器\s*\[([^\[\]\r\n]+)\])")), "trigger"},
        {QRegularExpression(QStringLiteral(R"(视图\s*\[([^\[\]\r\n]+)\])")), "view"},
        {QRegularExpression(QStringLiteral(R"((?:存储过程|过程)\s*\[([^\[\]\r\n]+)\])")), "procedure"},
        {QRegularExpression(QStringLiteral(R"(函数\s*\[([^\[\]\r\n]+)\])")), "function"},
        {QRegularExpression(QStringLiteral(R"(包体\s*\[([^\[\]\r\n]+)\])")), "packageBody"},
        {QRegularExpression(QStringLiteral(R"(包\s*\[([^\[\]\r\n]+)\])")), "packageSpec"},
        {QRegularExpression(QStringLiteral(R"(对象\s*\[([^\[\]\r\n]+)\])")), ""},
        {QRegularExpression(QStringLiteral(R"(表\s*\[([^\[\]\r\n]+)\])")), "table"},
        {QRegularExpression(QStringLiteral(R"(\bPL/pgSQL\s+function\s+)") + pgQualified + QStringLiteral(R"(\s*\()"), ci), "function"},
        {QRegularExpression(QStringLiteral(R"(\bPL/pgSQL\s+procedure\s+)") + pgQualified + QStringLiteral(R"(\s*\()"), ci), "procedure"},
        {QRegularExpression(QStringLiteral(R"(\btrigger\s+)") + qualifiedQuoted, ci), "trigger"},
        {QRegularExpression(QStringLiteral(R"(\b(?:materialized\s+)?view\s+)") + qualifiedQuoted, ci), "view"},
        {QRegularExpression(QStringLiteral(R"(\bprocedure\s+)") + qualifiedQuoted, ci), "procedure"},
        {QRegularExpression(QStringLiteral(R"(\bfunction\s+)") + qualifiedQuoted, ci), "function"},
        {QRegularExpression(QStringLiteral(R"(\bpackage\s+body\s+)") + qualifiedQuoted, ci), "packageBody"},
        {QRegularExpression(QStringLiteral(R"(\bpackage\s+)") + qualifiedQuoted, ci), "packageSpec"},
        {QRegularExpression(QStringLiteral(R"(\b(?:relation|table)\s+)") + qualifiedQuoted, ci), "table"},
        {QRegularExpression(QStringLiteral(R"(\b(?:invalid\s+object\s+name|object)\s+)") + qualifiedQuoted, ci), ""},
    };
    for (const auto& rule : rules) {
        const auto m = rule.re.match(errorMessage);
        if (!m.hasMatch())
            continue;
        QStringList parts;
        for (int g = 1; g <= m.lastCapturedIndex(); ++g) {
            if (!m.captured(g).isEmpty())
                parts.append(m.captured(g));
        }
        const QString token = parts.size() >= 2 ? (parts.at(0) + QLatin1Char('.') + parts.at(1))
                                                : (parts.isEmpty() ? QString() : parts.first());
        const auto parsed = buildErrorObjectReference(token, QString::fromLatin1(rule.kindHint));
        if (parsed.valid())
            return parsed;
    }
    return {};
}
}
