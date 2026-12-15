#include "quesail/intersystems.hpp"
#include "quesail/i18n.hpp"
#include "quesail/materialize.hpp"
#include "h2_objects.hpp"
#include "hsql_objects.hpp"
#include "derby_objects.hpp"
#include "ignite3_objects.hpp"
#include "ignite2_objects.hpp"
#include "dremio.hpp"
#include "quesail/informix.hpp"
#include "quesail/questdb.hpp"
#include "quesail/risingwave.hpp"
#include "quesail/tdengine.hpp"
#include "quesail/iotdb.hpp"
#include "quesail/cnosdb.hpp"
#include "quesail/kwdb.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/spanner.hpp"
#include "databend_table.hpp"
#include "quesail/hana.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/view_design.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/sql_editor_helpers.hpp"
#include <QJsonDocument>
#include <QJsonParseError>
#include <QTime>
#include <cmath>
#include <limits>
#include "quesail/cql_values.hpp"
#include "quesail/cql_views.hpp"
#include "quesail/transwarp_catalog.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/query_data_source.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include "quesail/warehouse_data_edit.hpp"
#include "quesail/spark_catalog.hpp"
#include "quesail/impala_catalog.hpp"
#include "quesail/manticore.hpp"
#include "quesail/access.hpp"
#include "dolt_catalog.hpp"
#include "jdbc_catalog.hpp"
#include "quesail/tdsql_table.hpp"
#include "quesail/sql.hpp"
#include <algorithm>
#include <QCryptographicHash>
#include <QDataStream>
#include <QElapsedTimer>
#include <QIODevice>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QUuid>
#include <stdexcept>
namespace quesail {
namespace {
using K=DatabaseKind;
bool usesDriverEditTransaction(K kind) {
    if (kind==K::Ignite2 || isInterSystems(kind)) return true;
    return usesInformixObjectCatalog(kind) || usesVerifiedJdbcBaseTables(kind) || kind == K::Firebird || kind==K::HsqlDb || kind==K::Derby || kind==K::Ignite3 || isH2Family(kind) || kind == K::Db2 || isSpanner(kind) || kind==K::SapHana || kind==K::Vertica || kind==K::Teradata || kind==K::Exasol || kind==K::GBase8a || kind==K::Phoenix || usesSchemaOnlyJdbc(kind) ||
        usesPostgresJdbcBindings(kind) || kind == K::OceanBaseOracle || usesGaussWireCatalog(kind) ||
        usesPostgresCoordinator(kind) || kind==K::Snowflake || kind==K::DatabricksSql;
}
bool explicitNullsLast(K kind) {
    return usesVerifiedJdbcBaseTables(kind) || kind == K::DuckDb || kind==K::HsqlDb || kind==K::Derby || isH2Family(kind) || kind == K::Db2 || usesSchemaOnlyJdbc(kind) || usesPostgresJdbcBindings(kind);
}
[[noreturn]] void fail(QString message){throw std::runtime_error(message.toStdString());}
bool isNull(const QVariant& v){return !v.isValid() || v.isNull();}
QString bind(QVector<QVariant>& args,const QVariant& value,K k) {
    args << value;
    if (k == K::ClickHouse)
        return QString("{ndg_b%1:String}").arg(args.size());
    if (isGenericJdbc(k) || k == K::SQLServer || k==K::Access || k==K::BigQuery || isTrinoFamily(k) || usesTranswarpWarehouse(k) || k==K::Hive || usesSparkObjectDialect(k) || k==K::Impala || (usesDriverEditTransaction(k) && !usesNativePostgres(k)))
        return "?";
    return ((usesNativePostgres(k) || isStreamingSql(k) || k == K::DuckDb || k == K::QuestDb || k==K::KwDb) ? "$" :k==K::Oracle?":":"?")+QString::number(args.size());
}
QString bindColumn(QVector<QVariant>& args,const QVariant& value,K k,const TableColumn& column){
    if (k==K::Dremio) return dremioScalarSql(value,column.type);
    if (k==K::Phoenix) return phoenixScalarSql(value,column.type);
    auto marker=bind(args,value,k);
    if (k==K::Ignite2) return ignite2BoundValue(marker,args.last(),column);
    if (k==K::Ignite3) return ignite3BoundValue(marker,args.last(),column);
    if (k==K::Redshift && jdbcEditableScalarColumn(column)) {
        const auto type=column.type.simplified().toUpper();
        static const QRegularExpression valid(R"(\A[A-Z][A-Z0-9 ]*(?:\([0-9]+(?:,\s*[0-9]+)?\))?\z)");
        if (!valid.match(type).hasMatch()) fail("无法验证 Redshift 字段类型。");
        return "CAST("+marker+" AS "+type+")";
    }
    if (k==K::SapHana) {
        if (!hanaScalarColumn(column)) fail("请选择支持绑定值的 SAP HANA 标量字段。");
        const auto type=column.type.trimmed().toUpper();
        static const QRegularExpression valid(R"(\A[A-Z][A-Z0-9]*(?:\([0-9]+(?:,\s*[0-9]+)?\))?\z)");
        if (!valid.match(type).hasMatch()) fail("无法验证 SAP HANA 字段类型。");
        if (type.startsWith("BINARY") || type.startsWith("VARBINARY")) return marker;
        return "CAST("+marker+" AS "+type+")";
    }
    if (k==K::Materialize && column.type.compare("bytea",Qt::CaseInsensitive)==0 &&
        !isNull(value) && value.userType()!=QMetaType::QByteArray) {
        const auto hex=value.toString().trimmed();
        static const QRegularExpression bytes(R"(\A(?:[0-9A-Fa-f]{2})*\z)");
        if (!bytes.match(hex).hasMatch()) fail("二进制字段请输入十六进制值。");
        args.last()=QByteArray::fromHex(hex.toLatin1());
    }
    if (k==K::SpannerPostgres) {
        if (!spannerPostgresScalarColumn(column)) fail("请选择可绑定的 Spanner PostgreSQL 标量字段。");
        const auto type=column.type.simplified().toLower().section('(',0,0);
        if (type=="bytea") {
            if (!isNull(value) && value.userType()!=QMetaType::QByteArray) {
                const auto hex=value.toString().trimmed();
                static const QRegularExpression bytes(R"(\A(?:[0-9A-Fa-f]{2})*\z)");
                if (!bytes.match(hex).hasMatch()) fail("二进制字段请输入十六进制值。");
                args.last()=QByteArray::fromHex(hex.toLatin1());
            }
            return marker;
        }
        if (type=="text" || type=="varchar" || type=="character varying") return marker;
        return "CAST("+marker+" AS "+type+")";
    }
    if (k==K::Spanner) {
        if (!spannerScalarColumn(column)) fail("请选择支持绑定值的 Spanner 标量字段。");
        const auto type=column.type.section('(',0,0).toUpper();
        if (type=="BYTES" || type=="STRING") return marker;
        return "CAST("+marker+" AS "+type+")";
    }
    if (k==K::Snowflake && !isNull(value)) {
        const auto type=column.type.section('(',0,0).trimmed().toUpper();
        if (type=="VARIANT") return "PARSE_JSON("+marker+")";
        if (type=="OBJECT" || type=="ARRAY") return "CAST(PARSE_JSON("+marker+") AS "+type+")";
        if (QStringList{"NUMBER","DECIMAL","NUMERIC","DOUBLE","FLOAT","REAL","BOOLEAN",
            "DATE","TIME","TIMESTAMP_NTZ","TIMESTAMP_LTZ","TIMESTAMP_TZ"}.contains(type)) {
            static const QRegularExpression typed(R"(^[A-Z_]+(?:\([0-9]{1,2}(?:,\s*[0-9]{1,2})?\))?$)");
            if (!typed.match(column.type.toUpper()).hasMatch()) fail("无法验证 Snowflake 字段类型。");
            return "CAST("+marker+" AS "+column.type+")";
        }
    }
    if (k==K::DatabricksSql && !isNull(value)) {
        const auto type=column.type.trimmed().toUpper();
        static const QRegularExpression scalar(R"(^(?:TINYINT|SMALLINT|INT|INTEGER|BIGINT|FLOAT|DOUBLE|REAL|BOOLEAN|DATE|TIMESTAMP(?:_NTZ|_LTZ)?|DECIMAL(?:\([0-9]{1,2},\s*[0-9]{1,2}\))?)$)");
        if (scalar.match(type).hasMatch()) return "CAST("+marker+" AS "+type+")";
        if (type=="VARIANT") return "PARSE_JSON("+marker+")";
        if (type=="BINARY" && value.userType()!=QMetaType::QByteArray) {
            const auto hex=value.toString().trimmed();
            static const QRegularExpression hexBytes(R"(^(?:[0-9a-fA-F]{2})*$)");
            if (!hexBytes.match(hex).hasMatch()) fail("二进制字段请输入十六进制值。");
            return "UNHEX("+marker+")";
        }
    }
    if (k == K::ClickHouse) {
        // ClickHouse accepts a constant type name as a separate argument.
        const auto type = bind(args, column.type, k);
        return clickHouseTypedFilterExpression(column.type, marker, type);
    }
    if (isTrinoFamily(k)) {
        if (!trinoScalarType(column.type))
            fail("此列类型不支持按值比较，请使用自定义 WHERE。");
        if (column.type.compare("varbinary",Qt::CaseInsensitive)==0 && !isNull(value) &&
            value.userType()!=QMetaType::QByteArray) {
            static const QRegularExpression hex(R"(\A(?:[0-9A-Fa-f]{2})*\z)");
            if (!hex.match(value.toString()).hasMatch()) fail("二进制字段请输入十六进制值。");
            args.last()=QByteArray::fromHex(value.toString().toLatin1());
        }
        return "CAST(" + marker + " AS " + column.type + ")";
    }
    if ((!usesOracleSql(k) && !usesSchemaOnlyJdbc(k)) || isNull(value)) return marker;
    const auto type = column.type.trimmed().toUpper();
    if (k == K::Dameng) {
        const auto base = type.section('(', 0, 0).trimmed();
        if (QStringList{"NUMBER", "NUMERIC", "DECIMAL", "BIGINT"}.contains(base))
            args.last() = QVariant::fromValue(OracleInput{OracleInputKind::Number, value.toByteArray()});
        else if (base == "BLOB" || base == "IMAGE")
            args.last() = QVariant::fromValue(OracleInput{OracleInputKind::Blob, value.toByteArray()});
        else if (base == "CLOB" || base == "TEXT")
            args.last() = QVariant::fromValue(OracleInput{OracleInputKind::Clob, value.toByteArray()});
        return marker;
    }
    if(type=="DATE")return "TO_DATE("+marker+(value.toString().size()==10 ? ", 'YYYY-MM-DD')" : ", 'YYYY-MM-DD HH24:MI:SS')");
    if(type.startsWith("TIMESTAMP")){if(type.contains("WITH TIME ZONE"))return "TO_TIMESTAMP_TZ("+marker+", 'YYYY-MM-DD HH24:MI:SS.FF9 TZH:TZM')";return "TO_TIMESTAMP("+marker+", 'YYYY-MM-DD HH24:MI:SS.FF9')";}
    const auto base = type.section('(', 0, 0).trimmed();
    if (base == "NUMBER" || (k == K::YashanDb && QStringList{"NUMERIC", "DECIMAL"}.contains(base)))
        args.last() = QVariant::fromValue(OracleInput{OracleInputKind::Number, value.toByteArray()});
    else if (type == "BLOB" || type == "CLOB" || type == "NCLOB")
        args.last() = QVariant::fromValue(OracleInput{type == "BLOB" ? OracleInputKind::Blob :
            type == "CLOB" ? OracleInputKind::Clob : OracleInputKind::NationalClob, value.toByteArray()});
    return marker;
}
QueryResult check(Database& db,const QString& sql,const QVector<QVariant>& args,const Cancellation& cancel,QueryLimits limits={}) {
    if(cancel->load())fail("操作已停止");auto r=db.executeBound(sql,args,limits,cancel);if(r.cancelled)fail("操作已停止");if(!r.error.isEmpty())fail(r.error);return r;
}
QString dataIdentifier(QString name, K kind) {
    if (kind==K::BigQuery) return bigQueryIdentifier(name);
    if (kind==K::Access) return accessIdentifier(name);
    if (kind == K::ClickHouse) {
        name.replace("\\", "\\\\").replace("`", "\\`");
        return "`" + name + "`";
    }
    return quoteIdentifier(name, kind);
}
QStringList names(const TableDefinition& d, K kind) {
    QStringList result;
    for (const auto& column : d.columns)
        result << (kind==K::Phoenix?phoenixColumnName(column):dataIdentifier(column.name, kind));
    return result;
}
QString analyticalDataName(const CatalogNode& node, K kind) {
    QStringList parts;
    if (!node.database.isEmpty())
        parts << dataIdentifier(node.database, kind);
    if (isTrinoFamily(kind) && !node.schema.isEmpty())
        parts << dataIdentifier(node.schema, kind);
    parts << dataIdentifier(node.object, kind);
    return parts.join('.');
}
TableDefinition readAnalyticalDataTable(Database& db, const ConnectionProfile& profile,
                                        CatalogNode node, const Cancellation& cancel) {
    const auto kind = profile.driver;
    if (node.database.isEmpty())
        node.database = profile.database;
    if (kind == K::ClickHouse && node.database.isEmpty())
        node.database = "default";
    const auto target = analyticalDataName(node, kind);
    if (kind==K::PrestoSql && node.kind=="materializedView") {
        // PrestoSQL 350 SHOW COLUMNS only resolves table handles and logical views.
        const auto projection=check(db,"SELECT * FROM "+target+" LIMIT 0",{},cancel,{1,1024*1024,16384});
        if (projection.columns.isEmpty() || projection.columnTypes.size()!=projection.columns.size() ||
            projection.truncated || projection.cellTruncated)
            fail("未读取到完整的物化视图字段。");
        TableDefinition view;
        view.node=std::move(node);
        view.exists=true;
        for (int i=0;i<projection.columns.size();++i) {
            TableColumn col;
            col.name=col.originalName=projection.columns[i];
            col.type=projection.columnTypes[i];
            if (col.name.isEmpty() || col.type.isEmpty()) fail("物化视图字段目录缺少类型或名称。");
            view.columns << col;
        }
        return view;
    }
    const auto metadata = check(db, (kind == K::ClickHouse ? "DESCRIBE TABLE " : "SHOW COLUMNS FROM ") + target,
                                {}, cancel, {4096, 4 * 1024 * 1024, 16384});
    TableDefinition definition;
    definition.exists = true;
    definition.node = std::move(node);
    if (metadata.truncated || metadata.cellTruncated || metadata.rows.isEmpty())
        fail("未完整读取到表字段，请确认表存在且账号具有查看权限");
    for (const auto& row : metadata.rows) {
        TableColumn column;
        column.name = column.originalName = row.value(0).toString();
        column.type = row.value(1).toString();
        column.nullable = kind != K::ClickHouse || column.type.contains("Nullable(");
        if (column.name.isEmpty() || column.name.contains(QChar(0)) || column.type.isEmpty())
            fail("字段目录包含无效名称或类型");
        definition.columns << column;
    }
    return definition;
}
bool prestoAcidTable(const QString& ddl) {
    static const QRegularExpression transactional(R"((?:^|\s)transactional\s*=\s*true(?:\s*[,)]))",
        QRegularExpression::CaseInsensitiveOption);
    return transactional.match(ddl).hasMatch();
}

QString prestoSqlWriteDefinition(Database& db,const ConnectionProfile& profile,
                                 const TableDefinition& table,const Cancellation& cancel) {
    const auto& node=table.node;
    if (profile.driver!=K::PrestoSql || profile.readOnly || profile.http.enabled || node.kind!="table" ||
        node.database.isEmpty() || node.schema.isEmpty() || node.object.isEmpty() ||
        isSystemCatalogNode(profile.driver,node) || isPrestoSqlMaterializedStorage(node.object) ||
        table.columns.isEmpty() || table.columns.size()>64 ||
        !std::all_of(table.columns.cbegin(),table.columns.cend(),[](const auto& c) {
            return trinoScalarType(c.type) && c.name.compare("$path",Qt::CaseInsensitive)!=0;
        })) return {};
    const auto result=db.execute(definitionSql(profile,node),{2,4*1024*1024,1048576},cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty() || result.truncated || result.cellTruncated || result.rows.size()!=1) return {};
    const auto ddl=result.rows.front().value(0).toString();
    // Hive and Iceberg expose their file format in the server's native table DDL.
    static const QRegularExpression fileFormat(R"((?:^|\s)format\s*=\s*'(?:ORC|PARQUET)'(?:\s*[,)]))",
        QRegularExpression::CaseInsensitiveOption);
    if (!ddl.startsWith("CREATE TABLE ",Qt::CaseInsensitive) || !fileFormat.match(ddl).hasMatch()) return {};
    return ddl;
}

QString trinoIcebergWriteVersion(Database& db, const ConnectionProfile& profile,
                                const TableDefinition& table, const Cancellation& cancel) {
    const auto& node=table.node;
    if (profile.driver!=K::Trino || profile.readOnly || profile.http.enabled || node.kind!="table" ||
        node.database.isEmpty() || node.schema.isEmpty() || node.object.isEmpty() ||
        node.schema.compare("system",Qt::CaseInsensitive)==0 || isSystemCatalogNode(profile.driver,node) ||
        table.columns.isEmpty() || table.columns.size()>256 ||
        !std::all_of(table.columns.cbegin(),table.columns.cend(),[](const auto& c) {
            return trinoScalarType(c.type) && c.name.compare("$path",Qt::CaseInsensitive)!=0;
        })) return {};
    const auto connector=db.executeBound("SELECT connector_name FROM system.metadata.catalogs WHERE catalog_name=?",
        {node.database},{2,8192,1024},cancel);
    if (connector.cancelled || cancel->load()) fail("操作已停止。");
    if (!connector.error.isEmpty() || connector.truncated || connector.rows.size()!=1 ||
        connector.rows.front().value(0).toString()!="iceberg") return {};
    const auto ddl=db.execute(definitionSql(profile,node),{2,4*1024*1024,1048576},cancel);
    if (ddl.cancelled || cancel->load()) fail("操作已停止。");
    static const QRegularExpression format(R"((?:^|\s)format_version\s*=\s*[23](?:\s*[,)]))",
        QRegularExpression::CaseInsensitiveOption);
    if (!ddl.error.isEmpty() || ddl.truncated || ddl.cellTruncated || ddl.rows.size()!=1 ||
        !format.match(ddl.rows.front().value(0).toString()).hasMatch()) return {};
    auto metadata=node;
    metadata.object+="$metadata_log_entries";
    const auto latest=db.execute("SELECT file FROM "+tableQualifiedName(profile,metadata)+
        " ORDER BY timestamp DESC LIMIT 2",{2,65536,32768},cancel);
    if (latest.cancelled || cancel->load()) fail("操作已停止。");
    if (!latest.error.isEmpty() || latest.truncated || latest.cellTruncated) return {};
    return latest.rows.value(0).value(0).toString();
}

QStringList appendTrinoInsertValues(const DataRowChange& row,const TableDefinition& schema,
                                  K kind,QVector<QVariant>& args,QStringList& targets) {
    if (row.values.size()!=schema.columns.size() ||
        std::any_of(row.touched.cbegin(),row.touched.cend(),[&](int i) { return i<0 || i>=row.values.size(); }))
        fail("新增记录字段与原始结构不一致。");
    QStringList markers;
    for (int i=0;i<row.values.size();++i) {
        if (!row.touched.contains(i) || row.defaulted.contains(i)) continue;
        targets << quoteIdentifier(schema.columns[i].name,kind);
        markers << bindColumn(args,row.values[i],kind,schema.columns[i]);
    }
    if (markers.isEmpty()) fail("请至少填写一个字段。");
    return markers;
}
DataCommitResult writeDremioRows(Database& db,const TableDefinition& schema,
                                  const QVector<DataRowChange>& changes,const Cancellation& cancel) {
    DataCommitResult out;
    if (changes.isEmpty() || changes.size()>10 || !schema.node.tableProperties.value("dremioIceberg").toBool())
        fail("请选择可写 Iceberg 表。每次可新增或修改一行，或删除最多 10 行。");
    const auto current=readDremioTable(db,schema.node,cancel,false);
    if (!dremioIcebergTable(db,schema.node,cancel) || !sameTableStructure(schema,current))
        fail("Dremio 表结构已变化或目标不可写，请刷新后重试。");
    const auto state=changes.front().state;
    const auto name=dremioObjectName(schema.node);
    QString statement;
    if (state==DataRowState::Inserted) {
        if (changes.size()!=1) fail("请单次新增一行。");
        QStringList targets;
        QVector<QVariant> bindValues;
        const auto values=appendTrinoInsertValues(changes.front(),schema,K::Dremio,bindValues,targets);
        statement="INSERT INTO "+name+" ("+targets.join(", ")+") VALUES ("+values.join(", ")+")";
    } else {
        if (!(state==DataRowState::Deleted || (state==DataRowState::Modified && changes.size()==1)))
            fail("请单次提交一次更新或选中行删除。");
        const auto snapshot=schema.node.tableProperties.value("dremioSnapshot").toString();
        if (snapshot.isEmpty() || dremioIcebergSnapshot(db,schema.node,cancel)!=snapshot)
            fail("Iceberg 快照已变化，请刷新后重试。");
        QStringList matches,checks;
        for (const auto& row:changes) {
            if (row.state!=state || row.original.size()!=schema.columns.size())
                fail("Dremio 缺少完整原记录。");
            QStringList columns;
            for (int i=0;i<row.original.size();++i) {
                const auto& field=schema.columns[i];
                const auto column=quoteIdentifier(field.name,K::Dremio);
                columns<<column+(isNull(row.original[i]) ? " IS NULL" :
                    " = "+dremioScalarSql(row.original[i],field.type));
            }
            const auto predicate="("+columns.join(" AND ")+")";
            if (matches.contains(predicate)) fail("选中的原始行重复。");
            matches<<predicate;
            checks<<"(SELECT count(*) FROM "+name+" WHERE "+predicate+")=1";
        }
        const auto where=" WHERE ("+matches.join(" OR ")+") AND "+checks.join(" AND ");
        if (state==DataRowState::Deleted) {
            statement="DELETE FROM "+name+where;
        } else {
            const auto& row=changes.front();
            if (row.values.size()!=schema.columns.size() || row.touched.isEmpty() ||
                !row.defaulted.isEmpty()) fail("Dremio 更新需要完整值，默认值请使用 SQL。");
            QStringList setters;
            for (const auto i:row.touched) {
                if (i<0 || i>=row.values.size()) fail("Dremio 字段已变化。");
                const auto& field=schema.columns[i];
                setters<<quoteIdentifier(field.name,K::Dremio)+" = "+dremioScalarSql(row.values[i],field.type);
            }
            statement="UPDATE "+name+" SET "+setters.join(", ")+where;
        }
    }
    if (statement.toUtf8().size()>4*1024*1024) fail("单次提交超过 4 MiB。");
    if (cancel->load()) { out.cancelled=true; return out; }
    const auto write=db.execute(statement,{2,8192,1024},cancel);
    out.error=write.error;
    out.cancelled=write.cancelled;
    out.commitUnknown=write.executionUnknown || out.cancelled;
    if (!out.error.isEmpty() || out.commitUnknown) return out;
    const auto count=write.affectedRows>0 ? write.affectedRows :
        write.rows.size()==1 && write.columns.size()==1 ? write.rows.front().value(0).toLongLong() : 0;
    if (count!=changes.size()) {
        out.commitUnknown=count!=0 || state==DataRowState::Inserted || write.rows.isEmpty();
        out.error="Dremio 返回的修改行数与预期不同，请刷新后核对。";
        return out;
    }
    if (state==DataRowState::Inserted) out.inserted=int(count);
    else if (state==DataRowState::Deleted) out.deleted=int(count);
    else out.updated=int(count);
    return out;
}

QString trinoOriginalPredicate(const DataRowChange& row,const TableDefinition& schema,K kind,
                              const QString& qualifier,QVector<QVariant>& args) {
    if (row.original.size()!=schema.columns.size() || row.version.isEmpty())
        fail("缺少用于核对的原始记录及文件路径。");
    QStringList terms{qualifier+quoteIdentifier("$path",kind)+" = "+bind(args,row.version,kind)};
    for (int i=0;i<schema.columns.size();++i)
        terms << qualifier+quoteIdentifier(schema.columns[i].name,kind)+" IS NOT DISTINCT FROM "+
            bindColumn(args,row.original[i],kind,schema.columns[i]);
    return terms.join(" AND ");
}

DataCommitResult writePrestoSqlRows(Database& db,const ConnectionProfile& profile,const TableDefinition& schema,
                                   const QVector<DataRowChange>& changes,const Cancellation& cancel) {
    DataCommitResult out;
    if (changes.isEmpty() || changes.size()>10) fail("PrestoSQL 每次最多删除 10 行，或新增一行。");
    const auto current=readAnalyticalDataTable(db,profile,schema.node,cancel);
    const auto ddl=prestoSqlWriteDefinition(db,profile,current,cancel);
    if (ddl.isEmpty() || ddl!=schema.node.tableProperties.value("prestoDataDdl").toString() ||
        !sameTableStructure(schema,current)) fail("表定义已变化或连接器不可写，请刷新后重试。");
    const auto name=tableQualifiedName(profile,schema.node);
    const bool insert=changes.size()==1 && changes.front().state==DataRowState::Inserted;
    QString statement;
    QVector<QVariant> values;
    if (insert) {
        QStringList targets;
        const auto markers=appendTrinoInsertValues(changes.front(),schema,profile.driver,values,targets);
        statement="INSERT INTO "+name+" ("+targets.join(", ")+") VALUES ("+markers.join(", ")+")";
    } else {
        if (!prestoAcidTable(ddl) || !schema.node.tableProperties.value("prestoAcidDelete").toBool())
            fail("只有经过验证的 Hive ACID 表支持从数据页删除记录。");
        QStringList matches, checks;
        QVector<DataRowChange> original;
        for (const auto& row : changes) {
            if (row.state!=DataRowState::Deleted ||
                std::any_of(original.cbegin(),original.cend(),[&](const auto& prior) {
                    return prior.version==row.version && prior.original==row.original;
                })) fail("请仅选择不同的原始记录。");
            original << row;
            matches << "("+trinoOriginalPredicate(row,schema,profile.driver,{},values)+")";
        }
        for (const auto& row : changes)
            checks << "(SELECT count(*) FROM "+name+" WHERE "+
                trinoOriginalPredicate(row,schema,profile.driver,{},values)+")=1";
        // Every selected row must still be unique in its original file before
        // Hive ACID applies this single delete statement to the matched rows.
        statement="DELETE FROM "+name+" WHERE ("+matches.join(" OR ")+") AND "+checks.join(" AND ");
    }
    if (cancel->load()) { out.cancelled=true; return out; }
    const auto result=db.executeBound(statement,values,{},cancel);
    out.error=result.error;
    out.cancelled=result.cancelled;
    out.commitUnknown=result.executionUnknown || result.cancelled;
    if (!out.error.isEmpty() || out.cancelled || out.commitUnknown) return out;
    if (result.affectedRows!=changes.size()) {
        out.commitUnknown=result.affectedRows!=0 || insert;
        out.error="服务器未确认全部记录，请刷新核对后再提交。";
        return out;
    }
    if (insert) out.inserted=1;
    else out.deleted=changes.size();
    return out;
}

DataCommitResult writeTrinoIcebergRow(Database& database,const ConnectionProfile& profile,
    const TableDefinition& schema,const QVector<DataRowChange>& changes,const Cancellation& cancel) {
    DataCommitResult out;
    const auto node=schema.node;
    if (changes.size()!=1) fail("Iceberg 数据页每次只能提交一行。");
    const auto current=readAnalyticalDataTable(database,profile,node,cancel);
    const auto liveVersion=trinoIcebergWriteVersion(database,profile,current,cancel);
    const auto baseline=schema.node.tableProperties.value("trinoIcebergVersion").toString();
    if (liveVersion.isEmpty() || liveVersion!=baseline || !sameTableStructure(schema,current))
        fail("表身份、结构或快照已变化，请刷新后核对。");
    const auto& change=changes.front();
    const auto table=tableQualifiedName(profile,node);
    const auto fields=names(schema,profile.driver);
    QString statement;
    QVector<QVariant> args;
    if (change.state==DataRowState::Inserted) {
        QStringList targets;
        const auto values=appendTrinoInsertValues(change,schema,profile.driver,args,targets);
        statement="INSERT INTO "+table+" ("+targets.join(", ")+") VALUES ("+values.join(", ")+")";
    } else if (change.state==DataRowState::Modified || change.state==DataRowState::Deleted) {
        if (change.original.size()!=fields.size() || change.values.size()!=fields.size() || change.version.isEmpty())
            fail("缺少用于核对的 Iceberg 原始记录。");
        // The source is empty if the original row is stale or still has a duplicate in its file.
        // Matching and mutation use one connector MERGE statement and one native snapshot.
        const auto sourceMatch=trinoOriginalPredicate(change,schema,profile.driver,{},args);
        const auto targetMatch=trinoOriginalPredicate(change,schema,profile.driver,"t.",args);
        statement="MERGE INTO "+table+" AS t USING (SELECT count(*) AS n FROM "+table+
            " WHERE "+sourceMatch+") AS s ON s.n=1 AND "+targetMatch;
        if (change.state==DataRowState::Deleted) statement += " WHEN MATCHED THEN DELETE";
        else {
            QStringList assignments;
            for (const auto i : change.touched) {
                if (i<0 || i>=fields.size() || change.defaulted.contains(i))
                    fail("Iceberg 仅支持明确填写的更新值。");
                assignments << fields[i]+" = "+bindColumn(args,change.values[i],profile.driver,schema.columns[i]);
            }
            if (assignments.isEmpty()) fail("请选择需要修改的字段。");
            statement += " WHEN MATCHED THEN UPDATE SET "+assignments.join(", ");
        }
    } else fail("未找到可提交的修改。");
    if (cancel->load()) { out.cancelled=true; return out; }
    const auto result=database.executeBound(statement,args,{},cancel);
    out.cancelled=result.cancelled;
    out.commitUnknown=result.executionUnknown || result.cancelled || result.affectedRows>1;
    out.error=result.error;
    if (out.cancelled || out.commitUnknown || !out.error.isEmpty()) return out;
    if (result.affectedRows!=1) {
        out.error="没有唯一匹配的原记录，或服务器未确认写入一条记录。请重新加载。";
        return out;
    }
    if (change.state==DataRowState::Inserted) out.inserted=1;
    else if (change.state==DataRowState::Modified) out.updated=1;
    else out.deleted=1;
    return out;
}

QString keyWhere(const TableDefinition& d,const QVector<QVariant>& original,QVector<QVariant>& args,K k,
                 const QString& rowId={}) {
    if (isInterSystems(k) && primaryKeyColumns(d).isEmpty()) {
        if (rowId.isEmpty() || rowId.size()>1024 || rowId.contains(QChar::Null) ||
            !d.node.tableProperties.value("interSystemsWritable").toBool())
            fail("缺少可核对的 InterSystems RowID。");
        return "%ID = "+bind(args,rowId,k);
    }
    if (k == K::Oracle && primaryKeyColumns(d).isEmpty()) {
        if (!isValidOracleRowId(rowId))
            fail("缺少可核对的 Oracle ROWID。");
        return "ROWID = CHARTOROWID(" + bind(args, rowId, k) + ")";
    }
    if (k==K::Phoenix) return phoenixKeyPredicate(d, original);
    if(original.size()!=d.columns.size())fail("原始行不完整");QStringList clauses;
    for(auto index:primaryKeyColumns(d)){if(isNull(original[index]))fail("主键含 NULL，无法唯一定位记录");clauses<<quoteIdentifier(d.columns[index].name,k)+" = "+bindColumn(args,original[index],k,d.columns[index]);}
    if(clauses.isEmpty())fail("没有主键，无法写入记录");return clauses.join(" AND ");
}
bool isSignedIntegerVariantType(int type) {
    return type == QMetaType::SChar || type == QMetaType::Short ||
           type == QMetaType::Int || type == QMetaType::Long ||
           type == QMetaType::LongLong;
}

bool isUnsignedIntegerVariantType(int type) {
    return type == QMetaType::UChar || type == QMetaType::UShort ||
           type == QMetaType::UInt || type == QMetaType::ULong ||
           type == QMetaType::ULongLong;
}

bool isFloatingVariantType(int type) {
    return type == QMetaType::Float || type == QMetaType::Double;
}

bool isDateTimeVariantType(int type) {
    return type == QMetaType::QDate || type == QMetaType::QTime ||
           type == QMetaType::QDateTime;
}

bool equalValue(const QVariant& a, const QVariant& b) {
    if (isNull(a) || isNull(b))
        return isNull(a) && isNull(b);
    const int ta = a.userType();
    const int tb = b.userType();
    if (ta == tb)
        return a == b;
    if (ta == QMetaType::QByteArray || tb == QMetaType::QByteArray ||
        ta == QMetaType::Bool || tb == QMetaType::Bool)
        return false;

    const bool signedA = isSignedIntegerVariantType(ta);
    const bool unsignedA = isUnsignedIntegerVariantType(ta);
    const bool signedB = isSignedIntegerVariantType(tb);
    const bool unsignedB = isUnsignedIntegerVariantType(tb);
    if ((signedA || unsignedA) && (signedB || unsignedB)) {
        if (signedA && signedB)
            return a.toLongLong() == b.toLongLong();
        if (unsignedA && unsignedB)
            return a.toULongLong() == b.toULongLong();
        const qint64 s = signedA ? a.toLongLong() : b.toLongLong();
        const quint64 u = unsignedA ? a.toULongLong() : b.toULongLong();
        return s >= 0 && static_cast<quint64>(s) == u;
    }

    auto matchIntAndString = [](const QVariant& intVar, bool isSigned, const QString& str) {
        if (str.isEmpty() || str.trimmed() != str)
            return false;
        bool ok = false;
        if (isSigned) {
            const qint64 parsed = str.toLongLong(&ok);
            return ok && str == QString::number(parsed) && parsed == intVar.toLongLong();
        }
        const quint64 parsed = str.toULongLong(&ok);
        return ok && str == QString::number(parsed) && parsed == intVar.toULongLong();
    };
    if ((signedA || unsignedA) && tb == QMetaType::QString)
        return matchIntAndString(a, signedA, b.toString());
    if ((signedB || unsignedB) && ta == QMetaType::QString)
        return matchIntAndString(b, signedB, a.toString());

    const bool floatA = isFloatingVariantType(ta);
    const bool floatB = isFloatingVariantType(tb);
    if ((floatA && (floatB || signedB || unsignedB)) ||
        (floatB && (signedA || unsignedA))) {
        const double da = a.toDouble();
        const double db = b.toDouble();
        return std::isfinite(da) && std::isfinite(db) && da == db;
    }
    auto matchFloatAndString = [](double numVal, const QString& str) {
        if (!std::isfinite(numVal) || str.isEmpty() || str.trimmed() != str)
            return false;
        bool ok = false;
        const double parsed = str.toDouble(&ok);
        return ok && std::isfinite(parsed) && parsed == numVal;
    };
    if (floatA && tb == QMetaType::QString)
        return matchFloatAndString(a.toDouble(), b.toString());
    if (floatB && ta == QMetaType::QString)
        return matchFloatAndString(b.toDouble(), a.toString());

    if (isDateTimeVariantType(ta) && tb == QMetaType::QString)
        return a.toString() == b.toString();
    if (isDateTimeVariantType(tb) && ta == QMetaType::QString)
        return b.toString() == a.toString();

    return false;
}

int dataColumn(const TableDefinition& schema, const QString& name) {
    for (int i = 0; i < schema.columns.size(); ++i)
        if (schema.columns[i].name == name)
            return i;
    fail(quesail::trText(QString("字段“%1”已不存在，请检查筛选与排序")).arg(name));
}

struct CqlDataQuery {
    QString sql;
    QVector<QVariant> bindings;
};

QString cqlDataRelationName(const CatalogNode& node, DatabaseKind kind) {
    if (node.schema.isEmpty() || node.object.isEmpty() || node.schema.contains(QChar(0)) || node.object.contains(QChar(0)))
        fail("请选择带有完整键空间和名称的 CQL 对象。");
    return quoteIdentifier(node.schema, kind) + '.' + quoteIdentifier(node.object, kind);
}

QString cqlDataIdentity(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    if (node.kind != "table" && node.kind != "view") fail("请选择 CQL 表或物化视图");
    cqlDataRelationName(node, K::Cassandra);
    const auto sql = node.kind == "table"
        ? "SELECT id FROM system_schema.tables WHERE keyspace_name=? AND table_name=?"
        : "SELECT id FROM system_schema.views WHERE keyspace_name=? AND view_name=?";
    const auto result = check(db, sql, {node.schema, node.object}, cancel, {2, 4096, 256});
    const auto identity = QUuid(result.rows.value(0).value(0).toString());
    if (result.truncated || result.cellTruncated || result.rows.size() != 1 || identity.isNull() ||
        (!node.key.isEmpty() && QUuid(node.key) != identity))
        fail("表或物化视图已变化，请刷新目录后重新打开。");
    return identity.toString(QUuid::WithoutBraces);
}

bool cqlDataScalar(const QString& type);

TableDefinition readCqlDataTable(Database& db, const ConnectionProfile& profile, CatalogNode node,
                                 const QString& identity, const Cancellation& cancel) {
    auto folder = node;
    folder.kind = "columns";
    const auto result = loadCatalog(db, profile, folder, cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.nodes.isEmpty() || result.nodes.size() > 1024)
        fail("未能完整读取 CQL 字段，请确认表及其访问权限。");
    QVector<CatalogNode> partition, clustering, remaining;
    for (const auto& column : result.nodes) {
        const auto role = column.tableProperties.value("cqlColumnKind").toString();
        if (role == "partition_key") partition << column;
        else if (role == "clustering") clustering << column;
        else remaining << column;
    }
    if (partition.isEmpty()) fail("未能确定此对象的分区键。");
    const auto comparePosition = [](const CatalogNode& left, const CatalogNode& right) {
        return left.tableProperties.value("cqlColumnPosition").toInt() < right.tableProperties.value("cqlColumnPosition").toInt();
    };
    std::sort(partition.begin(), partition.end(), comparePosition);
    std::sort(clustering.begin(), clustering.end(), comparePosition);

    TableDefinition schema;
    schema.exists = true;
    schema.node = std::move(node);
    schema.node.key = identity;
    if (isScyllaCdcLog(profile.driver, schema.node.object, result.nodes))
        schema.node.tableProperties["scyllaCdcLog"] = true;
    QStringList partitionFields, clusteringFields;
    QVariantMap keyOrder;
    for (const auto& item : partition) partitionFields << item.name;
    for (const auto& item : clustering) {
        clusteringFields << item.name;
        keyOrder[item.name] = item.tableProperties.value("cqlColumnOrder");
    }
    schema.node.tableProperties["cqlPartitionFields"] = partitionFields;
    schema.node.tableProperties["cqlClusteringFields"] = clusteringFields;
    schema.node.tableProperties["cqlClusteringOrder"] = keyOrder;
    auto all = partition;
    all << clustering << remaining;
    const int keyCount = int(partition.size() + clustering.size());
    QStringList staticColumns;
    for (int pos = 0; pos < all.size(); ++pos) {
        const auto& item = all.at(pos);
        TableColumn column;
        column.originalName = column.name = item.name;
        column.type = item.tableProperties.value("cqlColumnType").toString();
        if (column.name.isEmpty() || column.type.isEmpty()) fail("CQL 字段目录不完整。");
        if (item.tableProperties.value("cqlColumnKind").toString() == "static") {
            column.protectedReason = "静态字段作用于整个分区，请在查询中显式编辑。";
            staticColumns << column.name;
        } else if (!cqlDataScalar(column.type))
            column.protectedReason = "此字段类型请通过 CQL 字面量写入。";
        if (pos < keyCount) {
            column.primaryKey = pos + 1;
            column.nullable = false;
        }
        schema.columns << std::move(column);
    }
    schema.node.tableProperties["cqlStaticColumns"] = staticColumns;
    schema.node.tableProperties["cqlBatchExistenceCheck"] = profile.driver == K::ScyllaDb;
    return schema;
}

bool cqlDataScalar(const QString& type) {
    static const QSet<QString> types{
        "text", "varchar", "ascii", "tinyint", "smallint", "int", "bigint",
        "uuid", "timeuuid", "boolean", "float", "double", "blob",
        "date", "time", "timestamp", "inet"
    };
    return types.contains(type);
}

QVariant cqlDataValue(const QVariant& input, const TableColumn& column) {
    if (isNull(input)) fail("CQL 主键条件必须填写值。");
    const auto value = input.toString();
    if (column.type == "boolean") {
        if (value.compare("true", Qt::CaseInsensitive) == 0) return true;
        if (value.compare("false", Qt::CaseInsensitive) == 0) return false;
        fail("布尔条件请输入 true 或 false。");
    }
    if (column.type == "blob" && input.userType() != QMetaType::QByteArray) {
        const auto raw = value.startsWith("0x", Qt::CaseInsensitive) ? value.mid(2) : value;
        static const QRegularExpression hex("^(?:[a-fA-F0-9]{2})*$");
        if (!hex.match(raw).hasMatch()) fail("BLOB 筛选值需要完整的十六进制字节。");
        return QByteArray::fromHex(raw.toLatin1());
    }
    return input;
}

bool canInsertCqlRow(const ConnectionProfile& profile, const TableDefinition& schema) {
    if (profile.readOnly || profile.http.enabled || schema.node.kind != "table" ||
        schema.node.tableProperties.value("scyllaCdcLog").toBool() ||
        schema.node.schema.isEmpty() || isSystemKeyspace(schema.node.schema) || QUuid(schema.node.key).isNull())
        return false;
    bool primaryKey = false;
    for (const auto& column : schema.columns) {
        if (column.type == "counter") return false;
        if (column.primaryKey) {
            if (!cqlDataScalar(column.type)) return false;
            primaryKey = true;
        }
    }
    return primaryKey;
}

void appendCqlDataBinding(QVector<QVariant>& bindings, const QVariant& value, const TableColumn& column,
                          qint64& bytes, bool allowNull = false) {
    const auto size = value.userType() == QMetaType::QByteArray
        ? value.toByteArray().size() : value.toString().toUtf8().size();
    bytes += size;
    if (size > 65536 || bytes > 1024 * 1024) fail("记录超过可提交大小。");
    bindings << (allowNull && isNull(value) ? QVariant{} : cqlDataValue(value, column));
}

bool canModifyCqlRow(const ConnectionProfile& profile, const TableDefinition& schema) {
    const auto staticColumns = schema.node.tableProperties.value("cqlStaticColumns").toStringList();
    return canInsertCqlRow(profile, schema) &&
        std::all_of(schema.columns.cbegin(), schema.columns.cend(), [&](const TableColumn& column) {
            return staticColumns.contains(column.name) || cqlDataScalar(column.type);
        });
}

void executeCqlDataChange(Database& db, const QString& statement, const QVector<QVariant>& bindings,
                          const Cancellation& cancel, const QString& conflict, bool& submitted, int responseRows = 1) {
    if (cancel->load()) fail("操作已停止。");
    submitted = true;
    const auto outcome = db.executeBound(statement, bindings, {responseRows, 4 * 1024 * 1024, 8192}, cancel);
    if (outcome.cancelled || cancel->load()) fail("操作已停止。");
    if (!outcome.error.isEmpty()) fail(outcome.error);
    if (outcome.rows.isEmpty() || outcome.truncated || outcome.columns.value(0) != "[applied]")
        fail("服务器未返回明确的 CQL 写入结果。");
    const bool applied = outcome.rows.front().value(0).toBool();
    for (const auto& row : outcome.rows) {
        if (row.value(0).userType() != QMetaType::Bool || row.value(0).toBool() != applied)
            fail("服务器未返回明确的 CQL 写入结果。");
    }
    submitted = false;
    if (!applied) fail(conflict);
}

DataCommitResult insertCqlDataRow(const ConnectionProfile& profile, const TableDefinition& schema,
                                  const DataRowChange& row, const Cancellation& cancel) {
    DataCommitResult result;
    bool submitted = false;
    try {
        if (!canInsertCqlRow(profile, schema)) fail("当前 CQL 表无法在数据页新增记录。");
        if (row.values.size() != schema.columns.size()) fail("新增记录的字段不完整。");
        for (const auto index : row.touched)
            if (index < 0 || index >= schema.columns.size()) fail("新增记录包含无效字段。");
        QStringList columns, markers;
        QVector<QVariant> bindings;
        qint64 bytes = 0;
        for (int index = 0; index < schema.columns.size(); ++index) {
            const auto& column = schema.columns[index];
            const auto& value = row.values[index];
            const bool provided = row.touched.contains(index);
            if (column.primaryKey && (!provided || isNull(value)))
                fail(quesail::trText(QStringLiteral("请填写完整主键字段 %1。")).arg(column.name));
            if (!provided || isNull(value)) continue;
            if (!column.protectedReason.isEmpty() || !cqlDataScalar(column.type))
                fail(quesail::trText(QStringLiteral("字段 %1 需要使用查询页写入。")).arg(column.name));
            columns << quoteIdentifier(column.name, profile.driver);
            markers << "?";
            appendCqlDataBinding(bindings, value, column, bytes);
        }
        if (cancel->load()) fail("操作已停止。");
        auto target = profile;
        target.database.clear();
        target.advanced.initialSql.clear();
        const auto db = connectDatabase(target);
        const auto identity = cqlDataIdentity(*db, schema.node, cancel);
        const auto current = readCqlDataTable(*db, target, schema.node, identity, cancel);
        if (current.columns != schema.columns ||
            current.node.tableProperties.value("cqlStaticColumns") != schema.node.tableProperties.value("cqlStaticColumns"))
            fail("表结构已变化。请重新加载后新增记录。");
        if (cancel->load()) fail("操作已停止。");
        const auto statement = "INSERT INTO " + cqlDataRelationName(current.node, profile.driver) +
            " (" + columns.join(", ") + ") VALUES (" + markers.join(", ") + ") IF NOT EXISTS";
        executeCqlDataChange(*db, statement, bindings, cancel, "此主键已存在，新增记录未写入。", submitted);
        result.inserted = 1;
    } catch (const std::exception& error) {
        result.cancelled = cancel->load();
        result.error = QString::fromUtf8(error.what());
        result.commitUnknown = submitted;
    }
    return result;
}

struct CqlRowMutation {
    QStringList statements, ttlColumns;
    QString where;
    QVector<QVariant> bindings, keyValues;
};

CqlRowMutation prepareCqlRowMutation(const TableDefinition& schema, const DataRowChange& row,
                                    K kind, const QString& relation, qint64& bytes) {
    if (!canModifyCqlDataRow(schema, row.original))
        fail("无法安全核对原始记录。请检查主键，或通过查询页操作此行。");
    const bool deleting = row.state == DataRowState::Deleted;
    if (!deleting && (row.state != DataRowState::Modified || row.touched.isEmpty() ||
                      row.values.size() != schema.columns.size()))
        fail("没有可提交的修改。");
    for (const auto index : row.touched)
        if (index < 0 || index >= schema.columns.size()) fail("修改包含无效字段。");

    CqlRowMutation mutation;
    const auto staticColumns = schema.node.tableProperties.value("cqlStaticColumns").toStringList();
    QStringList assignments, keyConditions, conditions;
    QVector<QVariant> changedValues, originalValues;
    bool hasNonNullCondition = false;
    const auto bytesBefore = bytes;
    for (int index = 0; index < schema.columns.size(); ++index) {
        const auto& column = schema.columns[index];
        const auto name = quoteIdentifier(column.name, kind);
        if (!deleting && row.touched.contains(index)) {
            if (column.primaryKey || !column.protectedReason.isEmpty())
                fail("数据页无法修改主键、静态字段或复杂类型。");
            assignments << name + "=?";
            mutation.ttlColumns << "TTL(" + name + ")";
            appendCqlDataBinding(changedValues, row.values[index], column, bytes, true);
        }
        if (column.primaryKey) {
            keyConditions << name + "=?";
            appendCqlDataBinding(mutation.keyValues, row.original[index], column, bytes);
        } else if (!staticColumns.contains(column.name)) {
            conditions << name + "=?";
            appendCqlDataBinding(originalValues, row.original[index], column, bytes, true);
            hasNonNullCondition |= !isNull(row.original[index]);
        }
    }
    mutation.where = " WHERE " + keyConditions.join(" AND ");
    const auto base = (deleting ? "DELETE FROM " + relation
        : "UPDATE " + relation + " SET " + assignments.join(", ")) + mutation.where;
    mutation.bindings = changedValues + mutation.keyValues;
    if (conditions.isEmpty()) {
        mutation.statements << base + " IF EXISTS";
        return mutation;
    }

    const auto condition = base + " IF " + conditions.join(" AND ");
    if (hasNonNullCondition) {
        mutation.statements << condition;
        mutation.bindings += originalValues;
        return mutation;
    }
    if (kind != K::ScyllaDb) fail("请通过查询页操作没有非空普通字段的记录。");
    // ScyllaDB can require the row to exist in the same batch as the equality checks.
    bytes += bytes - bytesBefore; // Both statements bind the key and any changed values.
    if (bytes > 1024 * 1024) fail("记录超过可提交大小。");
    mutation.statements << base + " IF EXISTS" << condition;
    mutation.bindings += changedValues + mutation.keyValues + originalValues;
    return mutation;
}

void verifyCqlDataUpdateTtl(Database& db, const CatalogNode& node, const QString& relation,
                            const CqlRowMutation& mutation, const Cancellation& cancel) {
    const auto tableTtl = check(db,
        "SELECT default_time_to_live FROM system_schema.tables WHERE keyspace_name=? AND table_name=?",
        {node.schema,node.object}, cancel, {2,4096,256});
    bool ttlFound = false;
    const auto ttl = tableTtl.rows.value(0).value(0).toInt(&ttlFound);
    if (tableTtl.rows.size() != 1 || !ttlFound) fail("未能确认表的默认 TTL。");
    if (ttl != 0) fail("表设置了默认 TTL，请在查询页保留过期规则。");
    const auto fieldTtl = check(db, "SELECT " + mutation.ttlColumns.join(", ") + " FROM " + relation + mutation.where,
        mutation.keyValues, cancel, {2,64 * 1024,256});
    if (fieldTtl.rows.size() != 1 || fieldTtl.truncated ||
        fieldTtl.rows.front().size() != mutation.ttlColumns.size())
        fail("记录已删除或不可读取，请重新加载。");
    if (std::any_of(fieldTtl.rows.front().cbegin(), fieldTtl.rows.front().cend(),
                   [](const QVariant& value) { return !isNull(value); }))
        fail("字段设置了 TTL，请在查询页保留过期规则。");
}

DataCommitResult modifyCqlDataRows(const ConnectionProfile& profile, const TableDefinition& schema,
                                  const QVector<DataRowChange>& changes, const Cancellation& cancel) {
    DataCommitResult result;
    bool submitted = false;
    try {
        if (!canModifyCqlRow(profile, schema)) fail("当前 CQL 表无法在数据页修改或删除记录。");
        if (changes.isEmpty() || changes.size() > maxCqlDeleteRows)
            fail(quesail::trText(QString("每次最多提交 %1 条同分区删除记录。")).arg(maxCqlDeleteRows));
        const bool deleting = changes.front().state == DataRowState::Deleted;
        if (changes.size() > 1) {
            QVector<QVector<QVariant>> rows;
            for (const auto& change : changes) {
                if (change.state != DataRowState::Deleted)
                    fail("请单独提交新增或修改的 CQL 记录。");
                rows << change.original;
            }
            if (!cqlDataRowsSharePartition(schema, rows))
                fail("请选择同一个分区内带有完整主键的不同记录。");
        }
        const auto relation = cqlDataRelationName(schema.node, profile.driver);
        qint64 bytes = 0;
        QStringList statements;
        QVector<QVariant> bindings;
        CqlRowMutation latest;
        for (const auto& row : changes) {
            latest = prepareCqlRowMutation(schema, row, profile.driver, relation, bytes);
            statements += latest.statements;
            bindings += latest.bindings;
        }

        if (cancel->load()) fail("操作已停止。");
        auto target = profile;
        target.database.clear();
        target.advanced.initialSql.clear();
        const auto db = connectDatabase(target);
        const auto identity = cqlDataIdentity(*db, schema.node, cancel);
        const auto current = readCqlDataTable(*db, target, schema.node, identity, cancel);
        for (const auto* key : {"cqlStaticColumns", "cqlPartitionFields"}) {
            if (current.node.tableProperties.value(key) != schema.node.tableProperties.value(key))
                fail("表结构已变化，请重新加载。");
        }
        if (current.columns != schema.columns) fail("表结构已变化，请重新加载。");
        if (!deleting) verifyCqlDataUpdateTtl(*db, current.node, relation, latest, cancel);
        const auto statement = statements.size() == 1 ? statements.front()
            : "BEGIN BATCH " + statements.join("; ") + "; APPLY BATCH";
        executeCqlDataChange(*db, statement, bindings, cancel,
                            "记录已被修改或删除，请重新加载后再提交。", submitted, int(statements.size()));
        if (deleting) result.deleted = int(changes.size());
        else result.updated = 1;
    } catch (const std::exception& error) {
        result.cancelled = cancel->load();
        result.error = QString::fromUtf8(error.what());
        result.commitUnknown = submitted;
    }
    return result;
}

QVector<DataFilterTerm> cqlWhereTerms(const TableDefinition& schema, QString expression) {
    expression = dataWhereExpression(K::Cassandra,expression);
    static const QRegularExpression condition(
        R"cql(\s*("(?:""|[^"])*"|[a-zA-Z_][a-zA-Z0-9_]*)\s*(>=|<=|=|>|<)\s*('(?:''|[^'])*'|[a-zA-Z0-9_.:+-]+)\s*)cql");
    static const QRegularExpression conjunction(R"(\bAND\s+)",QRegularExpression::CaseInsensitiveOption);
    static const QHash<QString,DataFilter> operators{{"=",DataFilter::Equal},{">",DataFilter::Greater},
        {">=",DataFilter::AtLeast},{"<",DataFilter::Less},{"<=",DataFilter::AtMost}};
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    constexpr auto anchoredMatch = QRegularExpression::AnchorAtOffsetMatchOption;
#else
    constexpr auto anchoredMatch = QRegularExpression::AnchoredMatchOption;
#endif
    QVector<DataFilterTerm> terms;
    qsizetype position=0;
    while (position < expression.size()) {
        const auto match=condition.match(expression,position,QRegularExpression::NormalMatch,anchoredMatch);
        if (!match.hasMatch() || terms.size()>=maxDataFilterTerms)
            fail("请输入用 AND 连接的 CQL 主键条件，例如 partition_id = 42 AND event_id >= 10。");
        auto column=match.captured(1);
        column=column.startsWith('"') ? column.mid(1,column.size()-2).replace("\"\"","\"") : column.toLower();
        auto value=match.captured(3);
        if (value.startsWith('\'')) value=value.mid(1,value.size()-2).replace("''","'");
        else if (value.compare("NULL",Qt::CaseInsensitive)==0)
            fail("CQL 主键条件必须填写非空值。");
        dataColumn(schema,column);
        terms << DataFilterTerm{column,operators.value(match.captured(2)),value};
        position=match.capturedEnd();
        if (position>=expression.size()) break;
        const auto separator=conjunction.match(expression,position,QRegularExpression::NormalMatch,anchoredMatch);
        if (!separator.hasMatch() || separator.capturedEnd()>=expression.size())
            fail("CQL 主键条件使用 AND 连接。");
        position=separator.capturedEnd();
    }
    return terms;
}

CqlDataQuery cqlDataQuery(const ConnectionProfile& profile, const TableDefinition& schema, const DataPageRequest& request) {
    if (!request.filters.isEmpty() && request.matchAny)
        fail("CQL 数据页使用 AND 组合主键条件。");
    if (request.filters.size() > maxDataFilterTerms || request.order.size() > maxDataSortTerms)
        fail("筛选或排序字段数量超出上限。");
    const auto partition = schema.node.tableProperties.value("cqlPartitionFields").toStringList();
    const auto clustering = schema.node.tableProperties.value("cqlClusteringFields").toStringList();
    const auto clusteringOrder = schema.node.tableProperties.value("cqlClusteringOrder").toMap();
    auto filters = request.filterExpression.isEmpty() ? request.filters : cqlWhereTerms(schema,request.filterExpression);
    if (filters.isEmpty() && request.filter != DataFilter::None) {
        if (request.filterColumn < 0 || request.filterColumn >= schema.columns.size()) fail("筛选字段无效");
        filters << DataFilterTerm{schema.columns.at(request.filterColumn).name, request.filter, request.filterValue};
    }
    auto order = request.order;
    if (order.isEmpty() && request.sortColumn >= 0) {
        if (request.sortColumn >= schema.columns.size()) fail("排序字段无效");
        order << DataSortTerm{schema.columns.at(request.sortColumn).name, request.descending};
    }
    CqlDataQuery query;
    QStringList predicates;
    QSet<QString> equalities;
    QHash<QString, int> bounds;
    for (const auto& filter : filters) {
        const auto column = schema.columns.at(dataColumn(schema, filter.column));
        if (!column.primaryKey || !cqlDataScalar(column.type))
            fail("此字段的类型不支持 CQL 主键筛选。");
        QString operation;
        int bound = 0;
        switch (filter.operation) {
        case DataFilter::Equal: operation = "="; bound = 4; break;
        case DataFilter::Greater: operation = ">"; bound = 1; break;
        case DataFilter::AtLeast: operation = ">="; bound = 1; break;
        case DataFilter::Less: operation = "<"; bound = 2; break;
        case DataFilter::AtMost: operation = "<="; bound = 2; break;
        default: fail("CQL 数据页可使用等于和范围条件。");
        }
        if (partition.contains(filter.column) && bound != 4)
            fail("分区字段只能使用等于条件。");
        const auto previous = bounds.value(filter.column);
        if ((previous & bound) || (previous && (bound == 4 || previous == 4)))
            fail("同一字段只能使用一项等于条件，或一组上下界条件。");
        bounds[filter.column] = previous | bound;
        if (bound == 4) equalities.insert(filter.column);
        predicates << quoteIdentifier(filter.column, profile.driver) + " " + operation + " ?";
        query.bindings << cqlDataValue(filter.value, column);
    }
    if ((!predicates.isEmpty() || !order.isEmpty()) &&
        !std::all_of(partition.cbegin(), partition.cend(), [&](const QString& column) { return equalities.contains(column); }))
        fail("请为每个分区字段填写等于条件。");
    bool previousEqual = true;
    for (const auto& column : clustering) {
        if (bounds.contains(column) && !previousEqual) fail("聚簇字段筛选需按键顺序填写，范围前的字段需使用等于。");
        previousEqual = previousEqual && equalities.contains(column);
    }
    QStringList ordering;
    if (!order.isEmpty()) {
        int position = 0;
        while (position < clustering.size() && clustering.at(position) != order.front().column &&
               equalities.contains(clustering.at(position))) ++position;
        const auto naturalDesc = [&](const QString& column) {
            return clusteringOrder.value(column).toString().compare("desc", Qt::CaseInsensitive) == 0;
        };
        const bool reversed = order.front().descending != naturalDesc(order.front().column);
        for (const auto& key : order) {
            if (position >= clustering.size() || key.column != clustering.at(position++))
                fail("请依照聚簇键顺序选择排序字段。");
            if ((key.descending != naturalDesc(key.column)) != reversed)
                fail("排序方向需与表的聚簇顺序全部一致，或全部反向。");
            ordering << quoteIdentifier(key.column, profile.driver) + (key.descending ? " DESC" : " ASC");
        }
    }
    query.sql = "SELECT " + names(schema, profile.driver).join(", ") + " FROM " +
        cqlDataRelationName(schema.node, profile.driver);
    if (!predicates.isEmpty()) query.sql += " WHERE " + predicates.join(" AND ");
    if (!ordering.isEmpty()) query.sql += " ORDER BY " + ordering.join(", ");
    return query;
}

QByteArray cqlQueryFingerprint(const ConnectionProfile& p, const TableDefinition& schema,
                               const CqlDataQuery& query, const DataPageRequest& request) {
    QByteArray description;
    QDataStream stream(&description, QIODevice::WriteOnly);
    stream << p.id << p.host << p.port << p.user << p.database << static_cast<int>(p.driver)
           << schema.node.key << query.sql << query.bindings << request.pageSize;
    return QCryptographicHash::hash(description, QCryptographicHash::Sha256);
}

struct DataOrder {
    int column;
    bool descending;
};

QVector<DataOrder> resolveOrder(const TableDefinition& schema, const DataPageRequest& request,
                                const QVector<int>& keys) {
    if (request.order.size() > maxDataSortTerms)
        fail("排序字段数量超出上限");
    QVector<DataOrder> order;
    QSet<int> seen;
    for (const auto& sort : request.order) {
        const auto column = dataColumn(schema, sort.column);
        if (seen.contains(column))
            fail("同一字段只能参加一次排序");
        seen.insert(column);
        order << DataOrder{column, sort.descending};
    }
    if (order.isEmpty()) {
        if (request.sortColumn < -1 || request.sortColumn >= schema.columns.size())
            fail("排序字段无效");
        if (request.sortColumn >= 0) {
            seen.insert(request.sortColumn);
            order << DataOrder{request.sortColumn, request.descending};
        }
    }
    const bool defaultDescending = order.isEmpty() && request.descending;
    for (const auto key : keys)
        if (!seen.contains(key))
            order << DataOrder{key, defaultDescending};
    return order;
}

QString filterPredicate(const QString& column, const TableColumn& info, DataFilter condition,
                        const QVariant& value, QVector<QVariant>& args, K kind) {
    QString comparison;
    switch (condition) {
    case DataFilter::Equal: comparison = " = "; break;
    case DataFilter::NotEqual: comparison = " <> "; break;
    case DataFilter::Less: comparison = " < "; break;
    case DataFilter::Greater: comparison = " > "; break;
    case DataFilter::AtMost: comparison = " <= "; break;
    case DataFilter::AtLeast: comparison = " >= "; break;
    case DataFilter::IsNull: return column + " IS NULL";
    case DataFilter::IsNotNull: return column + " IS NOT NULL";
    case DataFilter::Contains:
    case DataFilter::StartsWith: {
        if (isGenericJdbc(kind)) {
            const auto type=info.type.section('(',0,0).simplified().toUpper();
            if (!QStringList{"CHAR","NCHAR","VARCHAR","VARCHAR2","NVARCHAR","NVARCHAR2","CHARACTER",
                "CHARACTER VARYING","LONGVARCHAR","TEXT","CLOB","NCLOB"}.contains(type))
                fail("通用 JDBC 的包含和开头筛选适用于字符字段。");
            auto pattern=value.toString().replace("!", "!!").replace("%", "!%").replace("_", "!_");
            if (condition==DataFilter::Contains) pattern.prepend('%');
            pattern.append('%');
            return column+" LIKE "+bind(args,pattern,kind)+" ESCAPE '!'";
        }
        if (hasOlapWorkbench(kind)) {
            const auto text=olapString(value.toString());
            return "INSTR(CAST("+column+" AS STRING), "+text+")"+
                (condition==DataFilter::Contains?" > 0":" = 1");
        }
        if (kind==K::Databend) {
            const auto text=databendString(value.toString());
            return condition==DataFilter::Contains ? "POSITION("+text+" IN CAST("+column+" AS STRING)) > 0" :
                "STARTS_WITH(CAST("+column+" AS STRING), "+text+")";
        }
        if (kind == K::ClickHouse) {
            const auto text = bind(args, value.toString(), kind);
            return condition == DataFilter::Contains ? "position(toString(" + column + "), " + text + ") > 0"
                                                     : "startsWith(toString(" + column + "), " + text + ")";
        }
        if (kind==K::BigQuery || kind==K::Spanner) {
            if (kind==K::Spanner && (!spannerScalarColumn(info) || info.type.startsWith("BYTES",Qt::CaseInsensitive)))
                fail("请选择可转换为文本的 Spanner 标量字段。");
            const auto text=bind(args,value.toString(),kind);
            const auto expression="CAST("+column+" AS STRING)";
            return condition==DataFilter::Contains ? "STRPOS("+expression+", "+text+") > 0" :
                "STARTS_WITH("+expression+", "+text+")";
        }
        if (kind==K::SpannerPostgres || isStreamingSql(kind)) {
            if (kind==K::SpannerPostgres && (!spannerPostgresScalarColumn(info) || info.type.compare("bytea",Qt::CaseInsensitive)==0))
                fail("请选择可转换为文本的 Spanner PostgreSQL 字段。");
            const auto text=bind(args,value.toString(),kind);
            return (kind==K::RisingWave ? "POSITION("+text+" IN CAST("+column+" AS TEXT))" :
                "STRPOS(CAST("+column+" AS TEXT), "+text+")")+
                (condition==DataFilter::Contains ? " > 0" : " = 1");
        }
        if (isInterSystems(kind)) {
            const auto text=bind(args,value.toString(),kind);
            return "INSTR(CAST("+column+" AS VARCHAR(32768)), "+text+")"+
                (condition==DataFilter::Contains?" > 0":" = 1");
        }
        if (kind==K::Access) {
            const auto text=bind(args,value.toString(),kind);
            return "InStr(1, CStr("+column+"), "+text+", 1)"+
                (condition==DataFilter::Contains ? " > 0" : " = 1");
        }
        if (kind==K::QuestDb) {
            const auto text=bind(args,value.toString(),kind);
            const auto expression="CAST("+column+" AS STRING)";
            return condition==DataFilter::Contains ? "strpos("+expression+", "+text+") > 0" :
                "starts_with("+expression+", "+text+")";
        }
        if (kind == K::IoTDb || kind==K::CnosDb) {
            auto pattern=value.toString().replace("!", "!!").replace("%", "!%").replace("_", "!_");
            if (condition==DataFilter::Contains) pattern.prepend('%');
            pattern.append('%');
            return "CAST("+column+" AS "+(kind==K::CnosDb?"STRING":"TEXT")+") LIKE "+
                (kind==K::CnosDb?cnosDbLiteral(pattern):iotdbLiteral(pattern,"TEXT"))+" ESCAPE '!'";
        }
        if (kind == K::Tdengine) {
            QString pattern = condition == DataFilter::StartsWith ? "^" : "";
            const QString special = "\\.^$|()[]{}*+?";
            for (const auto ch : value.toString()) {
                if (special.contains(ch)) pattern += '\\';
                pattern += ch;
            }
            if (pattern.isEmpty() || pattern == "^") return column + " IS NOT NULL";
            return "CAST(" + column + " AS NCHAR(16384)) MATCH " + tdengineLiteral(pattern);
        }
        auto pattern = value.toString();
        pattern.replace("!", "!!").replace("%", "!%").replace("_", "!_");
        if (kind == K::SQLServer)
            pattern.replace("[", "![");
        if (condition == DataFilter::Contains)
            pattern.prepend('%');
        pattern.append('%');
        const QString type = isMySqlFamily(kind) ? "CHAR" : usesOracleSql(kind) ? "VARCHAR2(4000)"
            : kind == K::SQLServer ? "NVARCHAR(MAX)" : kind == K::Firebird ? "VARCHAR(8191)"
            : (kind == K::Db2 || kind==K::Derby) ? "VARCHAR(32672)" : (kind == K::Dameng || usesVerifiedJdbcBaseTables(kind)) ? "VARCHAR(4000)"
            : (kind==K::DatabricksSql || usesTranswarpWarehouse(kind) || kind==K::Hive || usesSparkObjectDialect(kind) || kind==K::Impala) ? "STRING" : kind==K::SapHana ? "NVARCHAR(5000)" : kind==K::HsqlDb ? "VARCHAR(32768)" : isH2Family(kind) || kind == K::Trino || kind==K::Ignite3 || kind==K::Ignite2 ? "VARCHAR" : "TEXT";
        return "CAST(" + column + " AS " + type + ") LIKE " + bind(args, pattern, kind) + " ESCAPE '!'";
    }
    default: fail("筛选方式无效");
    }
    if (kind==K::BigQuery) {
        args<<value;
        return column+comparison+bigQueryDataValue(info);
    }
    if (hasOlapWorkbench(kind)) return column+comparison+olapValue(value,info.type);
    if (kind==K::Databend) return column+comparison+databendScalar(value,info.type);
    if (kind==K::Tdengine) return column+comparison+tdengineLiteral(value,info.type);
    if (kind==K::IoTDb) return column+comparison+iotdbLiteral(value,info.type);
    if (kind==K::CnosDb) return column+comparison+cnosDbLiteral(value,info.type);
    return column + comparison + bindColumn(args, value, kind, info);
}

QString mysqlEditRestriction(Database& db, const ConnectionProfile& profile, const CatalogNode& table,
                             const Cancellation& cancel) {
    const auto schema = table.database.isEmpty() ? profile.database : table.database;
    if (profile.driver == K::Dolt) {
        if (isSystemCatalogNode(profile.driver,table))
            return "Dolt 系统表仅供查看";
        if (doltWorkingBranch(db,schema,cancel).isEmpty())
            return "请切换到可写分支以编辑 Dolt 表";
        const auto definition = db.execute("SHOW CREATE TABLE " + tableQualifiedName(profile,table),
                                           {2,1024*1024,1024*1024},cancel);
        if (definition.cancelled || cancel->load()) fail("已停止");
        if (!definition.error.isEmpty() || definition.truncated || definition.cellTruncated ||
            definition.rows.size() != 1 ||
            !definition.rows.front().value(1).toString().startsWith("CREATE TABLE ",Qt::CaseInsensitive))
            return "仅普通持久表支持事务编辑";
        return {};
    }
    if ((profile.driver == K::GoldenDb || profile.driver == K::CustomMySql) && isSystemCatalogNode(profile.driver,table))
        return "系统表仅供查看。";
    if (profile.driver == K::TdSql) {
        if (isSystemCatalogNode(profile.driver,table)) return "系统表仅供查看。";
        if (!tdSqlSupportsDistributedTransactions(db))
            return "事务编辑需要 TDSQL MySQL 5.7 或以上版本。";
    }
    if (profile.driver == K::PolarDbX) {
        const auto catalog = readPolarDbXRelations(db,schema,cancel);
        if (catalog.cancelled || cancel->load()) fail("已停止");
        if (catalog.truncated || catalog.cellTruncated || !catalog.error.isEmpty() ||
            std::none_of(catalog.rows.cbegin(),catalog.rows.cend(),[&](const auto& row) {
                return row.value(0).toString()==table.object && row.value(1).toString()=="table";
            })) return "仅普通持久表支持事务编辑。";
    }
    const auto storage = check(db, "SELECT engine, table_type FROM information_schema.tables "
        "WHERE table_schema=?1 AND table_name=?2", {schema, table.object}, cancel);
    if (storage.rows.size() != 1 || storage.rows[0][1].toString() != "BASE TABLE" ||
        storage.rows[0][0].toString().compare("InnoDB", Qt::CaseInsensitive) != 0)
        return "当前表不支持事务编辑";
    const auto definition = db.execute("SHOW CREATE TABLE " + tableQualifiedName(profile, table),
                                       {1, 16384, 4096}, cancel);
    if (definition.cancelled)
        fail("操作已停止");
    if (!definition.error.isEmpty())
        return "无法验证当前表是否支持事务编辑";
    // INFORMATION_SCHEMA can still resolve the persistent table if a
    // connection initialization script shadows it with a temporary table.
    if (definition.rows.size() != 1 ||
        !definition.rows.front().value(1).toString().startsWith("CREATE TABLE ", Qt::CaseInsensitive))
        return "仅普通持久表支持事务编辑";
    return {};
}

QString sqlServerEditRestriction(Database& db, const QString& table, const Cancellation& cancel) {
    const auto triggers = check(db,
        "SELECT COUNT(*) FROM sys.triggers WHERE parent_id=OBJECT_ID(?) "
        "AND is_disabled=0 AND is_instead_of_trigger=1", {table}, cancel);
    if (triggers.rows.value(0).value(0).toInt() > 0)
        return "包含 INSTEAD OF 触发器的表请通过 SQL 修改";
    if (db.serverVersion().section('.', 0, 0).toInt() >= 12) {
        const auto storage = check(db,
            "SELECT is_memory_optimized FROM sys.tables WHERE object_id=OBJECT_ID(?)", {table}, cancel);
        if (storage.rows.value(0).value(0).toBool())
            return "内存优化表请通过 SQL 修改";
    }
    return {};
}

QString firebirdEditRestriction(Database& db, const QString& name, const Cancellation& cancel) {
    const auto result = check(db, "SELECT COALESCE(RDB$RELATION_TYPE,0), COALESCE(RDB$SYSTEM_FLAG,0) "
        "FROM RDB$RELATIONS WHERE RDB$RELATION_NAME=?", {name}, cancel);
    if (result.rows.size() != 1)
        return "未能确认 Firebird 表的存储类型";
    if (result.rows[0].value(0).toInt() != 0 || result.rows[0].value(1).toInt() != 0)
        return "仅普通持久表支持事务编辑";
    return {};
}

QString h2EditRestriction(Database& db, const CatalogNode& table, const Cancellation& cancel) {
    if (!h2WritableBaseTable(db,table,cancel))
        return "仅 H2 本地存储的普通表支持事务编辑";
    return {};
}

QString driverEditRestriction(Database& db, K kind, const CatalogNode& table, const Cancellation& cancel) {
    if (isInterSystems(kind)) {
        ConnectionProfile profile;
        profile.driver=kind; profile.database=table.database;
        const auto live=readInterSystemsTable(db,profile,table,cancel,false);
        if (table.key.isEmpty() || live.node.key!=table.key ||
            !live.node.tableProperties.value("interSystemsWritable").toBool() ||
            !std::all_of(live.columns.cbegin(),live.columns.cend(),interSystemsScalar))
            return "InterSystems 数据编辑需要身份未变化的本地可写标量表。";
        return {};
    }
    if (usesInformixObjectCatalog(kind)) {
        const auto identity = informixTableIdentity(db,table,cancel,kind);
        if (identity.isEmpty() || identity != table.key || !informixLoggedDatabase(db, table.database, cancel))
            return "Informix 数据编辑需要日志数据库中身份未变化的普通事务表。";
        return {};
    }
    if (usesVerifiedJdbcBaseTables(kind)) {
        const auto identity=verifiedJdbcTableIdentity(db,kind,table,cancel);
        return !identity.isEmpty() && identity==table.key ? QString{} :
            QString("数据编辑需要身份未变化的永久基表。");
    }
    if (kind==K::Phoenix) {
        const auto identity=phoenixWritableTableId(db,table,cancel);
        return identity.isEmpty() || identity!=table.key
            ? QString("Phoenix 整批编辑需要已启用 Omid 的可写基表。") : QString{};
    }
    if (kind==K::GBase8a) {
        const auto identity=gbaseWritableTableId(db,table,cancel);
        if (identity.isEmpty() || identity!=table.key)
            return "需要带有效全局 HASH 主键的 GBase 8a EXPRESS 表。";
        return gbaseStandardTransactions(db,cancel)?QString{}:QString("当前 GBase 8a 节点未报告标准事务已启用。");
    }
    if (kind==K::Exasol) {
        const auto identity=exasolWritableTableId(db,table,cancel);
        return identity.isEmpty() || identity!=table.key
            ? QString("需要具有启用主键的 Exasol 本地表，请刷新表目录。") : QString{};
    }
    if (kind==K::Teradata) {
        const auto identity=teradataWritableTableId(db,table,cancel);
        return identity.isEmpty() || identity!=table.key
            ? QString("仅具有主键的 Teradata 普通持久表支持编辑，请刷新目录。") : QString{};
    }
    if (kind==K::Vertica) {
        const auto identity=verticaWritableTableId(db,table,cancel);
        return identity.isEmpty() || table.key!=identity
            ? QString("仅具有启用主键的 Vertica 普通用户表支持编辑，请刷新目录。") : QString{};
    }
    if (kind==K::SapHana) {
        const auto identity=hanaTableIdentity(db,table,cancel);
        if (identity.isEmpty() || table.key!=identity) return "请刷新 SAP HANA 普通用户表的目录身份。";
        return {};
    }
    if (isSpanner(kind)) {
        if (table.kind!="table" || isSystemCatalogNode(kind,table)) return "Spanner 系统目录和视图仅供读取。";
        const auto result=check(db,
            "SELECT TABLE_TYPE, SPANNER_STATE FROM INFORMATION_SCHEMA.TABLES WHERE TABLE_SCHEMA=? AND TABLE_NAME=?",
            {kind==K::SpannerPostgres && table.schema.isEmpty() ? QString("public") : table.schema,table.object},cancel,{2,8192,1024});
        if (result.rows.size()!=1 || result.rows.front().value(0)!="BASE TABLE" ||
            result.rows.front().value(1)!="COMMITTED")
            return "Spanner 需要状态已提交的原生表。";
        return {};
    }
    if (kind==K::DatabricksSql) {
        if (!databricksManagedTable(table)) return "仅 Unity Catalog 托管 Delta / Iceberg 表支持事务编辑。";
        if (!table.tableProperties.value("databricksCatalogCommits").toBool())
            return "请为表启用 Catalog commits 后刷新数据。";
        return {};
    }
    if (kind==K::Snowflake) {
        const auto identity=queryEditTableIdentity(db,table,cancel,kind);
        if (identity.isEmpty()) return "仅普通用户表和混合表支持编辑。";
        if (!table.key.isEmpty() && table.key!=identity) return "表目录已变化，请刷新后继续。";
        return {};
    }
    if (kind == K::Firebird)
        return firebirdEditRestriction(db, table.object, cancel);
    if (kind==K::Derby) {
        const auto current=derbyTableId(db,table,cancel);
        return !current.isEmpty() && current==table.key ? QString{} :
            QString("仅身份未变化的 Derby 用户基表支持编辑。");
    }
    if (kind==K::HsqlDb)
        return hsqlWritableBaseTable(db,table,cancel) ? QString{} :
            QString("HyperSQL 只允许编辑本地持久的 MEMORY 或 CACHED 普通表。");
    if (kind==K::Ignite3) {
        const auto id=ignite3TableId(db,table,cancel);
        return id.isEmpty() || id!=table.key ? QString("请选择身份未变化的 Ignite 3 用户表。") : QString{};
    }
    if (kind==K::Ignite2)
        return ignite2TransactionalTable(db,table,cancel) ? QString{} :
            QString("Ignite 2 事务编辑需要 Calcite、支持 SQL 事务的服务端和 TRANSACTIONAL 缓存。");
    if (isH2Family(kind))
        return h2EditRestriction(db, table, cancel);
    if (kind == K::OceanBaseOracle) {
        if (isSystemCatalogNode(kind, table)) return "系统表只读";
        return queryEditTableIdentity(db, table, cancel, kind).isEmpty()
            ? QString("仅 OceanBase 的普通持久表支持事务编辑") : QString{};
    }
    if (kind == K::YashanDb)
        return queryEditTableIdentity(db, table, cancel, kind).isEmpty()
            ? QString("仅崖山普通持久堆表支持事务编辑") : QString{};
    if (usesRenamedPostgresCatalog(kind) || kind==K::HighGo || usesGaussWireCatalog(kind) || usesPostgresCoordinator(kind))
        return queryEditTableIdentity(db,table,cancel,kind).isEmpty()
            ? QString(kind==K::Cloudberry ? "仅独立的普通堆表支持事务编辑。" : "仅普通用户表支持事务编辑。") : QString{};
    if (usesGaussJdbc(kind)) {
        const auto storage = check(db,
            "SELECT COALESCE(array_to_string(c.reloptions, ','), '') "
            "FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
            "WHERE n.nspname=? AND c.relname=? AND c.relkind='r' AND c.relpersistence IN ('p','u') "
            "AND n.nspname NOT IN ('pg_catalog','information_schema')", {table.schema, table.object}, cancel);
        const auto options = storage.rows.value(0).value(0).toString().split(',');
        if (storage.rows.size() != 1 || std::any_of(options.cbegin(), options.cend(), [](const auto& option) {
                return option.startsWith("orientation=") && option != "orientation=row";
            }))
            return "仅持久行存表支持事务编辑";
        return {};
    }
    const auto query = kind == K::Db2
        ? "SELECT COUNT(*) FROM SYSCAT.TABLES WHERE TABSCHEMA=? AND TABNAME=? AND TYPE='T' AND OWNERTYPE<>'S'"
        : "SELECT COUNT(*) FROM ALL_TABLES WHERE OWNER=? AND TABLE_NAME=? AND TEMPORARY='N' AND TABLESPACE_NAME IS NOT NULL";
    const auto result = check(db, query, {table.schema, table.object}, cancel);
    return result.rows.value(0).value(0).toInt() == 1 ? QString{} : QString("仅普通持久表支持事务编辑");
}

void driverEditTransaction(Database& db, TransactionAction action, const Cancellation& cancel) {
    const auto result = db.transaction(action, cancel);
    if (result.cancelled)
        fail("操作已停止");
    if (!result.error.isEmpty())
        fail(result.error);
}

void finishEditTransaction(Database& db, K kind, TransactionAction action, const Cancellation& cancel) {
    if (kind==K::GBase8a)
        check(db,action==TransactionAction::Commit?"COMMIT":"ROLLBACK",{},cancel);
    else if (hasGaussDatabaseNode(kind))
        gaussTransaction(db,action,cancel);
    else if (usesDriverEditTransaction(kind))
        driverEditTransaction(db, action, cancel);
    else
        check(db, action == TransactionAction::Commit ? "COMMIT" : "ROLLBACK", {}, cancel);
}

QString sqlServerPageSql(const QStringList& columns, const QString& from, const QStringList& order,
                         int offset, int fetch) {
    const auto fields = columns.join(", ");
    if (!offset) {
        return QString("SELECT TOP (%1) ").arg(fetch) + fields + from +
            (order.isEmpty() ? QString{} : QString(" ORDER BY ") + order.join(", "));
    }
    // ROW_NUMBER also supports SQL Server 2008, where OFFSET / FETCH is unavailable.
    QString alias = "__quesail_page_row";
    while (std::any_of(columns.cbegin(), columns.cend(), [&](const auto& column) {
        return column.compare(quoteIdentifier(alias, K::SQLServer), Qt::CaseInsensitive) == 0;
    })) {
        alias += "_";
    }
    alias = quoteIdentifier(alias, K::SQLServer);
    const auto ordering = order.isEmpty() ? QString("(SELECT NULL)") : order.join(", ");
    return "SELECT " + fields + " FROM (SELECT " + fields + ", ROW_NUMBER() OVER (ORDER BY " +
        ordering + ") AS " + alias + from + ") AS page_rows WHERE " + alias + " > " +
        QString::number(offset) + " AND " + alias + " <= " + QString::number(offset + fetch) +
        " ORDER BY " + alias;
}
}
QString dataWhereExpression(DatabaseKind kind, const QString& input, bool iotdbTable) {
    const auto bytes = input.trimmed().toUtf8();
    if (bytes.isEmpty() || bytes.size() > 4096 || bytes.contains('\0'))
        fail("请输入一条不超过 4096 字节的 WHERE 条件");
    const auto dialect = scriptDialect(kind,iotdbTable);
    if ((dialect == sql::Dialect::MySQL || dialect == sql::Dialect::ClickHouse ||
         dialect == sql::Dialect::Tdengine) && bytes.contains('\\'))
        fail("自定义条件中的引号请使用 SQL 双单引号转义");
    const std::string_view source(bytes.constData(), std::size_t(bytes.size()));
    const auto lexed = sql::lex(source, dialect);
    if (!lexed.diagnostics.empty() || lexed.tokens.empty())
        fail("WHERE 条件中的引号或表达式不完整");
    const auto tokenText = [&](const auto& token) {
        return QString::fromUtf8(bytes.constData() + token.begin, int(token.end - token.begin));
    };
    const auto& first = lexed.tokens.front();
    const bool leadingWhere = first.kind == sql::TokenKind::Word &&
        tokenText(first).compare("WHERE", Qt::CaseInsensitive) == 0;
    const auto offset = leadingWhere ? first.end : 0;
    static const QSet<QString> statementWords{
        "SELECT", "WITH", "UNION", "INTERSECT", "EXCEPT", "INTO", "OUTFILE", "DUMPFILE",
        "INSERT", "UPDATE", "DELETE", "MERGE", "RETURNING", "CREATE", "ALTER", "DROP", "TRUNCATE",
        "COMMIT", "ROLLBACK", "CALL", "EXEC", "EXECUTE", "GRANT", "REVOKE", "SET", "VALUES"
    };
    int depth = 0;
    for (std::size_t i = leadingWhere ? 1 : 0; i < lexed.tokens.size(); ++i) {
        const auto& token = lexed.tokens[i];
        const auto word = tokenText(token);
        if (token.kind == sql::TokenKind::Comment ||
            (token.kind == sql::TokenKind::Word && statementWords.contains(word.toUpper())))
            fail("自定义 WHERE 只接受一条条件表达式");
        if (token.kind != sql::TokenKind::Symbol)
            continue;
        if (word == ";" || word == "?" || word == ":" || word == "$" || word == "@")
            fail("WHERE 条件不能包含语句分隔符或参数占位符");
        if (word == "(") ++depth;
        if (word == ")" && --depth < 0) fail("WHERE 条件中的括号未配对");
    }
    const auto expression = QString::fromUtf8(bytes.constData() + offset, int(bytes.size() - offset)).trimmed();
    if (depth != 0 || expression.isEmpty())
        fail("WHERE 条件不完整");
    return expression;
}

namespace {
QStringList genericJdbcColumns(const GenericJdbcNames& names,const TableDefinition& table) {
    QStringList columns;
    for (const auto& field:table.columns) columns<<names.identifier(field.name);
    return columns;
}

bool comparableJdbcColumn(int type) {
    // java.sql.Types. Keep the common scalar types that round-trip through typed binding.
    switch (type) {
    case -16: case -15: case -9: case -7: case -6: case -5:
    case -4: case -3: case -2: case -1: case 1: case 2: case 3:
    case 4: case 5: case 6: case 7: case 8: case 12: case 16:
    case 91: case 92: case 93:
        return true;
    default:
        return false;
    }
}

QVariant jdbcTypedValue(const QVariant& value,int jdbcType) {
    if (!comparableJdbcColumn(jdbcType)) fail("不能精确绑定此 JDBC 字段类型。");
    if (isNull(value)) return QVariant::fromValue(JdbcTypedParameter{jdbcType,{}});
    if (jdbcType==-2 || jdbcType==-3 || jdbcType==-4) {
        if (value.userType()!=QMetaType::QByteArray) fail("JDBC 二进制字段需要字节值。");
    } else if (value.userType()==QMetaType::QByteArray) fail("需要 JDBC 标量字段值。");
    return QVariant::fromValue(JdbcTypedParameter{jdbcType,value});
}

QVariant typedJdbcComparison(const TableDefinition& table,int column,const QVariant& value) {
    return jdbcTypedValue(value,table.node.tableProperties.value("jdbcColumnTypes").toList().value(column).toInt());
}

}

bool genericJdbcTableCanEdit(const ConnectionProfile& profile,const GenericJdbcNames& names,const TableDefinition& table) {
    if (profile.readOnly || !names.writable || !names.serializable || table.node.kind!="table" ||
        isSystemCatalogNode(profile.driver,table.node) || primaryKeyColumns(table).isEmpty() || table.columns.size()>128)
        return false;
    // JDBC advertises connection transactions, not per-relation rollback. These
    // products report transactional user tables through the catalog types we allow.
    if (!genericJdbcTransactionalProduct(names.product)) return false;
    const auto types=table.node.tableProperties.value("jdbcColumnTypes").toList();
    return types.size()==table.columns.size() && std::all_of(types.cbegin(),types.cend(),[](const auto& type) {
        return comparableJdbcColumn(type.toInt());
    });
}

namespace {
void readGenericJdbcPage(Database& db,const ConnectionProfile& p,const DataPageRequest& request,
                         DataPageResult& out,const Cancellation& cancel) {
    const auto names=readGenericJdbcNames(db,cancel);
    const auto& table=out.schema;
    const auto columns=genericJdbcColumns(names,table);
    auto keys=primaryKeyColumns(table);
    QVector<QVariant> args;
    QStringList predicates;
    const auto addFilter=[&](int column,DataFilter op,const QVariant& value) {
        if (column<0 || column>=columns.size()) fail("请选择有效字段。");
        const bool text=op==DataFilter::Contains || op==DataFilter::StartsWith;
        const bool noValue=op==DataFilter::IsNull || op==DataFilter::IsNotNull;
        auto expression=filterPredicate(columns[column],table.columns[column],op,
            text || noValue ? value : typedJdbcComparison(table,column,value),args,p.driver);
        if (text && names.product.compare("Microsoft SQL Server",Qt::CaseInsensitive)==0)
            args.last()=args.last().toString().replace("[","![");
        predicates<<std::move(expression);
    };
    if (!request.filterExpression.isEmpty()) {
        auto dialect=p.driver;
        if (names.quote=="`") dialect=K::MySQL;
        else if (names.quote=="[" || names.product.compare("Microsoft SQL Server",Qt::CaseInsensitive)==0) dialect=K::SQLServer;
        else if (names.product.compare("PostgreSQL",Qt::CaseInsensitive)==0) dialect=K::PostgreSQL;
        predicates<<"("+dataWhereExpression(dialect,request.filterExpression)+")";
    } else if (!request.filters.isEmpty()) {
        if (request.filters.size()>maxDataFilterTerms) fail("筛选条件数量超出上限。");
        for (const auto& filter:request.filters) addFilter(dataColumn(table,filter.column),filter.operation,filter.value);
    } else if (request.filter!=DataFilter::None) {
        addFilter(request.filterColumn,request.filter,request.filterValue);
    }
    QStringList ordering;
    const auto types=table.node.tableProperties.value("jdbcColumnTypes").toList();
    if (keys.isEmpty() && request.order.isEmpty() && request.sortColumn<0) {
        for (int column=0;column<types.size();++column)
            if (comparableJdbcColumn(types[column].toInt())) keys<<column;
    }
    for (const auto& [column,descending]:resolveOrder(table,request,keys)) {
        if (!comparableJdbcColumn(types.value(column).toInt()))
            fail("请选择可排序的 JDBC 标量字段。");
        ordering<<columns[column]+(descending?" DESC":" ASC");
    }
    if (request.offset>1000000) fail("JDBC 分页位置超过 100 万行，请缩小筛选范围。");
    if (request.offset>0 && ordering.isEmpty()) fail("请选择排序字段后继续分页。");
    auto sql="SELECT "+columns.join(", ")+" FROM "+names.relation(table.node);
    if (!predicates.isEmpty()) sql+=" WHERE ("+predicates.join(request.matchAny?" OR ":" AND ")+")";
    if (!ordering.isEmpty()) sql+=" ORDER BY "+ordering.join(", ");
    out.result=db.executeJdbcPage(sql,args,int(request.offset),{request.pageSize+1},cancel);
    if (out.result.cancelled || cancel->load()) {
        out.cancelled=true;
        return;
    }
    if (!out.result.error.isEmpty()) fail(out.result.error);
    if (out.result.columns.size()!=table.columns.size() ||
        !std::equal(out.result.columns.cbegin(),out.result.columns.cend(),table.columns.cbegin(),
            [](const auto& label,const auto& field) { return label==field.name; }))
        fail("JDBC 查询返回字段与表目录不一致，请重新加载。");
    out.hasMore=out.result.rows.size()>request.pageSize && !ordering.isEmpty() && request.offset+request.pageSize<=1000000;
    if (out.result.rows.size()>request.pageSize) out.result.rows.removeLast();
    out.versions.resize(out.result.rows.size());
    const auto primary=primaryKeyColumns(table);
    const bool keysAvailable=std::all_of(out.result.rows.cbegin(),out.result.rows.cend(),[&](const auto& row) {
        return std::none_of(primary.cbegin(),primary.cend(),[&](int column) { return isNull(row.value(column)); });
    });
    out.editable=genericJdbcTableCanEdit(p,names,table) && keysAvailable &&
        !p.http.enabled && !out.result.cellTruncated && !out.result.truncated;
    if (!out.editable) {
        if (out.result.truncated || out.result.cellTruncated)
            out.readOnlyReason="当前页有截断，请缩小每页行数或筛选范围。";
        else if (ordering.isEmpty()) out.readOnlyReason="请选择排序字段以继续分页。";
        else out.readOnlyReason="通用 JDBC 编辑需要具备完整主键和已知事务能力的用户表。";
    }
}

}

DataCommitResult writeGenericJdbcRows(Database& database,const ConnectionProfile& p,const TableDefinition& snapshot,
                                      const QVector<DataRowChange>& changes,const Cancellation& cancel) {
    DataCommitResult result;
    bool active=false, committing=false;
    try {
        if (cancel->load()) { result.cancelled=true; return result; }
        if (changes.isEmpty() || changes.size()>1000 || p.http.enabled) fail("JDBC 数据提交范围无效。");
        const auto names=readGenericJdbcNames(database,cancel);
        if (!genericJdbcTableCanEdit(p,names,snapshot)) fail("所选 JDBC 对象不满足事务编辑条件。");
        database.setJdbcSerializable(cancel);
        const auto begin=database.transaction(TransactionAction::Begin,cancel);
        if (begin.cancelled || !begin.error.isEmpty()) fail(begin.error.isEmpty()?QString("操作已停止。"):begin.error);
        active=true;
        const auto table=readGenericJdbcTable(database,snapshot.node,cancel);
        if (table.columns!=snapshot.columns || table.node.tableProperties.value("jdbcColumnTypes")!=
            snapshot.node.tableProperties.value("jdbcColumnTypes"))
            fail("JDBC 表结构已变化，请刷新后重新编辑。");
        const auto fields=genericJdbcColumns(names,table);
        const auto target=names.relation(table.node);
        const auto keys=primaryKeyColumns(table);
        for (const auto& change:changes) {
            if (cancel->load()) fail("操作已停止。");
            const bool insert=change.state==DataRowState::Inserted;
            const bool update=change.state==DataRowState::Modified;
            const bool remove=change.state==DataRowState::Deleted;
            if (!insert && !update && !remove) continue;
            if ((insert || update) && change.values.size()!=fields.size()) fail("JDBC 编辑字段数量不一致。");
            if (!insert && change.original.size()!=fields.size()) fail("缺少 JDBC 原始行快照。");
            QStringList where;
            QVector<QVariant> keyArgs;
            if (!insert) {
                for (const auto key:keys) {
                    const auto value=change.original[key];
                    if (isNull(value)) fail("JDBC 原始主键包含 NULL。");
                    where<<fields[key]+" = ?";
                    keyArgs<<typedJdbcComparison(table,key,value);
                }
                const auto verify=database.executeJdbcPage("SELECT "+fields.join(", ")+" FROM "+target+
                    " WHERE "+where.join(" AND "),keyArgs,0,{2},cancel);
                if (verify.cancelled || cancel->load()) fail("操作已停止。");
                if (!verify.error.isEmpty()) fail(verify.error);
                if (verify.truncated || verify.cellTruncated || verify.rows.size()!=1 ||
                    verify.rows.front()!=change.original)
                    fail("原记录已发生变化，请重新加载后核对。");
            }
            QStringList namesToWrite, values, assignments;
            QVector<QVariant> args;
            if (!remove) {
                for (int column=0;column<fields.size();++column) {
                    const auto& field=table.columns[column];
                    if (!change.touched.contains(column) && !change.defaulted.contains(column)) continue;
                    if (!field.protectedReason.isEmpty()) fail("JDBC 生成字段不可直接写入。");
                    if (change.defaulted.contains(column) && insert) continue;
                    namesToWrite<<fields[column];
                    const bool useDefault=change.defaulted.contains(column);
                    values<<(useDefault?"DEFAULT":"?");
                    assignments<<fields[column]+" = "+values.last();
                    if (!useDefault) args<<typedJdbcComparison(table,column,change.values[column]);
                }
                if (namesToWrite.isEmpty()) {
                    if (update) continue;
                    fail("新增 JDBC 记录至少需要指定一个字段。");
                }
            }
            QString sql;
            if (insert) sql="INSERT INTO "+target+" ("+namesToWrite.join(", ")+") VALUES ("+values.join(", ")+")";
            else if (update) sql="UPDATE "+target+" SET "+assignments.join(", ")+" WHERE "+where.join(" AND ");
            else sql="DELETE FROM "+target+" WHERE "+where.join(" AND ");
            args+=keyArgs;
            const auto written=check(database,sql,args,cancel);
            if (!written.columns.isEmpty() || !written.moreResults.isEmpty() || written.affectedRows!=1)
                fail("JDBC 驱动未确认恰好写入一行，本批修改已停止。");
            if (insert) ++result.inserted;
            else if (update) ++result.updated;
            else ++result.deleted;
        }
        if (cancel->load()) fail("操作已停止。");
        committing=true;
        const auto committed=database.transaction(TransactionAction::Commit,cancel);
        if (committed.cancelled || !committed.error.isEmpty()) fail(committed.error.isEmpty()?QString("提交确认已停止。"):committed.error);
        active=false;
    } catch (const std::exception& e) {
        result.error=QString::fromUtf8(e.what());
        result.cancelled=cancel->load();
        result.inserted=result.updated=result.deleted=0;
        if (active) {
            try {
                const auto rolledBack=database.transaction(TransactionAction::Rollback,cancellation());
                result.rolledBack=!committing && !rolledBack.cancelled && rolledBack.error.isEmpty();
            } catch (const std::exception&) {}
            result.commitUnknown=committing || !result.rolledBack;
        }
    }
    return result;
}

bool supportsDataEditing(DatabaseKind kind) {
    return isGenericJdbc(kind) || kind == K::KwDb || kind == K::SQLite || kind == K::DuckDb || kind==K::Access || kind==K::ManticoreSearch || kind==K::BigQuery || usesTranswarpWarehouse(kind) || kind==K::Hive || usesSparkObjectDialect(kind) || kind==K::Impala || usesNativePostgres(kind) ||
        isMySqlFamily(kind) || kind == K::Oracle || kind == K::SQLServer || usesDriverEditTransaction(kind);
}

QString bigQueryDataPageSql(const ConnectionProfile& profile,const TableDefinition& schema,
                            const DataPageRequest& request,QVector<QVariant>& bindings) {
    const auto columns=names(schema,K::BigQuery);
    if (columns.isEmpty() || request.pageSize<1 || request.pageSize>1000 || request.offset<0 ||
        request.offset>1000000000 || request.filters.size()>maxDataFilterTerms)
        fail("BigQuery 数据页范围或字段无效。");
    const auto apply=[&](int field,DataFilter operation,const QVariant& value) {
        if (field<0 || field>=columns.size()) fail("请选择有效的 BigQuery 筛选字段。");
        const auto& column=schema.columns[field];
        if (operation==DataFilter::Contains || operation==DataFilter::StartsWith) {
            if (column.type.section('(',0,0)=="BYTES") fail("BigQuery BYTES 字段仅支持精确比较。");
        }
        if (operation!=DataFilter::IsNull && operation!=DataFilter::IsNotNull && !bigQueryScalarColumn(column))
            fail("请选择 BigQuery 标量字段做条件比较。");
        return filterPredicate(columns[field],column,operation,value,bindings,K::BigQuery);
    };
    QStringList conditions, order;
    if (!request.filterExpression.isEmpty())
        conditions<<dataWhereExpression(K::BigQuery,request.filterExpression);
    else if (!request.filters.isEmpty())
        for (const auto& item : request.filters) conditions<<apply(dataColumn(schema,item.column),item.operation,item.value);
    else if (request.filter!=DataFilter::None)
        conditions<<apply(request.filterColumn,request.filter,request.filterValue);
    for (const auto& [field,descending] : resolveOrder(schema,request,primaryKeyColumns(schema))) {
        if (!bigQueryScalarColumn(schema.columns[field])) fail("请选择 BigQuery 标量字段排序。");
        order<<columns[field]+(descending?" DESC":" ASC");
    }
    auto sql="SELECT "+columns.join(", ")+" FROM "+bigQueryRelationName(profile,schema.node);
    if (!conditions.isEmpty()) sql+=" WHERE ("+conditions.join(request.matchAny?" OR ":" AND ")+")";
    if (!order.isEmpty()) sql+=" ORDER BY "+order.join(", ");
    return sql+QString(" LIMIT %1 OFFSET %2").arg(request.pageSize+1).arg(request.offset);
}

DataCommitResult writeBigQueryRows(Database& db,const ConnectionProfile& profile,const TableDefinition& snapshot,
                                   const QVector<DataRowChange>& changes,const Cancellation& cancel) {
    DataCommitResult result;
    try {
        if (profile.readOnly || snapshot.node.kind!="table" || snapshot.node.detail!="TABLE" ||
            snapshot.node.key.isEmpty() || changes.size()>1000 || primaryKeyColumns(snapshot).isEmpty() ||
            !std::all_of(snapshot.columns.cbegin(),snapshot.columns.cend(),bigQueryScalarColumn))
            fail("BigQuery 编辑需要原生表、完整标量字段、主键与至多 1000 行的变更。");
        if (changes.isEmpty()) return result;
        const auto current=readBigQueryTable(db,profile,snapshot.node,cancel,false);
        if (current.node.key!=snapshot.node.key || current.node.detail!="TABLE" || !sameTableStructure(snapshot,current))
            fail("BigQuery 表身份或结构已变化，请刷新数据。");
        const auto table=bigQueryRelationName(profile,current.node);
        const auto columns=names(current,K::BigQuery);
        const auto keys=primaryKeyColumns(current);
        QVector<QVariant> bindings;
        QStringList statements{"BEGIN TRANSACTION;"};
        int inserted=0, updated=0, deleted=0;
        qint64 bytes=0;
        const auto param=[&](int field,const QVariant& value) {
            if (field<0 || field>=columns.size()) fail("BigQuery 数据字段位置无效。");
            const auto size=value.userType()==QMetaType::QByteArray ? value.toByteArray().size() : value.toString().size()*3;
            bytes+=size;
            if (bindings.size()>=10000 || size>1024*1024 || bytes>4*1024*1024)
                fail("BigQuery 变更超过单次作业的参数上限。请分批提交。");
            bindings<<value;
            return bigQueryDataValue(current.columns[field]);
        };
        const auto byKey=[&](const QVector<QVariant>& row) {
            QStringList conditions;
            for (const auto field : keys) {
                if (row.value(field).isNull()) fail("BigQuery 主键值不能为空。");
                conditions<<columns[field]+" = "+param(field,row[field]);
            }
            return conditions.join(" AND ");
        };
        for (const auto& change : changes) {
            if (cancel->load()) fail("BigQuery 编辑已停止。");
            if (change.state==DataRowState::Clean) continue;
            const bool insert=change.state==DataRowState::Inserted;
            const bool remove=change.state==DataRowState::Deleted;
            if (change.values.size()!=columns.size() || (!insert && change.original.size()!=columns.size()))
                fail("BigQuery 数据行已变化，请刷新后重试。");
            if (insert) {
                for (const auto field : keys)
                    if (!change.touched.contains(field) || change.defaulted.contains(field))
                        fail("新增 BigQuery 记录需要显式填写全部主键。");
                statements<<"ASSERT (SELECT COUNT(*) FROM "+table+" WHERE "+byKey(change.values)+
                    ") = 0 AS 'Primary key already exists';";
                QStringList values;
                for (int i=0;i<columns.size();++i)
                    values<<(change.touched.contains(i) && !change.defaulted.contains(i) ? param(i,change.values[i]) : QString("DEFAULT"));
                statements<<"INSERT INTO "+table+" ("+columns.join(", ")+") VALUES ("+values.join(", ")+");";
                ++inserted;
            } else {
                if (!remove && change.touched.isEmpty()) continue;
                statements<<"ASSERT (SELECT COUNT(*) FROM "+table+" WHERE "+byKey(change.original)+
                    ") = 1 AS 'Primary key is missing or ambiguous';";
                QStringList assignments, originals;
                if (!remove) {
                    auto touched=change.touched.values();
                    std::sort(touched.begin(),touched.end());
                    for (const auto field : touched) {
                        if (field<0 || field>=columns.size() || keys.contains(field)) fail("请保留 BigQuery 原有主键。");
                        assignments<<columns[field]+" = "+(change.defaulted.contains(field) ?
                            QString("DEFAULT") : param(field,change.values[field]));
                    }
                }
                for (int i=0;i<columns.size();++i)
                    originals<<columns[i]+" IS NOT DISTINCT FROM "+param(i,change.original[i]);
                statements<<(remove ? "DELETE FROM "+table : "UPDATE "+table+" SET "+assignments.join(", "))+
                    " WHERE "+originals.join(" AND ")+";";
                if (remove) ++deleted;
                else ++updated;
            }
            statements<<"ASSERT @@row_count = 1 AS 'Modified row count or snapshot changed';";
        }
        if (inserted+updated+deleted==0) return result;
        statements<<"COMMIT TRANSACTION;";
        const auto script=statements.join('\n');
        if (script.toUtf8().size()>900000) fail("BigQuery 变更脚本过长，请分批提交。");
        db.setQuerySchema(current.node.schema,cancel);
        if (cancel->load()) fail("BigQuery 编辑已停止。");
        const auto response=db.executeDefinition(script,{1},cancel,bindings);
        if (!response.error.isEmpty() || response.cancelled) {
            result.error=response.error.isEmpty() ? "BigQuery 编辑已停止。" : response.error;
            result.cancelled=response.cancelled;
            result.commitUnknown=response.executionUnknown;
            result.rolledBack=!result.commitUnknown;
            return result;
        }
        result.inserted=inserted;
        result.updated=updated;
        result.deleted=deleted;
    } catch (const std::exception& error) {
        result.error=QString::fromUtf8(error.what());
        result.cancelled=cancel->load();
    }
    return result;
}

DataCommitResult appendBigQueryRows(Database& db,const ConnectionProfile& profile,const TableDefinition& schema,
                                    const QVector<int>& fields,const QVector<QVector<QVariant>>& rows,
                                    const Cancellation& cancel) {
    DataCommitResult output;
    try {
        if (profile.readOnly || schema.node.detail!="TABLE" || schema.node.key.isEmpty() ||
            fields.isEmpty() || rows.isEmpty() || rows.size()>1000 || rows.size()*fields.size()>10000)
            fail("请选择 BigQuery 原生表和明确的字段。每次最多导入 1000 行或 10000 个值。");
        const auto live=readBigQueryTable(db,profile,schema.node,cancel,false);
        if (live.node.key!=schema.node.key || live.node.detail!="TABLE" || !sameTableStructure(schema,live))
            fail("BigQuery 表身份或结构已变化，请刷新后重试。");
        QStringList columns, markers, values;
        QSet<int> seen;
        for (const auto field : fields) {
            if (field<0 || field>=schema.columns.size() || seen.contains(field))
                fail("BigQuery 写入字段无效或重复。");
            seen.insert(field);
            columns<<bigQueryIdentifier(schema.columns[field].name);
            markers<<bigQueryDataValue(schema.columns[field]);
        }
        QVector<QVariant> bindings;
        const auto tuple="("+markers.join(", ")+")";
        qint64 bytes=0;
        for (const auto& row : rows) {
            if (cancel->load()) fail("BigQuery 导入已停止。");
            if (row.size()!=fields.size()) fail("BigQuery 数据行字段数量不一致。");
            for (const auto& value : row) {
                const auto size=value.userType()==QMetaType::QByteArray ? value.toByteArray().size() : value.toString().size()*3;
                bytes+=size;
                if (size>1024*1024 || bytes>4*1024*1024) fail("BigQuery 导入数据超出单作业上限，请分批提交。");
                bindings<<value;
            }
            values<<tuple;
        }
        const auto script="BEGIN TRANSACTION;\nINSERT INTO "+bigQueryRelationName(profile,schema.node)+" ("+
            columns.join(", ")+") VALUES "+values.join(", ")+";\nASSERT @@row_count = "+QString::number(rows.size())+
            " AS 'Unexpected imported row count';\nCOMMIT TRANSACTION;";
        if (script.toUtf8().size()>900000) fail("BigQuery 导入脚本过长，请分批提交。");
        db.setQuerySchema(schema.node.schema,cancel);
        const auto response=db.executeDefinition(script,{1},cancel,bindings);
        output.cancelled=response.cancelled;
        output.error=response.error;
        output.commitUnknown=response.executionUnknown;
        output.rolledBack=!response.error.isEmpty() && !output.commitUnknown;
        if (response.error.isEmpty() && !response.cancelled) output.inserted=int(rows.size());
    } catch (const std::exception& error) {
        output.error=QString::fromUtf8(error.what());
        output.cancelled=cancel->load();
    }
    return output;
}

QString accessDataPageSql(const TableDefinition& table,const DataPageRequest& request,QVector<QVariant>& bindings) {
    if (table.columns.isEmpty() || request.pageSize<1 || request.pageSize>1000 ||
        request.offset<0 || request.offset>1000000000 || request.filters.size()>maxDataFilterTerms)
        fail("Access 数据页范围或字段无效。");
    const auto columns=names(table,K::Access);
    QStringList predicates, order;
    const auto apply=[&](int field,DataFilter operation,const QVariant& value) {
        if (field<0 || field>=columns.size()) fail("Access 筛选字段无效。");
        if (!accessWritableColumn(table.columns[field]) && operation!=DataFilter::IsNull && operation!=DataFilter::IsNotNull)
            fail("此 Access 字段不支持条件比较。");
        return filterPredicate(columns[field],table.columns[field],operation,value,bindings,K::Access);
    };
    if (!request.filterExpression.isEmpty()) predicates<<dataWhereExpression(K::Access,request.filterExpression);
    else if (!request.filters.isEmpty()) {
        for (const auto& filter : request.filters)
            predicates<<apply(dataColumn(table,filter.column),filter.operation,filter.value);
    } else if (request.filter!=DataFilter::None) {
        predicates<<apply(request.filterColumn,request.filter,request.filterValue);
    }
    for (const auto& [index,descending] : resolveOrder(table,request,primaryKeyColumns(table))) {
        const auto& column=table.columns[index];
        const auto type=column.type.toUpper();
        if (!accessWritableColumn(column) || type.contains("BLOB") || type.contains("OLE") || type.contains("MEMO") || type.contains("CLOB"))
            fail("请选择 Access 可排序的标量字段。");
        order<<columns[index]+(descending ? " DESC" : " ASC");
    }
    QString sql="SELECT "+columns.join(", ")+" FROM "+accessTableName(table.node);
    if (!predicates.isEmpty()) sql+=" WHERE ("+predicates.join(request.matchAny ? " OR " : " AND ")+")";
    if (!order.isEmpty()) sql+=" ORDER BY "+order.join(", ");
    return sql+QString(" OFFSET %1 ROWS FETCH NEXT %2 ROWS ONLY").arg(request.offset).arg(request.pageSize+1);
}

DataCommitResult writeAccessRows(Database& db,const TableDefinition& snapshot,const QVector<DataRowChange>& changes,
                                 const Cancellation& cancel) {
    DataCommitResult result;
    bool active=false, committing=false;
    try {
        if (!accessLocalTable(snapshot.node) || changes.size()>1000 || primaryKeyColumns(snapshot).isEmpty() ||
            !std::all_of(snapshot.columns.cbegin(),snapshot.columns.cend(),accessWritableColumn))
            fail("Access 数据编辑需要当前文件的普通表、主键和可写字段。");
        if (changes.isEmpty()) return result;
        driverEditTransaction(db,TransactionAction::Begin,cancel);
        active=true;
        const auto current=readAccessTable(db,snapshot.node,cancel,false);
        if (current.columns!=snapshot.columns || !accessLocalTable(current.node))
            fail("Access 文件或表结构已变化，请刷新数据后重试。");
        const auto table=accessTableName(current.node);
        const auto columns=names(current,K::Access);
        const auto keys=primaryKeyColumns(current);
        qsizetype batchBytes=0;
        for (const auto& change : changes) {
            if (cancel->load()) fail("操作已停止。");
            if (change.state==DataRowState::Clean) continue;
            const auto insert=change.state==DataRowState::Inserted;
            const auto remove=change.state==DataRowState::Deleted;
            if (change.values.size()!=columns.size() || (!insert && change.original.size()!=columns.size()))
                fail("Access 数据行的字段不完整。");
            for (const auto& value : change.values) {
                const auto size=value.userType()==QMetaType::QByteArray ? value.toByteArray().size() : value.toString().size()*2;
                batchBytes+=size;
                if (size>1024*1024 || batchBytes>32*1024*1024) fail("Access 编辑内容超过提交上限。");
            }
            QVector<QVariant> bindings;
            auto touched=change.touched.values();
            std::sort(touched.begin(),touched.end());
            QStringList fields, values, assignments;
            for (const auto index : touched) {
                if (index<0 || index>=columns.size() || current.columns[index].autoIncrement ||
                    !current.columns[index].protectedReason.isEmpty() || (!insert && keys.contains(index)))
                    fail("请保留已有主键及生成字段。");
                if (remove) continue;
                if (!insert && change.defaulted.contains(index)) {
                    const auto nativeDefault=current.columns[index].defaultExpression.trimmed();
                    if (nativeDefault.isEmpty()) fail("当前字段没有可使用的默认值。");
                    assignments<<columns[index]+" = DEFAULT";
                    continue;
                }
                if (insert && change.defaulted.contains(index)) continue;
                fields<<columns[index];
                const auto parameter=bindColumn(bindings,change.values[index],K::Access,current.columns[index]);
                values<<parameter;
                assignments<<columns[index]+" = "+parameter;
            }
            QString statement;
            if (insert) {
                statement="INSERT INTO "+table+
                    (fields.isEmpty() ? QString(" DEFAULT VALUES") :
                        " ("+fields.join(", ")+") VALUES ("+values.join(", ")+")");
            } else {
                QVector<QVariant> inputs;
                const auto condition=keyWhere(current,change.original,inputs,K::Access);
                const auto found=check(db,"SELECT "+columns.join(", ")+" FROM "+table+" WHERE "+condition,inputs,cancel,{2});
                if (found.truncated || found.cellTruncated || found.rows.size()!=1 ||
                    found.rows.front().size()!=change.original.size() ||
                    !std::equal(found.rows.front().cbegin(),found.rows.front().cend(),change.original.cbegin(),equalValue))
                    fail("Access 记录已变化或无法唯一定位，请刷新后重试。");
                if (!remove && assignments.isEmpty()) continue;
                statement=(remove ? "DELETE FROM "+table : "UPDATE "+table+" SET "+assignments.join(", "))+" WHERE "+condition;
                bindings<<inputs;
            }
            if (check(db,statement,bindings,cancel).affectedRows!=1)
                fail("Access 写入影响行数异常，已停止提交。");
            if (insert) ++result.inserted;
            else if (remove) ++result.deleted;
            else ++result.updated;
        }
        if (cancel->load()) fail("操作已停止。");
        committing=true;
        driverEditTransaction(db,TransactionAction::Commit,cancel);
        return result;
    } catch (const std::exception& error) {
        result.error=QString::fromUtf8(error.what());
        result.cancelled=cancel->load();
        result.inserted=result.updated=result.deleted=0;
        if (active) {
            if (committing && (!db.healthy() || result.cancelled)) result.commitUnknown=true;
            else try {
                driverEditTransaction(db,TransactionAction::Rollback,cancellation());
                result.rolledBack=true;
            } catch (const std::exception&) {}
        }
        return result;
    }
}

QString manticoreDataPageSql(const TableDefinition& schema,const DataPageRequest& request) {
    QStringList selected, predicates, sortItems, filters;
    for (const auto& column : schema.columns) selected<<manticoreName(column.name,true);
    if (selected.isEmpty() || request.pageSize<1 || request.pageSize>1000 || request.offset<0 ||
        request.offset>1000000-request.pageSize-1 || request.filters.size()>maxDataFilterTerms)
        fail("Manticore 分页范围或字段无效。");
    const auto table=manticoreTableName(schema.node);
    const auto keys=primaryKeyColumns(schema);
    auto filter=[&](const TableColumn& column, DataFilter operation,const QVariant& value) {
        const auto name=manticoreName(column.name,true);
        if (operation==DataFilter::IsNull) return name+" IS NULL";
        if (operation==DataFilter::IsNotNull) return name+" IS NOT NULL";
        if (column.type=="TEXT") {
            if (operation!=DataFilter::Contains || column.attributes=="stored")
                fail("全文字段请使用包含词语筛选，或在 WHERE 中使用原生 MATCH。");
            auto literal=value.toString();
            auto query=QString("@(%1) \"").arg(column.name);
            const QString special="!\"$'()-/<@\\^|~*=";
            for (const auto character : literal) {
                if (special.contains(character)) query+='\\';
                query+=character;
            }
            return "MATCH("+manticoreText(query+'"')+")";
        }
        if (operation==DataFilter::Contains || operation==DataFilter::StartsWith) {
            if (column.type!="STRING") fail("此筛选需要 Manticore 字符串属性。");
            auto alias=QString("quesail_regex_%1").arg(selected.size());
            while (std::any_of(schema.columns.cbegin(),schema.columns.cend(),[&](const auto& field){return field.name==alias;}))
                alias+='_';
            QString escaped=operation==DataFilter::StartsWith ? "^" : "";
            for (const auto character : value.toString()) {
                if (QStringLiteral("\\.^$|()[]{}*+?").contains(character)) escaped+='\\';
                escaped+=character;
            }
            selected<<"REGEX("+name+", "+manticoreText(escaped)+") AS "+manticoreName(alias,true);
            return manticoreName(alias,true)+" = 1";
        }
        static const QMap<DataFilter,QString> operators{{DataFilter::Equal," = "},{DataFilter::NotEqual," <> "},
            {DataFilter::Less," < "},{DataFilter::Greater," > "},{DataFilter::AtMost," <= "},{DataFilter::AtLeast," >= "}};
        if (!operators.contains(operation)) fail("请选择 Manticore 筛选运算符。");
        return name+operators.value(operation)+manticoreValue(value,column,true);
    };
    if (!request.filterExpression.isEmpty()) predicates<<"("+dataWhereExpression(K::ManticoreSearch,request.filterExpression)+")";
    else if (!request.filters.isEmpty()) {
        for (const auto& term : request.filters) filters<<filter(schema.columns[dataColumn(schema,term.column)],term.operation,term.value);
        predicates<<"("+filters.join(request.matchAny ? " OR " : " AND ")+")";
    } else if (request.filter!=DataFilter::None) {
        if (request.filterColumn<0 || request.filterColumn>=schema.columns.size()) fail("筛选字段无效。");
        predicates<<filter(schema.columns[request.filterColumn],request.filter,request.filterValue);
    }
    for (const auto& [index,descending] : resolveOrder(schema,request,keys)) {
        const auto& column=schema.columns[index];
        if (QStringList{"TEXT","JSON","MULTI","MULTI64","FLOAT_VECTOR"}.contains(column.type))
            fail("请选择可排序的 Manticore 标量属性。");
        sortItems<<manticoreName(column.name,true)+(descending ? " DESC" : " ASC");
    }
    auto sql="SELECT "+selected.join(", ")+" FROM "+table;
    if (!predicates.isEmpty()) sql+=" WHERE "+predicates.join(" AND ");
    if (!sortItems.isEmpty()) sql+=" ORDER BY "+sortItems.join(", ");
    return sql+QString(" LIMIT %1,%2 OPTION max_matches=%3").arg(request.offset).arg(request.pageSize+1)
        .arg(qMax<qint64>(1000,request.offset+request.pageSize+1));
}

DataCommitResult writeManticoreRows(Database& db,const TableDefinition& schema,const QVector<DataRowChange>& changes,
                                   const Cancellation& cancel) {
    DataCommitResult result;
    bool transaction=false, committing=false;
    try {
        if (!manticoreLocalRt(schema.node) || schema.rawSql.isEmpty() || changes.size()>1000 ||
            std::any_of(schema.columns.cbegin(),schema.columns.cend(),[](const auto& field){return !manticoreWritableColumn(field);}))
            fail("Manticore 写入需要本地实时表的完整存储字段和建表定义。");
        if (changes.isEmpty()) return result;
        const auto current=readManticoreTable(db,schema.node,cancel,false);
        if (!manticoreLocalRt(current.node) || !sameTableStructure(current,schema)) fail("Manticore 表结构已变化，请刷新数据页。");
        const auto id=dataColumn(schema,"id");
        const auto& idField=schema.columns[id];
        const auto target=manticoreTableName(schema.node);
        const auto columns=names(schema,K::ManticoreSearch);
        QStringList statements;
        QSet<QString> touchedIds;
        for (const auto& change : changes) {
            if (cancel->load()) fail("操作已停止");
            if (change.state==DataRowState::Clean) continue;
            const bool insert=change.state==DataRowState::Inserted;
            const bool erase=change.state==DataRowState::Deleted;
            if (change.values.size()!=schema.columns.size() || (!insert && change.original.size()!=schema.columns.size()))
                fail("Manticore 缓存行字段数已变化。");
            const auto idValue=insert ? change.values[id] : change.original[id];
            const bool explicitId=!insert || (change.touched.contains(id) && !change.defaulted.contains(id));
            QString condition;
            if (explicitId) {
                const auto key=manticoreValue(idValue,idField,true);
                if (touchedIds.contains(key)) fail("同一个文档 ID 在此次更改中出现多次。");
                touchedIds.insert(key);
                condition=" WHERE `id` = "+key;
                const auto found=check(db,"SELECT "+columns.join(", ")+" FROM "+target+condition+" LIMIT 2",{},cancel,{2});
                if (found.truncated || found.cellTruncated || (insert && !found.rows.isEmpty()) ||
                    (!insert && (found.rows.size()!=1 || found.rows.front().size()!=change.original.size() ||
                        !std::equal(found.rows.front().cbegin(),found.rows.front().cend(),change.original.cbegin(),equalValue))))
                    fail("Manticore 文档已变化或 ID 已存在，请刷新数据后重试。");
            }
            if (erase) {
                statements<<"DELETE FROM "+target+condition;
                ++result.deleted;
                continue;
            }
            if (!insert && (change.defaulted.contains(id) || !equalValue(idValue,change.values[id])))
                fail("Manticore 已有文档的 ID 不能修改。");
            QStringList fields, values;
            for (int i=0;i<schema.columns.size();++i) {
                if (change.defaulted.contains(i) || (insert && !change.touched.contains(i))) continue;
                if (!insert && schema.columns[i].type=="JSON" && !change.touched.contains(i) && isNull(change.values[i]))
                    continue;
                fields<<columns[i];
                values<<manticoreValue(change.values[i],schema.columns[i]);
            }
            if (fields.isEmpty()) fail("请至少填写一个文档字段。");
            const auto verb=insert ? QString("INSERT") : QString("REPLACE");
            statements<<verb+" INTO "+target+" ("+fields.join(", ")+") VALUES ("+values.join(", ")+")";
            if (insert) ++result.inserted;
            else ++result.updated;
        }
        if (statements.isEmpty()) return result;
        check(db,"BEGIN",{},cancel);
        transaction=true;
        for (const auto& statement : statements) check(db,statement,{},cancel);
        if (cancel->load()) fail("操作已停止");
        committing=true;
        check(db,"COMMIT",{},cancel);
        return result;
    } catch (const std::exception& error) {
        result.error=QString::fromUtf8(error.what());
        result.cancelled=cancel->load();
        result.inserted=result.updated=result.deleted=0;
        if (transaction) {
            if (committing && (!db.healthy() || result.cancelled)) result.commitUnknown=true;
            else try { check(db,"ROLLBACK",{},cancellation()); result.rolledBack=true; } catch (...) {}
        }
        return result;
    }
}
std::optional<EditableQuerySnapshot> trinoEditableQuerySnapshot(Database& db,
    const ConnectionProfile& profile,const CatalogNode& node,const QString& filter,
    const QueryResult& snapshot,const Cancellation& cancel) {
    if (snapshot.rows.size()>100 || snapshot.truncated || snapshot.cellTruncated ||
        snapshot.cancelled || !snapshot.error.isEmpty()) return {};
    auto table=readAnalyticalDataTable(db,profile,node,cancel);
    const bool presto=profile.driver==K::PrestoSql;
    const auto version=presto ? prestoSqlWriteDefinition(db,profile,table,cancel) :
        trinoIcebergWriteVersion(db,profile,table,cancel);
    if (version.isEmpty()) return {};
    QStringList expected;
    for (const auto& field : table.columns) expected << field.name;
    if (snapshot.columns!=expected) return {};
    if (presto && !prestoAcidTable(version)) {
        table.node.tableProperties["prestoDataDdl"]=version;
        return EditableQuerySnapshot{std::move(table),{}};
    }
    const auto projection=names(table,profile.driver);
    const auto condition=filter.isEmpty()?QString{}:" WHERE ("+dataWhereExpression(profile.driver,filter)+")";
    const auto rows=check(db,"SELECT "+projection.join(", ")+", \"$path\" FROM "+
        tableQualifiedName(profile,table.node)+condition+" LIMIT "+QString::number(snapshot.rows.size()+1),
        {},cancel,{int(snapshot.rows.size()+1),8*1024*1024,65536});
    if (rows.rows.size()!=snapshot.rows.size() || rows.truncated || rows.cellTruncated ||
        rows.columns.size()!=expected.size()+1) return {};
    QVector<QString> paths;
    for (const auto& original : snapshot.rows) {
        QString path;
        for (auto row : rows.rows) {
            const auto candidate=row.takeLast().toString();
            if (row!=original) continue;
            if (!path.isEmpty() || candidate.isEmpty()) return {};
            path=candidate;
        }
        if (path.isEmpty()) return {};
        paths << std::move(path);
    }
    if (presto) {
        table.node.tableProperties["prestoDataDdl"]=version;
        table.node.tableProperties["prestoAcidDelete"]=true;
    } else table.node.tableProperties["trinoIcebergVersion"]=version;
    return EditableQuerySnapshot{std::move(table),std::move(paths)};
}

bool supportsDataBrowsing(DatabaseKind kind) {
    if (isGenericJdbc(kind) || isStreamingSql(kind)) return true;
    return supportsDataEditing(kind) || kind==K::Dremio || kind==K::CnosDb || kind==K::IoTDb || kind==K::Tdengine || kind==K::QuestDb || hasAnalyticalJdbcWorkbench(kind) || hasOlapWorkbench(kind) || kind==K::Databend || kind==K::Kylin || kind==K::Hive || kind == K::ClickHouse || isTrinoFamily(kind) || isCqlFamily(kind);
}
QString bindDataColumn(QVector<QVariant>& bindings, const QVariant& value, DatabaseKind driver, const TableColumn& column) {
    return bindColumn(bindings, value, driver, column);
}
TableDefinition readCqlDataSchema(Database& database, const ConnectionProfile& profile, const CatalogNode& node,
                                  const Cancellation& cancel) {
    if (!isCqlFamily(profile.driver)) fail("此连接没有 CQL 表目录。");
    const auto identity = cqlDataIdentity(database, node, cancel);
    return readCqlDataTable(database, profile, node, identity, cancel);
}
DataCommitResult appendCqlRows(Database& database, const ConnectionProfile& profile, const TableDefinition& schema,
                               const QVector<DataRowChange>& rows, const Cancellation& cancel) {
    DataCommitResult result;
    bool submitted=false;
    try {
        if (!isCqlFamily(profile.driver) || !canInsertCqlRow(profile,schema))
            fail("请选择具有完整主键的 CQL 普通表。");
        const auto relation=cqlDataRelationName(schema.node,profile.driver);
        const auto partitionFields=schema.node.tableProperties.value("cqlPartitionFields").toStringList();
        struct Insert {
            QString statement;
            QStringList partition;
        };
        QVector<Insert> inserts;
        inserts.reserve(rows.size());
        QSet<QStringList> keys;
        for (const auto& row:rows) {
            if (cancel->load()) fail("操作已停止。");
            if (row.values.size()!=schema.columns.size()) fail("CQL 导入行字段数量不一致。");
            QStringList columns, values, partition, primaryKey;
            for (int index=0; index<schema.columns.size(); ++index) {
                const auto& column=schema.columns[index];
                const bool present=row.touched.contains(index) && !isNull(row.values[index]);
                if (column.primaryKey && !present) fail(quesail::trText(QStringLiteral("CQL 导入需要完整主键，缺少 %1。")).arg(column.name));
                if (!present) continue;
                if (!column.protectedReason.isEmpty() || !cqlDataScalar(column.type))
                    fail(quesail::trText(QStringLiteral("字段 %1 需要使用原生 CQL 导入。")).arg(column.name));
                const auto value=cqlValueSql(cqlDataValue(row.values[index],column),column.type);
                columns << quoteIdentifier(column.name,profile.driver);
                values << value;
                if (column.primaryKey) primaryKey << value;
                if (partitionFields.contains(column.name)) partition << value;
            }
            if (partition.size()!=partitionFields.size() || partition.isEmpty() || keys.contains(primaryKey))
                fail("CQL 导入文件包含不完整分区键或重复主键。");
            keys.insert(primaryKey);
            const auto statement="INSERT INTO "+relation+" ("+columns.join(", ")+
                ") VALUES ("+values.join(", ")+") IF NOT EXISTS";
            if (statement.toUtf8().size()>1024*1024) fail("单条 CQL 导入记录超过 1 MiB。");
            inserts << Insert{statement,partition};
        }
        if (inserts.isEmpty()) fail("CSV 中没有可导入的记录。");
        const auto current=readCqlDataSchema(database,profile,schema.node,cancel);
        if (current.columns!=schema.columns ||
            current.node.tableProperties.value("cqlPartitionFields")!=schema.node.tableProperties.value("cqlPartitionFields"))
            fail("CQL 表已变化，请重新读取。");
        for (qsizetype first=0; first<inserts.size();) {
            if (cancel->load()) fail("操作已停止。");
            cqlDataIdentity(database,schema.node,cancel);
            QStringList statements{inserts[first].statement};
            auto frameBytes=inserts[first].statement.toUtf8().size();
            auto end=first+1;
            while (end<inserts.size() && end-first<maxCqlDeleteRows && inserts[end].partition==inserts[first].partition) {
                const auto nextBytes=inserts[end].statement.toUtf8().size()+2;
                if (frameBytes+nextBytes>64*1024) break;
                statements << inserts[end].statement;
                frameBytes+=nextBytes;
                ++end;
            }
            const auto statement=statements.size()==1 ? statements.front() :
                "BEGIN BATCH "+statements.join("; ")+"; APPLY BATCH";
            executeCqlDataChange(database,statement,{},cancel,
                "目标分区中已有相同主键，当前批次未写入。",submitted,int(statements.size()));
            result.inserted+=int(end-first);
            first=end;
        }
    } catch (const std::exception& error) {
        result.cancelled=cancel->load();
        result.error=QString::fromUtf8(error.what());
        result.commitUnknown=submitted;
    }
    return result;
}
bool cqlDataFilterColumn(const TableDefinition& schema, const QString& name) {
    const auto field = std::find_if(schema.columns.cbegin(), schema.columns.cend(), [&](const auto& column) {
        return column.name == name;
    });
    return field != schema.columns.cend() && field->primaryKey > 0 && cqlDataScalar(field->type);
}
bool canModifyCqlDataRow(const TableDefinition& schema, const QVector<QVariant>& values) {
    if (values.size() != schema.columns.size()) return false;
    const auto keys = primaryKeyColumns(schema);
    if (keys.isEmpty() || std::any_of(keys.cbegin(), keys.cend(),
        [&](int index) { return isNull(values[index]); })) return false;
    if (schema.node.tableProperties.value("cqlBatchExistenceCheck").toBool()) return true;
    const auto staticColumns = schema.node.tableProperties.value("cqlStaticColumns").toStringList();
    bool hasRegularColumns = false;
    for (int i = 0; i < schema.columns.size(); ++i) {
        const auto& column = schema.columns[i];
        if (column.primaryKey || staticColumns.contains(column.name)) continue;
        if (!isNull(values[i])) return true;
        hasRegularColumns = true;
    }
    return !hasRegularColumns;
}
bool cqlDataRowsSharePartition(const TableDefinition& schema, const QVector<QVector<QVariant>>& rows) {
    if (rows.isEmpty()) return false;
    const auto partition = schema.node.tableProperties.value("cqlPartitionFields").toStringList();
    if (partition.isEmpty()) return false;
    const auto keys = primaryKeyColumns(schema);
    QVector<int> partitionIndexes;
    for (const auto index : keys)
        if (partition.contains(schema.columns[index].name)) partitionIndexes << index;
    if (partitionIndexes.size() != partition.size()) return false;
    QVector<QVector<QVariant>> identities;
    for (const auto& row : rows) {
        if (!canModifyCqlDataRow(schema, row)) return false;
        for (const auto index : partitionIndexes)
            if (row[index] != rows.front()[index]) return false;
        QVector<QVariant> key;
        for (const auto index : keys) key << row[index];
        if (identities.contains(key)) return false;
        identities << std::move(key);
    }
    return true;
}
bool cqlDataSortColumn(const TableDefinition& schema, const QString& name) {
    return schema.node.tableProperties.value("cqlClusteringFields").toStringList().contains(name);
}
QVector<int> primaryKeyColumns(const TableDefinition& d){QVector<int> out;for(int i=0;i<d.columns.size();++i)if(d.columns[i].primaryKey)out<<i;std::stable_sort(out.begin(),out.end(),[&](int a,int b){return d.columns[a].primaryKey<d.columns[b].primaryKey;});return out;}
QVector<int> dataPageCursorColumns(const TableDefinition& schema, const DataPageRequest& request) {
    const auto keys = primaryKeyColumns(schema);
    if (keys.isEmpty())
        return {};
    QVector<int> columns;
    try {
        for (const auto& ordering : resolveOrder(schema, request, keys))
            columns << ordering.column;
    } catch (const std::runtime_error&) {
        columns.clear();
    }
    return columns;
}

struct DataPageReader::Cache {
    struct Continuation {
        QString profileId, database;
        QByteArray fingerprint, pagingState;
    };
    ConnectionProfile profile;
    std::unique_ptr<Database> database;
    TableDefinition schema;
    CatalogNode requestedNode;
    QString editRestriction;
    QElapsedTimer lastRead, schemaAge;
    QHash<QByteArray, Continuation> cqlContinuations;
    QList<QByteArray> cqlCursorOrder;

    QByteArray rememberCqlCursor(const ConnectionProfile& target, QByteArray fingerprint, QByteArray pagingState) {
        if (pagingState.isEmpty()) return {};
        for (auto it = cqlContinuations.cbegin(); it != cqlContinuations.cend(); ++it) {
            if (it->fingerprint == fingerprint && it->pagingState == pagingState)
                return it.key();
        }
        constexpr int retainedPages = 256;
        if (cqlCursorOrder.size() >= retainedPages)
            cqlContinuations.remove(cqlCursorOrder.takeFirst());
        const auto token = QUuid::createUuid().toRfc4122();
        cqlCursorOrder << token;
        cqlContinuations.insert(token, {target.id, target.database, std::move(fingerprint), std::move(pagingState)});
        return token;
    }

    void expireCqlCursors(const QString& profileId, const QString& database) {
        for (auto it = cqlContinuations.begin(); it != cqlContinuations.end();) {
            if (it->profileId != profileId || (!database.isEmpty() && database != it->database)) {
                ++it;
                continue;
            }
            cqlCursorOrder.removeOne(it.key());
            it = cqlContinuations.erase(it);
        }
    }
};

DataPageReader::DataPageReader() : cache_(std::make_unique<Cache>()) {}
DataPageReader::~DataPageReader() = default;

void DataPageReader::invalidate(const QString &profileId, const QString &database, bool disconnect) {
    cache_->expireCqlCursors(profileId, database);
    if (cache_->profile.id != profileId ||
        (!database.isEmpty() && database != cache_->profile.database &&
         database != cache_->requestedNode.database && database != cache_->schema.node.database))
        return;
    cache_->schemaAge.invalidate();
    if (disconnect)
        cache_->database.reset();
}

DataPageResult readDataPage(const ConnectionProfile &profile, const DataPageRequest &request,
                            const Cancellation &cancel) {
    return DataPageReader().read(profile, request, cancel);
}

DataPageResult DataPageReader::read(const ConnectionProfile& p,const DataPageRequest& request,const Cancellation& cancel) {
    DataPageResult out;out.request=request;
    try {
        if(!supportsDataBrowsing(p.driver))fail("此引擎暂使用查询预览");
        if(request.node.kind!="table" && request.node.kind!="view" && request.node.kind!="materializedView" &&
            !(p.driver==K::Materialize && request.node.kind=="streamSource") &&
            !(p.driver==K::IoTDb && request.node.kind=="iotdbDevice") &&
            !(p.driver==K::CnosDb && request.node.kind=="cnosStream"))
            fail("请选择表或视图");
        if(request.pageSize<1 || request.pageSize>1000 || request.offset<0 || request.offset>1000000000)fail("分页范围无效");
        if (cancel->load()) { out.cancelled = true; return out; }
        auto &cached = *cache_;
        const bool reusable = !usesInformixObjectCatalog(p.driver) && !isInterSystems(p.driver) && !p.http.enabled && p.advanced.maxSessions == 0 &&
            p.advanced.initialSql.trimmed().isEmpty();
        if (!reusable || !cached.database || !(cached.profile == p) ||
            cached.lastRead.hasExpired(60000) || !cached.database->healthy()) {
            cached.database.reset();
            cached.schemaAge.invalidate();
            auto target=usesInformixObjectCatalog(p.driver) ? informixObjectProfile(p,request.node) : p;
            if (isStreamingSql(p.driver) || isInterSystems(p.driver)) target=scopeDatabase(p,request.node);
            if (isInterSystems(p.driver)) target.advanced.initialSql.clear();
            if (p.driver==K::Access) {
                target.readOnly=true;
                target.advanced.initialSql.clear();
            }
            cached.database = connectDatabase(target);
            cached.profile = p;
        }
        auto *db = cached.database.get();
        const auto cleanup = qScopeGuard([&] {
            cached.lastRead.start();
            if (!reusable || cancel->load() || !db->healthy())
                cached.database.reset();
        });
        const auto k = p.driver;
        const bool analytical = k == K::ClickHouse || isTrinoFamily(k) || k==K::Databend || hasOlapWorkbench(k);
        const auto &node = request.node;
        const auto &old = cached.requestedNode;
        const auto cqlIdentity = isCqlFamily(k) ? cqlDataIdentity(*db, node, cancel) : QString{};
        if (request.refreshSchema || !cached.schemaAge.isValid() || cached.schemaAge.hasExpired(30000) ||
            old.database != node.database || old.schema != node.schema || old.object != node.object ||
            old.kind != node.kind || (!cqlIdentity.isEmpty() && cqlIdentity != cached.schema.node.key)) {
            cached.schemaAge.invalidate();
            auto source=node;
            if (k==K::ManticoreSearch && source.kind=="materializedView") {
                source.kind="table";
                source.object=source.name=manticoreMaterializedTarget(*db,node,cancel);
            }
            auto definition = isCqlFamily(k) ? readCqlDataTable(*db, p, node, cqlIdentity, cancel)
                : isTrinoFamily(k) ? readAnalyticalDataTable(*db, p, node, cancel)
                : readTableDefinition(*db, p, source, cancel, false);
            if (k == K::DuckDb && !node.database.isEmpty() &&
                node.database != p.database && node.database != definition.node.database)
                fail("该表不在当前 DuckDB Catalog 中");
            QString restriction;
            if (usesTranswarpWarehouse(k) && node.kind=="table" &&
                (transwarpTransactionType(k,definition).isEmpty() || definition.node.key.isEmpty()))
                restriction="数据编辑需要有稳定目录身份的托管事务表。";
            if (k==K::Impala && node.kind=="table" && !impalaWritableTable(definition))
                restriction="Impala 数据页编辑需要支持行位置与原子 MERGE 的 Iceberg V2 表。";
            if (usesSparkObjectDialect(k) && node.kind=="table" && !sparkWritableTable(definition))
                restriction="Spark 表数据编辑需要启用行跟踪的 Delta 表。";
            if (k==K::Hive && node.kind=="table" && !hiveWritableTable(definition))
                restriction="Hive 编辑适用于未分区的托管 ORC 完整 ACID 表。";
            if (isMySqlFamily(k) && node.kind == "table") {
                restriction = mysqlEditRestriction(*db, p, definition.node, cancel);
                if (k == K::Dolt && restriction.isEmpty()) {
                    const auto branch = doltWorkingBranch(*db,definition.node.database,cancel);
                    definition.node.tableProperties["doltWorkingBranch"] = branch;
                    if (branch.isEmpty()) restriction = "请切换到可写分支以编辑 Dolt 表";
                }
            } else if (k == K::SQLServer && node.kind == "table") {
                restriction = sqlServerEditRestriction(*db, tableQualifiedName(p, node), cancel);
            } else if (usesDriverEditTransaction(k) && node.kind == "table") {
                restriction = driverEditRestriction(*db, k, definition.node, cancel);
                if (isH2Family(k) && restriction.isEmpty())
                    definition.node.tableProperties["h2Transactional"]=true;
                if (k==K::HsqlDb && restriction.isEmpty())
                    definition.node.tableProperties["hsqlTransactional"]=true;
                if (k==K::Derby && restriction.isEmpty())
                    definition.node.tableProperties["derbyTransactional"]=true;
                if (k==K::Ignite3 && restriction.isEmpty()) {
                    definition.node.tableProperties["ignite3Transactional"]=true;
                    if (!std::all_of(definition.columns.cbegin(),definition.columns.cend(),ignite3WritableColumn) ||
                        primaryKeyColumns(definition).isEmpty())
                        restriction="Ignite 3 编辑需要支持的标量字段和完整主键。";
                }
                if (k==K::Ignite2 && restriction.isEmpty()) {
                    definition.node.tableProperties["ignite2Transactional"]=true;
                    if (!std::all_of(definition.columns.cbegin(),definition.columns.cend(),ignite2ScalarColumn) ||
                        primaryKeyColumns(definition).isEmpty())
                        restriction="Ignite 2 事务编辑需要完整主键和支持的标量字段。";
                }
                if ((k==K::Snowflake || k==K::DatabricksSql) && restriction.isEmpty())
                    definition.node.tableProperties["queryEditIdentity"]=definition.node.key;
                if ((k==K::Db2 || hasGaussDatabaseNode(k) || usesPostgresDatabaseCatalogJdbc(k) || k==K::HighGo || usesGaussWireCatalog(k) || usesPostgresCoordinator(k)) && restriction.isEmpty()) {
                    const auto identity = queryEditTableIdentity(*db,definition.node,cancel,k);
                    if (identity.isEmpty()) restriction = "无法确认当前表的目录身份";
                    else definition.node.tableProperties["queryEditIdentity"] = identity;
                }
            }
            if (usesInformixObjectCatalog(k) && node.kind=="table" &&
                !std::all_of(definition.columns.cbegin(),definition.columns.cend(),informixScalarColumn))
                restriction="Informix 数据编辑需要 JDBC 可无损读写的标量字段。";
            if ((usesVerifiedJdbcBaseTables(k) || k==K::HsqlDb || k==K::Derby) && node.kind=="table" &&
                (!std::all_of(definition.columns.cbegin(),definition.columns.cend(),jdbcEditableScalarColumn) ||
                 primaryKeyColumns(definition).isEmpty()))
                restriction="数据编辑需要可无损读写的标量字段和完整主键。";
            if (k==K::Phoenix && node.kind=="table" &&
                !std::all_of(definition.columns.cbegin(),definition.columns.cend(),phoenixScalarColumn))
                restriction="Phoenix 数据编辑需要完整的标量字段快照。";
            if (k==K::GBase8a && !std::all_of(definition.columns.cbegin(),definition.columns.cend(),gbaseScalarColumn))
                restriction="GBase 8a 数据编辑需要完整的标量字段快照。";
            if (k==K::Exasol && !std::all_of(definition.columns.cbegin(),definition.columns.cend(),exasolScalarColumn))
                restriction="Exasol 数据编辑需要完整的标量字段快照。";
            if (k==K::Teradata && std::any_of(definition.columns.cbegin(),definition.columns.cend(),
                                               [](const auto& column){return !teradataScalarColumn(column);}))
                restriction="Teradata 数据编辑需要完整的标量字段快照。";
            if (k==K::Vertica && std::any_of(definition.columns.cbegin(),definition.columns.cend(),
                                              [](const auto& column){return !verticaScalarColumn(column);}))
                restriction="Vertica 数据编辑需要完整的标量字段快照。";
            if (k==K::SapHana && std::any_of(definition.columns.cbegin(),definition.columns.cend(),
                                            [](const auto& column){return !hanaScalarColumn(column);}))
                restriction="SAP HANA 数据编辑需要完整的标量字段快照。";
            if (isSpanner(k) && std::any_of(definition.columns.cbegin(),definition.columns.cend(),
                                            [k](const auto& column){return k==K::SpannerPostgres ?
                                                !spannerPostgresScalarColumn(column) : !spannerScalarColumn(column);}))
                restriction="Spanner 编辑需要完整的标量字段快照。";
            cached.schema = std::move(definition);
            cached.requestedNode = node;
            cached.editRestriction = std::move(restriction);
            cached.schemaAge.start();
        }
        out.request.refreshSchema = false;
        out.schema = cached.schema;
        if (isGenericJdbc(k)) {
            readGenericJdbcPage(*db,p,request,out,cancel);
            return out;
        }
        if (k==K::BigQuery) {
            db->setQuerySchema(out.schema.node.schema,cancel);
            QVector<QVariant> bindings;
            out.result=check(*db,bigQueryDataPageSql(p,out.schema,request,bindings),bindings,cancel,{request.pageSize+1});
            out.hasMore=out.result.rows.size()>request.pageSize || out.result.truncated;
            if (out.result.rows.size()>request.pageSize) out.result.rows.removeLast();
            const auto keys=primaryKeyColumns(out.schema);
            out.editable=!p.readOnly && out.schema.node.kind=="table" && out.schema.node.detail=="TABLE" &&
                !out.schema.node.key.isEmpty() && !keys.isEmpty() && !out.result.cellTruncated && !out.result.truncated &&
                std::all_of(out.schema.columns.cbegin(),out.schema.columns.cend(),bigQueryScalarColumn);
            for (const auto& row : out.result.rows)
                for (const auto key : keys) if (row.value(key).isNull()) out.editable=false;
            if (!out.editable) out.readOnlyReason="BigQuery 数据编辑需要完整的原生表快照、标量字段与非空主键。";
            out.versions.resize(out.result.rows.size());
            return out;
        }
        if (k==K::Access) {
            QVector<QVariant> bindings;
            out.result=check(*db,accessDataPageSql(out.schema,request,bindings),bindings,cancel,{request.pageSize+1});
            out.hasMore=out.result.rows.size()>request.pageSize || out.result.truncated;
            if (out.result.rows.size()>request.pageSize) out.result.rows.removeLast();
            out.versions.resize(out.result.rows.size());
            out.editable=!p.readOnly && request.node.kind=="table" && accessLocalTable(out.schema.node) &&
                !primaryKeyColumns(out.schema).isEmpty() && !out.result.truncated && !out.result.cellTruncated &&
                std::all_of(out.schema.columns.cbegin(),out.schema.columns.cend(),accessWritableColumn);
            if (!out.editable) out.readOnlyReason="Access 数据编辑需要可写文件内的本地表、主键和完整的支持字段。";
            return out;
        }
        if (k==K::ManticoreSearch) {
            const bool fullDocument=std::all_of(out.schema.columns.cbegin(),out.schema.columns.cend(),manticoreWritableColumn);
            const auto last=std::remove_if(out.schema.columns.begin(),out.schema.columns.end(),[](const auto& column) {
                return column.type=="TEXT" && !column.attributes.isEmpty() && !manticoreStoredColumn(column);
            });
            out.schema.columns.erase(last,out.schema.columns.end());
            const auto sql=manticoreDataPageSql(out.schema,request);
            out.result=check(*db,sql,{},cancel,{request.pageSize+1});
            const auto count=out.schema.columns.size();
            if (out.result.columns.size()<count || !std::equal(out.schema.columns.cbegin(),out.schema.columns.cend(),out.result.columns.cbegin(),
                    [](const auto& field,const auto& name){return field.name==name;}))
                fail("Manticore 查询返回的字段与目录不一致，请刷新表结构。");
            while (out.result.columns.size()>count) out.result.columns.removeLast();
            while (out.result.columnTypes.size()>count) out.result.columnTypes.removeLast();
            out.result.columnTypes.clear();
            for (const auto& field : out.schema.columns) out.result.columnTypes<<field.type;
            for (auto& row : out.result.rows) {
                if (row.size()<count) fail("Manticore 查询返回的行数据不完整。");
                row.resize(count);
            }
            out.hasMore=out.result.rows.size()>request.pageSize || out.result.truncated;
            if (out.result.rows.size()>request.pageSize) out.result.rows.removeLast();
            out.versions.resize(out.result.rows.size());
            out.editable=fullDocument && !p.readOnly && !p.http.enabled && manticoreLocalRt(out.schema.node) &&
                !out.schema.rawSql.isEmpty() && !primaryKeyColumns(out.schema).isEmpty() && request.node.kind=="table" &&
                !out.result.truncated && !out.result.cellTruncated;
            if (out.editable) {
                const auto id=primaryKeyColumns(out.schema).front();
                QSet<QString> uniqueIds;
                for (const auto& row : out.result.rows) {
                    const auto key=row.value(id).toString();
                    if (key.isEmpty() || uniqueIds.contains(key)) { out.editable=false; break; }
                    uniqueIds.insert(key);
                }
            }
            if (!out.editable) out.readOnlyReason="Manticore 数据编辑需要可写的本地实时表、完整的存储字段和唯一文档 ID。";
            return out;
        }
        if (k==K::Doltgres && node.kind=="table" && !p.readOnly) {
            const auto branch=doltgresWorkingBranch(*db,node.database,cancel);
            auto& table=out.schema.node;
            if (!branch.isEmpty()) table.database=branch;
            const auto identity=branch.isEmpty() ? QString{} : queryEditTableIdentity(*db,table,cancel,k);
            if (identity.isEmpty()) out.readOnlyReason="只允许在已确认的 DoltgreSQL 可写分支上编辑普通表。";
            else table.tableProperties["queryEditIdentity"]=identity;
        }
        if (isCqlFamily(k)) {
            const auto query = cqlDataQuery(p, out.schema, request);
            const auto fingerprint = cqlQueryFingerprint(p, out.schema, query, request);
            QByteArray state;
            if (!request.cqlCursor.isEmpty()) {
                const auto cursor = cached.cqlContinuations.constFind(request.cqlCursor);
                if (cursor == cached.cqlContinuations.cend() || cursor->fingerprint != fingerprint)
                    fail("分页已失效，请返回首页或刷新后继续浏览。");
                state = cursor->pagingState;
            } else if (request.offset != 0) {
                fail("请从首页重新浏览 CQL 数据。");
            }
            auto page = db->readCqlPage(query.sql, query.bindings, state,
                                        {request.pageSize}, cancel);
            if (page.result.cancelled || cancel->load()) {
                out.cancelled = true;
                return out;
            }
            if (!page.result.error.isEmpty()) fail(page.result.error);
            if (page.result.columns.size() != out.schema.columns.size() ||
                !std::equal(page.result.columns.cbegin(), page.result.columns.cend(), out.schema.columns.cbegin(),
                    [](const auto& column, const auto& definition) { return column == definition.name; }))
                fail("CQL 字段目录在读取期间发生变化，请刷新后重试。");
            out.result = std::move(page.result);
            if (!out.result.truncated)
                out.nextCqlCursor = cached.rememberCqlCursor(p, fingerprint, std::move(page.nextState));
            out.hasMore = !out.nextCqlCursor.isEmpty();
            out.canInsertSingleRow = canInsertCqlRow(p, out.schema);
            out.canModifyCqlRow = !out.result.truncated && !out.result.cellTruncated && canModifyCqlRow(p, out.schema);
            out.readOnlyReason = out.result.truncated ? "超过本页缓存上限，请缩小每页行数后重新读取。"
                                : out.canModifyCqlRow ? "每次新增或修改一行；同分区可批量删除，提交时核对主键和原始值。"
                                : out.canInsertSingleRow ? "可新增一行记录。CQL 使用完整主键避免覆盖同键记录。"
                                      : "CQL 只读浏览。按分区键筛选，分区内可按聚簇键排序。";
            if (out.result.cellTruncated) out.readOnlyReason += "部分单元格超过显示上限，已截断。";
            return out;
        }
        if (k==K::IoTDb || k==K::CnosDb) {
            const bool cnos=k==K::CnosDb;
            const auto quoteColumn=[&](const TableColumn& field) {
                return cnos?cnosDbIdentifier(field.name):iotdbColumnName(p,field);
            };
            QStringList terms;
            QVector<QVariant> unused;
            if (request.filters.size()>maxDataFilterTerms) fail("筛选条件数量超出上限");
            if (request.filterExpression.isEmpty()) {
                auto filters=request.filters;
                if (filters.isEmpty() && request.filter!=DataFilter::None) {
                    if (request.filterColumn<0 || request.filterColumn>=out.schema.columns.size())
                        fail("筛选字段无效");
                    filters<<DataFilterTerm{out.schema.columns[request.filterColumn].name,request.filter,request.filterValue};
                }
                for (const auto& filter:filters) {
                    const auto& field=out.schema.columns[dataColumn(out.schema,filter.column)];
                    terms<<filterPredicate(quoteColumn(field),field,filter.operation,filter.value,unused,k);
                }
            } else terms<<dataWhereExpression(k,request.filterExpression,p.iotdbTable);
            QStringList ordering;
            for (const auto& [index,descending]:resolveOrder(out.schema,request,primaryKeyColumns(out.schema)))
                ordering<<quoteColumn(out.schema.columns[index])+(descending?" DESC":" ASC");
            const auto where=terms.join(request.matchAny?" OR ":" AND ");
            const auto sql=cnos?cnosDbSelect(out.schema,where,ordering,request.pageSize+1,request.offset):
                iotdbSelect(p,out.schema,where,ordering,request.pageSize+1,request.offset);
            QueryLimits limits;
            limits.maxRows=request.pageSize+1;
            out.result=db->execute(sql,limits,cancel);
            if (out.result.cancelled || cancel->load()) { out.cancelled=true; return out; }
            if (!out.result.error.isEmpty()) fail(out.result.error);
            if (cnos) cnosDbTypeRows(out.result,out.schema);
            else iotdbNormalizeResult(p,out.schema,out.result);
            out.hasMore=out.result.rows.size()>request.pageSize || out.result.truncated;
            if (out.result.rows.size()>request.pageSize) out.result.rows.removeLast();
            out.versions.resize(out.result.rows.size());
            out.editable=(cnos?cnosDbCanWrite(p,out.schema):iotdbCanWrite(p,out.schema)) && !out.result.cellTruncated && !out.result.truncated;
            out.readOnlyReason=out.editable?"逐条提交。写入前核对原记录，失败时显示已提交行数。":"此对象仅供查看。";
            return out;
        }
        const auto columns = names(out.schema, k);
        const auto keys = primaryKeyColumns(out.schema);
        QVector<QVariant> args;
        QStringList predicates;
        const bool versioned=usesNativePostgres(k) && k!=K::Doltgres && !usesGaussCatalog(k) && !isDistributedPostgres(k) && !usesPostgresCoordinator(k) && request.node.kind=="table";
        const bool hiveVersioned=k==K::Hive && hiveWritableTable(out.schema) && !p.readOnly;
        const bool sparkVersioned=usesSparkObjectDialect(k) && sparkWritableTable(out.schema) && !p.readOnly;
        const bool impalaVersioned=k==K::Impala && impalaWritableTable(out.schema) && !p.readOnly;
        const bool warehouseVersioned=hiveVersioned || sparkVersioned || impalaVersioned;
        const auto trinoVersion=trinoIcebergWriteVersion(*db,p,out.schema,cancel);
        const auto prestoDdl=prestoSqlWriteDefinition(*db,p,out.schema,cancel);
        const auto prestoDelete=!prestoDdl.isEmpty() && prestoAcidTable(prestoDdl);
        auto select=columns;if(versioned)select<<"xmin::text";
        if (usesOracleSql(k) || k == K::YashanDb) {
            for (int ci = 0; ci < out.schema.columns.size() && ci < select.size(); ++ci) {
                if (isOracleUnsupportedObjectColumnType(out.schema.columns[ci].type)) {
                    select[ci] = oracleSafeSelectColumnExpression(out.schema.columns[ci], k);
                    if (out.schema.columns[ci].protectedReason.isEmpty())
                        out.schema.columns[ci].protectedReason = QStringLiteral("Oracle 空间或对象列请通过 SQL 读写。");
                }
            }
        }
        const bool interSystemsRowId=isInterSystems(k) && keys.isEmpty() &&
            out.schema.node.tableProperties.value("interSystemsWritable").toBool() &&
            !p.readOnly && cached.editRestriction.isEmpty() && !p.http.enabled;
        QString interSystemsIdAlias;
        if (interSystemsRowId) {
            interSystemsIdAlias="ndg_row_id";
            while (std::any_of(out.schema.columns.cbegin(),out.schema.columns.cend(),[&](const auto& field){
                return field.name.compare(interSystemsIdAlias,Qt::CaseInsensitive)==0;
            })) interSystemsIdAlias+='_';
        }
        const bool oracleRowId = k == K::Oracle && keys.isEmpty() &&
            request.node.kind == "table" && !p.readOnly && cached.editRestriction.isEmpty() && !p.http.enabled;
        QString oracleRowIdAlias;
        if (oracleRowId) {
            oracleRowIdAlias = "__QUESAIL_ROWID";
            while (std::any_of(out.schema.columns.cbegin(), out.schema.columns.cend(), [&](const auto& field) {
                return field.name.compare(oracleRowIdAlias, Qt::CaseInsensitive) == 0;
            })) oracleRowIdAlias += '_';
            select << "ROWIDTOCHAR(ROWID) AS " + quoteIdentifier(oracleRowIdAlias, k);
        }
        if (!trinoVersion.isEmpty() || prestoDelete) select<<quoteIdentifier("$path",k);
        if (hiveVersioned) select<<hiveRowIdentitySql();
        if (sparkVersioned) select<<sparkRowIdentitySql();
        if (impalaVersioned) select<<impalaRowIdentitySql();
        if (request.filters.size() > maxDataFilterTerms)
            fail("筛选条件数量超出上限");
        if (!request.filterExpression.isEmpty()) {
            predicates << "(" + dataWhereExpression(k, request.filterExpression) + ")";
        } else if (!request.filters.isEmpty()) {
            QStringList filters;
            for (const auto& filter : request.filters) {
                const auto field = dataColumn(out.schema, filter.column);
                filters << filterPredicate(columns[field], out.schema.columns[field],
                                           filter.operation, filter.value, args, k);
            }
            predicates << "(" + filters.join(request.matchAny ? " OR " : " AND ") + ")";
        } else if (request.filter != DataFilter::None) {
            const int field = request.filterColumn;
            if (field < 0 || field >= columns.size())
                fail("筛选字段无效");
            predicates << filterPredicate(columns[field], out.schema.columns[field],
                                          request.filter, request.filterValue, args, k);
        }
        const auto sort = resolveOrder(out.schema, request, keys);
        out.keyset = k!=K::Redshift && k!=K::Tdengine && k!=K::Phoenix && k!=K::DatabricksSql && k!=K::Hive && !usesTranswarpWarehouse(k) && !usesSparkObjectDialect(k) && !keys.isEmpty() && !request.afterKey.isEmpty();
        if (out.keyset) {
            if (request.afterKey.size() != sort.size())
                fail("分页游标无效");
            QStringList alternatives;
            for (int i = 0; i < sort.size(); ++i) {
                QStringList terms;
                for (int j = 0; j <= i; ++j) {
                    const auto [key, descending] = sort[j];
                    const auto &column = columns[key];
                    const auto &value = request.afterKey[j];
                    const bool nullableSort = !keys.contains(key) && out.schema.columns[key].nullable;
                    const bool nullsLast = nullableSort && (explicitNullsLast(k) ||
                        (usesNativePostgres(k) || isStreamingSql(k) || usesOracleSql(k) ? !descending : descending));
                    if (isNull(value)) {
                        if (!nullableSort)
                            fail("分页主键不能为 NULL");
                        if (j < i)
                            terms << column + " IS NULL";
                        else
                            terms << (nullsLast ? QString("1=0") : column + " IS NOT NULL");
                        continue;
                    }
                    auto compare = column + (j < i ? " = " : descending ? " < " : " > ") +
                        bindColumn(args, value, k, out.schema.columns[key]);
                    if (j == i && nullsLast)
                        compare = "(" + compare + " OR " + column + " IS NULL)";
                    terms << compare;
                }
                alternatives << "(" + terms.join(" AND ") + ")";
            }
            predicates << "(" + alternatives.join(" OR ") + ")";
        }
        QStringList order;
        for (const auto& [field, descending] : sort) {
            QString term = columns[field] + (descending ? " DESC" : " ASC");
            if (explicitNullsLast(k))
                term += " NULLS LAST";
            order << term;
        }
        if (k==K::Impala && order.isEmpty()) {
            if (impalaVersioned) order<<impalaRowIdentitySql();
            else {
                for (const auto& field:out.schema.columns)
                    if (!field.type.contains('<')) order<<quoteIdentifier(field.name,k);
            }
        }
        if (k==K::Tdengine && out.schema.engine=="SUPER_TABLE") order << "tbname ASC";
        if (k==K::Teradata && order.isEmpty()) {
            for (const auto& column:out.schema.columns) {
                const auto type=column.type.toUpper();
                if (!type.contains("LOB") && !type.contains("JSON") && !type.contains("XML") && !type.contains("GEOMETRY"))
                    order<<quoteIdentifier(column.name,k);
            }
        }
        if (isInterSystems(k) && keys.isEmpty()) {
            if (out.schema.node.tableProperties.value("interSystemsWritable").toBool()) order<<"%ID ASC";
            else if (order.isEmpty())
                for (const auto& column:out.schema.columns)
                    if (interSystemsScalar(column)) order<<quoteIdentifier(column.name,k);
        }
        if (k==K::KwDb && kwdbTimeSeries(out.schema.node) && order.isEmpty()) order << columns.front() + " ASC";
        if (isStreamingSql(k) && order.isEmpty())
            for (const auto& column : columns) order<<"CAST("+column+" AS TEXT) ASC";
        if (oracleRowId && order.isEmpty())
            order << (request.descending ? QStringLiteral("ROWID DESC") : QStringLiteral("ROWID ASC"));
        auto from = " FROM " + (analytical ? analyticalDataName(out.schema.node, k)
                                           : tableQualifiedName(p, out.schema.node));
        if (!predicates.isEmpty())
            from += " WHERE " + predicates.join(" AND ");
        auto sql = "SELECT " + select.join(", ") + from;
        if (!order.isEmpty())
            sql += " ORDER BY " + order.join(", ");
        bool oracleOffset=false;
        if (isInterSystems(k)) {
            sql=interSystemsPageSql(columns,from,order,out.keyset?0:request.offset,request.pageSize+1,interSystemsIdAlias);
        } else if (k==K::Teradata) {
            if (order.isEmpty()) {
                if (request.offset) fail("Teradata 继续翻页需要可排序字段。");
                sql="SELECT TOP "+QString::number(request.pageSize+1)+" "+select.join(", ")+from;
            } else {
                const auto first=request.offset+1, last=request.offset+request.pageSize+1;
                sql="SELECT "+select.join(", ")+from+" QUALIFY ROW_NUMBER() OVER (ORDER BY "+
                    order.join(", ")+") BETWEEN "+QString::number(first)+" AND "+QString::number(last)+" ORDER BY "+order.join(", ");
            }
        } else if (k == K::SQLServer) {
            sql = sqlServerPageSql(columns, from, order, out.keyset ? 0 : request.offset,
                                   request.pageSize + 1);
        } else if (usesInformixObjectCatalog(k)) {
            sql.insert(7, informixPageClause(out.keyset ? 0 : request.offset, request.pageSize+1));
        } else if (k == K::Firebird) {
            const auto offset = out.keyset ? 0 : request.offset;
            sql += QString(" ROWS %1 TO %2").arg(offset + 1).arg(offset + request.pageSize + 1);
        } else if (k == K::Tdengine || k==K::XuguDb || k==K::Redshift || k==K::Dremio) {
            sql += QString(" LIMIT %1 OFFSET %2").arg(request.pageSize+1).arg(request.offset);
        } else if (k == K::QuestDb) {
            sql += QString(" LIMIT %1,%2").arg(request.offset).arg(request.offset + request.pageSize + 1);
        } else if (k == K::Db2 || k==K::HsqlDb || k==K::Derby || usesVerifiedJdbcBaseTables(k)) {
            if (!out.keyset && request.offset)
                sql += QString(" OFFSET %1 ROWS").arg(request.offset);
            sql += QString(" FETCH FIRST %1 ROWS ONLY").arg(request.pageSize + 1);
        } else if (analytical) {
            if (isTrinoFamily(k) && request.offset)
                sql += QString(" OFFSET %1 ROWS").arg(request.offset);
            sql += QString(" LIMIT %1").arg(request.pageSize + 1);
            if ((k == K::ClickHouse || k==K::Databend || hasOlapWorkbench(k)) && request.offset)
                sql += QString(" OFFSET %1").arg(request.offset);
        } else if (k == K::YashanDb) {
            if (!out.keyset && request.offset)
                sql += QString(" OFFSET %1 ROWS").arg(request.offset);
            sql += QString(" FETCH NEXT %1 ROWS ONLY").arg(request.pageSize + 1);
        } else if(usesOracleSql(k) || k==K::Dameng){
            if (!out.keyset && request.offset == 0 && shouldBypassOracleRownumWrapper(k, sql)) {
                // Leave CONNECT BY queries unwrapped so Oracle 11g cursor pagination avoids ROWNUM materialization.
            } else {
                const auto offset=out.keyset?0:request.offset;auto upper=bind(args,offset+request.pageSize+1,k);
                if (offset) {
                    QString alias = "__QUESAIL_PAGE_ROW";
                    while (columns.contains(quoteIdentifier(alias, k)))
                        alias += "_";
                    alias = quoteIdentifier(alias, k);
                    const auto lower = bind(args, offset, k);
                    sql = "SELECT * FROM (SELECT q.*, ROWNUM " + alias + " FROM (" + sql +
                        ") q WHERE ROWNUM <= " + upper + ") WHERE " + alias + " > " + lower + " ORDER BY " + alias;
                    oracleOffset = true;
                }
                else sql="SELECT * FROM ("+sql+") WHERE ROWNUM <= "+upper;
            }
        } else if (k==K::Hive) {
            sql+=QString(" LIMIT %1,%2").arg(request.offset).arg(request.pageSize+1);
        } else if (hasAnalyticalJdbcWorkbench(k) || k==K::Kylin || isStreamingSql(k) || isSpanner(k) || k==K::SapHana || k==K::Snowflake || k==K::DatabricksSql || k==K::Impala || usesTranswarpWarehouse(k)) {
            if (k==K::Impala && request.offset && order.isEmpty()) fail("请选择可排序字段以继续翻页。");
            sql+=QString(" LIMIT %1").arg(request.pageSize+1);
            if (!out.keyset && request.offset) sql+=QString(" OFFSET %1").arg(request.offset);
        } else {
            sql += " LIMIT " + bind(args, request.pageSize + 1, k);
            if (!out.keyset && request.offset)
                sql += " OFFSET " + bind(args, request.offset, k);
        }
        const bool dremioWrite=k==K::Dremio && !p.readOnly && !p.http.enabled &&
            !out.schema.columns.isEmpty() && out.schema.columns.size()<=64 &&
            std::all_of(out.schema.columns.cbegin(),out.schema.columns.cend(),[](const auto& column) {
                return dremioScalarType(column.type);
            }) && dremioIcebergTable(*db,out.schema.node,cancel);
        const auto dremioSnapshot=dremioWrite ? dremioIcebergSnapshot(*db,out.schema.node,cancel) : QString{};
        QueryLimits limits;limits.maxRows=request.pageSize+1;out.result=check(*db,sql,args,cancel,limits);if(oracleOffset){out.result.columns.removeLast();if(!out.result.columnTypes.isEmpty())out.result.columnTypes.removeLast();for(auto& row:out.result.rows)row.removeLast();}
        out.hasMore=out.result.rows.size()>request.pageSize || out.result.truncated;
        if(out.result.rows.size()>request.pageSize)out.result.rows.removeLast();
        if(versioned || warehouseVersioned || !trinoVersion.isEmpty() || prestoDelete || interSystemsRowId || oracleRowId){out.result.columns.removeLast();if(!out.result.columnTypes.isEmpty())out.result.columnTypes.removeLast();for(auto& row:out.result.rows){out.versions<<row.takeLast().toString();}}
        else out.versions.resize(out.result.rows.size());
        if (k==K::Materialize) {
            out.canInsertSingleRow=canEditMaterializeRows(p,out.schema);
            out.canUpdateSingleRow=out.canInsertSingleRow && !out.result.cellTruncated && !out.result.truncated;
            out.readOnlyReason=out.canInsertSingleRow ? "每次提交可新增一行、修改一行或删除最多 25 行。修改或删除前会核对原值唯一性。" :
                "此 Materialize 对象仅供查看。";
            return out;
        }
        if (k==K::RisingWave) {
            out.canInsertSingleRow=canInsertRisingWaveRows(p,out.schema);
            out.canUpdateSingleRow=canChangeRisingWaveRows(p,out.schema) && !out.result.cellTruncated && !out.result.truncated;
            out.readOnlyReason=out.canUpdateSingleRow ? "每次提交可新增一行、修改一行或删除最多 25 行。" :
                out.canInsertSingleRow ? "此表可新增一行。修改和删除需要完整主键及字段。" : "此 RisingWave 对象仅供查看。";
            return out;
        }
        if (dremioWrite) {
            out.schema.node.tableProperties["dremioIceberg"]=true;
            out.canInsertSingleRow=true;
            const auto snapshot=dremioIcebergSnapshot(*db,out.schema.node,cancel);
            if (!snapshot.isEmpty() && snapshot==dremioSnapshot && !out.result.truncated && !out.result.cellTruncated) {
                out.schema.node.tableProperties["dremioSnapshot"]=snapshot;
                out.canUpdateSingleRow=true;
            }
            out.readOnlyReason=out.canUpdateSingleRow ? "每次可修改一行或删除最多 10 行，提交时核对 Iceberg 快照。" :
                "可在提交时新增一行。";
            return out;
        }
        const bool editing = supportsDataEditing(k);
        out.editable = editing && out.readOnlyReason.isEmpty() && cached.editRestriction.isEmpty() && !p.http.enabled && !p.readOnly &&
            request.node.kind == "table" && (warehouseVersioned || interSystemsRowId || oracleRowId || !keys.isEmpty()) && !out.result.cellTruncated && !out.result.truncated;
        if (k==K::PrestoSql && !prestoDdl.isEmpty()) {
            out.schema.node.tableProperties["prestoDataDdl"]=prestoDdl;
            const auto safeDelete=prestoDelete && !out.result.truncated && !out.result.cellTruncated;
            out.schema.node.tableProperties["prestoAcidDelete"]=safeDelete;
            out.canInsertSingleRow=true;
            out.readOnlyReason=safeDelete ? "可新增一行，或删除最多 10 条 Hive ACID 记录。" : "可在提交时新增一行。";
            return out;
        }
        if (k==K::Trino && !trinoVersion.isEmpty()) {
            out.schema.node.tableProperties["trinoIcebergVersion"]=trinoVersion;
            out.canInsertSingleRow=true;
            out.canUpdateSingleRow=!out.result.truncated && !out.result.cellTruncated;
            out.readOnlyReason=out.canUpdateSingleRow ? "Iceberg 每次提交一行。服务器核对原记录与文件。" :
                "结果包含截断值。可以新增记录。";
            return out;
        }
        if (k==K::Tdengine) {
            const bool full = !out.result.truncated && !out.result.cellTruncated &&
                std::equal(columns.cbegin(), columns.cend(), out.result.columns.cbegin(), out.result.columns.cend(),
                    [](const QString& quoted, const QString& name) { return quoted == tdengineIdentifier(name); });
            out.editable = full && tdengineCanWrite(p,out.schema);
            out.schema.node.tableProperties["tdengineDataGrid"] = true;
            out.readOnlyReason = out.editable ?
                "逐条提交。新增按时间戳和组合键写入，已存在的键会提示重新加载。" : "此对象仅供查看。";
            return out;
        }
        if (k==K::KwDb && kwdbTimeSeries(out.schema.node)) {
            out.editable = false;
            out.canInsertSingleRow = !p.readOnly && !p.http.enabled && request.node.kind=="table" &&
                !out.schema.node.tableProperties.value("kwdbPrimaryTags").toStringList().isEmpty();
            out.readOnlyReason = out.canInsertSingleRow ?
                "时序表可新增记录。相同时间戳与主标签可能对应多条记录，已有记录请使用明确的 SQL 条件处理。" :
                "此 KWDB 时序对象仅供查看。";
            return out;
        }
        if (k==K::QuestDb) {
            out.canInsertSingleRow = canInsertQuestDbRows(p,out.schema);
            out.canUpdateSingleRow = out.canInsertSingleRow && !out.result.truncated && !out.result.cellTruncated &&
                canUpdateQuestDbRow(p,out.schema);
            out.readOnlyReason = out.canUpdateSingleRow ? "可新增或编辑一行。提交时核对原始记录。" :
                out.canInsertSingleRow ? "可在提交时新增记录。" :
                (out.schema.node.tableProperties.value("questDbDedup").toBool() ?
                 "启用了去重，匹配键可能覆盖已有记录。请在查询工作区执行明确的写入语句。" : "此对象仅供查看。");
            return out;
        }
        if (!editing) out.readOnlyReason = "此数据库的数据页仅供查看";
        else if (!cached.editRestriction.isEmpty()) out.readOnlyReason = cached.editRestriction;
        else if (p.http.enabled) out.readOnlyReason = "HTTP 隧道仅支持读取；数据编辑请使用直连或 SSH";
        else if (p.readOnly) out.readOnlyReason = "只读连接";
        else if (request.node.kind != "table") out.readOnlyReason = "视图仅供查看";
        else if (keys.isEmpty() && !warehouseVersioned && !interSystemsRowId && !oracleRowId) {
            out.canInsertSingleRow = (k==K::KwDb || isInterSystems(k)) && !out.schema.node.key.isEmpty();
            out.readOnlyReason = out.canInsertSingleRow ? "可以新增记录。修改或删除已有记录需要可见主键。" :
                "未找到主键，数据只读";
        }
        else if (out.result.cellTruncated || out.result.truncated)
            out.readOnlyReason = "结果有截断，数据只读；请缩小每页行数";
        if (warehouseVersioned && std::any_of(out.versions.cbegin(),out.versions.cend(),[](const auto& id){return id.isEmpty();})) {
            out.editable=false;
            out.readOnlyReason="Hive 未返回完整行标识。";
        }
        if (interSystemsRowId) {
            QSet<QString> identities;
            for (const auto& id:out.versions) {
                if (id.isEmpty() || identities.contains(id)) {
                    out.editable=false;
                    out.readOnlyReason="RowID 缺失或重复，当前页仅供查看。";
                    break;
                }
                identities.insert(id);
            }
        }
        if (oracleRowId) {
            QSet<QString> identities;
            for (const auto& id : out.versions) {
                if (!isValidOracleRowId(id) || identities.contains(id)) {
                    out.editable = false;
                    out.readOnlyReason = "Oracle ROWID 缺失或不可用于唯一行定位，当前页仅供查看。";
                    break;
                }
                identities.insert(id);
            }
        }
        for(const auto& row:out.result.rows)for(int key:keys)if(isNull(row[key])){out.editable=false;out.readOnlyReason="主键含 NULL，当前页只读";}
    }catch(const std::exception& e){
        cache_->schemaAge.invalidate();
        out.error=QString::fromUtf8(e.what());
        out.cancelled=cancel->load();
    }
    return out;
}
DataCommitResult commitDataChanges(const ConnectionProfile& p,const TableDefinition& schema,const QVector<DataRowChange>& changes,const Cancellation& cancel) {
    if (isGenericJdbc(p.driver)) {
        try {
            if (cancel->load()) { DataCommitResult out; out.cancelled=true; return out; }
            auto db=connectDatabase(p);
            return writeGenericJdbcRows(*db,p,schema,changes,cancel);
        } catch (const std::exception& error) {
            DataCommitResult out;
            out.cancelled=cancel->load();
            if (!out.cancelled) out.error=QString::fromUtf8(error.what());
            return out;
        }
    }
    if (isStreamingSql(p.driver)) {
        DataCommitResult result;
        try {
            const bool rising=p.driver==K::RisingWave;
            if (rising ? !canInsertRisingWaveRows(p,schema) : !canEditMaterializeRows(p,schema))
                fail("请选择可写用户表。");
            if (cancel->load()) { result.cancelled=true; return result; }
            auto profile=scopeDatabase(p,schema.node);
            profile.advanced.initialSql.clear();
            auto db=connectDatabase(profile);
            return rising ? writeRisingWaveRows(*db,profile,schema,changes,cancel) :
                writeMaterializeRows(*db,profile,schema,changes,cancel);
        } catch (const std::exception& error) {
            result.error=QString::fromUtf8(error.what());
            result.cancelled=cancel->load();
            return result;
        }
    }
    if (p.driver==K::BigQuery) {
        DataCommitResult result;
        try {
            if (p.readOnly) fail("只读 BigQuery 连接不能编辑数据。");
            if (cancel->load()) { result.cancelled=true; return result; }
            auto profile=p;
            profile.advanced.initialSql.clear();
            auto database=connectDatabase(profile);
            return writeBigQueryRows(*database,profile,schema,changes,cancel);
        } catch (const std::exception& error) {
            result.error=QString::fromUtf8(error.what());
            result.cancelled=cancel->load();
            return result;
        }
    }
    if (p.driver==K::Access) {
        DataCommitResult result;
        try {
            if (p.readOnly || p.http.enabled || p.ssh.enabled) fail("请选择可写的本地 Access 文件连接。");
            if (cancel->load()) { result.cancelled=true; return result; }
            auto profile=p;
            profile.advanced.initialSql.clear();
            auto database=connectDatabase(profile);
            return writeAccessRows(*database,schema,changes,cancel);
        } catch (const std::exception& error) {
            result.error=QString::fromUtf8(error.what());
            result.cancelled=cancel->load();
            return result;
        }
    }
    if (p.driver==K::ManticoreSearch) {
        DataCommitResult result;
        try {
            if (p.readOnly || p.http.enabled) fail("请选择可写的 Manticore SQL 连接。");
            if (cancel->load()) { result.cancelled=true; return result; }
            auto profile=p;
            profile.database.clear();
            profile.advanced.initialSql.clear();
            auto database=connectDatabase(profile);
            return writeManticoreRows(*database,schema,changes,cancel);
        } catch (const std::exception& error) {
            result.error=QString::fromUtf8(error.what());
            result.cancelled=cancel->load();
            return result;
        }
    }
    if (p.driver==K::IoTDb || p.driver==K::CnosDb) {
        try {
            auto target=p;
            if (p.driver==K::CnosDb) target.database=schema.node.database;
            target.advanced.initialSql.clear();
            auto db=connectDatabase(target);
            return p.driver==K::CnosDb?writeCnosDbRows(*db,target,schema,changes,cancel):
                writeIoTDbRows(*db,target,schema,changes,cancel);
        } catch (const std::exception& error) {
            DataCommitResult result;
            result.cancelled=cancel->load();
            if (!result.cancelled) result.error=QString::fromUtf8(error.what());
            return result;
        }
    }
    if (p.driver==K::Tdengine) {
        try {
            if (!tdengineCanWrite(p,schema)) fail("此 TDengine 对象仅供查看");
            auto target = p;
            target.database = schema.node.database;
            target.advanced.initialSql.clear();
            auto db = connectDatabase(target);
            return writeTdengineRows(*db,target,schema,changes,cancel);
        } catch (const std::exception& error) {
            DataCommitResult result;
            result.cancelled = cancel->load();
            if (!result.cancelled) result.error = QString::fromUtf8(error.what());
            return result;
        }
    }
    if (p.driver==K::KwDb && kwdbTimeSeries(schema.node)) {
        try {
            auto target = p;
            target.database = schema.node.database;
            target.advanced.initialSql.clear();
            auto db=connectDatabase(target);
            return appendKwDbTimeSeries(*db,target,schema,changes,cancel);
        } catch (const std::exception& error) {
            DataCommitResult result;
            result.cancelled=cancel->load();
            if (!result.cancelled) result.error=QString::fromUtf8(error.what());
            return result;
        }
    }
    if (p.driver==K::Dremio) {
        DataCommitResult result;
        try {
            if (p.readOnly || p.http.enabled) fail("Dremio 修改需要可写直连或 SSH 会话。");
            auto profile=p;
            profile.advanced.initialSql.clear();
            if (cancel->load()) { result.cancelled=true; return result; }
            auto database=connectDatabase(profile);
            return writeDremioRows(*database,schema,changes,cancel);
        } catch (const std::exception& error) {
            result.cancelled=cancel->load();
            if (!result.cancelled) result.error=QString::fromUtf8(error.what());
            return result;
        }
    }
    if (isTrinoFamily(p.driver)) {
        DataCommitResult result;
        try {
            auto target=scopeDatabase(p,schema.node);
            target.advanced.initialSql.clear();
            if (cancel->load()) { result.cancelled=true; return result; }
            auto database=connectDatabase(target);
            return p.driver==K::PrestoSql ? writePrestoSqlRows(*database,target,schema,changes,cancel) :
                writeTrinoIcebergRow(*database,target,schema,changes,cancel);
        } catch (const std::exception& error) {
            result.cancelled=cancel->load();
            if (!result.cancelled) result.error=QString::fromUtf8(error.what());
            return result;
        }
    }
    if (p.driver==K::QuestDb) {
        DataCommitResult result;
        try {
            if (cancel->load()) { result.cancelled=true; return result; }
            if (!canInsertQuestDbRows(p,schema)) fail("此 QuestDB 表不能通过数据页新增记录");
            auto profile=p;
            profile.advanced.initialSql.clear();
            auto database=connectDatabase(profile);
            return writeQuestDbRows(*database,p,schema,changes,cancel);
        } catch (const std::exception& error) {
            result.cancelled=cancel->load();
            if (!result.cancelled) result.error=QString::fromUtf8(error.what());
            return result;
        }
    }
    if (p.driver==K::Hive) return commitHiveDataChanges(p,schema,changes,cancel);
    if (usesSparkObjectDialect(p.driver)) return commitSparkDataChanges(p,schema,changes,cancel);
    if (p.driver==K::Impala) return commitImpalaDataChanges(p,schema,changes,cancel);
    if (isCqlFamily(p.driver)) {
        if (changes.size() == 1 && changes.front().state == DataRowState::Inserted)
            return insertCqlDataRow(p, schema, changes.front(), cancel);
        return modifyCqlDataRows(p, schema, changes, cancel);
    }
    DataCommitResult out;std::unique_ptr<Database> db;bool transaction=false,committing=false;
    try {
        if(p.http.enabled)fail("HTTP 隧道不支持跨请求事务，请使用直连或 SSH 提交编辑");
        const bool appendWithoutKey=(p.driver==K::KwDb || isInterSystems(p.driver)) && !schema.node.key.isEmpty() &&
            std::all_of(changes.cbegin(),changes.cend(),[](const auto& change) { return change.state==DataRowState::Inserted; });
        const bool interSystemsRowId=isInterSystems(p.driver) &&
            schema.node.tableProperties.value("interSystemsWritable").toBool() && !schema.node.key.isEmpty() &&
            std::all_of(changes.cbegin(),changes.cend(),[](const auto& change) {
                return change.state==DataRowState::Inserted || change.state==DataRowState::Clean || !change.version.isEmpty();
            });
        const bool oracleRowId = p.driver == K::Oracle && primaryKeyColumns(schema).isEmpty() &&
            std::all_of(changes.cbegin(), changes.cend(), [](const auto& change) {
                return change.state == DataRowState::Inserted || change.state == DataRowState::Clean ||
                       isValidOracleRowId(change.version);
            });
        if(p.readOnly || !supportsDataEditing(p.driver) || schema.node.kind!="table" ||
           (primaryKeyColumns(schema).isEmpty() && !appendWithoutKey && !interSystemsRowId && !oracleRowId)) fail("当前表不允许数据写入");
        if(changes.size()>1000)fail("每次最多提交 1000 行");if(changes.isEmpty())return out;
        auto connection = usesInformixObjectCatalog(p.driver) ? informixObjectProfile(p,schema.node) : p;
        if (usesInformixObjectCatalog(p.driver) && !std::all_of(schema.columns.cbegin(),schema.columns.cend(),informixScalarColumn))
            fail("Informix 数据编辑需要 JDBC 可无损读写的标量字段。");
        if (usesTranswarpWarehouse(p.driver)) {
            if (schema.node.key.isEmpty() || transwarpTransactionType(p.driver,schema).isEmpty())
                fail("请选择已重新加载的托管事务表。");
            connection.database=transwarpSchema(p,schema.node);
            connection.advanced.initialSql.clear();
        }
        const auto queryEditIdentity = schema.node.tableProperties.value("queryEditIdentity").toString();
        const bool postgresCached = usesPostgresCatalogDdl(p.driver) && !queryEditIdentity.isEmpty();
        if (p.driver == K::SQLServer || p.driver==K::KwDb || isDistributedPostgres(p.driver) || postgresCached ||
            hasGaussDatabaseNode(p.driver) || usesPostgresDatabaseCatalogJdbc(p.driver) ||
            usesGaussWireCatalog(p.driver) || usesPostgresCoordinator(p.driver) || p.driver==K::Snowflake || p.driver==K::DatabricksSql) {
            if (!schema.node.database.isEmpty()) connection.database=schema.node.database;
            connection.advanced.initialSql.clear();
        }
        if (p.driver == K::OceanBase || p.driver == K::PolarDbMySql || p.driver == K::PolarDbX ||
            p.driver == K::PolarDbXStandard || p.driver == K::GreatSql || p.driver == K::TdSql || p.driver == K::GoldenDb || p.driver == K::CustomMySql)
            connection.advanced.initialSql.clear();
        if (p.driver==K::Phoenix) {
            connection.advanced.initialSql.clear();
            if (!std::all_of(schema.columns.cbegin(),schema.columns.cend(),phoenixScalarColumn))
                fail("Phoenix 数据编辑需要完整的标量字段快照。");
        }
        if (p.driver==K::GBase8a) {
            connection.database=schema.node.database;
            connection.advanced.initialSql.clear();
            if (!std::all_of(schema.columns.cbegin(),schema.columns.cend(),gbaseScalarColumn))
                fail("GBase 8a 数据编辑需要完整的标量字段快照。");
        }
        if (isInterSystems(p.driver)) {
            connection=scopeDatabase(p,schema.node);
            connection.advanced.initialSql.clear();
        }
        if (p.driver==K::HsqlDb || p.driver==K::Derby || p.driver==K::Ignite3 || p.driver==K::Ignite2) connection.advanced.initialSql.clear();
        if (p.driver==K::Ignite3 &&
            (schema.node.key.isEmpty() || !std::all_of(schema.columns.cbegin(),schema.columns.cend(),ignite3WritableColumn) ||
             primaryKeyColumns(schema).isEmpty()))
            fail("Ignite 3 提交需要完整的标量字段快照、表身份及主键。");
        if (p.driver==K::Ignite2 &&
            (schema.node.key.isEmpty() || !std::all_of(schema.columns.cbegin(),schema.columns.cend(),ignite2ScalarColumn) ||
             primaryKeyColumns(schema).isEmpty()))
            fail("Ignite 2 提交需要完整的表身份、主键及标量字段。");
        if ((usesVerifiedJdbcBaseTables(p.driver) || p.driver==K::HsqlDb || p.driver==K::Derby) &&
            (!std::all_of(schema.columns.cbegin(),schema.columns.cend(),jdbcEditableScalarColumn) ||
             primaryKeyColumns(schema).isEmpty()))
            fail("数据编辑需要可无损读写的标量字段和完整主键。");
        if (p.driver==K::Exasol) {
            connection.advanced.initialSql.clear();
            if (!std::all_of(schema.columns.cbegin(),schema.columns.cend(),exasolScalarColumn))
                fail("Exasol 数据编辑需要完整的标量字段快照。");
        }
        if (p.driver==K::Teradata) {
            connection.database=schema.node.database;
            connection.advanced.initialSql.clear();
            if (std::any_of(schema.columns.cbegin(),schema.columns.cend(),
                            [](const auto& column){return !teradataScalarColumn(column);}))
                fail("Teradata 数据编辑需要完整的标量字段快照。");
        }
        if (p.driver==K::Vertica) {
            if (!schema.node.database.isEmpty()) connection.database=schema.node.database;
            connection.advanced.initialSql.clear();
            if (std::any_of(schema.columns.cbegin(),schema.columns.cend(),
                            [](const auto& column){return !verticaScalarColumn(column);}))
                fail("Vertica 数据编辑需要完整的标量字段快照。");
        }
        if (p.driver==K::Doltgres) {
            connection.database=schema.node.database;
            if (!connection.database.contains('/') || queryEditIdentity.isEmpty())
                fail("请重新加载数据以确认 DoltgreSQL 分支和版本。");
            connection.advanced.initialSql.clear();
        }
        if (p.driver == K::Dolt) {
            connection.database = schema.node.tableProperties.value("doltWorkingBranch").toString();
            if (!connection.database.contains('/')) fail("请重新加载数据以确认 Dolt 分支。");
            connection.advanced.initialSql.clear();
        }
        if (isSpanner(p.driver)) {
            if ((!schema.node.database.isEmpty() && schema.node.database!=p.database) ||
                !std::all_of(schema.columns.cbegin(),schema.columns.cend(),
                    p.driver==K::SpannerPostgres ? spannerPostgresScalarColumn : spannerScalarColumn))
                fail("Spanner 提交需要同一数据库内完整的标量字段快照。");
            connection.advanced.initialSql.clear();
        }
        db=connectDatabase(connection);
        if (p.driver == K::Dolt) prepareDoltWrite(*db,connection.database,cancel);
        if (p.driver==K::Doltgres) prepareDoltgresWrite(*db,connection.database,cancel);
        if (p.driver == K::OceanBase || p.driver == K::PolarDbMySql || p.driver == K::PolarDbXStandard || p.driver == K::GreatSql)
            check(*db,"SET SESSION foreign_key_checks=1",{},cancel);
        if (p.driver == K::PolarDbX)
            check(*db,"SET SESSION TRANSACTION_POLICY='TSO'",{},cancel);
        const bool sqlServer = p.driver == K::SQLServer;
        const auto table = p.driver == K::Dolt ? quoteIdentifier(schema.node.object,p.driver)
                                                : tableQualifiedName(p, schema.node);
        const bool databricks=p.driver==K::DatabricksSql;
        std::optional<TableDefinition> databricksStructure;
        if (databricks) {
            if (queryEditIdentity.isEmpty()) fail("缺少 Databricks 表身份，请重新加载。");
            databricksStructure=readTableDefinition(*db,connection,schema.node,cancel,false);
            const auto restriction=driverEditRestriction(*db,p.driver,databricksStructure->node,cancel);
            if (!restriction.isEmpty()) fail(restriction);
            if (databricksStructure->node.key!=queryEditIdentity || databricksStructure->columns!=schema.columns)
                fail("表结构或身份已改变，请重新加载。");
            driverEditTransaction(*db,TransactionAction::Begin,cancel);
            transaction=true;
        } else if (sqlServer) {
            auto restriction = sqlServerEditRestriction(*db, table, cancel);
            if (!restriction.isEmpty())
                fail(restriction);
            check(*db, "SET LOCK_TIMEOUT 5000", {}, cancel);
            check(*db, "BEGIN TRANSACTION", {}, cancel);
            transaction = true;
            if (!schema.node.tableProperties.value("queryEditIdentity").toString().isEmpty())
                check(*db,"SELECT TOP (1) 1 FROM " + table + " WITH (TABLOCKX,HOLDLOCK)",{},cancel,{1,4096,512});
            check(*db, "CREATE TABLE #quesail_edit_rows (operation_no INT NOT NULL PRIMARY KEY)", {}, cancel);
        } else if (usesTranswarpWarehouse(p.driver)) {
            check(*db,"SET transaction.type="+transwarpTransactionType(p.driver,schema),{},cancel);
            check(*db,"BEGIN TRANSACTION",{},cancel);
            transaction=true;
        } else if (usesDriverEditTransaction(p.driver)) {
            if ((usesPostgresCoordinator(p.driver) || usesGaussWireCatalog(p.driver) || p.driver==K::Snowflake) && queryEditIdentity.isEmpty())
                fail("缺少表目录身份，请重新加载后提交。");
            if (usesInformixObjectCatalog(p.driver)) {
                if (schema.node.key.isEmpty() || !informixLoggedDatabase(*db,schema.node.database,cancel))
                    fail("Informix 提交需要日志数据库和已验证的表身份。");
                check(*db,"SET LOCK MODE TO WAIT 5",{},cancel);
            } else if (isH2Family(p.driver))
                check(*db, "SET LOCK_TIMEOUT 5000", {}, cancel);
            else if (p.driver == K::Db2)
                check(*db, "SET CURRENT LOCK TIMEOUT = 5", {}, cancel);
            else if (p.driver==K::Snowflake)
                check(*db,"ALTER SESSION SET LOCK_TIMEOUT=5 HYBRID_TABLE_LOCK_TIMEOUT=5",{},cancel);
            if (isInterSystems(p.driver))
                check(*db,"SET OPTION LOCK_TIMEOUT = 5",{},cancel);
            if (p.driver==K::GBase8a) {
                if (!gbaseStandardTransactions(*db,cancel))
                    fail("当前 GBase 8a 节点未报告标准事务已启用。");
                setGbaseBackslashEscaping(*db,cancel);
                check(*db,"START TRANSACTION",{},cancel);
            } else if (hasGaussDatabaseNode(p.driver)) gaussTransaction(*db,TransactionAction::Begin,cancel);
            else driverEditTransaction(*db, TransactionAction::Begin, cancel);
            transaction = true;
            if (p.driver==K::Teradata)
                check(*db,teradataWriteLockSql(table),{},cancel,{1,8192,1024});
            if (p.driver==K::SapHana || p.driver==K::Vertica)
                check(*db,"LOCK TABLE "+table+" IN EXCLUSIVE MODE NOWAIT",{},cancel);
            if (usesInformixObjectCatalog(p.driver))
                check(*db,"LOCK TABLE "+table+" IN EXCLUSIVE MODE",{},cancel);
            if (usesVerifiedJdbcBaseTables(p.driver)) {
                check(*db,verifiedJdbcWriteLockSql(p.driver,table,false),{},cancel);
            }
            if (p.driver==K::HsqlDb)
                check(*db,"LOCK TABLE "+table+" WRITE",{},cancel);
            if (p.driver==K::Derby)
                check(*db,"LOCK TABLE "+table+" IN EXCLUSIVE MODE",{},cancel);
            if (isInterSystems(p.driver)) {
                check(*db,"START TRANSACTION",{},cancel);
                check(*db,"LOCK TABLE "+table+" IN EXCLUSIVE MODE WAIT 5",{},cancel);
                const auto live=readInterSystemsTable(*db,connection,schema.node,cancel,false);
                if (live.node.key.isEmpty() || live.node.key!=schema.node.key || live.columns!=schema.columns ||
                    !live.node.tableProperties.value("interSystemsWritable").toBool())
                    fail("InterSystems 表身份、字段或写入能力发生变化，请刷新后提交。");
            }
            if (p.driver==K::Db2 && !queryEditIdentity.isEmpty())
                check(*db,"LOCK TABLE "+table+" IN EXCLUSIVE MODE",{},cancel);
            if (hasGaussDatabaseNode(p.driver)) {
                const auto connected = check(*db,"SELECT pg_catalog.current_database()",{},cancel);
                if (queryEditIdentity.isEmpty())
                    fail("缺少 当前 JDBC 表身份，请重新加载后提交");
                if (schema.node.database.isEmpty() || connected.rows.size()!=1 ||
                    connected.rows.front().value(0).toString()!=schema.node.database)
                    fail("JDBC 会话连接到了不同的数据库，无法提交修改");
            }
            if (hasGaussDatabaseNode(p.driver) || usesPostgresDatabaseCatalogJdbc(p.driver) ||
                usesGaussWireCatalog(p.driver) || usesPostgresCoordinator(p.driver))
                check(*db, "LOCK TABLE " + table + (p.driver==K::Cloudberry ?
                    " IN SHARE ROW EXCLUSIVE MODE NOWAIT" : " IN ROW EXCLUSIVE MODE NOWAIT"), {}, cancel);
            const auto restriction = driverEditRestriction(*db, p.driver, schema.node, cancel);
            if (!restriction.isEmpty())
                fail(restriction);
            if (p.driver == K::OpenGauss)
                check(*db, "LOCK TABLE " + table + " IN ROW EXCLUSIVE MODE NOWAIT", {}, cancel);
        } else {
            if (isMySqlFamily(p.driver) && p.driver != K::PolarDbX && p.driver != K::Dolt && p.driver != K::TdSql) {
                check(*db, p.driver == K::OceanBase ? "SET SESSION ob_trx_lock_timeout=5000000"
                                                    : "SET SESSION innodb_lock_wait_timeout=5", {}, cancel);
                if (p.driver != K::TiDB)
                    check(*db, "SET TRANSACTION ISOLATION LEVEL READ COMMITTED", {}, cancel);
            }
            if(p.driver==K::Oracle){db->setAutoCommit(false);check(*db,"SET TRANSACTION ISOLATION LEVEL READ COMMITTED",{},cancel);transaction=true;check(*db,"LOCK TABLE "+table+" IN ROW EXCLUSIVE MODE NOWAIT",{},cancel);}
            else {
                const QString begin = p.driver == K::SQLite ? "BEGIN IMMEDIATE"
                    : p.driver == K::TiDB ? "BEGIN PESSIMISTIC"
                    : p.driver == K::TdSql ? "BEGIN"
                    : isMySqlFamily(p.driver) ? "START TRANSACTION"
                    : (isDistributedPostgres(p.driver) || p.driver==K::KwDb) ? "BEGIN ISOLATION LEVEL SERIALIZABLE"
                    : (p.driver == K::DuckDb || p.driver==K::Doltgres) ? "BEGIN"
                    : "BEGIN ISOLATION LEVEL READ COMMITTED";
                check(*db, begin, {}, cancel);
                transaction = true;
            }
        }
        if (isMySqlFamily(p.driver)) {
            check(*db, "SELECT 1 FROM " + table + " LIMIT 0", {}, cancel);
            const auto restriction = mysqlEditRestriction(*db, p, schema.node, cancel);
            if (!restriction.isEmpty())
                fail(restriction);
        }
        if (isDistributedPostgres(p.driver))
            check(*db,"SELECT 1 FROM " + table + " LIMIT 0",{},cancel);
        if (postgresCached) {
            check(*db, usesGaussWireCatalog(p.driver) ? "SET LOCAL lockwait_timeout = 5000"
                                                      : "SET LOCAL lock_timeout = '5s'", {}, cancel);
            if (!usesPostgresCoordinator(p.driver) && !usesGaussWireCatalog(p.driver))
                check(*db, "LOCK TABLE ONLY " + table + " IN ROW EXCLUSIVE MODE", {}, cancel);
        }
        if (!databricks && supportsCachedQueryEditing(p.driver) && !queryEditIdentity.isEmpty() &&
            queryEditTableIdentity(*db, schema.node, cancel, p.driver) != queryEditIdentity)
            fail("结果来源表已改变，请重新运行查询再编辑");
        auto scopedNode = schema.node;
        if (p.driver == K::Dolt) scopedNode.database = connection.database;
        const auto currentSchema = databricks ? *databricksStructure : readTableDefinition(*db, p, scopedNode, cancel, false);
        if (p.driver==K::KwDb && (kwdbTimeSeries(currentSchema.node) || currentSchema.primaryKeyName.isEmpty() ||
            schema.node.key.isEmpty() || currentSchema.node.key!=schema.node.key))
            fail("KWDB 表已改变或缺少可用主键，请重新加载。");
        if (currentSchema.columns != schema.columns ||
            (p.driver==K::Phoenix && (currentSchema.node.key.isEmpty() || currentSchema.node.key!=schema.node.key)) ||
            (usesTranswarpWarehouse(p.driver) && (transwarpTransactionType(p.driver,currentSchema)!=transwarpTransactionType(p.driver,schema) || currentSchema.node.key!=schema.node.key)) ||
            (p.driver == K::TdSql && (currentSchema.tdSqlShardKey != schema.tdSqlShardKey ||
                                     currentSchema.tdSqlLayout != schema.tdSqlLayout)) ||
            (p.driver == K::GoldenDb && currentSchema.goldenDbPlacement != schema.goldenDbPlacement) ||
            (p.driver == K::DuckDb && currentSchema.node.database != schema.node.database))
            fail("表结构已改变，请重新加载后编辑");
        const auto cols=names(schema,p.driver);qint64 bytes=0;
        const auto rowKey=p.driver==K::ArgoDb ? argoRowKey(currentSchema) : QStringList{};
        int writes = 0;
        const bool versioned = usesNativePostgres(p.driver) && p.driver!=K::Doltgres && !usesGaussCatalog(p.driver) && !isDistributedPostgres(p.driver) && !usesPostgresCoordinator(p.driver) && !postgresCached;
        for(auto change:changes) {
            if(change.state==DataRowState::Clean)continue;
            if(change.values.size()!=schema.columns.size())fail("待提交行不完整");
            for(auto value:change.values){auto size=value.userType()==QMetaType::QByteArray?value.toByteArray().size():value.toString().size()*2;bytes+=size;if(size>131072 || bytes>32*1024*1024)fail("编辑内容超出提交上限");}
            auto touched=change.touched.values();std::sort(touched.begin(),touched.end());
            for(int index:touched)if(index<0 || index>=schema.columns.size() || (!schema.columns[index].protectedReason.isEmpty() || !schema.columns[index].generatedExpression.isEmpty()))fail("不能修改生成 / 标识字段或无效字段");
            if (!rowKey.isEmpty() && change.state==DataRowState::Inserted && !argoInsertRejectsDuplicates(currentSchema))
                fail("此 Holodesk 表的 Rowkey 冲突策略会覆盖原记录。新增需要使用 conflict 策略。");
            if (!rowKey.isEmpty() && change.state==DataRowState::Modified &&
                std::any_of(touched.cbegin(),touched.cend(),[&](int index) {
                    return rowKey.contains(schema.columns[index].name);
                })) fail("通过表数据页修改 Holodesk Rowkey 可能覆盖其他行。请先迁移键值。");
            const bool transwarp=usesTranswarpWarehouse(p.driver);
            for (const auto index:change.defaulted)
                if ((!databricks && !transwarp && !isInterSystems(p.driver) && !isH2Family(p.driver) && p.driver!=K::HsqlDb && p.driver!=K::Derby && !usesVerifiedJdbcBaseTables(p.driver) && !isSpanner(p.driver) && p.driver!=K::Vertica && p.driver!=K::Teradata && p.driver!=K::Exasol && p.driver!=K::GBase8a && p.driver!=K::Phoenix && p.driver!=K::KwDb && !usesInformixObjectCatalog(p.driver)) || change.state!=DataRowState::Modified || !change.touched.contains(index) ||
                    schema.columns.value(index).defaultExpression.isEmpty())
                    fail("待提交行的默认值选项无效。");
            if (databricks)
                for (const auto index:touched)
                    if (schema.columns[index].type.contains('<'))
                        fail("结构、数组和映射字段请使用 Databricks SQL 修改。");
            if(change.state!=DataRowState::Inserted && !versioned) {
                QVector<QVariant> args;
                auto where = keyWhere(schema,change.original,args,p.driver,change.version);
                const auto lock = sqlServer ? " WITH (UPDLOCK, HOLDLOCK)" : "";
                const QString rowLock = p.driver==K::Snowflake
                    ? (schema.node.tableProperties.value("snowflakeHybrid").toBool() ? " FOR UPDATE NOWAIT" : "")
                    : (p.driver==K::Cloudberry || p.driver==K::Doltgres || p.driver==K::Redshift) ? "" :
                    (usesVerifiedJdbcBaseTables(p.driver) || usesOracleSql(p.driver) || usesSchemaOnlyJdbc(p.driver) || usesPostgresJdbcBindings(p.driver))
                    ? " FOR UPDATE NOWAIT" : p.driver == K::Firebird ? " WITH LOCK" : p.driver == K::Db2 ? " WITH RS USE AND KEEP UPDATE LOCKS"
                    : (usesNativePostgres(p.driver) || p.driver==K::KwDb || (isMySqlFamily(p.driver) && p.driver != K::Dolt) ||
                        isH2Family(p.driver)) ? " FOR UPDATE" : "";
                auto sql = "SELECT " + cols.join(", ") + " FROM " + table + lock + " WHERE " + where + rowLock;
                QueryLimits limit;limit.maxRows=2;auto current=check(*db,sql,args,cancel,limit);
                if(current.truncated || current.cellTruncated || current.rows.size()!=1)fail("记录已被删除或无法唯一定位；本批修改未提交");
                if(current.rows[0].size()!=change.original.size())fail("原始行不完整");
                for(int i=0;i<current.rows[0].size();++i)
                    if(!equalValue(current.rows[0][i],change.original[i]))
                        fail("记录已被其他会话修改；请重新加载后核对");
            }
            if (p.driver==K::Phoenix && change.state==DataRowState::Modified &&
                std::any_of(touched.cbegin(),touched.cend(),[&](int field){return schema.columns[field].primaryKey>0;}))
                fail("Phoenix 行键在记录创建后固定。");
            if ((p.driver==K::Ignite3 || p.driver==K::Ignite2) && change.state==DataRowState::Modified &&
                std::any_of(touched.cbegin(),touched.cend(),[&](int field){return schema.columns[field].primaryKey>0;}))
                fail("Ignite 数据页不能更新现有主键值。");
            if (p.driver==K::GBase8a && change.state==DataRowState::Modified &&
                std::any_of(touched.cbegin(),touched.cend(),[&](int field){return schema.columns[field].primaryKey>0;}))
                fail("GBase 8a 全局 HASH 主键值不可更新。");
            if (isSpanner(p.driver) && change.state==DataRowState::Modified &&
                std::any_of(touched.cbegin(),touched.cend(),[&](int field){return schema.columns[field].primaryKey>0;}))
                fail("Spanner 不能在 UPDATE 中修改主键。");
            if (p.driver==K::Redshift) {
                // Redshift does not enforce declared primary keys. The table
                // transaction holds the write lock and verifies actual rows.
                const auto keys=primaryKeyColumns(schema);
                if (change.state==DataRowState::Modified &&
                    std::any_of(keys.cbegin(),keys.cend(),[&](int field){return touched.contains(field);}))
                    fail("Redshift 主键字段请通过原生 SQL 修改。");
                if (change.state==DataRowState::Inserted) {
                    const bool generatedKey=std::any_of(keys.cbegin(),keys.cend(),[&](int field) {
                        return schema.columns[field].autoIncrement && !touched.contains(field);
                    });
                    if (!generatedKey) {
                        if (std::any_of(keys.cbegin(),keys.cend(),[&](int field){return !touched.contains(field);}))
                            fail("新增记录需要填写 Redshift 主键字段。");
                        QVector<QVariant> parameters;
                        const auto condition=keyWhere(schema,change.values,parameters,p.driver);
                        const auto existing=check(*db,"SELECT 1 FROM "+table+" WHERE "+condition+" LIMIT 1",
                                                  parameters,cancel,{2,8192,1024});
                        if (!existing.rows.isEmpty()) fail("Redshift 已有相同的主键值，本批修改未提交。");
                    }
                }
            }
            QVector<QVariant> args;QString sql;
            const auto output = sqlServer
                ? QString(" OUTPUT %1 INTO #quesail_edit_rows").arg(writes + 1) : QString{};
            if (p.driver==K::Phoenix && (change.state==DataRowState::Inserted || change.state==DataRowState::Modified)) {
                const auto keys=primaryKeyColumns(schema);
                if (change.state==DataRowState::Inserted) {
                    for (const auto key:keys)
                        if (!touched.contains(key) || (!schema.columns[key].nullable && isNull(change.values[key])))
                            fail("新增 Phoenix 记录时请填写完整行键。");
                    requirePhoenixNewRow(*db,connection,currentSchema,change.values,cancel);
                } else {
                    if (touched.isEmpty()) continue;
                    for (const auto key:keys) touched<<key;
                }
                QStringList fields,values;
                for (const auto index:touched) {
                    const auto& column=schema.columns[index];
                    fields<<cols[index];
                    const auto& value=change.state==DataRowState::Modified && column.primaryKey
                        ? change.original[index] : change.values[index];
                    if (change.defaulted.contains(index)) {
                        const auto& initial=currentSchema.columns[index].defaultExpression;
                        const auto bytes=initial.toUtf8();
                        std::string error;
                        if (!sql::isSingleStatement(std::string_view(bytes.constData(),bytes.size()),scriptDialect(p.driver),error))
                            fail("Phoenix 字段默认值无法用于更新。");
                        values<<initial;
                    } else {
                        values<<phoenixScalarSql(value,column.type);
                    }
                }
                sql="UPSERT INTO "+table+" ("+fields.join(", ")+") VALUES ("+values.join(", ")+")";
            } else if(change.state==DataRowState::Inserted) {
                if (p.driver==K::Ignite2)
                    for (const auto key:primaryKeyColumns(schema))
                        if (!touched.contains(key) || isNull(change.values[key])) fail("新增 Ignite 2 记录需要填写完整主键。");
                QStringList fields,values;for(int index:touched){fields<<cols[index];values<<bindColumn(args,change.values[index],p.driver,schema.columns[index]);}
                if (p.driver == K::GoldenDb) {
                    for (const auto& key : schema.goldenDbShardKeys) {
                        const auto index = dataColumn(schema,key);
                        if (!touched.contains(index) && schema.columns[index].autoIncrement) continue;
                        if (!touched.contains(index) || isNull(change.values[index]))
                            fail("新增记录必须填写非空分表键。");
                    }
                }
                if (p.driver == K::TdSql && !schema.tdSqlShardKey.isEmpty()) {
                    const auto key = dataColumn(schema,schema.tdSqlShardKey);
                    const auto& field = schema.columns[key];
                    if (!touched.contains(key)) {
                        if (!field.autoIncrement) fail("新增记录必须填写分表键。");
                        fields << cols[key];
                        values << "NULL";
                    } else if (isNull(change.values[key]) && !field.autoIncrement)
                        fail("分表键不能为 NULL。");
                }
                if (p.driver == K::TdSql && fields.isEmpty()) {
                    const auto key = primaryKeyColumns(schema).front();
                    fields << cols[key];
                    values << "DEFAULT";
                }
                if (fields.isEmpty() && (p.driver==K::Derby || p.driver==K::Ignite3)) {
                    fields<<cols.front();
                    values<<"DEFAULT";
                }
                if (fields.isEmpty() && (usesVerifiedJdbcBaseTables(p.driver) || usesOracleSql(p.driver) || usesSchemaOnlyJdbc(p.driver) || p.driver == K::Db2 ||
                    (p.driver==K::Snowflake || isSpanner(p.driver) || p.driver==K::Vertica || p.driver==K::Teradata || p.driver==K::Exasol || p.driver==K::GBase8a || databricks))) {
                    for (int i = 0; i < schema.columns.size(); ++i) {
                        const auto& column = schema.columns[i];
                        if (column.protectedReason.isEmpty() && column.generatedExpression.isEmpty()) {
                            fields << cols[i];
                            values << "DEFAULT";
                            break;
                        }
                    }
                    if (fields.isEmpty())
                        fail("当前表没有可填写的普通字段");
                }
                if (transwarp && fields.isEmpty()) fail("请填写至少一个字段再新增记录。");
                for (const auto& key:rowKey) {
                    const auto position=dataColumn(schema,key);
                    if (!touched.contains(position) || isNull(change.values[position]))
                        fail("新增 Holodesk 记录需要填写所有 Rowkey 字段。");
                }
                sql = "INSERT INTO " + table;
                if (fields.isEmpty() && usesInformixObjectCatalog(p.driver))
                    fail("Informix 新增行请填写至少一个字段值。");
                if (fields.isEmpty())
                    sql += output + (isMySqlFamily(p.driver) ? " () VALUES ()" : " DEFAULT VALUES");
                else if (p.driver==K::Snowflake && !touched.isEmpty())
                    sql += " ("+fields.join(", ")+") SELECT "+values.join(", ");
                else
                    sql += " (" + fields.join(", ") + ")" + output + " VALUES (" + values.join(", ") + ")";
            } else if(change.state==DataRowState::Modified) {
                if (touched.isEmpty()) continue;
                QStringList fields;
                for (const auto index:touched) fields<<cols[index]+" = "+
                    (change.defaulted.contains(index) ? ((transwarp || p.driver==K::GBase8a || isInterSystems(p.driver) || usesInformixObjectCatalog(p.driver)) ? "("+currentSchema.columns[index].defaultExpression+")" :
                        p.driver==K::Teradata ? "DEFAULT("+cols[index]+")" : QString("DEFAULT")) :
                        bindColumn(args,change.values[index],p.driver,schema.columns[index]));
                if (p.driver == K::GoldenDb && std::any_of(touched.cbegin(), touched.cend(), [&](int field) {
                        return schema.goldenDbShardKeys.contains(schema.columns.value(field).name);
                    }))
                    fail("请通过原生 SQL 迁移 GoldenDB 分表键。");
                if (p.driver == K::GoldenDb && !schema.goldenDbPlacement.isEmpty() && schema.goldenDbShardKeys.isEmpty())
                    fail("此表采用高级分布方式，请通过原生 SQL 修改记录。");
                if (p.driver == K::TdSql && !schema.tdSqlShardKey.isEmpty() &&
                    touched.contains(dataColumn(schema,schema.tdSqlShardKey)))
                    fail("TDSQL 分表键不能更新。");
                sql="UPDATE "+table+" SET "+fields.join(", ")+output+" WHERE "+keyWhere(schema,change.original,args,p.driver,change.version);
            } else if(change.state==DataRowState::Deleted) {
                sql=QString(p.driver==K::ArgoDb ? "DELETE FROM TABLE " : "DELETE FROM ")+table+output+
                    " WHERE "+keyWhere(schema,change.original,args,p.driver,change.version);
            }
            else fail("行状态无效");
            // PostgreSQL tests the row version in the same statement that takes
            // the row lock. A concurrent update produces a zero-row write and
            // the entire transaction is rolled back.
            if (versioned && change.state != DataRowState::Inserted) {
                if (change.version.isEmpty())
                    fail("缺少行版本；请重新加载后核对");
                sql += " AND xmin::text = " + bind(args, change.version, p.driver);
            }
            if ((p.driver==K::HsqlDb || p.driver==K::Ignite3 || p.driver==K::Ignite2 || (p.driver==K::Snowflake &&
                !schema.node.tableProperties.value("snowflakeHybrid").toBool())) && change.state!=DataRowState::Inserted) {
                for (int field=0;field<schema.columns.size();++field) {
                    const auto& value=change.original[field];
                    if (isNull(value)) sql+=" AND "+cols[field]+" IS NULL";
                    else sql+=" AND "+cols[field]+" IS NOT DISTINCT FROM "+bindColumn(args,value,p.driver,schema.columns[field]);
                }
            }
            if (usesTranswarpWarehouse(p.driver) && change.state!=DataRowState::Inserted) {
                for (int column=0;column<cols.size();++column) {
                    const auto& original=change.original[column];
                    sql+=" AND "+cols[column];
                    if (isNull(original)) sql+=" IS NULL";
                    else sql+=" = "+bindColumn(args,original,p.driver,schema.columns[column]);
                }
            }
            if (sqlServer) {
                const auto result = db->executeDefinition(sql, {}, cancel, args);
                if (result.cancelled || cancel->load())
                    fail("操作已停止");
                if (!result.error.isEmpty())
                    fail(result.error);
            } else if (const auto result = check(*db,sql,args,cancel); result.affectedRows!=1) {
                if (versioned && change.state != DataRowState::Inserted && result.affectedRows == 0)
                    fail("记录已被其他会话删除或修改；请重新加载后核对");
                fail("写入影响行数不是 1；本批修改已取消");
            }
            ++writes;
            if(change.state==DataRowState::Inserted)++out.inserted;else if(change.state==DataRowState::Modified)++out.updated;else ++out.deleted;
        }
        if (sqlServer) {
            // Triggers and NOCOUNT can change the ODBC row count. The output
            // table's primary key ensures each write contributes at most one row.
            const auto counted = check(*db, "SELECT COUNT_BIG(*) FROM #quesail_edit_rows", {}, cancel);
            if (counted.rows.size() != 1 || counted.rows.first().value(0).toInt() != writes)
                fail("SQL Server 未能确认每次写入恰好影响一行；本批修改已取消");
        }
        committing=true;finishEditTransaction(*db,p.driver,TransactionAction::Commit,cancel);transaction=false;
    } catch(const std::exception& e) {
        out.error=QString::fromUtf8(e.what());out.cancelled=cancel->load();
        if(transaction && db){try{finishEditTransaction(*db,p.driver,TransactionAction::Rollback,cancellation());out.rolledBack=true;}catch(...){db.reset();if(!committing)out.rolledBack=true;}}
        out.commitUnknown=committing && !out.rolledBack;out.inserted=out.updated=out.deleted=0;
    }
    return out;
}

QString clickHouseTypedFilterExpression(const QString& columnType,
                                        const QString& placeholderSql,
                                        const QString& typePlaceholderSql) {
    QString base = columnType.trimmed();
    bool nullable = false;
    while (base.startsWith(QStringLiteral("Nullable("), Qt::CaseInsensitive) ||
           base.startsWith(QStringLiteral("LowCardinality("), Qt::CaseInsensitive)) {
        if (base.startsWith(QStringLiteral("Nullable("), Qt::CaseInsensitive)) {
            nullable = true;
            base = base.mid(9);
        } else {
            base = base.mid(15);
        }
        if (base.endsWith(QLatin1Char(')')))
            base.chop(1);
        base = base.trimmed();
    }
    if (base.compare(QStringLiteral("Float32"), Qt::CaseInsensitive) == 0) {
        return nullable
            ? QStringLiteral("CAST(toFloat32OrNull(%1), %2)").arg(placeholderSql, typePlaceholderSql)
            : QStringLiteral("toFloat32(%1)").arg(placeholderSql);
    }
    return QStringLiteral("CAST(%1, %2)").arg(placeholderSql, typePlaceholderSql);
}

QString buildTableSelectQuerySql(DatabaseKind driver, const CatalogNode &node,
                                 const QString &filterExpression, int limit) {
    ConnectionProfile profile;
    profile.driver = driver;
    profile.database = node.database;
    const QString qualified = tableQualifiedName(profile, node);
    const int capped = qBound(1, limit, 10000);
    const QString trimmedFilter = filterExpression.trimmed();
    const QString whereClause = trimmedFilter.isEmpty()
        ? QString{}
        : QStringLiteral(" WHERE (") + trimmedFilter + QLatin1Char(')');

    if (driver == DatabaseKind::SQLServer) {
        return QStringLiteral("SELECT TOP (%1) * FROM %2%3")
            .arg(capped)
            .arg(qualified, whereClause);
    }
    if (usesOracleSql(driver) || driver == DatabaseKind::YashanDb ||
        driver == DatabaseKind::Dameng || driver == DatabaseKind::Db2 ||
        driver == DatabaseKind::Derby || driver == DatabaseKind::Firebird) {
        return QStringLiteral("SELECT * FROM %1%2 FETCH FIRST %3 ROWS ONLY")
            .arg(qualified, whereClause)
            .arg(capped);
    }
    return QStringLiteral("SELECT * FROM %1%2 LIMIT %3")
        .arg(qualified, whereClause)
        .arg(capped);
}

QString formatBinaryUuidWhereLiteral(const QVariant &value, const QString &columnType, DatabaseKind kind) {
    QByteArray raw;
    if (value.userType() == QMetaType::QByteArray) {
        raw = value.toByteArray();
    } else if (value.userType() == QMetaType::QUuid) {
        raw = value.toUuid().toRfc4122();
    } else {
        QString text = value.toString().trimmed();
        if (text.startsWith(QStringLiteral("0x"), Qt::CaseInsensitive))
            text = text.mid(2);
        else if (text.startsWith(QStringLiteral("\\x"), Qt::CaseInsensitive))
            text = text.mid(2);
        const QUuid parsedUuid(text);
        if (!parsedUuid.isNull()) {
            raw = parsedUuid.toRfc4122();
        } else {
            QString hex = text;
            hex.remove(QLatin1Char('-'));
            static const QRegularExpression hexRe(QStringLiteral("\\A[0-9A-Fa-f]{32}\\z"));
            if (hexRe.match(hex).hasMatch())
                raw = QByteArray::fromHex(hex.toLatin1());
        }
    }
    if (raw.size() != 16) {
        Q_UNUSED(columnType);
        return {};
    }
    const QString upperHex = QString::fromLatin1(raw.toHex().toUpper());
    if (usesNativePostgres(kind) || usesGaussWireCatalog(kind) || usesPostgresJdbcBindings(kind))
        return QStringLiteral("'\\x%1'::bytea").arg(upperHex.toLower());
    if (kind == DatabaseKind::SQLServer)
        return QStringLiteral("0x%1").arg(upperHex);
    return QStringLiteral("X'%1'").arg(upperHex);
}

bool isUuidColumnType(const QString &columnType) {
    const QString upper = columnType.trimmed().toUpper();
    if (upper.isEmpty())
        return false;
    const QString base = upper.section(QLatin1Char('('), 0, 0).trimmed();
    if (base == QLatin1String("UUID") || base == QLatin1String("UNIQUEIDENTIFIER") ||
        base == QLatin1String("GUID") || base == QLatin1String("SYS.UUID") ||
        upper.startsWith(QLatin1String("UUID"))) {
        return true;
    }
    return upper == QLatin1String("RAW(16)") || upper == QLatin1String("SYS.RAW(16)") ||
           upper == QLatin1String("BINARY(16)") || upper == QLatin1String("VARBINARY(16)");
}

QString formatUuidPrimaryKeyPredicate(const TableColumn &column, const QVariant &value, DatabaseKind kind) {
    const QString colId = quoteIdentifier(column.name, kind);
    if (isNull(value))
        return colId + QStringLiteral(" IS NULL");

    if (value.userType() == QMetaType::QByteArray) {
        const QString lit = formatBinaryUuidWhereLiteral(value, column.type, kind);
        if (!lit.isEmpty())
            return colId + QStringLiteral(" = ") + lit;
        const QString hex = QString::fromLatin1(value.toByteArray().toHex().toUpper());
        if (usesOracleSql(kind) || kind == DatabaseKind::YashanDb)
            return colId + QStringLiteral(" = HEXTORAW('") + hex + QStringLiteral("')");
        if (kind == DatabaseKind::SQLServer)
            return colId + QStringLiteral(" = 0x") + hex;
        if (usesPostgresResultValues(kind))
            return colId + QStringLiteral(" = '\\x") + hex.toLower() + QStringLiteral("'::bytea");
        return colId + QStringLiteral(" = X'") + hex + QLatin1Char('\'');
    }

    QString raw = value.userType() == QMetaType::QUuid
        ? value.toUuid().toString(QUuid::WithoutBraces)
        : value.toString().trimmed();
    const QUuid uuid = QUuid::fromString(raw);
    if (!uuid.isNull()) {
        const QString canonical = uuid.toString(QUuid::WithoutBraces).toLower();
        QString hex32 = canonical;
        hex32.remove(QLatin1Char('-'));
        if (usesPostgresResultValues(kind))
            return colId + QStringLiteral(" = '%1'::uuid").arg(canonical);
        if (kind == DatabaseKind::SQLServer)
            return colId + QStringLiteral(" = CAST('%1' AS UNIQUEIDENTIFIER)").arg(canonical);
        const QString upperType = column.type.trimmed().toUpper();
        if ((usesOracleSql(kind) || kind == DatabaseKind::YashanDb) && upperType.contains(QLatin1String("RAW")))
            return colId + QStringLiteral(" = HEXTORAW('%1')").arg(hex32.toUpper());
        if (isMySqlFamily(kind) && upperType.contains(QLatin1String("BINARY")))
            return colId + QStringLiteral(" = X'%1'").arg(hex32.toUpper());
        return colId + QStringLiteral(" = '%1'").arg(canonical);
    }

    QString escaped = raw;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return colId + QStringLiteral(" = '") + escaped + QLatin1Char('\'');
}

bool isOracleUnsupportedObjectColumnType(const QString &typeName) {
    const QString upper = typeName.trimmed().section(QLatin1Char('('), 0, 0).trimmed().toUpper();
    if (upper.isEmpty())
        return false;
    static const QSet<QString> objectTypes{
        QStringLiteral("SDO_GEOMETRY"), QStringLiteral("MDSYS.SDO_GEOMETRY"),
        QStringLiteral("SDO_TOPO_GEOMETRY"), QStringLiteral("MDSYS.SDO_TOPO_GEOMETRY"),
        QStringLiteral("SDO_GEORASTER"), QStringLiteral("MDSYS.SDO_GEORASTER"),
        QStringLiteral("ST_GEOMETRY"), QStringLiteral("SDE.ST_GEOMETRY"),
        QStringLiteral("XMLTYPE"), QStringLiteral("SYS.XMLTYPE"),
        QStringLiteral("ANYDATA"), QStringLiteral("SYS.ANYDATA")
    };
    return objectTypes.contains(upper);
}

QString oracleSafeSelectColumnExpression(const TableColumn &column, DatabaseKind kind) {
    const QString quoted = quoteIdentifier(column.name, kind);
    if ((usesOracleSql(kind) || kind == DatabaseKind::YashanDb) &&
        isOracleUnsupportedObjectColumnType(column.type)) {
        QString tag = column.type.trimmed().left(64);
        tag.replace(QLatin1Char('\''), QStringLiteral("''"));
        return QStringLiteral("CASE WHEN %1 IS NULL THEN NULL ELSE '<%2>' END AS %1").arg(quoted, tag);
    }
    return quoted;
}

RowDeleteSafetyCheck validateRowDeleteSafety(DatabaseKind kind, const TableDefinition &schema,
                                             const DataRowChange &change, bool hasTruncatedCells) {
    RowDeleteSafetyCheck check;
    if (schema.columns.isEmpty() || change.original.size() != schema.columns.size()) {
        check.error = QStringLiteral("缺少完整的原始行数据，已阻止危险删除。");
        return check;
    }
    const QVector<int> pks = primaryKeyColumns(schema);
    if (!pks.isEmpty()) {
        for (int idx : pks) {
            if (idx < 0 || idx >= change.original.size() || isNull(change.original.at(idx))) {
                check.error = QStringLiteral("主键字段值为 NULL 或缺失，无法唯一定位待删行。");
                return check;
            }
        }
        check.allowed = true;
        check.identifyingColumns = pks;
        return check;
    }
    if (hasTruncatedCells) {
        check.error = QStringLiteral("无主键表包含截断单元格，无法精确匹配单行；请重新读取完整字段或使用 SQL 删除。");
        return check;
    }
    if (schema.columns.size() > 64) {
        check.error = QStringLiteral("无主键宽表超过精确整行匹配上限，请添加主键或使用原生 SQL 删除。");
        return check;
    }
    Q_UNUSED(kind);
    check.identifyingColumns.reserve(schema.columns.size());
    for (int i = 0; i < schema.columns.size(); ++i)
        check.identifyingColumns.push_back(i);
    check.allowed = true;
    return check;
}

QString buildSafeRowDeleteSql(DatabaseKind kind, const TableDefinition &schema,
                              const DataRowChange &change, bool hasTruncatedCells) {
    const RowDeleteSafetyCheck check = validateRowDeleteSafety(kind, schema, change, hasTruncatedCells);
    if (!check.allowed)
        fail(check.error);

    ConnectionProfile profile;
    profile.driver = kind;
    const QString target = tableQualifiedName(profile, schema.node);
    QStringList terms;
    terms.reserve(check.identifyingColumns.size());
    for (int colIdx : check.identifyingColumns) {
        const auto &col = schema.columns.at(colIdx);
        const auto &val = change.original.at(colIdx);
        const QString colId = quoteIdentifier(col.name, kind);
        if (isNull(val)) {
            terms << colId + QStringLiteral(" IS NULL");
        } else if (isUuidColumnType(col.type) || val.userType() == QMetaType::QByteArray ||
                   val.userType() == QMetaType::QUuid) {
            terms << formatUuidPrimaryKeyPredicate(col, val, kind);
        } else if (val.userType() == QMetaType::Int || val.userType() == QMetaType::UInt ||
                   val.userType() == QMetaType::LongLong || val.userType() == QMetaType::ULongLong ||
                   val.userType() == QMetaType::Double) {
            terms << colId + QStringLiteral(" = ") + val.toString();
        } else {
            QString text = val.toString();
            text.replace(QLatin1Char('\''), QStringLiteral("''"));
            terms << colId + QStringLiteral(" = '") + text + QLatin1Char('\'');
        }
    }
    if (kind == DatabaseKind::ClickHouse)
        return QStringLiteral("ALTER TABLE %1 DELETE WHERE %2").arg(target, terms.join(QStringLiteral(" AND ")));
    return QStringLiteral("DELETE FROM %1 WHERE %2").arg(target, terms.join(QStringLiteral(" AND ")));
}

QVector<DataSortTerm> defaultPrimaryKeyOrder(const TableDefinition &schema, TablePkSortPolicy policy) {
    if (policy == TablePkSortPolicy::None)
        return {};
    struct PkField {
        int ordinal = 0;
        int index = 0;
        QString name;
    };
    QVector<PkField> pks;
    for (int i = 0; i < schema.columns.size(); ++i) {
        const auto &col = schema.columns.at(i);
        if (col.primaryKey > 0)
            pks.push_back({col.primaryKey, i, col.name});
    }
    std::sort(pks.begin(), pks.end(), [](const PkField &a, const PkField &b) {
        return a.ordinal == b.ordinal ? a.index < b.index : a.ordinal < b.ordinal;
    });
    QVector<DataSortTerm> out;
    out.reserve(pks.size());
    const bool desc = (policy == TablePkSortPolicy::Descending);
    for (const auto &pk : pks)
        out.push_back({pk.name, desc});
    return out;
}

QVector<DataSortTerm> normalizeDataSortTerms(const QVector<DataSortTerm> &terms, int maxTerms) {
    const int limit = std::clamp(maxTerms, 1, maxDataSortTerms);
    QVector<DataSortTerm> out;
    QHash<QString, int> seenIndex;
    for (const auto &term : terms) {
        const QString col = term.column.trimmed();
        if (col.isEmpty())
            continue;
        const QString key = col.toCaseFolded();
        const auto it = seenIndex.constFind(key);
        if (it != seenIndex.cend()) {
            out[*it].descending = term.descending;
            continue;
        }
        if (out.size() >= limit)
            continue;
        seenIndex.insert(key, out.size());
        out.push_back({col, term.descending});
    }
    return out;
}

QString buildRevertRowUpdateSql(DatabaseKind kind, const TableDefinition &schema,
                                const DataRowChange &savedChange) {
    if (savedChange.state != DataRowState::Modified || savedChange.touched.isEmpty() ||
        savedChange.original.size() != schema.columns.size()) {
        return {};
    }
    const QVector<int> pks = primaryKeyColumns(schema);
    if (pks.isEmpty())
        return {};

    QVector<int> touchedSorted = savedChange.touched.values().toVector();
    std::sort(touchedSorted.begin(), touchedSorted.end());

    auto formatScalarOrUuidValue = [&](const TableColumn &col, const QVariant &v) -> QString {
        if (isNull(v))
            return QStringLiteral("NULL");
        if (isUuidColumnType(col.type) || v.userType() == QMetaType::QByteArray || v.userType() == QMetaType::QUuid) {
            const QString pred = formatUuidPrimaryKeyPredicate(col, v, kind);
            const int eq = pred.indexOf(QStringLiteral(" = "));
            return eq >= 0 ? pred.mid(eq + 3) : pred;
        }
        if (v.userType() == QMetaType::Int || v.userType() == QMetaType::UInt ||
            v.userType() == QMetaType::LongLong || v.userType() == QMetaType::ULongLong ||
            v.userType() == QMetaType::Double) {
            return v.toString();
        }
        QString text = v.toString();
        text.replace(QLatin1Char('\''), QStringLiteral("''"));
        return QLatin1Char('\'') + text + QLatin1Char('\'');
    };

    QStringList setClauses;
    for (int colIdx : touchedSorted) {
        if (colIdx < 0 || colIdx >= schema.columns.size())
            continue;
        const auto &col = schema.columns.at(colIdx);
        setClauses.append(quoteIdentifier(col.name, kind) + QStringLiteral(" = ") +
                          formatScalarOrUuidValue(col, savedChange.original.at(colIdx)));
    }
    if (setClauses.isEmpty())
        return {};

    QStringList whereClauses;
    for (int pkIdx : pks) {
        if (pkIdx < 0 || pkIdx >= schema.columns.size())
            return {};
        const auto &col = schema.columns.at(pkIdx);
        const QVariant pkVal = (pkIdx < savedChange.values.size() && savedChange.values.at(pkIdx).isValid())
            ? savedChange.values.at(pkIdx)
            : savedChange.original.at(pkIdx);
        if (isNull(pkVal))
            return {};
        if (isUuidColumnType(col.type) || pkVal.userType() == QMetaType::QByteArray ||
            pkVal.userType() == QMetaType::QUuid) {
            whereClauses.append(formatUuidPrimaryKeyPredicate(col, pkVal, kind));
        } else {
            whereClauses.append(quoteIdentifier(col.name, kind) + QStringLiteral(" = ") +
                                formatScalarOrUuidValue(col, pkVal));
        }
    }

    ConnectionProfile profile;
    profile.driver = kind;
    return QStringLiteral("UPDATE %1 SET %2 WHERE %3")
        .arg(tableQualifiedName(profile, schema.node),
             setClauses.join(QStringLiteral(", ")),
             whereClauses.join(QStringLiteral(" AND ")));
}

QString formatQualifiedPreviewTableName(DatabaseKind kind, const CatalogNode &node) {
    if (node.object.trimmed().isEmpty())
        return {};
    ConnectionProfile profile;
    profile.driver = kind;
    profile.database = node.database;
    return tableQualifiedName(profile, node);
}

namespace {

QString stripSqlLiteralsAndCommentsForScan(const QString &sql) {
    QString out;
    out.reserve(sql.size());
    const int n = sql.size();
    bool inSingle = false;
    bool inLineComment = false;
    bool inBlockComment = false;
    for (int i = 0; i < n; ++i) {
        const QChar c = sql.at(i);
        const QChar next = (i + 1 < n) ? sql.at(i + 1) : QChar();
        if (inLineComment) {
            if (c == QLatin1Char('\n')) {
                inLineComment = false;
                out.append(QLatin1Char('\n'));
            }
            continue;
        }
        if (inBlockComment) {
            if (c == QLatin1Char('*') && next == QLatin1Char('/')) {
                inBlockComment = false;
                ++i;
                out.append(QLatin1Char(' '));
            }
            continue;
        }
        if (inSingle) {
            if (c == QLatin1Char('\'')) {
                if (next == QLatin1Char('\''))
                    ++i;
                else
                    inSingle = false;
            }
            continue;
        }
        if (c == QLatin1Char('-') && next == QLatin1Char('-')) {
            inLineComment = true;
            ++i;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (c == QLatin1Char('/') && next == QLatin1Char('*')) {
            inBlockComment = true;
            ++i;
            out.append(QLatin1Char(' '));
            continue;
        }
        if (c == QLatin1Char('\'')) {
            inSingle = true;
            out.append(QLatin1Char(' '));
            continue;
        }
        out.append(c);
    }
    return out;
}

} // namespace

bool containsScriptVariableDeclarations(DatabaseKind kind, const QString &sql) {
    const QString cleaned = stripSqlLiteralsAndCommentsForScan(sql);
    if (cleaned.trimmed().isEmpty())
        return false;
    if (kind == DatabaseKind::SQLServer) {
        static const QRegularExpression tsqlDeclareRe(
            QStringLiteral("\\bDECLARE\\s+@[A-Za-z_][A-Za-z0-9_]*\\b"),
            QRegularExpression::CaseInsensitiveOption);
        return tsqlDeclareRe.match(cleaned).hasMatch();
    }
    if (isMySqlFamily(kind)) {
        static const QRegularExpression mysqlVarRe(
            QStringLiteral("(?:\\bSET\\s+@[A-Za-z_][A-Za-z0-9_]*\\s*:?=|\\bDECLARE\\s+[A-Za-z_][A-Za-z0-9_]*\\b)"),
            QRegularExpression::CaseInsensitiveOption);
        return mysqlVarRe.match(cleaned).hasMatch();
    }
    if (usesPostgresCompatibleSql(kind) || usesOracleSql(kind)) {
        static const QRegularExpression blockDeclareRe(
            QStringLiteral("\\bDECLARE\\b[\\s\\S]*\\bBEGIN\\b"),
            QRegularExpression::CaseInsensitiveOption);
        return blockDeclareRe.match(cleaned).hasMatch();
    }
    return false;
}

bool canInlineEditQueryResult(DatabaseKind kind, const QString &sql, int resultSetCount,
                              QString *reason) {
    if (resultSetCount > 1) {
        if (reason) {
            *reason = QStringLiteral(
                "Multi-statement batch returned multiple result sets; open the table directly or run a single SELECT to edit rows inline.");
        }
        return false;
    }
    if (containsScriptVariableDeclarations(kind, sql)) {
        if (reason) {
            *reason = QStringLiteral(
                "Query depends on script variable declarations; inline cell editing via partial re-execution is disabled to avoid undeclared-variable errors.");
        }
        return false;
    }
    return true;
}

QString formatSqlServerDateTimeKeyPredicate(const QString &quotedColumn,
                                          const QString &isoTimestamp,
                                          const QString &columnType) {
    const QString col = quotedColumn.trimmed();
    const QString ts = isoTimestamp.trimmed();
    if (col.isEmpty() || ts.isEmpty())
        return {};
    const QString escapedTs = QString(ts).replace(QLatin1Char('\''), QStringLiteral("''"));
    const QString upType = columnType.trimmed().toUpper();
    QString castType = QStringLiteral("DATETIME");
    if (upType.startsWith(QLatin1String("DATETIME2")))
        castType = QStringLiteral("DATETIME2");
    else if (upType.startsWith(QLatin1String("DATETIMEOFFSET")))
        castType = QStringLiteral("DATETIMEOFFSET");
    else if (upType.startsWith(QLatin1String("SMALLDATETIME")))
        castType = QStringLiteral("SMALLDATETIME");
    return QStringLiteral("%1 = CAST('%2' AS %3)").arg(col, escapedTs, castType);
}

QString diagnoseQueryResultNotEditableReason(bool hasSingleSourceTable,
                                             bool hasPrimaryKeyOrRowId,
                                             bool isReadOnlyConnection,
                                             bool hasAggregatesOrJoins) {
    if (isReadOnlyConnection)
        return QStringLiteral("Connection is configured in read-only mode.");
    if (hasAggregatesOrJoins)
        return QStringLiteral("Query contains JOIN, GROUP BY, or aggregate expressions; results are read-only.");
    if (!hasSingleSourceTable)
        return QStringLiteral("Result columns could not be resolved to a single base table.");
    if (!hasPrimaryKeyOrRowId)
        return QStringLiteral("Target table has no primary key or unique row identifier for safe row updates.");
    return {};
}

QString buildPartitionedTablePreviewSql(DatabaseKind kind,
                                        const CatalogNode &table,
                                        const QString &initialWhereFilter,
                                        int limit) {
    const QString qualified = formatQualifiedPreviewTableName(kind, table);
    if (qualified.isEmpty())
        return {};
    const int capped = qBound(1, limit, 10000);
    QString where = initialWhereFilter.trimmed();
    while (where.endsWith(QLatin1Char(';')))
        where.chop(1);
    where = where.trimmed();
    if (where.contains(QLatin1Char(';')))
        return {};

    const QString whereClause = where.isEmpty() ? QString() : QStringLiteral(" WHERE %1").arg(where);
    if (kind == DatabaseKind::SQLServer)
        return QStringLiteral("SELECT TOP %1 * FROM %2%3").arg(capped).arg(qualified, whereClause);
    if (usesOracleSql(kind))
        return QStringLiteral("SELECT * FROM %1%2 FETCH FIRST %3 ROWS ONLY").arg(qualified, whereClause).arg(capped);
    return QStringLiteral("SELECT * FROM %1%2 LIMIT %3").arg(qualified, whereClause).arg(capped);
}

QStringList extractNamedBindParameters(DatabaseKind, const QString &sql) {
    QStringList names;
    QSet<QString> seen;
    const int n = sql.size();
    bool inSingle = false;
    bool inDouble = false;
    bool inLineComment = false;
    bool inBlockComment = false;

    auto isIdentStart = [](QChar ch) {
        return ch.isLetter() || ch == QLatin1Char('_');
    };
    auto isIdentChar = [](QChar ch) {
        return ch.isLetterOrNumber() || ch == QLatin1Char('_');
    };

    for (int i = 0; i < n; ++i) {
        const QChar c = sql.at(i);
        const QChar next = (i + 1 < n) ? sql.at(i + 1) : QChar();

        if (inLineComment) {
            if (c == QLatin1Char('\n'))
                inLineComment = false;
            continue;
        }
        if (inBlockComment) {
            if (c == QLatin1Char('*') && next == QLatin1Char('/')) {
                inBlockComment = false;
                ++i;
            }
            continue;
        }
        if (inSingle) {
            if (c == QLatin1Char('\'')) {
                if (next == QLatin1Char('\''))
                    ++i;
                else
                    inSingle = false;
            }
            continue;
        }
        if (inDouble) {
            if (c == QLatin1Char('"')) {
                if (next == QLatin1Char('"'))
                    ++i;
                else
                    inDouble = false;
            }
            continue;
        }

        if (c == QLatin1Char('-') && next == QLatin1Char('-')) {
            inLineComment = true;
            ++i;
            continue;
        }
        if (c == QLatin1Char('/') && next == QLatin1Char('*')) {
            inBlockComment = true;
            ++i;
            continue;
        }
        if (c == QLatin1Char('\'')) {
            inSingle = true;
            continue;
        }
        if (c == QLatin1Char('"')) {
            inDouble = true;
            continue;
        }

        if (c == QLatin1Char(':')) {
            if (next == QLatin1Char(':') || next == QLatin1Char('=')) {
                ++i;
                continue;
            }
            if (i > 0) {
                const QChar prev = sql.at(i - 1);
                // Snowflake/variant semi-structured JSON path traversal like col:field or parse_json(x):a:b
                if (prev.isLetterOrNumber() || prev == QLatin1Char('_') ||
                    prev == QLatin1Char(')') || prev == QLatin1Char(']') ||
                    prev == QLatin1Char('"') || prev == QLatin1Char(':')) {
                    continue;
                }
            }
            if (i + 1 < n && isIdentStart(next)) {
                int end = i + 2;
                while (end < n && isIdentChar(sql.at(end)))
                    ++end;
                const QString paramName = sql.mid(i + 1, end - (i + 1));
                const QString key = paramName.toLower();
                if (!seen.contains(key)) {
                    seen.insert(key);
                    names.append(paramName);
                }
                i = end - 1;
            }
        }
    }
    return names;
}

QStringList buildRowEditSuggestions(const QString &columnType,
                                    const QStringList &foreignKeySampleValues,
                                    const QString &filterPrefix,
                                    int maxSuggestions) {
    const int cap = qBound(1, maxSuggestions, 500);
    const QString needle = filterPrefix.trimmed();
    QStringList pool = parseEnumOrSetColumnValues(columnType);
    pool.append(foreignKeySampleValues);

    QStringList prefixMatches;
    QStringList substringMatches;
    QSet<QString> seen;
    for (const QString &raw : pool) {
        const QString item = raw.trimmed();
        if (item.isEmpty())
            continue;
        const QString key = item.toCaseFolded();
        if (seen.contains(key))
            continue;
        seen.insert(key);
        if (needle.isEmpty()) {
            prefixMatches.append(item);
        } else if (item.startsWith(needle, Qt::CaseInsensitive)) {
            prefixMatches.append(item);
        } else if (item.contains(needle, Qt::CaseInsensitive)) {
            substringMatches.append(item);
        }
    }

    QStringList result;
    result.reserve(qMin(cap, prefixMatches.size() + substringMatches.size()));
    for (const QString &s : prefixMatches) {
        if (result.size() >= cap)
            return result;
        result.append(s);
    }
    for (const QString &s : substringMatches) {
        if (result.size() >= cap)
            return result;
        result.append(s);
    }
    return result;
}

QString formatDataEditCellRhsSql(DatabaseKind,
                                 const CellEditValueSpec &spec,
                                 QString *errorReason) {
    if (spec.isRawSqlExpression) {
        const QString expr = spec.value.toString().trimmed();
        if (expr.isEmpty()) {
            if (errorReason)
                *errorReason = QStringLiteral("Raw SQL expression cannot be empty.");
            return {};
        }
        if (expr.contains(QLatin1Char(';')) ||
            expr.contains(QStringLiteral("--")) ||
            expr.contains(QStringLiteral("/*"))) {
            if (errorReason)
                *errorReason = QStringLiteral("Raw SQL expression cannot contain ';', '--', or block comments.");
            return {};
        }
        return expr;
    }

    if (!spec.value.isValid() || spec.value.isNull())
        return QStringLiteral("NULL");
    const int typeId = spec.value.userType();
    if (typeId == QMetaType::Bool)
        return spec.value.toBool() ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
    if (typeId == QMetaType::Int || typeId == QMetaType::LongLong ||
        typeId == QMetaType::UInt || typeId == QMetaType::ULongLong ||
        typeId == QMetaType::Double || typeId == QMetaType::Float) {
        return spec.value.toString();
    }
    QString esc = spec.value.toString();
    esc.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + esc + QLatin1Char('\'');
}

QString buildTablePartitionDataQuerySql(DatabaseKind kind,
                                        const CatalogNode &table,
                                        const QString &partitionName,
                                        int limit) {
    const QString partTrim = partitionName.trimmed();
    if (table.object.trimmed().isEmpty() || partTrim.isEmpty())
        return {};
    const int capped = qBound(1, limit, 10000);
    const QString qualTable = formatQualifiedPreviewTableName(kind, table);
    if (qualTable.isEmpty())
        return {};
    const QString qPart = quoteIdentifier(partTrim, kind);

    if (isMySqlFamily(kind)) {
        return QStringLiteral("SELECT * FROM %1 PARTITION (%2) LIMIT %3").arg(qualTable, qPart).arg(capped);
    }
    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng) {
        return QStringLiteral("SELECT * FROM %1 PARTITION (%2) FETCH FIRST %3 ROWS ONLY")
            .arg(qualTable, qPart)
            .arg(capped);
    }
    if (usesPostgresCompatibleSql(kind)) {
        CatalogNode childNode = table;
        childNode.object = partTrim;
        const QString qualChild = formatQualifiedPreviewTableName(kind, childNode);
        return QStringLiteral("SELECT * FROM %1 LIMIT %2").arg(qualChild).arg(capped);
    }
    return {};
}

QString buildSafeSelectRowCountSql(DatabaseKind kind,
                                   const QString &selectSql,
                                   QString *blockedReason) {
    QString cleaned = selectSql.trimmed();
    while (cleaned.endsWith(QLatin1Char(';')))
        cleaned.chop(1);
    cleaned = cleaned.trimmed();
    if (cleaned.isEmpty()) {
        if (blockedReason) *blockedReason = QStringLiteral("SQL statement is empty.");
        return {};
    }

    static const QRegularExpression selectOrWithRe(
        QStringLiteral("\\A(?:SELECT|WITH)\\b"), QRegularExpression::CaseInsensitiveOption);
    if (!selectOrWithRe.match(cleaned).hasMatch()) {
        if (blockedReason) *blockedReason = QStringLiteral("Row count wrapper applies only to SELECT/WITH queries.");
        return {};
    }

    const QString unscoped = stripSqlLiteralsAndCommentsForScan(cleaned);
    static const QRegularExpression templateParamRe(QStringLiteral("\\$\\{[A-Za-z_][A-Za-z0-9_]*\\}|\\?"));
    if (!extractNamedBindParameters(kind, cleaned).isEmpty() ||
        templateParamRe.match(unscoped).hasMatch()) {
        if (blockedReason) {
            *blockedReason = QStringLiteral(
                "Query contains unbound parameters; bind parameter values before computing row count.");
        }
        return {};
    }

    if (usesOracleSql(kind)) {
        return QStringLiteral("SELECT COUNT(*) AS total_rows FROM (%1) _q_cnt").arg(cleaned);
    }
    return QStringLiteral("SELECT COUNT(*) AS total_rows FROM (%1) AS _q_cnt").arg(cleaned);
}

PostgresUpdateFromResult buildPostgresUpdateFromSql(const QString &schema,
                                                    const QString &targetTable,
                                                    const QString &sourceTable,
                                                    const QStringList &allColumns,
                                                    const QStringList &keyColumns) {
    PostgresUpdateFromResult res;
    const QString tgt = targetTable.trimmed();
    const QString src = sourceTable.trimmed();
    if (tgt.isEmpty() || src.isEmpty())
        return res;

    QStringList cols;
    cols.reserve(allColumns.size());
    for (const QString &rawCol : allColumns) {
        const QString c = rawCol.trimmed();
        if (!c.isEmpty())
            cols << c;
    }
    if (cols.isEmpty())
        return res;

    const QString trimmedSchema = schema.trimmed();
    auto qualifyPg = [&](const QString &name) {
        return trimmedSchema.isEmpty()
            ? quoteIdentifier(name, DatabaseKind::PostgreSQL)
            : quoteIdentifier(trimmedSchema, DatabaseKind::PostgreSQL) + QLatin1Char('.') +
                  quoteIdentifier(name, DatabaseKind::PostgreSQL);
    };

    QSet<QString> keySetLower;
    for (const QString &rawKey : keyColumns) {
        const QString k = rawKey.trimmed();
        if (!k.isEmpty())
            keySetLower.insert(k.toLower());
    }

    QStringList matchedKeys;
    QStringList nonKeys;
    for (const QString &c : cols) {
        if (keySetLower.contains(c.toLower()))
            matchedKeys << c;
        else
            nonKeys << c;
    }

    QStringList setCols = nonKeys;
    if (setCols.isEmpty())
        setCols = cols;

    QStringList setClauses;
    setClauses.reserve(setCols.size());
    for (const QString &c : setCols) {
        const QString qcol = quoteIdentifier(c, DatabaseKind::PostgreSQL);
        setClauses << QStringLiteral("%1 = s.%1").arg(qcol);
    }

    QString whereClause;
    if (!matchedKeys.isEmpty()) {
        res.hasExplicitKey = true;
        QStringList preds;
        preds.reserve(matchedKeys.size());
        for (const QString &k : matchedKeys) {
            const QString qk = quoteIdentifier(k, DatabaseKind::PostgreSQL);
            preds << QStringLiteral("t.%1 = s.%1").arg(qk);
        }
        whereClause = preds.join(QStringLiteral(" AND "));
    } else {
        res.hasExplicitKey = false;
        res.warning = QStringLiteral("目标表未检测到主键或唯一键，已生成占位 WHERE 连接条件，请确认后再执行。");
        const QString firstCol = quoteIdentifier(cols.first(), DatabaseKind::PostgreSQL);
        whereClause = QStringLiteral("/* TODO: specify join condition */ t.%1 = s.%1").arg(firstCol);
    }

    res.sql = QStringLiteral("UPDATE %1 AS t\nSET %2\nFROM %3 AS s\nWHERE %4;")
                  .arg(qualifyPg(tgt), setClauses.join(QStringLiteral(", ")), qualifyPg(src), whereClause);
    return res;
}

QString normalizeEditableColumnLookupName(const QString &rawColumnName) {
    QString s = rawColumnName.trimmed();
    if (s.isEmpty())
        return {};

    // Split on top-level dots outside quote wrappers so `t`.`level` or t.order -> level / order
    int lastSplit = -1;
    QChar quoteChar;
    for (int i = 0; i < s.size(); ++i) {
        const QChar ch = s.at(i);
        if (!quoteChar.isNull()) {
            if (quoteChar == QLatin1Char('[') && ch == QLatin1Char(']')) {
                quoteChar = QChar();
            } else if (ch == quoteChar) {
                if (i + 1 < s.size() && s.at(i + 1) == quoteChar)
                    ++i;
                else
                    quoteChar = QChar();
            }
            continue;
        }
        if (ch == QLatin1Char('"') || ch == QLatin1Char('`') || ch == QLatin1Char('[')) {
            quoteChar = ch;
        } else if (ch == QLatin1Char('.')) {
            lastSplit = i;
        }
    }
    if (lastSplit >= 0 && lastSplit + 1 < s.size())
        s = s.mid(lastSplit + 1).trimmed();

    if (s.size() >= 2) {
        if ((s.startsWith(QLatin1Char('`')) && s.endsWith(QLatin1Char('`'))) ||
            (s.startsWith(QLatin1Char('"')) && s.endsWith(QLatin1Char('"')))) {
            const QChar q = s.at(0);
            s = s.mid(1, s.size() - 2);
            s.replace(QString(q) + QString(q), QString(q));
        } else if (s.startsWith(QLatin1Char('[')) && s.endsWith(QLatin1Char(']'))) {
            s = s.mid(1, s.size() - 2);
            s.replace(QStringLiteral("]]"), QStringLiteral("]"));
        }
    }
    return s.trimmed();
}

int resolveEditableTableColumnIndex(const TableDefinition &schema,
                                    const QString &resultColumnName,
                                    DatabaseKind kind) {
    Q_UNUSED(kind);
    const QString target = normalizeEditableColumnLookupName(resultColumnName);
    if (target.isEmpty())
        return -1;

    for (int i = 0; i < schema.columns.size(); ++i) {
        const QString col = normalizeEditableColumnLookupName(schema.columns.at(i).name);
        if (col == target)
            return i;
    }
    for (int i = 0; i < schema.columns.size(); ++i) {
        const QString col = normalizeEditableColumnLookupName(schema.columns.at(i).name);
        if (QString::compare(col, target, Qt::CaseInsensitive) == 0)
            return i;
    }
    return -1;
}

std::optional<QByteArray> parsePastedBinaryHex(const QString &rawText) {
    QString s = rawText.trimmed();
    if (s.isEmpty())
        return std::nullopt;

    static const QRegularExpression fnWrapRe(
        QStringLiteral("^(?:HEXTORAW|UNHEX)\\s*\\(\\s*'(.*)'\\s*\\)$"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    const QRegularExpressionMatch fnMatch = fnWrapRe.match(s);
    if (fnMatch.hasMatch()) {
        s = fnMatch.captured(1).trimmed();
    } else if ((s.startsWith(QLatin1String("X'"), Qt::CaseInsensitive) ||
                s.startsWith(QLatin1String("E'\\x"), Qt::CaseInsensitive) ||
                s.startsWith(QLatin1String("E'\\\\x"), Qt::CaseInsensitive)) &&
               s.endsWith(QLatin1Char('\''))) {
        if (s.startsWith(QLatin1String("X'"), Qt::CaseInsensitive))
            s = s.mid(2, s.size() - 3);
        else if (s.startsWith(QLatin1String("E'\\\\x"), Qt::CaseInsensitive))
            s = s.mid(5, s.size() - 6);
        else
            s = s.mid(4, s.size() - 5);
    } else if ((s.startsWith(QLatin1String("'\\x"), Qt::CaseInsensitive) ||
                s.startsWith(QLatin1String("'\\\\x"), Qt::CaseInsensitive)) &&
               s.endsWith(QLatin1Char('\''))) {
        s = s.startsWith(QLatin1String("'\\\\x"), Qt::CaseInsensitive)
            ? s.mid(4, s.size() - 5)
            : s.mid(3, s.size() - 4);
    } else if (s.startsWith(QLatin1String("0x"), Qt::CaseInsensitive)) {
        s = s.mid(2);
    } else if (s.startsWith(QLatin1String("\\\\x"), Qt::CaseInsensitive)) {
        s = s.mid(3);
    } else if (s.startsWith(QLatin1String("\\x"), Qt::CaseInsensitive)) {
        s = s.mid(2);
    }

    QString hex;
    hex.reserve(s.size());
    for (const QChar ch : s) {
        if (ch.isSpace() || ch == QLatin1Char('-') || ch == QLatin1Char(':'))
            continue;
        if ((ch >= QLatin1Char('0') && ch <= QLatin1Char('9')) ||
            (ch >= QLatin1Char('a') && ch <= QLatin1Char('f')) ||
            (ch >= QLatin1Char('A') && ch <= QLatin1Char('F'))) {
            hex.append(ch);
        } else {
            return std::nullopt;
        }
    }

    if (hex.isEmpty() || (hex.size() % 2) != 0)
        return std::nullopt;
    return QByteArray::fromHex(hex.toLatin1());
}

QString formatBinarySqlLiteral(const QByteArray &bytes, DatabaseKind kind) {
    const QString hex = QString::fromLatin1(bytes.toHex().toUpper());
    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng)
        return QStringLiteral("HEXTORAW('%1')").arg(hex);
    if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::PostgreSQL)
        return QStringLiteral("E'\\\\x%1'").arg(hex.toLower());
    if (kind == DatabaseKind::SQLServer)
        return QStringLiteral("0x%1").arg(hex);
    return QStringLiteral("X'%1'").arg(hex);
}

QString formatOracleRawDisplay(const QByteArray &bytes, bool asGuidWhen16Bytes) {
    if (bytes.isEmpty())
        return {};
    const QString hex = QString::fromLatin1(bytes.toHex().toUpper());
    if (asGuidWhen16Bytes && bytes.size() == 16 && hex.size() == 32) {
        return QStringLiteral("%1-%2-%3-%4-%5")
            .arg(hex.mid(0, 8), hex.mid(8, 4), hex.mid(12, 4), hex.mid(16, 4), hex.mid(20, 12));
    }
    return hex;
}

InsertColumnSelection selectInsertableColumns(DatabaseKind kind,
                                              const TableDefinition &schema,
                                              const QVector<QVariant> &rowValues) {
    Q_UNUSED(kind);
    InsertColumnSelection sel;
    for (int i = 0; i < schema.columns.size(); ++i) {
        const TableColumn &col = schema.columns.at(i);
        const bool hasGeneratedExpr = !col.generatedExpression.trimmed().isEmpty();
        const bool isAlwaysIdentity =
            col.generation.contains(QLatin1String("ALWAYS"), Qt::CaseInsensitive) ||
            col.attributes.contains(QLatin1String("GENERATED ALWAYS"), Qt::CaseInsensitive);
        const bool isAutoId =
            col.autoIncrement || isAlwaysIdentity ||
            col.attributes.contains(QLatin1String("IDENTITY"), Qt::CaseInsensitive) ||
            col.generation.contains(QLatin1String("IDENTITY"), Qt::CaseInsensitive);

        const bool hasValue = (i < rowValues.size()) && rowValues.at(i).isValid() && !rowValues.at(i).isNull();
        const bool isEmptyString = hasValue && (rowValues.at(i).userType() == QMetaType::QString) &&
                                   rowValues.at(i).toString().trimmed().isEmpty();
        const bool isUnset = !hasValue || isEmptyString;

        if (hasGeneratedExpr || isAlwaysIdentity || (isAutoId && isUnset)) {
            sel.omittedAutoColumns.append(col.name);
            continue;
        }
        sel.includedColumnIndices.append(i);
    }
    return sel;
}

CellSqlExpressionEvaluation evaluateCellSqlExpressionEdit(const QString &rawInput,
                                                          DatabaseKind kind) {
    CellSqlExpressionEvaluation out;
    if (!rawInput.startsWith(QLatin1Char('=')))
        return out;

    out.isExpression = true;
    const QString expr = rawInput.mid(1).trimmed();
    if (expr.isEmpty()) {
        out.valid = false;
        out.error = QStringLiteral("'=' 后的 SQL 表达式不能为空。");
        return out;
    }
    if (expr.contains(QChar(0)) || expr.contains(QLatin1Char(';')) ||
        expr.contains(QLatin1String("--")) || expr.contains(QLatin1String("/*")) ||
        expr.contains(QLatin1String("*/"))) {
        out.valid = false;
        out.error = QStringLiteral("单元格 SQL 表达式禁止包含分号或注释定界符。");
        return out;
    }

    static const QRegularExpression unsafeStmtRe(
        QStringLiteral("\\b(?:SELECT|INSERT|UPDATE|DELETE|DROP|ALTER|TRUNCATE|CREATE|EXEC|EXECUTE|UNION|INTO)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    if (unsafeStmtRe.match(expr).hasMatch()) {
        out.valid = false;
        out.error = QStringLiteral("单元格 SQL 表达式仅支持标量函数或常量关键字。");
        return out;
    }

    const QString compactUpper = expr.simplified().toUpper();
    if (compactUpper == QLatin1String("NOW()")) {
        out.valid = true;
        if (kind == DatabaseKind::SQLServer)
            out.sqlExpression = QStringLiteral("GETDATE()");
        else if (kind == DatabaseKind::SQLite || usesOracleSql(kind) || kind == DatabaseKind::Dameng)
            out.sqlExpression = QStringLiteral("CURRENT_TIMESTAMP");
        else
            out.sqlExpression = QStringLiteral("NOW()");
        return out;
    }

    if (compactUpper == QLatin1String("UUID()") || compactUpper == QLatin1String("GEN_RANDOM_UUID()")) {
        out.valid = true;
        if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::DuckDb)
            out.sqlExpression = QStringLiteral("GEN_RANDOM_UUID()");
        else if (kind == DatabaseKind::SQLServer)
            out.sqlExpression = QStringLiteral("NEWID()");
        else if (usesOracleSql(kind) || kind == DatabaseKind::Dameng)
            out.sqlExpression = QStringLiteral("SYS_GUID()");
        else
            out.sqlExpression = QStringLiteral("UUID()");
        return out;
    }

    static const QSet<QString> allowedKeywords{
        QStringLiteral("DEFAULT"),
        QStringLiteral("NULL"),
        QStringLiteral("CURRENT_DATE"),
        QStringLiteral("CURRENT_TIME"),
        QStringLiteral("CURRENT_TIMESTAMP"),
        QStringLiteral("LOCALTIMESTAMP"),
        QStringLiteral("SYSDATE"),
        QStringLiteral("SYSTIMESTAMP"),
        QStringLiteral("TRUE"),
        QStringLiteral("FALSE"),
    };
    if (allowedKeywords.contains(compactUpper)) {
        out.valid = true;
        out.sqlExpression = compactUpper;
        return out;
    }

    static const QRegularExpression safeCallRe(
        QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*\\s*\\(\\s*(?:[0-9]+|'[^'\\r\\n]*')?\\s*\\)$"));
    if (safeCallRe.match(expr).hasMatch()) {
        out.valid = true;
        out.sqlExpression = expr;
        return out;
    }

    out.valid = false;
    out.error = QStringLiteral("不支持的单元格 SQL 表达式，请检查函数语法。");
    return out;
}

MoneyEditParseResult parseMoneyColumnEditValue(const QString &rawInput, int maxFractionDigits) {
    MoneyEditParseResult result;
    const int boundedFrac = qBound(0, maxFractionDigits, 8);
    QString s = rawInput.trimmed();
    if (s.isEmpty()) {
        result.error = QStringLiteral("金额输入不能为空。");
        return result;
    }

    bool negative = false;
    if (s.startsWith(QLatin1Char('(')) && s.endsWith(QLatin1Char(')')) && s.size() >= 2) {
        negative = true;
        s = s.mid(1, s.size() - 2).trimmed();
    }
    if (s.startsWith(QLatin1Char('-'))) {
        negative = !negative;
        s = s.mid(1).trimmed();
    } else if (s.startsWith(QLatin1Char('+'))) {
        s = s.mid(1).trimmed();
    }

    // Strip common currency symbols and ISO codes around the value
    static const QStringList kCurrencyTokens{
        QStringLiteral("USD"), QStringLiteral("EUR"), QStringLiteral("GBP"),
        QStringLiteral("CNY"), QStringLiteral("RMB"), QStringLiteral("JPY"),
        QStringLiteral("$"), QStringLiteral("€"), QStringLiteral("£"),
        QStringLiteral("¥"), QStringLiteral("￥"), QStringLiteral("₹"),
        QStringLiteral("₽")
    };
    for (const QString &tok : kCurrencyTokens) {
        if (s.startsWith(tok, Qt::CaseInsensitive))
            s = s.mid(tok.size()).trimmed();
        if (s.endsWith(tok, Qt::CaseInsensitive))
            s.chop(tok.size());
        s = s.trimmed();
    }

    // Re-check sign after leading currency symbol (e.g. "$-12.34")
    if (s.startsWith(QLatin1Char('-'))) {
        negative = !negative;
        s = s.mid(1).trimmed();
    } else if (s.startsWith(QLatin1Char('+'))) {
        s = s.mid(1).trimmed();
    }

    s.remove(QLatin1Char(','));
    s.remove(QLatin1Char('_'));
    s.remove(QLatin1Char(' '));

    if (s.isEmpty()) {
        result.error = QStringLiteral("金额输入不包含有效数字。");
        return result;
    }

    const QStringList parts = s.split(QLatin1Char('.'));
    if (parts.size() > 2) {
        result.error = QStringLiteral("金额小数点格式无效。");
        return result;
    }

    QString intPart = parts.at(0);
    QString fracPart = (parts.size() == 2) ? parts.at(1) : QString();
    if (intPart.isEmpty() && fracPart.isEmpty()) {
        result.error = QStringLiteral("金额格式无效。");
        return result;
    }
    if (intPart.isEmpty())
        intPart = QStringLiteral("0");

    auto allAsciiDigits = [](const QString &str) {
        for (const QChar ch : str) {
            if (ch < QLatin1Char('0') || ch > QLatin1Char('9'))
                return false;
        }
        return true;
    };

    if (!allAsciiDigits(intPart) || !allAsciiDigits(fracPart)) {
        result.error = QStringLiteral("金额只能包含十进制数字与小数点。");
        return result;
    }
    if (fracPart.size() > boundedFrac) {
        result.error = quesail::trText(QStringLiteral("金额小数位超过最大允许精度（%1 位）。")).arg(boundedFrac);
        return result;
    }

    // Strip redundant leading zeros in integer part while keeping single '0'
    int firstNonZero = 0;
    while (firstNonZero + 1 < intPart.size() && intPart.at(firstNonZero) == QLatin1Char('0'))
        ++firstNonZero;
    intPart = intPart.mid(firstNonZero);

    if (intPart.size() > 15) {
        result.error = QStringLiteral("金额整数部分超出安全范围。");
        return result;
    }

    bool allZero = (intPart == QLatin1String("0"));
    if (allZero) {
        for (const QChar ch : fracPart) {
            if (ch != QLatin1Char('0')) {
                allZero = false;
                break;
            }
        }
    }
    if (allZero)
        negative = false;

    QString normalized = (negative ? QStringLiteral("-") : QString()) + intPart;
    if (!fracPart.isEmpty())
        normalized += QLatin1Char('.') + fracPart;

    result.valid = true;
    result.isNegative = negative;
    result.normalizedDecimal = normalized;
    result.sqlLiteral = QStringLiteral("CAST('%1' AS MONEY)").arg(normalized);
    return result;
}

BatchDeleteChunkPlan buildChunkedBatchDeleteSql(DatabaseKind kind,
                                                const QString &qualifiedTable,
                                                const QString &pkColumn,
                                                const QVector<QVariant> &pkValues,
                                                int chunkSize) {
    BatchDeleteChunkPlan plan;
    plan.chunkSize = qBound(1, chunkSize, 5000);
    const QString table = qualifiedTable.trimmed();
    const QString pk = pkColumn.trimmed();
    if (table.isEmpty() || pk.isEmpty() || table.contains(QChar::Null) || pk.contains(QChar::Null))
        throw std::runtime_error("批量删除目标表名或主键列不能为空。");

    QStringList formattedKeys;
    formattedKeys.reserve(pkValues.size());
    for (const QVariant &v : pkValues) {
        if (!v.isValid() || v.isNull())
            continue;
        const int tid = v.userType();
        if (tid == QMetaType::Int || tid == QMetaType::UInt ||
            tid == QMetaType::LongLong || tid == QMetaType::ULongLong) {
            formattedKeys << v.toString();
        } else {
            QString lit = v.toString();
            lit.replace(QLatin1Char('\''), QStringLiteral("''"));
            formattedKeys << (QLatin1Char('\'') + lit + QLatin1Char('\''));
        }
    }

    plan.totalKeys = formattedKeys.size();
    if (formattedKeys.isEmpty())
        return plan;

    const QString quotedPk = quoteIdentifier(pk, kind);
    for (int i = 0; i < formattedKeys.size(); i += plan.chunkSize) {
        const QStringList batch = formattedKeys.mid(i, plan.chunkSize);
        plan.statements << QStringLiteral("DELETE FROM %1 WHERE %2 IN (%3);")
                               .arg(table, quotedPk, batch.join(QStringLiteral(", ")));
    }
    plan.chunkCount = plan.statements.size();
    return plan;
}

ViewEditabilityCapability evaluatePostgresViewEditability(bool isAutoUpdatable,
                                                          const QStringList &insteadOfEvents) {
    ViewEditabilityCapability cap;
    if (isAutoUpdatable) {
        cap.canInsert = true;
        cap.canUpdate = true;
        cap.canDelete = true;
        cap.reason = QStringLiteral("PostgreSQL 原生可更新视图，支持直接插入、更新与删除。");
        return cap;
    }

    for (const QString &ev : insteadOfEvents) {
        const QString up = ev.trimmed().toUpper();
        if (up == QLatin1String("INSERT"))
            cap.canInsert = true;
        else if (up == QLatin1String("UPDATE"))
            cap.canUpdate = true;
        else if (up == QLatin1String("DELETE"))
            cap.canDelete = true;
    }
    cap.editableViaInsteadOfTrigger = cap.canInsert || cap.canUpdate || cap.canDelete;
    if (cap.editableViaInsteadOfTrigger) {
        QStringList ops;
        if (cap.canInsert) ops << QStringLiteral("INSERT");
        if (cap.canUpdate) ops << QStringLiteral("UPDATE");
        if (cap.canDelete) ops << QStringLiteral("DELETE");
        cap.reason = quesail::trText(QStringLiteral("视图通过 INSTEAD OF 触发器支持 %1 编辑。")).arg(ops.join(QStringLiteral("/")));
    } else {
        cap.reason = QStringLiteral("视图既非自动可更新视图，也未配置 INSTEAD OF 触发器。");
    }
    return cap;
}

CellEditUndoStack::CellEditUndoStack(int maxEntries)
    : maxEntries_(qBound(1, maxEntries, 10000)) {}

void CellEditUndoStack::push(const CellEditUndoEntry &entry) {
    redoStack_.clear();
    if (undoStack_.size() >= maxEntries_)
        undoStack_.removeFirst();
    undoStack_.append(entry);
}

bool CellEditUndoStack::canUndo() const {
    return !undoStack_.isEmpty();
}

bool CellEditUndoStack::canRedo() const {
    return !redoStack_.isEmpty();
}

std::optional<CellEditUndoEntry> CellEditUndoStack::undo() {
    if (undoStack_.isEmpty())
        return std::nullopt;
    const CellEditUndoEntry entry = undoStack_.takeLast();
    if (redoStack_.size() >= maxEntries_)
        redoStack_.removeFirst();
    redoStack_.append(entry);
    return entry;
}

std::optional<CellEditUndoEntry> CellEditUndoStack::redo() {
    if (redoStack_.isEmpty())
        return std::nullopt;
    const CellEditUndoEntry entry = redoStack_.takeLast();
    if (undoStack_.size() >= maxEntries_)
        undoStack_.removeFirst();
    undoStack_.append(entry);
    return entry;
}

void CellEditUndoStack::clear() {
    undoStack_.clear();
    redoStack_.clear();
}

int CellEditUndoStack::undoDepth() const {
    return undoStack_.size();
}

int CellEditUndoStack::redoDepth() const {
    return redoStack_.size();
}

JsonCellUpdateFormat formatJsonCellUpdateLiteral(DatabaseKind kind,
                                                 const QString &rawJsonInput,
                                                 bool isJsonb) {
    JsonCellUpdateFormat res;
    const QString trimmed = rawJsonInput.trimmed();
    if (trimmed.isEmpty() || trimmed.contains(QChar::Null)) {
        res.error = QStringLiteral("JSON 内容不能为空或包含空字符。");
        return res;
    }

    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || doc.isNull()) {
        res.error = quesail::trText(QStringLiteral("JSON 语法无效：%1")).arg(err.errorString());
        return res;
    }

    res.canonicalJson = QString::fromUtf8(doc.toJson(QJsonDocument::Compact));
    QString esc = res.canonicalJson;
    esc.replace(QLatin1Char('\''), QStringLiteral("''"));
    const QString quoted = QLatin1Char('\'') + esc + QLatin1Char('\'');

    if (kind == DatabaseKind::PostgreSQL || usesPostgresCompatibleSql(kind) ||
        isDistributedPostgres(kind)) {
        res.sqlValueExpr = quoted + (isJsonb ? QStringLiteral("::jsonb") : QStringLiteral("::json"));
    } else if (isMySqlFamily(kind)) {
        res.sqlValueExpr = QStringLiteral("CAST(%1 AS JSON)").arg(quoted);
    } else {
        res.sqlValueExpr = quoted;
    }
    res.valid = true;
    return res;
}

QString formatDmlValueRespectingType(DatabaseKind kind,
                                     const QVariant &value,
                                     const QString &columnTypeName) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");

    const QString typeLower = columnTypeName.trimmed().toLower();
    const QString rawStr = value.toString().trimmed();

    const bool isNumericCol =
        typeLower.contains(QLatin1String("int")) ||
        typeLower.contains(QLatin1String("decimal")) ||
        typeLower.contains(QLatin1String("numeric")) ||
        typeLower.contains(QLatin1String("number")) ||
        typeLower.contains(QLatin1String("float")) ||
        typeLower.contains(QLatin1String("double")) ||
        typeLower.contains(QLatin1String("real")) ||
        typeLower.contains(QLatin1String("money"));

    if (isNumericCol) {
        static const QRegularExpression kNumRe(QStringLiteral("^[+-]?(?:\\d+\\.?\\d*|\\.\\d+)$"));
        if (kNumRe.match(rawStr).hasMatch())
            return rawStr;
    }

    if (typeLower == QLatin1String("bool") || typeLower == QLatin1String("boolean") ||
        typeLower == QLatin1String("bit")) {
        const QString low = rawStr.toLower();
        const bool isTrue = (low == QLatin1String("true") || low == QLatin1String("1") || low == QLatin1String("t"));
        const bool isFalse = (low == QLatin1String("false") || low == QLatin1String("0") || low == QLatin1String("f"));
        if (isTrue || isFalse) {
            if (kind == DatabaseKind::SQLServer || typeLower == QLatin1String("bit"))
                return isTrue ? QStringLiteral("1") : QStringLiteral("0");
            return isTrue ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
        }
    }

    QString esc = value.toString();
    esc.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + esc + QLatin1Char('\'');
}

QString buildUpsertFromRowSql(DatabaseKind kind,
                              const QString &qualifiedTable,
                              const QStringList &columns,
                              const QVector<QVariant> &values,
                              const QStringList &conflictKeyColumns) {
    const QString tbl = qualifiedTable.trimmed();
    if (tbl.isEmpty() || columns.isEmpty() || columns.size() != values.size() ||
        conflictKeyColumns.isEmpty() || tbl.contains(QChar::Null)) {
        throw std::runtime_error("构建 UPSERT 语句缺少有效表名、列值或冲突键。");
    }

    QSet<QString> keySet;
    QStringList quotedKeys;
    for (const QString &k : conflictKeyColumns) {
        const QString tk = k.trimmed();
        if (tk.isEmpty())
            continue;
        keySet.insert(tk);
        quotedKeys << quoteIdentifier(tk, kind);
    }
    if (quotedKeys.isEmpty())
        throw std::runtime_error("UPSERT 冲突键列表不能为空。");

    QStringList quotedCols;
    QStringList literalVals;
    QStringList mysqlUpdates;
    QStringList conflictUpdates;
    quotedCols.reserve(columns.size());
    literalVals.reserve(columns.size());

    for (int i = 0; i < columns.size(); ++i) {
        const QString col = columns.at(i).trimmed();
        if (col.isEmpty())
            throw std::runtime_error("UPSERT 包含空列名。");
        const QString qCol = quoteIdentifier(col, kind);
        quotedCols << qCol;
        literalVals << formatDmlValueRespectingType(kind, values.at(i), {});
        if (!keySet.contains(col)) {
            mysqlUpdates << QStringLiteral("%1 = VALUES(%1)").arg(qCol);
            conflictUpdates << QStringLiteral("%1 = EXCLUDED.%1").arg(qCol);
        }
    }

    const QString insertHead = QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)")
                                   .arg(tbl, quotedCols.join(QStringLiteral(", ")),
                                        literalVals.join(QStringLiteral(", ")));

    if (isMySqlFamily(kind)) {
        if (mysqlUpdates.isEmpty())
            return QStringLiteral("INSERT IGNORE INTO %1 (%2) VALUES (%3);")
                .arg(tbl, quotedCols.join(QStringLiteral(", ")), literalVals.join(QStringLiteral(", ")));
        return insertHead + QStringLiteral(" ON DUPLICATE KEY UPDATE ") +
               mysqlUpdates.join(QStringLiteral(", ")) + QLatin1Char(';');
    }

    if (conflictUpdates.isEmpty()) {
        return insertHead + QStringLiteral(" ON CONFLICT (%1) DO NOTHING;")
                                .arg(quotedKeys.join(QStringLiteral(", ")));
    }
    return insertHead + QStringLiteral(" ON CONFLICT (%1) DO UPDATE SET %2;")
                            .arg(quotedKeys.join(QStringLiteral(", ")),
                                 conflictUpdates.join(QStringLiteral(", ")));
}

RowUpdateSafetyGuard evaluateRowUpdateDuplicateSafety(DatabaseKind kind,
                                                      bool hasPrimaryOrUniqueKey,
                                                      const QString &rowIdOrCtid) {
    RowUpdateSafetyGuard guard;
    if (hasPrimaryOrUniqueKey) {
        guard.safe = true;
        return guard;
    }

    QString rid = rowIdOrCtid.trimmed();
    rid.replace(QLatin1Char('\''), QStringLiteral("''"));
    const bool hasPhysicalId = !rid.isEmpty() && !rid.contains(QChar::Null);

    if (hasPhysicalId && (kind == DatabaseKind::PostgreSQL || usesPostgresCompatibleSql(kind))) {
        guard.safe = true;
        guard.safeWhereSupplement = QStringLiteral("ctid = '%1'::tid").arg(rid);
        return guard;
    }
    if (hasPhysicalId && (kind == DatabaseKind::Oracle || kind == DatabaseKind::Dameng ||
                          kind == DatabaseKind::SQLite)) {
        guard.safe = true;
        guard.safeWhereSupplement = QStringLiteral("ROWID = '%1'").arg(rid);
        return guard;
    }

    guard.safe = false;
    guard.requiresUniqueKeyWarning = true;
    if (isMySqlFamily(kind)) {
        guard.safeWhereSupplement = QStringLiteral("LIMIT 1");
        guard.warning = QStringLiteral(
            "当前表缺少主键或唯一索引且无物理行标识，直接更新可能命中多条重复行，建议限定 LIMIT 1 或先核对 WHERE 条件。");
    } else {
        guard.warning = QStringLiteral(
            "当前表缺少主键/唯一约束且未获取到物理行标识（ctid/ROWID），直接执行更新或删除将影响所有重复行。");
    }
    return guard;
}

QString buildQuickTableSelectSql(DatabaseKind kind,
                                 const QString &schema,
                                 const QString &tableName,
                                 const QStringList &columns,
                                 int limitRows,
                                 bool lowercaseKeywords) {
    const QString tbl = tableName.trimmed();
    if (tbl.isEmpty() || tbl.contains(QChar::Null))
        throw std::runtime_error("快捷查询表名不能为空。");

    const QString s = schema.trimmed();
    const QString qualified = s.isEmpty()
                                  ? quoteIdentifier(tbl, kind)
                                  : (quoteIdentifier(s, kind) + QLatin1Char('.') + quoteIdentifier(tbl, kind));

    QStringList quotedCols;
    for (const QString &c : columns) {
        const QString tc = c.trimmed();
        if (!tc.isEmpty())
            quotedCols << quoteIdentifier(tc, kind);
    }
    const QString selectExpr = quotedCols.isEmpty() ? QStringLiteral("*") : quotedCols.join(QStringLiteral(", "));
    const int cap = qBound(1, limitRows, 100000);

    const QString kwSelect = lowercaseKeywords ? QStringLiteral("select") : QStringLiteral("SELECT");
    const QString kwFrom = lowercaseKeywords ? QStringLiteral("from") : QStringLiteral("FROM");

    if (kind == DatabaseKind::SQLServer) {
        const QString kwTop = lowercaseKeywords ? QStringLiteral("top") : QStringLiteral("TOP");
        return QStringLiteral("%1 %2 (%3) %4 %5 %6;")
            .arg(kwSelect, kwTop)
            .arg(cap)
            .arg(selectExpr, kwFrom, qualified);
    }
    if (kind == DatabaseKind::Oracle || kind == DatabaseKind::Dameng ||
        kind == DatabaseKind::OceanBaseOracle) {
        const QString kwFetch = lowercaseKeywords ? QStringLiteral("fetch first") : QStringLiteral("FETCH FIRST");
        const QString kwRows = lowercaseKeywords ? QStringLiteral("rows only") : QStringLiteral("ROWS ONLY");
        return QStringLiteral("%1 %2 %3 %4 %5 %6 %7;")
            .arg(kwSelect, selectExpr, kwFrom, qualified, kwFetch)
            .arg(cap)
            .arg(kwRows);
    }

    const QString kwLimit = lowercaseKeywords ? QStringLiteral("limit") : QStringLiteral("LIMIT");
    return QStringLiteral("%1 %2 %3 %4 %5 %6;")
        .arg(kwSelect, selectExpr, kwFrom, qualified, kwLimit)
        .arg(cap);
}

QueryResultTableTarget detectEditableSingleTableFromSelect(const QString &sql) {
    QueryResultTableTarget res;
    QString trimmed = sql.trimmed();
    while (trimmed.startsWith(QLatin1String("--")) || trimmed.startsWith(QLatin1String("/*"))) {
        if (trimmed.startsWith(QLatin1String("--"))) {
            const int nl = trimmed.indexOf(QLatin1Char('\n'));
            if (nl < 0)
                return res;
            trimmed = trimmed.mid(nl + 1).trimmed();
        } else {
            const int end = trimmed.indexOf(QStringLiteral("*/"));
            if (end < 0)
                return res;
            trimmed = trimmed.mid(end + 2).trimmed();
        }
    }

    static const QRegularExpression kMultiOrAggRe(
        QStringLiteral("\\b(?:JOIN|UNION|INTERSECT|EXCEPT|GROUP\\s+BY|HAVING|DISTINCT)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    if (kMultiOrAggRe.match(trimmed).hasMatch()) {
        res.reason = QStringLiteral("包含多表连接、集合运算、分组或去重子句，结果集不可直接回写。");
        return res;
    }

    static const QRegularExpression kSingleFromRe(
        QStringLiteral("^SELECT\\s+.+?\\s+FROM\\s+(?:([\"`\\[]?[A-Za-z0-9_$]+[\"`\\]]?)\\s*\\.\\s*)?([\"`\\[]?[A-Za-z0-9_$]+[\"`\\]]?)(?=\\s+(?:WHERE|ORDER|LIMIT|OFFSET|FETCH)\\b|\\s*;?\\s*$)"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    const auto m = kSingleFromRe.match(trimmed);
    if (!m.hasMatch()) {
        res.reason = QStringLiteral("未识别到可编辑的单表 SELECT ... FROM 语句结构。");
        return res;
    }

    auto unquote = [](QString tok) {
        tok = tok.trimmed();
        if (tok.size() >= 2 &&
            ((tok.startsWith(QLatin1Char('"')) && tok.endsWith(QLatin1Char('"'))) ||
             (tok.startsWith(QLatin1Char('`')) && tok.endsWith(QLatin1Char('`'))) ||
             (tok.startsWith(QLatin1Char('[')) && tok.endsWith(QLatin1Char(']'))))) {
            return tok.mid(1, tok.size() - 2);
        }
        return tok;
    };

    res.editable = true;
    res.schema = unquote(m.captured(1));
    res.table = unquote(m.captured(2));
    return res;
}

std::optional<qint64> coerceIntegerCellSafely(const QVariant &value) {
    if (!value.isValid() || value.isNull())
        return std::nullopt;
    const int tid = value.userType();
    if (tid == QMetaType::Int || tid == QMetaType::LongLong ||
        tid == QMetaType::Short || tid == QMetaType::UInt ||
        tid == QMetaType::UShort) {
        return value.toLongLong();
    }
    if (tid == QMetaType::ULongLong) {
        const quint64 uv = value.toULongLong();
        if (uv <= quint64(std::numeric_limits<qint64>::max()))
            return qint64(uv);
        return std::nullopt;
    }
    bool ok = false;
    const qint64 parsed = value.toString().trimmed().toLongLong(&ok);
    if (ok)
        return parsed;
    return std::nullopt;
}

QString formatBinaryPrimaryKeyPredicate(DatabaseKind kind,
                                        const QString &pkColumn,
                                        const QByteArray &rawBytes) {
    const QString col = pkColumn.trimmed();
    if (col.isEmpty() || rawBytes.isEmpty() || col.contains(QChar::Null))
        throw std::runtime_error("二进制主键列名与字节载荷不能为空。");

    const QString qCol = quoteIdentifier(col, kind);
    const QString hexLower = QString::fromLatin1(rawBytes.toHex());
    const QString hexUpper = hexLower.toUpper();

    if (isMySqlFamily(kind))
        return QStringLiteral("%1 = UNHEX('%2')").arg(qCol, hexUpper);
    if (kind == DatabaseKind::PostgreSQL || usesPostgresCompatibleSql(kind) ||
        isDistributedPostgres(kind)) {
        return QStringLiteral("%1 = '\\x%2'::bytea").arg(qCol, hexLower);
    }
    if (kind == DatabaseKind::SQLServer)
        return QStringLiteral("%1 = 0x%2").arg(qCol, hexUpper);
    if (kind == DatabaseKind::Oracle || kind == DatabaseKind::Dameng ||
        kind == DatabaseKind::OceanBaseOracle) {
        return QStringLiteral("%1 = HEXTORAW('%2')").arg(qCol, hexUpper);
    }
    return QStringLiteral("%1 = X'%2'").arg(qCol, hexUpper);
}

QString buildPrimaryKeyChangeUpdateSql(DatabaseKind kind,
                                       const QString &qualifiedTable,
                                       const QString &pkColumn,
                                       const QVariant &oldPkValue,
                                       const QVariant &newPkValue,
                                       const QString &pkColumnType) {
    const QString tbl = qualifiedTable.trimmed();
    const QString pk = pkColumn.trimmed();
    if (tbl.isEmpty() || pk.isEmpty() || !oldPkValue.isValid() || oldPkValue.isNull() ||
        !newPkValue.isValid() || newPkValue.isNull()) {
        throw std::runtime_error("更新主键值需要有效的表名、主键列以及旧/新主键值。");
    }

    const QString qPk = quoteIdentifier(pk, kind);
    const QString oldLit = formatDmlValueRespectingType(kind, oldPkValue, pkColumnType);
    const QString newLit = formatDmlValueRespectingType(kind, newPkValue, pkColumnType);
    return QStringLiteral("UPDATE %1 SET %2 = %3 WHERE %2 = %4;")
        .arg(tbl, qPk, newLit, oldLit);
}

QString formatPostgresCompositeTypeLiteral(const QStringList &fieldValues,
                                           const QString &compositeTypeName) {
    QStringList encoded;
    encoded.reserve(fieldValues.size());
    for (const QString &val : fieldValues) {
        if (val.contains(QChar::Null))
            throw std::runtime_error("PostgreSQL 复合类型字段包含非法空字符。");
        QString elem = val;
        elem.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
        elem.replace(QLatin1Char('"'), QStringLiteral("\\\""));
        encoded << (QLatin1Char('"') + elem + QLatin1Char('"'));
    }

    QString compositeBody = QLatin1Char('(') + encoded.join(QLatin1Char(',')) + QLatin1Char(')');
    compositeBody.replace(QLatin1Char('\''), QStringLiteral("''"));
    QString sql = QLatin1Char('\'') + compositeBody + QLatin1Char('\'');

    const QString typeName = compositeTypeName.trimmed();
    if (!typeName.isEmpty() && !typeName.contains(QChar::Null)) {
        const QStringList parts = typeName.split(QLatin1Char('.'), Qt::SkipEmptyParts);
        QStringList quotedParts;
        for (const QString &p : parts)
            quotedParts << quoteIdentifier(p.trimmed(), DatabaseKind::PostgreSQL);
        if (!quotedParts.isEmpty())
            sql += QStringLiteral("::") + quotedParts.join(QLatin1Char('.'));
    }
    return sql;
}

QString buildClickHouseAlterUpdateSql(const QString &database,
                                      const QString &tableName,
                                      const QVector<QPair<QString, QString>> &assignmentsSql,
                                      const QString &wherePredicateSql) {
    const QString tbl = tableName.trimmed();
    const QString whereClause = wherePredicateSql.trimmed();
    if (tbl.isEmpty() || tbl.contains(QChar::Null))
        throw std::invalid_argument("ClickHouse ALTER UPDATE requires a non-empty table name.");
    if (assignmentsSql.isEmpty())
        throw std::invalid_argument("ClickHouse ALTER UPDATE requires at least one assignment.");
    if (whereClause.isEmpty())
        throw std::invalid_argument("ClickHouse ALTER UPDATE requires a non-empty WHERE predicate.");

    QStringList setParts;
    setParts.reserve(assignmentsSql.size());
    for (const auto &pair : assignmentsSql) {
        const QString col = pair.first.trimmed();
        if (col.isEmpty() || col.contains(QChar::Null))
            throw std::invalid_argument("ClickHouse ALTER UPDATE assignment column cannot be empty.");
        setParts.append(QStringLiteral("%1 = %2")
                            .arg(quoteIdentifier(col, DatabaseKind::ClickHouse), pair.second));
    }

    const QString db = database.trimmed();
    const QString target = db.isEmpty()
                               ? quoteIdentifier(tbl, DatabaseKind::ClickHouse)
                               : (quoteIdentifier(db, DatabaseKind::ClickHouse) + QLatin1Char('.') +
                                  quoteIdentifier(tbl, DatabaseKind::ClickHouse));
    return QStringLiteral("ALTER TABLE %1 UPDATE %2 WHERE %3;")
        .arg(target, setParts.join(QStringLiteral(", ")), whereClause);
}

bool isGridCellValueModified(const QVariant &originalValue,
                             const QVariant &editedValue,
                             const QString &columnTypeName) {
    const bool origNull = !originalValue.isValid() || originalValue.isNull();
    const bool editNull = !editedValue.isValid() || editedValue.isNull();
    if (origNull != editNull)
        return true;
    if (origNull && editNull)
        return false;

    const QString origText = originalValue.toString();
    const QString editText = editedValue.toString();
    if (origText == editText)
        return false;

    const QString lowerType = columnTypeName.trimmed().toLower();
    if (lowerType.contains(QLatin1String("json"))) {
        QJsonParseError errA;
        QJsonParseError errB;
        const QJsonDocument docA = QJsonDocument::fromJson(origText.toUtf8(), &errA);
        const QJsonDocument docB = QJsonDocument::fromJson(editText.toUtf8(), &errB);
        if (errA.error == QJsonParseError::NoError && errB.error == QJsonParseError::NoError) {
            return docA.toJson(QJsonDocument::Compact) != docB.toJson(QJsonDocument::Compact);
        }
        return true;
    }

    return true;
}

QString normalizeClickHouseDateLiteral(const QString &rawDateOrTimestamp,
                                      const QString &clickHouseTypeName) {
    QString raw = rawDateOrTimestamp.trimmed();
    if (raw.isEmpty())
        return {};

    static const QRegularExpression kDatePrefixRe(
        QStringLiteral("^(\\d{4}-\\d{2}-\\d{2})(?:[T ](\\d{2}:\\d{2}:\\d{2}))?"));
    const QRegularExpressionMatch m = kDatePrefixRe.match(raw);
    const QString lowerType = clickHouseTypeName.trimmed().toLower();
    const bool isDateOnly = (lowerType == QLatin1String("date") ||
                             lowerType == QLatin1String("date32") ||
                             lowerType == QLatin1String("nullable(date)") ||
                             lowerType == QLatin1String("nullable(date32)"));
    if (m.hasMatch()) {
        const QString datePart = m.captured(1);
        const QString timePart = m.captured(2);
        if (isDateOnly || timePart.isEmpty())
            return datePart;
        return datePart + QLatin1Char(' ') + timePart;
    }
    return raw;
}

QString formatJsonCellForGridDisplay(const QVariant &value, bool isNull) {
    if (isNull || !value.isValid() || value.isNull())
        return QStringLiteral("(NULL)");
    const int ut = value.userType();
    if (ut == QMetaType::QVariantMap || ut == QMetaType::QVariantList) {
        return QString::fromUtf8(QJsonDocument::fromVariant(value).toJson(QJsonDocument::Compact));
    }
    return value.toString();
}

QString formatSqliteJsonbSqlLiteral(const QString &jsonText) {
    QString escaped = jsonText;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("jsonb('%1')").arg(escaped);
}

QString stripLeadingSqlCommentsForEditCheck(const QString &sql) {
    const int n = sql.size();
    int i = 0;
    while (i < n) {
        while (i < n && sql.at(i).isSpace())
            ++i;
        if (i >= n)
            break;
        if (sql.at(i) == QLatin1Char('#') ||
            (i + 1 < n && sql.at(i) == QLatin1Char('-') && sql.at(i + 1) == QLatin1Char('-'))) {
            while (i < n && sql.at(i) != QLatin1Char('\n'))
                ++i;
            continue;
        }
        if (i + 1 < n && sql.at(i) == QLatin1Char('/') && sql.at(i + 1) == QLatin1Char('*')) {
            const int end = sql.indexOf(QStringLiteral("*/"), i + 2);
            if (end < 0)
                return {};
            i = end + 2;
            continue;
        }
        break;
    }
    return sql.mid(i).trimmed();
}

QString buildSanitizedServerSideTableFilterWhere(const QString &rawFilterClause) {
    QString active;
    const int n = rawFilterClause.size();
    active.reserve(n);

    bool inSingle = false;
    bool inDouble = false;
    bool inBacktick = false;
    bool inLineComment = false;
    bool inBlockComment = false;

    for (int i = 0; i < n; ++i) {
        const QChar c = rawFilterClause.at(i);
        const QChar next = (i + 1 < n) ? rawFilterClause.at(i + 1) : QChar();

        if (inLineComment) {
            if (c == QLatin1Char('\n')) {
                inLineComment = false;
                active.append(QLatin1Char('\n'));
            }
            continue;
        }
        if (inBlockComment) {
            if (c == QLatin1Char('*') && next == QLatin1Char('/')) {
                inBlockComment = false;
                active.append(QLatin1Char(' '));
                ++i;
            }
            continue;
        }
        if (inSingle) {
            active.append(c);
            if (c == QLatin1Char('\'') && next == QLatin1Char('\'')) {
                active.append(next);
                ++i;
            } else if (c == QLatin1Char('\'')) {
                inSingle = false;
            }
            continue;
        }
        if (inDouble) {
            active.append(c);
            if (c == QLatin1Char('"'))
                inDouble = false;
            continue;
        }
        if (inBacktick) {
            active.append(c);
            if (c == QLatin1Char('`'))
                inBacktick = false;
            continue;
        }

        if (c == QLatin1Char('#') || (c == QLatin1Char('-') && next == QLatin1Char('-'))) {
            inLineComment = true;
            if (c == QLatin1Char('-'))
                ++i;
            continue;
        }
        if (c == QLatin1Char('/') && next == QLatin1Char('*')) {
            inBlockComment = true;
            ++i;
            continue;
        }
        if (c == QLatin1Char('\''))
            inSingle = true;
        else if (c == QLatin1Char('"'))
            inDouble = true;
        else if (c == QLatin1Char('`'))
            inBacktick = true;

        active.append(c);
    }

    QString out = active.trimmed();
    while (out.endsWith(QLatin1Char(';')))
        out.chop(1);
    return out.trimmed();
}

QString buildCompositeFkLookupWhereSql(DatabaseKind kind,
                                       const QStringList &refColumns,
                                       const QStringList &literalValues) {
    if (refColumns.isEmpty() || refColumns.size() != literalValues.size())
        return {};
    QStringList predicates;
    predicates.reserve(refColumns.size());
    for (int i = 0; i < refColumns.size(); ++i) {
        const QString col = refColumns.at(i).trimmed();
        const QString val = literalValues.at(i).trimmed();
        if (col.isEmpty() || val.isEmpty())
            return {};
        predicates.append(QStringLiteral("%1 = %2").arg(quoteIdentifier(col, kind), val));
    }
    return predicates.join(QStringLiteral(" AND "));
}

QString formatPostgresEnumArrayLiteral(const QStringList &enumValues,
                                       const QString &enumTypeName) {
    QString typeCast;
    const QString rawType = enumTypeName.trimmed();
    if (!rawType.isEmpty()) {
        const QStringList parts = rawType.split(QLatin1Char('.'), Qt::SkipEmptyParts);
        QStringList quotedParts;
        for (const QString &p : parts)
            quotedParts.append(quoteIdentifier(p.trimmed(), DatabaseKind::PostgreSQL));
        if (!quotedParts.isEmpty())
            typeCast = QStringLiteral("::") + quotedParts.join(QLatin1Char('.')) + QStringLiteral("[]");
    }

    if (enumValues.isEmpty())
        return QStringLiteral("'{}'") + typeCast;

    QStringList elems;
    elems.reserve(enumValues.size());
    for (const QString &v : enumValues) {
        QString escaped = v;
        escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
        elems.append(QLatin1Char('\'') + escaped + QLatin1Char('\''));
    }
    return QStringLiteral("ARRAY[%1]%2").arg(elems.join(QStringLiteral(", ")), typeCast);
}

QString preserveSmallDecimalPrecisionText(const QString &rawNumericText, int maxScale) {
    const QString s = rawNumericText.trimmed();
    static const QRegularExpression kDecRe(QStringLiteral("^([+-]?)(\\d+)(?:\\.(\\d+))?$"));
    const QRegularExpressionMatch m = kDecRe.match(s);
    if (!m.hasMatch())
        return s;

    const QString sign = m.captured(1);
    const QString intPart = m.captured(2);
    const QString fracPart = m.captured(3);
    if (fracPart.isEmpty())
        return sign + intPart;

    const int scaleCap = qBound(1, maxScale, 38);
    return sign + intPart + QLatin1Char('.') + fracPart.left(scaleCap);
}

QString formatUuidFilterLiteralForDialect(DatabaseKind kind, const QString &rawUuid) {
    const QString u = rawUuid.trimmed();
    static const QRegularExpression kUuidRe(
        QStringLiteral("^(?:[0-9a-fA-F]{32}|[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12})$"));
    if (!kUuidRe.match(u).hasMatch())
        return {};
    const QString lower = u.toLower();
    if (usesNativePostgres(kind) || kind == DatabaseKind::CockroachDb)
        return QStringLiteral("'%1'::uuid").arg(lower);
    return QStringLiteral("'%1'").arg(lower);
}

QStringList filterInsertableNonGeneratedColumns(const QVector<TableColumn> &columns) {
    QStringList out;
    out.reserve(columns.size());
    for (const TableColumn &col : columns) {
        const QString name = col.name.trimmed();
        if (name.isEmpty() || col.autoIncrement || isColumnGeneratedReadOnly(col))
            continue;
        const QString lower = name.toLower();
        if (lower == QLatin1String("rowid") || lower == QLatin1String("_rowid_") ||
            lower == QLatin1String("ctid") || lower == QLatin1String("xmin") ||
            lower == QLatin1String("xmax")) {
            continue;
        }
        out.append(name);
    }
    return out;
}

QString formatOracleTimestampWithTimeZoneLiteral(const QString &isoTimestampWithTz) {
    QString s = isoTimestampWithTz.trimmed();
    if (s.isEmpty() || s.contains(QChar::Null))
        return QStringLiteral("NULL");

    static const QRegularExpression kIsoTzRe(
        QStringLiteral("^(\\d{4}-\\d{2}-\\d{2})[T ](\\d{2}:\\d{2}:\\d{2}(?:\\.\\d+)?)(Z|[+-]\\d{2}:?\\d{2})?$"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = kIsoTzRe.match(s);
    if (m.hasMatch()) {
        QString tz = m.captured(3);
        if (tz.compare(QLatin1String("Z"), Qt::CaseInsensitive) == 0) {
            tz = QStringLiteral("+00:00");
        } else if (tz.size() == 5 && (tz.startsWith(QLatin1Char('+')) || tz.startsWith(QLatin1Char('-')))) {
            tz = tz.left(3) + QLatin1Char(':') + tz.mid(3);
        }
        const QString body = m.captured(1) + QLatin1Char(' ') + m.captured(2) +
                             (tz.isEmpty() ? QString() : (QLatin1Char(' ') + tz));
        return QStringLiteral("TIMESTAMP '%1'").arg(body);
    }

    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("TIMESTAMP '%1'").arg(s);
}

QString buildSafeTotalRowCountSql(DatabaseKind kind, const QString &baseSelectSql) {
    QString s = baseSelectSql.trimmed();
    while (s.endsWith(QLatin1Char(';')))
        s.chop(1);
    s = s.trimmed();
    if (s.isEmpty())
        return {};

    // SQL Server disallows ORDER BY in subqueries unless paired with TOP/OFFSET/FOR XML
    if (kind == DatabaseKind::SQLServer) {
        static const QRegularExpression kTopOrOffsetRe(
            QStringLiteral("\\b(?:TOP\\s+\\d+|OFFSET\\s+\\d+)\\b"),
            QRegularExpression::CaseInsensitiveOption);
        if (!kTopOrOffsetRe.match(s).hasMatch()) {
            // Strip only a top-level trailing ORDER BY outside parentheses
            int depth = 0;
            bool inSingle = false;
            int lastTopOrderIdx = -1;
            const QString upper = s.toUpper();
            for (int i = 0; i < s.size(); ++i) {
                const QChar c = s.at(i);
                if (inSingle) {
                    if (c == QLatin1Char('\'')) inSingle = false;
                    continue;
                }
                if (c == QLatin1Char('\'')) { inSingle = true; continue; }
                if (c == QLatin1Char('(')) { ++depth; continue; }
                if (c == QLatin1Char(')') && depth > 0) { --depth; continue; }
                if (depth == 0 && upper.mid(i, 8) == QLatin1String("ORDER BY") &&
                    (i == 0 || !upper.at(i - 1).isLetterOrNumber())) {
                    lastTopOrderIdx = i;
                }
            }
            if (lastTopOrderIdx > 0)
                s = s.left(lastTopOrderIdx).trimmed();
        }
        return QStringLiteral("SELECT COUNT_BIG(*) FROM (%1) AS _quesail_cnt;").arg(s);
    }

    if (kind == DatabaseKind::Oracle)
        return QStringLiteral("SELECT COUNT(*) FROM (%1) _quesail_cnt").arg(s);
    return QStringLiteral("SELECT COUNT(*) FROM (%1) AS _quesail_cnt;").arg(s);
}

bool canEditNotNullColumnWithNonEmptyInput(bool columnNotNull, const QVariant &newValue) {
    Q_UNUSED(columnNotNull);
    return newValue.isValid() && !newValue.isNull();
}

QString defaultInsertLiteralForColumnType(DatabaseKind kind, const QString &columnType, bool nullable) {
    Q_UNUSED(kind);
    const QString lower = columnType.trimmed().toLower();
    if (lower == QLatin1String("json") || lower == QLatin1String("jsonb")) {
        return nullable ? QStringLiteral("NULL") : QStringLiteral("{}");
    }
    return nullable ? QStringLiteral("NULL") : QString();
}

QString formatJsonbCellUpdateLiteral(DatabaseKind kind, const QString &jsonText) {
    QString payload = jsonText.trimmed();
    if (payload.isEmpty())
        payload = QStringLiteral("{}");
    payload.replace(QLatin1Char('\''), QStringLiteral("''"));
    const bool isPg = (kind == DatabaseKind::PostgreSQL ||
                       kind == DatabaseKind::Kingbase ||
                       kind == DatabaseKind::OpenGauss ||
                       kind == DatabaseKind::GaussDb ||
                       kind == DatabaseKind::PolarDbPostgres ||
                       kind == DatabaseKind::CockroachDb ||
                       kind == DatabaseKind::YugabyteDb ||
                       kind == DatabaseKind::TimescaleDb);
    if (isPg)
        return QStringLiteral("'%1'::jsonb").arg(payload);
    return QStringLiteral("'%1'").arg(payload);
}

qint64 safeBlobByteLength(const QVariant &cellValue) {
    if (!cellValue.isValid() || cellValue.isNull())
        return 0;
    if (cellValue.userType() == QMetaType::QByteArray)
        return cellValue.toByteArray().size();
    return cellValue.toString().toUtf8().size();
}

QString normalizeClickHouseTimestampInputForWrite(const QString &rawOrFormattedValue) {
    QString s = rawOrFormattedValue.trimmed();
    if (s.isEmpty() || s.contains(QChar::Null))
        return {};
    if (s.endsWith(QLatin1Char('Z'), Qt::CaseInsensitive) && s.size() > 11)
        s.chop(1);
    static const QRegularExpression slashDateRe(
        QStringLiteral("^(\\d{4})/(\\d{2})/(\\d{2})([T ]\\d{2}:\\d{2}:\\d{2}(?:\\.\\d+)?)?$"));
    const auto sm = slashDateRe.match(s);
    if (sm.hasMatch())
        s = sm.captured(1) + QLatin1Char('-') + sm.captured(2) + QLatin1Char('-') + sm.captured(3) + sm.captured(4);
    if (s.size() >= 19 && s.at(10) == QLatin1Char('T'))
        s[10] = QLatin1Char(' ');
    return s.trimmed();
}

QString formatSqlServerBitLiteral(const QVariant &value) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");
    if (value.userType() == QMetaType::Bool)
        return value.toBool() ? QStringLiteral("1") : QStringLiteral("0");
    if (value.userType() == QMetaType::Int || value.userType() == QMetaType::UInt ||
        value.userType() == QMetaType::LongLong || value.userType() == QMetaType::ULongLong) {
        return (value.toLongLong() != 0) ? QStringLiteral("1") : QStringLiteral("0");
    }
    const QString s = value.toString().trimmed().toLower();
    if (s.isEmpty() || s == QLatin1String("null"))
        return QStringLiteral("NULL");
    if (s == QLatin1String("1") || s == QLatin1String("true") ||
        s == QLatin1String("yes") || s == QLatin1String("on") || s == QLatin1String("b'1'"))
        return QStringLiteral("1");
    return QStringLiteral("0");
}

QString formatLocaleIndependentBinaryPkLiteral(DatabaseKind kind, const QByteArray &bytes) {
    const QString hexUpper = QString::fromLatin1(bytes.toHex().toUpper());
    const QString hexLower = hexUpper.toLower();
    if (kind == DatabaseKind::MySQL || kind == DatabaseKind::MariaDB ||
        kind == DatabaseKind::PolarDbMySql || kind == DatabaseKind::PolarDbX ||
        kind == DatabaseKind::SQLite || kind == DatabaseKind::DuckDb)
        return QStringLiteral("X'%1'").arg(hexUpper);
    if (kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::Redshift ||
        kind == DatabaseKind::Kingbase || kind == DatabaseKind::OpenGauss ||
        kind == DatabaseKind::GaussDb || kind == DatabaseKind::PolarDbPostgres ||
        kind == DatabaseKind::CockroachDb || kind == DatabaseKind::YugabyteDb ||
        kind == DatabaseKind::TimescaleDb)
        return QStringLiteral("'\\x%1'::bytea").arg(hexLower);
    if (kind == DatabaseKind::SQLServer)
        return hexUpper.isEmpty() ? QStringLiteral("0x") : QStringLiteral("0x%1").arg(hexUpper);
    if (kind == DatabaseKind::Oracle || kind == DatabaseKind::Dameng ||
        kind == DatabaseKind::OceanBaseOracle)
        return QStringLiteral("HEXTORAW('%1')").arg(hexUpper);
    return QStringLiteral("X'%1'").arg(hexUpper);
}

QStringList buildBulkCellUpdateStatements(DatabaseKind kind,
                                          const QString &qualifiedTableSql,
                                          const QVector<BulkCellUpdateEntry> &entries) {
    const QString tbl = qualifiedTableSql.trimmed();
    if (tbl.isEmpty() || entries.isEmpty())
        return {};
    auto qCol = [kind](QString col) {
        col = col.trimmed();
        if (kind == DatabaseKind::MySQL || kind == DatabaseKind::MariaDB ||
            kind == DatabaseKind::PolarDbMySql || kind == DatabaseKind::PolarDbX) {
            col.replace(QLatin1Char('`'), QStringLiteral("``"));
            return QLatin1Char('`') + col + QLatin1Char('`');
        }
        if (kind == DatabaseKind::SQLServer) {
            col.replace(QLatin1Char(']'), QStringLiteral("]]"));
            return QLatin1Char('[') + col + QLatin1Char(']');
        }
        col.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + col + QLatin1Char('"');
    };

    QVector<QPair<QString, QStringList>> grouped;
    for (const BulkCellUpdateEntry &e : entries) {
        const QString pred = e.rowKeyPredicateSql.trimmed();
        const QString col = e.columnName.trimmed();
        const QString lit = e.valueLiteralSql.trimmed();
        if (pred.isEmpty() || col.isEmpty() || lit.isEmpty())
            continue;
        const QString assign = QStringLiteral("%1 = %2").arg(qCol(col), lit);
        bool merged = false;
        for (auto &pair : grouped) {
            if (pair.first == pred) {
                pair.second.append(assign);
                merged = true;
                break;
            }
        }
        if (!merged)
            grouped.append(qMakePair(pred, QStringList{assign}));
    }

    QStringList stmts;
    stmts.reserve(grouped.size());
    for (const auto &pair : grouped) {
        stmts.append(QStringLiteral("UPDATE %1 SET %2 WHERE %3;")
                         .arg(tbl, pair.second.join(QStringLiteral(", ")), pair.first));
    }
    return stmts;
}

QStringList resolveEditableRowKeyColumns(DatabaseKind kind,
                                         const QStringList &primaryKeyCols,
                                         const QStringList &uniqueKeyCols,
                                         const QStringList &availableResultCols) {
    QSet<QString> avail;
    for (const QString &c : availableResultCols)
        avail.insert(c.trimmed().toLower());

    auto allPresent = [&](const QStringList &candidate) {
        if (candidate.isEmpty())
            return false;
        for (const QString &k : candidate) {
            if (!avail.contains(k.trimmed().toLower()))
                return false;
        }
        return true;
    };

    if (allPresent(primaryKeyCols))
        return primaryKeyCols;
    if (allPresent(uniqueKeyCols))
        return uniqueKeyCols;

    if (kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::Kingbase ||
        kind == DatabaseKind::OpenGauss || kind == DatabaseKind::GaussDb ||
        kind == DatabaseKind::PolarDbPostgres) {
        if (avail.contains(QStringLiteral("ctid")))
            return {QStringLiteral("ctid")};
    } else if (kind == DatabaseKind::Oracle || kind == DatabaseKind::Dameng ||
               kind == DatabaseKind::OceanBaseOracle || kind == DatabaseKind::SQLite) {
        if (avail.contains(QStringLiteral("rowid")))
            return {QStringLiteral("rowid")};
    }
    return {};
}

QString buildSetNullColumnAssignmentSql(DatabaseKind kind,
                                        const QString &columnName,
                                        bool columnNullable) {
    if (!columnNullable)
        return {};
    QString col = columnName.trimmed();
    if (col.isEmpty() || col.contains(QChar::Null))
        return {};
    if (kind == DatabaseKind::MySQL || kind == DatabaseKind::MariaDB ||
        kind == DatabaseKind::PolarDbMySql || kind == DatabaseKind::PolarDbX) {
        col.replace(QLatin1Char('`'), QStringLiteral("``"));
        return QStringLiteral("`%1` = NULL").arg(col);
    }
    if (kind == DatabaseKind::SQLServer) {
        col.replace(QLatin1Char(']'), QStringLiteral("]]"));
        return QStringLiteral("[%1] = NULL").arg(col);
    }
    col.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QStringLiteral("\"%1\" = NULL").arg(col);
}

QStringList resolveUpdatableColumnsForQueryResult(const QStringList &resultColumns,
                                                  const QStringList &tableBaseColumns,
                                                  const QSet<QString> &computedExpressionColumns) {
    QSet<QString> baseLower;
    for (const QString &b : tableBaseColumns)
        baseLower.insert(b.trimmed().toLower());
    QSet<QString> computedLower;
    for (const QString &c : computedExpressionColumns)
        computedLower.insert(c.trimmed().toLower());

    QStringList editable;
    for (const QString &col : resultColumns) {
        const QString key = col.trimmed().toLower();
        if (!key.isEmpty() && baseLower.contains(key) && !computedLower.contains(key))
            editable.append(col.trimmed());
    }
    return editable;
}

QString formatSqlDurationValue(const QVariant &value, const QString &columnTypeName) {
    Q_UNUSED(columnTypeName);
    if (!value.isValid() || value.isNull())
        return {};
    if (value.userType() == QMetaType::QTime)
        return value.toTime().toString(QStringLiteral("HH:mm:ss"));
    if (value.userType() == QMetaType::QByteArray)
        return QString::fromUtf8(value.toByteArray()).trimmed();
    const QString s = value.toString().trimmed();
    if (!s.isEmpty())
        return s;
    if (value.userType() == QMetaType::LongLong || value.userType() == QMetaType::Int) {
        const qint64 secs = value.toLongLong();
        const bool neg = secs < 0;
        const qint64 absSecs = neg ? -secs : secs;
        const qint64 h = absSecs / 3600;
        const qint64 m = (absSecs % 3600) / 60;
        const qint64 sec = absSecs % 60;
        return QStringLiteral("%1%2:%3:%4")
            .arg(neg ? QStringLiteral("-") : QString())
            .arg(h, 2, 10, QLatin1Char('0'))
            .arg(m, 2, 10, QLatin1Char('0'))
            .arg(sec, 2, 10, QLatin1Char('0'));
    }
    return {};
}

bool validateSingleRowMutationSafety(const QStringList &primaryKeyColumns,
                                     const QVariantList &keyValues,
                                     int expectedAffectedRows,
                                     QString *errorOut) {
    if (primaryKeyColumns.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("当前表缺少主键或唯一定位列，已阻止未带主键条件的单行修改/删除操作。");
        return false;
    }
    if (keyValues.size() != primaryKeyColumns.size()) {
        if (errorOut) *errorOut = QStringLiteral("主键值数量与主键列数量不匹配，无法安全定位唯一记录。");
        return false;
    }
    if (expectedAffectedRows > 1) {
        if (errorOut) *errorOut = quesail::trText(QStringLiteral("预期影响行数为 %1（超过单行安全上限），已阻止执行以防误删。")).arg(expectedAffectedRows);
        return false;
    }
    return true;
}
}
