#include "quesail/batch_object_rename.hpp"
#include "quesail/table_partition_ddl.hpp"
#include "quesail/table_ddl_comments.hpp"
#include "quesail/intersystems.hpp"
#include "quesail/i18n.hpp"
#include "quesail/materialize.hpp"
#include "table_column_type_meta.hpp"
#include "h2_objects.hpp"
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
#include "clickhouse_table.hpp"
#include "databend_table.hpp"
#include "quesail/spanner.hpp"
#include "quesail/hana.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/transwarp_catalog.hpp"
#include "quesail/kylin_catalog.hpp"
#include "quesail/ivorysql_identifiers.hpp"
#include "quesail/timescale_design.hpp"
#include "quesail/column_type_spec.hpp"
#include "quesail/table_design.hpp"
#include "table_design_rename.hpp"
#include "quesail/sql/compiler/mysql_numeric.hpp"
#include "quesail/manticore.hpp"
#include "quesail/access.hpp"
#include "quesail/view_design.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include "quesail/hive_catalog.hpp"
#include "quesail/spark_catalog.hpp"
#include "quesail/impala_catalog.hpp"
#include "quesail/query_context.hpp"
#include "jdbc_catalog.hpp"
#include "postgres_catalog_names.hpp"
#include "quesail/sql.hpp"
#include "table_design_internal.hpp"
#include "sqlserver_catalog_read.hpp"
#include "mysql_column_default.hpp"
#include "postgres_catalog_version.hpp"
#include "dolt_catalog.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/tdsql_table.hpp"
#include "quesail/goldendb.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/data_edit.hpp"
#include <QCryptographicHash>
#include <QRegularExpression>
#include <QVersionNumber>
#include <QSet>
#include <algorithm>
#include <stdexcept>
namespace quesail {
using design::tableDdlIdentifier;
using design::tableDdlName;

namespace {
using K=DatabaseKind;
QString genericJdbcPostgresTableId(Database&,const CatalogNode&,const Cancellation&);
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }
bool mysql(K k) { return quesail::isMySqlFamily(k); }
QString literal(QString s,K kind) {
    if (kind==K::Snowflake) return snowflakeLiteral(s);
    if (kind==K::DatabricksSql) return databricksLiteral(s);
    if (usesHiveFieldDdl(kind) || usesSparkObjectDialect(kind) || kind==K::Impala) return hiveSqlLiteral(s);
    if(mysql(kind)) return s.isEmpty() ? "''" : "CONVERT(0x"+QString::fromLatin1(s.toUtf8().toHex())+" USING utf8mb4)";
    if(usesPostgresCompatibleSql(kind)) s.replace("\\","\\\\");
    s.replace("'","''"); return (usesPostgresCompatibleSql(kind) ? "E'" : kind==K::SQLServer ? "N'" : "'")+s+"'";
}
void validate(const TableColumn& c,K k) {
    if(c.name.trimmed().isEmpty() || c.name.contains(QChar::Null))fail("字段名不能为空或包含空字符");
    const auto typeTokens=design::tokens(c.type,k);if(typeTokens.isEmpty())fail("请填写字段类型");int typeDepth=0;const auto first=typeTokens.first().text.toUpper();
    const QStringList forbidden{"DEFAULT","NOT","NULL","PRIMARY","UNIQUE","REFERENCES","CHECK","CONSTRAINT","COMMENT","COLLATE","AUTO_INCREMENT","GENERATED","IDENTITY","DROP","CREATE","ALTER","SELECT","INSERT","UPDATE","DELETE"};
    if (k==K::DatabricksSql || usesHiveFieldDdl(k) || usesSparkObjectDialect(k) || k==K::Impala) {
        int angles=0;
        for (const auto& token:typeTokens) {
            if (token.kind==sql::TokenKind::Comment || token.kind==sql::TokenKind::String)
                fail("字段类型不能包含字符串或注释。");
            if (token.kind==sql::TokenKind::Word && forbidden.contains(token.text.toUpper()))
                fail("字段类型栏请仅填写数据类型。");
            if (token.kind!=sql::TokenKind::Symbol) continue;
            if (token.text=="<") ++angles;
            else if (token.text==">" || token.text==">>") angles-=token.text.size();
            else if (token.text=="(") ++typeDepth;
            else if (token.text==")") --typeDepth;
            else if ((token.text!="," || (!angles && !typeDepth)) && (token.text!=":" || !angles))
                fail("字段类型格式无效。");
            if (angles<0 || typeDepth<0) fail("字段类型括号不匹配。");
        }
        if (angles || typeDepth) fail("字段类型括号不匹配。");
    } else for(const auto& t:typeTokens){if(t.kind==sql::TokenKind::Comment)fail("类型不能包含注释");if(t.kind==sql::TokenKind::Word && forbidden.contains(t.text.toUpper()))fail("类型栏请仅填写类型，属性使用对应控件");if(t.kind==sql::TokenKind::String && first!="ENUM" && first!="SET")fail("类型字符串仅用于 ENUM / SET");if(t.kind==sql::TokenKind::Symbol){if(t.text=="(")++typeDepth;else if(t.text==")"){if(--typeDepth<0)fail("类型括号不匹配");}else if(t.text!="," && t.text!="[" && t.text!="]" && t.text!=".")fail(quesail::trText(QStringLiteral("字段类型格式不支持：%1")).arg(c.type));else if(t.text=="," && typeDepth==0)fail("字段类型必须为单个类型");}}
    if(typeDepth)fail("类型括号不匹配");
    if(!c.generatedExpression.isEmpty()){design::expression(c.generatedExpression,k);if(!c.defaultExpression.isEmpty() || c.autoIncrement)fail("生成字段不能同时设置默认值或自增");}
    if(c.autoIncrement && !c.defaultExpression.isEmpty())fail("自增 / 标识字段不能同时设置默认值");
    if(k==K::DuckDb && c.autoIncrement) fail("DuckDB 自增字段请使用序列和 nextval() 默认值");
    if(k==K::Dameng && (!c.generatedExpression.isEmpty() || !c.collation.isEmpty()))
        fail("达梦生成表达式和字段排序规则请通过 SQL 修改");
    if(c.defaultExpression.trimmed().isEmpty())return;
    auto bytes=c.defaultExpression.toUtf8();auto lexed=sql::lex(std::string_view(bytes.constData(),bytes.size()),scriptDialect(k));int depth=0;
    if(!lexed.diagnostics.empty())fail("默认值表达式未闭合");
    for(auto t:lexed.tokens) {
        auto text=bytes.mid(t.begin,t.end-t.begin);
        if(t.kind==sql::TokenKind::Comment)fail("默认值不能包含注释");
        if(t.kind!=sql::TokenKind::Symbol)continue;
        if(text=="(")++depth;
        else if(text==")"){if(--depth<0)fail("默认值括号不匹配");}
        else if(text==";" || (text=="," && depth==0))fail("默认值必须是单个表达式");
    }
    if(depth)fail("默认值括号不匹配");
}
QString columnSql(const TableColumn& c,K k,bool attributes=true,const QString& damengVarcharUnit={}) {
    const QString normType = normalizeColumnTypeDimensions(k, c.type.trimmed());
    const ColumnTypeDimensionSpec dimSpec = columnTypeDimensionSpec(k, normType);
    if (dimSpec.isKnownBuiltin && dimSpec.allowsLength && !dimSpec.allowsScale && !extractColumnTypeDimensions(normType).scale.isEmpty())
        fail(quesail::trText(QString("字段 %1 的类型只接受一个长度参数，不能指定小数位。")).arg(c.name));
    const QString effectiveType = (c.autoIncrement && c.generatedExpression.isEmpty() && usesSerialAutoIncrement(k))
        ? design::serialAutoIncrementType(normType) : ((k == K::Dameng && !damengVarcharUnit.isEmpty()) ? applyDamengVarcharUnitPreference(normType, damengVarcharUnit) : normType);
    auto out=tableDdlIdentifier(c.name,k)+" "+effectiveType;
    if((usesHiveFieldDdl(k) || usesSparkObjectDialect(k) || k==K::Impala) && (c.autoIncrement || !c.generatedExpression.isEmpty() || !c.collation.isEmpty()))
        fail("此存储引擎的通用表设计不支持标识、生成列或列排序规则。");
    if(k==K::SQLite && c.autoIncrement){if(c.type.compare("INTEGER",Qt::CaseInsensitive)!=0 || !c.primaryKey)fail("SQLite 自增字段必须为 INTEGER 主键");out+=" PRIMARY KEY AUTOINCREMENT";}
    if (!c.collation.isEmpty()) {
        // New MySQL columns may have a different character set than the target table.
        if (usesStandardMySqlDialect(k) && c.originalName.isEmpty()) {
            static const QRegularExpression encodedType(
                R"(\s(?:CHARACTER\s+SET|CHARSET)\s+)", QRegularExpression::CaseInsensitiveOption);
            static const QRegularExpression collationName(R"(^([A-Za-z][A-Za-z0-9]*)_[A-Za-z0-9_]+\z)");
            const auto match = collationName.match(c.collation);
            if (match.hasMatch() && !encodedType.match(effectiveType).hasMatch())
                out += " CHARACTER SET " + match.captured(1);
        }
        out += " COLLATE " + tableDdlIdentifier(c.collation,k);
    }
    if (k == K::SQLServer && c.generatedExpression.isEmpty() && !c.protectedReason.isEmpty() &&
        (c.generation == "STORED" || c.generation == "VIRTUAL"))
        fail(quesail::trText(QStringLiteral("生成字段定义不可见")));
    if(!c.generatedExpression.isEmpty()) {
        design::expression(c.generatedExpression,k);
        if (k==K::SQLServer) {
            // Computed columns derive their type and collation from the expression.
            // Only a persisted expression accepts an explicit NOT NULL constraint.
            out = tableDdlIdentifier(c.name,k) + " AS (" + c.generatedExpression + ")";
            if (c.generation == "STORED") {
                out += " PERSISTED";
                if (!c.nullable || c.primaryKey) out += " NOT NULL";
            }
            return out;
        }
        else if(usesOracleSql(k) || k==K::YashanDb || k==K::DuckDb)out+=" GENERATED ALWAYS AS ("+c.generatedExpression+") VIRTUAL";
        else if (k==K::Snowflake) out+=" AS ("+c.generatedExpression+")";
        else if (k==K::DatabricksSql) out+=" GENERATED ALWAYS AS ("+c.generatedExpression+")";
        else if(k==K::Firebird)out+=" COMPUTED BY ("+c.generatedExpression+")"; else if(isH2Family(k) || k==K::HsqlDb || k==K::Derby || k==K::Db2)out+=" GENERATED ALWAYS AS ("+c.generatedExpression+")";
        else out+=" GENERATED ALWAYS AS ("+c.generatedExpression+") "+(c.generation=="VIRTUAL" && k!=K::PostgreSQL?"VIRTUAL":"STORED");
    }else {
        if(c.autoIncrement && k!=K::SQLite && !usesSerialAutoIncrement(k)) {
            if(mysql(k)) out+=" AUTO_INCREMENT";
            else if(k==K::SQLServer || k==K::Redshift) out+=" IDENTITY(1,1)";
            else if(k==K::Dameng) out+=c.attributes.startsWith("IDENTITY(") ? " "+c.attributes : " IDENTITY";
            else if(k==K::Snowflake) out+=" AUTOINCREMENT";
            else out+=" GENERATED "+QString(c.generation=="ALWAYS"?"ALWAYS":"BY DEFAULT")+" AS IDENTITY";
        }
        if (!c.defaultExpression.trimmed().isEmpty() &&
            !(c.defaultExpression.trimmed().compare(QLatin1String("NULL"), Qt::CaseInsensitive) == 0 &&
              (!c.nullable || c.primaryKey)))
            out += " DEFAULT " + c.defaultExpression.trimmed();
    }
    if(!c.nullable || c.primaryKey || ((k==K::Dameng || k==K::Firebird) && c.autoIncrement))
        out+=k==K::Hive ? " NOT NULL ENABLE" : " NOT NULL";
    else if(!usesHiveFieldDdl(k) && !usesSparkObjectDialect(k) && k!=K::Impala && k!=K::SQLite && k!=K::Firebird && k!=K::Db2 && k!=K::DatabricksSql && c.generatedExpression.isEmpty())out+=" NULL";
    if(attributes && !c.attributes.isEmpty())out+=" "+c.attributes;
    if(mysql(k) && !c.comment.isEmpty())out+=" COMMENT "+design::ddlLiteral(c.comment,k);
    if ((k==K::Snowflake || k==K::DatabricksSql || usesHiveFieldDdl(k) || usesSparkObjectDialect(k) || k==K::Impala) && !c.comment.isEmpty()) out+=" COMMENT "+literal(c.comment,k);
    return out;
}
QStringList primary(const TableDefinition& d,bool original=false) {
    QVector<TableColumn> cols;for(auto c:d.columns)if(c.primaryKey)cols<<c;
    std::stable_sort(cols.begin(),cols.end(),[](auto a,auto b){return a.primaryKey<b.primaryKey;});
    QStringList out;for(auto c:cols)out<<(original ? c.originalName : c.name);return out;
}
bool sameProperties(const TableColumn& a,const TableColumn& b) {
    return std::tie(a.type,a.nullable,a.defaultExpression,a.primaryKey,a.comment,a.autoIncrement,a.generatedExpression,a.generation,a.collation,a.attributes)==std::tie(b.type,b.nullable,b.defaultExpression,b.primaryKey,b.comment,b.autoIncrement,b.generatedExpression,b.generation,b.collation,b.attributes);
}
QueryResult checked(Database& db,const QString& sql,const Cancellation& cancel,QueryLimits limits={}) {
    auto r=db.execute(sql,limits,cancel);if(r.cancelled)fail("操作已停止");if(!r.error.isEmpty())fail(r.error);
    if(r.truncated || r.cellTruncated)fail("表结构超过读取上限，未加载不完整结构");return r;
}

int mySqlIntegerWidth(const QString& type) {
    static const QRegularExpression separator(R"([(\s])");
    return sql::compiler::mysqlIntegerBits(type.trimmed().section(separator, 0, 0).toUpper().toStdString());
}

bool mySqlUnsignedColumn(const QString& type) {
    // ZEROFILL implies UNSIGNED even if only ZEROFILL was written.
    static const QRegularExpression modifier(R"(\b(?:unsigned|zerofill)\b)", QRegularExpression::CaseInsensitiveOption);
    return modifier.match(type).hasMatch();
}

void validateMySqlForeignKeys(Database& db, const ConnectionProfile& profile, const TableDefinition& before,
                              const TableDefinition& after, const Cancellation& cancel) {
    const auto localColumn = [&](const QString& name) -> const TableColumn* {
        for (const auto& field : after.columns)
            if (field.name.compare(name, Qt::CaseInsensitive) == 0) return &field;
        return nullptr;
    };
    for (const auto& key : after.objects) {
        if (key.kind != TableObjectKind::ForeignKey || before.objects.contains(key)) continue;
        const auto database = key.referenceSchema.isEmpty() ? after.node.database : key.referenceSchema;
        if (database.isEmpty() || key.referenceTable.isEmpty()) continue;
        const bool self = database == after.node.database && key.referenceTable == after.node.object;
        if (profile.driver == K::OceanBase && !self) {
            const auto container = oceanBaseMaterializedContainers(db, database, cancel, key.referenceTable)
                .value(key.referenceTable);
            if (!container.isEmpty())
                fail(quesail::trText(QString("外键 %1 不能引用物化视图 %2 的内部容器表 %3.%4。请选择有主键或相应索引的普通表。"))
                     .arg(key.name, container, database, key.referenceTable));
        }
        QHash<QString, QPair<QString, QString>> parentColumns;
        if (self) {
            for (const auto& field : after.columns)
                parentColumns.insert(field.name.toCaseFolded(), {field.type, field.collation});
        } else {
            QueryResult metadata;
            try {
                metadata = db.executeBound("SELECT COLUMN_NAME,COLUMN_TYPE,COLLATION_NAME "
                    "FROM information_schema.COLUMNS WHERE TABLE_SCHEMA=? AND TABLE_NAME=?",
                    {database, key.referenceTable}, {4096, 2 * 1024 * 1024, 8192}, cancel);
            } catch (const std::exception&) {
                continue; // The server still validates when catalog access is unavailable.
            }
            if (metadata.cancelled || cancel->load()) fail("保存已停止");
            if (!metadata.error.isEmpty() || metadata.truncated || metadata.cellTruncated || metadata.rows.isEmpty())
                continue;
            for (const auto& row : metadata.rows)
                parentColumns.insert(row.value(0).toString().toCaseFolded(),
                                     {row.value(1).toString(), row.value(2).toString()});
        }
        if (!self && !key.referenceColumns.isEmpty()) {
            QueryResult indexes;
            try {
                indexes = db.executeBound("SELECT INDEX_NAME,SEQ_IN_INDEX,COLUMN_NAME,SUB_PART "
                    "FROM information_schema.STATISTICS WHERE TABLE_SCHEMA=? AND TABLE_NAME=? "
                    "ORDER BY INDEX_NAME,SEQ_IN_INDEX", {database, key.referenceTable},
                    {4096, 2 * 1024 * 1024, 1024}, cancel);
            } catch (const std::exception&) {
                // When catalog access is denied, leave the decision to the server.
                indexes.error = "索引目录不可读取";
            }
            if (indexes.cancelled || cancel->load()) fail("保存已停止");
            if (indexes.error.isEmpty() && !indexes.truncated && !indexes.cellTruncated) {
                QHash<QString, int> matched;
                for (const auto& row : indexes.rows) {
                    const int position = row.value(1).toInt() - 1;
                    if (position >= 0 && position < key.referenceColumns.size() &&
                        matched.value(row.value(0).toString()) == position && row.value(3).isNull() &&
                        row.value(2).toString().compare(key.referenceColumns[position], Qt::CaseInsensitive) == 0)
                        ++matched[row.value(0).toString()];
                }
                if (!matched.values().contains(key.referenceColumns.size()))
                    fail(quesail::trText(QString("外键 %1 引用 %2.%3 (%4)，父表没有按该顺序起始的完整字段索引。"))
                         .arg(key.name, database, key.referenceTable, key.referenceColumns.join("、")));
            }
        }
        for (int i = 0; i < key.columns.size() && i < key.referenceColumns.size(); ++i) {
            const auto* from = localColumn(key.columns[i]);
            if (!from) continue;
            const auto target = key.referenceColumns[i];
            const auto to = parentColumns.constFind(target.toCaseFolded());
            if (to == parentColumns.cend())
                fail(quesail::trText(QString("外键 %1 引用的字段不存在：%2.%3.%4")).arg(key.name, database, key.referenceTable, target));
            const int localWidth = mySqlIntegerWidth(from->type);
            const int parentWidth = mySqlIntegerWidth(to->first);
            static const QRegularExpression character(R"(^(?:var)?char\b)", QRegularExpression::CaseInsensitiveOption);
            const bool incompatible = (localWidth && parentWidth && (localWidth != parentWidth ||
                mySqlUnsignedColumn(from->type) != mySqlUnsignedColumn(to->first))) ||
                (localWidth && character.match(to->first).hasMatch()) ||
                (parentWidth && character.match(from->type).hasMatch());
            if (incompatible)
                fail(quesail::trText(QString("外键 %1 的字段类型不匹配：%2（%3）引用 %4.%5.%6（%7）。请统一两端类型和整数符号。"))
                    .arg(key.name, from->name, from->type, database, key.referenceTable, target, to->first));
            const auto collation = from->collation.isEmpty() ? after.collation : from->collation;
            if (!collation.isEmpty() && !to->second.isEmpty() && collation.compare(to->second, Qt::CaseInsensitive) != 0)
                fail(quesail::trText(QString("外键 %1 的字符排序规则不匹配：%2（%3）引用 %4.%5.%6（%7）。"))
                    .arg(key.name, from->name, collation, database, key.referenceTable, target, to->second));
        }
    }
}

void executeTableDdl(Database& db, const ConnectionProfile& profile, const CatalogNode& node,
                     const QString& sql, const Cancellation& cancel) {
    const auto execute=[&] {
        const auto response=db.executeDefinition(sql,{},cancel);
        if (response.cancelled) fail("保存已停止");
        if (!response.error.isEmpty()) {
            auto error = response.error;
            if (profile.driver == K::OceanBase &&
                error.contains("Alter mv container table not supported", Qt::CaseInsensitive))
                error += "\n该表由物化视图管理，修改主键或字段请在普通基表上操作。";
            if (isMySqlFamily(profile.driver) && sql.contains("FOREIGN KEY", Qt::CaseInsensitive) &&
                error.contains("foreign key", Qt::CaseInsensitive))
                error += "\n请核对引用表和字段、两端类型与字符排序规则、父表索引及现有数据是否存在孤立引用。";
            fail(error);
        }
    };
    const auto table=tableQualifiedName(profile,node);
    const auto dropPrefix="DROP INDEX "+table+"@";
    const QString cascade=" CASCADE";
    if (profile.driver!=K::CockroachDb || !sql.startsWith(dropPrefix) || !sql.endsWith(cascade)) {
        execute();
        return;
    }
    const auto index=design::unquote(sql.mid(dropPrefix.size(),sql.size()-dropPrefix.size()-cascade.size()));
    checked(db,"BEGIN ISOLATION LEVEL SERIALIZABLE",cancel);
    try {
        // CockroachDB needs CASCADE to remove the index's own UNIQUE constraint.
        // Check for independent foreign keys within the same serializable transaction.
        checked(db,"SET LOCAL autocommit_before_ddl=off",cancel);
        const auto dependents=checked(db,"SELECT f.conname FROM pg_catalog.pg_constraint f "
            "JOIN pg_catalog.pg_index i ON i.indexrelid=f.conindid "
            "JOIN pg_catalog.pg_class c ON c.oid=i.indexrelid WHERE f.contype='f' AND i.indrelid="+
            literal(table,profile.driver)+"::regclass AND c.relname="+literal(index,profile.driver)+" LIMIT 1",cancel);
        if (!dependents.rows.isEmpty()) fail("此唯一约束被外键引用，请先处理依赖关系");
        execute();
        checked(db,"COMMIT",cancel);
    } catch (...) {
        try { checked(db,"ROLLBACK",cancellation()); } catch (...) {}
        throw;
    }
}
}
QString tableQualifiedName(const ConnectionProfile& p,const CatalogNode& n) {
    if (isInterSystems(p.driver)) return interSystemsRelationName(n,p.driver);
    if (p.driver==K::Materialize) return materializeQualifiedName(n);
    if (p.driver==K::Dremio) return dremioObjectName(n);
    if (p.driver==K::QuestDb) return questDbName(n);
    if (p.driver==K::Tdengine) return tdengineName(n);
    if (p.driver==K::IoTDb) return iotdbObjectName(p,n);
    if (p.driver==K::KwDb) return kwdbQualifiedName(n);
    if (p.driver==K::CnosDb) return cnosDbName(n);
    if (hasAnalyticalJdbcWorkbench(p.driver)) return analyticalJdbcName(p,n);
    if (hasOlapWorkbench(p.driver)) return olapName(p,n);
    if (p.driver==K::Databend) return databendTableName(p,n);
    if (p.driver==K::ClickHouse) return clickHouseTableName(p,n);
    if (p.driver==K::BigQuery) return bigQueryRelationName(p,n);
    if (isSpanner(p.driver)) return spannerObjectName(p,n);
    if (p.driver==K::ManticoreSearch) return manticoreTableName(n);
    if (p.driver==K::Access) return accessTableName(n);
    if (p.driver==K::Kylin) return kylinQualifiedName(n);
    if (usesTranswarpWarehouse(p.driver)) return transwarpQualifiedName(p,n);
    if (p.driver==K::Snowflake) return snowflakeQualifiedName(p,n);
    if (p.driver==K::DatabricksSql) return databricksQualifiedName(p,n);
    if (usesSparkObjectDialect(p.driver)) return sparkQualifiedName(p,n);
    if (p.driver==K::Impala) return impalaQualifiedName(p,n);
    if(isTrinoFamily(p.driver) || n.kind=="view" || n.kind=="materializedView")return viewQualifiedName(p,n);
    QStringList parts;
    if(mysql(p.driver) && !n.database.isEmpty())parts<<n.database;
    else {
        if(p.driver==K::DuckDb && !n.database.isEmpty() && n.database!=p.database)parts<<n.database;
        if(p.driver!=K::Firebird && !n.schema.isEmpty())parts<<n.schema;
    }
    parts<<n.object;for(auto& part:parts)part=quoteIdentifier(part,p.driver);return parts.join('.');
}
QHash<QString, QString> oceanBaseMaterializedContainers(Database& db, const QString& database,
                                                        const Cancellation& cancel, const QString& table) {
    QHash<QString, QString> containers;
    if (database.isEmpty()) return containers;
    QString sql = "SELECT CONTAINER_NAME,MVIEW_NAME FROM oceanbase.DBA_MVIEWS WHERE BINARY OWNER=BINARY ?";
    QVector<QVariant> bindings{database};
    if (!table.isEmpty()) {
        sql += " AND BINARY CONTAINER_NAME=BINARY ?";
        bindings << table;
    }
    try {
        const auto result = db.executeBound(sql, bindings, {4096, 2*1024*1024, 1024}, cancel);
        if (result.error.isEmpty() && !result.cancelled && !result.truncated && !result.cellTruncated)
            for (const auto& row : result.rows)
                if (!row.value(0).toString().isEmpty() && !row.value(1).toString().isEmpty())
                    containers.insert(row.value(0).toString(), row.value(1).toString());
    } catch (const std::exception&) {
        // Optional catalog access on versions and tenants without materialized views.
    }
    return containers;
}

QStringList oceanBaseMaterializedDependents(Database& db, const QString& database, const QString& table,
                                            const Cancellation& cancel) {
    QStringList dependents;
    if (database.isEmpty() || table.isEmpty()) return dependents;
    try {
        const auto result = db.executeBound(
            "SELECT DISTINCT m.MVIEW_NAME FROM information_schema.VIEW_TABLE_USAGE u "
            "JOIN oceanbase.DBA_MVIEWS m ON m.OWNER=u.VIEW_SCHEMA AND m.MVIEW_NAME=u.VIEW_NAME "
            "WHERE BINARY u.TABLE_SCHEMA=BINARY ? AND BINARY u.TABLE_NAME=BINARY ? "
            "AND BINARY u.VIEW_SCHEMA=BINARY ? ORDER BY m.MVIEW_NAME",
            {database, table, database}, {128, 1024*1024, 1024}, cancel);
        if (result.error.isEmpty() && !result.cancelled && !result.truncated && !result.cellTruncated)
            for (const auto& row : result.rows) {
                const auto name = row.value(0).toString();
                if (!name.isEmpty() && !dependents.contains(name)) dependents << name;
            }
    } catch (const std::exception&) {
        // Optional catalog access. Execution re-checks dependencies separately.
    }
    return dependents;
}

QHash<QString, QStringList> oceanBaseMaterializedDependents(Database& db, const QString& database,
                                                            const Cancellation& cancel) {
    QHash<QString, QStringList> dependents;
    if (database.isEmpty()) return dependents;
    try {
        const auto result = db.executeBound(
            "SELECT u.TABLE_NAME,m.MVIEW_NAME FROM information_schema.VIEW_TABLE_USAGE u "
            "JOIN oceanbase.DBA_MVIEWS m ON m.OWNER=u.VIEW_SCHEMA AND m.MVIEW_NAME=u.VIEW_NAME "
            "WHERE BINARY u.TABLE_SCHEMA=BINARY ? AND BINARY u.VIEW_SCHEMA=BINARY ? "
            "ORDER BY u.TABLE_NAME,m.MVIEW_NAME",
            {database, database}, {50000, 8*1024*1024, 4096}, cancel);
        if (result.error.isEmpty() && !result.cancelled && !result.truncated && !result.cellTruncated)
            for (const auto& row : result.rows) {
                const auto table = row.value(0).toString();
                const auto view = row.value(1).toString();
                if (table.isEmpty() || view.isEmpty()) continue;
                auto& views = dependents[table];
                if (!views.contains(view)) views << view;
            }
    } catch (const std::exception&) {
        // Optional catalog access on versions and tenants without materialized views.
    }
    return dependents;
}

// DM JDBC can omit both the character unit and the column remarks. Fetch
// those together for this table only; older catalogs may expose just one view.
static void completeDamengColumns(Database &db, TableDefinition &table, const Cancellation &cancel) {
    const bool lengths = std::any_of(table.columns.cbegin(), table.columns.cend(), [](const auto &column) {
        const auto base = column.type.section('(',0,0).trimmed().toUpper();
        return base == "VARCHAR" || base == "VARCHAR2" || base == "CHAR";
    });
    const bool comments = std::any_of(table.columns.cbegin(), table.columns.cend(),
                                      [](const auto &column) { return column.comment.isEmpty(); });
    if (!lengths && !comments) return;

    const auto read = [&](const QString &sql) -> std::optional<QueryResult> {
        if (cancel && cancel->load()) fail("操作已停止");
        QueryResult result;
        try {
            result = db.executeBound(sql, {table.node.schema, table.node.object},
                                     {2048, 2*1024*1024, 16384}, cancel);
        } catch (const std::exception &) {
            if (cancel && cancel->load()) throw;
            return {};
        }
        if (result.cancelled || (cancel && cancel->load())) fail("操作已停止");
        if (!result.error.isEmpty() || result.truncated || result.cellTruncated) return {};
        return result;
    };
    const auto apply = [&](const QueryResult &result, bool withLengths, int commentIndex) {
        QHash<QString,int> rows, folded;
        QSet<QString> duplicates;
        for (int i=0; i<result.rows.size(); ++i) {
            const auto name = result.rows.at(i).value(0).toString();
            if (name.isEmpty()) continue;
            rows.insert(name, i);
            const auto key = name.toUpper();
            if (folded.contains(key)) duplicates.insert(key);
            folded.insert(key, i);
        }
        QSet<QString> seen;
        for (const auto &column : std::as_const(table.columns)) {
            const auto key = column.name.toUpper();
            if (seen.contains(key)) duplicates.insert(key);
            seen.insert(key);
        }
        for (auto &column : table.columns) {
            // Only fold if both catalogs identify a unique column.
            const auto key = column.name.toUpper();
            const auto index = rows.value(column.name, duplicates.contains(key) ? -1 : folded.value(key,-1));
            if (index < 0) continue;
            const auto &row = result.rows.at(index);
            if (withLengths)
                column.type = normalizeDamengCharacterType(column.type, row.value(2).toString(),
                                                            row.value(3).toInt(), row.value(4).toInt(), "auto");
            if (commentIndex >= 0 && column.comment.isEmpty()) column.comment = row.value(commentIndex).toString();
        }
    };
    if (lengths && comments) {
        const auto both = read("SELECT c.column_name,c.data_type,c.char_used,c.char_length,c.data_length,r.comments "
                               "FROM SYS.ALL_TAB_COLUMNS c LEFT JOIN SYS.ALL_COL_COMMENTS r "
                               "ON r.owner=c.owner AND r.table_name=c.table_name AND r.column_name=c.column_name "
                               "WHERE c.owner=? AND c.table_name=?");
        if (both) {
            apply(*both, true, 5);
            return;
        }
    }
    if (lengths) {
        if (const auto result = read("SELECT column_name,data_type,char_used,char_length,data_length "
                                     "FROM SYS.ALL_TAB_COLUMNS WHERE owner=? AND table_name=?"))
            apply(*result, true, -1);
    }
    if (comments) {
        if (const auto result = read("SELECT column_name,comments FROM SYS.ALL_COL_COMMENTS "
                                     "WHERE owner=? AND table_name=?"))
            apply(*result, false, 1);
    }
}

TableDefinition readTableDefinition(Database& db,const ConnectionProfile& p,const CatalogNode& node,const Cancellation& cancel,bool details) {
    if (isGenericJdbc(p.driver)) {
        auto table=readGenericJdbcTable(db,node,cancel,details);
        if (details && genericJdbcTableDesignDialect(table.node)==K::PostgreSQL)
            table.node.key=genericJdbcPostgresTableId(db,table.node,cancel);
        if (details && genericJdbcTableDesignDialect(table.node)==K::PostgreSQL && table.node.key.isEmpty())
            table.node.tableProperties.remove("jdbcTableDesignProduct");
        return table;
    }
    if (isInterSystems(p.driver)) return readInterSystemsTable(db,p,node,cancel,details);
    if (p.driver==K::Materialize) return readMaterializeTable(db,p,node,cancel,details);
    if (p.driver==K::RisingWave) return readRisingWaveTable(db,p,node,cancel,details);
    if (p.driver==K::Dremio) return readDremioTable(db,node,cancel,details);
    if (p.driver==K::GBase8a && node.kind=="materializedView") {
        const auto materialized=readGbaseMaterializedView(db,p,node,cancel);
        auto relation=materialized.node;
        relation.kind="view";
        auto fields=readAnalyticalJdbcTable(db,p,relation,cancel,details);
        fields.node=materialized.node;
        return fields;
    }
    if (p.driver==K::H2 && node.kind=="materializedView") return readH2MaterializedColumns(db,p,node,cancel);
    if (isTrinoFamily(p.driver)) {
        auto target = node;
        if (target.database.isEmpty()) target.database = p.database;
        if (target.database.isEmpty() || target.schema.isEmpty() || target.object.isEmpty())
            fail("请选择 Catalog 与 Schema 下的表或视图。");
        const auto name = tableQualifiedName(p,target);
        const auto fields = checked(db,"SHOW COLUMNS FROM "+name,cancel,{4096,4*1024*1024,16384});
        if (fields.rows.isEmpty() || fields.truncated || fields.cellTruncated)
            fail("未完整读取表字段。");
        TableDefinition definition;
        definition.exists = true;
        definition.node = target;
        for (const auto& row : fields.rows) {
            TableColumn field;
            field.name = field.originalName = row.value(0).toString();
            field.type = row.value(1).toString();
            field.comment = row.value(3).toString();
            if (field.name.isEmpty() || field.type.isEmpty()) fail("字段目录不完整。");
            definition.columns << field;
        }
        definition.detailsLoaded = details;
        if (details) {
            const auto catalog=quoteIdentifier(target.database,p.driver);
            const auto attributes=db.executeBound("SELECT column_name,is_nullable,column_default FROM "+catalog+
                ".information_schema.columns WHERE table_schema=? AND table_name=? ORDER BY ordinal_position",
                {target.schema,target.object},{4096,4*1024*1024,16384},cancel);
            if (attributes.cancelled || cancel->load()) fail("操作已停止。");
            if (!attributes.error.isEmpty()) fail(attributes.error);
            if (attributes.truncated || attributes.cellTruncated || attributes.rows.size()!=definition.columns.size())
                fail("未读到完整字段属性。");
            for (int i=0;i<definition.columns.size();++i) {
                auto& field=definition.columns[i];
                const auto& attribute=attributes.rows[i];
                const auto nullable=attribute.value(1).toString();
                if (attribute.value(0).toString()!=field.name || (nullable!="YES" && nullable!="NO"))
                    fail("字段目录发生变化，请刷新。");
                field.nullable=nullable=="YES";
                field.defaultExpression=attribute.value(2).toString();
            }
            const auto source = checked(db,definitionSql(p,target),cancel,{2,4*1024*1024,1048576});
            definition.rawSql = source.rows.value(0).value(0).toString();
            if (source.rows.size()!=1 || source.truncated || source.cellTruncated || definition.rawSql.isEmpty())
                fail("未完整读取原生对象定义。");
            if (p.driver==K::PrestoSql && target.kind=="table") {
                const auto tokens=design::tokens(definition.rawSql,p.driver);
                int depth=0, fieldIndex=-1;
                bool expectingName=false;
                for (int i=0;i<tokens.size();++i) {
                    const auto& token=tokens[i];
                    if (token.text=="(") { if (++depth==1) expectingName=true; continue; }
                    if (token.text==")") { if (--depth==0) break; continue; }
                    if (depth!=1) continue;
                    if (token.text==",") { expectingName=true; continue; }
                    if (expectingName) {
                        ++fieldIndex;
                        if (fieldIndex>=definition.columns.size() ||
                            design::unquote(token.text)!=definition.columns[fieldIndex].name)
                            fail("PrestoSQL 字段定义与目录不一致。");
                        expectingName=false;
                    } else if (token.kind==sql::TokenKind::Word && token.text.compare("NOT",Qt::CaseInsensitive)==0 &&
                        tokens.value(i+1).kind==sql::TokenKind::Word &&
                        tokens.value(i+1).text.compare("NULL",Qt::CaseInsensitive)==0)
                        definition.columns[fieldIndex].nullable=false;
                }
                if (fieldIndex+1!=definition.columns.size()) fail("PrestoSQL 原生字段定义不完整。");
            }
        }
        return definition;
    }
    if (p.driver==K::QuestDb) return readQuestDbTable(db,node,cancel,details);
    if (p.driver==K::Tdengine) return readTdengineTable(db,node,cancel,details);
    if (p.driver==K::IoTDb) return readIoTDbTable(db,p,node,cancel,details);
    if (p.driver==K::KwDb) return readKwDbTable(db,p,node,cancel,details);
    if (p.driver==K::CnosDb) return readCnosDbTable(db,p,node,cancel,details);
    if (p.driver==K::Ignite3) return readIgnite3Table(db,node,cancel,details);
    if (p.driver==K::Ignite2) return readIgnite2Table(db,node,cancel,details);
    if (hasAnalyticalJdbcWorkbench(p.driver)) return readAnalyticalJdbcTable(db,p,node,cancel,details);
    if (hasOlapWorkbench(p.driver)) return readOlapTable(db,p,node,cancel,details);
    if (p.driver==K::Databend) return readDatabendTable(db,p,node,cancel,details);
    if (p.driver==K::ClickHouse) return readClickHouseTable(db,p,node,cancel,details);
    if (p.driver==K::SapHana) return readHanaTable(db,p,node,cancel,details);
    if (isSpanner(p.driver)) return readSpannerTable(db,p,node,cancel,details);
    if (p.driver==K::BigQuery) return readBigQueryTable(db,p,node,cancel,details);
    if (p.driver==K::ManticoreSearch) return readManticoreTable(db,node,cancel,details);
    if (p.driver==K::Access) return readAccessTable(db,node,cancel,details);
    if (isCqlFamily(p.driver)) return readCqlDataSchema(db,p,node,cancel);
    if (p.driver==K::Kylin) return readKylinTable(db,p,node,cancel);
    if (usesTranswarpWarehouse(p.driver)) return readTranswarpTable(db,p,node,cancel,details);
    if (p.driver==K::Snowflake) return readSnowflakeTable(db,p,node,cancel,details);
    if (p.driver==K::DatabricksSql) return readDatabricksTable(db,p,node,cancel,details);
    if (p.driver==K::Hive) return readHiveTable(db,p,node,cancel,details);
    if (usesSparkObjectDialect(p.driver)) return readSparkTable(db,p,node,cancel,details);
    if (p.driver==K::Impala) return readImpalaTable(db,p,node,cancel,details);
    if (usesOracleSql(p.driver) && node.schema.isEmpty()) {
        auto target = node;
        target.schema = checked(db, "SELECT SYS_CONTEXT('USERENV','CURRENT_SCHEMA') FROM dual", cancel)
            .rows.value(0).value(0).toString();
        if (target.schema.isEmpty()) fail("无法读取当前 Schema");
        return readTableDefinition(db, p, target, cancel, details);
    }
    if (usesNativePostgres(p.driver) && (node.kind == "partition" || node.kind == "subpartition")) {
        const auto partName = node.tableProperties.value("partitionName").toString();
        if (!partName.isEmpty()) { auto t = node; t.kind = "table"; t.object = t.name = partName; if (const auto ps = node.tableProperties.value("partitionSchema").toString(); !ps.isEmpty()) t.schema = ps; return readTableDefinition(db, p, t, cancel, details); }
    }
    if ((usesNativePostgres(p.driver) || isDistributedPostgres(p.driver) || p.driver==K::Doltgres) && node.schema.isEmpty()) {
        auto target=node;
        target.schema=checked(db,"SELECT current_schema()",cancel).rows.value(0).value(0).toString();
        if (target.schema.isEmpty()) fail("无法读取当前 Schema");
        return readTableDefinition(db,p,target,cancel,details);
    }
    if (p.driver == K::Firebird) return design::readFirebirdTable(db, node, cancel, details);
    if (usesInformixObjectCatalog(p.driver)) return readInformixTable(db,node,cancel,p.driver);
    if (p.driver == K::DuckDb) { auto table = design::readDuckDbTable(db, node, cancel, details); design::enrichTableColumnTypeMetadata(db, p, table, cancel); return table; }
    if (usesSchemaOnlyJdbc(p.driver)) {
        auto target = node;
        target.database.clear();
        if (target.schema.isEmpty()) {
            const auto sql = p.driver == K::Dameng ? "SELECT SF_GET_SCHEMA_NAME_BY_ID(CURRENT_SCHID()) FROM SYS.SYSDUAL"
                : "SELECT SYS_CONTEXT('USERENV','CURRENT_SCHEMA') FROM dual";
            const auto result = checked(db, sql, cancel);
            target.schema = result.rows.value(0).value(0).toString();
            if (target.schema.isEmpty()) fail("无法读取当前 Schema");
        }
        auto table = readJdbcTable(db, target, cancel);
        if (p.driver == K::Dameng && node.kind == "table") completeDamengColumns(db,table,cancel);
        if (p.driver == K::YashanDb && node.kind == "table") {
            const auto identities = db.executeBound("SELECT column_name,generation_type FROM SYS.ALL_TAB_IDENTITY_COLS "
                "WHERE owner=? AND table_name=? ORDER BY column_name", {target.schema,target.object},
                {512,1024*1024,8192}, cancel);
            if (identities.cancelled || cancel->load()) fail("操作已停止");
            if (!identities.error.isEmpty()) fail(identities.error);
            if (identities.truncated || identities.cellTruncated) fail("崖山标识列目录不完整");
            for (const auto& identity : identities.rows)
                for (auto& column : table.columns)
                    if (column.name == identity.value(0).toString()) {
                        column.autoIncrement = true;
                        column.generation = identity.value(1).toString();
                        column.protectedReason = "已有标识字段请通过 SQL 编辑";
                    }
        }
        table.detailsLoaded = false;
        if (details && node.kind != "view") readTableDetails(db, p, table, cancel);
        return table;
    }
    if (usesVerifiedJdbcBaseTables(p.driver)) {
        auto table=readJdbcTable(db,node,cancel,node.kind=="table",true);
        enrichVerifiedJdbcTableComments(db,p.driver,table,cancel);
        if (node.kind=="table") {
            table.node.key=verifiedJdbcTableIdentity(db,p.driver,node,cancel);
            table.node.tableProperties["verifiedJdbcWritable"]=!table.node.key.isEmpty();
        }
        return table;
    }
    if(usesJdbcCatalog(p.driver)){
        auto target = node;
        if ((usesPostgresTableDesignJdbc(p.driver) || p.driver == K::Db2 || isH2Family(p.driver) || p.driver==K::HsqlDb || p.driver==K::Derby ||
             hasGaussDatabaseNode(p.driver)) && target.schema.isEmpty()) {
            const auto sql = (p.driver == K::Db2 || p.driver==K::Derby) ? "VALUES CURRENT SCHEMA"
                : p.driver==K::HsqlDb ? "VALUES CURRENT_SCHEMA"
                : isH2Family(p.driver) ? "SELECT CURRENT_SCHEMA" : "SELECT current_schema()";
            target.schema = checked(db, sql, cancel).rows.value(0).value(0).toString();
            if (target.schema.isEmpty()) fail("无法读取当前 Schema");
        }
        if (hasGaussDatabaseNode(p.driver) || usesPostgresDatabaseCatalogJdbc(p.driver))
            target.database=requirePostgresJdbcDatabase(db,target.database,cancel,p.driver);
        // Metadata searches use patterns. Some drivers still return rows for
        // siblings or another schema even when underscores have been escaped.
        const bool exactScope = usesPostgresTableDesignJdbc(p.driver) ||
                                p.driver==K::HsqlDb || p.driver==K::Derby;
        auto table = readJdbcTable(db,target,cancel,node.kind!="view",exactScope);
        if (p.driver==K::Derby && node.kind=="table" && !isSystemCatalogNode(p.driver,table.node)) {
            table.node.key=derbyTableId(db,table.node,cancel);
            if (table.node.key.isEmpty()) fail("无法确认 Derby 基表身份。");
        }
        if (hasJdbcTableObjects(p.driver) && node.kind!="view") table.detailsLoaded=false;
        if (details && hasJdbcTableObjects(p.driver) && node.kind!="view") readTableDetails(db,p,table,cancel);
        if (usesPostgresCompatibleSql(p.driver)) design::enrichTableColumnTypeMetadata(db, p, table, cancel);
        return table;
    }
    TableDefinition out;out.node=node;out.exists=true;const auto k=p.driver;
    auto lit=[&](QString x){return literal(x,k);};
    auto filter=" WHERE table_schema="+lit(node.schema)+" AND table_name="+lit(node.object);
    QueryResult r;
    if(k==K::SQLite || usesRemoteSqliteDialect(k)) {
        if (k==K::CloudflareD1) {
            r=checked(db,"PRAGMA main.table_xinfo("+quoteIdentifier(node.object,k)+")",cancel);
            if (r.truncated || r.cellTruncated) fail("D1 字段目录读取不完整。");
            for (auto& row : r.rows) {
                if (row.size()!=7) fail("D1 字段目录格式无效。");
                row.removeFirst();
            }
        } else {
            r=checked(db,"SELECT name,type,[notnull],dflt_value,pk,hidden FROM pragma_table_xinfo("+lit(node.object)+","+lit(node.schema.isEmpty()?"main":node.schema)+") ORDER BY cid",cancel);
        }
        for(auto row:r.rows) {TableColumn c;c.originalName=c.name=row[0].toString();c.type=row[1].toString();if(c.type.isEmpty())c.type="BLOB";c.nullable=!row[2].toBool();c.defaultExpression=row[3].toString();c.primaryKey=row[4].toInt();if(c.primaryKey)c.nullable=false;if(row[5].toInt())c.protectedReason="生成字段请使用 SQL 修改";out.columns<<c;}
    } else if(mysql(k)) {
        if (k==K::OceanBase && node.kind=="table" && details) {
            const auto view = oceanBaseMaterializedContainers(db, node.database, cancel, node.object).value(node.object);
            if (!view.isEmpty()) out.node.tableProperties["oceanbaseContainerView"] = view;
        }
        if(k==K::MariaDB){auto mode=checked(db,"SELECT @@SESSION.sql_mode",cancel);if(!mode.rows.isEmpty())out.sqlMode=mode.rows[0][0].toString();}
        filter=" WHERE table_schema="+lit(node.database)+" AND table_name="+lit(node.object);
        r=checked(db,"SELECT column_name,column_type,is_nullable,column_default,column_key,extra,collation_name,column_comment,generation_expression FROM information_schema.columns"+filter+" ORDER BY ordinal_position",cancel);
        int pk=0;
        for(auto row:r.rows) {
            TableColumn c;c.originalName=c.name=row[0].toString();c.type=row[1].toString();c.nullable=row[2].toString()=="YES";if(row[4].toString()=="PRI")c.primaryKey=++pk;
            auto extra=row[5].toString();
            if (!row[3].isNull()) {
                const auto raw = row[3].toString();
                if (k == K::MariaDB)
                    c.defaultExpression = normalizeMariaDbColumnDefault(raw, out.sqlMode.split(',').contains("NO_BACKSLASH_ESCAPES"), c.protectedReason);
                else
                    c.defaultExpression = design::mysqlColumnDefault(raw, c.type, extra, c.protectedReason);
            }
            extra.remove(QRegularExpression("\\bDEFAULT_GENERATED\\b",QRegularExpression::CaseInsensitiveOption));
            c.collation=row[6].toString();
            c.attributes+=extra.trimmed();
            c.comment=row[7].toString();c.autoIncrement=extra.contains("auto_increment",Qt::CaseInsensitive);c.attributes.remove(QRegularExpression("\\bauto_increment\\b",QRegularExpression::CaseInsensitiveOption));
            if(extra.contains("GENERATED",Qt::CaseInsensitive)){if(row.size()>8 && !row[8].toString().isEmpty()){c.generatedExpression=row[8].toString();if(k==K::MySQL || k==K::PolarDbXStandard || k==K::GreatSql)c.generatedExpression=design::mysqlMetadataExpression(c.generatedExpression,c.protectedReason);else if(k==K::MariaDB && c.generatedExpression.contains('\\'))c.protectedReason="生成表达式含复杂转义，请使用完整 SQL 修改该字段。";c.generation=extra.contains("STORED",Qt::CaseInsensitive)?"STORED":"VIRTUAL";c.attributes.remove(QRegularExpression("\\b(?:VIRTUAL|STORED)\\s+GENERATED\\b",QRegularExpression::CaseInsensitiveOption));}else c.protectedReason="生成字段定义不可见";}
            out.columns<<c;
        }
    } else if(usesNativePostgres(k)) {
        const auto pgVersion = k == K::PostgreSQL ? design::postgresCatalogVersion(db.serverVersion()) : QVersionNumber{};
        const bool oldIdentity = !pgVersion.isNull() && pgVersion.majorVersion() < 10;
        const bool oldGenerated = !pgVersion.isNull() && pgVersion.majorVersion() < 12;
        const auto excludeHidden = k==K::CockroachDb && details ?
            QString(" AND NOT EXISTS(SELECT 1 FROM information_schema.columns c WHERE c.table_schema=s.nspname "
                    "AND c.table_name=t.relname AND c.column_name=a.attname AND c.is_hidden='YES')") : QString{};
        r=checked(db,"SELECT a.attname,format_type(a.atttypid,a.atttypmod),a.attnotnull::int,"
            "pg_get_expr(d.adbin,d.adrelid)," + design::postgresKeyOrdinal(pgVersion) + "," +
            QString(oldIdentity ? "''," : k==K::HighGo || usesGaussWireCatalog(k) ? "COALESCE(pg_catalog.to_jsonb(a)->>'attidentity',''),"
                                            : "a.attidentity::text,")+
            QString(oldGenerated ? "'' " : k==K::HighGo || k==K::PolarDbPostgres || k==K::YugabyteDb || k==K::OpenTenBase || usesGaussWireCatalog(k) ?
                "COALESCE(pg_catalog.to_jsonb(a)->>'attgenerated','') " : "a.attgenerated::text ")+
            "FROM pg_catalog.pg_attribute a JOIN pg_catalog.pg_class t ON t.oid=a.attrelid JOIN pg_catalog.pg_namespace s ON s.oid=t.relnamespace "
            "LEFT JOIN pg_catalog.pg_attrdef d ON d.adrelid=t.oid AND d.adnum=a.attnum "
            "LEFT JOIN pg_catalog.pg_index i ON i.indrelid=t.oid AND i.indisprimary WHERE s.nspname="+lit(node.schema)+
            " AND t.relname="+lit(node.object)+" AND a.attnum>0 AND NOT a.attisdropped"+excludeHidden+
            " ORDER BY a.attnum",cancel);
        for(auto row:r.rows) {TableColumn c;c.originalName=c.name=row.value(0).toString();c.type=row.value(1).toString();c.nullable=!row.value(2).toBool();c.defaultExpression=row.value(3).toString();c.primaryKey=row.value(4).toInt();if(!row.value(5).toString().isEmpty()){c.autoIncrement=true;c.generation=row.value(5).toString()=="a"?"ALWAYS":"BY DEFAULT";if(!details)c.protectedReason="标识字段使用数据库默认值";}if(!row.value(6).toString().isEmpty()){c.generatedExpression=c.defaultExpression;c.defaultExpression.clear();c.generation="STORED";c.protectedReason="已有生成表达式请使用引擎支持的 SQL 修改";}out.columns<<c;}
    } else if(usesOracleSql(k)) {
        r=checked(db,"SELECT c.column_name,c.data_type,c.nullable,c.data_default,c.data_precision,c.data_scale,c.char_length,c.char_used,COALESCE(pk.position,0),c.virtual_column FROM all_tab_cols c LEFT JOIN (SELECT cc.owner,cc.table_name,cc.column_name,cc.position FROM all_cons_columns cc JOIN all_constraints ac ON ac.owner=cc.owner AND ac.constraint_name=cc.constraint_name WHERE ac.constraint_type='P') pk ON pk.owner=c.owner AND pk.table_name=c.table_name AND pk.column_name=c.column_name WHERE c.owner="+lit(node.schema)+" AND c.table_name="+lit(node.object)+" AND c.hidden_column='NO' ORDER BY c.column_id",cancel);
        for(auto row:r.rows) {TableColumn c;c.originalName=c.name=row[0].toString();c.type=row[1].toString();c.nullable=row[2].toString()=="Y";c.defaultExpression=row[3].toString().trimmed();c.primaryKey=row[8].toInt();if(c.type=="NUMBER" && row[4].isValid())c.type+="("+row[4].toString()+","+QString::number(row[5].toInt())+")";if(c.type=="VARCHAR2" || c.type=="CHAR" || c.type=="NVARCHAR2" || c.type=="NCHAR")c.type+="("+row[6].toString()+QString((c.type=="VARCHAR2" || c.type=="CHAR") ? (row[7].toString()=="C" ? " CHAR" : " BYTE") : "")+")";if(row[9].toString()=="YES" || c.defaultExpression.contains("NEXTVAL",Qt::CaseInsensitive))c.protectedReason="标识 / 生成字段请使用 SQL 修改";out.columns<<c;}
    } else if(k==K::SQLServer) {
        r=design::readSqlServerCatalog("SELECT c.name,TYPE_NAME(c.user_type_id) AS type_desc,c.is_nullable,"
            "d.definition AS default_definition,c.max_length,c.precision,c.scale,c.is_identity,c.is_computed,"
            "COALESCE(ic.key_ordinal,0) AS key_ordinal,c.collation_name,c.system_type_id,"
            "COLUMNPROPERTY(c.object_id,c.name,'GeneratedAlwaysType') AS generated_always_type,"
            "cc.definition AS computed_definition,cc.is_persisted FROM sys.columns c "
            "LEFT JOIN sys.computed_columns cc ON cc.object_id=c.object_id AND cc.column_id=c.column_id "
            "LEFT JOIN sys.default_constraints d ON d.object_id=c.default_object_id LEFT JOIN sys.indexes i ON i.object_id=c.object_id AND i.is_primary_key=1 LEFT JOIN sys.index_columns ic ON ic.object_id=c.object_id AND ic.index_id=i.index_id AND ic.column_id=c.column_id WHERE c.object_id=OBJECT_ID("+lit(tableQualifiedName(p,node))+") ORDER BY c.column_id",
            cancel, [&](const QString &sql) { return checked(db,sql,cancel); });
        for (const auto& row : r.rows) {
            TableColumn c;
            c.originalName = c.name = row[0].toString();
            c.type = row[1].toString();
            c.nullable = row[2].toBool();
            c.defaultExpression = row[3].toString();
            c.primaryKey = row[9].toInt();
            const auto t = c.type.toLower();
            if (QStringList{"varchar","nvarchar","char","nchar","binary","varbinary"}.contains(t)) {
                const int len = row[4].toInt();
                c.type += "(" + (len == -1 ? QString("MAX") : QString::number(len / (t.startsWith('n') ? 2 : 1))) + ")";
            } else if (t == "decimal" || t == "numeric") {
                c.type += "(" + row[5].toString() + "," + row[6].toString() + ")";
            }
            constexpr int rowVersionType = 189;
            c.autoIncrement = row[7].toBool();
            if (c.autoIncrement || row[8].toBool() || row[11].toInt() == rowVersionType || row[12].toInt() > 0)
                c.protectedReason = "标识、计算或系统生成字段";
            if (row[8].toBool()) {
                c.generatedExpression = row.value(13).toString().trimmed();
                c.generation = row.value(14).toBool() ? "STORED" : "VIRTUAL";
                if (c.generatedExpression.isEmpty()) c.protectedReason = "生成字段定义不可见";
            } else if (!row[10].toString().isEmpty()) {
                c.attributes = "COLLATE " + quoteIdentifier(row[10].toString(), k);
            }
            out.columns << c;
        }
    } else fail("该数据库暂不支持表设计");
    if(out.columns.isEmpty())fail("未读取到表字段，请确认表存在且账号具有查看权限");
    if (k == K::TdSql && node.kind == "table" && !isSystemCatalogNode(k,node)) readTdSqlTableRouting(db,p,out,cancel);
    if (k == K::GoldenDb && node.kind == "table" && !isSystemCatalogNode(k,node)) readGoldenDbPlacement(db,p,out,cancel);
    if(details && node.kind!="view")readTableDetails(db,p,out,cancel);
    if (usesPostgresCompatibleSql(k) || k == K::SQLServer) design::enrichTableColumnTypeMetadata(db, p, out, cancel);
    if (details && p.driver==K::TimescaleDb && node.kind=="table") {
        const auto hyper=readTimescaleHypertable(db,node,cancel);
        if (hyper.exists) {
            out.node.tableProperties["timescaleHypertable"]=true;
            out.node.tableProperties["timescaleAttachedSpaces"]=hyper.tablespaces;
            if (!hyper.dimensions.isEmpty()) {
                out.timescaleTimeColumn=hyper.dimensions.front().column;
                out.timescaleChunkInterval=hyper.dimensions.front().interval;
            }
        }
        out.node.tableProperties.remove("timescaleHypertableDraft");
    }
    return out;
}
TableDefinition normTableTypes(K k, TableDefinition d) { for (auto& c : d.columns) if (!c.type.trimmed().isEmpty()) c.type = normalizeColumnTypeDimensions(k, c.type); return d; }
QString createTableSql(const ConnectionProfile& p,const TableDefinition& rawAfter) {
    const TableDefinition after = normTableTypes(p.driver, rawAfter);
    if (p.driver==K::KwDb && kwdbTimeSeries(after.node)) return kwdbTimeSeriesTableSql({},after).value(0);
    if (isInterSystems(p.driver)) return interSystemsTableChanges(p,{},after).value(0);
    if (p.driver==K::Materialize) return materializeTableChanges(p,{},after).value(0);
    if (p.driver==K::RisingWave) return risingWaveTableChanges(p,{},after).value(0);
    if (p.driver==K::QuestDb) return questDbTableChanges({},after).value(0);
    if (p.driver==K::Tdengine) return tdengineTableChanges({},after).value(0);
    if (p.driver==K::IoTDb && p.iotdbTable) return iotdbTableChanges({},after).value(0);
    if (p.driver==K::CnosDb) return cnosDbTableChanges({},after).value(0);
    if (p.driver==K::Ignite3) return ignite3CreateTable(after);
    if (p.driver==K::Ignite2) return ignite2CreateTable(after);
    if (p.driver==K::Dremio) return dremioTableChanges({},after).value(0);
    if (hasAnalyticalJdbcWorkbench(p.driver)) return analyticalJdbcTableChanges(p,{},after).value(0);
    if (hasOlapWorkbench(p.driver)) return olapTableChanges(p,{},after).value(0);
    if (p.driver==K::Databend) return databendTableChanges(p,{},after).value(0);
    if (p.driver==K::ClickHouse) return clickHouseTableChanges(p,{},after).value(0);
    if (p.driver==K::BigQuery) return bigQueryTableChanges(p,{},after).value(0);
    if (isSpanner(p.driver)) return spannerTableChanges(p,{},after).value(0);
    if (p.driver==K::ManticoreSearch) return manticoreCreateTable(after);
    if (p.driver==K::Access) return accessTableDdl(after).value(0);
    if (p.driver == K::TdSql) validateTdSqlTableDesign({},after);
    if (p.driver == K::GoldenDb) validateGoldenDbTableDesign({},after);
    int autoCount=0,keyCount=0;for(const auto& c:after.columns){autoCount+=c.autoIncrement;keyCount+=c.primaryKey>0;}if(autoCount>1 && (mysql(p.driver) || p.driver==K::SQLite || p.driver==K::SQLServer || p.driver==K::Dameng))fail("此引擎一张表最多一个自增 / 标识字段");if(p.driver==K::SQLite && autoCount && after.withoutRowid)fail("WITHOUT ROWID 表不能使用 AUTOINCREMENT");if(p.driver==K::SQLite && autoCount && keyCount!=1)fail("SQLite 自增字段必须是唯一的 INTEGER 主键");
    QStringList cols;bool inlineKey=false;for(const auto& c:after.columns){cols<<columnSql(c,p.driver,true,after.damengVarcharUnit);inlineKey|=p.driver==K::SQLite && c.autoIncrement;}
    auto keys=primary(after);for(auto& key:keys)key=tableDdlIdentifier(key,p.driver);
    const bool argoRowKey=p.driver==K::ArgoDb && (after.engine.isEmpty() || after.engine=="HOLODESK");
    if(!keys.isEmpty() && !inlineKey && !argoRowKey)cols<<(after.primaryKeyName.isEmpty()?QString{}:"CONSTRAINT "+tableDdlIdentifier(after.primaryKeyName,p.driver)+" ")+(p.driver==K::Dameng?"NOT CLUSTER ":"")+"PRIMARY KEY ("+keys.join(", ")+")"+
        (usesHiveFieldDdl(p.driver) ? " DISABLE NOVALIDATE" : "");
    QString suffix;
    QString partitionClause, accessMethod;
    if (p.driver==K::TdSql) suffix=tdSqlTableSuffix(after);
    else if (p.driver==K::GoldenDb) suffix=goldenDbTableSuffix(after);
    else if (after.partitionSpec.enabled) partitionClause = buildCreateTablePartitionClause(p, after);
    else if (p.driver == K::PostgreSQL && after.node.tableProperties.value("partitionedTable").toBool()) {
        const auto key = after.node.tableProperties.value("postgresPartitionKey").toString();
        const auto parts = design::tokens(key, p.driver);
        if (parts.size() < 4 || !QStringList{"RANGE", "LIST", "HASH"}.contains(parts.front().text) ||
            parts[1].text != "(" || parts.last().text != ")")
            fail("PostgreSQL 分区键定义无效。");
        int depth = 0;
        for (int i = 1; i < parts.size(); ++i) {
            const auto &token = parts[i];
            if (token.kind == sql::TokenKind::Comment || token.text == ";")
                fail("PostgreSQL 分区键定义无效。");
            if (token.text == "(") ++depth;
            if (token.text == ")" && --depth == 0 && i != parts.size() - 1)
                fail("PostgreSQL 分区键定义无效。");
        }
        if (depth != 0) fail("PostgreSQL 分区键定义无效。");
        partitionClause = " PARTITION BY " + key;
    }
    else if (p.driver==K::Cloudberry) {
        if (after.exists && !after.cloudberryDistribution.isEmpty()) {
            const auto placement=design::tokens(after.cloudberryDistribution,K::Cloudberry);
            if (placement.size()<2 || placement.front().text!="DISTRIBUTED" ||
                std::any_of(placement.cbegin(),placement.cend(),[](const auto& token){
                    return token.text==";" || token.kind==sql::TokenKind::Comment;
                }))
                fail("Cloudberry 表分布定义不完整。");
            suffix=" "+after.cloudberryDistribution;
        } else if (!keys.isEmpty()) {
            suffix=" DISTRIBUTED BY ("+keys.join(", ")+")";
        }
        if (after.exists && !after.engine.isEmpty()) accessMethod=" USING "+tableDdlIdentifier(after.engine,p.driver);
    }
    cols<<tableConstraints(p,after);
    const bool hybrid=p.driver==K::Snowflake && after.node.tableProperties.value("snowflakeHybrid").toBool();
    if (hybrid && keys.isEmpty()) fail("Snowflake 混合表需要主键。");
    const auto prefix=hybrid ? "CREATE HYBRID TABLE " : p.driver==K::SapHana && after.engine=="ROW"
        ? "CREATE ROW TABLE " : "CREATE TABLE ";
    return QString(prefix)+tableDdlName(p,after.node)+" (\n    "+cols.join(",\n    ")+"\n)"+
        partitionClause+accessMethod+tableOptionsSql(p,after)+suffix;
}
namespace {
QString genericJdbcDesignIdentifier(const QString& name,K dialect) {
    const auto length=dialect==K::PostgreSQL ? name.toUtf8().size() : name.size();
    if (name.trimmed().isEmpty() || length>(dialect==K::PostgreSQL ? 63 : 128) ||
        std::any_of(name.cbegin(),name.cend(),[](QChar ch){ return ch.category()==QChar::Other_Control; }))
        fail("JDBC 表设计需要未截断的有效标识符。");
    return quoteIdentifier(name,dialect);
}

QString genericJdbcDesignRelation(const CatalogNode& node,K dialect) {
    return genericJdbcDesignIdentifier(node.schema,dialect)+'.'+genericJdbcDesignIdentifier(node.object,dialect);
}

QStringList genericJdbcTableChangeSql(const TableDefinition& before,const TableDefinition& draft) {
    if (!before.exists || !before.detailsLoaded)
        fail("请先读取现有 JDBC 表的完整字段。");
    const auto dialect=genericJdbcTableDesignDialect(before.node);
    if (dialect==K::Unknown || isSystemCatalogNode(dialect,before.node))
        fail("此 JDBC 产品、版本或对象不支持表设计。");
    auto comparable=draft;
    comparable.columns=before.columns;
    if (draft.node.database!=before.node.database || draft.node.schema!=before.node.schema ||
        draft.node.object!=before.node.object || draft.node.kind!=before.node.kind ||
        !sameTableStructure(comparable,before) || draft.columns.size()<before.columns.size())
        fail("JDBC 表设计支持追加普通字段，以及修改普通字段的名称、默认值或非空性。");
    const auto table=genericJdbcDesignRelation(before.node,dialect);
    const auto alter=QString("ALTER TABLE ")+(dialect==K::PostgreSQL ? "ONLY " : "")+table;
    QStringList changes;
    QSet<QString> fieldNames;
    for (qsizetype i=0;i<draft.columns.size();++i) {
        const auto& field=draft.columns[i];
        if (fieldNames.contains(field.name)) fail(quesail::trText(QStringLiteral("字段名称重复：%1")).arg(field.name));
        fieldNames.insert(field.name);
        if (i>=before.columns.size()) {
            if (!field.originalName.isEmpty() || field.primaryKey || field.autoIncrement ||
                !field.comment.isEmpty() || !field.attributes.isEmpty() || !field.collation.isEmpty() ||
                !field.generatedExpression.isEmpty() || !field.generation.isEmpty() ||
                !field.defaultConstraint.isEmpty() || !field.protectedReason.isEmpty())
                fail("JDBC 表设计只追加普通字段。");
            const auto name=genericJdbcDesignIdentifier(field.name,dialect);
            validate(field,dialect);
            const auto type=design::tokens(field.type,dialect);
            for (const auto& token:type) {
                if (token.kind==sql::TokenKind::Word &&
                    QStringList{"AFTER","BEFORE","FIRST","USING","VISIBLE","INVISIBLE","ON","UPDATE","AS",
                                "CONSTRAINT","UNIQUE","PRIMARY","CHECK","REFERENCES","NOT","NULL","DEFAULT"}.contains(token.text.toUpper()))
                    fail("字段类型栏只允许填写一个数据类型。");
            }
            const auto value=field.defaultExpression.trimmed();
            if (!value.isEmpty())
                for (const auto& token:design::tokens(value,dialect))
                    if (token.kind==sql::TokenKind::Word &&
                        QStringList{"AFTER","BEFORE","FIRST","USING","VISIBLE","INVISIBLE","ON",
                                    "CHECK","CONSTRAINT","REFERENCES","ADD","ALTER","DROP","RENAME","SET"}.contains(token.text.toUpper()))
                        fail("字段默认值须使用单个表达式。");
            auto definition=name+' '+field.type.trimmed();
            if (!value.isEmpty()) definition+=" DEFAULT "+(dialect==K::HsqlDb ? value : "("+value+")");
            definition+=field.nullable ? " NULL" : " NOT NULL";
            changes<<alter+" ADD COLUMN "+definition;
            continue;
        }
        const auto& old=before.columns[i];
        auto unchanged=field;
        unchanged.name=old.name;
        unchanged.defaultExpression=old.defaultExpression;
        unchanged.nullable=old.nullable;
        if (unchanged!=old) fail("JDBC 表设计无法修改此字段的其他属性或顺序。");
        if (field==old) continue;
        if (old.primaryKey || old.autoIncrement || !old.protectedReason.isEmpty())
            fail("主键、标识或生成字段的属性受保护。");
        const auto name=genericJdbcDesignIdentifier(old.name,dialect);
        const auto column=alter+" ALTER COLUMN "+name;
        if (field.name!=old.name) {
            const auto next=genericJdbcDesignIdentifier(field.name,dialect);
            changes<<(dialect==K::PostgreSQL ? alter+" RENAME COLUMN "+name+" TO "+next : column+" RENAME TO "+next);
        }
        if (field.defaultExpression!=old.defaultExpression) {
            const auto value=field.defaultExpression.trimmed();
            auto expressionField=field;
            expressionField.type="INT";
            validate(expressionField,dialect);
            if (!value.isEmpty()) {
                // Delimit the free-form expression wherever the native grammar allows it.
                if (dialect!=K::HsqlDb) changes<<column+" SET DEFAULT ("+value+")";
                else {
                    auto tokens=design::tokens(value,dialect);
                    for (const auto& token:tokens) {
                        if (token.kind==sql::TokenKind::Word &&
                            QStringList{"ADD","ALTER","DROP","RENAME","SET","CHECK","CONSTRAINT","REFERENCES","SELECT",
                                        "INSERT","UPDATE","DELETE","MERGE","GRANT","REVOKE"}.contains(token.text.toUpper()))
                            fail("HyperSQL 默认值须使用原生默认表达式。");
                    }
                    changes<<column+" SET DEFAULT "+value;
                }
            } else changes<<column+" DROP DEFAULT";
        }
        if (field.nullable!=old.nullable)
            changes<<column+(field.nullable ? (dialect==K::PostgreSQL ? " DROP NOT NULL" : " SET NULL") : " SET NOT NULL");
    }
    if (changes.size()>1) fail("自定义 JDBC 表结构每次保存一项修改，请先保存当前修改。");
    return changes;
}

QString genericJdbcPostgresTableId(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    const auto found=db.executeBound(
        "SELECT c.oid::text FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
        "WHERE n.nspname=? AND c.relname=? AND c.relkind='r' AND c.relpersistence='p' "
        "AND NOT EXISTS (SELECT 1 FROM pg_catalog.pg_inherits i WHERE i.inhrelid=c.oid OR i.inhparent=c.oid)",
        {node.schema,node.object},{2,8192,1024},cancel);
    if (found.cancelled || cancel->load()) fail("JDBC 表身份读取已停止。");
    if (!found.error.isEmpty()) fail(found.error);
    if (found.truncated || found.cellTruncated || found.rows.size()!=1) return {};
    return found.rows.front().value(0).toString();
}

bool genericJdbcHyperSqlBaseTable(Database& db,const CatalogNode& node,const Cancellation& cancel) {
    const auto found=db.executeBound(
        "SELECT t.TABLE_NAME FROM INFORMATION_SCHEMA.TABLES t WHERE t.TABLE_CATALOG=? "
        "AND t.TABLE_SCHEMA=? AND t.TABLE_NAME=? AND t.TABLE_TYPE='BASE TABLE' "
        "AND NOT EXISTS (SELECT 1 FROM INFORMATION_SCHEMA.PERIODS p WHERE p.TABLE_CATALOG=t.TABLE_CATALOG "
        "AND p.TABLE_SCHEMA=t.TABLE_SCHEMA AND p.TABLE_NAME=t.TABLE_NAME)",
        {node.database,node.schema,node.object},{2,8192,1024},cancel);
    if (found.cancelled || cancel->load()) fail("JDBC 表身份读取已停止。");
    if (!found.error.isEmpty()) fail(found.error);
    return !found.truncated && !found.cellTruncated && found.rows.size()==1;
}

TableDesignResult applyGenericJdbcTableChanges(const ConnectionProfile& profile,const TableDefinition& before,
                                              const TableDefinition& draft,const Cancellation& cancel) {
    TableDesignResult result;
    result.definition=before;
    std::unique_ptr<Database> db;
    bool inTransaction=false, commitAttempted=false, submitted=false;
    try {
        if (profile.readOnly || profile.http.enabled) fail("此连接不允许保存 JDBC 表结构。");
        if (cancel->load()) {result.cancelled=true;return result;}
        const auto statements=genericJdbcTableChangeSql(before,draft);
        if (statements.isEmpty()) return result;
        const auto dialect=genericJdbcTableDesignDialect(before.node);
        auto connection=profile;
        connection.advanced.initialSql.clear();
        db=connectDatabase(connection);
        const auto names=readGenericJdbcNames(*db,cancel);
        if (!names.writable || !names.usesSchema || names.quote!="\"" || names.catalog!=before.node.database ||
            names.product.compare(before.node.tableProperties.value("jdbcTableDesignProduct").toString(),Qt::CaseInsensitive)!=0)
            fail("JDBC 会话的目录范围或产品已变化。");
        if (dialect==K::PostgreSQL) {
            const auto id=genericJdbcPostgresTableId(*db,before.node,cancel);
            if (id.isEmpty() || id!=before.node.key) fail("PostgreSQL 表身份已变化，请重新读取。");
            const auto tx=db->transaction(TransactionAction::Begin,cancel);
            if (tx.cancelled || cancel->load()) fail("操作已停止");
            if (!tx.error.isEmpty()) fail(tx.error);
            inTransaction=true;
            checked(*db,"SET LOCAL lock_timeout = '5s'",cancel);
            checked(*db,"LOCK TABLE ONLY "+genericJdbcDesignRelation(before.node,dialect)+" IN ACCESS EXCLUSIVE MODE",cancel);
            if (genericJdbcPostgresTableId(*db,before.node,cancel)!=id)
                fail("PostgreSQL 表身份已变化，请重新读取。");
        } else if (dialect==K::H2 && !h2WritableBaseTable(*db,before.node,cancel)) {
            fail("H2 目标无法确认为普通持久表。");
        } else if (dialect==K::HsqlDb && !genericJdbcHyperSqlBaseTable(*db,before.node,cancel)) {
            fail("HyperSQL 目标无法确认为普通非时态表。");
        }
        const auto current=readGenericJdbcTable(*db,before.node,cancel,true);
        if (genericJdbcTableDesignDialect(current.node)!=dialect || !sameTableStructure(current,before))
            fail("JDBC 产品能力或表字段已变化，请重新读取。");
        if (cancel->load()) {result.cancelled=true;fail("操作已停止");}
        submitted=true;
        const auto executed=db->execute(statements.front(),{},cancel);
        if (executed.cancelled || cancel->load()) fail("操作已停止");
        if (!executed.error.isEmpty()) {
            // Auto-committing DDL can lose its acknowledgement after the server applies it.
            fail(executed.error);
        }
        result.appliedStatements=1;
        if (inTransaction) {
            commitAttempted=true;
            const auto commit=db->transaction(TransactionAction::Commit,cancel);
            if (commit.cancelled || cancel->load()) fail("操作已停止");
            if (!commit.error.isEmpty()) fail(commit.error);
            inTransaction=false;
        }
        result.definition=draft;
        try {
            result.definition=readTableDefinition(*db,connection,before.node,cancel,true);
        } catch (const std::exception& error) {
            result.refreshError=QString::fromUtf8(error.what());
            result.definition.detailsLoaded=false;
            for (auto& column:result.definition.columns) column.originalName=column.name;
        }
    } catch (const std::exception& error) {
        result.error=QString::fromUtf8(error.what());
        result.cancelled=cancel->load();
        if (inTransaction) {
            try {
                const auto rollback=db->transaction(TransactionAction::Rollback,cancellation());
                result.rolledBack=!commitAttempted && !rollback.cancelled && rollback.error.isEmpty();
            } catch (...) {}
        }
        result.partial=commitAttempted || (!inTransaction && submitted);
        if (result.partial) result.definition.detailsLoaded=false;
    }
    return result;
}

}

QStringList tableChangeSql(const ConnectionProfile& p,const TableDefinition& rawBefore,const TableDefinition& rawInput) {
    if (rawBefore.exists && rawBefore.node.object != rawInput.node.object) { if (rawBefore.node.database != rawInput.node.database || rawBefore.node.schema != rawInput.node.schema) fail("修改页的表与数据库不可更改"); auto altered = rawInput; altered.node.object = altered.node.name = rawBefore.node.object; auto renamed = tableChangeSql(p, rawBefore, altered); renamed << tableDesignRenameSql(p, rawBefore.node, rawInput.node.object); return renamed; }
    const TableDefinition before = normTableTypes(p.driver, rawBefore), input = normTableTypes(p.driver, rawInput);
    if (p.driver==K::OceanBase && before.exists) {
        const auto view = before.node.tableProperties.value("oceanbaseContainerView").toString();
        if (!view.isEmpty())
            fail(quesail::trText(QString("此表是物化视图 %1 的内部容器。可查看结构，修改字段或约束请使用其普通基表。")).arg(view));
    }
    if (isGenericJdbc(p.driver)) return genericJdbcTableChangeSql(before,input);
    if (usesInformixObjectCatalog(p.driver)) {
        const auto kind=p.driver;
        if (!before.exists || before.node.key.isEmpty() || input.node.schema.isEmpty() ||
            before.node.database!=input.node.database || before.node.schema!=input.node.schema ||
            before.node.object!=input.node.object || input.columns.isEmpty() ||
            before.objects!=input.objects || before.comment!=input.comment ||
            before.engine!=input.engine || before.charset!=input.charset || before.collation!=input.collation ||
            before.rowFormat!=input.rowFormat || before.tablespace!=input.tablespace ||
            before.primaryKeyName!=input.primaryKeyName || primary(before)!=primary(input,true))
            fail("Informix 表设计支持普通事务表的字段编辑，主键、表选项和其他约束请使用原生 SQL。");
        const auto table=tableQualifiedName(p,before.node);
        const auto alter="ALTER TABLE "+table;
        QStringList statements;
        QSet<QString> names;
        QSet<QString> originals;
        for (const auto& field : input.columns) {
            if (names.contains(field.name)) fail(quesail::trText(QStringLiteral("字段名称重复：%1")).arg(field.name));
            names.insert(field.name);
            if (!field.originalName.isEmpty()) {
                if (originals.contains(field.originalName)) fail("原字段来源重复。");
                originals.insert(field.originalName);
            }
            if (!field.originalName.isEmpty() &&
                std::none_of(before.columns.cbegin(),before.columns.cend(),[&](const auto& old){return old.name==field.originalName;}))
                fail("字段来源已变化，请重新读取表。");
        }
        for (const auto& old : before.columns) {
            if (!originals.contains(old.name)) {
                if (!old.protectedReason.isEmpty()) fail(old.protectedReason);
                statements<<alter+" DROP ("+quoteIdentifier(old.name,kind)+")";
            }
        }
        const auto fieldSql=[&](const TableColumn& field) {
            validate(field,kind);
            if (!informixScalarColumn(field) || field.autoIncrement || !field.attributes.isEmpty() ||
                !field.comment.isEmpty() || !field.collation.isEmpty() || !field.generatedExpression.isEmpty())
                fail("此 Informix 字段属性需要使用原生 SQL。");
            return quoteIdentifier(field.name,kind)+" "+field.type+
                (field.defaultExpression.isEmpty()?QString{}:" DEFAULT "+field.defaultExpression)+
                (field.nullable?QString{}:QString(" NOT NULL"));
        };
        QStringList order;
        for (const auto& field : input.columns) {
            if (field.originalName.isEmpty()) {
                statements<<alter+" ADD ("+fieldSql(field)+")";
                continue;
            }
            order<<field.originalName;
            const auto old=std::find_if(before.columns.cbegin(),before.columns.cend(),
                [&](const auto& candidate){return candidate.name==field.originalName;});
            if (old->name!=field.name || !sameProperties(*old,field)) {
                if (!old->protectedReason.isEmpty()) fail(old->protectedReason);
                if (old->name!=field.name && originals.contains(field.name))
                    fail("请先将冲突的字段重命名为临时名称。");
                if (old->name!=field.name)
                    statements<<"RENAME COLUMN "+table+"."+quoteIdentifier(old->name,kind)+" TO "+quoteIdentifier(field.name,kind);
                if (!sameProperties(*old,field)) {
                    if (old->nullable!=field.nullable || (field.defaultExpression.isEmpty() && !old->defaultExpression.isEmpty()))
                        fail("请通过原生 SQL 修改此字段的空值约束或移除默认值。");
                    statements<<alter+" MODIFY ("+fieldSql(field)+")";
                }
            }
        }
        QStringList priorOrder;
        for (const auto& field : before.columns)
            if (originals.contains(field.name)) priorOrder<<field.name;
        if (order!=priorOrder) fail("Informix 已有字段的顺序请通过原生 SQL 调整。");
        return statements;
    }
    if (p.driver==K::KwDb && (kwdbTimeSeries(before.node) || kwdbTimeSeries(input.node)))
        return kwdbTimeSeriesTableSql(before,input);
    if (isTrinoFamily(p.driver)) {
        const auto& node = input.node;
        if (node.kind!="table" || node.database.isEmpty() || node.schema.isEmpty() ||
            node.object.trimmed().isEmpty() || node.schema.compare("system",Qt::CaseInsensitive)==0 ||
            isSystemCatalogNode(p.driver,node) || input.columns.isEmpty())
            fail("请选择用户表并填写至少一个字段。");
        if (before.exists && (before.node.database!=node.database || before.node.schema!=node.schema ||
            before.node.object!=node.object || before.rawSql.isEmpty()))
            fail("已有表设计需要原始结构和同一 Catalog、Schema、表名。");
        if (!input.objects.isEmpty() || !input.primaryKeyName.isEmpty() ||
            !input.engine.isEmpty() || !input.charset.isEmpty() || !input.collation.isEmpty() ||
            !input.tablespace.isEmpty() || !input.rowFormat.isEmpty() || input.withoutRowid)
            fail("连接器专用属性和约束请通过原生 SQL 管理。");
        const auto name = tableQualifiedName(p,node);
        const auto alter = "ALTER TABLE "+name+" ";
        QStringList statements, columns, originalOrder;
        QSet<QString> uniqueNames, originalNames;
        for (const auto& field : input.columns) {
            validate(field,p.driver);
            const auto folded = field.name.toCaseFolded();
            if (uniqueNames.contains(folded) || field.primaryKey || field.autoIncrement ||
                (!before.exists && !field.defaultExpression.isEmpty()) || !field.generatedExpression.isEmpty() ||
                !field.collation.isEmpty() || !field.attributes.isEmpty())
                fail("字段名重复或包含通用设计器不支持的属性。");
            uniqueNames.insert(folded);
            auto ddl = columnSql(field,p.driver,false);
            if (!field.comment.isEmpty()) ddl += " COMMENT " + literal(field.comment,p.driver);
            if (!before.exists) { columns << ddl; continue; }
            if (field.originalName.isEmpty()) {
                if (!field.defaultExpression.isEmpty()) fail("为新字段设置默认值请使用连接器原生 SQL。");
                statements << alter+"ADD COLUMN "+ddl;
                continue;
            }
            const auto old = std::find_if(before.columns.cbegin(),before.columns.cend(),
                [&](const auto& candidate) { return candidate.name==field.originalName; });
            if (old==before.columns.cend() || originalNames.contains(old->name))
                fail("字段来源已变化，请重新读取。");
            originalNames.insert(old->name);
            originalOrder << old->name;
            const auto oldName=quoteIdentifier(old->name,p.driver);
            if (field.name!=old->name) statements << alter+"RENAME COLUMN "+oldName+" TO "+quoteIdentifier(field.name,p.driver);
            if (field.type!=old->type) {
                if (p.driver==K::PrestoSql) fail("PrestoSQL 350 无法直接修改已有字段类型。");
                statements << alter+"ALTER COLUMN "+oldName+" SET DATA TYPE "+field.type;
            }
            if (field.defaultExpression!=old->defaultExpression) {
                if (p.driver==K::PrestoSql) fail("PrestoSQL 350 无法修改已有字段默认值。");
                statements << alter+"ALTER COLUMN "+oldName+(field.defaultExpression.isEmpty()?
                    QString(" DROP DEFAULT") : " SET DEFAULT "+field.defaultExpression);
            }
            if (field.nullable!=old->nullable) {
                if (p.driver==K::PrestoSql || !field.nullable) fail("为已有字段添加 NOT NULL 请使用连接器原生 SQL。");
                statements << alter+"ALTER COLUMN "+oldName+" DROP NOT NULL";
            }
            if (field.comment!=old->comment)
                statements << "COMMENT ON COLUMN "+name+"."+oldName+" IS "+literal(field.comment,p.driver);
        }
        if (!before.exists)
            return {"CREATE TABLE "+name+" ("+columns.join(", ")+")"+
                (input.comment.isEmpty()?QString{}:" COMMENT "+literal(input.comment,p.driver))};
        QStringList kept;
        for (const auto& old : before.columns) {
            if (originalNames.contains(old.name)) kept << old.name;
            else statements << alter+"DROP COLUMN "+quoteIdentifier(old.name,p.driver);
        }
        if (kept!=originalOrder) fail("调整已有字段顺序请使用连接器原生 SQL。");
        if (input.comment!=before.comment)
            statements << "COMMENT ON TABLE "+name+" IS "+literal(input.comment,p.driver);
        if (statements.size()>1) fail("连接器 DDL 可能独立提交。请每次保存一项变更。");
        return statements;
    }
    if (isInterSystems(p.driver)) return interSystemsTableChanges(p,before,input);
    if (p.driver==K::Materialize) return materializeTableChanges(p,before,input);
    if (p.driver==K::RisingWave) return risingWaveTableChanges(p,before,input);
    if (p.driver==K::QuestDb) return questDbTableChanges(before,input);
    if (p.driver==K::Tdengine) return tdengineTableChanges(before,input);
    if (p.driver==K::IoTDb && p.iotdbTable) return iotdbTableChanges(before,input);
    if (p.driver==K::CnosDb) return cnosDbTableChanges(before,input);
    if (p.driver==K::Ignite3) return ignite3TableChanges(before,input);
    if (p.driver==K::Ignite2) return ignite2TableChanges(before,input);
    if (p.driver==K::Dremio) return dremioTableChanges(before,input);
    if (hasAnalyticalJdbcWorkbench(p.driver)) return analyticalJdbcTableChanges(p,before,input);
    if (hasOlapWorkbench(p.driver)) return olapTableChanges(p,before,input);
    if (p.driver==K::Databend) return databendTableChanges(p,before,input);
    if (p.driver==K::ClickHouse) return clickHouseTableChanges(p,before,input);
    if (p.driver==K::BigQuery) return bigQueryTableChanges(p,before,input);
    if (isSpanner(p.driver)) return spannerTableChanges(p,before,input);
    if (p.driver==K::SapHana) {
        const auto kind=p.driver;
        if (input.node.schema.isEmpty() || input.node.object.trimmed().isEmpty() || input.columns.isEmpty() ||
            isSystemCatalogNode(kind,input.node)) fail("请选择用户 Schema 并填写表名和字段。");
        const auto table=tableQualifiedName(p,input.node);
        const auto alter="ALTER TABLE "+table+" ";
        QSet<QString> uniqueNames,sourceNames;
        for (const auto& field : input.columns) {
            if (uniqueNames.contains(field.name)) fail(quesail::trText(QStringLiteral("字段名重复：%1")).arg(field.name));
            uniqueNames.insert(field.name);
            if (!field.originalName.isEmpty()) {
                if (sourceNames.contains(field.originalName) || std::none_of(before.columns.cbegin(),before.columns.cend(),
                     [&](const auto& original) { return original.name==field.originalName; }))
                    fail("字段来源已变化，请重新读取表。");
                sourceNames.insert(field.originalName);
            }
            if (!before.exists || field.originalName.isEmpty()) validate(field,kind);
        }
        if (!before.exists) return QStringList{createTableSql(p,input)}+
            tableObjectCreates(p,{},input)+tablePropertySql(p,{},input);
        if (table!=tableQualifiedName(p,before.node) || before.engine!=input.engine)
            fail("表名或存储布局需要单独修改。");
        auto commands=tableObjectDrops(p,before,input);
        const auto previousKeys=primary(before);
        const auto nextKeys=primary(input);
        const bool keysChanged=primary(input,true)!=previousKeys || before.primaryKeyName!=input.primaryKeyName;
        if (keysChanged && !previousKeys.isEmpty()) commands<<alter+"DROP PRIMARY KEY";
        for (const auto& old : before.columns) {
            const auto field=std::find_if(input.columns.cbegin(),input.columns.cend(),[&](const auto& candidate) {
                return candidate.originalName==old.name;
            });
            const auto column=quoteIdentifier(old.name,kind);
            if (field==input.columns.cend()) {
                if (!old.protectedReason.isEmpty()) fail(old.protectedReason);
                commands<<alter+"DROP ("+column+")";
            } else if (old!=*field) {
                auto modified=*field;
                modified.comment=old.comment;
                modified.primaryKey=old.primaryKey;
                if (modified==old) continue;
                if (!old.protectedReason.isEmpty()) fail(old.protectedReason);
                if (old.autoIncrement!=field->autoIncrement || old.generatedExpression!=field->generatedExpression ||
                    old.collation!=field->collation || old.attributes!=field->attributes)
                    fail("已有生成、标识及排序规则需要通过原生 SQL 修改。");
                validate(*field,kind);
                if (old.name!=field->name)
                    commands<<"RENAME COLUMN "+table+"."+column+" TO "+quoteIdentifier(field->name,kind);
                if (old.type!=field->type || old.nullable!=field->nullable || old.defaultExpression!=field->defaultExpression) {
                    auto definition=*field;
                    if (definition.defaultExpression.isEmpty() && !old.defaultExpression.isEmpty()) definition.defaultExpression="NULL";
                    commands<<alter+"ALTER ("+columnSql(definition,kind,false)+")";
                }
            }
        }
        for (const auto& field : input.columns)
            if (field.originalName.isEmpty()) commands<<alter+"ADD ("+columnSql(field,kind,false)+")";
        if (keysChanged && !nextKeys.isEmpty()) {
            QStringList keys;
            for (const auto& key : nextKeys) keys<<quoteIdentifier(key,kind);
            commands<<alter+"ADD "+(input.primaryKeyName.isEmpty()?QString{}:"CONSTRAINT "+
                quoteIdentifier(input.primaryKeyName,kind)+" ")+"PRIMARY KEY ("+keys.join(", ")+")";
        }
        return commands+tableObjectCreates(p,before,input)+tablePropertySql(p,before,input);
    }
    if (p.driver==K::ManticoreSearch) return manticoreTableChanges(before,input);
    if (p.driver==K::Access) return accessTableChanges(before,input);
    auto after=input;
    if(mysql(p.driver) && before.exists){QMap<QString,QString> names;for(const auto& c:after.columns)if(!c.originalName.isEmpty() && c.name!=c.originalName)names[c.originalName]=c.name;
        for(auto& o:after.objects){auto old=std::find_if(before.objects.begin(),before.objects.end(),[&](const auto& a){return a.kind==o.kind && a.name==o.originalName;});if(old==before.objects.end())continue;
            if(o.kind==TableObjectKind::Check && o.expression==old->expression){o.expression=design::renameIdentifiers(o.expression,names,p.driver);if(o.expression!=old->expression)o.sql.clear();}
            if(o.kind==TableObjectKind::ForeignKey){
                if(o.columns==old->columns)for(auto& column:o.columns)if(names.contains(column))column=names[column];
                const bool selfRef=!o.referenceTable.isEmpty() && o.referenceTable.compare(after.node.object,Qt::CaseInsensitive)==0 && (o.referenceSchema.isEmpty() || after.node.schema.isEmpty() || o.referenceSchema.compare(after.node.schema,Qt::CaseInsensitive)==0);
                if(selfRef && o.referenceColumns==old->referenceColumns){bool changed=false;for(auto& rc:o.referenceColumns)if(names.contains(rc)){rc=names[rc];changed=true;}if(changed)o.sql.clear();}
            }
        }
    }
    const auto k=p.driver;const auto table=tableDdlName(p,after.node);QStringList statements;QSet<QString> names,origins;
    if (k == K::TdSql) validateTdSqlTableDesign(before,after);
    if (k == K::GoldenDb) validateGoldenDbTableDesign(before,after);
    if(after.node.object.trimmed().isEmpty() || after.node.object.contains(QChar::Null))fail("请填写表名");
    if(after.columns.isEmpty())fail("至少需要一个字段");
    if(after.columns.size()>512)fail("表设计最多支持 512 个字段");
    const bool exactNames = !tableColumnsCaseInsensitive(k);
    for(const auto& c:after.columns) {
        auto name=exactNames ? c.name : c.name.toCaseFolded();if(names.contains(name))fail(quesail::trText(QStringLiteral("字段名重复：%1")).arg(c.name));names.insert(name);
        if(!c.originalName.isEmpty()){if(origins.contains(c.originalName))fail("字段来源重复");origins.insert(c.originalName);}
        auto old=std::find_if(before.columns.begin(),before.columns.end(),[&](auto a){return a.name==c.originalName;});
        if(!c.originalName.isEmpty() && old==before.columns.end())fail("字段来源不在原始表结构中，请重新读取");
        if(old==before.columns.end() || old->name!=c.name || !sameProperties(*old,c))validate(c,k);
    }
    if (k==K::Impala) {
        const bool kudu=after.engine=="KUDU";
        if (!after.objects.isEmpty()) fail("此 Impala 表设计仅支持 Kudu 主键和存储属性。");
        if (kudu==primary(after).isEmpty()) fail(kudu ? "请为 Kudu 表选择主键字段。" : "Impala 此存储格式不支持主键。");
        if (!kudu) {
            for (const auto& column:after.columns)
                if (!column.defaultExpression.isEmpty() || (!column.nullable && after.engine!="ICEBERG"))
                    fail("Impala 的字段默认值适用于 Kudu 表。NOT NULL 需要受支持的存储格式。");
        }
    }
    if (usesSparkObjectDialect(k)) {
        if (!primary(after).isEmpty()) fail("Spark 的当前表设计不支持声明关系主键。");
        const auto format=after.engine.isEmpty() ? QString("PARQUET") : after.engine;
        for (const auto& object:after.objects) {
            if (object.kind!=TableObjectKind::Check || format!="DELTA")
                fail("Spark 表设计支持 Delta 的 CHECK 约束。");
        }
    }
    if((usesJdbcCatalog(k) || usesVerifiedJdbcBaseTables(k)) && !hasJdbcTableObjects(k) && (before.objects!=after.objects || (k!=K::Oscar && before.comment!=after.comment)))
        fail("此 JDBC 驱动的表设计支持字段和主键。其他表对象请用 SQL 修改。");
    if (!before.exists) {
        TableDefinition empty; QStringList creation = buildPreCreateTablePartitionSql(p, after); creation << createTableSql(p, after) << buildPostCreateTablePartitionSql(p, after);
        if (p.driver == K::TimescaleDb && after.node.tableProperties.value("timescaleHypertableDraft").toBool()) creation << timescaleNewHypertableSql(after, after.node.tableProperties.value("timescaleExtensionSchema").toString());
        return creation + tableObjectCreates(p, empty, after) + tablePropertySql(p, empty, after);
    }
    if(k==K::SQLite && requiresSqliteRebuild(before,after))return sqliteRebuildSql(p,before,after);
    statements=tableObjectDrops(p,before,after);
    if(before.node.object!=after.node.object || before.node.schema!=after.node.schema || before.node.database!=after.node.database)fail("修改页的表与数据库不可更改");
    if (k==K::Impala) {
        const bool kudu=before.engine=="KUDU";
        const auto alter="ALTER TABLE "+table;
        if (before.engine!=after.engine || primary(before)!=primary(after))
            fail("Impala 不支持在现有表上更换存储提供方或 Kudu 主键。");
        if (design::existingColumnOrder(before,after)!=design::columnOrder(after))
            fail("请使用 Impala 的原生迁移 SQL 调整列顺序。");
        const auto partitions=before.node.tableProperties.value("impalaPartitionColumns").toStringList();
        for (const auto& old:before.columns) {
            const auto found=std::find_if(after.columns.cbegin(),after.columns.cend(),[&](const auto& field) {
                return field.originalName==old.name;
            });
            const auto identifier=tableDdlIdentifier(old.name,k);
            if (found==after.columns.cend()) {
                if (old.primaryKey || partitions.contains(old.name,Qt::CaseInsensitive))
                    fail("Impala 主键和分区字段需要使用原生迁移。");
                statements<<alter+" DROP COLUMN "+identifier;
                continue;
            }
            if (found->name==old.name && sameProperties(*found,old)) continue;
            if (partitions.contains(old.name,Qt::CaseInsensitive)) fail("Impala 分区字段需要使用原生迁移。");
            if (kudu && (found->type.compare(old.type,Qt::CaseInsensitive)!=0 || found->nullable!=old.nullable))
                fail("Kudu 现有字段不能改变类型或可空性。");
            if (found->name!=old.name && std::any_of(before.columns.cbegin(),before.columns.cend(),[&](const auto& other){
                return other.name.compare(found->name,Qt::CaseInsensitive)==0 && other.name!=old.name;
            })) fail("Impala 目标字段名已经存在。");
            const auto current=tableDdlIdentifier(found->name,k);
            if (found->name!=old.name || found->type.compare(old.type,Qt::CaseInsensitive)!=0 ||
                found->comment!=old.comment || found->nullable!=old.nullable) {
                auto structural=*found;
                structural.defaultExpression=old.defaultExpression;
                statements<<alter+" CHANGE "+identifier+' '+columnSql(structural,k);
            }
            if (kudu && found->defaultExpression!=old.defaultExpression)
                statements<<alter+" ALTER COLUMN "+current+(found->defaultExpression.isEmpty()
                    ? " DROP DEFAULT" : " SET DEFAULT "+found->defaultExpression);
        }
        for (const auto& field:after.columns)
            if (field.originalName.isEmpty()) statements<<alter+" ADD COLUMNS ("+columnSql(field,k)+")";
        return statements+tablePropertySql(p,before,after);
    }
    if (usesSparkObjectDialect(k)) {
        const auto alter="ALTER TABLE "+table;
        const auto desired=design::columnOrder(after);
        auto existing=design::existingColumnOrder(before,after);
        const auto partitions=before.node.tableProperties.value("sparkPartitionColumns").toStringList();
        for (const auto& old:before.columns) {
            const auto found=std::find_if(after.columns.cbegin(),after.columns.cend(),[&](const auto& field){return field.originalName==old.name;});
            if (found!=after.columns.cend()) continue;
            if (!old.protectedReason.isEmpty()) fail(old.protectedReason);
            if (partitions.contains(old.name)) fail("请使用 Spark 原生迁移 SQL 移除分区字段。");
            statements<<alter+" DROP COLUMN "+tableDdlIdentifier(old.name,k);
        }
        const auto sparkRenamePlan=design::planTableColumnRenames(k,before.columns,after.columns);
        for (const auto& step:sparkRenamePlan.steps) {
            const auto oldIt=std::find_if(before.columns.cbegin(),before.columns.cend(),[&](const auto& f){return f.name==step.originalName;});
            if (oldIt!=before.columns.cend()) {
                if (!oldIt->protectedReason.isEmpty()) fail(oldIt->protectedReason);
                if (partitions.contains(oldIt->name)) fail("请使用 Spark 原生迁移 SQL 变更分区字段。");
            }
            statements<<alter+" RENAME COLUMN "+tableDdlIdentifier(step.fromName,k)+" TO "+tableDdlIdentifier(step.toName,k);
        }
        for (const auto& old:before.columns) {
            const auto found=std::find_if(after.columns.cbegin(),after.columns.cend(),[&](const auto& field){return field.originalName==old.name;});
            if (found==after.columns.cend()) continue;
            if (found->name==old.name && sameProperties(*found,old)) continue;
            if (!old.protectedReason.isEmpty()) fail(old.protectedReason);
            if (partitions.contains(old.name) && (old.name!=found->name || old.type!=found->type))
                fail("请使用 Spark 原生迁移 SQL 变更分区字段。");
            const auto change=alter+" ALTER COLUMN "+tableDdlIdentifier(found->name,k);
            if (old.type.compare(found->type,Qt::CaseInsensitive)!=0) statements<<change+" TYPE "+found->type;
            if (old.nullable!=found->nullable) statements<<change+(found->nullable ? " DROP NOT NULL" : " SET NOT NULL");
            if (old.defaultExpression!=found->defaultExpression) statements<<change+(found->defaultExpression.isEmpty() ? " DROP DEFAULT" : " SET DEFAULT "+found->defaultExpression);
            if (old.comment!=found->comment) statements<<change+" COMMENT "+hiveSqlLiteral(found->comment);
        }
        for (const auto& field:after.columns)
            if (field.originalName.isEmpty()) statements<<alter+" ADD COLUMNS ("+columnSql(field,k)+")";
        for (int i=0;i<desired.size();++i) {
            const auto position=existing.indexOf(desired[i]);
            if (i==position) continue;
            statements<<alter+" ALTER COLUMN "+tableDdlIdentifier(desired[i],k)+
                (i ? " AFTER "+tableDdlIdentifier(desired[i-1],k) : " FIRST");
            existing.move(position,i);
        }
        return statements+tableObjectCreates(p,before,after)+tablePropertySql(p,before,after);
    }
    if(!mysql(k) && k!=K::SQLite && k!=K::DatabricksSql && !usesHiveFieldDdl(k) && design::existingColumnOrder(before,after)!=design::columnOrder(after))fail("该引擎不支持原地修改字段顺序");
    // Existing primary keys, identity, generated fields and dependencies need richer editors.
    const auto existingPrimary = primary(before);
    QSet<QString> hiveRemoved;
    if (usesHiveFieldDdl(k)) {
        for (const auto& field:before.columns)
            if (!origins.contains(field.name)) hiveRemoved.insert(field.name);
        if (!hiveRemoved.isEmpty()) {
            const auto partitions=before.node.tableProperties.value("hivePartitionColumns").toStringList();
            const auto buckets=before.node.tableProperties.value("hiveBucketColumns").toStringList();
            const bool nativeDelete=usesTranswarpWarehouse(k) &&
                QStringList{"HOLODESK","HYPERDRIVE","ESDRIVE","SEARCH"}.contains(before.engine);
            if (nativeDelete) {
                for (const auto& field:before.columns) {
                    if (!hiveRemoved.contains(field.name)) continue;
                    const bool indexed=std::any_of(before.objects.cbegin(),before.objects.cend(),[&](const auto& object) {
                        return object.kind==TableObjectKind::Index && object.columns.contains(field.name,Qt::CaseInsensitive);
                    });
                    if (field.primaryKey || indexed || partitions.contains(field.name,Qt::CaseInsensitive) ||
                        buckets.contains(field.name,Qt::CaseInsensitive)) fail("Inceptor 键字段需保留，请先迁移相关约束或索引。");
                    statements<<"ALTER TABLE "+table+" DELETE COLUMNS ("+tableDdlIdentifier(field.name,k)+")";
                }
            } else {
                const auto serde=before.node.tableProperties.value("serde library").toString().section('.',-1);
                const bool replaceable=usesTranswarpWarehouse(k) ?
                    QStringList{"TEXTFILE","ORC","TORC","PARQUET","SEQUENCEFILE"}.contains(before.engine) :
                    QStringList{"DynamicSerDe","MetadataTypedColumnsetSerDe","LazySimpleSerDe","ColumnarSerDe"}.contains(serde);
                if (!replaceable || !partitions.isEmpty())
                    fail("此 Hive 存储格式的字段删除需要通过原生迁移 SQL 处理。");
                QStringList definitions;
                bool removed=false;
                for (const auto& field:before.columns) {
                    if (hiveRemoved.contains(field.name)) { removed=true; continue; }
                    if (removed) fail("Hive 按文件列位置读取此表。只允许直接删除末尾字段。");
                    definitions<<tableDdlIdentifier(field.name,k)+" "+field.type+
                        (field.comment.isEmpty() ? QString{} : " COMMENT "+hiveSqlLiteral(field.comment));
                }
                if (definitions.isEmpty()) fail("请至少保留一个 Hive 原有字段。");
                if (!before.objects.isEmpty() || !before.primaryKeyName.isEmpty() ||
                    std::any_of(before.columns.cbegin(),before.columns.cend(),[](const auto& field) {
                        return !field.nullable || !field.defaultExpression.isEmpty();
                    })) fail("已有约束的 Hive 表请通过迁移 SQL 调整字段列表。");
                statements<<"ALTER TABLE "+table+" REPLACE COLUMNS ("+definitions.join(", ")+")"+(k==K::Hive?" RESTRICT":"");
            }
        }
    }
    const auto requestedPrimary = primary(after);
    const bool keyChanged = existingPrimary != primary(after,true);
    if (k==K::ArgoDb && before.engine=="HOLODESK" && keyChanged)
        fail("Holodesk Rowkey 在建表时确定。改变已有 Rowkey 需要迁移到新表。");
    if (k==K::Snowflake && before.node.tableProperties.value("snowflakeHybrid").toBool() && keyChanged)
        fail("Snowflake 混合表的主键只能在创建时定义。");
    const bool oceanBaseReplaceKey = k == K::OceanBaseOracle && keyChanged &&
        !existingPrimary.isEmpty() && !requestedPrimary.isEmpty();
    QStringList afterPrimaryChange;
    if (k == K::TiDB && keyChanged && !existingPrimary.isEmpty() &&
        before.node.tableProperties.value("tiDbPrimaryKeyType").toString() != "NONCLUSTERED")
        fail("TiDB 只支持原地修改或删除已确认的非聚集主键。");
    if (k == K::Dameng && keyChanged) {
        const auto source = design::tokens(before.rawSql, k);
        for (int i = 0; i + 2 < source.size(); ++i) {
            if (source[i].text.compare("CLUSTER", Qt::CaseInsensitive) == 0 &&
                source[i+1].text.compare("PRIMARY", Qt::CaseInsensitive) == 0 &&
                source[i+2].text.compare("KEY", Qt::CaseInsensitive) == 0 &&
                (i == 0 || source[i-1].text.compare("NOT", Qt::CaseInsensitive) != 0))
                fail("达梦不支持原地删除或替换聚集主键");
        }
    }
    const bool cockroachImplicitKey=(k==K::CockroachDb || k==K::KwDb) && keyChanged && requestedPrimary.isEmpty();
    if (cockroachImplicitKey) {
        if (before.primaryKeyName.isEmpty()) fail("请重新读取现有主键。");
        if (before.columns.size()!=after.columns.size() || before.objects!=after.objects)
            fail("请先单独保存 CockroachDB 显式主键的移除。");
        for (int i=0;i<before.columns.size();++i) {
            auto candidate=after.columns[i];
            candidate.primaryKey=before.columns[i].primaryKey;
            if (candidate!=before.columns[i]) fail("请先单独保存 CockroachDB 显式主键的移除。");
        }
    }
    const bool ysqlKeyChange=k==K::YugabyteDb && keyChanged;
    if (ysqlKeyChange) {
        if (before.node.tableProperties.value("partitionedTable").toBool())
            fail("分区表的主键请按分区规则管理。");
        if (before.columns.size()!=after.columns.size() || before.objects!=after.objects ||
            before.comment!=after.comment || before.tablespace!=after.tablespace)
            fail("请单独保存 YugabyteDB 主键变更。");
        QStringList changes, keys;
        QSet<QString> afterNames;
        for (int i=0;i<before.columns.size();++i) {
            auto candidate=after.columns[i];
            candidate.primaryKey=before.columns[i].primaryKey;
            if (after.columns[i].primaryKey) candidate.nullable=before.columns[i].nullable;
            if (candidate!=before.columns[i])
                fail("请先单独保存主键之外的字段变更。");
            afterNames.insert(candidate.name);
        }
        for (const auto& column:requestedPrimary) {
            if (!afterNames.contains(column)) fail("新主键字段必须已经存在。");
            keys << tableDdlIdentifier(column,k);
        }
        if (!existingPrimary.isEmpty()) {
            if (before.primaryKeyName.isEmpty()) fail("请重新读取主键名称。");
            changes << "DROP CONSTRAINT "+tableDdlIdentifier(before.primaryKeyName,k)+" RESTRICT";
        }
        if (!keys.isEmpty())
            changes << "ADD "+(before.primaryKeyName.isEmpty() ? QString{} :
                "CONSTRAINT "+tableDdlIdentifier(before.primaryKeyName,k)+" ")+"PRIMARY KEY ("+keys.join(", ")+")";
        return {"ALTER TABLE "+table+' '+changes.join(", ")};
    }
    const bool tiDbReplacePrimary = k==K::TiDB && keyChanged &&
        !existingPrimary.isEmpty() && !requestedPrimary.isEmpty();
    QStringList tiDbPrimaryGuards;
    if (tiDbReplacePrimary) {
        const auto qualifiedColumns = [&](const QStringList &keys) {
            QStringList quoted;
            for (const auto &key : keys) {
                const auto column = std::find_if(before.columns.cbegin(),before.columns.cend(),
                    [&](const auto &candidate) { return candidate.name == key; });
                const auto final = std::find_if(after.columns.cbegin(),after.columns.cend(),
                    [&](const auto &candidate) { return candidate.name == key; });
                if (column == before.columns.cend() || final == after.columns.cend() ||
                    column->nullable || final->nullable || column->type != final->type ||
                    final->originalName != key)
                    fail("请先保存 TiDB 主键列的变更，并将新旧主键列设为 NOT NULL，再替换主键。");
                quoted << tableDdlIdentifier(key,k);
            }
            return quoted.join(", ");
        };
        // TiDB rejects dropping and adding PRIMARY in one ALTER. Keep both
        // unique keys enforced while switching, including on a partial save.
        for (const auto &keys : {existingPrimary,requestedPrimary}) {
            const auto columns = qualifiedColumns(keys);
            const auto digest = QCryptographicHash::hash((table + columns).toUtf8(),
                                                         QCryptographicHash::Sha256).toHex().left(16);
            const auto index = tableDdlIdentifier("quesail_primary_" + QString::fromLatin1(digest),k);
            if (!tiDbPrimaryGuards.contains(index)) {
                statements << "CREATE UNIQUE INDEX " + index + " ON " + table + " (" + columns + ")";
                tiDbPrimaryGuards << index;
            }
        }
    }
    if (k==K::Derby && keyChanged && !existingPrimary.isEmpty() &&
        before.node.tableProperties.value("derbyPkState").toString()!="E")
        fail("请通过 Derby 原生 SQL 修改具有额外约束属性的主键。");
    if(keyChanged && !existingPrimary.isEmpty() && k!=K::CockroachDb && k!=K::KwDb && !oceanBaseReplaceKey){
        if(k==K::DuckDb)fail("DuckDB 支持添加主键。替换或删除已有主键需要重建表。");
        if (tiDbReplacePrimary) afterPrimaryChange << "ALTER TABLE " + table + " DROP PRIMARY KEY";
        else if (mysql(k) || k == K::OceanBaseOracle || k==K::DatabricksSql)
            statements << "ALTER TABLE " + table + " DROP PRIMARY KEY"+(k==K::DatabricksSql ? " RESTRICT" : "");
        else {if(before.primaryKeyName.isEmpty())fail("请重新读取主键约束名称");statements<<"ALTER TABLE "+table+" DROP CONSTRAINT "+tableDdlIdentifier(before.primaryKeyName,k)+(k==K::Snowflake ? " RESTRICT" : "");}
    }
    const auto dropSqlServerDefault = [&](const TableColumn &old, const QString &currentName) {
        if (!old.defaultConstraint.trimmed().isEmpty()) {
            statements << "ALTER TABLE " + table + " DROP CONSTRAINT " +
                          tableDdlIdentifier(old.defaultConstraint, k);
        } else if (!old.defaultExpression.trimmed().isEmpty()) {
            const auto drop = buildSqlServerDropDefaultConstraintSql(table, currentName);
            if (!drop.isEmpty()) statements << drop;
        }
    };
    // Phase 1: Drop removed columns first so renamed columns can safely reuse freed names.
    QSet<QString> deferredDropKeys;
    for(const auto& old:before.columns) {
        const auto now=std::find_if(after.columns.begin(),after.columns.end(),[&](const auto& a){return a.originalName==old.name;});
        if(now!=after.columns.end()) continue;
        if (usesHiveFieldDdl(k) && hiveRemoved.contains(old.name)) continue;
        if(!old.protectedReason.isEmpty())fail(old.protectedReason);
        if (k == K::SQLServer) dropSqlServerDefault(old, old.name);
        const auto drop = "ALTER TABLE " + table + (k == K::Firebird ? " DROP " : " DROP COLUMN ") +
            tableDdlIdentifier(old.name, k)+(k==K::Snowflake ? " RESTRICT" : "");
        if (oceanBaseReplaceKey && old.primaryKey) {
            afterPrimaryChange << drop;
            deferredDropKeys.insert(exactNames ? old.name : old.name.toCaseFolded());
        } else statements << drop;
    }
    // Phase 2: Scheduled column renames (reverse chains, cycle breaking via short temp names).
    const auto renamePlan = design::planTableColumnRenames(k, before.columns, after.columns, deferredDropKeys);
    const auto findColByName = [&](const QVector<TableColumn>& cols, const QString& n, bool byOrig) -> const TableColumn* {
        for (const auto& c : cols) if ((byOrig ? c.originalName : c.name) == n) return &c;
        return nullptr;
    };
    for (const auto& step : renamePlan.steps) {
        if (const auto* old = findColByName(before.columns, step.originalName, false); old && !old->protectedReason.isEmpty())
            fail(old->protectedReason);
    }
    QSet<int> mysqlPhaseBarriers;
    QSet<QString> handledRenames;
    const bool separateMySqlPhases = mysql(k) && renamePlan.requiresPhaseSeparation();
    if (separateMySqlPhases) mysqlPhaseBarriers.insert(int(statements.size()));
    const auto emitInceptorAlter = [&](const TableColumn& old, const TableColumn& now, const QString& fromName) { design::appendInceptorColumnAlter(k, table, before, old, now, fromName, [&](const TableColumn& c) { return columnSql(c, k, false); }, statements); };
    const auto emitHiveAlter = [&](const TableColumn& old, const TableColumn& now, const QString& fromName) { design::appendHiveColumnAlter(k, table, before, old, now, fromName, hiveSqlLiteral, statements); };
    for (const auto& step : renamePlan.steps) {
        const auto* old = findColByName(before.columns, step.originalName, false);
        const auto* now = findColByName(after.columns, step.originalName, true);
        if (!old || !now) continue;
        if (mysql(k)) {
            if (separateMySqlPhases) mysqlPhaseBarriers.insert(int(statements.size()));
            // Pure metadata moves during cycle swaps prevent Phase 3 errors stranding temp columns.
            const bool pureMove = step.isTempStep || renamePlan.usesTemporaryColumn;
            TableColumn c = pureMove ? *old : *now; c.name = step.toName;
            if (!pureMove) { c.attributes = old->attributes; handledRenames.insert(step.originalName); }
            statements<<"ALTER TABLE "+table+" CHANGE COLUMN "+tableDdlIdentifier(step.fromName,k)+" "+columnSql(c,k);
        } else if (usesTranswarpWarehouse(k)) {
            if (step.isTempStep) {
                if (before.node.tableProperties.value("hiveBucketColumns").toStringList().contains(old->name,Qt::CaseInsensitive))
                    fail("Inceptor 分桶键的名称和类型需在存储迁移中调整。");
                TableColumn tmp = *old; tmp.name = step.toName;
                statements<<"ALTER TABLE "+table+" CHANGE COLUMN "+tableDdlIdentifier(step.fromName,k)+" "+columnSql(tmp,k,false);
            } else { emitInceptorAlter(*old, *now, step.fromName); handledRenames.insert(step.originalName); }
        } else if (k==K::Hive) {
            if (step.isTempStep) {
                if (!before.node.tableProperties.value("hivePartitionColumns").toStringList().isEmpty()) fail("Hive 分区表的字段变更需要明确分区迁移策略。");
                statements<<"ALTER TABLE "+table+" CHANGE COLUMN "+tableDdlIdentifier(step.fromName,k)+" "+tableDdlIdentifier(step.toName,k)+" "+old->type+" COMMENT "+hiveSqlLiteral(old->comment)+" RESTRICT";
            } else { emitHiveAlter(*old, *now, step.fromName); handledRenames.insert(step.originalName); }
        } else {
            statements<<design::buildStandardColumnRenameSql(k, table, step.fromName, step.toName);
        }
    }
    if (separateMySqlPhases) mysqlPhaseBarriers.insert(int(statements.size()));
    // Phase 3: Apply property alterations on kept columns (using final column names).
    for(auto old:before.columns) {
        if (handledRenames.contains(old.name)) continue;
        auto now=std::find_if(after.columns.begin(),after.columns.end(),[&](auto a){return a.originalName==old.name;});
        if(now==after.columns.end()) continue;
        auto properties = *now;
        properties.primaryKey = old.primaryKey;
        const bool renamed = now->name != old.name;
        const bool changed = !sameProperties(old, properties);
        if(!renamed && !changed)continue;
        auto withoutComment=properties;withoutComment.comment=old.comment;
        if((usesJdbcCatalog(k) || usesVerifiedJdbcBaseTables(k)) && !hasJdbcTableObjects(k) && k!=K::Oscar && old.comment!=now->comment)fail("请通过 SQL 修改字段注释");
        if(!renamed && sameProperties(old,withoutComment) && !mysql(k) && k!=K::Snowflake && k!=K::DatabricksSql && !usesHiveFieldDdl(k))continue;
        if(!old.protectedReason.isEmpty())fail(old.protectedReason);
        auto column=tableDdlIdentifier(now->name,k);
        if(mysql(k)) {
            if (renamed && !changed) continue;
            auto c=*now;c.attributes=old.attributes;
            statements<<"ALTER TABLE "+table+(renamed?" MODIFY COLUMN ":" CHANGE COLUMN "+tableDdlIdentifier(old.name,k)+" ")+columnSql(c,k);continue;
        }
        if (usesTranswarpWarehouse(k)) { emitInceptorAlter(old, *now, old.name); continue; }
        if (k==K::Hive) { emitHiveAlter(old, *now, old.name); continue; }
        if(!changed)continue;
        if(k==K::SQLite)fail("当前 SQLite 支持增删字段及重命名；修改字段类型、默认值或约束需通过 SQL 重建表");

        if(now->primaryKey && now->nullable)fail("主键字段不能允许 NULL");
        const QString &oldType = old.type, &newType = now->type; const bool typeChanged = (oldType != newType);
        if (k==K::DuckDb || k==K::Firebird) {
            if(k==K::Firebird && (old.autoIncrement!=now->autoIncrement || old.generation!=now->generation))
                fail("请通过 SQL 修改 Firebird 已有字段的自增方式");
            if(old.generatedExpression!=now->generatedExpression || old.collation!=now->collation)
                fail("请通过 SQL 修改已有字段的生成表达式或排序规则");
            const auto prefix = "ALTER TABLE " + table + " ALTER COLUMN " + column;
            if (typeChanged) statements << prefix + " TYPE " + newType;
            if(old.defaultExpression!=now->defaultExpression)
                statements<<prefix+(now->defaultExpression.isEmpty()?" DROP DEFAULT":" SET DEFAULT "+now->defaultExpression);
            if(old.nullable!=now->nullable)statements<<prefix+(now->nullable?" DROP NOT NULL":" SET NOT NULL");
        } else if(usesNativePostgres(k) || k==K::KwDb) {
            if(old.autoIncrement!=now->autoIncrement)statements<<"ALTER TABLE "+table+" ALTER COLUMN "+column+(now->autoIncrement?" ADD GENERATED "+QString(now->generation=="ALWAYS"?"ALWAYS":"BY DEFAULT")+" AS IDENTITY":" DROP IDENTITY");
            else if(old.autoIncrement && old.generation!=now->generation)statements<<"ALTER TABLE "+table+" ALTER COLUMN "+column+" SET GENERATED "+QString(now->generation=="ALWAYS"?"ALWAYS":"BY DEFAULT");
            if(typeChanged)statements<<"ALTER TABLE "+table+" ALTER COLUMN "+column+" TYPE "+newType;
            if(old.defaultExpression!=now->defaultExpression)statements<<"ALTER TABLE "+table+" ALTER COLUMN "+column+(now->defaultExpression.isEmpty()?" DROP DEFAULT":" SET DEFAULT "+now->defaultExpression);
            if(old.nullable!=now->nullable)statements<<"ALTER TABLE "+table+" ALTER COLUMN "+column+(now->nullable?" DROP NOT NULL":" SET NOT NULL");
        } else if(k==K::DatabricksSql) {
            if (old.autoIncrement!=now->autoIncrement || old.generation!=now->generation ||
                old.generatedExpression!=now->generatedExpression || old.collation!=now->collation)
                fail("请使用原生 SQL 修改标识、生成表达式或字段排序规则。");
            const auto prefix="ALTER TABLE "+table+" ALTER COLUMN "+column;
            if (typeChanged) statements<<prefix+" TYPE "+newType;
            if (old.defaultExpression!=now->defaultExpression)
                statements<<prefix+(now->defaultExpression.isEmpty()?" DROP DEFAULT":" SET DEFAULT "+now->defaultExpression);
            if (old.nullable!=now->nullable) statements<<prefix+(now->nullable?" DROP NOT NULL":" SET NOT NULL");
            if (old.comment!=now->comment) statements<<prefix+" COMMENT "+databricksLiteral(now->comment);
        } else if(k==K::Snowflake) {
            if (old.autoIncrement!=now->autoIncrement || old.generation!=now->generation ||
                old.generatedExpression!=now->generatedExpression || old.collation!=now->collation)
                fail("标识、虚拟表达式或排序规则的修改请使用原生 SQL。");
            const auto prefix="ALTER TABLE "+table+" ALTER COLUMN "+column;
            if (typeChanged) statements<<prefix+" SET DATA TYPE "+newType;
            if (old.defaultExpression!=now->defaultExpression) {
                if (!now->defaultExpression.isEmpty())
                    fail("已有字段的默认值只能移除。序列默认值变更请使用原生 SQL。");
                statements<<prefix+" DROP DEFAULT";
            }
            if (old.nullable!=now->nullable) statements<<prefix+(now->nullable ? " DROP NOT NULL" : " SET NOT NULL");
            if (old.comment!=now->comment)
                statements<<"COMMENT ON COLUMN "+table+"."+column+" IS "+snowflakeLiteral(now->comment);
        } else if (k==K::Redshift) {
            if (old.type!=now->type || old.nullable!=now->nullable || old.defaultExpression!=now->defaultExpression ||
                old.autoIncrement!=now->autoIncrement || old.generation!=now->generation ||
                old.generatedExpression!=now->generatedExpression || old.collation!=now->collation)
                fail("Redshift 的类型、默认值、空值或标识属性变更请使用原生 SQL。");
        } else if(usesJdbcCatalog(k) || usesVerifiedJdbcBaseTables(k)) {
            if (k==K::Derby && (old.generatedExpression!=now->generatedExpression || old.collation!=now->collation || old.comment!=now->comment))
                fail("Derby 字段编辑只接受引擎支持的类型、默认值和空值修改。");
            if ((usesPostgresTableDesignJdbc(k) || k==K::Db2) &&
                (old.generatedExpression!=now->generatedExpression || old.collation!=now->collation))
                fail("请通过 SQL 修改已有字段的生成表达式或排序规则");
            if(old.autoIncrement!=now->autoIncrement || old.generation!=now->generation)
                fail("请通过 SQL 修改生成字段");
            if (typeChanged && (k==K::Oscar || k==K::XuguDb))
                statements<<"ALTER TABLE "+table+" MODIFY "+column+" "+newType;
            else if(typeChanged)
                statements<<"ALTER TABLE "+table+" ALTER COLUMN "+column+
                    (usesPostgresCompatibleSql(k) ? " TYPE " : " SET DATA TYPE ")+newType;
            if(old.defaultExpression!=now->defaultExpression)
                statements<<"ALTER TABLE "+table+" ALTER COLUMN "+column+
                    (now->defaultExpression.isEmpty() ? " DROP DEFAULT" :
                        (k==K::XuguDb ? " DEFAULT " : " SET DEFAULT ")+now->defaultExpression);
            if(old.nullable!=now->nullable)
                statements<<"ALTER TABLE "+table+" ALTER COLUMN "+column+(now->nullable ? " DROP NOT NULL" : " SET NOT NULL");
        } else if(usesOracleSql(k) || usesSchemaOnlyJdbc(k)) {
            if((k==K::OceanBaseOracle || k==K::YashanDb) && (old.autoIncrement!=now->autoIncrement || old.generation!=now->generation ||
                                        old.generatedExpression!=now->generatedExpression || old.collation!=now->collation))
                fail("请通过 SQL 修改已有字段的标识、生成表达式或排序规则");
            if(k==K::Dameng && old.autoIncrement!=now->autoIncrement)
                fail("请通过 SQL 修改达梦已有字段的自增方式");
            QStringList changes;
            if(typeChanged)
                changes << (k == K::Dameng ? applyDamengVarcharUnitPreference(newType, after.damengVarcharUnit) : newType);
            const bool removeDefault = k==K::Dameng && !old.defaultExpression.isEmpty() && now->defaultExpression.isEmpty();
            if(removeDefault)statements<<"ALTER TABLE "+table+" ALTER COLUMN "+column+" DROP DEFAULT";
            else if(old.defaultExpression!=now->defaultExpression)changes<<"DEFAULT "+(now->defaultExpression.isEmpty()?QString("NULL"):now->defaultExpression);
            if (old.nullable != now->nullable) {
                if (oceanBaseReplaceKey && old.primaryKey && !now->primaryKey && now->nullable)
                    afterPrimaryChange << "ALTER TABLE " + table + " MODIFY (" + column + " NULL)";
                else changes << (now->nullable ? "NULL" : "NOT NULL");
            }
            if(!changes.isEmpty())
                statements<<"ALTER TABLE "+table+" MODIFY ("+column+" "+changes.join(' ')+")";
        } else if(k==K::SQLServer) {
            // The column has already been renamed. Bind a replacement default only
            // after the new type is in effect, and avoid rewriting a default-only column.
            const bool replaceDefault = old.defaultExpression != now->defaultExpression;
            if (replaceDefault) dropSqlServerDefault(old, now->name);
            if (typeChanged || old.nullable != now->nullable || old.collation != now->collation) {
                const auto attributes = now->collation.isEmpty() ? old.attributes :
                    "COLLATE " + tableDdlIdentifier(now->collation, k);
                statements << "ALTER TABLE " + table + " ALTER COLUMN " + column + " " + newType +
                    (attributes.isEmpty() ? QString{} : " " + attributes) + (now->nullable ? " NULL" : " NOT NULL");
            }
            if (replaceDefault && !now->defaultExpression.isEmpty())
                statements << "ALTER TABLE " + table + " ADD DEFAULT " + now->defaultExpression + " FOR " + column;
        }
    }
    for(auto c:after.columns)if(c.originalName.isEmpty()) {

        if (usesTranswarpWarehouse(k)) {
            statements<<"ALTER TABLE "+table+" ADD COLUMNS ("+columnSql(c,k,false)+")";
        } else if (k==K::Hive) {
            statements<<"ALTER TABLE "+table+" ADD COLUMNS ("+tableDdlIdentifier(c.name,k)+" "+c.type+
                (c.comment.isEmpty() ? QString{} : " COMMENT "+hiveSqlLiteral(c.comment))+") RESTRICT";
            const auto field=tableDdlIdentifier(c.name,k);
            const auto prefix="ALTER TABLE "+table+" CHANGE COLUMN "+field+" "+field+" "+c.type;
            if (!c.defaultExpression.isEmpty()) statements<<prefix+" DEFAULT "+c.defaultExpression+" ENABLE";
            if (!c.nullable) statements<<prefix+" NOT NULL ENABLE";
        } else if (k==K::DatabricksSql) {
            auto added=c;
            added.defaultExpression.clear();
            statements<<"ALTER TABLE "+table+" ADD COLUMNS ("+columnSql(added,k,false)+")";
            if (!c.defaultExpression.isEmpty())
                statements<<"ALTER TABLE "+table+" ALTER COLUMN "+tableDdlIdentifier(c.name,k)+" SET DEFAULT "+c.defaultExpression;
        }
        else statements<<"ALTER TABLE "+table+(usesOracleSql(k)?" ADD (":" ADD ")+columnSql(c,k,false,after.damengVarcharUnit)+(usesOracleSql(k)?")":"");
    }
    if (cockroachImplicitKey) {
        const auto keyName=tableDdlIdentifier(before.primaryKeyName,k);
        const auto fieldName="quesail_rowid_" + QString::fromLatin1(QCryptographicHash::hash(
            (before.node.schema + '/' + before.node.object + '/' + before.primaryKeyName).toUtf8(),
            QCryptographicHash::Sha256).toHex().left(14));
        const auto field=tableDdlIdentifier(fieldName,k);
        statements << "ALTER TABLE " + table + " ADD COLUMN " + field +
            " INT8 NOT VISIBLE NOT NULL DEFAULT unique_rowid(), DROP CONSTRAINT " + keyName +
            ", ADD CONSTRAINT " + keyName + " PRIMARY KEY (" + field + ")";
    }
    if (keyChanged && !requestedPrimary.isEmpty()) {
        auto keys = requestedPrimary;
        for (auto& key : keys) key = tableDdlIdentifier(key, k);
        if (k==K::CockroachDb || k==K::KwDb) {
            const auto action=existingPrimary.isEmpty() ? " ADD CONSTRAINT " +
                tableDdlIdentifier(before.primaryKeyName.isEmpty() ? "primary" : before.primaryKeyName,k) + " PRIMARY KEY ("
                : QString(" ALTER PRIMARY KEY USING COLUMNS (");
            statements<<"ALTER TABLE "+table+action+keys.join(", ")+")";
        }
        else if (oceanBaseReplaceKey)
            statements << "ALTER TABLE " + table + " MODIFY PRIMARY KEY (" + keys.join(", ") + ")";
        else {
            static const QRegularExpression oracleSysConstraint(QStringLiteral("^SYS_C\\d+$"),
                                                                QRegularExpression::CaseInsensitiveOption);
            const bool dropSysName = k == K::TiDB ||
                (k == K::Dameng && design::damengSystemConstraintName(before.primaryKeyName)) ||
                (usesOracleSql(k) && oracleSysConstraint.match(before.primaryKeyName).hasMatch());
            const auto keyName = dropSysName ? QString{} : before.primaryKeyName;
            auto& targetStatements = tiDbReplacePrimary ? afterPrimaryChange : statements;
            targetStatements<<"ALTER TABLE "+table+" ADD "+(keyName.isEmpty()?QString{}:"CONSTRAINT "+tableDdlIdentifier(keyName,k)+" ")+
                (k==K::Dameng?"NOT CLUSTER ":"")+"PRIMARY KEY ("+keys.join(", ")+")" +
                (k==K::TiDB?" NONCLUSTERED":usesHiveFieldDdl(k)?" DISABLE NOVALIDATE":"");
        }
    }
    if (usesHiveFieldDdl(k) && design::existingColumnOrder(before,after)!=design::columnOrder(after)) {
        auto current=design::existingColumnOrder(before,after);
        const auto desired=design::columnOrder(after);
        if (!before.node.tableProperties.value("hivePartitionColumns").toStringList().isEmpty())
            fail("Hive 分区表调整字段顺序需通过原生迁移 SQL。");
        for (int i=0;i<desired.size();++i) {
            const auto position=current.indexOf(desired[i]);
            if (position==i) continue;
            const auto field=tableDdlIdentifier(desired[i],k);
            statements<<"ALTER TABLE "+table+" CHANGE COLUMN "+field+" "+field+" "+after.columns[i].type+
                (i ? " AFTER "+tableDdlIdentifier(desired[i-1],k) : " FIRST")+(k==K::Hive?" RESTRICT":"");
            current.move(position,i);
        }
    }
    if (k==K::DatabricksSql) {
        auto current=design::existingColumnOrder(before,after);
        const auto desired=design::columnOrder(after);
        for (int i=0;i<desired.size();++i) {
            const auto position=current.indexOf(desired[i]);
            if (position==i) continue;
            statements<<"ALTER TABLE "+table+" ALTER COLUMN "+tableDdlIdentifier(desired[i],k)+
                (i ? " AFTER "+tableDdlIdentifier(desired[i-1],k) : " FIRST");
            current.move(position,i);
        }
    }
    if(mysql(k)){
        auto current=design::existingColumnOrder(before,after);auto desired=design::columnOrder(after);
        for(int i=0;i<desired.size();++i){int at=current.indexOf(desired[i]);if(at==i)continue;const auto& c=after.columns[i];if(!c.protectedReason.isEmpty())fail(c.protectedReason);statements<<"ALTER TABLE "+table+" MODIFY COLUMN "+columnSql(c,k)+(i==0?" FIRST":" AFTER "+tableDdlIdentifier(desired[i-1],k));current.move(at,i);}
    }
    for (const auto &index : tiDbPrimaryGuards)
        afterPrimaryChange << "DROP INDEX " + index + " ON " + table;
    statements << afterPrimaryChange << tableObjectCreates(p,before,after) << tablePropertySql(p,before,after) << buildAlterTablePartitionSql(p,before,after);
    if(mysql(k)){
        QStringList combined,remaining;int anchor=-1;auto prefix="ALTER TABLE "+table+" ";auto suffix=" ON "+table;
        auto flushCombined=[&]{if(!combined.isEmpty()){remaining.insert(qMax(0,anchor),prefix+combined.join(",\n    "));combined.clear();anchor=-1;}};
        const QRegularExpression createIndex("^CREATE (?:UNIQUE |FULLTEXT |SPATIAL )?INDEX ");
        for(int si=0;si<int(statements.size());++si){
            if(mysqlPhaseBarriers.contains(si)) flushCombined();
            const auto& statement=statements.at(si);
            const bool indexCreate = createIndex.match(statement).hasMatch() && statement.contains(" ON "+table+" ");
            const bool indexDrop = statement.startsWith("DROP INDEX ") && statement.endsWith(suffix);
            if ((k == K::OceanBase && statement.startsWith(prefix+"TABLESPACE ")) || ((k == K::PolarDbMySql || k == K::PolarDbXStandard || k == K::GreatSql) && statement.startsWith(prefix+"TABLESPACE="))) { remaining << statement; continue; }
            if (statement.startsWith(prefix) && (statement.contains("PARTITION BY ") || statement.contains("ADD PARTITION") || statement.contains("DROP PARTITION") || statement.contains("REORGANIZE PARTITION") || statement.contains("COALESCE PARTITION") || statement.contains("REMOVE PARTITIONING"))) { flushCombined(); remaining << statement; continue; }
            if (k == K::TiDB && (indexCreate || indexDrop || statement.startsWith(prefix+"RENAME INDEX ") || statement.startsWith(prefix+"DROP CONSTRAINT ") || statement.startsWith(prefix+"ALTER CONSTRAINT ") || (tiDbReplacePrimary && (statement.startsWith(prefix+"DROP PRIMARY KEY") || statement.startsWith(prefix+"ADD PRIMARY KEY"))))) { remaining << statement; continue; }
            QString clause;if(statement.startsWith(prefix) && !statement.mid(prefix.size()).startsWith("DROP FOREIGN KEY ") && !statement.mid(prefix.size()).startsWith("DROP CHECK ") && !statement.mid(prefix.size()).startsWith("ADD CONSTRAINT "))clause=statement.mid(prefix.size());else if(indexDrop)clause="DROP INDEX "+statement.mid(11,statement.size()-11-suffix.size());
            else if(indexCreate){auto pos=statement.indexOf(" ON "+table+" ");clause="ADD "+statement.mid(7,pos-7)+statement.mid(pos+4+table.size());}
            if(clause.isEmpty())remaining<<statement;else{if(anchor<0)anchor=remaining.size();combined<<clause;}
        }
        flushCombined();return remaining;
    }
    // XuguDB DDL commits separately from JDBC DML. Reject multi-statement
    // saves so one failure cannot leave the table half migrated.
    if (k==K::XuguDb && statements.size()>1)
        fail("虚谷的表结构保存每次提交一条 DDL，请分次保存这些修改。");
    return statements;
}
TableDesignResult applyTableChanges(const ConnectionProfile& p,const TableDefinition& original,
                                    const TableDefinition& requested,const Cancellation& cancel) {
    if (isGenericJdbc(p.driver)) return applyGenericJdbcTableChanges(p,original,requested,cancel);
    auto before=original, after=requested;
    if (p.driver==K::ManticoreSearch && !before.exists) after.node.object=after.node.name=manticoreCreatedName(after.node.object);
    TableDesignResult result;result.definition=before;bool transaction=false,commitAttempted=false;std::unique_ptr<Database> db;
    QString gbaseRecoverKey;
    bool gbaseKeyDropped=false;
    const bool driverTransaction = isInterSystems(p.driver) || p.driver==K::Derby || (usesVerifiedJdbcBaseTables(p.driver) && p.driver!=K::XuguDb) || usesInformixObjectCatalog(p.driver) || p.driver==K::Firebird || p.driver==K::Db2 ||
                                   usesPostgresTableDesignJdbc(p.driver) || hasGaussDatabaseNode(p.driver);
    auto transact = [&](TransactionAction action, const Cancellation& token) {
        if (hasGaussDatabaseNode(p.driver)) {
            gaussTransaction(*db,action,token);
        } else if (driverTransaction) {
            const auto response=db->transaction(action,token);
            if (response.cancelled) fail("操作已停止");
            if (!response.error.isEmpty()) fail(response.error);
        } else {
            const auto command = action==TransactionAction::Commit ? "COMMIT" :
                action==TransactionAction::Rollback ? "ROLLBACK" :
                p.driver==K::SQLServer ? "BEGIN TRANSACTION" : p.driver==K::SQLite ? "BEGIN IMMEDIATE" : "BEGIN";
            checked(*db,command,token);
        }
    };
    try {
        if(p.http.enabled)fail("HTTP 隧道不支持表设计会话，请使用直连或 SSH 保存结构");
        if(p.readOnly)fail("只读连接无法保存表结构");
        if(cancel->load()) {result.cancelled=true;return result;}
        if (isInterSystems(p.driver) || isStreamingSql(p.driver)) {
            auto connection=scopeDatabase(p,after.node);
            connection.advanced.initialSql.clear();
            db=connectDatabase(connection);
            if (before.exists) {
                const auto live=readTableDefinition(*db,connection,before.node,cancel,true);
                if ((isInterSystems(p.driver) && (live.node.key!=before.node.key ||
                     !live.node.tableProperties.value("interSystemsDdlAllowed").toBool())) ||
                    live.rawSql!=before.rawSql || live.objects!=before.objects || live.comment!=before.comment ||
                    live.columns!=before.columns) fail("表结构已变化，请重新加载。");
            }
        }
        if (p.driver==K::Ignite3 || p.driver==K::Ignite2) {
            auto connection=p;
            connection.advanced.initialSql.clear();
            db=connectDatabase(connection);
            applyQuerySchema(*db,p,after.node.schema,cancel);
        }
        if (p.driver==K::DuckDb) {
            db=connectDatabase(p);
            const auto catalog=checked(*db,"SELECT current_database()",cancel).rows.value(0).value(0).toString();
            if(catalog.isEmpty())fail("无法读取 DuckDB Catalog");
            for (auto* node : {&before.node, &after.node}) {
                if (!node->database.isEmpty() && node->database!=p.database && node->database!=catalog)
                    fail("DuckDB 表设计请在当前连接的 Catalog 中操作");
                node->database=catalog;
            }
        }
        if ((p.driver == K::Dolt || p.driver==K::Doltgres || p.driver == K::TdSql || p.driver == K::GoldenDb || p.driver == K::CustomMySql ||
             hasGaussDatabaseNode(p.driver) || p.driver==K::Snowflake || p.driver==K::DatabricksSql || p.driver==K::HsqlDb || p.driver==K::Derby || usesHiveFieldDdl(p.driver) || usesSparkObjectDialect(p.driver) || p.driver==K::Impala) && isSystemCatalogNode(p.driver,after.node))
            fail("系统表仅供查看。");
        if (p.driver == K::TimescaleDb) {
            if (isSystemCatalogNode(p.driver,after.node)) fail("系统分块和目录仅供查看。");
            auto scoped=p;
            if (!after.node.database.isEmpty()) scoped.database=after.node.database;
            scoped.advanced.initialSql.clear();
            db=connectDatabase(scoped);
            if (!before.exists && after.node.tableProperties.value("timescaleHypertableDraft").toBool())
                after.node.tableProperties["timescaleExtensionSchema"]=timescaleExtensionSchema(*db,cancel);
        }
        if (p.driver==K::KwDb) {
            if (isSystemCatalogNode(p.driver,after.node)) fail("KWDB 系统对象仅供查看。");
            auto scoped = p;
            if (!after.node.database.isEmpty()) scoped.database = after.node.database;
            if (scoped.database.isEmpty()) fail("请选择 KWDB 数据库。");
            scoped.advanced.initialSql.clear();
            db = connectDatabase(scoped);
            after.node.database = scoped.database;
            const auto mode = kwdbDatabaseMode(*db,scoped.database,cancel);
            if (before.exists && before.node.tableProperties.value("kwdbEngine")!=mode)
                fail("KWDB 数据库模式发生变化，请重新加载。");
            after.node.tableProperties["kwdbEngine"] = mode;
            if (before.exists) {
                const auto current=readKwDbTable(*db,scoped,before.node,cancel,true);
                if (current.node.key!=before.node.key || current.rawSql!=before.rawSql)
                    fail("KWDB 结构已变化，请重新加载。");
            }
        }
        auto statements=tableChangeSql(p,before,after);if(statements.isEmpty()){result.definition=after;return result;}
        if(cancel->load()) {result.cancelled=true;return result;}
        if (!db) {
            auto connection = usesInformixObjectCatalog(p.driver) ? informixObjectProfile(p,after.node) : p;
            if (p.driver==K::Dremio) connection.advanced.initialSql.clear();
            if (isTrinoFamily(p.driver) || p.driver==K::GBase8a) {
                connection.database=after.node.database;
                connection.advanced.initialSql.clear();
            }
            if (p.driver==K::Impala) {
                if (!after.node.database.isEmpty()) connection.database=after.node.database;
                connection.advanced.initialSql.clear();
            }
            if (usesSparkObjectDialect(p.driver)) {
                connection=scopeSparkCatalog(std::move(connection),after.node.database);
                connection.advanced.initialSql.clear();
            }
            if (p.driver==K::Snowflake || p.driver==K::DatabricksSql || usesHiveFieldDdl(p.driver)) {
                connection.database=usesHiveFieldDdl(p.driver) ? after.node.schema : after.node.database;
                connection.advanced.initialSql.clear();
            }
            if (p.driver == K::OceanBase || p.driver == K::PolarDbMySql || p.driver == K::PolarDbX ||
            p.driver == K::PolarDbXStandard || p.driver == K::GreatSql)
                connection.advanced.initialSql.clear();
            if (p.driver == K::Dolt || p.driver==K::Doltgres || p.driver == K::TdSql || p.driver == K::GoldenDb || p.driver == K::CustomMySql ||
                (p.driver==K::PolarDbPostgres || p.driver==K::IvorySql || p.driver==K::HighGo || usesGaussWireCatalog(p.driver) || usesPostgresCoordinator(p.driver) ||
                 hasGaussDatabaseNode(p.driver) || usesPostgresDatabaseCatalogJdbc(p.driver))) {
                connection.database=scopeDatabase(p,after.node).database;
                connection.advanced.initialSql.clear();
            }
            db = connectDatabase(connection);
            if (p.driver==K::BigQuery) db->setQuerySchema(after.node.schema,cancel);
            if (p.driver==K::Inceptor && !before.exists && after.engine=="TORC")
                checked(*db,"SET transaction.type=inceptor",cancel);
            if (p.driver == K::Dolt) prepareDoltWrite(*db,connection.database,cancel);
            if (p.driver==K::Doltgres) prepareDoltgresWrite(*db,connection.database,cancel);
            if (hasGaussDatabaseNode(p.driver) || usesPostgresDatabaseCatalogJdbc(p.driver) || p.driver==K::HighGo || usesGaussWireCatalog(p.driver) ||
                usesPostgresCoordinator(p.driver)) {
                after.node.database=requirePostgresJdbcDatabase(*db,after.node.database,cancel,p.driver);
                if (before.exists && before.node.database!=after.node.database)
                    fail("当前 JDBC 表设计需要原始数据库身份，请重新读取。");
            }
        }
        if (p.driver == K::OceanBase || p.driver == K::PolarDbMySql || p.driver == K::PolarDbXStandard || p.driver == K::GreatSql)
            checked(*db,"SET SESSION foreign_key_checks=1",cancel);
        if (p.driver == K::TiDB || p.driver == K::PolarDbMySql || p.driver == K::PolarDbX ||
            p.driver == K::PolarDbXStandard || p.driver == K::GreatSql || p.driver == K::TdSql || p.driver == K::GoldenDb || p.driver == K::CustomMySql) {
            const auto addedOrChanged = [&](TableObjectKind kind) {
                return std::any_of(after.objects.cbegin(), after.objects.cend(), [&](const auto &object) {
                    return object.kind == kind && std::find(before.objects.cbegin(), before.objects.cend(), object) ==
                        before.objects.cend();
                });
            };
            const bool foreign = addedOrChanged(TableObjectKind::ForeignKey);
            const bool check = addedOrChanged(TableObjectKind::Check);
            if ((p.driver == K::GoldenDb || p.driver == K::CustomMySql) && check &&
                !readsEnforcedMySqlChecks(*db,cancel))
                fail("当前服务器未提供可验证的 CHECK 约束目录。");
            if (p.driver == K::GoldenDb && foreign &&
                !goldenDbCatalogAvailable(*db,"SELECT constraint_name FROM information_schema.REFERENTIAL_CONSTRAINTS WHERE 1=0",cancel))
                fail("当前 GoldenDB 租户未提供外键约束目录。");
            if (p.driver == K::TdSql && check &&
                (QVersionNumber::fromString(db->serverVersion()) < QVersionNumber(8,0,16) ||
                 !readsEnforcedMySqlChecks(*db,cancel)))
                fail("需要提供 CHECK 约束目录的 TDSQL MySQL 8.0.16 或以上版本。");
            if ((p.driver == K::PolarDbMySql || p.driver == K::PolarDbX || p.driver == K::PolarDbXStandard || p.driver == K::GreatSql) && check &&
                !readsEnforcedMySqlChecks(*db,cancel))
                fail("当前 PolarDB 内核未提供会实际执行的 CHECK 约束。");
            if (p.driver == K::TiDB && (foreign || check)) {
                const auto version = compilerDistributedMySqlVersion(p.driver, DatabaseVersion::Auto,
                                                                    DatabaseVersion::Unknown, db->serverVersion());
                if (foreign && (!version || !version->couldMeet(6,6)))
                    fail("新增或修改有效外键需要 TiDB 6.6 或更高版本。");
                if (check && (!version || !version->couldMeet(7,2)))
                    fail("检查约束需要 TiDB 7.2 或更高版本。");
                if (foreign && !checked(*db,"SELECT UPPER(CAST(@@SESSION.foreign_key_checks AS CHAR)) IN ('ON','1')",cancel).rows.value(0).value(0).toBool())
                    fail("当前会话的 foreign_key_checks 已关闭，请先启用外键检查。");
                if (check && !checked(*db,"SELECT UPPER(CAST(@@GLOBAL.tidb_enable_check_constraint AS CHAR)) IN ('ON','1')",cancel).rows.value(0).value(0).toBool())
                    fail("当前集群的 tidb_enable_check_constraint 已关闭，请先启用检查约束。");
            }
        }
        if (isOceanBase(p.driver) && before.exists && primary(before) != primary(after, true)) {
            const auto version = db->serverVersion();
            const auto mysqlVersion = compilerDistributedMySqlVersion(
                p.driver, DatabaseVersion::Auto, DatabaseVersion::Unknown, version);
            if (p.driver == K::OceanBase ? !mysqlVersion || !mysqlVersion->couldMeet(4,0)
                                       : QVersionNumber::fromString(version).majorVersion() < 4)
                fail("在已有表上新增、替换或删除主键需要 OceanBase 4.0 或更高版本。");
        }
        if (p.driver==K::YugabyteDb && before.exists && !primary(before).isEmpty() &&
            !primary(after).isEmpty() && primary(before)!=primary(after,true)) {
            const auto supported=checked(*db,"SELECT current_setting('yb_enable_alter_table_rewrite',true)",cancel);
            if (supported.rows.value(0).value(0).toString()!="on")
                fail("替换现有主键需要启用 YugabyteDB 的原生表重写。可单独添加或删除显式主键。");
        }
        if (usesSchemaOnlyJdbc(p.driver) || p.driver == K::DuckDb || p.driver==K::XuguDb || p.driver==K::Derby)
            applyQuerySchema(*db, p, after.node.schema, cancel);
        if (usesInformixObjectCatalog(p.driver)) {
            if (!informixLoggedDatabase(*db,before.node.database,cancel))
                fail("Informix 结构变更需要启用日志的目标数据库。");
            checked(*db,"SET LOCK MODE TO WAIT 5",cancel);
        }
        const bool rebuild=p.driver==K::SQLite && before.exists && requiresSqliteRebuild(before,after);
        if(rebuild){checked(*db,"PRAGMA foreign_keys=OFF",cancel);checked(*db,"PRAGMA legacy_alter_table=ON",cancel);}
        if(p.driver==K::SQLite || (usesNativePostgres(p.driver) && !isDistributedPostgres(p.driver)) || p.driver==K::SQLServer ||
           p.driver==K::DuckDb || p.driver==K::OpenGauss || driverTransaction) {
            transact(TransactionAction::Begin,cancel);
            transaction=true;
            if (isInterSystems(p.driver)) {
                checked(*db,"SET OPTION LOCK_TIMEOUT = 5",cancel);
                checked(*db,"START TRANSACTION",cancel);
                if (before.exists)
                    checked(*db,"LOCK TABLE "+tableQualifiedName(p,before.node)+" IN EXCLUSIVE MODE WAIT 5",cancel);
            }
            if (p.driver==K::IvorySql)
                checked(*db,"SET LOCAL ivorysql.identifier_case_switch = normal",cancel);
        }
        if(before.exists && ((usesNativePostgres(p.driver) && !isDistributedPostgres(p.driver) && p.driver!=K::Doltgres) ||
                             usesGaussJdbc(p.driver) || usesPostgresTableDesignJdbc(p.driver))) {
            const bool gauss = usesGaussCatalog(p.driver) || usesPostgresTableDesignJdbc(p.driver);
            if (!gauss) checked(*db,"SET LOCAL lock_timeout=5000",cancel);
            checked(*db,"LOCK TABLE "+tableDdlName(p,before.node)+" IN ACCESS EXCLUSIVE MODE"+
                        (gauss ? " NOWAIT" : ""),cancel);
        }
        if (usesInformixObjectCatalog(p.driver))
            checked(*db,"LOCK TABLE "+tableQualifiedName(p,before.node)+" IN EXCLUSIVE MODE",cancel);
        if (usesVerifiedJdbcBaseTables(p.driver) && before.exists) {
            if (before.node.key.isEmpty() || isSystemCatalogNode(p.driver,before.node))
                fail("请选择身份已确认的用户表。");
            if (p.driver!=K::XuguDb)
                checked(*db,verifiedJdbcWriteLockSql(p.driver,tableQualifiedName(p,before.node),true),cancel);
        }
        if (p.driver==K::Derby && before.exists)
            checked(*db,"LOCK TABLE "+tableQualifiedName(p,before.node)+" IN EXCLUSIVE MODE",cancel);
        if (p.driver==K::Db2) {
            checked(*db,"SET CURRENT LOCK TIMEOUT 5",cancel);
            if (before.exists)
                checked(*db,"LOCK TABLE "+tableQualifiedName(p,before.node)+" IN EXCLUSIVE MODE",cancel);
        }
        if (p.driver==K::Dremio && before.exists && !dremioIcebergTable(*db,before.node,cancel))
            fail("表结构编辑需要 Iceberg 表。");
        if (before.exists) {
            if (!before.detailsLoaded) fail("请重新读取完整表结构后再保存。");
            const auto current=readTableDefinition(*db,p,before.node,cancel);
            if (p.driver==K::OceanBase && current.node.tableProperties.contains("oceanbaseContainerView"))
                fail("此表是物化视图的内部容器。请在对应的普通基表上修改字段或约束。");
            if (isInterSystems(p.driver) && (current.node.key!=before.node.key ||
                !current.node.tableProperties.value("interSystemsDdlAllowed").toBool()))
                fail("InterSystems 表身份或 DDL 权限已变化，请重新读取。");
            if (p.driver==K::Ignite3 &&
                current.node.tableProperties.value("ignite3IndexIds")!=before.node.tableProperties.value("ignite3IndexIds"))
                fail("Ignite 3 索引身份已变化，请重新读取。");
            if ((isTrinoFamily(p.driver) || p.driver==K::Dremio) && current.rawSql!=before.rawSql)
                fail("原生表定义已变化，请重新读取。");
            if ((usesVerifiedJdbcBaseTables(p.driver) || p.driver==K::Derby) && current.node.key!=before.node.key)
                fail("表身份已变化，请重新读取。");
            if (usesInformixObjectCatalog(p.driver) && current.node.key!=before.node.key)
                fail("Informix 表身份或版本已变化，请重新读取。");
            if (((p.driver==K::ClickHouse || p.driver==K::Databend || p.driver==K::Teradata || p.driver==K::GBase8a) && current.node.key!=before.node.key) ||
                (p.driver==K::Phoenix && current.node.tableProperties.value("phoenixSequence")!=before.node.tableProperties.value("phoenixSequence")) ||
                !sameTableStructure(current,before)) fail("表结构已被其他操作修改，请重新读取后再保存。"); if (before.node.object!=after.node.object) verifyTableDesignRenameTargetAvailable(*db,p,before.node,after.node,cancel); }
        if (p.driver==K::GBase8a) {
            const auto selected=checked(*db,"SELECT DATABASE()",cancel);
            if (selected.rows.value(0).value(0).toString()!=after.node.database)
                fail("GBase 8a 会话未打开目标数据库。");
            setGbaseBackslashEscaping(*db,cancel);
            const auto target="ALTER TABLE "+tableQualifiedName(p,before.exists ? before.node : after.node);
            const auto drop=target+" DROP PRIMARY KEY";
            const auto add=target+" ADD PRIMARY KEY ";
            const bool adding=std::any_of(statements.cbegin(),statements.cend(),[&](const auto& ddl){return ddl.startsWith(add);});
            if (adding) {
                const auto setting=checked(*db,"SHOW VARIABLES LIKE 'gbase_primary_key_enable'",cancel);
                const auto& value=setting.rows.value(0);
                if (setting.rows.size()!=1 || value.value(0).toString().compare("gbase_primary_key_enable",Qt::CaseInsensitive)!=0 ||
                    !QStringList{"1","ON","TRUE"}.contains(value.value(1).toString().toUpper()))
                    fail("新增 GBase 8a 主键需要服务器启用 gbase_primary_key_enable。");
                if (statements.contains(drop) && before.node.tableProperties.value("gbaseEnforcedPrimaryKey").toBool()) {
                    if (statements.size()!=2 || statements.front()!=drop)
                        fail("请单独保存 GBase 8a 主键替换，以便失败时恢复原主键。");
                    QStringList fields;
                    for (const auto i:primaryKeyColumns(before)) fields<<before.columns[i].name;
                    gbaseRecoverKey=add+"("+formatIdentifierList(fields,p.driver)+")";
                }
            }
        }
        if (isMySqlFamily(p.driver))
            validateMySqlForeignKeys(*db, p, before, after, cancel);
        QString mysqlMode;
        if(mysql(p.driver)){auto mode=checked(*db,"SELECT @@SESSION.sql_mode",cancel);mysqlMode=mode.rows.isEmpty()?QString{}:mode.rows[0][0].toString();}
        for(auto sql:statements) {if(cancel->load())fail("保存已停止");
            if(mysql(p.driver)){auto mode=mysqlMode;bool originalTrigger=false;for(const auto& object:after.objects)if(object.kind==TableObjectKind::Trigger && object.sql==sql && !object.sqlMode.isEmpty()){mode=object.sqlMode;originalTrigger=true;break;}if(!originalTrigger && !mode.split(',').contains("NO_BACKSLASH_ESCAPES"))mode+=(mode.isEmpty()?QString{}:",")+"NO_BACKSLASH_ESCAPES";checked(*db,"SET SESSION sql_mode="+literal(mode,p.driver),cancel);}
            const auto asyncColumn=isOlapColumnChange(p,after.node,sql);
            QString priorJob,priorDefinition;
            if (asyncColumn) {
                priorJob=latestOlapColumnJob(*db,p,after.node,cancel);
                priorDefinition=checked(*db,"SHOW CREATE TABLE "+olapName(p,after.node),cancel).rows.value(0).value(1).toString();
                if (priorDefinition.isEmpty()) fail("未能确认当前表定义。");
            }
            executeTableDdl(*db,p,after.node,sql,cancel);
            ++result.appliedStatements;
            if (isInterSystems(p.driver)) {
                const auto level=checked(*db,"SELECT $TLEVEL",cancel).rows.value(0).value(0).toInt();
                if (level<1) {
                    transaction=false;
                    fail("服务器结束了结构变更事务，请重新读取以确认已保存的操作。");
                }
            }
            if (p.driver==K::Ignite3 && statements.size()==2 && result.appliedStatements==1) {
                const auto replacement=std::find_if(after.objects.cbegin(),after.objects.cend(),[](const auto& index) {
                    return !index.originalName.isEmpty() && index.originalName!=index.name;
                });
                if (replacement==after.objects.cend()) fail("缺少 Ignite 3 索引替换身份。");
                const auto current=readIgnite3Table(*db,after.node,cancel,true);
                const auto indexes=current.node.tableProperties.value("ignite3IndexIds").toMap();
                const auto original=before.node.tableProperties.value("ignite3IndexIds").toMap();
                const auto available=std::any_of(current.objects.cbegin(),current.objects.cend(),[&](const auto& index) {
                    return index.name==replacement->name && index.enabled;
                });
                if (!available || !original.contains(replacement->originalName) ||
                    original.value(replacement->originalName)!=indexes.value(replacement->originalName))
                    fail("替代索引尚未验证或原索引身份已变化，已保留原索引。");
            }
            if (p.driver==K::Ignite2 && statements.size()==2 && result.appliedStatements==1) {
                const auto replacement=std::find_if(after.objects.cbegin(),after.objects.cend(),[](const auto& index) {
                    return !index.originalName.isEmpty() && index.name!=index.originalName;
                });
                if (replacement==after.objects.cend()) fail("缺少 Ignite 2 替代索引。");
                const auto original=std::find_if(before.objects.cbegin(),before.objects.cend(),[&](const auto& index) {
                    return index.name==replacement->originalName;
                });
                const auto current=readIgnite2Table(*db,after.node,cancel,true);
                const auto available=std::any_of(current.objects.cbegin(),current.objects.cend(),[&](const auto& index) {
                    return index.name==replacement->name && index.protectedReason.isEmpty();
                });
                if (!available || original==before.objects.cend() ||
                    std::find(current.objects.cbegin(),current.objects.cend(),*original)==current.objects.cend())
                    fail("Ignite 2 新索引无法确认或原索引定义已变化，已保留原索引。");
            }
            if (!gbaseRecoverKey.isEmpty() && sql.endsWith(" DROP PRIMARY KEY")) gbaseKeyDropped=true;
            if (asyncColumn) waitForOlapColumnChange(*db,p,after.node,priorJob,priorDefinition,cancel);
        }
        if ((p.driver==K::PolarDbPostgres || p.driver==K::IvorySql || p.driver==K::HighGo || usesGaussWireCatalog(p.driver) || usesPostgresCoordinator(p.driver) ||
                 hasGaussDatabaseNode(p.driver) || usesPostgresDatabaseCatalogJdbc(p.driver)) &&
            after.tablespace!=before.tablespace && !after.tablespace.isEmpty()) {
            const PostgresCatalogNames names(p.driver);
            const auto target = p.driver==K::HighGo
                ? "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE n.nspname=" +
                    literal(after.node.schema,p.driver) + " AND c.relname=" + literal(after.node.object,p.driver)
                : "WHERE c.oid="+literal(p.driver==K::IvorySql ? ivorySqlCatalogRelationName(after.node) :
                    tableQualifiedName(p,after.node),p.driver)+"::regclass";
            const auto placement=checked(*db,"SELECT s.spcname FROM "+names.object("class")+" c "
                "JOIN "+names.object("database")+" d ON d.datname=current_database() "
                "JOIN "+names.object("tablespace")+" s ON s.oid=COALESCE(NULLIF(c.reltablespace,0),d.dattablespace) "
                +target,cancel);
            if (placement.rows.value(0).value(0).toString()!=after.tablespace)
                fail("服务器未采用指定表空间。已取消本次保存，请确认部署支持自定义表空间。");
        }
        if(mysql(p.driver))checked(*db,"SET SESSION sql_mode="+literal(mysqlMode,p.driver),cancel);
        if(rebuild && !checked(*db,"PRAGMA foreign_key_check",cancel).rows.isEmpty())fail("修改后存在外键不一致，已取消保存");
        if(transaction) {commitAttempted=true;transact(TransactionAction::Commit,cancel);transaction=false;}
        result.definition=after;result.definition.exists=true;
        // Acknowledged DDL and the refreshed catalog have separate outcomes.
        try {
            auto refreshed=readTableDefinition(*db,p,after.node,cancel);
            if (p.driver==K::Dremio && before.exists && primary(before)!=primary(after)) {
                if (!refreshed.node.tableProperties.value("dremioPrimaryKnown").toBool() ||
                    primary(refreshed)!=primary(after))
                    fail("Dremio 已接受主键变更，但目录尚未确认结果，请重新读取。");
            }
            result.definition=std::move(refreshed);
        } catch(const std::exception& e) {
            result.refreshError=QString::fromUtf8(e.what());
            result.definition.detailsLoaded=false;
            for(auto& c:result.definition.columns)c.originalName=c.name;
            for(auto& o:result.definition.objects)o.originalName=o.name;
        }
    } catch(const std::exception& e) {
        result.error=QString::fromUtf8(e.what());result.cancelled=cancel->load();
        if(transaction && db) {try {transact(TransactionAction::Rollback,cancellation());result.rolledBack=true;}catch(...) {db.reset();if(!commitAttempted)result.rolledBack=true;} }
        if (db && gbaseKeyDropped && result.appliedStatements==1) {
            try {
                const auto token=cancellation();
                const auto identity=gbaseWritableTableId(*db,before.node,token,false);
                if (identity.isEmpty() || (!before.node.key.isEmpty() && identity!=before.node.key))
                    fail("目标表身份已变化。");
                const auto fresh=readTableDefinition(*db,p,before.node,token);
                if (!primaryKeyColumns(fresh).isEmpty()) fail("表已存在新的主键。");
                checked(*db,gbaseRecoverKey,token);
                result.appliedStatements=0;
                result.error+="\n已恢复原全局 HASH 主键。";
            } catch (const std::exception& restore) {
                result.error+=quesail::trText(QStringLiteral("\n原主键恢复失败：%1")).arg(QString::fromUtf8(restore.what()));
            }
        }
        result.partial=result.appliedStatements>0 && !result.rolledBack;
        if (result.partial && !before.exists) {
            result.definition.node=after.node;
            result.definition.exists=true;
            result.definition.detailsLoaded=false;
        }
    }
    return result;
}

QString applyDamengVarcharUnitPreference(const QString &columnType, const QString &preferredUnit) {
    const QString pref = preferredUnit.trimmed().toUpper();
    if (pref != QLatin1String("CHAR") && pref != QLatin1String("BYTE"))
        return columnType;
    static const QRegularExpression bareCharType(
        QStringLiteral(R"(^\s*(VARCHAR2?|CHAR)\s*\(\s*(\d+)\s*\)\s*$)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto m = bareCharType.match(columnType);
    if (!m.hasMatch())
        return columnType;
    return QStringLiteral("%1(%2 %3)").arg(m.captured(1).toUpper(), m.captured(2), pref);
}

QString normalizeDamengCharacterType(const QString &rawType, const QString &charUsed,
                                     int charLength, int byteLength,
                                     const QString &preferredUnit) {
    static const QRegularExpression damengCharRe(
        QStringLiteral(R"(^\s*(VARCHAR2?|CHAR)\s*(?:\(\s*(\d+)\s*(CHAR|BYTE)?\s*\))?\s*$)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto m = damengCharRe.match(rawType);
    if (!m.hasMatch())
        return rawType;
    const QString base = m.captured(1).toUpper();
    const QString existingLen = m.captured(2);
    const QString existingUnit = m.captured(3).toUpper();
    const QString cu = charUsed.trimmed().toUpper();
    const QString pref = preferredUnit.trimmed().toUpper();
    if (cu == QLatin1String("C") && charLength > 0)
        return QStringLiteral("%1(%2 CHAR)").arg(base).arg(charLength);
    if (cu == QLatin1String("B") && byteLength > 0) {
        if (pref == QLatin1String("CHAR") && charLength > 0)
            return QStringLiteral("%1(%2 CHAR)").arg(base).arg(charLength);
        return QStringLiteral("%1(%2 BYTE)").arg(base).arg(byteLength);
    }
    if (!existingLen.isEmpty() && !existingUnit.isEmpty())
        return QStringLiteral("%1(%2 %3)").arg(base, existingLen, existingUnit);
    return applyDamengVarcharUnitPreference(rawType, pref);
}

bool isValidOracleRowId(const QString &rowId) {
    if (rowId.isEmpty() || rowId.size() > 64)
        return false;
    static const QRegularExpression pattern(QStringLiteral("^[A-Za-z0-9+/=]+$"));
    return pattern.match(rowId).hasMatch();
}

QString normalizeMariaDbColumnDefault(const QString& rawDefault, bool noBackslashEscapes,
                                      QString& protectedReason) {
    QString text = rawDefault;
    if (text.trimmed().compare(QLatin1String("NULL"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("NULL");
    if (text.size() < 2 || !text.startsWith('\'') || !text.endsWith('\'')) {
        if (text.contains('\\'))
            protectedReason = "默认表达式含复杂转义，请使用完整 SQL 修改该字段。";
        return text;
    }
    QString value;
    bool valid = true;
    for (int i = 1; i < text.size() - 1; ++i) {
        auto c = text[i];
        if (c == '\'') {
            if (i + 1 < text.size() - 1 && text[i + 1] == '\'') {
                value += '\'';
                ++i;
            } else {
                valid = false;
                break;
            }
        } else if (c == '\\' && !noBackslashEscapes) {
            if (i + 1 < text.size() - 1 && (text[i + 1] == '\'' || text[i + 1] == '\\'))
                value += text[++i];
            else {
                valid = false;
                break;
            }
        } else {
            value += c;
        }
    }
    if (!valid || value.contains('\\')) {
        protectedReason = "默认值含复杂转义，请使用完整 SQL 修改该字段。";
        return text;
    }
    value.replace("'", "''");
    return "'" + value + "'";
}

void normalizeTableCharsetCollation(TableDefinition& definition, const QString& previousCharset) {
    const QString nextCharset = definition.charset.trimmed();
    const QString prevCharset = previousCharset.trimmed();
    const QString coll = definition.collation.trimmed();
    if (!nextCharset.isEmpty() && nextCharset.compare(prevCharset, Qt::CaseInsensitive) != 0 && !coll.isEmpty()) {
        if (!coll.startsWith(nextCharset + QLatin1Char('_'), Qt::CaseInsensitive))
            definition.collation.clear();
    }
    definition.charset = nextCharset;
}

QVector<CheckConstraintSummary> extractCheckConstraintSummaries(
    const ConnectionProfile &profile, const TableDefinition &table) {
    QVector<CheckConstraintSummary> out;
    const QString target = tableQualifiedName(profile, table.node);
    for (const auto &obj : table.objects) {
        if (obj.kind != TableObjectKind::Check)
            continue;
        const QString expr = obj.expression.trimmed();
        if (expr.isEmpty())
            continue;
        CheckConstraintSummary item;
        item.name = obj.name.trimmed();
        item.expression = expr;
        item.enabled = obj.enabled;
        if (!item.name.isEmpty()) {
            item.alterAddSql = QStringLiteral("ALTER TABLE %1 ADD CONSTRAINT %2 CHECK (%3)")
                                   .arg(target, quoteIdentifier(item.name, profile.driver), expr);
        } else {
            item.alterAddSql = QStringLiteral("ALTER TABLE %1 ADD CHECK (%2)").arg(target, expr);
        }
        if (!item.enabled && isMySqlFamily(profile.driver))
            item.alterAddSql += QStringLiteral(" NOT ENFORCED");
        out.append(std::move(item));
    }
    return out;
}

QString oracleCommentDdl(const ConnectionProfile &profile, const CatalogNode &tableNode,
                         const QString &columnName, const QString &comment) {
    const QString target = tableQualifiedName(profile, tableNode);
    QString escaped = comment;
    escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
    const QString col = columnName.trimmed();
    if (col.isEmpty())
        return QStringLiteral("COMMENT ON TABLE %1 IS '%2'").arg(target, escaped);
    return QStringLiteral("COMMENT ON COLUMN %1.%2 IS '%3'")
        .arg(target, quoteIdentifier(col, profile.driver), escaped);
}

QString formatOracleCharacterType(const QString &baseType, int length, const QString &charUsed) {
    const QString base = baseType.trimmed().toUpper();
    if (base.isEmpty() || length <= 0)
        return base;
    if (base == QLatin1String("NVARCHAR2") || base == QLatin1String("NCHAR"))
        return QStringLiteral("%1(%2)").arg(base).arg(length);
    if (base == QLatin1String("VARCHAR2") || base == QLatin1String("CHAR") ||
        base == QLatin1String("VARCHAR")) {
        const QString u = charUsed.trimmed().toUpper();
        QString unit;
        if (u == QLatin1String("C") || u == QLatin1String("CHAR"))
            unit = QStringLiteral("CHAR");
        else if (u == QLatin1String("B") || u == QLatin1String("BYTE"))
            unit = QStringLiteral("BYTE");
        if (!unit.isEmpty())
            return QStringLiteral("%1(%2 %3)").arg(base).arg(length).arg(unit);
    }
    return QStringLiteral("%1(%2)").arg(base).arg(length);
}

bool reorderTableColumns(TableDefinition &table, int fromIndex, int toIndex) {
    const int n = table.columns.size();
    if (fromIndex < 0 || fromIndex >= n || toIndex < 0 || toIndex >= n || fromIndex == toIndex)
        return false;
    table.columns.move(fromIndex, toIndex);
    return true;
}

ColumnReorderPlan buildColumnReorderSql(const ConnectionProfile &profile,
                                        const TableDefinition &table,
                                        int fromIndex, int toIndex) {
    ColumnReorderPlan plan;
    const int n = table.columns.size();
    if (fromIndex < 0 || fromIndex >= n || toIndex < 0 || toIndex >= n || fromIndex == toIndex) {
        plan.notice = QStringLiteral("无效的列移动范围");
        return plan;
    }
    if (!isMySqlFamily(profile.driver)) {
        plan.supportedInPlace = false;
        plan.requiresTableRebuild = true;
        plan.notice = QStringLiteral("当前数据库不支持原地调整列顺序，需要重建表以变更列位置");
        return plan;
    }

    QVector<TableColumn> cols = table.columns;
    cols.move(fromIndex, toIndex);
    const TableColumn &moved = cols.at(toIndex);
    QStringList defParts;
    defParts << quoteIdentifier(moved.name, profile.driver)
             << moved.type.trimmed()
             << (moved.nullable ? QStringLiteral("NULL") : QStringLiteral("NOT NULL"));
    if (!moved.defaultExpression.trimmed().isEmpty())
        defParts << QStringLiteral("DEFAULT ") + moved.defaultExpression.trimmed();
    if (!moved.comment.trimmed().isEmpty()) {
        QString c = moved.comment.trimmed();
        c.replace(QLatin1Char('\''), QStringLiteral("''"));
        defParts << QStringLiteral("COMMENT '") + c + QLatin1Char('\'');
    }
    const QString posClause = toIndex == 0
        ? QStringLiteral("FIRST")
        : QStringLiteral("AFTER ") + quoteIdentifier(cols.at(toIndex - 1).name, profile.driver);
    plan.supportedInPlace = true;
    plan.requiresTableRebuild = false;
    plan.sql = QStringLiteral("ALTER TABLE %1 MODIFY COLUMN %2 %3")
                   .arg(tableQualifiedName(profile, table.node), defParts.join(QLatin1Char(' ')), posClause);
    return plan;
}

TableDefinition relaxTextNotNullForOracle(const TableDefinition &source, QStringList *relaxedColumns) {
    if (relaxedColumns)
        relaxedColumns->clear();
    static const QSet<QString> kStringBaseTypes{
        QStringLiteral("VARCHAR"), QStringLiteral("NVARCHAR"),
        QStringLiteral("VARCHAR2"), QStringLiteral("NVARCHAR2"),
        QStringLiteral("CHAR"), QStringLiteral("NCHAR"),
        QStringLiteral("TEXT"), QStringLiteral("TINYTEXT"),
        QStringLiteral("MEDIUMTEXT"), QStringLiteral("LONGTEXT"),
        QStringLiteral("CLOB"), QStringLiteral("NCLOB"),
        QStringLiteral("STRING"), QStringLiteral("CHARACTER VARYING"),
        QStringLiteral("CHARACTER")
    };
    TableDefinition out = source;
    for (TableColumn &col : out.columns) {
        if (col.nullable || col.primaryKey > 0)
            continue;
        const QString base = col.type.trimmed().section(QLatin1Char('('), 0, 0).trimmed().toUpper();
        if (kStringBaseTypes.contains(base)) {
            col.nullable = true;
            if (relaxedColumns)
                relaxedColumns->append(col.name);
        }
    }
    return out;
}

QString formatGeneratedColumnClause(DatabaseKind kind, const QString &expression,
                                    GeneratedColumnStorage storage) {
    const QString expr = expression.trimmed();
    if (expr.isEmpty())
        return {};
    if (kind == DatabaseKind::SQLServer) {
        return storage == GeneratedColumnStorage::Stored
            ? QStringLiteral("AS (%1) PERSISTED").arg(expr)
            : QStringLiteral("AS (%1)").arg(expr);
    }
    if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::OpenGauss ||
        kind == DatabaseKind::GaussDb || kind == DatabaseKind::Kingbase ||
        kind == DatabaseKind::DuckDb) {
        return QStringLiteral("GENERATED ALWAYS AS (%1) STORED").arg(expr);
    }
    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng || kind == DatabaseKind::YashanDb)
        return QStringLiteral("GENERATED ALWAYS AS (%1) VIRTUAL").arg(expr);
    return QStringLiteral("GENERATED ALWAYS AS (%1) %2")
        .arg(expr, storage == GeneratedColumnStorage::Stored ? QStringLiteral("STORED") : QStringLiteral("VIRTUAL"));
}

QString autoIncrementValueQuerySql(DatabaseKind kind, const CatalogNode &table) {
    const QString tbl = table.object.trimmed();
    if (tbl.isEmpty())
        return {};
    const auto escapeLit = [](const QString &s) {
        return QString(s).replace(QLatin1Char('\''), QStringLiteral("''"));
    };
    if (isMySqlFamily(kind)) {
        const QString schemaName =
            !table.schema.trimmed().isEmpty() ? table.schema.trimmed() : table.database.trimmed();
        const QString schemaExpr = schemaName.isEmpty()
            ? QStringLiteral("DATABASE()")
            : (QLatin1Char('\'') + escapeLit(schemaName) + QLatin1Char('\''));
        return QStringLiteral(
                   "SELECT AUTO_INCREMENT FROM information_schema.TABLES WHERE TABLE_SCHEMA = %1 AND TABLE_NAME = '%2'")
            .arg(schemaExpr, escapeLit(tbl));
    }
    if (kind == DatabaseKind::SQLite) {
        return QStringLiteral("SELECT seq FROM sqlite_sequence WHERE name = '%1'").arg(escapeLit(tbl));
    }
    if (kind == DatabaseKind::SQLServer) {
        const QString qualified = table.schema.trimmed().isEmpty()
            ? tbl
            : (table.schema.trimmed() + QLatin1Char('.') + tbl);
        return QStringLiteral("SELECT IDENT_CURRENT('%1')").arg(escapeLit(qualified));
    }
    if (usesPostgresCompatibleSql(kind)) {
        const QString schemaName =
            table.schema.trimmed().isEmpty() ? QStringLiteral("public") : table.schema.trimmed();
        return QStringLiteral(
                   "SELECT column_name, pg_get_serial_sequence('%1.%2', column_name) AS sequence_name "
                   "FROM information_schema.columns "
                   "WHERE table_schema = '%1' AND table_name = '%2' "
                   "AND (column_default LIKE 'nextval(%' OR is_identity = 'YES')")
            .arg(escapeLit(schemaName), escapeLit(tbl));
    }
    return {};
}

QString adaptNationalVarcharType(DatabaseKind, DatabaseKind targetKind, const QString &columnType) {
    const QString trimmed = columnType.trimmed();
    static const QRegularExpression nationalRe(
        QStringLiteral("^\\s*(NVARCHAR2|NVARCHAR|NCHAR)\\s*(?:\\(\\s*(\\d+|MAX)\\s*(?:CHAR|BYTE)?\\s*\\))?\\s*$"),
        QRegularExpression::CaseInsensitiveOption);
    const auto match = nationalRe.match(trimmed);
    if (!match.hasMatch())
        return trimmed;

    const QString base = match.captured(1).toUpper();
    const QString lenCap = match.captured(2).toUpper();
    const bool isFixed = (base == QLatin1String("NCHAR"));
    const bool isMax = (lenCap == QLatin1String("MAX"));
    bool ok = false;
    int len = lenCap.isEmpty() ? (isFixed ? 1 : 255) : (isMax ? 0 : lenCap.toInt(&ok));
    if (!isMax && !lenCap.isEmpty() && (!ok || len < 1))
        len = 255;

    if (usesOracleSql(targetKind)) {
        if (isMax || len > 2000)
            return QStringLiteral("NCLOB");
        if (isFixed)
            return len > 1000 ? QStringLiteral("NCLOB") : QStringLiteral("NCHAR(%1)").arg(len);
        return QStringLiteral("NVARCHAR2(%1)").arg(len);
    }
    if (targetKind == DatabaseKind::SQLServer) {
        if (isMax || len > 4000)
            return QStringLiteral("NVARCHAR(MAX)");
        return isFixed ? QStringLiteral("NCHAR(%1)").arg(len) : QStringLiteral("NVARCHAR(%1)").arg(len);
    }
    if (usesPostgresCompatibleSql(targetKind)) {
        if (isMax)
            return QStringLiteral("TEXT");
        return isFixed ? QStringLiteral("CHAR(%1)").arg(len) : QStringLiteral("VARCHAR(%1)").arg(len);
    }
    if (isMySqlFamily(targetKind)) {
        if (isMax || len > 16383)
            return QStringLiteral("LONGTEXT");
        return isFixed ? QStringLiteral("CHAR(%1)").arg(len) : QStringLiteral("VARCHAR(%1)").arg(len);
    }
    if (isMax)
        return QStringLiteral("TEXT");
    return QStringLiteral("VARCHAR(%1)").arg(len);
}

QString sqliteSafeRebuildTempTableName(const QString &baseTable, const QStringList &existingTables) {
    QString cleanBase = baseTable.trimmed();
    cleanBase.remove(QLatin1Char('"'));
    if (cleanBase.isEmpty())
        cleanBase = QStringLiteral("table");

    QSet<QString> used;
    used.reserve(existingTables.size());
    for (const QString &name : existingTables)
        used.insert(name.trimmed().toCaseFolded());

    for (int idx = 1; idx < 10000; ++idx) {
        const QString candidate = QStringLiteral("__quesail_rebuild_%1_%2").arg(cleanBase).arg(idx);
        if (!used.contains(candidate.toCaseFolded()))
            return candidate;
    }
    return QStringLiteral("__quesail_rebuild_%1_fallback").arg(cleanBase);
}

QString sqliteRebuildCleanupSql(const QString &tempTableName) {
    const QString trimmed = tempTableName.trimmed();
    if (trimmed.isEmpty())
        return {};
    const QString escaped = QString(trimmed).replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QStringLiteral("DROP TABLE IF EXISTS \"%1\";").arg(escaped);
}

QString formatIdentifierWithQuotingPolicy(DatabaseKind kind, const QString &identifier, bool quoteIdentifiers) {
    const QString trimmed = identifier.trimmed();
    if (trimmed.isEmpty())
        return {};
    if (quoteIdentifiers)
        return quoteIdentifier(trimmed, kind);

    // Fold plain new names only. Mixed-case catalog names must keep their
    // spelling and reserved words must still be delimited in minimal mode.
    const bool foldsUpper = kind == DatabaseKind::Dameng || usesOracleSql(kind) || kind == DatabaseKind::YashanDb;
    static const QRegularExpression plainLower(QStringLiteral("\\A[a-z][a-z0-9_]*\\z"));
    const auto name = foldsUpper && plainLower.match(trimmed).hasMatch() ? trimmed.toUpper() : trimmed;
    return quoteIdentifier(name, kind, IdentifierQuoting::Minimal);
}

QString formatDdlObjectName(DatabaseKind kind, const CatalogNode &node, DdlQualificationMode mode) {
    const QString obj = node.object.trimmed();
    if (obj.isEmpty())
        return {};
    const QString quotedObj = quoteIdentifier(obj, kind);
    if (mode == DdlQualificationMode::Unqualified)
        return quotedObj;

    const QString sch = node.schema.trimmed();
    const QString db = node.database.trimmed();
    if (mode == DdlQualificationMode::SchemaOnly) {
        if (!sch.isEmpty())
            return quoteIdentifier(sch, kind) + QLatin1Char('.') + quotedObj;
        return quotedObj;
    }

    QStringList parts;
    if (!db.isEmpty())
        parts << quoteIdentifier(db, kind);
    if (!sch.isEmpty() && (!isMySqlFamily(kind) || sch.compare(db, Qt::CaseInsensitive) != 0))
        parts << quoteIdentifier(sch, kind);
    parts << quotedObj;
    return parts.join(QLatin1Char('.'));
}

QString formatIndexKeyItem(DatabaseKind kind, const QString &rawKeyExpr) {
    QString s = rawKeyExpr.trimmed();
    if (s.isEmpty())
        return {};

    QString orderSuffix;
    static const QRegularExpression orderRe(QStringLiteral("\\A([\\s\\S]+?)\\s+(ASC|DESC)\\z"),
                                            QRegularExpression::CaseInsensitiveOption);
    if (const auto m = orderRe.match(s); m.hasMatch()) {
        s = m.captured(1).trimmed();
        orderSuffix = QLatin1Char(' ') + m.captured(2).toUpper();
    }

    if (isFunctionalIndexExpression(s)) {
        if ((isMySqlFamily(kind) || kind == DatabaseKind::SQLite) &&
            !(s.startsWith(QLatin1Char('(')) && s.endsWith(QLatin1Char(')')))) {
            return QStringLiteral("(%1)").arg(s) + orderSuffix;
        }
        return s + orderSuffix;
    }
    return quoteIdentifier(s, kind) + orderSuffix;
}

bool isFunctionalIndexExpression(const QString &rawKeyExpr) {
    const QString s = rawKeyExpr.trimmed();
    if (s.isEmpty())
        return false;
    static const QRegularExpression caseKwRe(QStringLiteral("\\bCASE\\b"),
                                             QRegularExpression::CaseInsensitiveOption);
    return s.contains(QLatin1Char('(')) || s.contains(QLatin1Char(')')) ||
           s.contains(QLatin1Char('+')) || s.contains(QLatin1Char('-')) ||
           s.contains(QLatin1Char('*')) || s.contains(QLatin1Char('/')) ||
           s.contains(QStringLiteral("||")) || s.contains(QStringLiteral("::")) ||
           caseKwRe.match(s).hasMatch();
}

QString buildToggleConstraintSql(DatabaseKind kind,
                                 const CatalogNode &table,
                                 const QString &constraintName,
                                 TableObjectKind constraintKind,
                                 bool enable) {
    const QString tbl = formatDdlObjectName(kind, table, DdlQualificationMode::SchemaOnly);
    const QString con = constraintName.trimmed();
    if (tbl.isEmpty() || con.isEmpty())
        return {};
    if (constraintKind != TableObjectKind::Check && constraintKind != TableObjectKind::ForeignKey)
        return {};
    const QString qCon = quoteIdentifier(con, kind);

    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng) {
        return QStringLiteral("ALTER TABLE %1 %2 CONSTRAINT %3;")
            .arg(tbl, enable ? QStringLiteral("ENABLE") : QStringLiteral("DISABLE"), qCon);
    }
    if (kind == DatabaseKind::SQLServer) {
        return QStringLiteral("ALTER TABLE %1 %2 CONSTRAINT %3;")
            .arg(tbl, enable ? QStringLiteral("WITH CHECK CHECK") : QStringLiteral("NOCHECK"), qCon);
    }
    if (isMySqlFamily(kind)) {
        if (constraintKind != TableObjectKind::Check)
            return {};
        return QStringLiteral("ALTER TABLE %1 ALTER CHECK %2 %3;")
            .arg(tbl, qCon, enable ? QStringLiteral("ENFORCED") : QStringLiteral("NOT ENFORCED"));
    }
    if (usesPostgresCompatibleSql(kind)) {
        if (!enable)
            return {};
        return QStringLiteral("ALTER TABLE %1 VALIDATE CONSTRAINT %2;").arg(tbl, qCon);
    }
    return {};
}

QStringList parseEnumOrSetColumnValues(const QString &columnType) {
    const QString trimmed = columnType.trimmed();
    static const QRegularExpression enumRe(
        QStringLiteral("\\A(?:ENUM|SET)\\s*\\(([\\s\\S]*)\\)\\s*\\z"),
        QRegularExpression::CaseInsensitiveOption);
    const auto m = enumRe.match(trimmed);
    if (!m.hasMatch())
        return {};

    const QString inner = m.captured(1);
    QStringList values;
    const int n = inner.size();
    bool inQuote = false;
    QString current;
    for (int i = 0; i < n; ++i) {
        const QChar ch = inner.at(i);
        const QChar next = (i + 1 < n) ? inner.at(i + 1) : QChar();
        if (!inQuote) {
            if (ch == QLatin1Char('\'')) {
                inQuote = true;
                current.clear();
            }
            continue;
        }
        if (ch == QLatin1Char('\\') && i + 1 < n) {
            current.append(next);
            ++i;
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            if (next == QLatin1Char('\'')) {
                current.append(QLatin1Char('\''));
                ++i;
            } else {
                values.append(current);
                inQuote = false;
            }
            continue;
        }
        current.append(ch);
    }
    return values;
}

QString formatBoundedEnumTypePreview(const QString &columnType,
                                     int maxPreviewValues,
                                     int maxChars) {
    const QString trimmed = columnType.trimmed();
    const QStringList vals = parseEnumOrSetColumnValues(trimmed);
    if (vals.isEmpty())
        return trimmed;

    const int valCap = qBound(1, maxPreviewValues, 64);
    const int charCap = qBound(24, maxChars, 512);
    if (vals.size() <= valCap && trimmed.size() <= charCap)
        return trimmed;

    const bool isSet = trimmed.startsWith(QLatin1String("SET"), Qt::CaseInsensitive);
    const QString prefix = isSet ? QStringLiteral("SET(") : QStringLiteral("ENUM(");
    QStringList shown;
    shown.reserve(valCap);
    for (int i = 0; i < qMin(vals.size(), valCap); ++i) {
        QString escaped = vals.at(i);
        escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
        shown.append(QLatin1Char('\'') + escaped + QLatin1Char('\''));
    }
    const int remaining = vals.size() - shown.size();
    QString out = prefix + shown.join(QStringLiteral(", "));
    if (remaining > 0)
        out += QStringLiteral(", ... +%1 more").arg(remaining);
    out += QLatin1Char(')');
    if (out.size() > charCap)
        out = out.left(charCap - 4) + QStringLiteral("...)");
    return out;
}

bool moveTableColumnByOffset(QVector<TableColumn> &columns, int fromIndex, int delta) {
    if (fromIndex < 0 || fromIndex >= columns.size() || delta == 0)
        return false;
    const int targetIndex = qBound(0, fromIndex + delta, columns.size() - 1);
    if (targetIndex == fromIndex)
        return false;
    const TableColumn col = columns.takeAt(fromIndex);
    columns.insert(targetIndex, col);
    return true;
}

bool isMysqlIndexUniqueFromNonUniqueFlag(const QVariant &nonUniqueColumnValue) {
    if (!nonUniqueColumnValue.isValid() || nonUniqueColumnValue.isNull())
        return false;
    const int typeId = nonUniqueColumnValue.userType();
    if (typeId == QMetaType::Bool)
        return !nonUniqueColumnValue.toBool();
    if (typeId == QMetaType::Int || typeId == QMetaType::LongLong ||
        typeId == QMetaType::UInt || typeId == QMetaType::ULongLong) {
        return nonUniqueColumnValue.toLongLong() == 0;
    }
    const QString s = nonUniqueColumnValue.toString().trimmed().toLower();
    if (s == QLatin1String("0") || s == QLatin1String("false") || s == QLatin1String("no"))
        return true;
    if (s == QLatin1String("1") || s == QLatin1String("true") || s == QLatin1String("yes"))
        return false;
    bool ok = false;
    const qint64 num = s.toLongLong(&ok);
    return ok && num == 0;
}

QString buildCreateIndexDdl(DatabaseKind kind,
                            const CatalogNode &table,
                            const QString &indexName,
                            const QStringList &keyItems,
                            bool unique,
                            DdlQualificationMode mode) {
    const QString qualifiedTable = formatDdlObjectName(kind, table, mode);
    const QString idxTrim = indexName.trimmed();
    if (qualifiedTable.isEmpty() || idxTrim.isEmpty())
        return {};

    QStringList formattedKeys;
    formattedKeys.reserve(keyItems.size());
    for (const QString &raw : keyItems) {
        const QString item = formatIndexKeyItem(kind, raw);
        if (!item.isEmpty())
            formattedKeys.append(item);
    }
    if (formattedKeys.isEmpty())
        return {};

    const QString quotedIndex = quoteIdentifier(idxTrim, kind);
    return QStringLiteral("CREATE %1INDEX %2 ON %3 (%4);")
        .arg(unique ? QStringLiteral("UNIQUE ") : QString(),
             quotedIndex,
             qualifiedTable,
             formattedKeys.join(QStringLiteral(", ")));
}

QStringList validateMysqlAutoIncrementDefinition(DatabaseKind kind, const TableDefinition &table) {
    QStringList findings;
    if (!isMySqlFamily(kind))
        return findings;

    QStringList autoCols;
    for (const TableColumn &col : table.columns) {
        if (!col.autoIncrement)
            continue;
        autoCols.append(col.name.trimmed());

        const bool inPrimaryKey = col.primaryKey > 0;
        bool isLeadingIndexCol = false;
        for (const TableObject &obj : table.objects) {
            if (obj.kind != TableObjectKind::Index || !obj.enabled || obj.columns.isEmpty())
                continue;
            QString firstKey = obj.columns.first().trimmed();
            const int sp = firstKey.indexOf(QLatin1Char(' '));
            if (sp > 0)
                firstKey = firstKey.left(sp);
            const int paren = firstKey.indexOf(QLatin1Char('('));
            if (paren > 0)
                firstKey = firstKey.left(paren);
            if (firstKey.compare(col.name.trimmed(), Qt::CaseInsensitive) == 0) {
                isLeadingIndexCol = true;
                break;
            }
        }
        if (!inPrimaryKey && !isLeadingIndexCol) {
            findings.append(QStringLiteral(
                "AUTO_INCREMENT column '%1' must be defined as a PRIMARY KEY or leading column of an index in MySQL/MariaDB.")
                .arg(col.name));
        }
    }

    if (autoCols.size() > 1) {
        findings.append(QStringLiteral(
            "MySQL/MariaDB allows only one AUTO_INCREMENT column per table (found: %1).")
            .arg(autoCols.join(QStringLiteral(", "))));
    }
    return findings;
}

QString buildSqlServerDropDefaultConstraintSql(const QString &qualifiedTable,
                                               const QString &columnName) {
    const QString tbl = qualifiedTable.trimmed();
    const QString col = columnName.trimmed();
    if (tbl.isEmpty() || col.isEmpty())
        return {};
    auto escapeLit = [](QString s) {
        s.replace(QLatin1Char('\''), QStringLiteral("''"));
        return s;
    };
    const QString escapedTable = escapeLit(tbl);
    const QString escapedCol = escapeLit(col);
    return QStringLiteral(
               "DECLARE @df sysname;\n"
               "SELECT @df = dc.name\n"
               "FROM sys.default_constraints dc\n"
               "JOIN sys.columns c ON c.object_id = dc.parent_object_id AND c.column_id = dc.parent_column_id\n"
               "WHERE dc.parent_object_id = OBJECT_ID(N'%1') AND c.name = N'%2';\n"
               "IF @df IS NOT NULL\n"
               "BEGIN\n"
               "    DECLARE @ddl nvarchar(max) = N'ALTER TABLE %1 DROP CONSTRAINT ' + QUOTENAME(@df);\n"
               "    EXEC(@ddl);\n"
               "END;")
        .arg(escapedTable, escapedCol);
}

QString formatPostgresTableStorageOptionsClause(const QStringList &rawRelOptions) {
    static const QRegularExpression keyRe(
        QStringLiteral(R"(^[A-Za-z_][A-Za-z0-9_]*(?:\.[A-Za-z_][A-Za-z0-9_]*)?$)"));
    static const QRegularExpression numericRe(
        QStringLiteral(R"(^[+-]?(?:\d+(?:\.\d+)?|\.\d+)$)"));

    QVector<QPair<QString, QString>> entries;
    for (const QString &raw : rawRelOptions) {
        const int eq = raw.indexOf(QLatin1Char('='));
        if (eq <= 0)
            continue;
        const QString key = raw.left(eq).trimmed();
        QString val = raw.mid(eq + 1).trimmed();
        if (!keyRe.match(key).hasMatch() || val.isEmpty())
            continue;

        QString formattedVal;
        const QString lowerVal = val.toLower();
        if (numericRe.match(val).hasMatch() ||
            lowerVal == QLatin1String("true") || lowerVal == QLatin1String("false") ||
            lowerVal == QLatin1String("on") || lowerVal == QLatin1String("off")) {
            formattedVal = val;
        } else {
            if (val.size() >= 2 && val.startsWith(QLatin1Char('\'')) && val.endsWith(QLatin1Char('\'')))
                val = val.mid(1, val.size() - 2).replace(QStringLiteral("''"), QStringLiteral("'"));
            val.replace(QLatin1Char('\''), QStringLiteral("''"));
            formattedVal = QLatin1Char('\'') + val + QLatin1Char('\'');
        }

        const QString lowerKey = key.toLower();
        int existingIdx = -1;
        for (int i = 0; i < entries.size(); ++i) {
            if (entries.at(i).first.toLower() == lowerKey) {
                existingIdx = i;
                break;
            }
        }
        if (existingIdx >= 0)
            entries[existingIdx].second = formattedVal;
        else
            entries.append({key, formattedVal});
    }

    if (entries.isEmpty())
        return {};
    QStringList parts;
    parts.reserve(entries.size());
    for (const auto &entry : entries)
        parts << QStringLiteral("%1 = %2").arg(entry.first, entry.second);
    return QStringLiteral("WITH (%1)").arg(parts.join(QStringLiteral(", ")));
}

MysqlVectorTypeInfo inspectMysqlVectorColumnType(const QString &columnType, int mysqlMajorVersion) {
    MysqlVectorTypeInfo info;
    static const QRegularExpression vectorRe(
        QStringLiteral(R"(^\s*VECTOR(?:\s*\(\s*([^)]*)\s*\))?\s*$)"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = vectorRe.match(columnType);
    if (!m.hasMatch())
        return info;

    info.isVectorType = true;
    if (mysqlMajorVersion > 0 && mysqlMajorVersion < 9) {
        info.error = QStringLiteral("MySQL VECTOR 列类型仅受 MySQL 9.0 及以上版本支持。");
        return info;
    }

    const QString dimArg = m.captured(1).trimmed();
    if (dimArg.isEmpty()) {
        info.dimensions = 2048;
    } else {
        bool ok = false;
        const int dims = dimArg.toInt(&ok);
        if (!ok || dims < 1 || dims > 16383) {
            info.error = QStringLiteral("MySQL VECTOR 维度必须是 1 到 16383 之间的整数。");
            return info;
        }
        info.dimensions = dims;
    }
    info.valid = true;
    info.normalizedType = QStringLiteral("VECTOR(%1)").arg(info.dimensions);
    return info;
}

QString formatMysqlIndexKeyPart(DatabaseKind kind,
                                const QString &columnName,
                                const QString &functionalExpression,
                                const QVariant &subPart,
                                const QString &collation) {
    const QString col = columnName.trimmed();
    const bool desc = collation.trimmed().compare(QLatin1String("D"), Qt::CaseInsensitive) == 0;
    if (!col.isEmpty()) {
        QString field = quoteIdentifier(col, kind);
        const QString sub = subPart.toString().trimmed();
        if (subPart.isValid() && !subPart.isNull() && !sub.isEmpty())
            field += QLatin1Char('(') + sub + QLatin1Char(')');
        if (desc)
            field += QStringLiteral(" DESC");
        return field;
    }

    const QString expr = functionalExpression.trimmed();
    if (expr.isEmpty())
        return {};

    bool alreadyWrapped = expr.startsWith(QLatin1Char('(')) && expr.endsWith(QLatin1Char(')'));
    if (alreadyWrapped) {
        int depth = 0;
        for (int i = 0; i < expr.size(); ++i) {
            const QChar ch = expr.at(i);
            if (ch == QLatin1Char('('))
                ++depth;
            else if (ch == QLatin1Char(')')) {
                --depth;
                if (depth == 0 && i < expr.size() - 1) {
                    alreadyWrapped = false;
                    break;
                }
            }
        }
        if (depth != 0)
            alreadyWrapped = false;
    }

    QString out = alreadyWrapped ? expr : (QLatin1Char('(') + expr + QLatin1Char(')'));
    if (desc)
        out += QStringLiteral(" DESC");
    return out;
}

QStringList mergeSingleTableAlterStatements(DatabaseKind kind, const QStringList &statements) {
    const bool supportsMultiClauseAlter =
        isMySqlFamily(kind) || usesPostgresCompatibleSql(kind) ||
        kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::MariaDB ||
        kind == DatabaseKind::TiDB || kind == DatabaseKind::OceanBase ||
        kind == DatabaseKind::Doris || kind == DatabaseKind::StarRocks;
    if (!supportsMultiClauseAlter || statements.size() <= 1)
        return statements;

    static const QRegularExpression alterRe(
        QStringLiteral(R"(^\s*ALTER\s+TABLE\s+((?:`[^`]+`|"[^"]+"|\[[^\]]+\]|[A-Za-z0-9_$]+)(?:\s*\.\s*(?:`[^`]+`|"[^"]+"|\[[^\]]+\]|[A-Za-z0-9_$]+)){0,2})\s+(.+?)\s*(;?)\s*$)"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);

    auto normalizeTableKey = [](QString token) {
        token.remove(QLatin1Char('`'));
        token.remove(QLatin1Char('"'));
        token.remove(QLatin1Char('['));
        token.remove(QLatin1Char(']'));
        return token.simplified().replace(QStringLiteral(" . "), QStringLiteral(".")).toLower();
    };

    QStringList out;
    QString currentTableKey;
    QString currentTableToken;
    QStringList currentClauses;
    QStringList currentRawOriginals;
    bool currentHasSemi = false;

    auto flushGroup = [&] {
        if (currentClauses.isEmpty())
            return;
        if (currentClauses.size() == 1) {
            out << currentRawOriginals.first();
        } else {
            QString combined = QStringLiteral("ALTER TABLE %1\n  %2")
                                   .arg(currentTableToken, currentClauses.join(QStringLiteral(",\n  ")));
            if (currentHasSemi)
                combined += QLatin1Char(';');
            out << combined;
        }
        currentTableKey.clear();
        currentTableToken.clear();
        currentClauses.clear();
        currentRawOriginals.clear();
        currentHasSemi = false;
    };

    for (const QString &stmt : statements) {
        const QRegularExpressionMatch m = alterRe.match(stmt);
        if (!m.hasMatch()) {
            flushGroup();
            out << stmt;
            continue;
        }
        const QString tableToken = m.captured(1).trimmed();
        const QString clause = m.captured(2).trimmed();
        const bool hasSemi = !m.captured(3).isEmpty();
        const QString tableKey = normalizeTableKey(tableToken);
        if (clause.isEmpty()) {
            flushGroup();
            out << stmt;
            continue;
        }
        if (!currentClauses.isEmpty() && currentTableKey != tableKey)
            flushGroup();
        if (currentClauses.isEmpty()) {
            currentTableKey = tableKey;
            currentTableToken = tableToken;
        }
        currentClauses << clause;
        currentRawOriginals << stmt;
        currentHasSemi = currentHasSemi || hasSemi;
    }
    flushGroup();
    return out;
}

QString damengTablePartitionsMetadataSql(const QString &ownerSchema,
                                         const QString &tableName,
                                         bool includeSubpartitions) {
    const QString owner = ownerSchema.trimmed();
    const QString tbl = tableName.trimmed();
    if (owner.isEmpty() || tbl.isEmpty())
        return {};
    auto escapeLit = [](QString s) {
        s.replace(QLatin1Char('\''), QStringLiteral("''"));
        return s;
    };
    const QString eOwner = escapeLit(owner);
    const QString eTbl = escapeLit(tbl);

    if (includeSubpartitions) {
        return QStringLiteral(
                   "SELECT p.PARTITION_NAME, sp.SUBPARTITION_NAME, p.HIGH_VALUE, "
                   "sp.HIGH_VALUE AS SUBPARTITION_HIGH_VALUE, "
                   "COALESCE(sp.TABLESPACE_NAME, p.TABLESPACE_NAME) AS TABLESPACE_NAME, "
                   "p.PARTITION_POSITION, sp.SUBPARTITION_POSITION "
                   "FROM ALL_TAB_PARTITIONS p "
                   "LEFT JOIN ALL_TAB_SUBPARTITIONS sp "
                   "  ON sp.TABLE_OWNER = p.TABLE_OWNER "
                   " AND sp.TABLE_NAME = p.TABLE_NAME "
                   " AND sp.PARTITION_NAME = p.PARTITION_NAME "
                   "WHERE p.TABLE_OWNER = '%1' AND p.TABLE_NAME = '%2' "
                   "ORDER BY p.PARTITION_POSITION, sp.SUBPARTITION_POSITION")
            .arg(eOwner, eTbl);
    }

    return QStringLiteral(
               "SELECT p.PARTITION_NAME, NULL AS SUBPARTITION_NAME, p.HIGH_VALUE, "
               "NULL AS SUBPARTITION_HIGH_VALUE, p.TABLESPACE_NAME, p.PARTITION_POSITION, "
               "NULL AS SUBPARTITION_POSITION "
               "FROM ALL_TAB_PARTITIONS p "
               "WHERE p.TABLE_OWNER = '%1' AND p.TABLE_NAME = '%2' "
               "ORDER BY p.PARTITION_POSITION")
        .arg(eOwner, eTbl);
}

std::optional<CreatedTableTarget> extractCreatedTableFromDdl(DatabaseKind, const QString &sql) {
    const int n = sql.size();
    int i = 0;
    while (i < n) {
        while (i < n && sql.at(i).isSpace())
            ++i;
        if (i + 1 < n && sql.at(i) == QLatin1Char('-') && sql.at(i + 1) == QLatin1Char('-')) {
            i += 2;
            while (i < n && sql.at(i) != QLatin1Char('\n'))
                ++i;
            continue;
        }
        if (i + 1 < n && sql.at(i) == QLatin1Char('/') && sql.at(i + 1) == QLatin1Char('*')) {
            i += 2;
            while (i + 1 < n && !(sql.at(i) == QLatin1Char('*') && sql.at(i + 1) == QLatin1Char('/')))
                ++i;
            i = (i + 1 < n) ? (i + 2) : n;
            continue;
        }
        break;
    }

    const QString remainder = sql.mid(i);
    static const QRegularExpression createTableRe(
        QStringLiteral(
            R"(^CREATE\s+(?:OR\s+REPLACE\s+)?(?:(?:GLOBAL|LOCAL)\s+)?(?:(?:TEMPORARY|TEMP|UNLOGGED|EXTERNAL|TRANSIENT)\s+)?TABLE\s+(?:IF\s+NOT\s+EXISTS\s+)?(?:(`[^`]+`|"[^"]+"|\[[^\]]+\]|[A-Za-z_][A-Za-z0-9_$]*)\s*\.\s*)?(`[^`]+`|"[^"]+"|\[[^\]]+\]|[A-Za-z_][A-Za-z0-9_$]*))"),
        QRegularExpression::CaseInsensitiveOption);

    const QRegularExpressionMatch m = createTableRe.match(remainder);
    if (!m.hasMatch())
        return std::nullopt;

    auto unquote = [](QString tok) {
        tok = tok.trimmed();
        if (tok.size() >= 2) {
            if ((tok.startsWith(QLatin1Char('"')) && tok.endsWith(QLatin1Char('"'))) ||
                (tok.startsWith(QLatin1Char('`')) && tok.endsWith(QLatin1Char('`')))) {
                tok = tok.mid(1, tok.size() - 2);
            } else if (tok.startsWith(QLatin1Char('[')) && tok.endsWith(QLatin1Char(']'))) {
                tok = tok.mid(1, tok.size() - 2);
            }
        }
        return tok.trimmed();
    };

    CreatedTableTarget target;
    target.schema = unquote(m.captured(1));
    target.table = unquote(m.captured(2));
    if (target.table.isEmpty())
        return std::nullopt;
    return target;
}

QStringList buildTableCommentDdlStatements(DatabaseKind kind,
                                           const QString &schema,
                                           const QString &tableName,
                                           const QString &tableComment,
                                           const QVector<QPair<QString, QString>> &columnComments,
                                           bool qualifySchema) {
    const QString tbl = tableName.trimmed();
    if (tbl.isEmpty())
        return {};

    const QString sch = schema.trimmed();
    const QString target = (qualifySchema && !sch.isEmpty())
        ? (quoteIdentifier(sch, kind) + QLatin1Char('.') + quoteIdentifier(tbl, kind))
        : quoteIdentifier(tbl, kind);

    auto sqlStr = [](QString s) {
        s.replace(QLatin1Char('\''), QStringLiteral("''"));
        return QLatin1Char('\'') + s + QLatin1Char('\'');
    };

    QStringList out;
    const QString trimmedTableComment = tableComment.trimmed();
    if (isMySqlFamily(kind) || kind == DatabaseKind::GBase8a) {
        if (!trimmedTableComment.isEmpty()) {
            out << QStringLiteral("ALTER TABLE %1 COMMENT = %2;")
                       .arg(target, sqlStr(trimmedTableComment));
        }
        return out;
    }

    if (!trimmedTableComment.isEmpty()) {
        out << QStringLiteral("COMMENT ON TABLE %1 IS %2;")
                   .arg(target, sqlStr(trimmedTableComment));
    }
    for (const auto &pair : columnComments) {
        const QString col = pair.first.trimmed();
        const QString comment = pair.second.trimmed();
        if (col.isEmpty() || comment.isEmpty())
            continue;
        out << QStringLiteral("COMMENT ON COLUMN %1.%2 IS %3;")
                   .arg(target, quoteIdentifier(col, kind), sqlStr(comment));
    }
    return out;
}

int normalizeSqlServerCharacterMaxLength(const QString &dataTypeName, int rawByteMaxLength) {
    if (rawByteMaxLength < 0)
        return -1;
    const QString t = dataTypeName.trimmed().toLower();
    if (t == QLatin1String("nvarchar") || t == QLatin1String("nchar") || t == QLatin1String("sysname"))
        return rawByteMaxLength / 2;
    return rawByteMaxLength;
}

QString buildPostgresPartitionTreeMetadataSql(const QString &schema,
                                              const QString &parentTable) {
    const QString s = schema.trimmed();
    const QString t = parentTable.trimmed();
    if (s.isEmpty() || t.isEmpty() || s.contains(QChar::Null) || t.contains(QChar::Null) ||
        s.toUtf8().size() > 63 || t.toUtf8().size() > 63) {
        throw std::runtime_error("PostgreSQL 分区父表名称无效。");
    }
    auto pgLit = [](QString v) {
        v.replace(QLatin1Char('\''), QStringLiteral("''"));
        return QLatin1Char('\'') + v + QLatin1Char('\'');
    };
    return QStringLiteral(
        "WITH RECURSIVE part_tree AS ("
        "SELECT 0 AS depth, ns.nspname AS parent_schema, c.relname AS parent_name, "
        "ns.nspname AS partition_schema, c.relname AS partition_name, c.oid AS rel_oid, "
        "(c.relkind = 'p') AS is_partitioned, ''::text AS bound_expr "
        "FROM pg_catalog.pg_class c "
        "JOIN pg_catalog.pg_namespace ns ON ns.oid = c.relnamespace "
        "WHERE ns.nspname = %1 AND c.relname = %2 "
        "UNION ALL "
        "SELECT pt.depth + 1, pt.partition_schema, pt.partition_name, "
        "cns.nspname, ch.relname, ch.oid, (ch.relkind = 'p'), "
        "COALESCE(pg_catalog.pg_get_expr(ch.relpartbound, ch.oid), '') "
        "FROM part_tree pt "
        "JOIN pg_catalog.pg_inherits inh ON inh.inhparent = pt.rel_oid "
        "JOIN pg_catalog.pg_class ch ON ch.oid = inh.inhrelid "
        "JOIN pg_catalog.pg_namespace cns ON cns.oid = ch.relnamespace "
        "WHERE pt.depth < 16"
        ") "
        "SELECT depth, parent_schema, parent_name, partition_schema, partition_name, is_partitioned, bound_expr "
        "FROM part_tree WHERE depth > 0 ORDER BY depth, partition_schema, partition_name;")
        .arg(pgLit(s), pgLit(t));
}

QString buildMysqlAlterPartitionSql(const QString &schema,
                                    const QString &table,
                                    MysqlPartitionOperation op,
                                    const QString &partitionName,
                                    const QString &boundOrTargetSpec) {
    const QString s = schema.trimmed();
    const QString t = table.trimmed();
    const QString p = partitionName.trimmed();
    const QString spec = boundOrTargetSpec.trimmed();
    if (s.isEmpty() || t.isEmpty() || s.contains(QChar::Null) || t.contains(QChar::Null) ||
        p.contains(QChar::Null) || spec.contains(QChar::Null) ||
        spec.contains(QLatin1Char(';'))) {
        throw std::runtime_error("MySQL 分区操作表名或参数无效。");
    }

    const QString target = quoteIdentifier(s, DatabaseKind::MySQL) + QLatin1Char('.') +
                           quoteIdentifier(t, DatabaseKind::MySQL);
    if (op == MysqlPartitionOperation::Coalesce) {
        const QString countToken = spec.isEmpty() ? p : spec;
        bool ok = false;
        const int num = countToken.toInt(&ok);
        if (!ok || num <= 0)
            throw std::runtime_error("MySQL COALESCE 分区数量必须为正整数。");
        return QStringLiteral("ALTER TABLE %1 COALESCE PARTITION %2;").arg(target).arg(num);
    }

    if (p.isEmpty())
        throw std::runtime_error("MySQL 分区名称不能为空。");
    const QString quotedPart = quoteIdentifier(p, DatabaseKind::MySQL);

    switch (op) {
    case MysqlPartitionOperation::AddRange:
        if (spec.isEmpty())
            throw std::runtime_error("ADD RANGE 分区需要提供 VALUES LESS THAN 边界。");
        return QStringLiteral("ALTER TABLE %1 ADD PARTITION (PARTITION %2 VALUES LESS THAN (%3));")
            .arg(target, quotedPart, spec);
    case MysqlPartitionOperation::AddList:
        if (spec.isEmpty())
            throw std::runtime_error("ADD LIST 分区需要提供 VALUES IN 列表。");
        return QStringLiteral("ALTER TABLE %1 ADD PARTITION (PARTITION %2 VALUES IN (%3));")
            .arg(target, quotedPart, spec);
    case MysqlPartitionOperation::Drop:
        return QStringLiteral("ALTER TABLE %1 DROP PARTITION %2;").arg(target, quotedPart);
    case MysqlPartitionOperation::Truncate:
        return QStringLiteral("ALTER TABLE %1 TRUNCATE PARTITION %2;").arg(target, quotedPart);
    case MysqlPartitionOperation::Reorganize:
        if (spec.isEmpty())
            throw std::runtime_error("REORGANIZE 分区需要提供目标分区定义。");
        return QStringLiteral("ALTER TABLE %1 REORGANIZE PARTITION %2 INTO (%3);")
            .arg(target, quotedPart, spec);
    case MysqlPartitionOperation::Coalesce:
        break;
    }
    return {};
}

bool isColumnGeneratedReadOnly(const TableColumn &col) {
    return !col.generatedExpression.trimmed().isEmpty() || !col.generation.trimmed().isEmpty();
}

QString appendSqliteStrictTableOption(const QString &createTableSql,
                                      bool strict,
                                      bool withoutRowid) {
    QString ddl = createTableSql.trimmed();
    if (ddl.isEmpty())
        return ddl;
    const bool hadSemicolon = ddl.endsWith(QLatin1Char(';'));
    if (hadSemicolon)
        ddl.chop(1);
    ddl = ddl.trimmed();

    QStringList opts;
    if (withoutRowid) {
        static const QRegularExpression kWithoutRowidRe(QStringLiteral("\\bWITHOUT\\s+ROWID\\s*$"),
                                                        QRegularExpression::CaseInsensitiveOption);
        if (!kWithoutRowidRe.match(ddl).hasMatch())
            opts << QStringLiteral("WITHOUT ROWID");
    }
    if (strict) {
        static const QRegularExpression kStrictRe(QStringLiteral("\\bSTRICT\\b"),
                                                  QRegularExpression::CaseInsensitiveOption);
        if (!kStrictRe.match(ddl).hasMatch())
            opts << QStringLiteral("STRICT");
    }

    if (!opts.isEmpty())
        ddl += QLatin1Char(' ') + opts.join(QStringLiteral(", "));
    if (hadSemicolon)
        ddl += QLatin1Char(';');
    return ddl;
}

QString buildPostgresConstraintsPropertiesSql(const QString &schema,
                                              const QString &tableName) {
    QString s = schema.trimmed();
    QString t = tableName.trimmed();
    if (s.isEmpty() || t.isEmpty() || s.contains(QChar::Null) || t.contains(QChar::Null))
        return {};
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    t.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
        "SELECT con.conname AS constraint_name, "
        "CASE con.contype WHEN 'p' THEN 'PRIMARY KEY' WHEN 'u' THEN 'UNIQUE' "
        "WHEN 'f' THEN 'FOREIGN KEY' WHEN 'c' THEN 'CHECK' WHEN 'x' THEN 'EXCLUDE' ELSE con.contype::text END AS constraint_type, "
        "pg_catalog.pg_get_constraintdef(con.oid, true) AS definition, "
        "con.convalidated AS is_validated, con.condeferrable AS is_deferrable, con.condeferred AS initially_deferred "
        "FROM pg_catalog.pg_constraint con "
        "JOIN pg_catalog.pg_class rel ON rel.oid = con.conrelid "
        "JOIN pg_catalog.pg_namespace nsp ON nsp.oid = rel.relnamespace "
        "WHERE nsp.nspname = '%1' AND rel.relname = '%2' "
        "ORDER BY con.contype, con.conname;")
        .arg(s, t);
}

QString buildPostgresEnumValuesCatalogSql(const QString &schema,
                                          const QString &enumTypeName) {
    QString s = schema.trimmed();
    if (s.isEmpty() || s.contains(QChar::Null))
        return {};
    s.replace(QLatin1Char('\''), QStringLiteral("''"));

    QString typeFilter;
    QString t = enumTypeName.trimmed();
    if (!t.isEmpty() && !t.contains(QChar::Null)) {
        t.replace(QLatin1Char('\''), QStringLiteral("''"));
        typeFilter = QStringLiteral(" AND t.typname = '%1'").arg(t);
    }

    return QStringLiteral(
        "SELECT t.typname AS enum_name, e.enumlabel AS enum_value, e.enumsortorder AS sort_order "
        "FROM pg_catalog.pg_type t "
        "JOIN pg_catalog.pg_namespace n ON n.oid = t.typnamespace "
        "JOIN pg_catalog.pg_enum e ON e.enumtypid = t.oid "
        "WHERE t.typtype = 'e' AND n.nspname = '%1'%2 "
        "ORDER BY t.typname, e.enumsortorder;")
        .arg(s, typeFilter);
}

QString buildPostgresAddEnumValueSql(const QString &schema,
                                     const QString &enumTypeName,
                                     const QString &newValue,
                                     const QString &afterValue,
                                     bool ifNotExists) {
    const QString s = schema.trimmed();
    const QString t = enumTypeName.trimmed();
    if (s.isEmpty() || t.isEmpty() || s.contains(QChar::Null) || t.contains(QChar::Null) ||
        newValue.contains(QChar::Null) || afterValue.contains(QChar::Null)) {
        throw std::runtime_error("PostgreSQL ENUM 类型或枚举值无效。");
    }

    const QString qualified = quoteIdentifier(s, DatabaseKind::PostgreSQL) + QLatin1Char('.') +
                              quoteIdentifier(t, DatabaseKind::PostgreSQL);
    auto pgStr = [](QString v) {
        v.replace(QLatin1Char('\''), QStringLiteral("''"));
        return QLatin1Char('\'') + v + QLatin1Char('\'');
    };

    QString sql = QStringLiteral("ALTER TYPE %1 ADD VALUE %2%3")
                      .arg(qualified, ifNotExists ? QStringLiteral("IF NOT EXISTS ") : QString(), pgStr(newValue));
    if (!afterValue.isEmpty())
        sql += QStringLiteral(" AFTER ") + pgStr(afterValue);
    sql += QLatin1Char(';');
    return sql;
}

bool isColumnMarkedInvisible(const QString &columnExtraOrAttributes) {
    static const QRegularExpression kInvisibleRe(
        QStringLiteral("\\bINVISIBLE\\b"),
        QRegularExpression::CaseInsensitiveOption);
    return kInvisibleRe.match(columnExtraOrAttributes).hasMatch();
}

QString buildMariaDbTablesExcludingSequencesSql(const QString &schema) {
    QString s = schema.trimmed();
    if (s.isEmpty() || s.contains(QChar::Null))
        return {};
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
        "SELECT TABLE_NAME, ENGINE, TABLE_ROWS, DATA_LENGTH, TABLE_COMMENT "
        "FROM information_schema.TABLES "
        "WHERE TABLE_SCHEMA = '%1' AND TABLE_TYPE = 'BASE TABLE' "
        "ORDER BY TABLE_NAME;")
        .arg(s);
}

QString buildSqlServerTablesVersionSafeSql(const QString &schema, int serverMajorVersion) {
    QString s = schema.trimmed();
    if (s.isEmpty())
        s = QStringLiteral("dbo");
    if (s.contains(QChar::Null))
        return {};
    s.replace(QLatin1Char('\''), QStringLiteral("''"));

    const QString isExternalExpr = (serverMajorVersion >= 13)
                                       ? QStringLiteral("t.is_external")
                                       : QStringLiteral("CAST(0 AS BIT) AS is_external");
    return QStringLiteral(
        "SELECT s.name AS schema_name, t.name AS table_name, t.type_desc, %1 "
        "FROM sys.tables t "
        "JOIN sys.schemas s ON s.schema_id = t.schema_id "
        "WHERE s.name = N'%2' AND t.is_ms_shipped = 0 "
        "ORDER BY t.name;")
        .arg(isExternalExpr, s);
}

QVector<int> sortTableDesignerColumnIndices(const QVector<TableColumn> &columns,
                                            TableDesignerColumnSortKey sortKey,
                                            bool ascending) {
    QVector<int> order;
    order.reserve(columns.size());
    for (int i = 0; i < columns.size(); ++i)
        order.append(i);

    if (sortKey == TableDesignerColumnSortKey::OriginalOrder || columns.size() < 2)
        return order;

    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        const TableColumn &ca = columns.at(a);
        const TableColumn &cb = columns.at(b);
        int cmp = 0;
        if (sortKey == TableDesignerColumnSortKey::DataType) {
            cmp = QString::compare(ca.type.trimmed(), cb.type.trimmed(), Qt::CaseInsensitive);
            if (cmp == 0)
                cmp = QString::compare(ca.name, cb.name, Qt::CaseInsensitive);
        } else {
            cmp = QString::compare(ca.name, cb.name, Qt::CaseInsensitive);
        }
        return ascending ? (cmp < 0) : (cmp > 0);
    });
    return order;
}

QString buildMysqlTablePartitionsMetadataSql(const QString &schema, const QString &tableName) {
    QString s = schema.trimmed();
    QString t = tableName.trimmed();
    if (s.isEmpty() || t.isEmpty() || s.contains(QChar::Null) || t.contains(QChar::Null))
        return {};
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    t.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
               "SELECT PARTITION_NAME, SUBPARTITION_NAME, PARTITION_METHOD, SUBPARTITION_METHOD, "
               "PARTITION_EXPRESSION, PARTITION_DESCRIPTION, TABLE_ROWS, DATA_LENGTH, TABLESPACE_NAME "
               "FROM information_schema.PARTITIONS "
               "WHERE TABLE_SCHEMA = '%1' AND TABLE_NAME = '%2' AND PARTITION_NAME IS NOT NULL "
               "ORDER BY PARTITION_ORDINAL_POSITION, SUBPARTITION_ORDINAL_POSITION;")
        .arg(s, t);
}

PostgresVersionCapabilities detectPostgresDdlCapabilities(int majorVersion, int minorVersion) {
    Q_UNUSED(minorVersion);
    PostgresVersionCapabilities caps;
    caps.supportsIdentityColumns = (majorVersion >= 10);
    caps.supportsPartitionedTables = (majorVersion >= 10);
    caps.supportsGeneratedStored = (majorVersion >= 12);
    return caps;
}

QStringList buildKingbaseAddColumnStatements(const QString &schema,
                                             const QString &tableName,
                                             const TableColumn &column) {
    const QString tbl = tableName.trimmed();
    const QString colName = column.name.trimmed();
    const QString colType = column.type.trimmed();
    if (tbl.isEmpty() || colName.isEmpty() || colType.isEmpty())
        return {};

    auto quoteKb = [](const QString &id) -> QString {
        QString q = id;
        q.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + q + QLatin1Char('"');
    };

    const QString s = schema.trimmed();
    const QString qualifiedTable = s.isEmpty() ? quoteKb(tbl)
                                               : (quoteKb(s) + QLatin1Char('.') + quoteKb(tbl));
    const QString quotedCol = quoteKb(colName);

    QString alterSql = QStringLiteral("ALTER TABLE %1 ADD COLUMN %2 %3")
                           .arg(qualifiedTable, quotedCol, colType);
    if (!column.nullable)
        alterSql += QStringLiteral(" NOT NULL");
    if (!column.defaultExpression.trimmed().isEmpty())
        alterSql += QStringLiteral(" DEFAULT %1").arg(column.defaultExpression.trimmed());
    alterSql += QLatin1Char(';');

    QStringList stmts{alterSql};
    if (!column.comment.trimmed().isEmpty()) {
        QString cmt = column.comment.trimmed();
        cmt.replace(QLatin1Char('\''), QStringLiteral("''"));
        stmts.append(QStringLiteral("COMMENT ON COLUMN %1.%2 IS '%3';")
                         .arg(qualifiedTable, quotedCol, cmt));
    }
    return stmts;
}

QString buildPostgresAlterColumnStorageSql(const QString &schema,
                                           const QString &tableName,
                                           const QString &columnName,
                                           PostgresToastStorage storage) {
    const QString tbl = tableName.trimmed();
    const QString col = columnName.trimmed();
    if (tbl.isEmpty() || col.isEmpty() || tbl.contains(QChar::Null) || col.contains(QChar::Null))
        return {};

    const QString s = schema.trimmed();
    const QString target = s.isEmpty()
                               ? quoteIdentifier(tbl, DatabaseKind::PostgreSQL)
                               : (quoteIdentifier(s, DatabaseKind::PostgreSQL) + QLatin1Char('.') +
                                  quoteIdentifier(tbl, DatabaseKind::PostgreSQL));
    QString storageKw = QStringLiteral("DEFAULT");
    switch (storage) {
    case PostgresToastStorage::Plain:    storageKw = QStringLiteral("PLAIN"); break;
    case PostgresToastStorage::External: storageKw = QStringLiteral("EXTERNAL"); break;
    case PostgresToastStorage::Extended: storageKw = QStringLiteral("EXTENDED"); break;
    case PostgresToastStorage::Main:     storageKw = QStringLiteral("MAIN"); break;
    case PostgresToastStorage::Default:
    default:                             storageKw = QStringLiteral("DEFAULT"); break;
    }

    return QStringLiteral("ALTER TABLE %1 ALTER COLUMN %2 SET STORAGE %3;")
        .arg(target, quoteIdentifier(col, DatabaseKind::PostgreSQL), storageKw);
}

QVector<TableObject> assembleSqliteCompositeForeignKeys(
    const QVector<SqliteForeignKeyPragmaRow> &pragmaRows) {
    QMap<int, QVector<SqliteForeignKeyPragmaRow>> byId;
    for (const SqliteForeignKeyPragmaRow &r : pragmaRows)
        byId[r.id].append(r);

    QVector<TableObject> out;
    for (auto it = byId.begin(); it != byId.end(); ++it) {
        auto &group = it.value();
        std::sort(group.begin(), group.end(),
                  [](const SqliteForeignKeyPragmaRow &a, const SqliteForeignKeyPragmaRow &b) {
                      return a.seq < b.seq;
                  });
        TableObject fk;
        fk.kind = TableObjectKind::ForeignKey;
        fk.name = QStringLiteral("fk_%1_%2").arg(group.first().table, QString::number(it.key()));
        fk.referenceTable = group.first().table;
        fk.onUpdate = group.first().onUpdate.isEmpty() ? QStringLiteral("NO ACTION") : group.first().onUpdate;
        fk.onDelete = group.first().onDelete.isEmpty() ? QStringLiteral("NO ACTION") : group.first().onDelete;
        for (const SqliteForeignKeyPragmaRow &row : group) {
            fk.columns.append(row.fromColumn);
            fk.referenceColumns.append(row.toColumn);
        }
        out.append(std::move(fk));
    }
    return out;
}

QString buildSqliteSafePrimaryKeyClause(const QVector<TableColumn> &columns,
                                        bool *emitInlineOnSinglePkColumn) {
    QVector<const TableColumn *> pks;
    for (const TableColumn &col : columns) {
        if (col.primaryKey > 0)
            pks.append(&col);
    }
    std::stable_sort(pks.begin(), pks.end(), [](const TableColumn *a, const TableColumn *b) {
        return a->primaryKey < b->primaryKey;
    });

    if (pks.isEmpty()) {
        if (emitInlineOnSinglePkColumn)
            *emitInlineOnSinglePkColumn = false;
        return {};
    }

    // Single AUTOINCREMENT PK must stay inline on the INTEGER PRIMARY KEY AUTOINCREMENT column
    if (pks.size() == 1 && pks.first()->autoIncrement) {
        if (emitInlineOnSinglePkColumn)
            *emitInlineOnSinglePkColumn = true;
        return {};
    }

    if (emitInlineOnSinglePkColumn)
        *emitInlineOnSinglePkColumn = false;
    QStringList quotedCols;
    quotedCols.reserve(pks.size());
    for (const TableColumn *col : pks)
        quotedCols.append(quoteIdentifier(col->name, DatabaseKind::SQLite));
    return QStringLiteral("PRIMARY KEY (%1)").arg(quotedCols.join(QStringLiteral(", ")));
}

QString buildMysql8CreateIndexSql(const QString &schema,
                                  const QString &tableName,
                                  const QString &indexName,
                                  const QVector<MysqlIndexColumnSpec> &columns,
                                  bool unique) {
    const QString tbl = tableName.trimmed();
    const QString idx = indexName.trimmed();
    if (tbl.isEmpty() || idx.isEmpty() || columns.isEmpty())
        return {};

    const QString s = schema.trimmed();
    const QString target = s.isEmpty()
                               ? quoteIdentifier(tbl, DatabaseKind::MySQL)
                               : (quoteIdentifier(s, DatabaseKind::MySQL) + QLatin1Char('.') +
                                  quoteIdentifier(tbl, DatabaseKind::MySQL));

    QStringList colSpecs;
    colSpecs.reserve(columns.size());
    for (const MysqlIndexColumnSpec &spec : columns) {
        const QString colName = spec.columnName.trimmed();
        if (colName.isEmpty())
            continue;
        QString entry = quoteIdentifier(colName, DatabaseKind::MySQL);
        if (spec.descending)
            entry += QStringLiteral(" DESC");
        colSpecs.append(entry);
    }
    if (colSpecs.isEmpty())
        return {};

    return QStringLiteral("CREATE %1INDEX %2 ON %3 (%4);")
        .arg(unique ? QStringLiteral("UNIQUE ") : QString(),
             quoteIdentifier(idx, DatabaseKind::MySQL),
             target,
             colSpecs.join(QStringLiteral(", ")));
}

bool isMariaDbVectorColumnType(const QString &typeName, int *outDimensions) {
    static const QRegularExpression kVecRe(
        QStringLiteral("^vector\\s*\\(\\s*(\\d+)\\s*\\)$"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = kVecRe.match(typeName.trimmed());
    if (!m.hasMatch())
        return false;
    bool ok = false;
    const int dim = m.captured(1).toInt(&ok);
    if (!ok || dim < 1 || dim > 65535)
        return false;
    if (outDimensions)
        *outDimensions = dim;
    return true;
}

bool isTableOrViewLikeObjectKind(const QString &objectKindOrRelkind) {
    const QString k = objectKindOrRelkind.trimmed().toLower();
    return k == QLatin1String("r") || k == QLatin1String("p") ||
           k == QLatin1String("v") || k == QLatin1String("m") ||
           k == QLatin1String("f") || k == QLatin1String("table") ||
           k == QLatin1String("base table") || k == QLatin1String("partitioned table") ||
           k == QLatin1String("view") || k == QLatin1String("materialized view") ||
           k == QLatin1String("foreign table");
}

QString normalizeOracleTriggerQualifiedName(const QString &schema, const QString &rawTriggerName) {
    const QString trig = rawTriggerName.trimmed();
    if (trig.isEmpty())
        return {};
    if (trig.contains(QLatin1Char('.')))
        return trig;

    const QString s = schema.trimmed();
    if (s.isEmpty())
        return quoteIdentifier(trig, DatabaseKind::Oracle);
    return quoteIdentifier(s, DatabaseKind::Oracle) + QLatin1Char('.') +
           quoteIdentifier(trig, DatabaseKind::Oracle);
}

QString formatCrossDatabaseForeignKeyTarget(DatabaseKind kind,
                                            const QString &refDatabase,
                                            const QString &refSchema,
                                            const QString &refTable) {
    const QString tbl = refTable.trimmed();
    if (tbl.isEmpty())
        return {};
    const QString db = refDatabase.trimmed();
    const QString sch = refSchema.trimmed();

    if (isMySqlFamily(kind)) {
        const QString container = !db.isEmpty() ? db : sch;
        return container.isEmpty()
                   ? quoteIdentifier(tbl, kind)
                   : (quoteIdentifier(container, kind) + QLatin1Char('.') + quoteIdentifier(tbl, kind));
    }

    QStringList parts;
    if (!db.isEmpty() && kind == DatabaseKind::SQLServer)
        parts.append(quoteIdentifier(db, kind));
    if (!sch.isEmpty())
        parts.append(quoteIdentifier(sch, kind));
    parts.append(quoteIdentifier(tbl, kind));
    return parts.join(QLatin1Char('.'));
}

QString buildSqlServerDropTriggerSql(const QString &schema,
                                     const QString &triggerName,
                                     bool databaseScoped) {
    const QString trig = triggerName.trimmed();
    if (trig.isEmpty())
        return {};
    const QString qTrig = quoteIdentifier(trig, DatabaseKind::SQLServer);
    if (databaseScoped)
        return QStringLiteral("DROP TRIGGER IF EXISTS %1 ON DATABASE;").arg(qTrig);

    const QString s = schema.trimmed().isEmpty() ? QStringLiteral("dbo") : schema.trimmed();
    return QStringLiteral("DROP TRIGGER IF EXISTS %1.%2;")
        .arg(quoteIdentifier(s, DatabaseKind::SQLServer), qTrig);
}

QString buildOracleRangePartitionClause(const QString &partitionColumn,
                                        const QVector<QPair<QString, QString>> &partitionBounds) {
    const QString col = partitionColumn.trimmed();
    if (col.isEmpty() || partitionBounds.isEmpty())
        return {};

    QStringList defs;
    defs.reserve(partitionBounds.size());
    for (const auto &pair : partitionBounds) {
        const QString partName = pair.first.trimmed();
        const QString boundExpr = pair.second.trimmed();
        if (partName.isEmpty() || boundExpr.isEmpty())
            continue;
        defs.append(QStringLiteral("PARTITION %1 VALUES LESS THAN (%2)")
                        .arg(quoteIdentifier(partName, DatabaseKind::Oracle), boundExpr));
    }
    if (defs.isEmpty())
        return {};

    return QStringLiteral("PARTITION BY RANGE (%1) (%2)")
        .arg(quoteIdentifier(col, DatabaseKind::Oracle), defs.join(QStringLiteral(", ")));
}

QString buildDorisAlterColumnCommentSql(const QString &database,
                                        const QString &tableName,
                                        const QString &columnName,
                                        const QString &columnType,
                                        const QString &newComment) {
    const QString tbl = tableName.trimmed();
    const QString col = columnName.trimmed();
    const QString type = columnType.trimmed();
    if (tbl.isEmpty() || col.isEmpty() || type.isEmpty())
        return {};

    const QString db = database.trimmed();
    const QString target = db.isEmpty()
                               ? quoteIdentifier(tbl, DatabaseKind::Doris)
                               : (quoteIdentifier(db, DatabaseKind::Doris) + QLatin1Char('.') +
                                  quoteIdentifier(tbl, DatabaseKind::Doris));
    QString cmt = newComment;
    cmt.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("ALTER TABLE %1 MODIFY COLUMN %2 %3 COMMENT '%4';")
        .arg(target, quoteIdentifier(col, DatabaseKind::Doris), type, cmt);
}

QString buildDorisCreateIndexSql(const QString &database,
                                 const QString &tableName,
                                 const QString &indexName,
                                 const QStringList &columns,
                                 const QString &indexType) {
    const QString tbl = tableName.trimmed();
    const QString idx = indexName.trimmed();
    if (tbl.isEmpty() || idx.isEmpty() || columns.isEmpty())
        return {};

    const QString db = database.trimmed();
    const QString target = db.isEmpty()
                               ? quoteIdentifier(tbl, DatabaseKind::Doris)
                               : (quoteIdentifier(db, DatabaseKind::Doris) + QLatin1Char('.') +
                                  quoteIdentifier(tbl, DatabaseKind::Doris));
    QStringList qCols;
    for (const QString &c : columns) {
        if (!c.trimmed().isEmpty())
            qCols.append(quoteIdentifier(c.trimmed(), DatabaseKind::Doris));
    }
    if (qCols.isEmpty())
        return {};

    QString method = indexType.trimmed().toUpper();
    if (method != QLatin1String("INVERTED") && method != QLatin1String("BITMAP") &&
        method != QLatin1String("NGRAM_BF")) {
        method = QStringLiteral("INVERTED");
    }

    return QStringLiteral("CREATE INDEX %1 ON %2 (%3) USING %4;")
        .arg(quoteIdentifier(idx, DatabaseKind::Doris), target,
             qCols.join(QStringLiteral(", ")), method);
}

QString buildInformixOrGbaseCommentSql(const QString &tableName,
                                       const QString &columnName,
                                       const QString &comment) {
    const QString tbl = tableName.trimmed();
    if (tbl.isEmpty())
        return {};
    auto qId = [](const QString &id) {
        QString q = id.trimmed();
        q.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + q + QLatin1Char('"');
    };
    QString cmt = comment;
    cmt.replace(QLatin1Char('\''), QStringLiteral("''"));
    const QString col = columnName.trimmed();
    if (col.isEmpty())
        return QStringLiteral("COMMENT ON TABLE %1 IS '%2';").arg(qId(tbl), cmt);
    return QStringLiteral("COMMENT ON COLUMN %1.%2 IS '%3';").arg(qId(tbl), qId(col), cmt);
}

QString buildMariaDbCheckConstraintsCatalogSql(const QString &schema, const QString &tableName) {
    QString s = schema.trimmed();
    QString t = tableName.trimmed();
    if (s.isEmpty() || t.isEmpty() || s.contains(QChar::Null) || t.contains(QChar::Null))
        return {};
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    t.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
               "SELECT tc.CONSTRAINT_NAME, cc.CHECK_CLAUSE, tc.ENFORCED "
               "FROM information_schema.TABLE_CONSTRAINTS tc "
               "JOIN information_schema.CHECK_CONSTRAINTS cc "
               "  ON cc.CONSTRAINT_SCHEMA = tc.CONSTRAINT_SCHEMA "
               " AND cc.CONSTRAINT_NAME = tc.CONSTRAINT_NAME "
               "WHERE tc.TABLE_SCHEMA = '%1' AND tc.TABLE_NAME = '%2' "
               "  AND tc.CONSTRAINT_TYPE = 'CHECK' "
               "ORDER BY tc.CONSTRAINT_NAME;")
        .arg(s, t);
}

QString formatMysqlFunctionalIndexExpression(const QString &rawExpression) {
    const QString expr = rawExpression.trimmed();
    if (expr.isEmpty())
        return {};
    static const QRegularExpression kPlainIdentRe(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]*$"));
    if (kPlainIdentRe.match(expr).hasMatch())
        return quoteIdentifier(expr, DatabaseKind::MySQL);
    if (expr.startsWith(QLatin1Char('(')) && expr.endsWith(QLatin1Char(')')))
        return expr;
    return QLatin1Char('(') + expr + QLatin1Char(')');
}

bool supportsPostgresGeneratedColumnsForEngine(DatabaseKind kind, int serverMajorVersion) {
    if (serverMajorVersion < 12)
        return false;
    return usesNativePostgres(kind) ||
           kind == DatabaseKind::CockroachDb ||
           kind == DatabaseKind::YugabyteDb ||
           kind == DatabaseKind::PolarDbPostgres ||
           kind == DatabaseKind::Kingbase;
}

QString normalizeDamengNvarcharColumnTypeDdl(const QString &rawType, int charLength) {
    QString t = rawType.trimmed().toUpper();
    if (t.startsWith(QLatin1String("NVARCHAR2")) || t.startsWith(QLatin1String("NVARCHAR"))) {
        const QString base = t.startsWith(QLatin1String("NVARCHAR2"))
                                 ? QStringLiteral("NVARCHAR2")
                                 : QStringLiteral("NVARCHAR");
        if (charLength > 0)
            return QStringLiteral("%1(%2)").arg(base).arg(charLength);
        return base;
    }
    return rawType.trimmed();
}

QString deduplicateSqliteTablePrimaryKeyDdl(const QString &createTableSql) {
    const bool hasInlinePk = createTableSql.contains(QStringLiteral("PRIMARY KEY AUTOINCREMENT"), Qt::CaseInsensitive) ||
                             createTableSql.contains(QRegularExpression(QStringLiteral("(?i)\"[^\"]+\"\\s+INTEGER\\s+PRIMARY\\s+KEY")));
    if (!hasInlinePk)
        return createTableSql;

    QString out = createTableSql;
    static const QRegularExpression kTrailingTablePkRe(
        QStringLiteral(",\\s*(?:CONSTRAINT\\s+\"[^\"]+\"\\s+)?PRIMARY\\s+KEY\\s*\\([^)]+\\)"),
        QRegularExpression::CaseInsensitiveOption);
    out.replace(kTrailingTablePkRe, QString());
    return out;
}

QString buildMariaDbSystemVersioningClause(bool enabled,
                                            const QString &rowStartCol,
                                            const QString &rowEndCol) {
    if (!enabled)
        return {};
    auto qIdent = [](QString id) {
        id = id.trimmed();
        id.replace(QLatin1Char('`'), QStringLiteral("``"));
        return QLatin1Char('`') + id + QLatin1Char('`');
    };
    const QString rs = rowStartCol.trimmed().isEmpty() ? QStringLiteral("row_start") : rowStartCol.trimmed();
    const QString re = rowEndCol.trimmed().isEmpty() ? QStringLiteral("row_end") : rowEndCol.trimmed();
    return QStringLiteral("%1 TIMESTAMP(6) GENERATED ALWAYS AS ROW START INVISIBLE, "
                          "%2 TIMESTAMP(6) GENERATED ALWAYS AS ROW END INVISIBLE, "
                          "PERIOD FOR SYSTEM_TIME(%1, %2), "
                          "WITH SYSTEM VERSIONING")
        .arg(qIdent(rs), qIdent(re));
}

QString buildMariaDbSystemTimeAsOfQuery(const QString &tableSql, const QString &isoTimestamp) {
    const QString tbl = tableSql.trimmed();
    QString ts = isoTimestamp.trimmed();
    if (tbl.isEmpty() || ts.isEmpty() || ts.contains(QChar::Null))
        return {};
    ts.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("SELECT * FROM %1 FOR SYSTEM_TIME AS OF TIMESTAMP '%2';").arg(tbl, ts);
}

QString appendMariaDbCompressedColumnAttribute(const QString &columnDdl, bool compressed) {
    const QString trimmed = columnDdl.trimmed();
    if (!compressed || trimmed.isEmpty())
        return columnDdl;
    if (trimmed.contains(QLatin1String("COMPRESSED"), Qt::CaseInsensitive))
        return columnDdl;
    return trimmed + QStringLiteral(" /*!100301 COMPRESSED*/");
}

QString preventDuplicateMysqlPrimaryKeyDdl(const QString &createTableSql) {
    static const QRegularExpression inlinePkRe(
        QStringLiteral("(`[^`]+`\\s+[^,\\n]+?)\\s+PRIMARY\\s+KEY\\b"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression tablePkRe(
        QStringLiteral("(?:,\\s*(?:CONSTRAINT\\s+`[^`]+`\\s+)?PRIMARY\\s+KEY\\s*\\([^)]+\\))"),
        QRegularExpression::CaseInsensitiveOption);
    if (!inlinePkRe.match(createTableSql).hasMatch() || !tablePkRe.match(createTableSql).hasMatch())
        return createTableSql;
    QString out = createTableSql;
    out.replace(inlinePkRe, QStringLiteral("\\1"));
    return out;
}

QString buildScopedMariaDbCheckConstraintsSql(const QString &schema, const QString &tableName) {
    QString s = schema.trimmed();
    QString t = tableName.trimmed();
    if (s.isEmpty() || t.isEmpty() || s.contains(QChar::Null) || t.contains(QChar::Null))
        return {};
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    t.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
               "SELECT CONSTRAINT_NAME, CHECK_CLAUSE "
               "FROM INFORMATION_SCHEMA.CHECK_CONSTRAINTS "
               "WHERE CONSTRAINT_SCHEMA = '%1' AND TABLE_NAME = '%2' "
               "ORDER BY CONSTRAINT_NAME;")
        .arg(s, t);
}

QString buildPostgresPartitionsCatalogSql(const QString &schema, const QString &parentTable) {
    QString s = schema.trimmed().isEmpty() ? QStringLiteral("public") : schema.trimmed();
    QString t = parentTable.trimmed();
    if (t.isEmpty() || s.contains(QChar::Null) || t.contains(QChar::Null))
        return {};
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    t.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
               "SELECT cn.nspname AS partition_schema, c.relname AS partition_name, "
               "pg_catalog.pg_get_expr(c.relpartbound, c.oid) AS partition_bound, "
               "c.relpersistence::text AS persistence_flag, "
               "COALESCE(st.n_live_tup, 0) AS estimated_rows, "
               "pg_catalog.pg_total_relation_size(c.oid) AS total_bytes "
               "FROM pg_catalog.pg_inherits i "
               "JOIN pg_catalog.pg_class p ON p.oid = i.inhparent "
               "JOIN pg_catalog.pg_namespace pn ON pn.oid = p.relnamespace "
               "JOIN pg_catalog.pg_class c ON c.oid = i.inhrelid "
               "JOIN pg_catalog.pg_namespace cn ON cn.oid = c.relnamespace "
               "LEFT JOIN pg_catalog.pg_stat_user_tables st ON st.relid = c.oid "
               "WHERE pn.nspname = '%1' AND p.relname = '%2' "
               "ORDER BY c.relname;")
        .arg(s, t);
}

bool isPostgresUnloggedPersistenceFlag(const QString &relPersistence) {
    return relPersistence.trimmed().compare(QLatin1String("u"), Qt::CaseInsensitive) == 0;
}

QString buildMysqlPartitionsCatalogSql(const QString &schema, const QString &tableName) {
    QString s = schema.trimmed();
    QString t = tableName.trimmed();
    if (s.isEmpty() || t.isEmpty() || s.contains(QChar::Null) || t.contains(QChar::Null))
        return {};
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    t.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
               "SELECT PARTITION_NAME, SUBPARTITION_NAME, PARTITION_METHOD, "
               "PARTITION_EXPRESSION, PARTITION_DESCRIPTION, TABLE_ROWS, DATA_LENGTH "
               "FROM information_schema.PARTITIONS "
               "WHERE TABLE_SCHEMA = '%1' AND TABLE_NAME = '%2' AND PARTITION_NAME IS NOT NULL "
               "ORDER BY PARTITION_ORDINAL_POSITION, SUBPARTITION_ORDINAL_POSITION;")
        .arg(s, t);
}

bool isSafeToReplaceMysqlRoutineBody(const QString &newRoutineDdl, QString *errorOut) {
    const QString sql = newRoutineDdl.trimmed();
    if (sql.isEmpty()) {
        if (errorOut) *errorOut = QStringLiteral("例程定义不能为空。");
        return false;
    }
    static const QRegularExpression createRoutineRe(
        QStringLiteral("^CREATE\\b.*?\\b(?:PROCEDURE|FUNCTION)\\b"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    if (!createRoutineRe.match(sql).hasMatch()) {
        if (errorOut) *errorOut = QStringLiteral("缺少 CREATE PROCEDURE 或 CREATE FUNCTION 头部。");
        return false;
    }
    int depth = 0;
    bool inSingle = false;
    bool inDouble = false;
    for (int i = 0; i < sql.size(); ++i) {
        const QChar ch = sql.at(i);
        if (ch == QLatin1Char('\'') && !inDouble) {
            inSingle = !inSingle;
        } else if (ch == QLatin1Char('"') && !inSingle) {
            inDouble = !inDouble;
        } else if (!inSingle && !inDouble) {
            if (ch == QLatin1Char('(')) ++depth;
            else if (ch == QLatin1Char(')')) {
                --depth;
                if (depth < 0) {
                    if (errorOut) *errorOut = QStringLiteral("SQL 括号不匹配，已阻止删除原例程。");
                    return false;
                }
            }
        }
    }
    if (depth != 0 || inSingle || inDouble) {
        if (errorOut) *errorOut = QStringLiteral("存在未闭合的括号或引号，已阻止删除原例程。");
        return false;
    }
    return true;
}

QString stripMysqlDelimiterDirectivesForWireExec(const QString &scriptSql) {
    const QStringList lines = scriptSql.split(QLatin1Char('\n'));
    QString activeDelim = QStringLiteral(";");
    QStringList outLines;
    static const QRegularExpression delimRe(
        QStringLiteral("^\\s*DELIMITER\\s+(\\S+)\\s*$"),
        QRegularExpression::CaseInsensitiveOption);
    for (QString line : lines) {
        const QString trimmed = line.trimmed();
        const auto m = delimRe.match(trimmed);
        if (m.hasMatch()) {
            activeDelim = m.captured(1);
            continue;
        }
        if (activeDelim != QLatin1String(";") && trimmed.endsWith(activeDelim)) {
            const int cut = line.lastIndexOf(activeDelim);
            if (cut >= 0)
                line.replace(cut, activeDelim.size(), QLatin1Char(';'));
        }
        outLines.append(line);
    }
    return outLines.join(QLatin1Char('\n')).trimmed();
}

QString appendPostgresUniqueConstraintsToCreateTableDdl(
    const QString &createTableSql,
    const QVector<QPair<QString, QStringList>> &uniqueConstraints) {
    if (uniqueConstraints.isEmpty())
        return createTableSql;
    auto qPg = [](QString id) {
        id = id.trimmed();
        id.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + id + QLatin1Char('"');
    };
    QStringList clauses;
    for (const auto &uq : uniqueConstraints) {
        if (uq.second.isEmpty())
            continue;
        QStringList qCols;
        for (const QString &c : uq.second) {
            if (!c.trimmed().isEmpty())
                qCols << qPg(c);
        }
        if (qCols.isEmpty())
            continue;
        const QString cName = uq.first.trimmed();
        const QString clause = cName.isEmpty()
            ? QStringLiteral("UNIQUE (%1)").arg(qCols.join(QStringLiteral(", ")))
            : QStringLiteral("CONSTRAINT %1 UNIQUE (%2)").arg(qPg(cName), qCols.join(QStringLiteral(", ")));
        if (!createTableSql.contains(clause, Qt::CaseInsensitive))
            clauses << clause;
    }
    if (clauses.isEmpty())
        return createTableSql;
    const int closeIdx = createTableSql.lastIndexOf(QLatin1Char(')'));
    if (closeIdx < 0)
        return createTableSql;
    QString beforeClose = createTableSql.left(closeIdx).trimmed();
    const QString afterClose = createTableSql.mid(closeIdx);
    return beforeClose + QStringLiteral(",\n    ") + clauses.join(QStringLiteral(",\n    ")) +
           QLatin1Char('\n') + afterClose;
}

QString buildPostgresUniqueNullsDistinctClause(const QString &constraintName,
                                               const QStringList &columns,
                                               bool nullsNotDistinct) {
    if (columns.isEmpty())
        return {};
    auto qPg = [](QString id) {
        id = id.trimmed();
        id.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + id + QLatin1Char('"');
    };
    QStringList qCols;
    for (const QString &c : columns) {
        if (!c.trimmed().isEmpty())
            qCols << qPg(c);
    }
    if (qCols.isEmpty())
        return {};
    const QString nullsClause = nullsNotDistinct ? QStringLiteral(" NULLS NOT DISTINCT") : QString();
    const QString cName = constraintName.trimmed();
    if (cName.isEmpty())
        return QStringLiteral("UNIQUE%1 (%2)").arg(nullsClause, qCols.join(QStringLiteral(", ")));
    return QStringLiteral("CONSTRAINT %1 UNIQUE%2 (%3)").arg(qPg(cName), nullsClause, qCols.join(QStringLiteral(", ")));
}

QString buildDropForeignKeyDdl(DatabaseKind kind,
                               const QString &schema,
                               const QString &tableName,
                               const QString &constraintName) {
    QString tbl = tableName.trimmed();
    QString fk = constraintName.trimmed();
    if (tbl.isEmpty() || fk.isEmpty() || schema.contains(QChar::Null) ||
        tbl.contains(QChar::Null) || fk.contains(QChar::Null))
        return {};
    if (kind == DatabaseKind::MySQL || kind == DatabaseKind::MariaDB ||
        kind == DatabaseKind::PolarDbMySql || kind == DatabaseKind::PolarDbX) {
        auto qMy = [](QString id) {
            id = id.trimmed();
            id.replace(QLatin1Char('`'), QStringLiteral("``"));
            return QLatin1Char('`') + id + QLatin1Char('`');
        };
        const QString target = schema.trimmed().isEmpty() ? qMy(tbl) : (qMy(schema) + QLatin1Char('.') + qMy(tbl));
        return QStringLiteral("ALTER TABLE %1 DROP FOREIGN KEY %2;").arg(target, qMy(fk));
    }
    if (kind == DatabaseKind::SQLServer) {
        auto qMs = [](QString id) {
            id = id.trimmed();
            id.replace(QLatin1Char(']'), QStringLiteral("]]"));
            return QLatin1Char('[') + id + QLatin1Char(']');
        };
        const QString target = schema.trimmed().isEmpty() ? qMs(tbl) : (qMs(schema) + QLatin1Char('.') + qMs(tbl));
        return QStringLiteral("ALTER TABLE %1 DROP CONSTRAINT %2;").arg(target, qMs(fk));
    }
    auto qStd = [](QString id) {
        id = id.trimmed();
        id.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + id + QLatin1Char('"');
    };
    const QString target = schema.trimmed().isEmpty() ? qStd(tbl) : (qStd(schema) + QLatin1Char('.') + qStd(tbl));
    return QStringLiteral("ALTER TABLE %1 DROP CONSTRAINT %2;").arg(target, qStd(fk));
}

QString buildPostgresDropIndexOrConstraintDdl(const QString &schema,
                                              const QString &tableName,
                                              const QString &objectName,
                                              bool isConstraintBacked) {
    auto qPg = [](QString id) {
        id = id.trimmed();
        id.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + id + QLatin1Char('"');
    };
    const QString obj = objectName.trimmed();
    if (obj.isEmpty() || schema.contains(QChar::Null) || obj.contains(QChar::Null))
        return {};
    const QString sc = schema.trimmed();
    if (isConstraintBacked) {
        const QString tbl = tableName.trimmed();
        if (tbl.isEmpty())
            return {};
        const QString target = sc.isEmpty() ? qPg(tbl) : (qPg(sc) + QLatin1Char('.') + qPg(tbl));
        return QStringLiteral("ALTER TABLE %1 DROP CONSTRAINT %2;").arg(target, qPg(obj));
    }
    const QString targetObj = sc.isEmpty() ? qPg(obj) : (qPg(sc) + QLatin1Char('.') + qPg(obj));
    return QStringLiteral("DROP INDEX %1;").arg(targetObj);
}

QString buildMariaDbVersionAwareColumnsCatalogSql(const QString &schema,
                                                  const QString &tableName,
                                                  int majorVersion,
                                                  int minorVersion,
                                                  int patchVersion) {
    QString s = schema.trimmed();
    QString t = tableName.trimmed();
    if (s.isEmpty() || t.isEmpty() || s.contains(QChar::Null) || t.contains(QChar::Null))
        return {};
    s.replace(QLatin1Char('\''), QStringLiteral("''"));
    t.replace(QLatin1Char('\''), QStringLiteral("''"));
    const int verTuple = majorVersion * 10000 + minorVersion * 100 + patchVersion;
    const bool supportsGenExpr = (verTuple >= 100205);
    const QString genExprSelect = supportsGenExpr
        ? QStringLiteral("GENERATION_EXPRESSION")
        : QStringLiteral("'' AS GENERATION_EXPRESSION");
    return QStringLiteral(
               "SELECT COLUMN_NAME, COLUMN_TYPE, IS_NULLABLE, COLUMN_DEFAULT, EXTRA, %1, COLUMN_COMMENT "
               "FROM information_schema.COLUMNS "
               "WHERE TABLE_SCHEMA = '%2' AND TABLE_NAME = '%3' "
               "ORDER BY ORDINAL_POSITION;")
        .arg(genExprSelect, s, t);
}

QString buildSqlServerAlterColumnDdl(const QString &schema,
                                     const QString &tableName,
                                     const QString &columnName,
                                     const QString &dataType,
                                     bool nullable) {
    auto qMs = [](QString id) {
        id = id.trimmed();
        id.replace(QLatin1Char(']'), QStringLiteral("]]"));
        return QLatin1Char('[') + id + QLatin1Char(']');
    };
    const QString tbl = tableName.trimmed();
    const QString col = columnName.trimmed();
    const QString dt = dataType.trimmed();
    if (tbl.isEmpty() || col.isEmpty() || dt.isEmpty())
        return {};
    const QString sc = schema.trimmed().isEmpty() ? QStringLiteral("dbo") : schema.trimmed();
    return QStringLiteral("ALTER TABLE %1.%2 ALTER COLUMN %3 %4 %5;")
        .arg(qMs(sc), qMs(tbl), qMs(col), dt,
             nullable ? QStringLiteral("NULL") : QStringLiteral("NOT NULL"));
}

QString rewriteCreateTableDdlTargetSchema(const QString &createTableDdl,
                                          const QString &targetSchema,
                                          DatabaseKind kind) {
    const QString tgt = targetSchema.trimmed();
    if (tgt.isEmpty() || createTableDdl.trimmed().isEmpty())
        return createTableDdl;
    QString quotedTarget;
    if (kind == DatabaseKind::MySQL || kind == DatabaseKind::MariaDB ||
        kind == DatabaseKind::PolarDbMySql || kind == DatabaseKind::PolarDbX) {
        QString t = tgt;
        t.replace(QLatin1Char('`'), QStringLiteral("``"));
        quotedTarget = QLatin1Char('`') + t + QLatin1Char('`');
    } else if (kind == DatabaseKind::SQLServer) {
        QString t = tgt;
        t.replace(QLatin1Char(']'), QStringLiteral("]]"));
        quotedTarget = QLatin1Char('[') + t + QLatin1Char(']');
    } else {
        QString t = tgt;
        t.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        quotedTarget = QLatin1Char('"') + t + QLatin1Char('"');
    }

    QString out = createTableDdl;
    static const QRegularExpression createHeadRe(
        QStringLiteral("^(\\s*CREATE\\s+(?:OR\\s+REPLACE\\s+)?TABLE\\s+(?:IF\\s+NOT\\s+EXISTS\\s+)?)"
                       "(?:`[^`]+`|\\[[^\\]]+\\]|\"[^\"]+\"|[A-Za-z_][A-Za-z0-9_$]*)\\.(\\S+)"),
        QRegularExpression::CaseInsensitiveOption);
    if (createHeadRe.match(out).hasMatch()) {
        out.replace(createHeadRe, QStringLiteral("\\1") + quotedTarget + QStringLiteral(".\\2"));
    }
    return out;
}

QString buildCompositeIndexCreateDdl(DatabaseKind kind,
                                     const QString &schema,
                                     const QString &tableName,
                                     const QString &indexName,
                                     const QStringList &columns,
                                     bool unique,
                                     const QString &pgMethod) {
    if (tableName.trimmed().isEmpty() || indexName.trimmed().isEmpty() || columns.isEmpty())
        return {};
    auto qId = [kind](QString id) {
        id = id.trimmed();
        if (kind == DatabaseKind::MySQL || kind == DatabaseKind::MariaDB ||
            kind == DatabaseKind::PolarDbMySql || kind == DatabaseKind::PolarDbX) {
            id.replace(QLatin1Char('`'), QStringLiteral("``"));
            return QLatin1Char('`') + id + QLatin1Char('`');
        }
        if (kind == DatabaseKind::SQLServer) {
            id.replace(QLatin1Char(']'), QStringLiteral("]]"));
            return QLatin1Char('[') + id + QLatin1Char(']');
        }
        id.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + id + QLatin1Char('"');
    };
    QStringList qCols;
    for (const QString &c : columns) {
        if (!c.trimmed().isEmpty())
            qCols << qId(c);
    }
    if (qCols.isEmpty())
        return {};

    const QString target = schema.trimmed().isEmpty()
        ? qId(tableName)
        : (qId(schema) + QLatin1Char('.') + qId(tableName));
    const QString uniq = unique ? QStringLiteral("UNIQUE ") : QString();
    const QString method = pgMethod.trimmed().toLower();
    if ((kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::TimescaleDb ||
         kind == DatabaseKind::Kingbase || kind == DatabaseKind::OpenGauss) &&
        (method == QLatin1String("btree") || method == QLatin1String("hash") ||
         method == QLatin1String("gin") || method == QLatin1String("gist") ||
         method == QLatin1String("brin") || method == QLatin1String("spgist"))) {
        return QStringLiteral("CREATE %1INDEX %2 ON %3 USING %4 (%5);")
            .arg(uniq, qId(indexName), target, method, qCols.join(QStringLiteral(", ")));
    }
    return QStringLiteral("CREATE %1INDEX %2 ON %3 (%4);")
        .arg(uniq, qId(indexName), target, qCols.join(QStringLiteral(", ")));
}

QStringList extractSqliteCheckConstraintsFromDdl(const QString &createTableSql) {
    QStringList checks;
    static const QRegularExpression checkStartRe(QStringLiteral("\\bCHECK\\s*\\("), QRegularExpression::CaseInsensitiveOption);
    auto it = checkStartRe.globalMatch(createTableSql);
    while (it.hasNext()) {
        const auto m = it.next();
        const int openPos = m.capturedEnd() - 1;
        int depth = 0;
        bool inSingle = false;
        for (int i = openPos; i < createTableSql.size(); ++i) {
            const QChar ch = createTableSql.at(i);
            if (ch == QLatin1Char('\'')) {
                inSingle = !inSingle;
            } else if (!inSingle) {
                if (ch == QLatin1Char('(')) ++depth;
                else if (ch == QLatin1Char(')')) {
                    --depth;
                    if (depth == 0) {
                        const QString expr = createTableSql.mid(openPos + 1, i - (openPos + 1)).trimmed();
                        if (!expr.isEmpty())
                            checks.append(expr);
                        break;
                    }
                }
            }
        }
    }
    return checks;
}

QString buildTableIndexSizesCatalogSql(DatabaseKind kind,
                                       const QString &schema,
                                       const QString &tableName) {
    QString sc = schema.trimmed();
    QString tbl = tableName.trimmed();
    if (tbl.isEmpty() || sc.contains(QChar::Null) || tbl.contains(QChar::Null))
        return {};
    sc.replace(QLatin1Char('\''), QStringLiteral("''"));
    tbl.replace(QLatin1Char('\''), QStringLiteral("''"));
    if (kind == DatabaseKind::MySQL || kind == DatabaseKind::MariaDB ||
        kind == DatabaseKind::PolarDbMySql || kind == DatabaseKind::PolarDbX) {
        return QStringLiteral(
            "SELECT index_name, stat_value * @@innodb_page_size AS index_bytes "
            "FROM mysql.innodb_index_stats "
            "WHERE database_name = '%1' AND table_name = '%2' AND stat_name = 'size' "
            "ORDER BY index_name;")
            .arg(sc, tbl);
    }
    const QString pgSc = sc.isEmpty() ? QStringLiteral("public") : sc;
    return QStringLiteral(
        "SELECT idx.relname AS index_name, pg_catalog.pg_relation_size(idx.oid) AS index_bytes "
        "FROM pg_catalog.pg_index ix "
        "JOIN pg_catalog.pg_class tbl ON tbl.oid = ix.indrelid "
        "JOIN pg_catalog.pg_namespace nsp ON nsp.oid = tbl.relnamespace "
        "JOIN pg_catalog.pg_class idx ON idx.oid = ix.indexrelid "
        "WHERE nsp.nspname = '%1' AND tbl.relname = '%2' "
        "ORDER BY idx.relname;")
        .arg(pgSc, tbl);
}

QString buildPostgresMergeIntoSql(const QString &targetTable,
                                  const QString &targetAlias,
                                  const QString &sourceSql,
                                  const QString &sourceAlias,
                                  const QString &onCondition,
                                  const QStringList &updateAssignments) {
    const QString tbl = targetTable.trimmed();
    const QString tAlias = targetAlias.trimmed();
    const QString src = sourceSql.trimmed();
    const QString sAlias = sourceAlias.trimmed();
    const QString on = onCondition.trimmed();
    if (tbl.isEmpty() || tAlias.isEmpty() || src.isEmpty() || sAlias.isEmpty() || on.isEmpty() ||
        updateAssignments.isEmpty())
        return {};

    // In PostgreSQL MERGE SET clause, LHS column must NOT be prefixed by targetAlias
    QStringList sanitizedAssigns;
    const QString forbiddenPrefix = tAlias + QLatin1Char('.');
    for (const QString &assign : updateAssignments) {
        const int eqIdx = assign.indexOf(QLatin1Char('='));
        if (eqIdx <= 0)
            continue;
        QString lhs = assign.left(eqIdx).trimmed();
        const QString rhs = assign.mid(eqIdx + 1).trimmed();
        if (lhs.startsWith(forbiddenPrefix, Qt::CaseInsensitive))
            lhs = lhs.mid(forbiddenPrefix.size()).trimmed();
        sanitizedAssigns << QStringLiteral("%1 = %2").arg(lhs, rhs);
    }
    if (sanitizedAssigns.isEmpty())
        return {};
    return QStringLiteral("MERGE INTO %1 AS %2 USING (%3) AS %4 ON (%5) WHEN MATCHED THEN UPDATE SET %6;")
        .arg(tbl, tAlias, src, sAlias, on, sanitizedAssigns.join(QStringLiteral(", ")));
}

QString formatColumnDefaultValueDdl(DatabaseKind kind,
                                    const QString &columnType,
                                    const QString &rawDefault) {
    Q_UNUSED(kind);
    const QString d = rawDefault.trimmed();
    if (d.isEmpty())
        return {};
    if (d.compare(QLatin1String("NULL"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("NULL");
    if ((d.startsWith(QLatin1Char('\'')) && d.endsWith(QLatin1Char('\''))) ||
        d.endsWith(QLatin1Char(')')))
        return d;
    static const QRegularExpression funcOrKwRe(
        QStringLiteral("^(?:CURRENT_TIMESTAMP|CURRENT_DATE|CURRENT_TIME|LOCALTIMESTAMP|TRUE|FALSE|SYSDATE|SYSTIMESTAMP|NEWID\\(\\)|GETDATE\\(\\))$"),
        QRegularExpression::CaseInsensitiveOption);
    if (funcOrKwRe.match(d).hasMatch())
        return d.toUpper();
    static const QRegularExpression numericRe(QStringLiteral("^[+-]?(?:\\d+(?:\\.\\d+)?|\\.\\d+)$"));
    if (numericRe.match(d).hasMatch())
        return d;
    const QString ct = columnType.trimmed().toLower();
    if (ct.contains(QLatin1String("int")) || ct.contains(QLatin1String("decimal")) ||
        ct.contains(QLatin1String("numeric")) || ct.contains(QLatin1String("bool")))
        return d;
    QString esc = d;
    esc.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + esc + QLatin1Char('\'');
}

QString buildObjectCommentDdl(DatabaseKind kind,
                              const QString &objectKind,
                              const QString &schema,
                              const QString &objectName,
                              const QString &comment) {
    const QString obj = objectName.trimmed();
    const QString objKind = objectKind.trimmed().toUpper();
    if (obj.isEmpty() || objKind.isEmpty() || obj.contains(QChar::Null) || comment.contains(QChar::Null))
        return {};
    QString escComment = comment;
    escComment.replace(QLatin1Char('\''), QStringLiteral("''"));

    if (kind == DatabaseKind::MySQL || kind == DatabaseKind::MariaDB ||
        kind == DatabaseKind::PolarDbMySql || kind == DatabaseKind::PolarDbX) {
        auto qMy = [](QString id) {
            id = id.trimmed();
            id.replace(QLatin1Char('`'), QStringLiteral("``"));
            return QLatin1Char('`') + id + QLatin1Char('`');
        };
        const QString target = schema.trimmed().isEmpty() ? qMy(obj) : (qMy(schema) + QLatin1Char('.') + qMy(obj));
        return QStringLiteral("ALTER TABLE %1 COMMENT = '%2';").arg(target, escComment);
    }
    if (kind == DatabaseKind::SQLServer) {
        QString sc = schema.trimmed().isEmpty() ? QStringLiteral("dbo") : schema.trimmed();
        QString t = obj;
        sc.replace(QLatin1Char('\''), QStringLiteral("''"));
        t.replace(QLatin1Char('\''), QStringLiteral("''"));
        return QStringLiteral(
            "EXEC sys.sp_addextendedproperty @name=N'MS_Description', @value=N'%1', "
            "@level0type=N'SCHEMA', @level0name=N'%2', @level1type=N'%3', @level1name=N'%4';")
            .arg(escComment, sc, objKind, t);
    }
    auto qStd = [](QString id) {
        id = id.trimmed();
        id.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + id + QLatin1Char('"');
    };
    const QString target = schema.trimmed().isEmpty() ? qStd(obj) : (qStd(schema) + QLatin1Char('.') + qStd(obj));
    return QStringLiteral("COMMENT ON %1 %2 IS '%3';").arg(objKind, target, escComment);
}

QString buildPostgresRenameConstraintDdl(const QString &schema,
                                         const QString &tableName,
                                         const QString &oldConstraintName,
                                         const QString &newConstraintName) {
    auto qPg = [](QString id) {
        id = id.trimmed();
        id.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + id + QLatin1Char('"');
    };
    const QString tbl = tableName.trimmed();
    const QString oldN = oldConstraintName.trimmed();
    const QString newN = newConstraintName.trimmed();
    if (tbl.isEmpty() || oldN.isEmpty() || newN.isEmpty())
        return {};
    const QString sc = schema.trimmed().isEmpty() ? QStringLiteral("public") : schema.trimmed();
    return QStringLiteral("ALTER TABLE %1.%2 RENAME CONSTRAINT %3 TO %4;")
        .arg(qPg(sc), qPg(tbl), qPg(oldN), qPg(newN));
}

QString formatMySqlGeneratedColumnExpression(const QString &rawExpression, bool stored) {
    QString expr = rawExpression.trimmed();
    if (expr.isEmpty() || expr.contains(QChar::Null))
        return {};
    // Strip redundant outer wrapping parentheses while keeping inner string literals & backslash escapes intact.
    while (expr.size() >= 2 && expr.startsWith(QLatin1Char('(')) && expr.endsWith(QLatin1Char(')'))) {
        int depth = 0;
        bool inSingle = false;
        bool escaped = false;
        bool wrapsWhole = true;
        for (int i = 0; i < expr.size(); ++i) {
            const QChar ch = expr.at(i);
            if (escaped) {
                escaped = false;
                continue;
            }
            if (inSingle && ch == QLatin1Char('\\')) {
                escaped = true;
                continue;
            }
            if (ch == QLatin1Char('\'')) {
                inSingle = !inSingle;
                continue;
            }
            if (inSingle)
                continue;
            if (ch == QLatin1Char('('))
                ++depth;
            else if (ch == QLatin1Char(')')) {
                --depth;
                if (depth == 0 && i < expr.size() - 1) {
                    wrapsWhole = false;
                    break;
                }
            }
        }
        if (!wrapsWhole || depth != 0)
            break;
        expr = expr.mid(1, expr.size() - 2).trimmed();
    }
    return QStringLiteral("GENERATED ALWAYS AS (%1) %2")
        .arg(expr, stored ? QStringLiteral("STORED") : QStringLiteral("VIRTUAL"));
}

QString normalizeMySqlCheckConstraintExpression(const QString &rawCheckExpr) {
    QString s = rawCheckExpr.trimmed();
    if (s.isEmpty())
        return {};
    static const QRegularExpression introducerRe(
        QStringLiteral("_(?:utf8mb4|utf8mb3|utf8|latin1|ascii|binary|utf16|utf32)(?=')"),
        QRegularExpression::CaseInsensitiveOption);
    s.replace(introducerRe, QString());
    return s;
}

QString formatFloatDefaultLiteralExact(const QString &rawDefault) {
    const QString s = rawDefault.trimmed();
    if (s.isEmpty() || s.contains(QChar::Null))
        return {};
    // Preserve full textual precision (no 6-digit printf truncation).
    if (s.startsWith(QLatin1Char('(')) && s.endsWith(QLatin1Char(')'))) {
        const QString inner = s.mid(1, s.size() - 2).trimmed();
        bool ok = false;
        (void)inner.toDouble(&ok);
        if (ok)
            return inner;
    }
    return s;
}

QString buildChineseRdbmsAlterColumnSql(DatabaseKind kind,
                                      const QString &schema,
                                      const QString &tableName,
                                      const QString &columnName,
                                      const QString &newTypeExpr,
                                      bool nullable,
                                      const QString &defaultExpr) {
    const QString tbl = tableName.trimmed();
    const QString col = columnName.trimmed();
    const QString tp = newTypeExpr.trimmed();
    if (tbl.isEmpty() || col.isEmpty() || tp.isEmpty() ||
        tbl.contains(QChar::Null) || col.contains(QChar::Null) || tp.contains(QLatin1Char(';')))
        return {};
    const QString qDouble = [](const QString &id) {
        QString t = id.trimmed();
        t.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QStringLiteral("\"%1\"").arg(t);
    }(col);
    auto quoteDouble = [](QString id) {
        id = id.trimmed();
        id.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QStringLiteral("\"%1\"").arg(id);
    };
    const QString targetTable = schema.trimmed().isEmpty()
        ? quoteDouble(tbl)
        : QStringLiteral("%1.%2").arg(quoteDouble(schema), quoteDouble(tbl));
    if (kind == DatabaseKind::Dameng) {
        QString def = defaultExpr.trimmed();
        const QString defClause = def.isEmpty() ? QString() : QStringLiteral(" DEFAULT %1").arg(def);
        return QStringLiteral("ALTER TABLE %1 MODIFY (%2 %3%4 %5);")
            .arg(targetTable, qDouble, tp, defClause,
                 nullable ? QStringLiteral("NULL") : QStringLiteral("NOT NULL"));
    }
    QStringList stmts;
    stmts << QStringLiteral("ALTER TABLE %1 ALTER COLUMN %2 TYPE %3;").arg(targetTable, qDouble, tp);
    stmts << QStringLiteral("ALTER TABLE %1 ALTER COLUMN %2 %3;")
                 .arg(targetTable, qDouble,
                      nullable ? QStringLiteral("DROP NOT NULL") : QStringLiteral("SET NOT NULL"));
    if (!defaultExpr.trimmed().isEmpty()) {
        stmts << QStringLiteral("ALTER TABLE %1 ALTER COLUMN %2 SET DEFAULT %3;")
                     .arg(targetTable, qDouble, defaultExpr.trimmed());
    }
    return stmts.join(QLatin1Char('\n'));
}

QStringList parseDorisMultiColumnUniqueKey(const QString &createTableDdl) {
    QStringList cols;
    static const QRegularExpression ukRe(
        QStringLiteral("\\bUNIQUE\\s+KEY\\s*\\(([^)]+)\\)"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = ukRe.match(createTableDdl);
    if (!m.hasMatch())
        return cols;
    for (QString part : m.captured(1).split(QLatin1Char(','), Qt::SkipEmptyParts)) {
        part = part.trimmed();
        if (part.startsWith(QLatin1Char('`')) && part.endsWith(QLatin1Char('`')) && part.size() >= 2)
            part = part.mid(1, part.size() - 2);
        else if (part.startsWith(QLatin1Char('"')) && part.endsWith(QLatin1Char('"')) && part.size() >= 2)
            part = part.mid(1, part.size() - 2);
        if (!part.isEmpty())
            cols << part;
    }
    return cols;
}

QVector<SqliteInlineForeignKey> parseSqliteShorthandForeignKeys(const QString &createTableSql) {
    QVector<SqliteInlineForeignKey> out;
    static const QRegularExpression fkRe(
        QStringLiteral("[`\"\\[]?([A-Za-z0-9_]+)[`\"\\]]?\\s+[A-Za-z0-9_()\\s]+?\\bREFERENCES\\s+[`\"\\[]?([A-Za-z0-9_]+)[`\"\\]]?(?:\\s*\\(\\s*[`\"\\[]?([A-Za-z0-9_]+)[`\"\\]]?\\s*\\))?"),
        QRegularExpression::CaseInsensitiveOption);
    auto it = fkRe.globalMatch(createTableSql);
    while (it.hasNext()) {
        const auto m = it.next();
        const QString col = m.captured(1).trimmed();
        const QString refTbl = m.captured(2).trimmed();
        if (col.compare(QLatin1String("KEY"), Qt::CaseInsensitive) == 0 ||
            col.compare(QLatin1String("FOREIGN"), Qt::CaseInsensitive) == 0) {
            continue;
        }
        SqliteInlineForeignKey fk;
        fk.columnName = col;
        fk.referencedTable = refTbl;
        fk.referencedColumn = m.captured(3).trimmed();
        out.append(fk);
    }
    return out;
}

QString buildSqlServerDropForeignKeySql(const QString &schema,
                                        const QString &tableName,
                                        const QString &fkConstraintName) {
    QString tbl = tableName.trimmed();
    QString fk = fkConstraintName.trimmed();
    if (tbl.isEmpty() || fk.isEmpty() || tbl.contains(QChar::Null) || fk.contains(QChar::Null))
        return {};
    auto qBr = [](QString id) {
        id.replace(QLatin1Char(']'), QStringLiteral("]]"));
        return QStringLiteral("[%1]").arg(id);
    };
    const QString sc = schema.trimmed().isEmpty() ? QStringLiteral("dbo") : schema.trimmed();
    return QStringLiteral("ALTER TABLE %1.%2 DROP CONSTRAINT %3;")
        .arg(qBr(sc), qBr(tbl), qBr(fk));
}

QString mapSqlServerTypeToMySql(const QString &mssqlType) {
    const QString t = mssqlType.trimmed().toLower();
    if (t.isEmpty())
        return QStringLiteral("TEXT");
    if (t.startsWith(QLatin1String("nvarchar(max)")) || t.startsWith(QLatin1String("varchar(max)")) ||
        t == QLatin1String("ntext") || t == QLatin1String("text"))
        return QStringLiteral("LONGTEXT");
    if (t.startsWith(QLatin1String("nvarchar(")) || t.startsWith(QLatin1String("nchar("))) {
        const QString inner = t.mid(t.indexOf(QLatin1Char('(')));
        return QStringLiteral("VARCHAR%1").arg(inner);
    }
    if (t == QLatin1String("uniqueidentifier"))
        return QStringLiteral("CHAR(36)");
    if (t.startsWith(QLatin1String("datetime2")) || t == QLatin1String("datetimeoffset"))
        return QStringLiteral("DATETIME(6)");
    if (t == QLatin1String("smalldatetime") || t == QLatin1String("datetime"))
        return QStringLiteral("DATETIME");
    if (t == QLatin1String("bit"))
        return QStringLiteral("TINYINT(1)");
    if (t == QLatin1String("varbinary(max)"))
        return QStringLiteral("LONGBLOB");
    return mssqlType.trimmed();
}

}
