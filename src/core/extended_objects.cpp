#include "quesail/extended_objects.hpp"

#include "dameng_utils.hpp"
#include "duckdb_catalog.hpp"
#include "firebird_extended_ddl.hpp"
#include "postgres_extended_ddl.hpp"
#include "quesail/dameng_dba.hpp"
#include "quesail/i18n.hpp"
#include "quesail/mysql_event_design.hpp"
#include "quesail/oracle_dba.hpp"
#include "quesail/scheduled_jobs.hpp"
#include "quesail/sqlserver_dba.hpp"
#include "quesail/tablespaces.hpp"

#include <QSet>
#include <array>
#include <stdexcept>

namespace quesail {
namespace {
using K = DatabaseKind;

struct ExtendedObjectSpec {
    const char *folderKind;
    const char *itemKind;
    const char *typeName;
    const char *folderTitle;
    const char *iconCategory;
    bool supportsCascade;
    bool supportsToggle;
};

constexpr std::array<ExtendedObjectSpec, 21> kSpecs{{
    {"events", "event", "事件", "事件", "events", false, true},
    {"scheduledJobs", "scheduledJob", "计划任务", "计划任务", "events", false, false},
    {"placementPolicies", "placementPolicy", "放置策略", "放置策略", "connectionGroup", false, false},
    {"resourceGroups", "resourceGroup", "资源组", "资源组", "connectionGroup", false, false},
    {"synonyms", "synonym", "同义词", "同义词", "synonym", false, false},
    {"types", "type", "类型", "类型", "type", true, false},
    {"domains", "domain", "域", "域", "constraint", true, false},
    {"extensions", "extension", "扩展", "扩展", "connectionGroup", true, false},
    {"foreignTables", "foreignTable", "外部表", "外部表", "table", true, false},
    {"publications", "publication", "发布", "发布", "synonym", true, false},
    {"subscriptions", "subscription", "订阅", "订阅", "synonym", true, false},
    {"eventTriggers", "eventTrigger", "事件触发器", "事件触发器", "trigger", true, true},
    {"collations", "collation", "排序规则", "排序规则", "parameter", true, false},
    {"rules", "rule", "规则", "规则", "trigger", true, false},
    {"filegroups", "filegroup", "文件组", "文件组", "tablespaces", false, false},
    {"ddlTriggers", "ddlTrigger", "DDL 触发器", "DDL 触发器", "trigger", false, true},
    {"partitionFunctions", "partitionFunction", "分区函数", "分区函数", "function", false, false},
    {"partitionSchemes", "partitionScheme", "分区方案", "分区方案", "connectionGroup", false, false},
    {"fullTextCatalogs", "fullTextCatalog", "全文目录", "全文目录", "search", false, false},
    {"doltBranches", "doltBranch", "分支", "分支", "synonym", false, false},
    {"doltTags", "doltTag", "标签", "标签", "parameter", false, false},
}};

constexpr std::array<ExtendedObjectSpec, 12> kExtraSpecs{{
    {"doltRemotes", "doltRemote", "远程库", "远程库", "synonym", false, false},
    {"timescaleJobs", "timescaleJob", "策略与后台任务", "策略与后台任务", "events", false, false},
    {"dynamicTables", "dynamicTable", "动态表", "动态表", "materializedView", true, false},
    {"tableGroups", "tableGroup", "表组", "表组", "connectionGroup", false, false},
    {"ttlJobs", "ttlJob", "定时任务 / TTL", "定时任务 / TTL", "events", false, false},
    {"crdbSchedules", "crdbSchedule", "定时任务", "定时任务", "events", false, false},
    {"exceptions", "exception", "异常", "异常", "trigger", false, false},
    {"characterSets", "characterSet", "字符集", "字符集", "parameter", false, false},
    {"linkedServers", "linkedServer", "链接服务器", "链接服务器", "connectionGroup", false, false},
    {"dbLinks", "dbLink", "数据库链接", "数据库链接", "synonym", false, false},
    {"directories", "directory", "目录对象", "目录对象", "connectionGroup", false, false},
    {"recycleBin", "recycleBinItem", "回收站", "回收站", "table", false, false},
}};

const ExtendedObjectSpec *findByFolder(const QString &kind) {
    for (const auto &spec : kSpecs)
        if (kind == spec.folderKind) return &spec;
    for (const auto &spec : kExtraSpecs)
        if (kind == spec.folderKind) return &spec;
    return nullptr;
}

const ExtendedObjectSpec *findByItem(const QString &kind) {
    for (const auto &spec : kSpecs)
        if (kind == spec.itemKind) return &spec;
    for (const auto &spec : kExtraSpecs)
        if (kind == spec.itemKind) return &spec;
    return nullptr;
}

bool isZoneConfigFolder(const QString &kind) { return kind == "zoneConfigs"; }
bool isZoneConfigItem(const QString &kind) { return kind == "zoneConfig"; }

bool isPgFamily(K k) {
    switch (k) {
    case K::PostgreSQL:
    case K::CustomPostgres:
    case K::TimescaleDb:
    case K::CockroachDb:
    case K::YugabyteDb:
    case K::PolarDbPostgres:
    case K::IvorySql:
    case K::OpenGauss:
    case K::MogDb:
    case K::GaussDb:
    case K::Kingbase:
    case K::UxDb:
    case K::HighGo:
    case K::Vastbase:
    case K::OpenTenBase:
    case K::Cloudberry:
    case K::GBase8c:
    case K::Doltgres:
        return true;
    default:
        return false;
    }
}

bool supportsOraclePgSynonym(K k) {
    switch (k) {
    case K::PolarDbPostgres:
    case K::IvorySql:
    case K::OpenGauss:
    case K::MogDb:
    case K::GaussDb:
    case K::Kingbase:
    case K::UxDb:
    case K::HighGo:
    case K::Vastbase:
    case K::OpenTenBase:
    case K::GBase8c:
        return true;
    default:
        return false;
    }
}

QString pgCatalogSchema(K k) {
    if (k == K::Kingbase) return "sys_catalog";
    if (k == K::UxDb) return "ux_catalog";
    return "pg_catalog";
}

QString sqlLit(QString value, K k) {
    if (isMySqlFamily(k)) {
        return value.isEmpty()
            ? QString("''")
            : "CONVERT(0x" + QString::fromLatin1(value.toUtf8().toHex()) + " USING utf8mb4)";
    }
    value.replace("'", "''");
    if (isPgFamily(k)) {
        value.replace("\\", "\\\\");
        return "E'" + value + "'";
    }
    return (k == K::SQLServer ? QString("N'") : QString("'")) + value + "'";
}

QString qualifiedName(K k, const QString &schemaOrDb, const QString &name) {
    if (schemaOrDb.isEmpty())
        return quoteIdentifier(name, k);
    return quoteIdentifier(schemaOrDb, k) + "." + quoteIdentifier(name, k);
}

CatalogNode makeChild(const CatalogNode &parent, const QString &kind, const QString &name,
                      bool expandable = false, const QString &detail = {}) {
    CatalogNode node = parent;
    node.kind = kind;
    node.name = name;
    node.detail = detail;
    node.comment.clear();
    node.key.clear();
    node.expandable = expandable;
    node.tableProperties.clear();
    if (!isExtendedObjectFolderKind(kind) && kind != "scheduledJobs")
        node.object = name;
    else
        node.object.clear();
    return node;
}

QueryResult runBounded(Database &db, const QString &sql, const Cancellation &cancel, int rows = 1000) {
    if (cancel && cancel->load())
        throw std::runtime_error("操作已停止");
    auto res = db.execute(sql, {rows, 4 * 1024 * 1024, 32768}, cancel);
    if (res.cancelled)
        throw std::runtime_error("操作已停止");
    return res;
}

CatalogResult runListQuery(Database &db, const CatalogNode &parent, const QString &sql,
                           const QString &itemKind, const Cancellation &cancel,
                           bool expandable = false, bool swallowMissing = true) {
    CatalogResult out;
    try {
        const auto res = runBounded(db, sql, cancel);
        out.cancelled = res.cancelled;
        out.truncated = res.truncated || res.cellTruncated;
        if (!res.error.isEmpty()) {
            if (swallowMissing)
                return out;
            out.error = res.error;
            return out;
        }
        for (const auto &row : res.rows) {
            const auto name = row.value(0).toString();
            if (name.isEmpty())
                continue;
            auto node = makeChild(parent, itemKind, name, expandable, row.value(1).toString());
            if (row.size() > 2 && !row.value(2).toString().isEmpty())
                node.key = row.value(2).toString();
            if (row.size() > 3 && !row.value(3).toString().isEmpty())
                node.comment = row.value(3).toString();
            out.nodes << std::move(node);
        }
    } catch (const std::exception &e) {
        if (!swallowMissing)
            out.error = QString::fromUtf8(e.what());
    }
    return out;
}

void appendFolder(QVector<CatalogNode> &out, const CatalogNode &parent, const QString &kind,
                  const QString &title, bool expandable = true) {
    auto node = makeChild(parent, kind, title, expandable);
    if (parent.kind == "connection") {
        node.database.clear();
        node.schema.clear();
    }
    out << std::move(node);
}

QString scopeOrFallback(const ConnectionProfile &p, const CatalogNode &n, bool useDatabase = false) {
    if (useDatabase)
        return n.database.isEmpty() ? p.database : n.database;
    return n.schema.isEmpty() ? (n.database.isEmpty() ? p.database : n.database) : n.schema;
}

QString commentReferenceBlock(const QString &sql) {
    const QString trimmed = sql.trimmed();
    if (trimmed.isEmpty())
        return {};
    QStringList lines;
    lines << QStringLiteral("-- 当前定义（参考）");
    for (const auto &line : trimmed.split(QLatin1Char('\n')))
        lines << (line.isEmpty() ? QStringLiteral("--") : QStringLiteral("-- ") + line);
    return lines.join(QLatin1Char('\n')) + QStringLiteral("\n\n");
}

} // namespace

bool isExtendedObjectFolderKind(const QString &kind) {
    return kind != "scheduledJobs" && (findByFolder(kind) != nullptr || isZoneConfigFolder(kind));
}

bool isExtendedObjectKind(const QString &kind) {
    return findByItem(kind) != nullptr || isZoneConfigItem(kind);
}

QString extendedObjectTypeName(const QString &kind) {
    if (const auto *spec = findByItem(kind)) return QString::fromUtf8(spec->typeName);
    if (const auto *spec = findByFolder(kind)) return QString::fromUtf8(spec->typeName);
    if (isZoneConfigItem(kind) || isZoneConfigFolder(kind)) return "区域配置";
    return {};
}

QString extendedObjectIconCategory(const QString &kind) {
    if (const auto *spec = findByFolder(kind)) return QString::fromUtf8(spec->iconCategory);
    if (const auto *spec = findByItem(kind)) return QString::fromUtf8(spec->iconCategory);
    if (isZoneConfigFolder(kind) || isZoneConfigItem(kind)) return "settings";
    return {};
}

QString extendedObjectParentFolderKind(const QString &kind) {
    if (const auto *spec = findByItem(kind)) return QString::fromUtf8(spec->folderKind);
    if (isZoneConfigItem(kind)) return "zoneConfigs";
    return {};
}

bool supportsExtendedObjectProperties(DatabaseKind, const QString &kind) {
    return isExtendedObjectKind(kind);
}

bool supportsExtendedObjectCascade(DatabaseKind driver, const QString &kind) {
    if (kind == "type" && (usesOracleSql(driver) || driver == K::Dameng || driver == K::YashanDb))
        return true;
    if (const auto *spec = findByItem(kind))
        return spec->supportsCascade && isPgFamily(driver);
    return false;
}

bool supportsExtendedObjectToggle(DatabaseKind driver, const QString &kind) {
    if (kind == "ddlTrigger") return driver == K::SQLServer;
    if (kind == "eventTrigger") return isPgFamily(driver) && driver != K::Doltgres && driver != K::CockroachDb;
    return false;
}

bool supportsExtendedObjectEdit(DatabaseKind driver, const QString &kind) {
    if (driver == K::Firebird)
        return kind == "domain" || kind == "exception";
    if (driver == K::SQLServer)
        return kind == "ddlTrigger";
    if (!isPgFamily(driver))
        return false;
    return kind == "domain" || kind == "foreignTable" || kind == "collation" ||
           kind == "type" || kind == "extension" || kind == "publication" ||
           kind == "subscription" || kind == "eventTrigger" || kind == "rule" ||
           kind == "dynamicTable" || kind == "synonym" || kind == "resourceGroup";
}

QVector<CatalogNode> extendedObjectFolders(const ConnectionProfile &profile, const CatalogNode &parent) {
    QVector<CatalogNode> out;
    const auto d = profile.driver;
    const bool pg = isPgFamily(d);

    if (parent.kind == "connection") {
        if (supportsScheduledJobs(d))
            appendFolder(out, parent, "scheduledJobs", "计划任务", false);
        if (d == K::TiDB) {
            appendFolder(out, parent, "placementPolicies", "放置策略");
            appendFolder(out, parent, "resourceGroups", "资源组");
        }
        if (d == K::Cloudberry)
            appendFolder(out, parent, "resourceGroups", "资源组");
        if (d == K::DuckDb)
            appendFolder(out, parent, "extensions", "扩展");
        if (d == K::SQLServer)
            appendFolder(out, parent, "linkedServers", "链接服务器");
        if (d == K::CockroachDb) {
            appendFolder(out, parent, "crdbSchedules", "定时任务");
            appendFolder(out, parent, "zoneConfigs", "区域配置");
        }
        return out;
    }

    if (parent.kind == "database") {
        if (isMySqlFamily(d) && supportsMysqlEvents(d))
            appendFolder(out, parent, "events", "事件");
        if (d == K::GoldenDb)
            appendFolder(out, parent, "synonyms", "同义词");
        if (d == K::PolarDbX) {
            appendFolder(out, parent, "tableGroups", "表组");
            appendFolder(out, parent, "ttlJobs", "定时任务 / TTL");
        }
        if (d == K::Dolt || d == K::Doltgres) {
            appendFolder(out, parent, "doltBranches", "分支");
            appendFolder(out, parent, "doltTags", "标签");
            appendFolder(out, parent, "doltRemotes", "远程库");
        }
        if (d == K::Firebird) {
            appendFolder(out, parent, "domains", "域");
            appendFolder(out, parent, "exceptions", "异常");
            appendFolder(out, parent, "collations", "排序规则");
            appendFolder(out, parent, "characterSets", "字符集");
        }
        if (d == K::SQLServer) {
            appendFolder(out, parent, "filegroups", "文件组");
            appendFolder(out, parent, "ddlTriggers", "DDL 触发器");
            appendFolder(out, parent, "partitionFunctions", "分区函数");
            appendFolder(out, parent, "partitionSchemes", "分区方案");
            appendFolder(out, parent, "fullTextCatalogs", "全文目录");
        }
        if (d == K::DuckDb)
            appendFolder(out, parent, "extensions", "扩展");
        if (pg && d != K::Doltgres) {
            appendFolder(out, parent, "extensions", "扩展");
            appendFolder(out, parent, "publications", "发布");
            appendFolder(out, parent, "subscriptions", "订阅");
            if (d != K::CockroachDb)
                appendFolder(out, parent, "eventTriggers", "事件触发器");
            if (d == K::TimescaleDb)
                appendFolder(out, parent, "timescaleJobs", "策略与后台任务");
        }
        return out;
    }

    if (parent.kind == "schema") {
        if (usesGaussEvents(d))
            appendFolder(out, parent, "events", "事件");
        if (d == K::SQLServer || supportsOraclePgSynonym(d) || usesOracleSql(d) ||
            d == K::Dameng || d == K::YashanDb)
            appendFolder(out, parent, "synonyms", "同义词");
        if (d == K::Oracle || d == K::Dameng) {
            appendFolder(out, parent, "dbLinks", "数据库链接");
            appendFolder(out, parent, "directories", "目录对象");
        }
        if (d == K::Oracle)
            appendFolder(out, parent, "recycleBin", "回收站");
        if (pg || d == K::SQLServer || usesOracleSql(d) || d == K::Dameng ||
            d == K::YashanDb || d == K::Db2 || d == K::DuckDb)
            appendFolder(out, parent, "types", "类型");
        if (pg) {
            appendFolder(out, parent, "domains", "域");
            if (d != K::CockroachDb && d != K::Doltgres)
                appendFolder(out, parent, "foreignTables", "外部表");
            appendFolder(out, parent, "collations", "排序规则");
        }
        if (d == K::Cloudberry)
            appendFolder(out, parent, "dynamicTables", "动态表");
        return out;
    }

    if (parent.kind == "table" || parent.kind == "view") {
        if (pg && d != K::CockroachDb && d != K::Doltgres)
            appendFolder(out, parent, "rules", "规则");
        return out;
    }

    return out;
}

std::optional<CatalogResult> loadExtendedObjectCatalog(Database &db, const ConnectionProfile &profile,
                                                       const CatalogNode &parent, const Cancellation &cancel) {
    if (!isExtendedObjectFolderKind(parent.kind))
        return std::nullopt;

    const auto d = profile.driver;
    const auto k = parent.kind;
    const auto cat = pgCatalogSchema(d);
    const auto schema = sqlLit(parent.schema, d);
    const auto dbLit = sqlLit(parent.database.isEmpty() ? profile.database : parent.database, d);

    if (k == "events") {
        if (usesGaussEvents(d)) {
            return runListQuery(db, parent,
                "SELECT e.evtname, COALESCE(e.evtstatus::text, '') || CASE WHEN e.evtinterval IS NOT NULL THEN ' · ' || e.evtinterval::text ELSE '' END, e.oid::text "
                "FROM " + cat + ".pg_event e JOIN " + cat + ".pg_namespace n ON n.oid=e.evtnamespace "
                "WHERE n.nspname=" + schema + " ORDER BY e.evtname",
                "event", cancel, false, true);
        }
        return runListQuery(db, parent,
            "SELECT EVENT_NAME, CONCAT_WS(' · ', NULLIF(STATUS, ''), NULLIF(EVENT_TYPE, '')), EVENT_NAME, EVENT_COMMENT "
            "FROM information_schema.EVENTS WHERE EVENT_SCHEMA=" + dbLit + " ORDER BY EVENT_NAME",
            "event", cancel, false, true);
    }

    if (k == "placementPolicies" && d == K::TiDB) {
        return runListQuery(db, parent,
            "SELECT policy_name, CONCAT_WS(' · ', NULLIF(primary_region, ''), NULLIF(regions, ''), "
            "NULLIF(leader_constraints, ''), CASE WHEN followers > 0 THEN CONCAT('followers=', followers) END) "
            "FROM information_schema.placement_policies ORDER BY policy_name",
            "placementPolicy", cancel);
    }

    if (k == "resourceGroups") {
        if (d == K::TiDB) {
            return runListQuery(db, parent,
                "SELECT name, CONCAT_WS(' · ', CASE WHEN ru_per_sec IS NOT NULL THEN CONCAT('RU=', ru_per_sec) END, "
                "NULLIF(priority, ''), CASE WHEN burstable = 'YES' THEN 'BURSTABLE' END) "
                "FROM information_schema.resource_groups ORDER BY name",
                "resourceGroup", cancel);
        }
        if (d == K::Cloudberry) {
            return runListQuery(db, parent,
                "SELECT rsgname, COALESCE('concurrency=' || concurrency::text, ''), oid::text "
                "FROM " + cat + ".pg_resgroup ORDER BY rsgname",
                "resourceGroup", cancel);
        }
    }

    if (k == "synonyms") {
        if (d == K::SQLServer) {
            return runListQuery(db, parent,
                "SELECT s.name, COALESCE(s.base_object_name, ''), CAST(s.object_id AS NVARCHAR(64)) "
                "FROM sys.synonyms s JOIN sys.schemas sc ON sc.schema_id=s.schema_id "
                "WHERE sc.name=" + schema + " ORDER BY s.name",
                "synonym", cancel);
        }
        if (usesOracleSql(d) || d == K::Dameng || d == K::YashanDb || d == K::GoldenDb) {
            const auto owner = sqlLit(d == K::GoldenDb ? scopeOrFallback(profile, parent, true) : parent.schema, d);
            return runListQuery(db, parent,
                "SELECT SYNONYM_NAME, CONCAT(COALESCE(TABLE_OWNER || '.', ''), TABLE_NAME) "
                "FROM ALL_SYNONYMS WHERE OWNER=" + owner + " ORDER BY SYNONYM_NAME",
                "synonym", cancel, false, d == K::GoldenDb);
        }
        if (supportsOraclePgSynonym(d)) {
            const QString synTable = d == K::Kingbase ? "sys_catalog.sys_synonym"
                : d == K::UxDb ? "ux_catalog.ux_synonym"
                : "pg_catalog.pg_synonym";
            auto res = runListQuery(db, parent,
                "SELECT s.synname, COALESCE(array_to_string(s.synobjschema, '.') || '.', '') || COALESCE(s.synobjname, ''), s.oid::text, "
                + cat + ".obj_description(s.oid, '" + synTable.section('.', -1) + "') "
                "FROM " + synTable + " s JOIN " + cat + ".pg_namespace n ON n.oid=s.synnamespace "
                "WHERE n.nspname=" + schema + " ORDER BY s.synname",
                "synonym", cancel, false, true);
            if (!res.nodes.isEmpty()) return res;
            return runListQuery(db, parent,
                "SELECT synonym_name, COALESCE(table_owner || '.', '') || table_name "
                "FROM all_synonyms WHERE owner=" + schema + " ORDER BY synonym_name",
                "synonym", cancel, false, true);
        }
    }

    if (k == "types") {
        if (d == K::DuckDb) {
            return runListQuery(db, parent,
                "SELECT type_name, logical_type, type_oid::VARCHAR, comment "
                "FROM duckdb_types() WHERE database_name=" + duckDbCatalogExpr(parent.database) +
                " AND schema_name=" + schema + " AND NOT internal ORDER BY type_name",
                "type", cancel);
        }
        if (d == K::SQLServer) {
            return runListQuery(db, parent,
                "SELECT t.name, CASE WHEN t.is_table_type=1 THEN N'表类型 (TVP)' ELSE N'用户自定义类型' END, CAST(t.user_type_id AS NVARCHAR(64)) "
                "FROM sys.types t JOIN sys.schemas s ON s.schema_id=t.schema_id "
                "WHERE t.is_user_defined=1 AND s.name=" + schema + " ORDER BY t.name",
                "type", cancel);
        }
        if (usesOracleSql(d) || d == K::Dameng || d == K::YashanDb) {
            return runListQuery(db, parent,
                "SELECT TYPE_NAME, TYPECODE FROM ALL_TYPES WHERE OWNER=" + schema + " ORDER BY TYPE_NAME",
                "type", cancel);
        }
        if (d == K::Db2) {
            return runListQuery(db, parent,
                "SELECT TYPENAME, METATYPE FROM SYSCAT.DATATYPES WHERE OWNERTYPE='U' AND TYPESCHEMA=" + schema + " ORDER BY TYPENAME",
                "type", cancel);
        }
        return runListQuery(db, parent,
            "SELECT t.typname, CASE t.typtype WHEN 'e' THEN '枚举' WHEN 'r' THEN '范围' WHEN 'm' THEN '多范围' "
            "WHEN 'c' THEN '复合类型' ELSE t.typtype::text END, t.oid::text, "
            + cat + ".obj_description(t.oid, 'pg_type') "
            "FROM " + cat + ".pg_type t JOIN " + cat + ".pg_namespace n ON n.oid=t.typnamespace "
            "LEFT JOIN " + cat + ".pg_class c ON c.oid=t.typrelid "
            "WHERE n.nspname=" + schema + " AND (t.typtype IN ('e','r','m') OR (t.typtype='c' AND c.relkind='c')) "
            "ORDER BY t.typname",
            "type", cancel);
    }

    if (k == "domains") {
        if (d == K::Firebird) {
            return runListQuery(db, parent,
                "SELECT TRIM(TRAILING FROM f.RDB$FIELD_NAME), "
                "CASE WHEN COALESCE(f.RDB$NULL_FLAG, 0) = 1 THEN 'NOT NULL' ELSE '' END, "
                "TRIM(TRAILING FROM f.RDB$FIELD_NAME), "
                "TRIM(TRAILING FROM CAST(SUBSTRING(f.RDB$DESCRIPTION FROM 1 FOR 2000) AS VARCHAR(2000))) "
                "FROM RDB$FIELDS f "
                "WHERE COALESCE(f.RDB$SYSTEM_FLAG, 0) = 0 "
                "AND TRIM(TRAILING FROM f.RDB$FIELD_NAME) NOT STARTING WITH 'RDB$' "
                "ORDER BY 1",
                "domain", cancel);
        }
        return runListQuery(db, parent,
            "SELECT t.typname, " + cat + ".format_type(t.typbasetype, t.typtypmod), t.oid::text, "
            + cat + ".obj_description(t.oid, 'pg_type') "
            "FROM " + cat + ".pg_type t JOIN " + cat + ".pg_namespace n ON n.oid=t.typnamespace "
            "WHERE n.nspname=" + schema + " AND t.typtype='d' ORDER BY t.typname",
            "domain", cancel);
    }

    if (k == "extensions") {
        if (d == K::DuckDb) {
            return runListQuery(db, parent,
                "SELECT extension_name, CASE WHEN loaded THEN '已加载' ELSE '已安装' END || "
                "CASE WHEN COALESCE(extension_version,'')<>'' THEN ' · ' || extension_version ELSE '' END, "
                "extension_name, description "
                "FROM duckdb_extensions() WHERE installed OR loaded ORDER BY loaded DESC, extension_name",
                "extension", cancel);
        }
        return runListQuery(db, parent,
            "SELECT e.extname, COALESCE('v' || e.extversion, ''), e.oid::text, " + cat + ".obj_description(e.oid, 'pg_extension') "
            "FROM " + cat + ".pg_extension e ORDER BY e.extname",
            "extension", cancel);
    }

    if (k == "foreignTables") {
        return runListQuery(db, parent,
            "SELECT c.relname, COALESCE(s.srvname, ''), c.oid::text, " + cat + ".obj_description(c.oid, 'pg_class') "
            "FROM " + cat + ".pg_class c JOIN " + cat + ".pg_namespace n ON n.oid=c.relnamespace "
            "LEFT JOIN " + cat + ".pg_foreign_table ft ON ft.ftrelid=c.oid "
            "LEFT JOIN " + cat + ".pg_foreign_server s ON s.oid=ft.ftserver "
            "WHERE n.nspname=" + schema + " AND c.relkind='f' ORDER BY c.relname",
            "foreignTable", cancel);
    }

    if (k == "publications") {
        return runListQuery(db, parent,
            "SELECT p.pubname, CASE WHEN p.puballtables THEN 'ALL TABLES' ELSE 'SELECTED TABLES' END, p.oid::text, "
            + cat + ".obj_description(p.oid, 'pg_publication') "
            "FROM " + cat + ".pg_publication p ORDER BY p.pubname",
            "publication", cancel);
    }

    if (k == "subscriptions") {
        return runListQuery(db, parent,
            "SELECT s.subname, CASE WHEN s.subenabled THEN '启用' ELSE '停用' END, s.oid::text, "
            + cat + ".shobj_description(s.oid, 'pg_subscription') "
            "FROM " + cat + ".pg_subscription s ORDER BY s.subname",
            "subscription", cancel);
    }

    if (k == "eventTriggers") {
        return runListQuery(db, parent,
            "SELECT evtname, COALESCE(evtevent, '') || CASE WHEN evtenabled='D' THEN ' · 已禁用' ELSE '' END, oid::text, "
            + cat + ".obj_description(oid, 'pg_event_trigger') "
            "FROM " + cat + ".pg_event_trigger ORDER BY evtname",
            "eventTrigger", cancel);
    }

    if (k == "collations") {
        if (d == K::Firebird) {
            return runListQuery(db, parent,
                "SELECT TRIM(TRAILING FROM co.RDB$COLLATION_NAME), "
                "COALESCE(TRIM(TRAILING FROM cs.RDB$CHARACTER_SET_NAME), '') || "
                "CASE WHEN COALESCE(co.RDB$SYSTEM_FLAG, 0) <> 0 THEN ' · 内置' ELSE '' END, "
                "CASE WHEN COALESCE(co.RDB$SYSTEM_FLAG, 0) <> 0 THEN 'system:' ELSE 'user:' END || "
                "TRIM(TRAILING FROM co.RDB$COLLATION_NAME), "
                "TRIM(TRAILING FROM CAST(SUBSTRING(co.RDB$DESCRIPTION FROM 1 FOR 2000) AS VARCHAR(2000))) "
                "FROM RDB$COLLATIONS co "
                "LEFT JOIN RDB$CHARACTER_SETS cs ON cs.RDB$CHARACTER_SET_ID = co.RDB$CHARACTER_SET_ID "
                "ORDER BY COALESCE(co.RDB$SYSTEM_FLAG, 0), 1",
                "collation", cancel);
        }
        return runListQuery(db, parent,
            "SELECT co.collname, COALESCE(co.collcollate, ''), co.oid::text, "
            + cat + ".obj_description(co.oid, 'pg_collation') "
            "FROM " + cat + ".pg_collation co JOIN " + cat + ".pg_namespace n ON n.oid=co.collnamespace "
            "WHERE n.nspname=" + schema + " ORDER BY co.collname",
            "collation", cancel);
    }

    if (k == "rules") {
        const auto objLit = sqlLit(parent.object, d);
        auto res = runListQuery(db, parent,
            "SELECT r.rulename, CASE r.ev_type WHEN '1' THEN 'SELECT' WHEN '2' THEN 'UPDATE' "
            "WHEN '3' THEN 'INSERT' WHEN '4' THEN 'DELETE' ELSE r.ev_type::text END, r.oid::text, "
            + cat + ".obj_description(r.oid, 'pg_rewrite') "
            "FROM " + cat + ".pg_rewrite r JOIN " + cat + ".pg_class c ON c.oid=r.ev_class "
            "JOIN " + cat + ".pg_namespace n ON n.oid=c.relnamespace "
            "WHERE n.nspname=" + schema + " AND c.relname=" + objLit + " AND r.rulename <> '_RETURN' "
            "ORDER BY r.rulename",
            "rule", cancel);
        for (auto &n : res.nodes)
            n.tableProperties["table"] = parent.object;
        return res;
    }

    if (k == "filegroups") {
        ConnectionProfile scoped = profile;
        scoped.database = scopeOrFallback(profile, parent, true);
        return loadTablespaces(db, scoped, cancel);
    }

    if (k == "ddlTriggers") {
        return runListQuery(db, parent,
            "SELECT name, CASE WHEN is_disabled=1 THEN N'已禁用' ELSE N'已启用' END, CAST(object_id AS NVARCHAR(64)) "
            "FROM sys.triggers WHERE parent_class = 0 ORDER BY name",
            "ddlTrigger", cancel);
    }

    if (k == "partitionFunctions") {
        return runListQuery(db, parent,
            "SELECT name, COALESCE(type_desc, '') + CASE WHEN fanout > 0 THEN N' · ' + CAST(fanout AS NVARCHAR(16)) + N' 分区' ELSE N'' END, CAST(function_id AS NVARCHAR(64)) "
            "FROM sys.partition_functions ORDER BY name",
            "partitionFunction", cancel);
    }

    if (k == "partitionSchemes") {
        return runListQuery(db, parent,
            "SELECT name, COALESCE(type_desc, ''), CAST(data_space_id AS NVARCHAR(64)) "
            "FROM sys.partition_schemes ORDER BY name",
            "partitionScheme", cancel);
    }

    if (k == "fullTextCatalogs") {
        return runListQuery(db, parent,
            "SELECT name, CASE WHEN is_default=1 THEN 'DEFAULT' ELSE '' END, CAST(fulltext_catalog_id AS NVARCHAR(64)) "
            "FROM sys.fulltext_catalogs ORDER BY name",
            "fullTextCatalog", cancel);
    }

    if (k == "doltBranches") {
        return runListQuery(db, parent,
            "SELECT name, LEFT(COALESCE(hash::text, hash), 10) FROM dolt_branches ORDER BY name",
            "doltBranch", cancel);
    }

    if (k == "doltTags") {
        return runListQuery(db, parent,
            "SELECT tag_name, LEFT(COALESCE(tag_hash::text, tag_hash), 10) FROM dolt_tags ORDER BY tag_name",
            "doltTag", cancel);
    }

    if (k == "doltRemotes") {
        return runListQuery(db, parent,
            "SELECT name, COALESCE(url, '') FROM dolt_remotes ORDER BY name",
            "doltRemote", cancel);
    }

    if (k == "timescaleJobs") {
        return runListQuery(db, parent,
            "SELECT COALESCE(proc_name, 'job') || ' #' || job_id::text, COALESCE(schedule_interval::text, ''), job_id::text "
            "FROM timescaledb_information.jobs ORDER BY job_id",
            "timescaleJob", cancel);
    }

    if (k == "dynamicTables") {
        return runListQuery(db, parent,
            "SELECT c.relname, 'Dynamic Table', c.oid::text, "
            + cat + ".obj_description(c.oid, 'pg_class') "
            "FROM " + cat + ".pg_class c JOIN " + cat + ".pg_namespace n ON n.oid=c.relnamespace "
            "JOIN " + cat + ".pg_dynamic_table d ON d.dynrelid=c.oid "
            "WHERE n.nspname=" + schema + " ORDER BY c.relname",
            "dynamicTable", cancel);
    }

    if (k == "tableGroups") {
        return runListQuery(db, parent,
            "SELECT TABLE_GROUP_NAME, COALESCE(TABLE_GROUP_TYPE, '') FROM information_schema.table_group ORDER BY TABLE_GROUP_NAME",
            "tableGroup", cancel);
    }

    if (k == "ttlJobs") {
        return runListQuery(db, parent,
            "SELECT CONCAT(TABLE_SCHEMA, '.', TABLE_NAME), CONCAT_WS(' · ', NULLIF(SCHEDULE_EXPRESSION, ''), NULLIF(SCHEDULE_STATUS, '')) "
            "FROM information_schema.scheduled_jobs ORDER BY TABLE_SCHEMA, TABLE_NAME",
            "ttlJob", cancel);
    }

    if (k == "crdbSchedules") {
        return runListQuery(db, parent,
            "SELECT COALESCE(label, id::text), COALESCE(state, ''), id::text FROM [SHOW SCHEDULES] ORDER BY id",
            "crdbSchedule", cancel);
    }

    if (k == "zoneConfigs") {
        return runListQuery(db, parent,
            "SELECT target, COALESCE(raw_config_sql, '') FROM [SHOW ALL ZONE CONFIGURATIONS] ORDER BY target",
            "zoneConfig", cancel);
    }

    if (k == "linkedServers" && d == K::SQLServer) {
        return runListQuery(db, parent, buildSqlServerLinkedServersSql(), "linkedServer", cancel);
    }

    if (k == "dbLinks" && (d == K::Oracle || d == K::Dameng)) {
        const QString sql = d == K::Oracle ? buildOracleDbLinksSql(parent.schema)
                                           : buildDamengDbLinksSql(parent.schema);
        return runListQuery(db, parent, sql, "dbLink", cancel);
    }

    if (k == "directories" && (d == K::Oracle || d == K::Dameng)) {
        const QString sql = d == K::Oracle ? buildOracleDirectoriesSql(parent.schema)
                                           : buildDamengDirectoriesSql();
        return runListQuery(db, parent, sql, "directory", cancel);
    }

    if (k == "recycleBin" && d == K::Oracle) {
        return runListQuery(db, parent, buildOracleRecycleBinSql(), "recycleBinItem", cancel);
    }

    if (k == "exceptions" && d == K::Firebird) {
        return runListQuery(db, parent,
            "SELECT TRIM(TRAILING FROM RDB$EXCEPTION_NAME), "
            "TRIM(TRAILING FROM RDB$MESSAGE), "
            "TRIM(TRAILING FROM RDB$EXCEPTION_NAME), "
            "TRIM(TRAILING FROM CAST(SUBSTRING(RDB$DESCRIPTION FROM 1 FOR 2000) AS VARCHAR(2000))) "
            "FROM RDB$EXCEPTIONS "
            "WHERE COALESCE(RDB$SYSTEM_FLAG, 0) = 0 "
            "ORDER BY 1",
            "exception", cancel);
    }

    if (k == "characterSets" && d == K::Firebird) {
        return runListQuery(db, parent,
            "SELECT TRIM(TRAILING FROM RDB$CHARACTER_SET_NAME), "
            "COALESCE(TRIM(TRAILING FROM RDB$DEFAULT_COLLATE_NAME), ''), "
            "TRIM(TRAILING FROM RDB$CHARACTER_SET_NAME), "
            "TRIM(TRAILING FROM CAST(SUBSTRING(RDB$DESCRIPTION FROM 1 FOR 2000) AS VARCHAR(2000))) "
            "FROM RDB$CHARACTER_SETS "
            "ORDER BY 1",
            "characterSet", cancel);
    }

    return std::nullopt;
}

QString extendedObjectDefinitionSql(const ConnectionProfile &profile, const CatalogNode &node) {
    const auto d = profile.driver;
    const auto k = node.kind;
    if (!isExtendedObjectKind(k))
        return {};
    const auto qName = quoteIdentifier(node.object, d);
    const auto cat = pgCatalogSchema(d);
    const auto schema = scopeOrFallback(profile, node);
    const auto qualified = qualifiedName(d, schema, node.object);

    if (k == "event") {
        if (usesGaussEvents(d))
            return "SHOW EVENTS IN " + quoteIdentifier(schema, d);
        return "SHOW CREATE EVENT " + qualifiedName(d, scopeOrFallback(profile, node, true), node.object);
    }
    if (k == "placementPolicy") return "SHOW CREATE PLACEMENT POLICY " + qName;
    if (k == "resourceGroup") {
        if (d == K::TiDB) return "SHOW CREATE RESOURCE GROUP " + qName;
        return "SELECT * FROM " + cat + ".pg_resgroup WHERE rsgname=" + sqlLit(node.object, d);
    }
    if (k == "synonym") {
        if (d == K::SQLServer)
            return "SELECT name, base_object_name, create_date, modify_date FROM sys.synonyms WHERE name=" + sqlLit(node.object, d);
        if (usesOracleSql(d) || d == K::Dameng || d == K::YashanDb || d == K::GoldenDb)
            return "SELECT OWNER, SYNONYM_NAME, TABLE_OWNER, TABLE_NAME, DB_LINK FROM ALL_SYNONYMS WHERE SYNONYM_NAME=" + sqlLit(node.object, d);
        return "SELECT * FROM " + cat + ".pg_class WHERE relname=" + sqlLit(node.object, d);
    }
    if (k == "type" || k == "domain") {
        if (d == K::DuckDb && k == "type")
            return "SELECT type_name, logical_type, to_json(labels)::VARCHAR AS enum_labels, comment "
                   "FROM duckdb_types() WHERE database_name=" + duckDbCatalogExpr(node.database) +
                   " AND schema_name=" + sqlLit(schema, d) + " AND type_name=" + sqlLit(node.object, d);
        if (d == K::Firebird && k == "domain")
            return "SELECT TRIM(TRAILING FROM RDB$FIELD_NAME) AS DOMAIN_NAME, RDB$FIELD_TYPE, RDB$FIELD_LENGTH, RDB$FIELD_PRECISION, RDB$FIELD_SCALE, RDB$NULL_FLAG, RDB$DEFAULT_SOURCE, RDB$VALIDATION_SOURCE "
                   "FROM RDB$FIELDS WHERE TRIM(TRAILING FROM RDB$FIELD_NAME)=" + sqlLit(node.object, d);
        if (d == K::SQLServer)
            return "SELECT t.name, CASE WHEN t.is_table_type=1 THEN 'TABLE' ELSE TYPE_NAME(t.system_type_id) END AS base_type, t.max_length, t.precision, t.scale, t.is_nullable "
                   "FROM sys.types t JOIN sys.schemas s ON s.schema_id=t.schema_id "
                   "WHERE s.name=" + sqlLit(schema, d) + " AND t.name=" + sqlLit(node.object, d);
        if (d == K::Dameng)
            return damengTypeDefinitionSql(sqlLit(schema, d), sqlLit(node.object, d));
        if (usesOracleSql(d) || d == K::YashanDb)
            return "SELECT DBMS_METADATA.GET_DDL('TYPE', " + sqlLit(node.object, d) + ", " + sqlLit(schema, d) + ") AS definition FROM dual";
        if (d == K::Db2)
            return "SELECT TYPESCHEMA, TYPENAME, METATYPE, SOURCENAME, LENGTH, SCALE FROM SYSCAT.DATATYPES "
                   "WHERE TYPESCHEMA=" + sqlLit(schema, d) + " AND TYPENAME=" + sqlLit(node.object, d);
        return "SELECT t.typname, t.typtype, " + cat + ".format_type(t.typbasetype, t.typtypmod) AS base_type, "
               "t.typdefault, " + cat + ".obj_description(t.oid, 'pg_type') AS comment "
               "FROM " + cat + ".pg_type t JOIN " + cat + ".pg_namespace n ON n.oid=t.typnamespace "
               "WHERE n.nspname=" + sqlLit(schema, d) + " AND t.typname=" + sqlLit(node.object, d);
    }
    if (k == "extension") {
        if (d == K::DuckDb)
            return "SELECT extension_name, loaded, installed, extension_version, install_mode, installed_from, description "
                   "FROM duckdb_extensions() WHERE extension_name=" + sqlLit(node.object, d);
        return "SELECT extname, extversion, extrelocatable, " + cat + ".obj_description(oid, 'pg_extension') AS comment FROM " + cat + ".pg_extension WHERE extname=" + sqlLit(node.object, d);
    }
    if (k == "foreignTable")
        return "SELECT c.relname, s.srvname AS foreign_server, ft.ftoptions FROM " + cat + ".pg_class c JOIN " + cat + ".pg_namespace n ON n.oid=c.relnamespace LEFT JOIN " + cat + ".pg_foreign_table ft ON ft.ftrelid=c.oid LEFT JOIN " + cat + ".pg_foreign_server s ON s.oid=ft.ftserver WHERE n.nspname=" + sqlLit(schema, d) + " AND c.relname=" + sqlLit(node.object, d);
    if (k == "publication")
        return "SELECT * FROM " + cat + ".pg_publication WHERE pubname=" + sqlLit(node.object, d);
    if (k == "subscription")
        return "SELECT oid, subname, subenabled, subslotname, subpublications FROM " + cat + ".pg_subscription WHERE subname=" + sqlLit(node.object, d);
    if (k == "eventTrigger")
        return "SELECT evtname, evtevent, evtowner, evtenabled, evttags FROM " + cat + ".pg_event_trigger WHERE evtname=" + sqlLit(node.object, d);
    if (k == "collation") {
        if (d == K::Firebird)
            return "SELECT TRIM(TRAILING FROM co.RDB$COLLATION_NAME), TRIM(TRAILING FROM cs.RDB$CHARACTER_SET_NAME) "
                   "FROM RDB$COLLATIONS co LEFT JOIN RDB$CHARACTER_SETS cs ON cs.RDB$CHARACTER_SET_ID=co.RDB$CHARACTER_SET_ID "
                   "WHERE TRIM(TRAILING FROM co.RDB$COLLATION_NAME)=" + sqlLit(node.object, d);
        return "SELECT collname, collprovider, collcollate, collctype FROM " + cat + ".pg_collation WHERE collname=" + sqlLit(node.object, d);
    }
    if (k == "rule") {
        const auto rel = node.tableProperties.value(QStringLiteral("table")).toString();
        QString sql = "SELECT " + cat + ".pg_get_ruledef(r.oid, true) AS definition FROM " + cat +
                      ".pg_rewrite r JOIN " + cat + ".pg_class c ON c.oid=r.ev_class JOIN " + cat +
                      ".pg_namespace n ON n.oid=c.relnamespace WHERE n.nspname=" + sqlLit(schema, d) +
                      " AND r.rulename=" + sqlLit(node.object, d);
        if (!rel.isEmpty())
            sql += " AND c.relname=" + sqlLit(rel, d);
        return sql;
    }
    if (k == "filegroup")
        return "SELECT fg.name AS filegroup_name, df.name AS logical_file, df.physical_name, df.size * 8 AS size_kb FROM sys.filegroups fg LEFT JOIN sys.database_files df ON df.data_space_id=fg.data_space_id WHERE fg.name=" + sqlLit(node.object, d);
    if (k == "ddlTrigger")
        return "SELECT OBJECT_DEFINITION(OBJECT_ID(" + sqlLit(node.object, d) + ")) AS definition";
    if (k == "partitionFunction")
        return "SELECT pf.name, pf.type_desc, pf.fanout, prv.boundary_id, prv.value FROM sys.partition_functions pf LEFT JOIN sys.partition_range_values prv ON prv.function_id=pf.function_id WHERE pf.name=" + sqlLit(node.object, d) + " ORDER BY prv.boundary_id";
    if (k == "partitionScheme")
        return "SELECT ps.name, ps.type_desc, pf.name AS function_name FROM sys.partition_schemes ps JOIN sys.partition_functions pf ON pf.function_id=ps.function_id WHERE ps.name=" + sqlLit(node.object, d);
    if (k == "fullTextCatalog")
        return "SELECT * FROM sys.fulltext_catalogs WHERE name=" + sqlLit(node.object, d);
    if (k == "doltBranch" || k == "doltTag" || k == "doltRemote")
        return "SELECT * FROM dolt_log LIMIT 50";
    if (k == "timescaleJob")
        return "SELECT * FROM timescaledb_information.jobs WHERE job_id=" + (node.key.isEmpty() ? sqlLit(node.object, d) : node.key);
    if (k == "dynamicTable")
        return "SELECT pg_catalog.pg_get_viewdef(" + sqlLit(qualified, d) + "::regclass, true) AS definition";
    if (k == "tableGroup")
        return "SHOW FULL TABLES FROM " + quoteIdentifier(scopeOrFallback(profile, node, true), d);
    if (k == "ttlJob")
        return "SELECT * FROM information_schema.scheduled_jobs";
    if (k == "crdbSchedule")
        return "SHOW SCHEDULE " + (node.key.isEmpty() ? qName : node.key);
    if (k == "zoneConfig")
        return "SHOW ZONE CONFIGURATION FOR " + node.object;
    if (k == "exception" && d == K::Firebird)
        return "SELECT TRIM(TRAILING FROM RDB$EXCEPTION_NAME) AS EXCEPTION_NAME, TRIM(TRAILING FROM RDB$MESSAGE) AS MESSAGE "
               "FROM RDB$EXCEPTIONS WHERE TRIM(TRAILING FROM RDB$EXCEPTION_NAME)=" + sqlLit(node.object, d);
    if (k == "characterSet" && d == K::Firebird)
        return "SELECT TRIM(TRAILING FROM RDB$CHARACTER_SET_NAME) AS CHARACTER_SET_NAME, RDB$CHARACTER_SET_ID, "
               "TRIM(TRAILING FROM RDB$DEFAULT_COLLATE_NAME) AS DEFAULT_COLLATION, RDB$BYTES_PER_CHARACTER "
               "FROM RDB$CHARACTER_SETS WHERE TRIM(TRAILING FROM RDB$CHARACTER_SET_NAME)=" + sqlLit(node.object, d);
    return {};
}

QString extendedObjectCreateTemplate(const ConnectionProfile &profile, const CatalogNode &parentOrNode) {
    const auto d = profile.driver;
    const auto folder = isExtendedObjectFolderKind(parentOrNode.kind)
        ? parentOrNode.kind
        : extendedObjectParentFolderKind(parentOrNode.kind);
    const auto schema = scopeOrFallback(profile, parentOrNode);
    const auto dbName = scopeOrFallback(profile, parentOrNode, true);
    const auto qSchema = schema.isEmpty() ? QString{} : quoteIdentifier(schema, d) + ".";
    const auto qDb = dbName.isEmpty() ? QString{} : quoteIdentifier(dbName, d) + ".";

    if (folder == "placementPolicies")
        return "CREATE PLACEMENT POLICY new_policy PRIMARY_REGION=\"cn-east-1\" REGIONS=\"cn-east-1,cn-north-1\" FOLLOWERS=2;";
    if (folder == "resourceGroups") {
        if (d == K::TiDB) return "CREATE RESOURCE GROUP IF NOT EXISTS new_group RU_PER_SEC = 500 PRIORITY = MEDIUM;";
        return "CREATE RESOURCE GROUP new_group WITH (CONCURRENCY = 20, CPU_MAX_PERCENT = 20);";
    }
    if (folder == "synonyms") {
        if (d == K::SQLServer)
            return "CREATE SYNONYM " + qSchema + "new_synonym FOR " + qSchema + "target_table;";
        return "CREATE OR REPLACE SYNONYM " + (d == K::GoldenDb ? qDb : qSchema) + "new_synonym FOR target_table;";
    }
    if (folder == "types") {
        if (d == K::SQLServer)
            return "CREATE TYPE " + qSchema + "new_type AS TABLE (\n  id INT NOT NULL PRIMARY KEY,\n  name NVARCHAR(100)\n);";
        if (usesOracleSql(d) || d == K::Dameng || d == K::YashanDb)
            return "CREATE OR REPLACE TYPE " + qSchema + "new_type AS OBJECT (\n  id NUMBER,\n  name VARCHAR2(100)\n);";
        if (d == K::Db2)
            return "CREATE TYPE " + qSchema + "new_type AS (\n  id INTEGER,\n  name VARCHAR(100)\n) MODE DB2SQL;";
        return "CREATE TYPE " + qSchema + "new_enum AS ENUM ('draft', 'active', 'archived');";
    }
    if (folder == "domains") {
        if (d == K::Firebird)
            return "CREATE DOMAIN DM_POSITIVE_AMOUNT AS NUMERIC(12, 2)\n  DEFAULT 0\n  NOT NULL\n  CHECK (VALUE >= 0);";
        return "CREATE DOMAIN " + qSchema + "positive_amount AS NUMERIC(12, 2)\n  CHECK (VALUE >= 0);";
    }
    if (folder == "exceptions" && d == K::Firebird)
        return "CREATE OR ALTER EXCEPTION EX_CUSTOM_ERROR '操作失败：请检查输入条件';";
    if (folder == "extensions") {
        if (d == K::DuckDb)
            return "INSTALL httpfs;\nLOAD httpfs;";
        return "CREATE EXTENSION IF NOT EXISTS pg_stat_statements;";
    }
    if (folder == "foreignTables")
        return "CREATE FOREIGN TABLE " + qSchema + "ext_table (\n  id BIGINT,\n  name TEXT\n)\nSERVER foreign_server_name;";
    if (folder == "publications")
        return "CREATE PUBLICATION new_publication FOR ALL TABLES;";
    if (folder == "subscriptions")
        return "CREATE SUBSCRIPTION new_subscription\n  CONNECTION 'host=127.0.0.1 port=5432 dbname=app user=repl'\n  PUBLICATION new_publication;";
    if (folder == "eventTriggers")
        return "CREATE EVENT TRIGGER audit_ddl\n  ON ddl_command_end\n  EXECUTE FUNCTION log_ddl_event();";
    if (folder == "collations") {
        if (d == K::Firebird)
            return "CREATE COLLATION UNICODE_CI_AI FOR UTF8 FROM UNICODE CASE INSENSITIVE ACCENT INSENSITIVE;";
        return "CREATE COLLATION " + qSchema + "custom_utf8 (LOCALE = 'en_US.utf8');";
    }
    if (folder == "rules") {
        const auto rel = parentOrNode.object.isEmpty() ? QString("target_table") : parentOrNode.object;
        return "CREATE OR REPLACE RULE protect_delete AS ON DELETE TO " + qSchema + quoteIdentifier(rel, d) + " DO INSTEAD NOTHING;";
    }
    if (folder == "filegroups")
        return "ALTER DATABASE " + quoteIdentifier(dbName, d) + " ADD FILEGROUP new_fg;";
    if (folder == "ddlTriggers")
        return "CREATE TRIGGER trg_prevent_drop_table\nON DATABASE\nFOR DROP_TABLE\nAS\nBEGIN\n  PRINT 'Drop table is audited';\nEND;";
    if (folder == "partitionFunctions")
        return "CREATE PARTITION FUNCTION pf_by_month (DATE)\nAS RANGE RIGHT FOR VALUES ('2026-01-01', '2026-07-01');";
    if (folder == "partitionSchemes")
        return "CREATE PARTITION SCHEME ps_by_month\nAS PARTITION pf_by_month ALL TO ([PRIMARY]);";
    if (folder == "fullTextCatalogs")
        return "CREATE FULLTEXT CATALOG ft_catalog_main AS DEFAULT;";
    if (folder == "doltBranches")
        return "CALL DOLT_BRANCH('feature-branch');";
    if (folder == "doltTags")
        return "CALL DOLT_TAG('v1.0.0', 'HEAD');";
    if (folder == "doltRemotes")
        return d == K::Doltgres
            ? QString("SELECT dolt_remote('add', 'origin', 'https://doltremoteapi.dolthub.com/org/repo');")
            : QString("CALL DOLT_REMOTE('add', 'origin', 'https://doltremoteapi.dolthub.com/org/repo');");
    if (folder == "timescaleJobs")
        return "SELECT add_retention_policy('metrics', INTERVAL '30 days');";
    if (folder == "dynamicTables")
        return "CREATE DYNAMIC TABLE " + qSchema + "mv_summary\nSCHEDULE '*/10 * * * *'\nAS SELECT count(*) AS total FROM " + qSchema + "source_table;";
    if (folder == "tableGroups")
        return "CREATE TABLEGROUP IF NOT EXISTS new_tg;";
    if (folder == "ttlJobs")
        return "ALTER TABLE " + qDb + "target_table MODIFY TTL SET EXPIRE AFTER 30 DAY;";
    if (folder == "crdbSchedules")
        return "CREATE SCHEDULE scheduled_backup\nFOR BACKUP INTO 'nodelocal://1/backups'\nRECURRING '@daily';";
    if (folder == "zoneConfigs")
        return "ALTER DATABASE " + quoteIdentifier(dbName, d) + " CONFIGURE ZONE USING num_replicas = 3;";
    return {};
}

QString extendedObjectEditScript(const ConnectionProfile &profile, const CatalogNode &node,
                                 const QString &currentDefinitionSql) {
    const auto d = profile.driver;
    const auto k = node.kind;
    if (!supportsExtendedObjectEdit(d, k))
        return extendedObjectCreateTemplate(profile, node);
    const auto name = node.object.isEmpty() ? node.name : node.object;
    const auto qName = quoteIdentifier(name, d);
    const auto schema = scopeOrFallback(profile, node);
    const auto qualified = qualifiedName(d, schema, name);
    const QString ref = commentReferenceBlock(currentDefinitionSql);

    if (k == "exception" && d == K::Firebird) {
        const QString trimmed = currentDefinitionSql.trimmed();
        if (trimmed.startsWith(QStringLiteral("CREATE OR ALTER EXCEPTION "), Qt::CaseInsensitive) ||
            trimmed.startsWith(QStringLiteral("CREATE EXCEPTION "), Qt::CaseInsensitive))
            return trimmed;
        return quesail::trText(QStringLiteral("CREATE OR ALTER EXCEPTION %1 '操作失败：请检查输入条件';")).arg(qName);
    }
    if (k == "rule") {
        const QString trimmed = currentDefinitionSql.trimmed();
        if (trimmed.startsWith(QStringLiteral("CREATE RULE "), Qt::CaseInsensitive))
            return QStringLiteral("CREATE OR REPLACE RULE ") + trimmed.mid(12);
        return extendedObjectCreateTemplate(profile, node);
    }
    if (k == "domain") {
        if (d == K::Firebird) {
            return ref +
                   quesail::trText(QStringLiteral("-- 按需保留要执行的修改语句\n"
                                  "ALTER DOMAIN %1 SET DEFAULT 0;\n"
                                  "-- ALTER DOMAIN %1 DROP DEFAULT;\n"
                                  "-- ALTER DOMAIN %1 SET NOT NULL;\n"
                                  "-- ALTER DOMAIN %1 DROP NOT NULL;\n"
                                  "-- ALTER DOMAIN %1 ADD CONSTRAINT CHECK (VALUE >= 0);\n"
                                  "-- ALTER DOMAIN %1 DROP CONSTRAINT;\n"
                                  "-- ALTER DOMAIN %1 TYPE NUMERIC(14, 2);\n"
                                  "-- ALTER DOMAIN %1 TO new_domain_name;\n"
                                  "-- COMMENT ON DOMAIN %1 IS '';\n")).arg(qName);
        }
        return ref +
               quesail::trText(QStringLiteral("-- 按需保留要执行的修改语句\n"
                              "ALTER DOMAIN %1 SET DEFAULT NULL;\n"
                              "-- ALTER DOMAIN %1 DROP DEFAULT;\n"
                              "-- ALTER DOMAIN %1 SET NOT NULL;\n"
                              "-- ALTER DOMAIN %1 DROP NOT NULL;\n"
                              "-- ALTER DOMAIN %1 ADD CONSTRAINT chk_domain CHECK (VALUE <> '');\n"
                              "-- ALTER DOMAIN %1 DROP CONSTRAINT chk_domain;\n"
                              "-- ALTER DOMAIN %1 RENAME TO new_domain_name;\n"
                              "-- COMMENT ON DOMAIN %1 IS '';\n")).arg(qualified);
    }
    if (k == "foreignTable") {
        return ref +
               quesail::trText(QStringLiteral("-- 按需保留要执行的修改语句\n"
                              "ALTER FOREIGN TABLE %1 ADD COLUMN new_col TEXT;\n"
                              "-- ALTER FOREIGN TABLE %1 ALTER COLUMN col_name OPTIONS (SET option_name 'value');\n"
                              "-- ALTER FOREIGN TABLE %1 OPTIONS (SET option_name 'value');\n"
                              "-- ALTER FOREIGN TABLE %1 RENAME TO new_foreign_table_name;\n"
                              "-- COMMENT ON FOREIGN TABLE %1 IS '';\n")).arg(qualified);
    }
    if (k == "collation") {
        return ref +
               quesail::trText(QStringLiteral("-- 注意：PostgreSQL 不支持直接原地修改排序规则的 PROVIDER / LOCALE / RULES，如需变更请删除后重建。\n"
                              "ALTER COLLATION %1 REFRESH VERSION;\n"
                              "-- ALTER COLLATION %1 RENAME TO new_collation_name;\n"
                              "-- ALTER COLLATION %1 SET SCHEMA new_schema;\n"
                              "-- COMMENT ON COLLATION %1 IS '';\n")).arg(qualified);
    }
    if (k == "type") {
        return ref +
               quesail::trText(QStringLiteral("-- 按需保留要执行的修改语句（枚举 / 复合类型）\n"
                              "-- ALTER TYPE %1 ADD VALUE IF NOT EXISTS 'new_value';\n"
                              "-- ALTER TYPE %1 ADD ATTRIBUTE new_attr TEXT;\n"
                              "-- ALTER TYPE %1 RENAME TO new_type_name;\n"
                              "-- COMMENT ON TYPE %1 IS '';\n")).arg(qualified);
    }
    if (k == "extension") {
        return ref +
               QStringLiteral("ALTER EXTENSION %1 UPDATE;\n"
                              "-- ALTER EXTENSION %1 SET SCHEMA new_schema;\n").arg(qName);
    }
    if (k == "publication") {
        return ref +
               QStringLiteral("-- ALTER PUBLICATION %1 ADD TABLE schema.table_name;\n"
                              "-- ALTER PUBLICATION %1 DROP TABLE schema.table_name;\n"
                              "ALTER PUBLICATION %1 SET (publish = 'insert, update, delete, truncate');\n").arg(qName);
    }
    if (k == "subscription") {
        return ref +
               QStringLiteral("-- ALTER SUBSCRIPTION %1 SET PUBLICATION pub_name;\n"
                              "ALTER SUBSCRIPTION %1 REFRESH PUBLICATION;\n"
                              "-- ALTER SUBSCRIPTION %1 ENABLE;\n"
                              "-- ALTER SUBSCRIPTION %1 DISABLE;\n").arg(qName);
    }
    if (k == "eventTrigger") {
        return ref +
               QStringLiteral("ALTER EVENT TRIGGER %1 ENABLE;\n"
                              "-- ALTER EVENT TRIGGER %1 ENABLE ALWAYS;\n"
                              "-- ALTER EVENT TRIGGER %1 ENABLE REPLICA;\n"
                              "-- ALTER EVENT TRIGGER %1 DISABLE;\n"
                              "-- ALTER EVENT TRIGGER %1 RENAME TO new_trigger_name;\n"
                              "-- COMMENT ON EVENT TRIGGER %1 IS '';\n").arg(qName);
    }
    if (k == "ddlTrigger" && d == K::SQLServer) {
        const QString trimmed = currentDefinitionSql.trimmed();
        if (trimmed.startsWith(QStringLiteral("CREATE TRIGGER "), Qt::CaseInsensitive))
            return QStringLiteral("ALTER TRIGGER ") + trimmed.mid(15);
        return ref +
               QStringLiteral("ALTER TRIGGER %1 ON DATABASE\n"
                              "-- ENABLE TRIGGER %1 ON DATABASE;\n"
                              "-- DISABLE TRIGGER %1 ON DATABASE;\n"
                              "FOR DDL_DATABASE_LEVEL_EVENTS\nAS\nBEGIN\n    SET NOCOUNT ON;\nEND;\n").arg(qName);
    }
    if (k == "dynamicTable") {
        return ref +
               QStringLiteral("-- ALTER DYNAMIC TABLE %1 REFRESH;\n"
                              "CREATE OR REPLACE DYNAMIC TABLE %1\nAS SELECT 1;\n").arg(qualified);
    }
    if (k == "synonym") {
        return ref +
               QStringLiteral("CREATE OR REPLACE SYNONYM %1 FOR target_table;\n").arg(qualified);
    }
    if (k == "resourceGroup") {
        return ref +
               QStringLiteral("ALTER RESOURCE GROUP %1 WITH (CONCURRENCY = 20);\n").arg(qName);
    }
    return extendedObjectCreateTemplate(profile, node);
}

QString extendedObjectDropSql(const ConnectionProfile &profile, const CatalogNode &node, bool cascade) {
    const auto d = profile.driver;
    const auto k = node.kind;
    if (!isExtendedObjectKind(k))
        throw std::runtime_error("该对象类型不支持删除 SQL 生成");
    if (profile.readOnly || profile.http.enabled)
        throw std::runtime_error("只读连接不允许删除对象");
    const auto name = node.object.isEmpty() ? node.name : node.object;
    const auto qName = quoteIdentifier(name, d);
    const auto schema = scopeOrFallback(profile, node);
    const auto qualified = qualifiedName(d, schema, name);
    const QString suffix = (cascade && supportsExtendedObjectCascade(d, k))
        ? ((k == "type" && (usesOracleSql(d) || d == K::Dameng || d == K::YashanDb))
               ? QString(" FORCE")
               : QString(" CASCADE"))
        : QString{};

    if (k == "event") {
        const auto evScope = usesGaussEvents(d) ? schema : scopeOrFallback(profile, node, true);
        return "DROP EVENT " + qualifiedName(d, evScope, name);
    }
    if (k == "placementPolicy") return "DROP PLACEMENT POLICY " + qName;
    if (k == "resourceGroup") return "DROP RESOURCE GROUP " + qName;
    if (k == "synonym") {
        if (d == K::GoldenDb) return "DROP SYNONYM " + qualifiedName(d, scopeOrFallback(profile, node, true), name);
        return "DROP SYNONYM " + qualified;
    }
    if (k == "type") return "DROP TYPE " + qualified + suffix;
    if (k == "domain") return "DROP DOMAIN " + (d == K::Firebird ? qName : qualified + suffix);
    if (k == "exception" && d == K::Firebird) return "DROP EXCEPTION " + qName;
    if (k == "extension") return "DROP EXTENSION " + qName + suffix;
    if (k == "foreignTable") return "DROP FOREIGN TABLE " + qualified + suffix;
    if (k == "publication") return "DROP PUBLICATION " + qName + suffix;
    if (k == "subscription") return "DROP SUBSCRIPTION " + qName + suffix;
    if (k == "eventTrigger") return "DROP EVENT TRIGGER " + qName + suffix;
    if (k == "collation") {
        if (d == K::Firebird && node.key.startsWith(QLatin1String("system:")))
            throw std::runtime_error("不能删除 Firebird 内置排序规则");
        return "DROP COLLATION " + (d == K::Firebird ? qName : qualified + suffix);
    }
    if (k == "characterSet")
        throw std::runtime_error("字符集为数据库内置只读对象，不支持删除");
    if (k == "rule") {
        const auto rel = node.tableProperties.value("table").toString().isEmpty()
            ? QString("target_table") : node.tableProperties.value("table").toString();
        return "DROP RULE " + qName + " ON " + qualifiedName(d, schema, rel) + suffix;
    }
    if (k == "filegroup") {
        const auto db = scopeOrFallback(profile, node, true);
        return "ALTER DATABASE " + quoteIdentifier(db, d) + " REMOVE FILEGROUP " + qName;
    }
    if (k == "ddlTrigger") return "DROP TRIGGER " + qName + " ON DATABASE";
    if (k == "partitionFunction") return "DROP PARTITION FUNCTION " + qName;
    if (k == "partitionScheme") return "DROP PARTITION SCHEME " + qName;
    if (k == "fullTextCatalog") return "DROP FULLTEXT CATALOG " + qName;
    if (k == "doltBranch")
        return d == K::Doltgres ? "SELECT dolt_branch('-d', " + sqlLit(name, d) + ")" : "CALL DOLT_BRANCH('-d', " + sqlLit(name, d) + ")";
    if (k == "doltTag")
        return d == K::Doltgres ? "SELECT dolt_tag('-d', " + sqlLit(name, d) + ")" : "CALL DOLT_TAG('-d', " + sqlLit(name, d) + ")";
    if (k == "doltRemote")
        return d == K::Doltgres ? "SELECT dolt_remote('remove', " + sqlLit(name, d) + ")" : "CALL DOLT_REMOTE('remove', " + sqlLit(name, d) + ")";
    if (k == "timescaleJob")
        return "SELECT delete_job(" + (node.key.isEmpty() ? name : node.key) + ")";
    if (k == "dynamicTable") return "DROP DYNAMIC TABLE " + qualified + suffix;
    if (k == "tableGroup") return "DROP TABLEGROUP " + qName;
    if (k == "ttlJob") return "DROP SCHEDULE " + qName;
    if (k == "crdbSchedule") return "DROP SCHEDULE " + (node.key.isEmpty() ? qName : node.key);
    if (k == "zoneConfig") return "ALTER " + name + " CONFIGURE ZONE DISCARD";
    throw std::runtime_error("暂不支持删除此扩展对象");
}

QString extendedObjectToggleSql(const ConnectionProfile &profile, const CatalogNode &node, bool enable) {
    const auto d = profile.driver;
    const auto name = node.object.isEmpty() ? node.name : node.object;
    if (node.kind == "ddlTrigger" && d == K::SQLServer)
        return QString(enable ? "ENABLE TRIGGER " : "DISABLE TRIGGER ") + quoteIdentifier(name, d) + " ON DATABASE";
    if (node.kind == "eventTrigger" && isPgFamily(d))
        return "ALTER EVENT TRIGGER " + quoteIdentifier(name, d) + (enable ? " ENABLE" : " DISABLE");
    throw std::runtime_error("当前对象不支持启用或禁用切换");
}

std::optional<CatalogObjectDetails> readExtendedObjectDetails(Database &db, const ConnectionProfile &profile,
                                                              const CatalogNode &node, const Cancellation &cancel) {
    if (!isExtendedObjectKind(node.kind))
        return std::nullopt;
    CatalogObjectDetails details;
    details.properties << QPair<QString, QString>{"对象类型", extendedObjectTypeName(node.kind)};
    details.properties << QPair<QString, QString>{"对象名称", node.object.isEmpty() ? node.name : node.object};
    if (!node.database.isEmpty())
        details.properties << QPair<QString, QString>{"所属数据库", node.database};
    if (!node.schema.isEmpty())
        details.properties << QPair<QString, QString>{"所属 Schema", node.schema};
    if (!node.detail.isEmpty())
        details.properties << QPair<QString, QString>{"摘要说明", node.detail};
    if (!node.comment.isEmpty())
        details.properties << QPair<QString, QString>{"注释", node.comment};

    if (profile.driver == K::Firebird && populateFirebirdExtendedObjectDetails(db, profile, node, cancel, details))
        return details;

    if (isPgFamily(profile.driver) && populatePgExtendedObjectDetails(db, profile, node, cancel, details))
        return details;

    const auto defSql = extendedObjectDefinitionSql(profile, node);
    if (!defSql.isEmpty()) {
        try {
            const auto res = runBounded(db, defSql, cancel, 50);
            if (!res.error.isEmpty()) {
                details.warning = res.error;
            } else if (!res.rows.isEmpty()) {
                const auto &first = res.rows.front();
                for (qsizetype i = 0; i < res.columns.size() && i < first.size(); ++i) {
                    const auto val = first.at(i).toString();
                    if (!val.isEmpty())
                        details.properties << QPair<QString, QString>{res.columns.at(i), val.left(4096)};
                }
                if (res.columns.size() == 1 && res.rows.size() > 1) {
                    QStringList parts;
                    parts.reserve(res.rows.size());
                    for (const auto &row : res.rows) {
                        const QString chunk = row.value(0).toString();
                        if (!chunk.isEmpty())
                            parts.append(chunk);
                    }
                    details.sql = parts.join(QLatin1Char('\n'));
                } else if (res.columns.size() <= 2 && !first.isEmpty()) {
                    details.sql = first.back().toString();
                }
            }
        } catch (const std::exception &e) {
            details.warning = QString::fromUtf8(e.what());
        }
    }
    if (details.sql.isEmpty())
        details.sql = defSql;
    return details;
}

QString upgradeLegacyDamengTypeDefinitionSql(const QString &sql) {
    return upgradeDamengLegacyTypeDefinitionSqlImpl(sql);
}

bool catalogObjectDisabled(const CatalogNode &node) {
    static const QSet<QString> kToggleableKinds{
        QStringLiteral("trigger"), QStringLiteral("ddlTrigger"), QStringLiteral("eventTrigger"),
        QStringLiteral("event"), QStringLiteral("subscription"), QStringLiteral("index"),
        QStringLiteral("foreignKey"), QStringLiteral("check"), QStringLiteral("constraint"),
        QStringLiteral("scheduledJob"), QStringLiteral("ttlJob"), QStringLiteral("crdbSchedule"),
        QStringLiteral("timescaleJob"),
    };
    if (node.kind.isEmpty() || !kToggleableKinds.contains(node.kind))
        return false;
    if (node.tableProperties.contains(QStringLiteral("objectEnabled")))
        return !node.tableProperties.value(QStringLiteral("objectEnabled")).toBool();
    const QString triggerStatus = node.tableProperties.value(QStringLiteral("triggerStatus")).toString().trimmed();
    if (triggerStatus == QStringLiteral("已禁用") ||
        triggerStatus.compare(QLatin1String("DISABLED"), Qt::CaseInsensitive) == 0) {
        return true;
    }
    const bool allowSingleLetter = (node.kind == QLatin1String("event") ||
                                    node.kind == QLatin1String("trigger") ||
                                    node.kind == QLatin1String("eventTrigger"));
    const QStringList parts = node.detail.split(QChar(0x00B7));
    for (const QString &rawPart : parts) {
        const QString seg = rawPart.trimmed();
        const QString upper = seg.toUpper();
        if (seg == QStringLiteral("已禁用") || seg == QStringLiteral("停用") ||
            seg == QStringLiteral("已停用") || seg == QStringLiteral("已暂停") ||
            upper == QLatin1String("DISABLED") || upper == QLatin1String("SLAVESIDE_DISABLED") ||
            upper == QLatin1String("REPLICA_SIDE_DISABLED") || upper == QLatin1String("INACTIVE") ||
            upper == QLatin1String("PAUSED")) {
            return true;
        }
        if (allowSingleLetter && (upper == QLatin1String("D") || upper == QLatin1String("S")))
            return true;
    }
    return false;
}

} // namespace quesail
