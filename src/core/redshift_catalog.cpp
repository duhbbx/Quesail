#include "quesail/redshift_catalog.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database_scope.hpp"
#include "quesail/view_design.hpp"
#include "jdbc_catalog.hpp"
#include <QRegularExpression>
#include <algorithm>

namespace quesail {
namespace {
using K=DatabaseKind;
[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}
QueryResult read(Database& db, const QString& sql, QueryLimits limits, const Cancellation& cancel) {
    const auto result=db.executeDefinition(sql,limits,cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("Redshift 对象目录超过完整读取上限。");
    return result;
}
QString identifier(const QString& name) {
    if (name.isEmpty() || name.toUtf8().size()>127 || name.contains(QChar::Null))
        fail("请指定有效的 Redshift 对象名称。");
    return quoteIdentifier(name,K::Redshift);
}
QString literal(QString value) {
    return "'"+value.replace("'","''")+"'";
}
}
QString redshiftCurrentDatabase(Database& db,const QString& expected,const Cancellation& cancel) {
    const auto result=read(db,"SELECT current_database()",{2,8192,1024},cancel);
    const auto name=result.rows.value(0).value(0).toString();
    if (result.rows.size()!=1 || name.isEmpty() || (!expected.isEmpty() && name!=expected))
        fail("Redshift 会话当前数据库与所选对象不一致。");
    return name;
}

CatalogResult loadRedshiftRelations(Database& db,const CatalogNode& parent,const Cancellation& cancel) {
    CatalogResult output;
    const auto database=redshiftCurrentDatabase(db,parent.database,cancel);
    const auto prefix="SHOW TABLES FROM SCHEMA "+identifier(database)+"."+identifier(parent.schema);
    const auto result=read(db,prefix,{10000,12*1024*1024,16384},cancel);
    QHash<QString,qsizetype> columns;
    for(qsizetype i=0;i<result.columns.size();++i) columns.insert(result.columns[i].toLower(),i);
    if (!columns.contains("table_subtype") && columns.contains("table_sub_type"))
        columns.insert("table_subtype",columns.value("table_sub_type"));
    for (const auto& name:{"table_name","database_name","schema_name","table_type","table_subtype"})
        if (!columns.contains(name)) fail("Redshift SHOW TABLES 未返回完整关系分类。");
    for (const auto& row:result.rows) {
        const auto column=[&](const QString& name){return row.value(columns.value(name,-1)).toString();};
        if (column("database_name")!=database || column("schema_name")!=parent.schema) continue;
        const auto name=column("table_name");
        if (name.isEmpty() || (!parent.object.isEmpty() && name!=parent.object)) continue;
        const auto subtype=column("table_subtype").toUpper();
        const auto type=column("table_type").toUpper();
        const auto kind=subtype.endsWith("MATERIALIZED VIEW") ? QString("materializedView") :
            type=="VIEW" ? QString("view") : QString("table");
        if (parent.object.isEmpty() &&
            ((parent.kind=="views" && kind!="view") || (parent.kind=="materializedViews" && kind!="materializedView") ||
             (parent.kind=="tables" && kind!="table"))) continue;
        auto node=parent;
        node.database=database;
        node.kind=kind;
        node.name=node.object=name;
        node.detail=type;
        node.comment=column("remarks");
        node.tableProperties["redshiftSubtype"]=subtype;
        node.tableProperties["redshiftOwner"]=column("owner");
        node.expandable=true;
        output.nodes<<std::move(node);
    }
    return output;
}

SourceDefinition readRedshiftView(Database& db,const ConnectionProfile& profile,
                                  const CatalogNode& input,const Cancellation& cancel) {
    auto matches=loadRedshiftRelations(db,input,cancel);
    if (matches.nodes.size()!=1 || matches.nodes.front().kind!=input.kind)
        fail("Redshift 视图类型或名称已变化，请刷新目录。");
    auto node=matches.nodes.front();
    const auto identity=db.executeBound(
        "SELECT c.oid::varchar FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n "
        "ON n.oid=c.relnamespace WHERE n.nspname=? AND c.relname=?",
        {node.schema,node.object},{2,8192,1024},cancel);
    if (identity.cancelled || cancel->load()) fail("操作已停止。");
    if (!identity.error.isEmpty()) fail(identity.error);
    const auto oid=identity.rows.value(0).value(0).toString();
    const auto type=node.tableProperties.value("redshiftSubtype").toString();
    if (type!="ICEBERG MATERIALIZED VIEW" && (identity.truncated || identity.cellTruncated ||
        identity.rows.size()!=1 || oid.isEmpty() || (!input.key.isEmpty() && input.key!=oid)))
        fail("未能确认 Redshift 视图身份，请刷新目录。");
    node.key=oid;
    SourceDefinition result;
    result.node=node;
    result.exists=true;
    const auto query=read(db,"SHOW VIEW "+viewQualifiedName(profile,node),{2,4*1024*1024,2*1024*1024},cancel);
    auto source=query.rows.value(0).value(0).toString().trimmed();
    if (query.rows.size()!=1 || source.isEmpty()) fail("未能完整读取 Redshift 视图定义。");
    if (node.kind=="materializedView") {
        result.sql=source;
        result.creationContext["readOnlyDefinition"]=true;
        result.creationContext["readOnlyReason"]="在物化视图设置中调整刷新计划。替换查询定义需要重新创建视图。";
        if (type=="MATERIALIZED VIEW") {
            const auto info=read(db,"SELECT * FROM svv_mv_info WHERE TRIM(database_name)="+
                literal(node.database)+" AND TRIM(schema_name)="+literal(node.schema)+
                " AND TRIM(name)="+literal(node.object),{2,8192,1024},cancel);
            if (info.rows.size()==1) {
                const auto& row=info.rows.front();
                const auto column=[&](const QString& key) {
                    const auto index=std::find_if(info.columns.cbegin(),info.columns.cend(),[&](const QString& name) {
                        return name.compare(key,Qt::CaseInsensitive)==0;
                    });
                    return index==info.columns.cend() ? QVariant{} : row.value(index-info.columns.cbegin());
                };
                const auto flag=[&](const QString& key) {
                    return column(key).toString().trimmed().toLower();
                };
                const auto automatic=flag("autorefresh");
                if (automatic=="t" || automatic=="true" || automatic=="1") result.node.tableProperties["refreshMode"]="YES";
                else if (automatic=="f" || automatic=="false" || automatic=="0") result.node.tableProperties["refreshMode"]="NO";
                bool validInterval=false;
                const auto interval=column("autorefresh_interval").toInt(&validInterval);
                if (validInterval && interval>=60 && interval<=86400) {
                    const auto usesDefault=flag("has_default_autorefresh_interval");
                    if (usesDefault=="t" || usesDefault=="true" || usesDefault=="1")
                        result.node.tableProperties["refreshInterval"]="DEFAULT";
                    else if (usesDefault=="f" || usesDefault=="false" || usesDefault=="0")
                        result.node.tableProperties["refreshInterval"]=QString::number(interval);
                }
                if (result.node.tableProperties.value("refreshMode")=="NO" &&
                    std::any_of(info.columns.cbegin(),info.columns.cend(),[](const QString& name) {
                        return name.compare("autorefresh_interval",Qt::CaseInsensitive)==0;
                    }) && !result.node.tableProperties.contains("refreshInterval"))
                    result.node.tableProperties["refreshInterval"]="DEFAULT";
                result.creationContext["stale"]=column("is_stale").toString();
                result.creationContext["state"]=column("state").toString();
            }
        } else {
            result.creationContext["readOnlyReason"]="此入口仅管理 Redshift 原生物化视图的刷新。";
        }
        return result;
    }
    if (!source.startsWith("CREATE ",Qt::CaseInsensitive)) {
        const auto columns=readJdbcTable(db,node,cancel,false,true);
        QStringList aliases;
        for (const auto& column:columns.columns) aliases<<identifier(column.name);
        while (source.endsWith(';')) source.chop(1);
        if (type=="LATE BINDING VIEW" && !QRegularExpression(R"(\bWITH\s+NO\s+SCHEMA\s+BINDING\s*$)",QRegularExpression::CaseInsensitiveOption).match(source).hasMatch())
            source+="\nWITH NO SCHEMA BINDING";
        source="CREATE VIEW "+viewQualifiedName(profile,node)+" ("+aliases.join(", ")+") AS\n"+source+";";
    }
    result.sql=source;
    return result;
}

QString buildRedshiftExternalSchemasSql(const QString& database) {
    const QString db = database.trimmed();
    QString whereClause;
    if (!db.isEmpty()) {
        QString esc = db;
        esc.replace(QLatin1Char('\''), QStringLiteral("''"));
        whereClause = QStringLiteral("\nWHERE databasename = '%1'").arg(esc);
    }
    return QStringLiteral(
               "SELECT schemaname, databasename, eskind, esoptions\n"
               "FROM pg_catalog.svv_external_schemas%1\n"
               "ORDER BY schemaname;")
        .arg(whereClause);
}

QString buildRedshiftExternalTablesSql(const QString& schemaName) {
    const QString sch = schemaName.trimmed();
    if (sch.isEmpty())
        return {};
    QString esc = sch;
    esc.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
               "SELECT schemaname, tablename, location, input_format, output_format, compressed\n"
               "FROM pg_catalog.svv_external_tables\n"
               "WHERE schemaname = '%1'\n"
               "ORDER BY tablename;")
        .arg(esc);
}

QString buildRedshiftDatasharesCatalogSql(bool inboundOnly) {
    const QString whereClause = inboundOnly
        ? QStringLiteral("\nWHERE share_type = 'INBOUND'")
        : QString();
    return QStringLiteral(
               "SELECT share_name, share_type, producer_account, producer_namespace, share_acl\n"
               "FROM pg_catalog.svv_datashares%1\n"
               "ORDER BY share_name;")
        .arg(whereClause);
}

QString buildRedshiftTablesFallbackSql(const QString& schemaName,
                                       bool hasSvvTableInfoPrivilege) {
    QString s = schemaName.trimmed();
    if (s.isEmpty() || s.contains(QChar::Null))
        return {};
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    if (hasSvvTableInfoPrivilege) {
        return QStringLiteral(
            "SELECT \"table\" AS table_name, tbl_rows AS approx_rows, size AS size_mb, diststyle, sortkey1 "
            "FROM pg_catalog.svv_table_info "
            "WHERE \"schema\" = '%1' "
            "ORDER BY \"table\";")
            .arg(s);
    }
    return QStringLiteral(
        "SELECT c.relname AS table_name, COALESCE(c.reltuples::bigint, 0) AS approx_rows, "
        "CASE c.relkind WHEN 'p' THEN 'PARTITIONED' WHEN 'f' THEN 'FOREIGN' ELSE 'TABLE' END AS table_kind "
        "FROM pg_catalog.pg_class c "
        "JOIN pg_catalog.pg_namespace ns ON ns.oid = c.relnamespace "
        "WHERE ns.nspname = '%1' AND c.relkind IN ('r', 'p', 'f') "
        "ORDER BY c.relname;")
        .arg(s);
}

QString buildRedshiftExternalColumnsSql(const QString& schemaName,
                                        const QString& tableName) {
    QString s = schemaName.trimmed();
    QString t = tableName.trimmed();
    if (s.isEmpty() || t.isEmpty() || s.contains(QChar::Null) || t.contains(QChar::Null))
        return {};
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    t.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
               "SELECT columnname, external_type, columnnum, part_key "
               "FROM pg_catalog.svv_external_columns "
               "WHERE schemaname = '%1' AND tablename = '%2' "
               "ORDER BY columnnum;")
        .arg(s, t);
}

QString buildRedshiftSetDefaultSchemaSql(const QString& schemaName,
                                         bool includePublicFallback) {
    QString s = schemaName.trimmed();
    if (s.isEmpty() || s.contains(QChar::Null))
        return {};
    s.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    if (includePublicFallback)
        return QStringLiteral("SET search_path TO \"%1\", \"$user\", public;").arg(s);
    return QStringLiteral("SET search_path TO \"%1\";").arg(s);
}

QString buildRedshiftExternalTablesTreeSql(const QString& schemaName) {
    QString s = schemaName.trimmed();
    if (s.contains(QChar::Null))
        return {};
    if (s.isEmpty()) {
        return QStringLiteral(
            "SELECT schemaname, tablename, location, input_format "
            "FROM pg_catalog.svv_external_tables "
            "ORDER BY schemaname, tablename;");
    }
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
        "SELECT schemaname, tablename, location, input_format "
        "FROM pg_catalog.svv_external_tables "
        "WHERE schemaname = '%1' "
        "ORDER BY schemaname, tablename;")
        .arg(s);
}

QString buildRedshiftMaterializedViewsSql(const QString& schemaName) {
    QString s = schemaName.trimmed();
    if (s.isEmpty() || s.contains(QChar::Null))
        return {};
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
        "SELECT n.nspname AS schema_name, c.relname AS view_name, "
        "COALESCE(mv.state, 0) AS refresh_state "
        "FROM pg_catalog.pg_class c "
        "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
        "LEFT JOIN pg_catalog.stv_mv_info mv ON mv.schema = n.nspname AND mv.name = c.relname "
        "WHERE n.nspname = '%1' AND c.relkind = 'm' "
        "ORDER BY c.relname;")
        .arg(s);
}

QString buildRedshiftDropMaterializedViewSql(const QString& schemaName,
                                             const QString& viewName,
                                             bool ifExists,
                                             bool cascade) {
    QString s = schemaName.trimmed();
    QString v = viewName.trimmed();
    if (v.isEmpty() || s.contains(QChar::Null) || v.contains(QChar::Null))
        return {};
    v.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    QString target;
    if (!s.isEmpty()) {
        s.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        target = QStringLiteral("\"%1\".\"%2\"").arg(s, v);
    } else {
        target = QStringLiteral("\"%1\"").arg(v);
    }
    return QStringLiteral("DROP MATERIALIZED VIEW %1%2%3;")
        .arg(ifExists ? QStringLiteral("IF EXISTS ") : QString{},
             target,
             cascade ? QStringLiteral(" CASCADE") : QString{});
}

QString formatRedshiftExtendedColumnType(const QString& rawTypeName) {
    const QString trimmed = rawTypeName.trimmed();
    if (trimmed.isEmpty())
        return QStringLiteral("UNKNOWN");
    const QString lower = trimmed.toLower();
    if (lower.contains(QLatin1String("redshift.util.redshiftobject")) ||
        lower == QLatin1String("super") ||
        lower.endsWith(QLatin1String(".super")))
        return QStringLiteral("SUPER");
    if (lower == QLatin1String("varbyte") || lower == QLatin1String("binary varying"))
        return QStringLiteral("VARBYTE");
    if (lower == QLatin1String("geometry"))
        return QStringLiteral("GEOMETRY");
    if (lower == QLatin1String("geography"))
        return QStringLiteral("GEOGRAPHY");
    if (lower == QLatin1String("hllsketch"))
        return QStringLiteral("HLLSKETCH");
    if (lower == QLatin1String("time with time zone") || lower == QLatin1String("timetz"))
        return QStringLiteral("TIMETZ");
    if (lower == QLatin1String("timestamp with time zone") || lower == QLatin1String("timestamptz"))
        return QStringLiteral("TIMESTAMPTZ");
    if (trimmed.contains(QLatin1Char('.'))) {
        const QString tail = trimmed.section(QLatin1Char('.'), -1).trimmed();
        return tail.isEmpty() ? QStringLiteral("SUPER") : tail.toUpper();
    }
    return trimmed.toUpper();
}

QString buildRedshiftDatabaseIsolatedSchemasSql(const QString& databaseName) {
    QString db = databaseName.trimmed();
    if (db.contains(QChar::Null))
        return {};
    if (db.isEmpty()) {
        return QStringLiteral(
            "SELECT schema_name, database_name, schema_type "
            "FROM pg_catalog.svv_all_schemas "
            "WHERE database_name = current_database() "
            "ORDER BY schema_name;");
    }
    db.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
        "SELECT schema_name, database_name, schema_type "
        "FROM pg_catalog.svv_all_schemas "
        "WHERE database_name = '%1' "
        "ORDER BY schema_name;")
        .arg(db);
}

bool isRedshiftSvvTableInfoPermissionError(const QString& errorText) {
    const QString l = errorText.trimmed().toLower();
    return l.contains(QLatin1String("svv_table_info")) &&
           (l.contains(QLatin1String("permission denied")) ||
            l.contains(QLatin1String("must be superuser")) ||
            l.contains(QLatin1String("access denied")));
}

QString buildRedshiftTableInfoFallbackSql(const QString& schema) {
    QString sc = schema.trimmed().isEmpty() ? QStringLiteral("public") : schema.trimmed();
    sc.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
        "SELECT n.nspname AS schema, c.relname AS \"table\", c.reltuples::bigint AS tbl_rows "
        "FROM pg_catalog.pg_class c "
        "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
        "WHERE n.nspname = '%1' AND c.relkind IN ('r', 'p', 'f') "
        "ORDER BY c.relname;")
        .arg(sc);
}

QString buildRedshiftTableCreateFallbackSql(const QString& schema, const QString& tableName) {
    QString tbl = tableName.trimmed();
    if (tbl.isEmpty() || tbl.contains(QChar::Null))
        return {};
    auto qPg = [](QString id) {
        id = id.trimmed();
        id.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QStringLiteral("\"%1\"").arg(id);
    };
    const QString sc = schema.trimmed().isEmpty() ? QStringLiteral("public") : schema.trimmed();
    return QStringLiteral("SHOW TABLE %1.%2;").arg(qPg(sc), qPg(tbl));
}

QString validateRedshiftAuthOptions(const QString& authMode,
                                    const QString& region,
                                    const QString& clusterOrWorkgroup) {
    const QString mode = authMode.trimmed().toLower();
    if (mode.contains(QLatin1String("iam")) || mode.contains(QLatin1String("sso")) ||
        mode.contains(QLatin1String("serverless"))) {
        if (region.trimmed().isEmpty())
            return QStringLiteral("Redshift IAM / Serverless 认证需要填写 AWS Region。");
        if (clusterOrWorkgroup.trimmed().isEmpty())
            return QStringLiteral("Redshift IAM / Serverless 认证需要填写 Cluster ID 或 Workgroup 名称。");
    }
    return {};
}
}
