#include "quesail/olap_workbench.hpp"
#include "quesail/i18n.hpp"
#include "quesail/database_tools.hpp"
#include "table_design_internal.hpp"
#include <QElapsedTimer>
#include <QRegularExpression>
#include <QSaveFile>
#include <QThread>
#include <QSet>
#include <cmath>
#include <limits>

namespace quesail {
namespace {
using K=DatabaseKind;
using O=TableObjectKind;
using design::fail;

QString ident(const QString& name,K kind) {
    design::name(name);
    return quoteIdentifier(name,kind);
}

QString storageLayout(const TableDefinition& table,K kind) {
    const auto model=table.node.tableProperties.value("olapKeyModel").toString().toUpper();
    if (model.isEmpty()) return kind==K::StarRocks?"PRIMARY":"UNIQUE";
    if (model=="UNIQUE" || model=="DUPLICATE" || (kind==K::StarRocks && model=="PRIMARY")) return model;
    fail("请选择当前存储引擎支持的键模型。");
}

QString field(const TableColumn& column,K kind) {
    if (column.autoIncrement || !column.generatedExpression.isEmpty() || !column.collation.isEmpty())
        fail("高级字段属性请使用原生 SQL。");
    const auto type=column.type.simplified();
    const auto tokens=design::tokens(type,kind);
    if (tokens.isEmpty() || tokens.front().kind!=sql::TokenKind::Word)
        fail("请填写字段类型。");
    static const QSet<QString> modifiers{"DEFAULT","NULL","NOT","KEY","COMMENT","COLLATE","AS","AUTO_INCREMENT","FIRST","AFTER","USING"};
    int depth=0;
    for (const auto& token:tokens) {
        if (token.kind==sql::TokenKind::Comment || (!depth && modifiers.contains(token.text.toUpper())))
            fail("类型栏仅填写字段类型。");
        if (token.kind!=sql::TokenKind::Symbol) continue;
        if (token.text=="(" || token.text=="<") ++depth;
        else if (token.text==")" || token.text==">") --depth;
        else if (token.text==">>") depth-=2;
        else if (!depth || (token.text!="," && token.text!=":")) fail("字段类型格式无效。");
        if (depth<0) fail("字段类型括号不匹配。");
    }
    if (depth) fail("字段类型格式未闭合。");
    auto sql=ident(column.name,kind)+" "+type+(column.nullable?" NULL":" NOT NULL");
    if (!column.defaultExpression.trimmed().isEmpty()) {
        design::expression(column.defaultExpression,kind);
        sql+=" DEFAULT "+column.defaultExpression;
    }
    if (!column.comment.isEmpty()) sql+=" COMMENT "+olapString(column.comment);
    return sql;
}

QStringList primaryColumns(const TableDefinition& table,K kind) {
    QMap<int,QString> keys;
    for (const auto& column:table.columns)
        if (column.primaryKey) {
            if (keys.contains(column.primaryKey)) fail("存储键顺序重复。");
            keys.insert(column.primaryKey,ident(column.name,kind));
        }
    return keys.values();
}

QString indexDefinition(const TableObject& index,const TableDefinition& table,K kind) {
    if (index.kind!=O::Index || index.unique || index.constraint) fail("此处只支持专用二级索引。");
    const auto method=index.method.trimmed().toUpper();
    const auto type=method.isEmpty() ? QString(kind==K::StarRocks?"BITMAP":"INVERTED") : method;
    const QStringList allowed=kind==K::StarRocks?QStringList{"BITMAP","GIN","NGRAMBF"}:QStringList{"INVERTED","BITMAP","NGRAM_BF"};
    if (!allowed.contains(type)) fail("该引擎不支持所选索引方法。");
    const auto columns=parseIdentifierList(index.expression,kind);
    if (columns.isEmpty() || columns.size()>1) fail("请选择一个索引字段。");
    if (std::none_of(table.columns.cbegin(),table.columns.cend(),[&](const auto& col){return col.name==columns.front();}))
        fail("索引字段不存在。");
    auto clause="INDEX "+ident(index.name,kind)+" ("+formatIdentifierList(columns,kind)+") USING "+type;
    if (!index.comment.isEmpty()) clause+=" COMMENT "+olapString(index.comment);
    return clause;
}

bool supportsDeclaredKeys(K kind) {
    return usesDorisOlapSql(kind);
}

QString constraintDefinition(const TableObject& object,const TableDefinition& table,K kind) {
    if ((!supportsDeclaredKeys(kind) && kind!=K::StarRocks) || object.kind!=O::ForeignKey)
        fail("此引擎不支持该约束。");
    const auto columns=object.columns.isEmpty() ? parseIdentifierList(object.expression,kind) : object.columns;
    if (columns.isEmpty() || columns.size()!=object.referenceColumns.size() || object.deferrable ||
        object.initiallyDeferred || object.onDelete!="NO ACTION" || object.onUpdate!="NO ACTION")
        fail("请选择对应的外键字段及引用字段。此约束仅供优化器使用。");
    for (const auto& name:columns)
        if (std::none_of(table.columns.cbegin(),table.columns.cend(),[&](const auto& col){return col.name==name;}))
            fail("外键字段不存在。");
    const auto scope=object.referenceSchema.isEmpty()?object.referenceDatabase:object.referenceSchema;
    const auto database=scope.isEmpty()?table.node.database:scope;
    if (kind==K::StarRocks) {
        static const QRegularExpression simple(R"(^[A-Za-z_][A-Za-z_0-9]*$)");
        const auto identifiers=columns+object.referenceColumns+QStringList{database,object.referenceTable};
        for (const auto& value:identifiers)
            if (!simple.match(value).hasMatch()) fail("StarRocks 外键属性需使用简单标识符。");
        return "("+columns.join(",")+") REFERENCES default_catalog."+database+"."+object.referenceTable+
            "("+object.referenceColumns.join(",")+")";
    }
    return "CONSTRAINT "+ident(object.name,kind)+" FOREIGN KEY ("+formatIdentifierList(columns,kind)+
        ") REFERENCES "+ident(database,kind)+"."+ident(object.referenceTable,kind)+
        " ("+formatIdentifierList(object.referenceColumns,kind)+")";
}

void readDeclaredKeys(Database& db,TableDefinition& table,const QString& relation,K kind,const Cancellation& cancel) {
    const auto result=design::read(db,"SHOW CONSTRAINTS FROM "+relation,cancel);
    const QRegularExpression syntax(R"(^FOREIGN KEY\s*\((.*?)\)\s+REFERENCES\s+(.+?)\s*\((.*?)\)\s*$)",
        QRegularExpression::CaseInsensitiveOption);
    for (const auto& row:result.rows) {
        const auto type=row.value(1).toString().toUpper();
        if (type!="FOREIGN KEY" && type!="FOREIGN_KEY") continue;
        TableObject object;
        object.kind=O::ForeignKey;
        object.name=object.originalName=row.value(0).toString();
        const auto definition=row.value(2).toString();
        const auto match=syntax.match(definition);
        const auto target=match.captured(2).split('.');
        if (!match.hasMatch() || target.size()<1 || target.size()>3 ||
            (target.size()==3 && design::unquote(target[0])!="internal")) {
            object.expression=definition;
            object.protectedReason="跨目录或专用外键请通过原生 SQL 管理。";
        } else {
            object.columns=parseIdentifierList(match.captured(1),kind);
            object.referenceColumns=parseIdentifierList(match.captured(3),kind);
            object.referenceTable=design::unquote(target.last());
            object.referenceSchema=target.size()>1 ? design::unquote(target[target.size()-2]) : table.node.database;
            object.expression=formatIdentifierList(object.columns,kind);
        }
        table.objects<<object;
    }
}

QString starRocksForeignKeys(const TableDefinition& table) {
    QStringList declarations;
    for (const auto& object:table.objects)
        if (object.kind==O::ForeignKey)
            declarations<<(object.protectedReason.isEmpty()?constraintDefinition(object,table,K::StarRocks):object.sql);
    return declarations.join(";");
}

void readStarRocksForeignKeys(TableDefinition& table) {
    static const QRegularExpression property(R"re(["']foreign_key_constraints["']\s*=\s*["']([^"']*)["'])re",
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression syntax(R"(^\s*\((.*?)\)\s+REFERENCES\s+([^ ()]+)\s*\((.*?)\)\s*$)",
        QRegularExpression::CaseInsensitiveOption);
    const auto entries=property.match(table.rawSql).captured(1).split(';',Qt::SkipEmptyParts);
    for (const auto& declaration:entries) {
        TableObject object;
        object.kind=O::ForeignKey;
        object.sql=declaration;
        object.name=object.originalName="FK_"+QString::number(table.objects.size()+1);
        const auto parsed=syntax.match(declaration);
        const auto target=parsed.captured(2).split('.');
        if (!parsed.hasMatch() || target.size()>3 || (target.size()==3 && target.first()!="default_catalog")) {
            object.expression=declaration;
            object.protectedReason="跨目录外键请通过原生 SQL 管理。";
        } else {
            object.columns=parseIdentifierList(parsed.captured(1),K::StarRocks);
            object.referenceColumns=parseIdentifierList(parsed.captured(3),K::StarRocks);
            object.referenceTable=design::unquote(target.last());
            object.referenceSchema=target.size()>1?design::unquote(target[target.size()-2]):table.node.database;
        }
        table.objects<<object;
    }
}

void nativeObjects(TableDefinition& table,K kind) {
    const auto tokens=design::tokens(table.rawSql,kind);
    int depth=0;
    for (qsizetype i=0;i+3<tokens.size();++i) {
        const auto& token=tokens[i];
        if (token.kind==sql::TokenKind::Symbol && token.text=="(") ++depth;
        if (token.kind==sql::TokenKind::Symbol && token.text==")") --depth;
        if (depth==1 && token.kind==sql::TokenKind::Word && token.text.toUpper()=="INDEX" && tokens[i+2].text=="(") {
            auto end=i+3;
            while (end<tokens.size() && tokens[end].text!=")") ++end;
            if (end>=tokens.size()) fail("服务器索引定义未闭合。");
            TableObject index;
            index.name=index.originalName=design::unquote(tokens[i+1].text);
            index.expression=design::slice(table.rawSql,tokens[i+2].end,tokens[end].begin);
            if (end+2<tokens.size() && tokens[end+1].text.toUpper()=="USING") {
                index.method=tokens[end+2].text.toUpper();
                end+=2;
            }
            if (end+2<tokens.size() && tokens[end+1].text.toUpper()=="COMMENT") {
                index.comment=design::unquote(tokens[end+2].text);
                end+=2;
            }
            if (end+1<tokens.size() && tokens[end+1].text!="," && tokens[end+1].text!=")")
                index.protectedReason="带独立索引参数的对象请通过原生 SQL 修改。";
            table.objects<<index;
        }
        if (!depth && token.kind==sql::TokenKind::Word && token.text.toUpper()=="COMMENT" &&
            tokens[i+1].kind==sql::TokenKind::String)
            table.comment=design::unquote(tokens[i+1].text);
        if (depth || i==0 || token.kind!=sql::TokenKind::Word || tokens[i+1].text.toUpper()!="KEY" || tokens[i+2].text!="(") continue;
        const auto model=token.text.toUpper();
        if (!QStringList{"DUPLICATE","UNIQUE","PRIMARY","AGGREGATE"}.contains(model)) continue;
        table.node.tableProperties["olapKeyModel"]=model;
        int rank=0;
        for (auto pos=i+3;pos<tokens.size() && tokens[pos].text!=")";++pos) {
            if (tokens[pos].text==",") continue;
            const auto name=design::unquote(tokens[pos].text);
            for (auto& column:table.columns)
                if (column.name==name) {
                    if (model=="UNIQUE" || model=="PRIMARY") column.primaryKey=++rank;
                    column.protectedReason="存储键需要通过原生迁移修改。";
                }
        }
    }
}
}

bool hasOlapWorkbench(K kind) {
    return isAnalyticalMySql(kind);
}

QString olapString(QString value) {
    if (value.contains(QChar::Null)) fail("SQL 字符串不能包含空字符。");
    value.replace('\\',"\\\\").replace('\'',"''");
    return "'"+value+"'";
}

QString olapName(const ConnectionProfile& p,const CatalogNode& node) {
    const auto database=node.database.isEmpty()?p.database:node.database;
    return (database.isEmpty()?QString{}:ident(database,p.driver)+".")+ident(node.object,p.driver);
}

QString olapValue(const QVariant& value,const QString& spelling) {
    if (!value.isValid() || value.isNull()) return "NULL";
    const auto type=spelling.trimmed().toUpper().section('(',0,0);
    if (QStringList{"ARRAY","MAP","STRUCT","BITMAP","HLL","QUANTILE_STATE","AGG_STATE"}.contains(type))
        fail(quesail::trText(QStringLiteral("此字段需要使用源库原生导出格式：%1")).arg(spelling));
    if (value.userType()==QMetaType::QByteArray) {
        if (type!="BINARY" && type!="VARBINARY") fail("此二进制字段不能生成可还原的标量 SQL。");
        return "UNHEX('"+QString::fromLatin1(value.toByteArray().toHex())+"')";
    }
    const auto text=value.toString();
    if (type=="BOOLEAN" || type=="BOOL") {
        if (QStringList{"true","1"}.contains(text.toLower())) return "TRUE";
        if (QStringList{"false","0"}.contains(text.toLower())) return "FALSE";
        fail("布尔值格式无效。");
    }
    static const QSet<QString> numeric{"INT","INTEGER","TINYINT","SMALLINT","BIGINT","LARGEINT","DECIMAL","DECIMALV2","DECIMALV3","DECIMAL32",
        "DECIMAL64","DECIMAL128","DECIMAL256","FLOAT","DOUBLE"};
    if (numeric.contains(type)) {
        if (!QRegularExpression(R"(^[+\-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+\-]?\d+)?$)").match(text).hasMatch())
            fail("数值格式无效。");
        return text;
    }
    return olapString(text);
}

TableDefinition readOlapTable(Database& db,const ConnectionProfile& p,const CatalogNode& node,const Cancellation& cancel,bool details) {
    TableDefinition table;
    table.node=node;
    if (table.node.database.isEmpty()) table.node.database=p.database;
    if (table.node.database.isEmpty())
        table.node.database=design::read(db,"SELECT DATABASE()",cancel).rows.value(0).value(0).toString();
    design::name(table.node.database);
    const auto name=olapName(p,table.node);
    const auto type=node.kind=="materializedView"?"MATERIALIZED VIEW ":node.kind=="view"?"VIEW ":"TABLE ";
    const auto ddl=design::read(db,"SHOW CREATE "+QString(type)+name,cancel);
    if (ddl.rows.size()!=1) fail("未读取到唯一对象定义。");
    table.rawSql=ddl.rows.front().value(1).toString();
    if (table.rawSql.isEmpty()) fail("服务器未返回完整对象定义。");
    const auto columns=design::read(db,"SHOW FULL COLUMNS FROM "+name,cancel);
    for (const auto& row:columns.rows) {
        TableColumn field;
        field.name=field.originalName=row.value(columns.columns.indexOf("Field")).toString();
        field.type=row.value(columns.columns.indexOf("Type")).toString();
        field.nullable=row.value(columns.columns.indexOf("Null")).toString().compare("YES",Qt::CaseInsensitive)==0;
        field.defaultExpression=row.value(columns.columns.indexOf("Default")).toString();
        if (!field.defaultExpression.isEmpty() && !QRegularExpression(R"(^[+\-]?\d+(?:\.\d+)?$)").match(field.defaultExpression).hasMatch()
            && !field.defaultExpression.startsWith("CURRENT_TIMESTAMP",Qt::CaseInsensitive))
            field.defaultExpression=olapString(field.defaultExpression);
        field.comment=row.value(columns.columns.indexOf("Comment")).toString();
        const auto extra=row.value(columns.columns.indexOf("Extra")).toString();
        if (!extra.isEmpty() && extra.compare("NONE",Qt::CaseInsensitive)!=0) {
            field.attributes=extra;
            field.protectedReason="此字段含存储引擎专用属性。";
        }
        if (field.name.isEmpty() || field.type.isEmpty()) fail("服务器字段目录不完整。");
        table.columns<<field;
    }
    if (table.columns.isEmpty()) fail("未读到字段目录。");
    const auto engine=QRegularExpression(R"(\bENGINE\s*=\s*([A-Za-z0-9_]+))",QRegularExpression::CaseInsensitiveOption).match(table.rawSql);
    table.engine=engine.captured(1).toUpper();
    if (node.kind=="table") {
        if (p.driver==K::SelectDb) {
            static const QRegularExpression vault(R"re(["']storage_vault_name["']\s*=\s*["']([^"']+)["'])re",
                QRegularExpression::CaseInsensitiveOption);
            table.tablespace=vault.match(table.rawSql).captured(1);
        }
        if (!QRegularExpression(R"(^\s*CREATE\s+(?:(?:EXTERNAL|TEMPORARY)\s+)?TABLE\b)",
            QRegularExpression::CaseInsensitiveOption).match(table.rawSql).hasMatch())
            fail("请从对应的对象目录打开此对象。");
        nativeObjects(table,p.driver);
        if (details && table.engine=="OLAP") {
            if (supportsDeclaredKeys(p.driver)) readDeclaredKeys(db,table,name,p.driver,cancel);
            if (p.driver==K::StarRocks) readStarRocksForeignKeys(table);
        }
    }
    if (!details) table.objects.clear();
    table.detailsLoaded=details;
    table.exists=true;
    return table;
}

QStringList olapTableChanges(const ConnectionProfile& p,const TableDefinition& before,const TableDefinition& after) {
    const auto kind=p.driver;
    if (after.node.kind!="table" || after.columns.isEmpty() || isSystemCatalogNode(kind,after.node))
        fail("请选择用户数据库并填写表及字段。");
    const auto name=olapName(p,after.node);
    const auto alter="ALTER TABLE "+name+" ";
    const auto keys=primaryColumns(after,kind);
    QSet<QString> fields,origins;
    for (const auto& col:after.columns) {
        if (fields.contains(col.name)) fail("字段名不能重复。");
        fields.insert(col.name);
        if (!col.originalName.isEmpty()) {
            if (origins.contains(col.originalName) || std::none_of(before.columns.cbegin(),before.columns.cend(),
                [&](const auto& source){return source.name==col.originalName;})) fail("请重新读取表字段。");
            origins.insert(col.originalName);
        }
    }
    if (!before.exists) {
        const auto model=storageLayout(after,kind);
        auto distribution=keys;
        if (distribution.isEmpty()) distribution<<ident(after.columns.front().name,kind);
        for (qsizetype i=0;i<keys.size();++i)
            if (keys[i]!=ident(after.columns[i].name,kind) || after.columns[i].nullable)
                fail("请将排序键放在最前，按顺序设置，并设为非空。");
        QStringList columns;
        for (const auto& col:after.columns) columns<<field(col,kind);
        QStringList constraints;
        for (const auto& object:after.objects) {
            if (object.kind!=O::ForeignKey) columns<<indexDefinition(object,after,kind);
            else if (kind!=K::StarRocks) constraints<<alter+"ADD "+constraintDefinition(object,after,kind);
        }
        auto sql="CREATE TABLE "+name+" (\n    "+columns.join(",\n    ")+"\n) ENGINE=OLAP\n"+
            (keys.isEmpty()?QString("DUPLICATE"):model)+" KEY ("+distribution.join(", ")+")";
        if (!after.comment.isEmpty()) sql+="\nCOMMENT "+olapString(after.comment);
        sql+="\nDISTRIBUTED BY HASH ("+distribution.join(", ")+")";
        if (kind==K::StarRocks) {
            const auto keys=starRocksForeignKeys(after);
            if (!keys.isEmpty()) sql+="\nPROPERTIES (\"foreign_key_constraints\" = "+olapString(keys)+")";
        }
        if (kind==K::SelectDb && !after.tablespace.isEmpty())
            sql+="\nPROPERTIES (\"storage_vault_name\" = "+olapString(after.tablespace)+")";
        constraints.prepend(sql);
        return constraints;
    }
    if (kind==K::SelectDb && before.tablespace!=after.tablespace)
        fail("已有表的 Storage Vault 需要通过原生迁移流程调整。");
    if (before.engine!="OLAP" || name!=olapName(p,before.node) || primaryColumns(before,kind)!=keys)
        fail("已有 OLAP 表的键模型、分布和表名需要单独迁移。");
    if (before.node.tableProperties.value("olapKeyModel").toString()=="AGGREGATE")
        fail("聚合模型字段变更需要配置原生聚合语义。");
    QStringList statements;
    for (const auto& original:before.objects) {
        const auto next=std::find_if(after.objects.cbegin(),after.objects.cend(),
            [&](const auto& item){return item.originalName==original.name;});
        if (next!=after.objects.cend() && *next==original) continue;
        if (!original.protectedReason.isEmpty()) fail(original.protectedReason);
        if (kind==K::StarRocks && original.kind==O::ForeignKey) continue;
        statements<<alter+(original.kind==O::ForeignKey?"DROP CONSTRAINT ":"DROP INDEX ")+ident(original.name,kind);
    }
    for (const auto& original:before.columns) {
        const auto next=std::find_if(after.columns.cbegin(),after.columns.cend(),
            [&](const auto& col){return col.originalName==original.name;});
        if (next!=after.columns.cend() && *next==original) continue;
        if (!original.protectedReason.isEmpty()) fail(original.protectedReason);
        if (next==after.columns.cend()) statements<<alter+"DROP COLUMN "+ident(original.name,kind);
        else {
            if (next->name!=original.name)
                statements<<alter+"RENAME COLUMN "+ident(original.name,kind)+" "+ident(next->name,kind);
            auto renamed=original;
            renamed.name=next->name;
            if (renamed!=*next) statements<<alter+"MODIFY COLUMN "+field(*next,kind);
        }
    }
    for (const auto& col:after.columns)
        if (col.originalName.isEmpty()) statements<<alter+"ADD COLUMN "+field(col,kind);
    for (const auto& index:after.objects) {
        if (kind==K::StarRocks && index.kind==O::ForeignKey) continue;
        const auto old=std::find_if(before.objects.cbegin(),before.objects.cend(),[&](const auto& i){return i.name==index.originalName;});
        if (old==before.objects.cend() || *old!=index)
            statements<<alter+"ADD "+(index.kind==O::ForeignKey?constraintDefinition(index,after,kind):indexDefinition(index,after,kind));
    }
    if (kind==K::StarRocks) {
        const auto keys=starRocksForeignKeys(after);
        if (keys!=starRocksForeignKeys(before))
            statements<<alter+"SET (\"foreign_key_constraints\" = "+olapString(keys)+")";
    }
    if (before.comment!=after.comment)
        statements<<alter+(kind==K::StarRocks?"COMMENT = ":"MODIFY COMMENT ")+olapString(after.comment);
    return statements;
}

bool isOlapColumnChange(const ConnectionProfile& p,const CatalogNode& node,const QString& sql) {
    if (!hasOlapWorkbench(p.driver)) return false;
    const auto prefix="ALTER TABLE "+olapName(p,node)+" ";
    if (!sql.startsWith(prefix)) return false;
    const auto command=sql.mid(prefix.size());
    return command.startsWith("ADD COLUMN ") || command.startsWith("DROP COLUMN ") ||
        command.startsWith("MODIFY COLUMN ");
}

namespace {
struct ColumnChangeJob {
    QString id,state,message;
};

ColumnChangeJob olapColumnJob(Database& db,const ConnectionProfile& p,const CatalogNode& node,const Cancellation& cancel) {
    const auto result=design::read(db,"SHOW ALTER TABLE COLUMN FROM "+ident(node.database,p.driver)+
        " WHERE TableName = "+olapString(node.object)+" ORDER BY CreateTime DESC LIMIT 1",cancel);
    if (result.rows.isEmpty()) return {};
    const auto& row=result.rows.front();
    const auto column=[&](const QString& name) {
        for (qsizetype i=0;i<result.columns.size();++i)
            if (result.columns[i].compare(name,Qt::CaseInsensitive)==0) return row.value(i).toString();
        return QString{};
    };
    const ColumnChangeJob job{column("JobId"),column("State").toUpper(),column("Msg")};
    if (job.id.isEmpty() || job.state.isEmpty()) fail("服务器未返回列变更任务标识或状态。");
    return job;
}
}

QString latestOlapColumnJob(Database& db,const ConnectionProfile& p,const CatalogNode& node,const Cancellation& cancel) {
    const auto job=olapColumnJob(db,p,node,cancel);
    if (!job.id.isEmpty() && job.state!="FINISHED" && job.state!="CANCELLED")
        fail("该表正在进行其他列变更，完成后请重新读取。");
    return job.id;
}

void waitForOlapColumnChange(Database& db,const ConnectionProfile& p,const CatalogNode& node,const QString& previousJob,
                            const QString& previousDefinition,const Cancellation& cancel) {
    QElapsedTimer waited;
    waited.start();
    while (!cancel->load() && waited.elapsed()<30000) {
        const auto job=olapColumnJob(db,p,node,cancel);
        if (!job.id.isEmpty() && job.id!=previousJob) {
            if (job.state=="CANCELLED") fail(quesail::trText(QStringLiteral("数据库取消了列变更。%1")).arg(job.message));
            if (job.state=="FINISHED") return;
        } else {
            const auto current=design::read(db,"SHOW CREATE TABLE "+olapName(p,node),cancel);
            if (current.rows.size()==1 && current.rows.front().value(1).toString()!=previousDefinition)
                return;
        }
        QThread::msleep(250);
    }
    fail(cancel->load()?"已停止等待，服务器可能继续执行列变更。":"列变更已提交，请刷新目录查看后台任务状态。");
}

QString exportOlapDatabase(const ConnectionProfile& p,const CatalogNode& node,const QString& path,const TaskContext& task) {
    try {
        if (!hasOlapWorkbench(p.driver) || node.kind!="database" || isSystemCatalogNode(p.driver,node))
            fail("请选择用户数据库导出。");
        auto connection=p;
        connection.database=node.database;
        connection.advanced.initialSql.clear();
        const auto db=connectDatabase(connection);
        QSaveFile output(path);
        if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
        const auto write=[&](QString ddl) {
            if (task.cancel->load()) fail("导出已停止。");
            ddl=ddl.trimmed();
            if (!ddl.endsWith(';')) ddl+=';';
            const auto bytes=(ddl+"\n\n").toUtf8();
            if (output.write(bytes)!=bytes.size()) fail(output.errorString());
        };
        write("CREATE DATABASE IF NOT EXISTS "+ident(node.database,p.driver));
        write("USE "+ident(node.database,p.driver));
        for (const auto& folderName:{"tables","views","materializedViews"}) {
            auto folder=node;
            folder.kind=folderName;
            const auto entries=loadCatalog(*db,connection,folder,task.cancel);
            if (entries.cancelled || entries.truncated || !entries.error.isEmpty())
                fail(quesail::trText(QStringLiteral("对象目录读取不完整：%1")).arg(entries.error));
            for (const auto& item:entries.nodes) {
                const auto object=readOlapTable(*db,connection,item,task.cancel,false);
                if (task.report) task.report({0,0,TaskUnit::Items,quesail::trText(QStringLiteral("读取 %1")).arg(item.name)});
                write(object.rawSql);
            }
        }
        if (task.cancel->load() || !output.commit()) fail(task.cancel->load()?QString("导出已停止。"):output.errorString());
        return {};
    } catch(const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

QString dorisTableSizesCatalogSql(const QString& database) {
    const QString db = database.trimmed();
    if (db.isEmpty())
        return {};
    const QString escaped = QString(db).replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral(
               "SELECT TABLE_NAME, COALESCE(DATA_LENGTH, 0) AS data_bytes, "
               "COALESCE(INDEX_LENGTH, 0) AS index_bytes, COALESCE(TABLE_ROWS, 0) AS row_count "
               "FROM information_schema.TABLES WHERE TABLE_SCHEMA = '%1' "
               "AND TABLE_TYPE = 'BASE TABLE' ORDER BY TABLE_NAME")
        .arg(escaped);
}

std::optional<qint64> parseDorisTableSizeBytes(const QString& humanSizeText) {
    static const QRegularExpression sizeRe(
        QStringLiteral("^\\s*(\\d+(?:\\.\\d+)?)\\s*(B|KB|K|MB|M|GB|G|TB|T|PB|P)?\\s*$"),
        QRegularExpression::CaseInsensitiveOption);
    const auto match = sizeRe.match(humanSizeText);
    if (!match.hasMatch())
        return std::nullopt;
    bool ok = false;
    const double number = match.captured(1).toDouble(&ok);
    if (!ok || !std::isfinite(number) || number < 0.0)
        return std::nullopt;
    const QString unit = match.captured(2).toUpper();
    double multiplier = 1.0;
    if (unit == QLatin1String("K") || unit == QLatin1String("KB"))
        multiplier = 1024.0;
    else if (unit == QLatin1String("M") || unit == QLatin1String("MB"))
        multiplier = 1024.0 * 1024.0;
    else if (unit == QLatin1String("G") || unit == QLatin1String("GB"))
        multiplier = 1024.0 * 1024.0 * 1024.0;
    else if (unit == QLatin1String("T") || unit == QLatin1String("TB"))
        multiplier = 1024.0 * 1024.0 * 1024.0 * 1024.0;
    else if (unit == QLatin1String("P") || unit == QLatin1String("PB"))
        multiplier = 1024.0 * 1024.0 * 1024.0 * 1024.0 * 1024.0;
    const double rawBytes = number * multiplier;
    if (!std::isfinite(rawBytes) || rawBytes > static_cast<double>(std::numeric_limits<qint64>::max()))
        return std::nullopt;
    return static_cast<qint64>(std::llround(rawBytes));
}

QVector<ClickHouseNestedField> expandClickHouseNestedColumn(const QString& columnName,
                                                            const QString& columnType) {
    QVector<ClickHouseNestedField> fields;
    const QString baseCol = columnName.trimmed();
    const QString typeTrimmed = columnType.trimmed();
    if (baseCol.isEmpty() || !typeTrimmed.startsWith(QLatin1String("Nested("), Qt::CaseInsensitive) ||
        !typeTrimmed.endsWith(QLatin1Char(')'))) {
        return fields;
    }
    const QString inner = typeTrimmed.mid(7, typeTrimmed.size() - 8).trimmed();
    if (inner.isEmpty())
        return fields;

    QStringList rawEntries;
    int depth = 0;
    int start = 0;
    for (int i = 0; i < inner.size(); ++i) {
        const QChar ch = inner.at(i);
        if (ch == QLatin1Char('('))
            ++depth;
        else if (ch == QLatin1Char(')') && depth > 0)
            --depth;
        else if (ch == QLatin1Char(',') && depth == 0) {
            rawEntries.append(inner.mid(start, i - start).trimmed());
            start = i + 1;
        }
    }
    rawEntries.append(inner.mid(start).trimmed());

    for (const QString& entry : rawEntries) {
        if (entry.isEmpty())
            continue;
        int spaceIdx = -1;
        for (int i = 0; i < entry.size(); ++i) {
            if (entry.at(i).isSpace()) {
                spaceIdx = i;
                break;
            }
        }
        if (spaceIdx <= 0)
            continue;
        QString fieldName = entry.left(spaceIdx).trimmed();
        if ((fieldName.startsWith(QLatin1Char('`')) && fieldName.endsWith(QLatin1Char('`'))) ||
            (fieldName.startsWith(QLatin1Char('"')) && fieldName.endsWith(QLatin1Char('"')))) {
            if (fieldName.size() >= 2)
                fieldName = fieldName.mid(1, fieldName.size() - 2);
        }
        const QString subType = entry.mid(spaceIdx + 1).trimmed();
        if (!fieldName.isEmpty() && !subType.isEmpty()) {
            fields.push_back({baseCol + QLatin1Char('.') + fieldName,
                              QStringLiteral("Array(%1)").arg(subType)});
        }
    }
    return fields;
}

QString formatClickHouseMapPreview(const QVector<QPair<QString, QString>>& entries, int maxEntries) {
    if (entries.isEmpty())
        return QStringLiteral("{}");
    const int cap = qBound(1, maxEntries, 5000);
    const int shown = qMin(entries.size(), cap);
    auto esc = [](const QString& s) {
        return QString(s).replace(QLatin1Char('\\'), QStringLiteral("\\\\"))
            .replace(QLatin1Char('\''), QStringLiteral("\\'"));
    };
    QStringList parts;
    parts.reserve(shown + 1);
    for (int i = 0; i < shown; ++i) {
        parts.append(QStringLiteral("'%1':'%2'").arg(esc(entries.at(i).first), esc(entries.at(i).second)));
    }
    if (entries.size() > shown)
        parts.append(QStringLiteral("... (+%1 more)").arg(entries.size() - shown));
    return QLatin1Char('{') + parts.join(QStringLiteral(", ")) + QLatin1Char('}');
}

bool isClickHouseExternalMetadataEngine(const QString& engineName) {
    const QString e = engineName.trimmed().toLower();
    static const QSet<QString> externalEngines{
        QStringLiteral("jdbc"),
        QStringLiteral("odbc"),
        QStringLiteral("mysql"),
        QStringLiteral("postgresql"),
        QStringLiteral("materializedpostgresql"),
        QStringLiteral("s3"),
        QStringLiteral("s3queue"),
        QStringLiteral("url"),
        QStringLiteral("hdfs"),
        QStringLiteral("kafka"),
        QStringLiteral("rabbitmq"),
        QStringLiteral("mongodb"),
        QStringLiteral("redis"),
        QStringLiteral("sqlite"),
        QStringLiteral("externaldistributed"),
    };
    return externalEngines.contains(e);
}

ClickHouseFetchLimitResult applyClickHouseFetchLimit(const QString& sql, int fetchSize) {
    ClickHouseFetchLimitResult result;
    result.sql = sql;
    if (fetchSize <= 0) {
        result.skipReason = QStringLiteral("Fetch size must be positive.");
        return result;
    }
    if (sql.trimmed().isEmpty()) {
        result.skipReason = QStringLiteral("Empty SQL statement.");
        return result;
    }

    const int n = sql.size();
    int i = 0;
    int parenDepth = 0;
    QString firstKeyword;
    bool seenSelect = false;
    bool hasTopLevelLimit = false;
    int firstTrailingClausePos = -1;
    int firstSemiPos = -1;
    bool hasTrailingTokenAfterSemi = false;

    auto isIdentChar = [](QChar c) {
        return c.isLetterOrNumber() || c == QLatin1Char('_');
    };

    while (i < n) {
        const QChar ch = sql.at(i);
        if (ch.isSpace()) {
            ++i;
            continue;
        }
        if (ch == QLatin1Char('-') && i + 1 < n && sql.at(i + 1) == QLatin1Char('-')) {
            i += 2;
            while (i < n && sql.at(i) != QLatin1Char('\n'))
                ++i;
            continue;
        }
        if (ch == QLatin1Char('/') && i + 1 < n && sql.at(i + 1) == QLatin1Char('*')) {
            i += 2;
            while (i + 1 < n && !(sql.at(i) == QLatin1Char('*') && sql.at(i + 1) == QLatin1Char('/')))
                ++i;
            i = (i + 1 < n) ? (i + 2) : n;
            continue;
        }
        if (ch == QLatin1Char('\'') || ch == QLatin1Char('"') || ch == QLatin1Char('`')) {
            const QChar quote = ch;
            ++i;
            while (i < n) {
                if (quote == QLatin1Char('\'') && sql.at(i) == QLatin1Char('\\') && i + 1 < n) {
                    i += 2;
                    continue;
                }
                if (sql.at(i) == quote) {
                    if (i + 1 < n && sql.at(i + 1) == quote) {
                        i += 2;
                        continue;
                    }
                    ++i;
                    break;
                }
                ++i;
            }
            continue;
        }
        if (firstSemiPos >= 0) {
            hasTrailingTokenAfterSemi = true;
            break;
        }
        if (ch == QLatin1Char('(')) {
            ++parenDepth;
            ++i;
            continue;
        }
        if (ch == QLatin1Char(')')) {
            if (parenDepth > 0)
                --parenDepth;
            ++i;
            continue;
        }
        if (ch == QLatin1Char(';') && parenDepth == 0) {
            firstSemiPos = i;
            ++i;
            continue;
        }
        if (isIdentChar(ch)) {
            const int start = i;
            while (i < n && isIdentChar(sql.at(i)))
                ++i;
            if (parenDepth == 0) {
                const QString upperWord = sql.mid(start, i - start).toUpper();
                if (firstKeyword.isEmpty())
                    firstKeyword = upperWord;
                if (upperWord == QLatin1String("SELECT"))
                    seenSelect = true;
                else if (upperWord == QLatin1String("LIMIT"))
                    hasTopLevelLimit = true;
                else if (seenSelect && firstTrailingClausePos < 0 &&
                         (upperWord == QLatin1String("FORMAT") || upperWord == QLatin1String("SETTINGS"))) {
                    firstTrailingClausePos = start;
                }
            }
            continue;
        }
        ++i;
    }

    if (hasTrailingTokenAfterSemi) {
        result.skipReason = QStringLiteral("Multi-statement scripts are not modified.");
        return result;
    }
    if ((firstKeyword != QLatin1String("SELECT") && firstKeyword != QLatin1String("WITH")) || !seenSelect) {
        result.skipReason = QStringLiteral("Only SELECT / WITH SELECT read queries receive an automatic LIMIT.");
        return result;
    }
    if (hasTopLevelLimit) {
        result.skipReason = QStringLiteral("Query already contains a top-level LIMIT clause.");
        return result;
    }

    const QString limitClause = QStringLiteral("LIMIT %1").arg(fetchSize);
    int insertBoundary = firstTrailingClausePos >= 0 ? firstTrailingClausePos
                                                     : (firstSemiPos >= 0 ? firstSemiPos : n);
    int bodyEnd = insertBoundary;
    while (bodyEnd > 0 && sql.at(bodyEnd - 1).isSpace())
        --bodyEnd;

    QString out = sql.left(bodyEnd);
    out += QLatin1Char(' ') + limitClause;
    if (firstTrailingClausePos >= 0) {
        out += QLatin1Char(' ') + sql.mid(firstTrailingClausePos);
    } else if (firstSemiPos >= 0) {
        out += sql.mid(firstSemiPos);
    } else {
        out += sql.mid(insertBoundary);
    }

    result.sql = out;
    result.limitApplied = true;
    return result;
}

QVector<DorisIndexDefinition> parseDorisShowCreateTableIndexes(const QString& showCreateTableDdl) {
    QVector<DorisIndexDefinition> indexes;
    if (showCreateTableDdl.trimmed().isEmpty())
        return indexes;

    static const QRegularExpression indexRe(
        QStringLiteral(R"(\bINDEX\s+(`[^`]+`|[A-Za-z_][A-Za-z0-9_$]*)\s*\(([^)]+)\)\s+USING\s+([A-Za-z_][A-Za-z0-9_]*)(?:[^\r\n]*?COMMENT\s+'((?:[^']|'')*)')?)"),
        QRegularExpression::CaseInsensitiveOption);

    auto stripBackticks = [](QString s) {
        s = s.trimmed();
        if (s.size() >= 2 && s.startsWith(QLatin1Char('`')) && s.endsWith(QLatin1Char('`')))
            s = s.mid(1, s.size() - 2);
        return s.trimmed();
    };

    auto it = indexRe.globalMatch(showCreateTableDdl);
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        DorisIndexDefinition def;
        def.name = stripBackticks(m.captured(1));
        def.indexType = m.captured(3).trimmed().toUpper();
        def.comment = m.captured(4).replace(QStringLiteral("''"), QStringLiteral("'"));

        const QStringList rawCols = m.captured(2).split(QLatin1Char(','), Qt::SkipEmptyParts);
        for (const QString& rawCol : rawCols) {
            const QString col = stripBackticks(rawCol);
            if (!col.isEmpty())
                def.columns.append(col);
        }
        if (!def.name.isEmpty() && !def.columns.isEmpty())
            indexes.append(def);
    }
    return indexes;
}

QString ensureClickHouseCatalogSafeSettings(const QString& catalogSql) {
    if (catalogSql.trimmed().isEmpty())
        return {};

    const int n = catalogSql.size();
    int i = 0;
    int parenDepth = 0;
    int settingsPos = -1;
    int formatPos = -1;
    int semiPos = -1;
    bool hasJoinUseNulls = false;

    auto isIdentChar = [](QChar c) {
        return c.isLetterOrNumber() || c == QLatin1Char('_');
    };

    while (i < n) {
        const QChar ch = catalogSql.at(i);
        if (ch.isSpace()) {
            ++i;
            continue;
        }
        if (ch == QLatin1Char('-') && i + 1 < n && catalogSql.at(i + 1) == QLatin1Char('-')) {
            i += 2;
            while (i < n && catalogSql.at(i) != QLatin1Char('\n'))
                ++i;
            continue;
        }
        if (ch == QLatin1Char('/') && i + 1 < n && catalogSql.at(i + 1) == QLatin1Char('*')) {
            i += 2;
            while (i + 1 < n && !(catalogSql.at(i) == QLatin1Char('*') && catalogSql.at(i + 1) == QLatin1Char('/')))
                ++i;
            i = (i + 1 < n) ? (i + 2) : n;
            continue;
        }
        if (ch == QLatin1Char('\'') || ch == QLatin1Char('"') || ch == QLatin1Char('`')) {
            const QChar q = ch;
            ++i;
            while (i < n) {
                if (q == QLatin1Char('\'') && catalogSql.at(i) == QLatin1Char('\\') && i + 1 < n) {
                    i += 2;
                    continue;
                }
                if (catalogSql.at(i) == q) {
                    if (i + 1 < n && catalogSql.at(i + 1) == q) {
                        i += 2;
                        continue;
                    }
                    ++i;
                    break;
                }
                ++i;
            }
            continue;
        }
        if (ch == QLatin1Char('(')) {
            ++parenDepth;
            ++i;
            continue;
        }
        if (ch == QLatin1Char(')')) {
            if (parenDepth > 0)
                --parenDepth;
            ++i;
            continue;
        }
        if (ch == QLatin1Char(';') && parenDepth == 0) {
            semiPos = i;
            break;
        }
        if (isIdentChar(ch)) {
            const int start = i;
            while (i < n && isIdentChar(catalogSql.at(i)))
                ++i;
            if (parenDepth == 0) {
                const QString upper = catalogSql.mid(start, i - start).toUpper();
                if (upper == QLatin1String("JOIN_USE_NULLS"))
                    hasJoinUseNulls = true;
                else if (upper == QLatin1String("SETTINGS") && settingsPos < 0)
                    settingsPos = start;
                else if (upper == QLatin1String("FORMAT") && formatPos < 0)
                    formatPos = start;
            }
            continue;
        }
        ++i;
    }

    if (hasJoinUseNulls)
        return catalogSql;

    const int tailBoundary = (formatPos >= 0) ? formatPos : (semiPos >= 0 ? semiPos : n);
    int bodyEnd = tailBoundary;
    while (bodyEnd > 0 && catalogSql.at(bodyEnd - 1).isSpace())
        --bodyEnd;

    const QString insertion = (settingsPos >= 0 && settingsPos < tailBoundary)
        ? QStringLiteral(", join_use_nulls = 0")
        : QStringLiteral(" SETTINGS join_use_nulls = 0");

    QString out = catalogSql.left(bodyEnd) + insertion;
    if (formatPos >= 0)
        out += QLatin1Char(' ') + catalogSql.mid(formatPos);
    else if (semiPos >= 0)
        out += catalogSql.mid(semiPos);
    else
        out += catalogSql.mid(tailBoundary);
    return out;
}

QString buildClickHouseDictionariesCatalogSql(const QString& database) {
    QString sql = QStringLiteral(
        "SELECT database, name, status, origin, type, source, "
        "element_count, bytes_allocated, last_successful_update_time, last_exception "
        "FROM system.dictionaries");
    const QString db = database.trimmed();
    if (!db.isEmpty()) {
        QString escaped = db;
        escaped.replace(QLatin1Char('\''), QStringLiteral("''"));
        sql += QStringLiteral(" WHERE database = '%1'").arg(escaped);
    }
    sql += QStringLiteral(" ORDER BY database, name;");
    return sql;
}

QString buildClickHouseShowCreateDictionarySql(const QString& database, const QString& dictionaryName) {
    const QString dict = dictionaryName.trimmed();
    if (dict.isEmpty())
        return {};
    const QString db = database.trimmed();
    const QString target = db.isEmpty()
        ? quoteIdentifier(dict, DatabaseKind::ClickHouse)
        : (quoteIdentifier(db, DatabaseKind::ClickHouse) + QLatin1Char('.') +
           quoteIdentifier(dict, DatabaseKind::ClickHouse));
    return QStringLiteral("SHOW CREATE DICTIONARY %1;").arg(target);
}

QString buildClickHouseReloadDictionarySql(const QString& database, const QString& dictionaryName) {
    const QString dict = dictionaryName.trimmed();
    if (dict.isEmpty())
        return {};
    const QString db = database.trimmed();
    const QString target = db.isEmpty()
        ? quoteIdentifier(dict, DatabaseKind::ClickHouse)
        : (quoteIdentifier(db, DatabaseKind::ClickHouse) + QLatin1Char('.') +
           quoteIdentifier(dict, DatabaseKind::ClickHouse));
    return QStringLiteral("SYSTEM RELOAD DICTIONARY %1;").arg(target);
}

QString extractClickHouseHttpErrorMessage(int httpStatusCode,
                                          const QString& responseBody,
                                          const QString& exceptionCodeHeader) {
    QString text = responseBody.trimmed();
    const QString codeHdr = exceptionCodeHeader.trimmed();

    if (text.contains(QLatin1String("<html"), Qt::CaseInsensitive) ||
        text.contains(QLatin1String("<body"), Qt::CaseInsensitive)) {
        static const QRegularExpression tagRe(QStringLiteral("<[^>]+>"));
        text.replace(tagRe, QStringLiteral(" "));
        text = text.simplified();
    }

    QString extracted;
    static const QRegularExpression chCodeRe(
        QStringLiteral("(Code:\\s*\\d+\\.\\s*DB::Exception:[^\\r\\n]*(?:\\r?\\n[^\\r\\n]*)*)"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch chMatch = chCodeRe.match(text);
    if (chMatch.hasMatch()) {
        extracted = chMatch.captured(1).trimmed();
        const int stackIdx = extracted.indexOf(QLatin1String("Stack trace:"));
        if (stackIdx > 0)
            extracted = extracted.left(stackIdx).trimmed();
    } else {
        static const QRegularExpression jsonErrRe(
            QStringLiteral("\"(?:exception|error|message)\"\\s*:\\s*\"([^\"]+)\""),
            QRegularExpression::CaseInsensitiveOption);
        const QRegularExpressionMatch jMatch = jsonErrRe.match(text);
        if (jMatch.hasMatch())
            extracted = jMatch.captured(1).trimmed();
    }

    if (extracted.isEmpty())
        extracted = text;
    if (extracted.isEmpty())
        extracted = quesail::trText(QStringLiteral("HTTP %1 错误（代理未返回 ClickHouse 原始错误详情）")).arg(httpStatusCode);

    if (!codeHdr.isEmpty() && !extracted.contains(QStringLiteral("Code: %1").arg(codeHdr))) {
        extracted = QStringLiteral("[ClickHouse Code %1] %2").arg(codeHdr, extracted);
    }
    if (extracted.size() > 2048)
        extracted = extracted.left(2045) + QStringLiteral("...");
    return extracted;
}

UnwrappedColumnType unwrapOlapColumnType(const QString& rawType) {
    UnwrappedColumnType res;
    QString current = rawType.trimmed();
    while (true) {
        if (current.startsWith(QLatin1String("Nullable("), Qt::CaseInsensitive) &&
            current.endsWith(QLatin1Char(')'))) {
            res.nullable = true;
            current = current.mid(9, current.size() - 10).trimmed();
            continue;
        }
        if (current.startsWith(QLatin1String("LowCardinality("), Qt::CaseInsensitive) &&
            current.endsWith(QLatin1Char(')'))) {
            res.lowCardinality = true;
            current = current.mid(15, current.size() - 16).trimmed();
            continue;
        }
        break;
    }
    res.baseType = current;
    return res;
}

ClickHouseTypeInfo inspectClickHouseColumnType(const QString& rawType) {
    ClickHouseTypeInfo info;
    QString current = rawType.trimmed();
    for (int depth = 0; depth < 8; ++depth) {
        if (current.startsWith(QLatin1String("Nullable("), Qt::CaseInsensitive) &&
            current.endsWith(QLatin1Char(')'))) {
            info.isNullable = true;
            current = current.mid(9, current.size() - 10).trimmed();
            continue;
        }
        if (current.startsWith(QLatin1String("LowCardinality("), Qt::CaseInsensitive) &&
            current.endsWith(QLatin1Char(')'))) {
            current = current.mid(15, current.size() - 16).trimmed();
            continue;
        }
        if (current.startsWith(QLatin1String("Array("), Qt::CaseInsensitive) &&
            current.endsWith(QLatin1Char(')'))) {
            info.isArray = true;
            current = current.mid(6, current.size() - 7).trimmed();
            continue;
        }
        if (current.startsWith(QLatin1String("SimpleAggregateFunction("), Qt::CaseInsensitive) &&
            current.endsWith(QLatin1Char(')'))) {
            const QString inside = current.mid(24, current.size() - 25);
            const int comma = inside.indexOf(QLatin1Char(','));
            if (comma > 0) {
                info.isSimpleAggregate = true;
                info.aggregateFunction = inside.left(comma).trimmed();
                current = inside.mid(comma + 1).trimmed();
                continue;
            }
        }
        break;
    }

    if (current.startsWith(QLatin1String("Map("), Qt::CaseInsensitive) && current.endsWith(QLatin1Char(')')))
        info.isMap = true;

    const QString lower = current.toLower();
    if (lower == QLatin1String("uint256") || lower == QLatin1String("int256") ||
        lower == QLatin1String("uint128") || lower == QLatin1String("int128")) {
        info.isBigInt256 = (lower == QLatin1String("uint256") || lower == QLatin1String("int256"));
    }
    if (lower == QLatin1String("json") || lower == QLatin1String("dynamic") ||
        lower.startsWith(QLatin1String("object("))) {
        info.isJsonOrDynamic = true;
    }

    info.baseType = current;
    return info;
}

bool shouldSkipDefaultOrderByForPreview(DatabaseKind kind,
                                        qint64 estimatedRows,
                                        bool userRequestedSort) {
    if (userRequestedSort)
        return false;
    if (kind == DatabaseKind::ClickHouse)
        return estimatedRows < 0 || estimatedRows > 1000;
    if (isAnalyticalMySql(kind) || kind == DatabaseKind::Databend ||
        kind == DatabaseKind::BigQuery || kind == DatabaseKind::Snowflake ||
        kind == DatabaseKind::Redshift || kind == DatabaseKind::Trino ||
        kind == DatabaseKind::PrestoSql) {
        return estimatedRows < 0 || estimatedRows > 10000;
    }
    return false;
}

QString buildDorisAlterTableCommentSql(const QString& database,
                                       const QString& tableName,
                                       const QString& comment) {
    QString db = database.trimmed();
    QString tbl = tableName.trimmed();
    QString cmt = comment;
    if (tbl.isEmpty() || db.contains(QChar::Null) || tbl.contains(QChar::Null) || cmt.contains(QChar::Null))
        return {};
    tbl.replace(QLatin1Char('`'), QStringLiteral("``"));
    cmt.replace(QLatin1Char('\''), QStringLiteral("''"));
    QString target;
    if (!db.isEmpty()) {
        db.replace(QLatin1Char('`'), QStringLiteral("``"));
        target = QStringLiteral("`%1`.`%2`").arg(db, tbl);
    } else {
        target = QStringLiteral("`%1`").arg(tbl);
    }
    return QStringLiteral("ALTER TABLE %1 MODIFY COMMENT '%2';").arg(target, cmt);
}

QString buildDorisCatalogTablesSql(const QString& catalogName, const QString& databaseName) {
    QString cat = catalogName.trimmed();
    QString db = databaseName.trimmed();
    if (db.isEmpty() || cat.contains(QChar::Null) || db.contains(QChar::Null))
        return {};
    db.replace(QLatin1Char('`'), QStringLiteral("``"));
    if (cat.isEmpty())
        return QStringLiteral("SHOW TABLES FROM `%1`;").arg(db);
    cat.replace(QLatin1Char('`'), QStringLiteral("``"));
    return QStringLiteral("SHOW TABLES FROM `%1`.`%2`;").arg(cat, db);
}

OlapMysqlCompatProfile olapMysqlCompatProfile(DatabaseKind kind, const QString& serverVersion) {
    OlapMysqlCompatProfile profile;
    if (kind != DatabaseKind::Doris && kind != DatabaseKind::StarRocks)
        return profile;
    const QString v = serverVersion.trimmed();
    profile.disableCompression = true;
    profile.disablePreparedStatements = true;
    if (kind == DatabaseKind::StarRocks && (v.startsWith(QLatin1String("1.")) || v.startsWith(QLatin1String("2.")))) {
        profile.legacyHandshake = true;
        profile.recommendedConnectNote = QStringLiteral("StarRocks 旧版本建议关闭服务端 Prepared Statements 与压缩握手。");
    } else if (kind == DatabaseKind::Doris) {
        profile.recommendedConnectNote = QStringLiteral("Doris MySQL 协议建议关闭 zlib 压缩并在握手失败时禁用多路复用连接。");
    }
    return profile;
}

QString buildDorisUsersAndGrantsCatalogSql() {
    return QStringLiteral("SHOW ALL GRANTS;");
}

QString formatDorisExternalCatalogTableRef(const QString& catalogName,
                                           const QString& databaseName,
                                           const QString& tableName) {
    QString cat = catalogName.trimmed();
    QString db = databaseName.trimmed();
    QString tbl = tableName.trimmed();
    if (db.isEmpty() || tbl.isEmpty() || cat.contains(QChar::Null) ||
        db.contains(QChar::Null) || tbl.contains(QChar::Null))
        return {};
    auto qBt = [](QString id) {
        id.replace(QLatin1Char('`'), QStringLiteral("``"));
        return QStringLiteral("`%1`").arg(id);
    };
    if (cat.isEmpty())
        return QStringLiteral("%1.%2").arg(qBt(db), qBt(tbl));
    return QStringLiteral("%1.%2.%3").arg(qBt(cat), qBt(db), qBt(tbl));
}
}
