#include "table_object_model.hpp"
#include "quesail/i18n.hpp"
#include <QColor>
#include <QRegularExpression>

QString tableFieldListText(const QStringList& fields, quesail::DatabaseKind driver) {
    static const QRegularExpression plainName(QStringLiteral(R"(\A[\p{L}_][\p{L}\p{N}_]*\z)"));
    QStringList displayed;
    displayed.reserve(fields.size());
    for (const auto& field : fields)
        displayed << (plainName.match(field).hasMatch() ? field : quesail::quoteIdentifier(field, driver));
    return displayed.join(", ");
}

using O=quesail::TableObjectKind;using K=quesail::DatabaseKind;
namespace {
bool nonUniqueDamengIndex(K driver, const QString &method) {
    return driver == K::Dameng && (method == "FULLTEXT" || method == "SPATIAL" || method == "BITMAP");
}

bool hasUniqueConstraintControl(K driver) {
    return driver == K::SQLite || driver == K::SQLServer || quesail::usesOracleSql(driver) ||
           driver == K::Dameng || driver == K::DuckDb || driver == K::Firebird || quesail::hasJdbcTableObjects(driver) || quesail::usesNativePostgres(driver);
}
}
int TableObjectModel::columnCount(const QModelIndex& p)const {if(p.isValid())return 0;return kind==O::Index?(driver==K::Firebird || isTablespaceColumn(8)?9:(driver==K::TiDB || driver==K::Phoenix || hasUniqueConstraintControl(driver)?8:7)):kind==O::ForeignKey?(quesail::foreignKeyReferenceCapabilities(driver).scope==quesail::ForeignKeyReferenceScope::CrossCatalogAndSchema ? 11 : 10):3;}
QVariant TableObjectModel::headerData(int n,Qt::Orientation orientation,int role)const{if(role!=Qt::DisplayRole)return {};if(orientation==Qt::Vertical)return n+1;
    QString raw;
    if(isTablespaceColumn(n))raw=QStringLiteral("表空间");
    else if (kind==O::Index && driver==K::Phoenix && n==5) raw=QStringLiteral("状态代码");
    else if (kind==O::Index && driver==K::Phoenix && n==7) raw=QStringLiteral("查询可用");
    else if (kind==O::Index && driver==K::ClickHouse && n==4) raw=QStringLiteral("粒度");
    else if (kind==O::Index && driver==K::Snowflake && n==4) raw=QStringLiteral("INCLUDE 列");
    else if (kind==O::ForeignKey && n==10) {
        const auto fkCaps = quesail::foreignKeyReferenceCapabilities(driver);
        raw = fkCaps.databaseColumnLabel;
    }
    else if (kind==O::ForeignKey && n==2) {
        const auto fkCaps = quesail::foreignKeyReferenceCapabilities(driver);
        raw = fkCaps.schemaColumnLabel.isEmpty() ? QStringLiteral("引用 Schema") : fkCaps.schemaColumnLabel;
    }
    else if(kind==O::Index)raw=QStringList{"名称","字段 / 表达式","唯一",driver==K::Firebird?"索引方向":"索引方法","筛选条件","注释","完整定义（高级）",hasUniqueConstraintControl(driver)?"唯一约束":"可见","启用"}.value(n);
    else if(kind==O::ForeignKey)raw=QStringList{"名称","字段","引用 Schema","引用表","引用字段","删除时","更新时","可延迟","初始延迟","启用 / 验证"}.value(n);
    else if(kind==O::Check)raw=QStringList{"名称","表达式","启用 / 验证"}.value(n);
    else raw=QStringList{"名称","定义摘要","启用"}.value(n);
    return raw.isEmpty()?QVariant{}:QVariant(quesail::trText(raw));
}
QVariant TableObjectModel::data(const QModelIndex& i,int role)const{if(!i.isValid() || i.row()>=objects.size())return {};const auto& o=objects[i.row()];int c=i.column();if(role==Qt::ToolTipRole)return o.protectedReason.isEmpty()?o.sql:o.protectedReason;
    if(role==Qt::ForegroundRole && !o.protectedReason.isEmpty())return QColor("#8a7c66");
    if (isTablespaceColumn(c))
        return role == Qt::DisplayRole || role == Qt::EditRole ? QVariant(o.tablespace) : QVariant{};
    if(role==Qt::CheckStateRole){if(kind==O::Index && c==2)return o.unique?Qt::Checked:Qt::Unchecked;if(kind==O::Index && c==8)return o.enabled?Qt::Checked:Qt::Unchecked;if(kind==O::Index && c==7)return (hasUniqueConstraintControl(driver)?o.constraint:o.enabled)?Qt::Checked:Qt::Unchecked;if(kind==O::ForeignKey && c>=7 && c<=9)return (c==7?o.deferrable:c==8?o.initiallyDeferred:o.enabled)?Qt::Checked:Qt::Unchecked;if((kind==O::Check || kind==O::Trigger) && c==2)return o.enabled?Qt::Checked:Qt::Unchecked;}
    if(role!=Qt::DisplayRole && role!=Qt::EditRole)return {};if(c==0)return o.name;
    if(kind==O::Index){if(c==1)return o.expression;if(c==3)return o.method;if(c==4)return driver==K::Snowflake ? tableFieldListText(o.referenceColumns,driver) : o.predicate;if(c==5)return o.comment;if(c==6)return o.sql;}
    if(kind==O::ForeignKey){if(c==1)return tableFieldListText(o.columns, driver);if(c==2)return o.referenceSchema;if(c==3)return o.referenceTable;if(c==4)return tableFieldListText(o.referenceColumns, driver);if(c==5)return o.onDelete;if(c==6)return o.onUpdate;if(c==10)return o.referenceDatabase;}
    if(kind==O::Check && c==1)return o.expression;if(kind==O::Trigger && c==1)return o.sql.simplified();return {};
}
Qt::ItemFlags TableObjectModel::flags(const QModelIndex& i)const {auto f=QAbstractTableModel::flags(i);if(!i.isValid() || i.row()>=objects.size())return f;auto& o=objects[i.row()];int c=i.column();if(!o.protectedReason.isEmpty())return f;
    if (driver==K::Ignite3 && kind==O::Index)
        return c==0 || c==1 || c==3 ? f|Qt::ItemIsEditable : f;
    if (driver==K::Ignite2 && kind==O::Index)
        return c==0 || c==1 ? f|Qt::ItemIsEditable : f;
    if (driver==K::Databend && kind==O::Index) return c<2 ? f|Qt::ItemIsEditable : f;
    if (driver==K::Phoenix && kind==O::Index) {
        if (o.originalName.isEmpty() && (c==0 || c==1 || c==3)) return f|Qt::ItemIsEditable;
        if (c==7 && QStringList{"a","e","d"}.contains(o.comment)) return f|Qt::ItemIsUserCheckable;
        return f;
    }
    if (driver==K::ClickHouse) {
        if (kind==O::Index) return (c==0 || c==1 || c==3 || c==4) ? f|Qt::ItemIsEditable : f;
        if (kind==O::Check) return c<2 ? f|Qt::ItemIsEditable : f;
    }
    if (driver==K::BigQuery) {
        if (kind==O::Index) {
            const bool editable=o.originalName.isEmpty() ? (c==0 || c==1 || c==3) : c==1 && o.method=="SEARCH";
            return editable ? f|Qt::ItemIsEditable : f;
        }
        if (kind==O::ForeignKey) return c<=4 ? f|Qt::ItemIsEditable : f;
    }
    if (driver==K::DatabricksSql) {
        if (kind==O::ForeignKey) return c<=4 || c==10 ? f|Qt::ItemIsEditable : f;
        if (kind==O::Check && c==2) return f;
    }
    if (driver==K::Snowflake) {
        if (kind==O::Index) return c==0 || c==1 || c==4 ? f|Qt::ItemIsEditable : f;
        if (kind==O::ForeignKey && c==10) return f|Qt::ItemIsEditable;
        if ((kind==O::ForeignKey && c>=7) || (kind==O::Check && c==2)) return f;
    }
    if (isTablespaceColumn(c)) {
        const bool editable = !o.constraint && o.tablespaceMovable &&
            (!o.originalName.isEmpty() || o.sql.isEmpty());
        return editable ? f | Qt::ItemIsEditable : f;
    }
    if(kind==O::Index){if(c==8)return o.constraint?f:f|Qt::ItemIsUserCheckable;if(!o.sql.isEmpty() && c!=0 && c!=6)return f;if(c==7 && hasUniqueConstraintControl(driver))return !allowConstraintEdits || o.method=="FULLTEXT" || nonUniqueDamengIndex(driver, o.method)?f:f|Qt::ItemIsUserCheckable;if(c==2 || c==7)return (o.constraint || (nonUniqueDamengIndex(driver, o.method)))?f:f|Qt::ItemIsUserCheckable;if(c==3 && (o.constraint || driver==K::Db2 || driver==K::OceanBaseOracle))return f;if(c==4 && driver!=K::SQLite && driver!=K::PostgreSQL && driver!=K::OpenGauss && driver!=K::SQLServer && driver!=K::TiDB && driver!=K::Firebird && !quesail::usesPostgresTableDesignJdbc(driver) && !quesail::isDistributedPostgres(driver))return f;if(c==5 && !quesail::isMySqlFamily(driver) && driver!=K::PostgreSQL && driver!=K::Firebird && !quesail::hasJdbcTableObjects(driver) && !quesail::isDistributedPostgres(driver))return f;}
    if(kind==O::ForeignKey && c>=7){if(c<9 && driver!=K::SQLite && driver!=K::PostgreSQL && driver!=K::YugabyteDb && !quesail::usesOracleSql(driver) && !quesail::usesPostgresTableDesignJdbc(driver))return f;if(c==9 && (driver==K::SQLite || quesail::hasJdbcTableObjects(driver) || driver==K::Firebird || quesail::isMySqlFamily(driver)))return f;return f|Qt::ItemIsUserCheckable;}
    if(kind==O::ForeignKey) {
        const auto fkCaps = quesail::foreignKeyReferenceCapabilities(driver);
        if (c==2 && fkCaps.scope==quesail::ForeignKeyReferenceScope::SameScopeOnly) return f;
        if (c==10 && fkCaps.scope!=quesail::ForeignKeyReferenceScope::CrossCatalogAndSchema) return f;
    }
    if(kind==O::ForeignKey && c==6 && quesail::usesOracleSql(driver))return f;
    if((kind==O::Check || kind==O::Trigger) && c==2){if(driver==K::SQLite || quesail::hasJdbcTableObjects(driver) || (kind==O::Check && driver==K::Firebird) || (kind==O::Trigger && (quesail::isMySqlFamily(driver))))return f;return f|Qt::ItemIsUserCheckable;}
    if(kind==O::Trigger && c==1)return f;
    return f|Qt::ItemIsEditable;
}
bool TableObjectModel::setData(const QModelIndex& i,const QVariant& v,int role){if(!i.isValid() || i.row()>=objects.size())return false;auto f=flags(i);int c=i.column();auto& o=objects[i.row()];if(role==Qt::CheckStateRole){if(!(f&Qt::ItemIsUserCheckable))return false;bool checked=v.toInt()==Qt::Checked;if(kind==O::Index && c==2)o.unique=checked;
        else if (kind==O::Index && c==7 && hasUniqueConstraintControl(driver)) {
            o.constraint = checked;
            if (checked) {
                o.unique = true;
                o.method.clear();
                o.tablespace.clear();
            }
        }else if(kind==O::ForeignKey && c==7)o.deferrable=checked;else if(kind==O::ForeignKey && c==8){o.initiallyDeferred=checked;if(checked)o.deferrable=true;}else o.enabled=checked;
    }else if(role==Qt::EditRole){if(!(f&Qt::ItemIsEditable))return false;auto text=v.toString();try{if(c==0)o.name=text.trimmed();else if(kind==O::Index){if(c==1){o.expression=text.trimmed();if(driver==K::Ignite3)o.columns.clear();}if(c==3){o.method=text.trimmed();if(nonUniqueDamengIndex(driver, o.method))o.unique=false;}if(c==4){if(driver==K::Snowflake)o.referenceColumns=quesail::parseIdentifierList(text,driver);else o.predicate=text.trimmed();}if(c==5)o.comment=text;if(c==6)o.sql=text.trimmed();if(isTablespaceColumn(c))o.tablespace=text.trimmed();}
        else if(kind==O::ForeignKey){if(c==1)o.columns=quesail::parseIdentifierList(text,driver);if (c == 2 && o.referenceSchema != text.trimmed()) {
            o.referenceSchema = text.trimmed();
            o.referenceTable.clear();
            o.referenceColumns.clear();
        }
        if (c == 3 && o.referenceTable != text.trimmed()) {
            o.referenceTable = text.trimmed();
            o.referenceColumns.clear();
        }
        if (c==10 && o.referenceDatabase!=text.trimmed()) {
            o.referenceDatabase=text.trimmed();
            o.referenceSchema.clear();
            o.referenceTable.clear();
            o.referenceColumns.clear();
        }if(c==4)o.referenceColumns=quesail::parseIdentifierList(text,driver);if(c==5)o.onDelete=text.trimmed();if(c==6)o.onUpdate=text.trimmed();o.sql.clear();}
        else if(kind==O::Check){if(c==1)o.expression=text.trimmed();o.sql.clear();}
    }catch(const std::exception&){return false;}}else return false;
    if(kind==O::Check || kind==O::ForeignKey || (o.constraint && c!=6))o.sql.clear();emit dataChanged(index(i.row(),0),index(i.row(),columnCount()-1));return true;
}
void TableObjectModel::resetObjects(const QVector<quesail::TableObject>& values){beginResetModel();objects.clear();for(auto& o:values)if(o.kind==kind)objects<<o;endResetModel();}
void TableObjectModel::append(const quesail::TableObject& o){if(objects.size()>=512)return;auto r=objects.size();beginInsertRows({},r,r);objects<<o;endInsertRows();}
void TableObjectModel::remove(int r){if(r<0 || r>=objects.size() || !objects[r].protectedReason.isEmpty())return;beginRemoveRows({},r,r);objects.removeAt(r);endRemoveRows();}
QStringList TableObjectModel::choices(int c)const {if(kind==O::ForeignKey && (c==5 || c==6)){if(driver==K::DuckDb)return {"NO ACTION"};if(quesail::usesOracleSql(driver))return c==5?QStringList{"NO ACTION","CASCADE","SET NULL"}:QStringList{"NO ACTION"};
        if(driver==K::Db2)return c==5?QStringList{"NO ACTION","RESTRICT","CASCADE","SET NULL"}:QStringList{"NO ACTION","RESTRICT"};
        if(driver==K::Firebird)return {"NO ACTION","CASCADE","SET NULL","SET DEFAULT"};if(driver==K::SQLServer || driver==K::Dameng)return {"NO ACTION","CASCADE","SET NULL","SET DEFAULT"};if(quesail::isMySqlFamily(driver))return {"NO ACTION","RESTRICT","CASCADE","SET NULL"};return {"NO ACTION","RESTRICT","CASCADE","SET NULL","SET DEFAULT"};}
    if (kind==O::Index && c==3 && driver==K::GBase8a) return {"HASH","GLOBAL HASH"};
    if (kind==O::Index && c==3 && driver==K::Phoenix) return {"GLOBAL","LOCAL"};
    if (kind==O::Index && c==3 && driver==K::Ignite3) return {"SORTED","HASH"};
    if(kind==O::Index && c==3){if(driver==K::BigQuery)return {"SEARCH","VECTOR IVF","VECTOR TREE_AH"};if(driver==K::Dameng)return {"NORMAL","FULLTEXT","SPATIAL","BITMAP"};if(driver==K::DuckDb)return {"ART"};if(driver==K::TiDB)return {"BTREE"};if(driver==K::GoldenDb)return {"BTREE","GLOBAL","FULLTEXT"};if(quesail::isMySqlFamily(driver))return {"BTREE","HASH","FULLTEXT","SPATIAL"};if(driver==K::PostgreSQL)return {"btree","hash","gin","gist","spgist","brin"};if(driver==K::CockroachDb)return {"btree","gin"};if(driver==K::YugabyteDb)return {"lsm"};if(driver==K::OpenGauss || quesail::usesPostgresTableDesignJdbc(driver))return {"btree","hash","gin","gist"};if(driver==K::Firebird)return {"ASCENDING","DESCENDING"};if(driver==K::SQLServer)return {"NONCLUSTERED","CLUSTERED"};}return {};
}
