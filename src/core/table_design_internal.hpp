#pragma once
#include "mysql_metadata.hpp"
#include "quesail/table_design.hpp"
#include "quesail/sql.hpp"
#include "quesail/database_sql.hpp"
#include <QRegularExpression>
#include <QMap>
#include <stdexcept>
#include <algorithm>
namespace quesail::design {
using K=DatabaseKind;
TableDefinition readDuckDbTable(Database&,const CatalogNode&,const Cancellation&,bool details);
QString firebirdFieldTypeSql();
TableDefinition readFirebirdTable(Database&, const CatalogNode&, const Cancellation&, bool details);
void readFirebirdTableDetails(Database&, TableDefinition&, const Cancellation&);
void readDb2TableDetails(Database&, TableDefinition&, const Cancellation&);
void parseSqliteTableDdl(TableDefinition&);
void readSqliteTableDetails(Database&, const ConnectionProfile&, TableDefinition&, const Cancellation&);
[[noreturn]] inline void fail(const QString& s){throw std::runtime_error(s.toStdString());}
inline bool mysql(K k){return quesail::isMySqlFamily(k);}
inline QString tableDdlIdentifier(const QString& name, K kind) {
    return quoteIdentifier(name, kind);
}
inline QString tableDdlName(const ConnectionProfile& profile, const CatalogNode& node) {
    return tableQualifiedName(profile, node);
}
inline QString serialAutoIncrementType(const QString& type) {
    const QString trimmed = type.trimmed();
    const int paren = trimmed.indexOf(QLatin1Char('('));
    const QString head = (paren >= 0 ? trimmed.left(paren) : trimmed).trimmed();
    const int sp = head.indexOf(QLatin1Char(' '));
    const QString base = (sp >= 0 ? head.left(sp) : head).trimmed().toUpper();
    if (base == QLatin1String("BIGINT") || base == QLatin1String("INT8") ||
        base == QLatin1String("BIGSERIAL") || base == QLatin1String("SERIAL8"))
        return QStringLiteral("BIGSERIAL");
    if (base == QLatin1String("SMALLINT") || base == QLatin1String("INT2") ||
        base == QLatin1String("SMALLSERIAL") || base == QLatin1String("SERIAL2"))
        return QStringLiteral("SMALLSERIAL");
    if (base == QLatin1String("NUMERIC") || base == QLatin1String("DECIMAL") ||
        base == QLatin1String("NUMBER")) {
        if (paren >= 0) {
            const int end = trimmed.indexOf(QLatin1Char(')'), paren + 1);
            if (end > paren + 1) {
                const QString firstArg = trimmed.mid(paren + 1, end - paren - 1).section(QLatin1Char(','), 0, 0).trimmed();
                bool ok = false;
                const int precision = firstArg.toInt(&ok);
                if (ok && precision <= 9)
                    return QStringLiteral("SERIAL");
            }
        }
        return QStringLiteral("BIGSERIAL");
    }
    return QStringLiteral("SERIAL");
}
inline QString lit(QString s,K k){if(mysql(k))return s.isEmpty()?"''":"CONVERT(0x"+QString::fromLatin1(s.toUtf8().toHex())+" USING utf8mb4)";if(usesPostgresCompatibleSql(k))s.replace("\\","\\\\");s.replace("'","''");return (usesPostgresCompatibleSql(k)?"E'":k==K::SQLServer?"N'":"'")+s+"'";}
inline QString ddlLiteral(QString s,K k){if(mysql(k)){s.replace("'","''");return "'"+s+"'";}return lit(s,k);}
struct Token {QString text;sql::TokenKind kind;int begin,end;};
inline QVector<Token> tokens(const QString& source,K k){auto bytes=source.toUtf8();auto result=sql::lex(std::string_view(bytes.constData(),bytes.size()),scriptDialect(k));if(!result.diagnostics.empty())fail("SQL 表达式未闭合");QVector<Token> out;for(auto t:result.tokens)out<<Token{QString::fromUtf8(bytes.mid(t.begin,t.end-t.begin)),t.kind,int(t.begin),int(t.end)};return out;}
inline QString unquote(QString s){if(s.startsWith('"') || s.startsWith('`') || s.startsWith('[') || s.startsWith('\'')){auto end=s.startsWith('[')?QString("]"):s.left(1);s=s.mid(1,s.size()-2);s.replace(end+end,end);}return s;}
inline QString slice(const QString& s,int start,int end){return QString::fromUtf8(s.toUtf8().mid(start,end-start));}
inline void expression(const QString& value,K k){int depth=0;for(const auto& t:tokens(value,k)){if(t.kind==sql::TokenKind::Comment)fail("表达式不能包含注释");if(t.kind!=sql::TokenKind::Symbol)continue;if(t.text=="(")++depth;if(t.text==")" && --depth<0)fail("表达式括号不匹配");if(t.text==";" || (t.text=="," && depth==0))fail("请填写单个表达式");}if(depth)fail("表达式括号不匹配");}
inline QString renameIdentifiers(QString source,const QMap<QString,QString>& names,K k){auto ts=tokens(source,k);for(int i=ts.size()-1;i>=0;--i){const auto& t=ts[i];if(t.kind!=sql::TokenKind::Word && t.kind!=sql::TokenKind::Identifier)continue;auto name=unquote(t.text);if(!names.contains(name))continue;if(i+1<ts.size() && ts[i+1].text=="(")continue;auto bytes=source.toUtf8();bytes.replace(t.begin,t.end-t.begin,quoteIdentifier(names.value(name),k).toUtf8());source=QString::fromUtf8(bytes);}return source;}
inline QStringList existingColumnOrder(const TableDefinition& before,const TableDefinition& after){QStringList names;for(const auto& old:before.columns){auto current=std::find_if(after.columns.begin(),after.columns.end(),[&](const auto& c){return c.originalName==old.name;});if(current!=after.columns.end())names<<current->name;}for(const auto& c:after.columns)if(c.originalName.isEmpty())names<<c.name;return names;}
inline QStringList columnOrder(const TableDefinition& table){QStringList names;for(const auto& c:table.columns)names<<c.name;return names;}
inline void name(const QString& s){if(s.trimmed().isEmpty() || s.contains(QChar::Null))fail("对象名称不能为空或包含空字符");}
inline bool damengSystemConstraintName(const QString& name) {
    if (!name.startsWith("CONS", Qt::CaseInsensitive)) return false;
    const auto number = name.mid(4).toInt();
    return number >= 134217728 && number <= 150994943;
}
inline QString qualifiedObject(const ConnectionProfile& p,const CatalogNode& node,const QString& object){auto n=node;n.object=object;return tableDdlName(p,n);}
inline QueryResult read(Database& db,const QString& query,const Cancellation& cancel){QueryLimits limits;limits.maxRows=10000;limits.maxBytes=16*1024*1024;limits.maxCellBytes=1024*1024;auto r=db.execute(query,limits,cancel);if(r.cancelled)fail("读取已停止");if(!r.error.isEmpty())fail(r.error);if(r.truncated || r.cellTruncated)fail("对象定义超过读取上限，未加载不完整结构");return r;}
}
