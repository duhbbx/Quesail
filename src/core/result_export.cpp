#include "quesail/intersystems.hpp"
#include "quesail/i18n.hpp"
#include "dremio.hpp"
#include "quesail/informix.hpp"
#include "quesail/questdb.hpp"
#include "quesail/tdengine.hpp"
#include "quesail/cnosdb.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/spanner.hpp"
#include "quesail/hana.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/warehouse_data_edit.hpp"
#include "quesail/result_export.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/xlsx_codec.hpp"
#include "quesail/vector_service.hpp"
#include "jdbc_catalog.hpp"
#include "ignite3_objects.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "clickhouse_table.hpp"
#include "databend_table.hpp"
#include "quesail/manticore.hpp"
#include "quesail/access.hpp"
#include "quesail/cql_values.hpp"
#include "quesail/table_design.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include <algorithm>
#include <QBuffer>
#include <QDate>
#include <QDateTime>
#include <QTime>
#include <QSaveFile>
#include <QFileInfo>
#include <QDir>
#include <QJsonDocument>
#include <QJsonArray>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QtEndian>
#include <cmath>
#include <stdexcept>
namespace quesail {
namespace {
[[noreturn]] void fail(const QString& message){throw std::runtime_error(message.toStdString());}
QString text(const QVariant& value){return value.userType()==QMetaType::QByteArray?QString::fromLatin1(value.toByteArray().toHex()):value.toString();}
QString literal(const QVariant& value,DatabaseKind kind){if(!value.isValid() || value.isNull())return "NULL";if(value.userType()==QMetaType::QByteArray){auto bytes=value.toByteArray();auto hex=QString::fromLatin1(bytes.toHex());if(usesPostgresResultValues(kind))return "decode('"+hex+"','hex')";if(kind==DatabaseKind::SQLServer || kind==DatabaseKind::Dameng)return "0x"+hex;if(usesOracleSql(kind) || kind==DatabaseKind::YashanDb){if(bytes.size()>2000)fail("Oracle SQL 导出二进制单元格超过 2000 字节，请使用 JSON / CSV 或数据库原生导出");return "HEXTORAW('"+hex+"')";}return "X'"+hex+"'";}
    if(value.userType()==QMetaType::Bool)return usesPostgresResultValues(kind)?(value.toBool()?"TRUE":"FALSE"):(value.toBool()?"1":"0");if(value.userType()==QMetaType::Int || value.userType()==QMetaType::LongLong || value.userType()==QMetaType::UInt || value.userType()==QMetaType::ULongLong)return value.toString();if(value.userType()==QMetaType::Double){if(!std::isfinite(value.toDouble()))fail("SQL 导出不支持非有限浮点数");return QString::number(value.toDouble(),'g',17);}auto s=value.toString();if(s.contains(QChar(0)))fail("SQL 文本中含空字符，请使用二进制 / JSON 导出");if(quesail::isMySqlFamily(kind))return "CONVERT(X'"+QString::fromLatin1(s.toUtf8().toHex())+"' USING utf8mb4)";
    if((usesOracleSql(kind) || kind==DatabaseKind::YashanDb) && s.toUtf8().size()>3500){
        QStringList clobParts;
        int pos=0;
        const int n=s.size();
        while(pos<n){
            int chunkEnd=pos;
            int chunkBytes=0;
            while(chunkEnd<n){
                const QChar ch=s.at(chunkEnd);
                const bool isSurrogate=ch.isHighSurrogate() && chunkEnd+1<n && s.at(chunkEnd+1).isLowSurrogate();
                const int stepChars=isSurrogate?2:1;
                const int utf8Bytes=isSurrogate?4:(ch.unicode()<0x80?1:(ch.unicode()<0x800?2:3));
                const int literalBytes=utf8Bytes+(ch==QLatin1Char('\'')?1:0);
                if(chunkEnd>pos && chunkBytes+literalBytes>3500)break;
                chunkBytes+=literalBytes;
                chunkEnd+=stepChars;
            }
            QString part=s.mid(pos,chunkEnd-pos);
            part.replace(QLatin1Char('\''),QStringLiteral("''"));
            clobParts.append(QStringLiteral("TO_CLOB('%1')").arg(part));
            pos=chunkEnd;
        }
        return clobParts.join(QStringLiteral(" || "));
    }
    if(usesPostgresResultValues(kind))s.replace("\\","\\\\");s.replace("'","''");return (usesPostgresResultValues(kind)?"E'":kind==DatabaseKind::SQLServer?"N'":"'")+s+"'";}
QString informixInsertValue(const QVariant& value, const QString& columnType) {
    if (!value.isValid() || value.isNull()) return "NULL";
    TableColumn column;
    column.type=columnType;
    if (!informixScalarColumn(column) || value.userType()==QMetaType::QByteArray)
        fail("Informix 缓存 SQL 导出只支持可以无损还原的标量字段。");
    const auto scalar=value.toString();
    const auto type=columnType.section('(',0,0).simplified().toUpper();
    if (type=="BOOLEAN") {
        if (QStringList{"true","t","1"}.contains(scalar.toLower())) return "'t'";
        if (QStringList{"false","f","0"}.contains(scalar.toLower())) return "'f'";
        fail("无法还原 Informix BOOLEAN 值。");
    }
    if (type=="DATE") {
        const auto date=QDate::fromString(scalar,Qt::ISODate);
        if (!date.isValid()) fail("无法还原 Informix DATE 值。");
        return QString("MDY(%1,%2,%3)").arg(date.month()).arg(date.day()).arg(date.year());
    }
    if (type.startsWith("DATETIME")) {
        static const QRegularExpression dateTime(R"(\A([0-9]{4}-[0-9]{2}-[0-9]{2})[ T]([0-9]{2}:[0-9]{2}:[0-9]{2})(?:\.([0-9]{1,5}))?\z)");
        const auto parts = dateTime.match(scalar);
        if (!parts.hasMatch() || !QDate::fromString(parts.captured(1),Qt::ISODate).isValid() ||
            !QTime::fromString(parts.captured(2),Qt::ISODate).isValid()) fail("无法无损还原 Informix DATETIME 值。");
        const auto fraction=parts.captured(3);
        return "DATETIME("+parts.captured(1)+" "+parts.captured(2)+(fraction.isEmpty() ?
            ") YEAR TO SECOND" : "."+fraction+") YEAR TO FRACTION("+QString::number(fraction.size())+")");
    }
    if (!type.contains("CHAR")) {
        static const QRegularExpression number(R"(\A[+-]?[0-9]+(?:\.[0-9]+)?(?:[Ee][+-]?[0-9]+)?\z)");
        if (!number.match(scalar).hasMatch()) fail("无法还原 Informix 数值。");
        return scalar;
    }
    return literal(value,DatabaseKind::Informix);
}
QString sqliteInsertValue(const QVariant& value) {
    constexpr auto driver = DatabaseKind::SQLite;
    if (value.userType() == QMetaType::QByteArray)
        return "X'" + QString::fromLatin1(value.toByteArray().toHex()) + "'";
    if (!value.isValid() || value.isNull()) return "NULL";
    if (value.userType() == QMetaType::Float || value.userType() == QMetaType::Double) {
        const auto numeric = value.toDouble();
        if (std::isinf(numeric)) return numeric < 0 ? "-9.0e999" : "9.0e999";
        if (std::isnan(numeric)) return "NULL";
        auto spelling = QString::number(numeric, 'g', 17);
        if (!spelling.contains('.') && !spelling.contains('e')) spelling += ".0";
        return spelling;
    }
    const auto text = value.toString();
    if (text.contains(QChar(0)))
        return "CAST(X'" + QString::fromLatin1(text.toUtf8().toHex()) + "' AS TEXT)";
    return literal(value, driver);
}
QString oracleString(QString value) {
    if (value.contains(QChar(0))) fail("Oracle SQL 文本含空字符，请使用 JSON 导出");
    value.replace("'", "''");
    return "'" + value + "'";
}

QString embeddedJdbcInsertValue(const QVariant& value,const QString& type,DatabaseKind driver) {
    if (!value.isValid() || value.isNull()) return "NULL";
    const auto spelling=type.simplified().toUpper();
    const auto base=spelling.section('(',0,0).trimmed();
    const auto scalar=value.toString();
    if (base=="BOOLEAN" || value.userType()==QMetaType::Bool) {
        const auto boolean=scalar.toUpper();
        if (boolean=="TRUE" || boolean=="1") return "TRUE";
        if (boolean=="FALSE" || boolean=="0") return "FALSE";
        fail("无法还原布尔缓存值。");
    }
    static const QSet<QString> numbers{"TINYINT","SMALLINT","INTEGER","INT","BIGINT","DECIMAL","DEC","NUMERIC",
        "DOUBLE","DOUBLE PRECISION","REAL","FLOAT"};
    if (numbers.contains(base)) {
        static const QRegularExpression numeric(R"(\A[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[Ee][+-]?[0-9]+)?\z)");
        if (!numeric.match(scalar).hasMatch()) fail("无法精确还原数值缓存。");
        return scalar;
    }
    if (QStringList{"DATE","TIME","TIMESTAMP","TIME WITH TIME ZONE","TIMESTAMP WITH TIME ZONE","TIMESTAMP WITH LOCAL TIME ZONE"}.contains(base)) {
        static const QRegularExpression temporal(R"(\A(?:DATE|(?:TIME|TIMESTAMP)(?:\([0-9]{1,2}\))?(?: WITH (?:LOCAL )?TIME ZONE)?)\z)");
        if (!temporal.match(spelling).hasMatch()) fail("无法验证日期时间字段类型。");
        if (driver==DatabaseKind::Ignite3) {
            if (!ignite3SqlTemporalPrecisionSupported(spelling))
                fail("Ignite 3 SQL 导出会截断亚毫秒日期时间，请使用原生记录 API。");
            auto timestamp=scalar;
            if (timestamp.size()>10 && timestamp[10]=='T') timestamp[10]=' ';
            if (timestamp.endsWith('Z')) timestamp.chop(1);
            static const QRegularExpression trailingZeroes(R"((\.\d{3})0+\z)");
            timestamp.replace(trailingZeroes,QStringLiteral("\\1"));
            static const QRegularExpression subMilliseconds(R"(\.\d{4,}\z)");
            if (subMilliseconds.match(timestamp).hasMatch()) fail("Ignite 3 SQL 导出只支持毫秒时间精度。");
            auto target=spelling;
            if (target.startsWith("TIMESTAMP") && !target.contains('(')) target.insert(9,"(3)");
            if (target=="TIME") target="TIME(3)";
            return "CAST("+literal(timestamp,driver)+" AS "+target+")";
        }
        return "CAST("+literal(scalar,driver)+" AS "+spelling+")";
    }
    if ((driver==DatabaseKind::Ignite3 || driver==DatabaseKind::Ignite2) && base=="UUID")
        return "CAST("+literal(scalar,driver)+" AS UUID)";
    if (driver==DatabaseKind::Ignite3 && (base=="PERIOD" || base=="DURATION"))
        fail("Ignite 3 区间缓存值请使用 CSV 或 JSON 导出。");
    if (spelling.contains("ARRAY") || spelling.contains("OBJECT") || spelling.startsWith("ROW") ||
        spelling=="XML") fail("SQL 导出需要能精确还原的标量字段。");
    return literal(value,driver);
}

QString db2InsertValue(const QVariant& value, const QString& spelling) {
    constexpr auto driver = DatabaseKind::Db2;
    if (!value.isValid() || value.isNull()) return "NULL";
    const auto type = spelling.trimmed().toUpper();
    const auto base = type.section('(',0,0).trimmed();
    if (value.userType() == QMetaType::QByteArray) {
        const auto bytes = value.toByteArray();
        if (bytes.size() > 16336) fail("Db2 二进制字面量超过 16,336 字节，请使用 CSV 或 JSON。");
        const auto expression = QString(type.endsWith("FOR BIT DATA") ? "X'" : "BX'") +
            QString::fromLatin1(bytes.toHex()) + "'";
        return base == "BLOB" ? "BLOB("+expression+")" : expression;
    }
    const auto text = value.toString();
    if (text.toUtf8().size() > 32672) fail("Db2 文本字面量超过 32,672 字节，请使用 CSV 或 JSON。");
    if (base == "BOOLEAN" || value.userType()==QMetaType::Bool) {
        const auto boolean = text.toUpper();
        if (boolean=="TRUE" || boolean=="1") return "TRUE";
        if (boolean=="FALSE" || boolean=="0") return "FALSE";
        fail("Db2 BOOLEAN 缓存格式无效。");
    }
    if (base == "DECFLOAT") return "DECFLOAT("+literal(text,driver)+", 34)";
    if (base == "XML") return "XMLPARSE(DOCUMENT "+literal(text,driver)+" PRESERVE WHITESPACE)";
    static const QSet<QString> numeric{"SMALLINT","INTEGER","INT","BIGINT","DECIMAL","DEC","NUMERIC","DOUBLE","REAL","FLOAT"};
    if (numeric.contains(base)) {
        static const QRegularExpression number(R"(\A[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?\z)");
        if (!number.match(text).hasMatch()) fail("Db2 数字缓存无法生成精确 SQL。");
        return text;
    }
    return literal(value,driver);
}

QString mysqlInsertValue(const QVariant& value, const QString& spelling, DatabaseKind kind) {
    if (!value.isValid() || value.isNull()) return "NULL";
    auto type = spelling.trimmed().toUpper().section('(', 0, 0).trimmed();
    if (type.endsWith(" UNSIGNED")) type.chop(9);
    static const QSet<QString> numeric{"TINYINT","SMALLINT","MEDIUMINT","INT","INTEGER","BIGINT",
        "DECIMAL","NUMERIC","FLOAT","DOUBLE","REAL","YEAR"};
    if (numeric.contains(type)) {
        if (value.userType() == QMetaType::Double) return literal(value, kind);
        const auto digits = value.toString();
        static const QRegularExpression number(R"(^[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?$)");
        if (!number.match(digits).hasMatch()) fail("数字缓存格式无法生成精确 SQL");
        return digits;
    }
    if (isBitColumnType(spelling)) {
        if (value.userType() == QMetaType::QByteArray) {
            const auto bytes = value.toByteArray();
            if (bytes.isEmpty() || bytes.size() > 8) fail("BIT 缓存格式无效");
            return "0x" + QString::fromLatin1(bytes.toHex());
        }
        return formatBitCellValue(value, spelling);
    }
    if (type == "GEOMETRY") {
        if (value.userType() != QMetaType::QByteArray) fail("空间数据需要完整的二进制缓存");
        const auto bytes = value.toByteArray();
        if (bytes.size() < 9 || bytes[4] != 1) fail("空间数据的 WKB 格式无效");
        const auto srid = qFromLittleEndian<quint32>(bytes.constData());
        const auto wkb = QString::fromLatin1(bytes.mid(4).toHex());
        const auto order = srid != 0 && usesStandardMySqlDialect(kind)
            ? QString(" /*!80012 , 'axis-order=long-lat' */") : QString{};
        return QString("ST_GeomFromWKB(X'%1', %2%3)").arg(wkb, QString::number(srid), order);
    }
    return literal(value, kind);
}

QString postgresInsertValue(const QVariant& value, const QString& spelling) {
    constexpr auto kind = DatabaseKind::PostgreSQL;
    if (!value.isValid() || value.isNull()) return "NULL";
    auto type = spelling.trimmed().toLower().section('(', 0, 0).trimmed();
    // Native PostGIS results already carry SRID in EWKB/EWKT. Only restore
    // missing metadata on a plain WKT value with an explicit scalar typmod.
    if (value.userType()==QMetaType::QString && spelling.contains('(') &&
        (type.endsWith("geometry") || type.endsWith("geography"))) {
        static const QRegularExpression spatialType(
            R"re(\A\s*(?:(?:[a-z_][a-z0-9_$]*|"(?:[^"]|"")+")\s*\.\s*)?(?:geometry|geography)\s*\(\s*[a-z]+\s*,\s*([1-9][0-9]{0,5})\s*\)\s*\z)re",
            QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression plainWkt(
            R"(\A\s*(?:point|linestring|polygon|multipoint|multilinestring|multipolygon|geometrycollection|circularstring|compoundcurve|curvepolygon|multicurve|multisurface|polyhedralsurface|triangle|tin)\s*(?:zm|z|m)?\s*(?:\(|empty\b))",
            QRegularExpression::CaseInsensitiveOption);
        const auto spatial=spatialType.match(spelling);
        if (spatial.hasMatch() && plainWkt.match(value.toString()).hasMatch())
            return literal("SRID="+spatial.captured(1)+";"+value.toString(),kind);
    }
    // PostgreSQL JDBC reports native type aliases instead of format_type().
    if (type=="int2") type="smallint";
    else if (type=="int4") type="integer";
    else if (type=="int8") type="bigint";
    else if (type=="float4") type="real";
    else if (type=="float8") type="double precision";
    else if (type=="bool") type="boolean";
    static const QSet<QString> numeric{"smallint","integer","bigint","numeric","decimal","real","double precision","oid"};
    static const QRegularExpression digits(R"(\A[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?\z)");
    if (numeric.contains(type)) {
        const auto number = value.toString();
        if (digits.match(number).hasMatch()) {
            if (type == "real" || type == "double precision")
                return literal(number, kind) + "::" + type;
            return number;
        }
        if ((type == "real" || type == "double precision" || type == "numeric") &&
            QStringList{"NaN","Infinity","-Infinity"}.contains(number))
            return literal(number, kind) + "::" + type;
        fail("PostgreSQL 数字缓存格式无法生成精确 SQL。");
    }
    if (type == "boolean") {
        const auto boolean = value.toString().toLower();
        if (boolean == "t" || boolean == "true" || boolean == "1") return "TRUE";
        if (boolean == "f" || boolean == "false" || boolean == "0") return "FALSE";
        fail("PostgreSQL boolean 缓存格式无效。");
    }
    if (type == "money") fail("money 缓存受来源地区格式影响，请在查询中转为 numeric 后导出。");
    return literal(value, kind);
}

QString duckDbInsertValue(const QVariant& value,const QString& spelling) {
    if (!value.isValid() || value.isNull()) return "NULL";
    const auto type=spelling.simplified().toUpper();
    if (type=="BLOB" && value.userType()==QMetaType::QByteArray)
        return "from_hex('"+QString::fromLatin1(value.toByteArray().toHex())+"')";
    const auto content=value.toString();
    if (type=="VARCHAR")
        return "decode(from_hex('"+QString::fromLatin1(content.toUtf8().toHex())+"'))";
    static const QSet<QString> scalars{"BOOLEAN","TINYINT","SMALLINT","INTEGER","BIGINT","UTINYINT","USMALLINT","UINTEGER","UBIGINT",
        "HUGEINT","UHUGEINT","FLOAT","DOUBLE","DATE","TIME","TIME WITH TIME ZONE","TIMESTAMP","TIMESTAMP_S",
        "TIMESTAMP_MS","TIMESTAMP_NS","TIMESTAMP WITH TIME ZONE","INTERVAL"};
    static const QRegularExpression decimal(R"(^DECIMAL\([0-9]{1,2},[0-9]{1,2}\)$)");
    if ((!scalars.contains(type) && !decimal.match(type).hasMatch()) || value.userType()==QMetaType::QByteArray ||
        content.contains(QChar::Null)) fail("此 DuckDB 缓存字段需要显式转换为可导出类型。");
    return "CAST("+literal(content,DatabaseKind::DuckDb)+" AS "+type+")";
}

QString sqlServerInsertValue(const QVariant& value, const QString& spelling) {
    constexpr auto kind = DatabaseKind::SQLServer;
    auto type = spelling.trimmed().section('(', 0, 0).trimmed().toUpper();
    if (type=="BOOLEAN") type="BIT";
    if (type == "ROWVERSION" || type == "TIMESTAMP")
        fail("SQL Server 自动生成 rowversion，请在导出 SQL 前从结果中移除此列。");
    if (!value.isValid() || value.isNull()) return "NULL";
    static const QSet<QString> exact{"TINYINT","SMALLINT","INT","INTEGER","BIGINT","DEC","DECIMAL","NUMERIC","MONEY","SMALLMONEY"};
    static const QSet<QString> approx{"FLOAT","REAL"};
    static const QRegularExpression fixed(R"(\A[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)\z)");
    static const QRegularExpression scientific(R"(\A[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?\z)");
    const auto data = value.toString();
    if (exact.contains(type) || approx.contains(type)) {
        if (approx.contains(type) && value.userType() == QMetaType::Double) return literal(value, kind);
        if (!(exact.contains(type) ? fixed : scientific).match(data).hasMatch())
            fail("SQL Server 数字缓存格式无法生成精确 SQL。");
        return approx.contains(type) ? "CONVERT(" + type + ", " + literal(data, kind) + ")" : data;
    }
    if (type == "BIT") {
        if (data == "1" || data.compare("true", Qt::CaseInsensitive) == 0) return "1";
        if (data == "0" || data.compare("false", Qt::CaseInsensitive) == 0) return "0";
        fail("SQL Server BIT 缓存格式无效。");
    }
    if (type == "GEOMETRY" || type == "GEOGRAPHY" || type == "HIERARCHYID") {
        if (value.userType() != QMetaType::QByteArray) fail("SQL Server 专用类型需要完整的二进制缓存。");
        return "CONVERT(" + type + ", " + literal(value, kind) + ")";
    }
    if (value.userType() == QMetaType::QByteArray) {
        if (type == "BINARY" || type == "VARBINARY" || type == "IMAGE")
            return literal(value, kind);
        fail("SQL Server 未知二进制类型无法生成可还原的 INSERT。");
    }
    static const QSet<QString> dateTimes{"DATETIME","SMALLDATETIME","DATETIME2","DATETIMEOFFSET"};
    if (dateTimes.contains(type) || type == "DATE" || type == "TIME") {
        static const QRegularExpression date(R"(\A[0-9]{4}-[0-9]{2}-[0-9]{2}\z)");
        static const QRegularExpression time(R"(\A[0-9]{2}:[0-9]{2}:[0-9]{2}(?:\.[0-9]{1,7})?\z)");
        static const QRegularExpression dateTime(R"(\A([0-9]{4}-[0-9]{2}-[0-9]{2})[ T]([0-9]{2}:[0-9]{2}:[0-9]{2}(?:\.[0-9]{1,7})?)(?: ?([+-][0-9]{2}:[0-9]{2}|Z))?\z)");
        auto iso = data.trimmed();
        if (dateTimes.contains(type)) {
            const auto match = dateTime.match(iso);
            if (!match.hasMatch() || match.captured(3).isEmpty() == (type == "DATETIMEOFFSET"))
                fail("SQL Server 日期时间缓存格式无效。");
            iso = match.captured(1) + 'T' + match.captured(2) + match.captured(3);
        } else if (!(type == "DATE" ? date : time).match(iso).hasMatch()) {
            fail("SQL Server 日期或时间缓存格式无效。");
        }
        auto castType = type;
        if (type == "DATETIME2" || type == "DATETIMEOFFSET" || type == "TIME") castType += "(7)";
        return "CONVERT(" + castType + ", " + literal(iso, kind) + ", 126)";
    }
    if (type == "SQL_VARIANT" || type.startsWith("ODBC TYPE ") || type.isEmpty())
        fail("SQL Server 缓存缺少可还原的原生字段类型。");
    // Encode control characters without placing SQL client batch markers on new lines.
    if (data.contains('\n') || data.contains('\r') || data.contains(QChar(0))) {
        QByteArray utf16(data.size() * 2, Qt::Uninitialized);
        for (qsizetype i = 0; i < data.size(); ++i)
            qToLittleEndian<quint16>(data.at(i).unicode(), utf16.data() + 2 * i);
        return "CONVERT(nvarchar(max), 0x" + QString::fromLatin1(utf16.toHex()) + ")";
    }
    return literal(value, kind);
}

QString databricksInsertValue(const QVariant& value,const QString& spelling) {
    if (!value.isValid() || value.isNull()) return "NULL";
    if (value.userType()==QMetaType::QByteArray)
        return "UNHEX('"+QString::fromLatin1(value.toByteArray().toHex())+"')";
    const auto type=spelling.trimmed().toUpper();
    const auto base=type.section('(',0,0).trimmed();
    const auto text=value.toString();
    if (base=="BOOLEAN" || value.userType()==QMetaType::Bool) {
        if (text.compare("true",Qt::CaseInsensitive)==0 || text=="1") return "TRUE";
        if (text.compare("false",Qt::CaseInsensitive)==0 || text=="0") return "FALSE";
        fail("Databricks 布尔缓存格式无效。");
    }
    if (base=="BINARY" || base=="VARBINARY") {
        static const QRegularExpression hex(R"(\A(?:[0-9a-fA-F]{2})*\z)");
        if (!hex.match(text).hasMatch()) fail("Databricks 二进制缓存需要十六进制值。");
        return "UNHEX("+databricksLiteral(text)+")";
    }
    const auto str=[&] {return "DECODE(UNHEX('"+QString::fromLatin1(text.toUtf8().toHex())+"'),'UTF-8')";};
    if (QStringList{"BYTE","SHORT","INT","INTEGER","LONG","BIGINT","TINYINT","SMALLINT","REAL","FLOAT","DOUBLE","DECIMAL","NUMERIC"}.contains(base)) {
        static const QRegularExpression number(R"(\A[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?\z)");
        if (number.match(text).hasMatch()) return text;
        if ((base=="DOUBLE" || base=="FLOAT" || base=="REAL") &&
            QStringList{"NAN","INFINITY","-INFINITY"}.contains(text.toUpper()))
            return "CAST("+databricksLiteral(text)+" AS DOUBLE)";
        fail("Databricks 数值缓存格式无效。");
    }
    if (base=="DATE" || base=="TIMESTAMP" || base=="TIMESTAMP_NTZ" || base=="TIMESTAMP_LTZ")
        return "CAST("+str()+" AS "+base+")";
    if (base=="VARIANT") return "PARSE_JSON("+str()+")";
    if (base.startsWith("ARRAY") || base.startsWith("MAP") || base.startsWith("STRUCT")) {
        if (!type.contains('<') || QJsonDocument::fromJson(text.toUtf8()).isNull())
            fail("复合字段需要完整的 JSON 值和类型，请使用表导出。");
        return "FROM_JSON("+str()+","+databricksLiteral(spelling)+")";
    }
    if (value.userType()==QMetaType::Double || value.userType()==QMetaType::LongLong ||
        value.userType()==QMetaType::Int || value.userType()==QMetaType::ULongLong || value.userType()==QMetaType::UInt)
        return literal(value,DatabaseKind::DatabricksSql);
    return str();
}

QString snowflakeInsertValue(const QVariant& value,const QString& spelling) {
    if (!value.isValid() || value.isNull()) return "NULL";
    const auto type=spelling.trimmed().section('(',0,0).trimmed().toUpper();
    if (value.userType()==QMetaType::QByteArray)
        return "TO_BINARY('"+QString::fromLatin1(value.toByteArray().toHex())+"','HEX')";
    const auto data=value.toString();
    if (data.contains(QChar(0))) fail("Snowflake 文本含空字符，请使用 JSON 导出。");
    const auto quoted=snowflakeLiteral(data);
    if (type=="VARIANT") return "PARSE_JSON("+quoted+")";
    if (type=="OBJECT" || type=="ARRAY") return "CAST(PARSE_JSON("+quoted+") AS "+type+")";
    if (type=="GEOGRAPHY" || type=="GEOMETRY") return "TO_"+type+"("+quoted+")";
    if (type=="BINARY" || type=="VARBINARY") {
        static const QRegularExpression hex(R"(\A(?:[0-9A-Fa-f]{2})*\z)");
        if (!hex.match(data).hasMatch()) fail("Snowflake 二进制缓存需要完整的十六进制值。");
        return "TO_BINARY("+quoted+",'HEX')";
    }
    if (type=="BOOLEAN") {
        if (data=="1" || data.compare("true",Qt::CaseInsensitive)==0) return "TRUE";
        if (data=="0" || data.compare("false",Qt::CaseInsensitive)==0) return "FALSE";
        fail("Snowflake 布尔缓存格式无效。");
    }
    if (QStringList{"NUMBER","INTEGER","BIGINT","DECIMAL","NUMERIC","DOUBLE","DOUBLE PRECISION","FLOAT","REAL"}.contains(type)) {
        static const QRegularExpression number(R"(\A[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?\z)");
        if (number.match(data).hasMatch()) return data;
        if (QStringList{"nan","inf","-inf","infinity","-infinity"}.contains(data.toLower()))
            return "CAST("+quoted+" AS FLOAT)";
        fail("Snowflake 数字缓存格式无效。");
    }
    if (QStringList{"DATE","TIME","TIMESTAMP_NTZ","TIMESTAMP_LTZ","TIMESTAMP_TZ"}.contains(type))
        return "TO_"+type+"("+quoted+")";
    if (type=="VECTOR") fail("请将向量转换为可重建的表达式后导出 SQL。");
    return quoted;
}

QString oracleLobText(const QString& text, bool national) {
    if (text.isEmpty()) return national ? "TO_NCLOB(EMPTY_CLOB())" : "EMPTY_CLOB()";
    QStringList parts;
    // Each UTF-16 unit can take up to 3 UTF-8 bytes; leave room for quoting.
    for (qsizetype start = 0; start < text.size();) {
        auto length = qMin<qsizetype>(1000, text.size() - start);
        if (start + length < text.size() && text.at(start + length - 1).isHighSurrogate()) --length;
        parts << (national ? "TO_NCLOB(N" : "TO_CLOB(") + oracleString(text.mid(start, length)) + ")";
        start += length;
    }
    return parts.join(" || ");
}

QString typedInsertRow(const QString& prefix, const QVector<QVariant>& row, const QStringList& types, DatabaseKind kind) {
    const bool dameng = kind == DatabaseKind::Dameng;
    const bool yashan = kind == DatabaseKind::YashanDb;
    static const QRegularExpression number(R"(^[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?$)");
    static const QRegularExpression date(R"(^[0-9]{4}-[0-9]{2}-[0-9]{2}(?: [0-9]{2}:[0-9]{2}:[0-9]{2})?$)");
    static const QRegularExpression timestamp(R"(^[0-9]{4}-[0-9]{2}-[0-9]{2} [0-9]{2}:[0-9]{2}:[0-9]{2}(?:\.[0-9]{1,9})?(?: [+-][0-9]{2}:[0-9]{2})?$)");
    static const QSet<QString> numericTypes{"NUMBER", "NUMERIC", "DECIMAL", "DEC", "TINYINT",
        "SMALLINT", "INT", "INTEGER", "BIGINT", "REAL", "DOUBLE", "DOUBLE PRECISION", "FLOAT",
        "BINARY_FLOAT", "BINARY_DOUBLE", "PLS_INTEGER", "BINARY_INTEGER"};
    QStringList fields, declarations, prepare, release;
    for (int col = 0; col < row.size(); ++col) {
        const auto& value = row[col];
        const auto type = types.value(col).trimmed().toUpper();
        const auto base = type.section('(', 0, 0).trimmed();
        if (!value.isValid() || value.isNull()) {
            fields << "NULL";
            continue;
        }
        const auto data = value.toString();
        if ((type == "BLOB" || (dameng && type == "IMAGE")) && value.userType() == QMetaType::QByteArray) {
            const auto bytes = value.toByteArray();
            if (bytes.isEmpty()) fields << "EMPTY_BLOB()";
            else if (!dameng && bytes.size() <= 2000) fields << "TO_BLOB(HEXTORAW('" + QString::fromLatin1(bytes.toHex()) + "'))";
            else {
                const auto lob = "quesail_blob_" + QString::number(col + 1);
                declarations << "  " + lob + " BLOB;";
                prepare << "  SYS.DBMS_LOB.CREATETEMPORARY(" + lob + ", TRUE" +
                    (dameng || yashan ? QString{} : QString(", SYS.DBMS_LOB.CALL")) + ");";
                for (qsizetype start = 0; start < bytes.size(); start += 2000) {
                    const auto chunk = bytes.mid(start, 2000);
                    const auto hex = QString::fromLatin1(chunk.toHex());
                    const auto binary = dameng ? "0x" + hex : "HEXTORAW('" + hex + "')";
                    prepare << "  SYS.DBMS_LOB.WRITEAPPEND(" + lob + ", " + QString::number(chunk.size()) +
                        ", " + binary + ");";
                }
                release << "  SYS.DBMS_LOB.FREETEMPORARY(" + lob + ");";
                fields << lob;
            }
        } else if (dameng && (type == "CLOB" || type == "TEXT") && !data.isEmpty()) {
            const auto lob = "quesail_clob_" + QString::number(col + 1);
            declarations << "  " + lob + " CLOB;";
            prepare << "  SYS.DBMS_LOB.CREATETEMPORARY(" + lob + ", TRUE);";
            for (qsizetype start = 0; start < data.size();) {
                auto count = qMin<qsizetype>(1000,data.size()-start);
                if (start + count < data.size() && data.at(start + count - 1).isHighSurrogate()) --count;
                const auto chunk = oracleString(data.mid(start,count));
                prepare << "  SYS.DBMS_LOB.WRITEAPPEND(" + lob + ", LENGTH(" + chunk + "), " + chunk + ");";
                start += count;
            }
            release << "  SYS.DBMS_LOB.FREETEMPORARY(" + lob + ");";
            fields << lob;
        } else if (type == "CLOB" || type == "NCLOB" || (dameng && type == "TEXT")) {
            fields << oracleLobText(data, type == "NCLOB");
        } else if (type == "DATE") {
            if (!date.match(data).hasMatch()) fail("Oracle DATE 缓存格式无法生成精确 SQL");
            fields << (data.size() == 10 ? "DATE " + oracleString(data) : "CAST(TIMESTAMP " + oracleString(data) + " AS DATE)");
        } else if (type.startsWith("TIMESTAMP") || (dameng && type.startsWith("DATETIME"))) {
            if (!timestamp.match(data).hasMatch()) fail("Oracle TIMESTAMP 缓存格式无法生成精确 SQL");
            fields << "TIMESTAMP " + oracleString(data);
        } else if (numericTypes.contains(base)) {
            if (!number.match(data).hasMatch()) fail("数字缓存格式无法生成精确 SQL");
            fields << data + (!dameng && !yashan && type == "BINARY_FLOAT" ? "f" : !dameng && !yashan && type == "BINARY_DOUBLE" ? "d" : "");
        } else if (type == "BOOLEAN" || (dameng && isBitColumnType(type))) {
            const auto v = data.toUpper();
            if (v != "TRUE" && v != "FALSE" && v != "1" && v != "0") fail("Oracle BOOLEAN 缓存格式无法生成精确 SQL");
            const bool enabled = v == "TRUE" || v == "1";
            fields << (isBitColumnType(type) ? (enabled ? "1" : "0") : (enabled ? "TRUE" : "FALSE"));
        } else if (type == "INTERVAL DAY TO SECOND" || type == "INTERVAL YEAR TO MONTH") {
            fields << (type == "INTERVAL DAY TO SECOND" ? "TO_DSINTERVAL(" : "TO_YMINTERVAL(") + oracleString(data) + ")";
        } else if (type == "NCHAR" || type == "NVARCHAR2" || type.startsWith("NCHAR(") || type.startsWith("NVARCHAR2(")) {
            if (data.toUtf8().size() > 4000) fail("Oracle SQL 导出国家字符列超过 4000 字节");
            fields << "N" + oracleString(data);
        } else {
            fields << literal(value, kind);
        }
    }
    const auto insert = prefix + fields.join(", ") + ");";
    if (declarations.isEmpty()) return insert + '\n';
    return "DECLARE\n" + declarations.join('\n') + "\nBEGIN\n" + prepare.join('\n') + "\n  " +
        insert + '\n' + release.join('\n') + "\nEND;\n/\n";
}
}

QJsonValue serializeCellToJsonValue(const QVariant& value,
                                    DatabaseKind kind,
                                    const QString& columnType,
                                    bool wrapExportTypes) {
    if (!value.isValid() || value.isNull())
        return QJsonValue(QJsonValue::Null);
    if (wrapExportTypes && isBitColumnType(columnType)) {
        const QString bitText = formatBitCellValue(value, columnType);
        bool ok = false;
        const quint64 numeric = bitText.toULongLong(&ok);
        if (ok && numeric <= 9007199254740991ULL)
            return QJsonValue(qint64(numeric));
        return bitText;
    }
    if (wrapExportTypes && supportsVectorService(kind) && columnType == "JSON") {
        const auto nested = QJsonDocument::fromJson(value.toString().toUtf8());
        if (nested.isArray()) return nested.array();
        if (nested.isObject()) return nested.object();
        return QJsonValue::fromVariant(value);
    }
    const int type = value.userType();
    if (type == QMetaType::QDate) {
        const QDate d = value.toDate();
        return d.isValid() ? QJsonValue(d.toString(Qt::ISODate)) : QJsonValue(value.toString());
    }
    if (type == QMetaType::QTime) {
        const QTime t = value.toTime();
        if (!t.isValid())
            return QJsonValue(value.toString());
        return QJsonValue(t.toString(t.msec() != 0 ? Qt::ISODateWithMs : Qt::ISODate));
    }
    if (type == QMetaType::QDateTime) {
        const QDateTime dt = value.toDateTime();
        if (!dt.isValid())
            return QJsonValue(value.toString());
        return QJsonValue(dt.toString(dt.time().msec() != 0 ? Qt::ISODateWithMs : Qt::ISODate));
    }
    if (type == QMetaType::Double || type == QMetaType::Float) {
        const double d = value.toDouble();
        if (std::isnan(d))
            return QStringLiteral("NaN");
        if (std::isinf(d))
            return d > 0.0 ? QStringLiteral("Infinity") : QStringLiteral("-Infinity");
        return QJsonValue(d);
    }
    if (type == QMetaType::QByteArray) {
        if (wrapExportTypes)
            return QJsonObject{{"base64", QString::fromLatin1(value.toByteArray().toBase64())}};
        return QString::fromLatin1(value.toByteArray().toHex());
    }
    if ((type == QMetaType::LongLong &&
         (value.toLongLong() > 9007199254740991LL || value.toLongLong() < -9007199254740991LL)) ||
        type == QMetaType::ULongLong) {
        if (wrapExportTypes)
            return QJsonObject{{"integer", value.toString()}};
        return value.toString();
    }
    return QJsonValue::fromVariant(value);
}

namespace {
QJsonValue jsonExportValue(const QVariant& value, DatabaseKind kind, const QString& columnType) {
    return serializeCellToJsonValue(value, kind, columnType, true);
}

QString markdownText(QString value) {
    value.replace(QStringLiteral("\r\n"), QStringLiteral("<br>"));
    value.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    value.replace(QLatin1Char('\n'), QStringLiteral("<br>"));
    value.replace(QLatin1Char('|'), QStringLiteral("\\|"));
    return value;
}

XlsxSheetData resultToXlsxSheet(const QueryResult& result, const QString& tableName, const ExportOptions& options = {}) {
    if (result.columns.isEmpty()) fail("结果没有可导出的列");
    for (const auto& row : result.rows) {
        if (row.size() != result.columns.size()) fail("结果列数不一致");
    }
    XlsxSheetData sheet;
    sheet.name = tableName.trimmed().isEmpty() ? QStringLiteral("Result") : tableName.trimmed();
    sheet.columns = result.columns;
    sheet.rows = result.rows;
    QVector<int> bitCols;
    for (int i = 0; i < result.columnTypes.size() && i < result.columns.size(); ++i) {
        if (isBitColumnType(result.columnTypes.at(i)))
            bitCols.push_back(i);
    }
    if (!bitCols.isEmpty()) {
        for (auto& row : sheet.rows) {
            for (int c : bitCols) {
                if (c < row.size() && row.at(c).isValid() && !row.at(c).isNull())
                    row[c] = formatBitCellValue(row.at(c), result.columnTypes.value(c));
            }
        }
    }
    if (options.xlsxHeaderMode == XlsxHeaderMode::NameAndComment) {
        for (int i = 0; i < sheet.columns.size(); ++i) {
            const QString comment = options.columnComments.value(i).trimmed();
            if (!comment.isEmpty())
                sheet.columns[i] = sheet.columns[i] + QStringLiteral(" (") + comment + QLatin1Char(')');
        }
    } else if (options.xlsxHeaderMode == XlsxHeaderMode::TwoRowNameAndComment) {
        QVector<QVariant> commentRow;
        commentRow.reserve(sheet.columns.size());
        for (int i = 0; i < sheet.columns.size(); ++i)
            commentRow << options.columnComments.value(i).trimmed();
        sheet.rows.prepend(std::move(commentRow));
    }
    return sheet;
}

void writeResult(QIODevice& target, const QueryResult& result, ResultExportFormat format,
                 DatabaseKind kind, const QString& tableName, const TaskContext& context,
                 const QString& schema = {}, bool header = true, bool postgresIdentity = false,
                 const QString& database = {}, const ExportOptions& options = {}) {
    if (result.columns.isEmpty()) fail("结果没有可导出的列");
    if (format == ResultExportFormat::Xlsx) {
        const auto bytes = writeXlsxBytes({resultToXlsxSheet(result, tableName, options)}, context.cancel, context.report);
        if (target.write(bytes) != bytes.size()) fail(target.errorString());
        return;
    }
    const bool customSql=format==ResultExportFormat::Sql && isGenericJdbc(kind);
    if (customSql) {
        kind=cachedSqlDialect(kind,result);
        if (kind==DatabaseKind::Unknown)
            fail("此 JDBC 结果没有已确认的 SQL 方言，请使用 CSV 或 JSON。");
        if (result.columnTypes.size()!=result.columns.size() ||
            std::any_of(result.columnTypes.cbegin(),result.columnTypes.cend(),[](const auto& type) {
                return type.trimmed().isEmpty();
            }))
            fail("JDBC 结果未提供完整的列类型，请使用 CSV 或 JSON。");
        if (result.cellTruncated) fail("含有截断单元格的 JDBC 缓存无法生成 SQL。");
    }
    const auto check = [&] { if (context.cancel->load()) fail("导出已停止"); };
    const auto write = [&](const QByteArray& bytes) {
        check();
        if (target.write(bytes) != bytes.size()) fail(target.errorString());
    };
    const auto csv = [](QString value) {
        value.replace('"', "\"\"");
        return '"' + value + '"';
    };
    QString prefix;
    bool postgresSettings = false;
    if (format == ResultExportFormat::Json) {
        write("{\"columns\":" + QJsonDocument(QJsonArray::fromStringList(result.columns)).toJson(QJsonDocument::Compact)
              + ",\n\"rows\":[");
    } else if (format == ResultExportFormat::Ndjson) {
        // NDJSON writes one JSON object per row with no wrapper header.
    } else if (format == ResultExportFormat::Csv) {
        QStringList headers;
        for (const auto& name : result.columns) headers << csv(name);
        write((headers.join(',') + "\r\n").toUtf8());
    } else if (format == ResultExportFormat::Markdown) {
        QStringList headers, separators;
        headers.reserve(result.columns.size());
        separators.reserve(result.columns.size());
        for (const auto& name : result.columns) {
            headers << markdownText(name);
            separators << QStringLiteral("---");
        }
        write(("| " + headers.join(" | ") + " |\n").toUtf8());
        write(("| " + separators.join(" | ") + " |\n").toUtf8());
    } else if (format == ResultExportFormat::Html) {
        const QString title = tableName.trimmed().isEmpty() ? QStringLiteral("Quesail 查询结果") : tableName.trimmed();
        write(("<!DOCTYPE html>\n<html lang=\"zh-CN\">\n<head>\n<meta charset=\"utf-8\">\n<title>" +
               title.toHtmlEscaped() +
               "</title>\n<style>\n"
               "body{font-family:-apple-system,BlinkMacSystemFont,\"Segoe UI\",\"PingFang SC\",sans-serif;margin:24px;color:#1e293b;background:#f8fafc;}\n"
               "table{border-collapse:collapse;width:100%;background:#ffffff;font-size:13px;box-shadow:0 1px 3px rgba(15,23,42,.08);}\n"
               "th,td{border:1px solid #cbd5e1;padding:7px 10px;text-align:left;vertical-align:top;white-space:pre-wrap;word-break:break-word;}\n"
               "th{background:#f1f5f9;font-weight:600;color:#0f172a;}\n"
               "tr:nth-child(even) td{background:#f8fafc;}\n"
               "td.null{color:#94a3b8;font-style:italic;}\n"
               "</style>\n</head>\n<body>\n<table>\n<thead><tr>").toUtf8());
        for (const auto& name : result.columns)
            write(("<th>" + name.toHtmlEscaped() + "</th>").toUtf8());
        write("</tr></thead>\n<tbody>\n");
    } else {
        if (tableName.trimmed().isEmpty()) fail("SQL 导出需要目标表名");
        const bool manticore=kind==DatabaseKind::ManticoreSearch;
        const bool quest=kind==DatabaseKind::QuestDb;
        const bool access=kind==DatabaseKind::Access;
        const bool bigquery=kind==DatabaseKind::BigQuery;
        const bool spanner=isSpanner(kind);
        const bool clickhouse=kind==DatabaseKind::ClickHouse;
        const bool databend=kind==DatabaseKind::Databend;
        const bool olap=hasOlapWorkbench(kind);
        const bool typed=isStreamingSql(kind) || isInterSystems(kind) || kind==DatabaseKind::HsqlDb || kind==DatabaseKind::Derby || kind==DatabaseKind::Ignite3 || kind==DatabaseKind::Ignite2 || isTrinoFamily(kind) || quest || kind==DatabaseKind::SunDb || kind==DatabaseKind::Oscar || kind==DatabaseKind::XuguDb || kind==DatabaseKind::Redshift || usesInformixObjectCatalog(kind) || kind==DatabaseKind::Firebird || kind==DatabaseKind::KwDb || kind==DatabaseKind::CnosDb || kind==DatabaseKind::Tdengine || kind==DatabaseKind::SQLite || usesRemoteSqliteDialect(kind) || isMySqlFamily(kind) || isCqlFamily(kind) ||
            kind==DatabaseKind::SQLServer || kind==DatabaseKind::Db2 || kind==DatabaseKind::DuckDb || kind==DatabaseKind::Snowflake || kind==DatabaseKind::DatabricksSql ||
            kind==DatabaseKind::Hive || usesTranswarpWarehouse(kind) || usesSparkObjectDialect(kind) || kind==DatabaseKind::Impala ||
            usesPostgresResultValues(kind) || kind==DatabaseKind::Phoenix || manticore || access || bigquery || spanner || clickhouse || databend || olap || kind==DatabaseKind::SapHana;
        if (typed && result.cellTruncated)
            fail("请重新读取完整字段。含有截断单元格的缓存无法生成 SQL。");
        const auto quoting = options.minimalIdentifierQuoting ? IdentifierQuoting::Minimal : IdentifierQuoting::Always;
        QStringList columns;
        QSet<QString> columnNames;
        for (const auto& name : result.columns) {
            if (typed) {
                const auto folded = manticore ? manticoreCreatedName(name) :
                    kind==DatabaseKind::SQLite || usesRemoteSqliteDialect(kind) ? QString::fromUtf8(name.toUtf8().toLower()) :
                    usesPostgresResultValues(kind) || kind==DatabaseKind::SpannerPostgres || isStreamingSql(kind) || isInterSystems(kind) || usesInformixObjectCatalog(kind) || kind==DatabaseKind::SunDb || kind==DatabaseKind::Oscar || kind==DatabaseKind::XuguDb || kind==DatabaseKind::Redshift || kind==DatabaseKind::Firebird || isCqlFamily(kind) || clickhouse || kind==DatabaseKind::Db2 || kind==DatabaseKind::HsqlDb || kind==DatabaseKind::Derby || kind==DatabaseKind::Ignite3 || kind==DatabaseKind::Ignite2 || kind==DatabaseKind::Snowflake ? name : name.toCaseFolded();
                if (name.isEmpty() || columnNames.contains(folded))
                    fail("SQL 导出需要不同的列名，请为结果中的重复列设置别名");
                columnNames.insert(folded);
            }
            columns << (manticore ? manticoreName(name,true) : access ? accessIdentifier(name) : bigquery ? bigQueryIdentifier(name) : quoteIdentifier(name, kind, quoting));
        }
        if (header) {
            write("-- Quesail: cached result only; binary values preserved.\n");
            if (kind==DatabaseKind::Ignite3 &&
                std::any_of(result.columnTypes.cbegin(),result.columnTypes.cend(),[](const auto& type) {
                    return type.contains("WITH LOCAL TIME ZONE");
                }))
                write("-- Ignite 3: execute with the client statement time zone set to UTC.\n");
            if (kind == DatabaseKind::Oracle)
                write("-- SQL*Plus: run SET DEFINE OFF and SET SQLBLANKLINES ON before importing.\n");
            if (result.truncated || result.cellTruncated)
                write("-- WARNING: result/cells are truncated; this is not a full data backup.\n");
        }
        const auto catalog=(isTrinoFamily(kind) || kind==DatabaseKind::Snowflake || kind==DatabaseKind::DatabricksSql || usesSparkObjectDialect(kind)) && !database.isEmpty() && !schema.isEmpty()
            ? quoteIdentifier(database,kind,quoting)+'.' : QString{};
        if (manticore && (!schema.isEmpty() || !database.isEmpty())) fail("Manticore 目标表没有数据库或 Schema 限定。");
        if (access && !schema.isEmpty()) fail("Access 文件内没有独立 Schema。");
        QString bigQueryTable;
        if (bigquery) {
            if (!database.isEmpty() && !schema.isEmpty()) bigQueryDatasetName(database,schema);
            QStringList parts;
            if (!database.isEmpty() && !schema.isEmpty()) parts<<database;
            if (!schema.isEmpty()) parts<<schema;
            parts<<tableName;
            if (tableName.contains('.') || tableName.contains('*')) fail("请输入单个 BigQuery 目标表名。");
            bigQueryTable=bigQueryIdentifier(parts.join('.'));
        }
        const auto table = manticore ? manticoreName(tableName) : access ? accessIdentifier(tableName) :
            bigquery ? bigQueryTable : kind==DatabaseKind::Dremio ?
            dremioQualifiedPath(dremioPathParts(schema) + QStringList{tableName}) : catalog+((schema.isEmpty() || quest) ? QString{} : quoteIdentifier(schema, kind, quoting) + '.') + quoteIdentifier(tableName, kind, quoting);
        if (header && kind==DatabaseKind::Phoenix) write("-- Phoenix UPSERT changes rows with an existing key.\n");
        prefix = QString(kind==DatabaseKind::Phoenix?"UPSERT INTO ":"INSERT INTO ") + table + " (" + columns.join(", ") + ")" +
            (kind==DatabaseKind::ClickHouse || kind==DatabaseKind::Snowflake || kind==DatabaseKind::Hive || usesTranswarpWarehouse(kind) || usesSparkObjectDialect(kind) || kind==DatabaseKind::Impala ? " SELECT " : postgresIdentity ? " OVERRIDING SYSTEM VALUE VALUES (" : " VALUES (");
        if (header && usesPostgresResultValues(kind) && !result.postgresOutputSettings.isEmpty()) {
            postgresSettings = true;
            write("BEGIN;\n");
            for (const auto* key : {"DateStyle", "IntervalStyle", "TimeZone"}) {
                const auto setting = result.postgresOutputSettings.value(QString::fromLatin1(key));
                if (!setting.isEmpty())
                    write((QString("SET LOCAL ") + QString::fromLatin1(key) + " TO " + literal(setting, kind) + ";\n").toUtf8());
            }
        }
    }
    qint64 done = 0;
    if (context.report) context.report({done, result.rows.size(), TaskUnit::Rows, "正在写入文件"});
    for (const auto& row : result.rows) {
        check();
        if (row.size() != result.columns.size()) fail("结果列数不一致");
        if (format == ResultExportFormat::Json) {
            QJsonArray values;
            for (qsizetype column = 0; column < row.size(); ++column)
                values << jsonExportValue(row.at(column), kind, result.columnTypes.value(column));
            if (done) write(",\n");
            write(QJsonDocument(values).toJson(QJsonDocument::Compact));
        } else if (format == ResultExportFormat::Ndjson) {
            QJsonObject obj;
            for (qsizetype column = 0; column < row.size(); ++column)
                obj.insert(result.columns.at(column),
                           jsonExportValue(row.at(column), kind, result.columnTypes.value(column)));
            write(QJsonDocument(obj).toJson(QJsonDocument::Compact) + '\n');
        } else if (format == ResultExportFormat::Markdown) {
            QStringList cells;
            cells.reserve(row.size());
            for (int column = 0; column < row.size(); ++column) {
                const auto& value = row.at(column);
                const QString colType = result.columnTypes.value(column);
                if (!value.isValid() || value.isNull()) {
                    cells << QStringLiteral("NULL");
                } else if (isBitColumnType(colType)) {
                    cells << markdownText(formatBitCellValue(value, colType));
                } else {
                    cells << markdownText(text(value));
                }
            }
            write(("| " + cells.join(" | ") + " |\n").toUtf8());
        } else if (format == ResultExportFormat::Html) {
            QString line = QStringLiteral("<tr>");
            for (int column = 0; column < row.size(); ++column) {
                const auto& value = row.at(column);
                const QString colType = result.columnTypes.value(column);
                if (!value.isValid() || value.isNull())
                    line += QStringLiteral("<td class=\"null\">NULL</td>");
                else if (isBitColumnType(colType))
                    line += QStringLiteral("<td>") + formatBitCellValue(value, colType).toHtmlEscaped() + QStringLiteral("</td>");
                else
                    line += QStringLiteral("<td>") + text(value).toHtmlEscaped() + QStringLiteral("</td>");
            }
            line += QStringLiteral("</tr>\n");
            write(line.toUtf8());
        } else if (format == ResultExportFormat::Sql && (usesOracleSql(kind) || usesSchemaOnlyJdbc(kind))) {
            write(typedInsertRow(prefix, row, result.columnTypes, kind).toUtf8());
        } else {
            QStringList fields;
            for (int column = 0; column < row.size(); ++column) {
                const auto& value = row[column];
                if (format == ResultExportFormat::Csv) {
                    const QString colType = result.columnTypes.value(column);
                    if (!value.isValid() || value.isNull()) {
                        fields << (options.csvNullText.isEmpty() ? QString{} : csv(options.csvNullText));
                    } else {
                        QString raw = isBitColumnType(colType) ? formatBitCellValue(value, colType) : text(value);
                        if (options.escapeSpreadsheetFormulas)
                            raw = escapeSpreadsheetFormulaCell(raw);
                        fields << csv(raw);
                    }
                }
                else if (kind==DatabaseKind::ManticoreSearch) {
                    TableColumn field;
                    field.name=result.columns[column];
                    field.type=result.columnTypes.value(column);
                    fields<<manticoreValue(value,field);
                } else if (kind==DatabaseKind::Tdengine) {
                    fields<<tdengineLiteral(value,result.columnTypes.value(column));
                } else if (kind==DatabaseKind::CnosDb) {
                    fields<<cnosDbLiteral(value,result.columnTypes.value(column));
                } else if (kind==DatabaseKind::QuestDb) {
                    fields<<questDbInsertLiteral(value,result.columnTypes.value(column));
                } else if (kind==DatabaseKind::HsqlDb || kind==DatabaseKind::Derby || kind==DatabaseKind::Ignite3 || kind==DatabaseKind::Ignite2) {
                    fields<<embeddedJdbcInsertValue(value,result.columnTypes.value(column),kind);
                } else if (isH2Family(kind)) {
                    const auto type=result.columnTypes.value(column).trimmed().toUpper();
                    if (!value.isValid() || value.isNull()) fields<<"NULL";
                    else if (type=="JSON") {
                        const auto bytes=value.userType()==QMetaType::QByteArray ? value.toByteArray() : value.toString().toUtf8();
                        fields<<"X'"+QString::fromLatin1(bytes.toHex())+"' FORMAT JSON";
                    } else if (type.contains("ARRAY") || type.startsWith("ROW") || type=="JAVA_OBJECT") {
                        fail("H2 缓存 SQL 导出需要标量列。复杂类型请使用原生 SCRIPT 导出。");
                    } else if (value.userType()!=QMetaType::QByteArray && value.toString().contains(QChar::Null)) {
                        fields<<"UTF8TOSTRING(X'"+QString::fromLatin1(value.toString().toUtf8().toHex())+"')";
                    } else fields<<(customSql ? embeddedJdbcInsertValue(value,type,kind) : literal(value,kind));
                } else if (kind==DatabaseKind::Dremio) {
                    fields<<dremioScalarSql(value,result.columnTypes.value(column));
                } else if (isTrinoFamily(kind)) {
                    const auto type=result.columnTypes.value(column);
                    if (!value.isValid() || value.isNull()) fields << "NULL";
                    else if (type.compare("varbinary",Qt::CaseInsensitive)==0) {
                        if (value.userType()!=QMetaType::QByteArray) fail("二进制字段需要完整的二进制缓存。");
                        fields << "X'"+QString::fromLatin1(value.toByteArray().toHex())+"'";
                    } else {
                        const auto text=value.toString();
                        if (!trinoScalarType(type) || value.userType()==QMetaType::QByteArray || text.contains(QChar::Null))
                            fail(quesail::trText(QStringLiteral("Trino SQL 导出需要可精确表示的标量字段。请先转换此列：%1")).arg(result.columns[column]));
                        fields << "CAST("+literal(text,kind)+" AS "+type+")";
                    }
                } else if (kind==DatabaseKind::Phoenix) {
                    fields<<phoenixScalarSql(value,result.columnTypes.value(column));
                } else if (kind==DatabaseKind::SapHana) {
                    fields<<hanaValueSql(value,result.columnTypes.value(column));
                } else if (isInterSystems(kind)) {
                    TableColumn field;
                    field.type=result.columnTypes.value(column);
                    if (!value.isNull() && (!interSystemsScalar(field) || value.userType()==QMetaType::QByteArray ||
                        value.toString().contains(QChar::Null)))
                        fail(quesail::trText(QStringLiteral("InterSystems SQL 导出需要可无损表示的标量字段：%1")).arg(result.columns[column]));
                    fields<<literal(value,kind);
                } else if (kind==DatabaseKind::SpannerPostgres || isStreamingSql(kind)) {
                    auto type=result.columnTypes.value(column).simplified().toLower();
                    if (type=="int8") type="bigint";
                    else if (type=="float4") type="real";
                    else if (type=="float8" || type=="double") type="double precision";
                    else if (type=="bool") type="boolean";
                    if (!value.isNull() && value.userType()==QMetaType::QByteArray) {
                        if (type!="bytea" && type!="varbinary")
                            fail("此二进制类型无法生成可还原的 INSERT。");
                        fields<<"'\\x"+QString::fromLatin1(value.toByteArray().toHex())+"'::bytea";
                    } else if (kind==DatabaseKind::Materialize && !value.isNull() &&
                               QStringList{"uint2","uint4","uint8"}.contains(type)) {
                        bool valid=false;
                        value.toString().toULongLong(&valid);
                        if (!valid) fail("Materialize 无符号整数缓存格式无效。");
                        fields<<"CAST("+literal(value.toString(),kind)+" AS "+type+")";
                    } else {
                        fields<<postgresInsertValue(value,type);
                    }
                } else if (kind==DatabaseKind::Spanner) {
                    auto type=result.columnTypes.value(column).section('(',0,0).trimmed().toUpper();
                    if (type=="FLOAT32" || type=="REAL")
                        fields<<(value.isNull()?QString("NULL"):"CAST("+bigQueryString(value.toString())+" AS FLOAT32)");
                    else {
                        if (type=="BIGINT") type="INT64";
                        else if (type=="DECIMAL") type="NUMERIC";
                        else if (type=="VARCHAR") type="STRING";
                        else if (type=="VARBINARY") type="BYTES";
                        else if (type=="BOOLEAN") type="BOOL";
                        else if (type=="DOUBLE") type="FLOAT64";
                        fields<<bigQueryValueSql(value,type);
                    }
                } else if (kind==DatabaseKind::BigQuery) {
                    fields<<bigQueryValueSql(value,result.columnTypes.value(column));
                } else if (kind==DatabaseKind::Access) {
                    fields<<accessValueSql(value,result.columnTypes.value(column));
                } else if (isMySqlFamily(kind))
                    fields << mysqlInsertValue(value, result.columnTypes.value(column), kind);
                else if (kind == DatabaseKind::SQLServer)
                    fields << sqlServerInsertValue(value, result.columnTypes.value(column));
                else if (kind==DatabaseKind::Snowflake)
                    fields<<snowflakeInsertValue(value,result.columnTypes.value(column));
                else if (kind==DatabaseKind::DatabricksSql ||
                         (usesSparkObjectDialect(kind) && result.columnTypes.value(column).contains('<')))
                    fields<<databricksInsertValue(value,result.columnTypes.value(column));
                else if (kind==DatabaseKind::Hive || usesTranswarpWarehouse(kind) || usesSparkObjectDialect(kind) || kind==DatabaseKind::Impala) {
                    TableColumn field;
                    field.name=result.columns[column];
                    field.type=result.columnTypes.value(column);
                    fields<<warehouseValueSql(value,field);
                }
                else if (usesPostgresResultValues(kind) || kind==DatabaseKind::KwDb)
                    fields << postgresInsertValue(value, result.columnTypes.value(column));
                else if (kind==DatabaseKind::SQLite || usesRemoteSqliteDialect(kind))
                    fields << sqliteInsertValue(value);
                else if (usesInformixObjectCatalog(kind))
                    fields << informixInsertValue(value,result.columnTypes.value(column));
                else if (kind==DatabaseKind::Firebird || kind==DatabaseKind::SunDb || kind==DatabaseKind::Oscar || kind==DatabaseKind::XuguDb || kind==DatabaseKind::Redshift) {
                    if (!value.isValid() || value.isNull()) fields << "NULL";
                    else if (value.userType()==QMetaType::Bool) fields << (value.toBool() ? "TRUE" : "FALSE");
                    else if (value.userType()==QMetaType::QVariantList || value.userType()==QMetaType::QVariantMap)
                        fail("数组或结构值无法直接写入此数据库的 SQL INSERT 文件。");
                    else {
                        if (kind==DatabaseKind::SunDb && value.userType()==QMetaType::QDate) {
                            fields << "DATE "+literal(value,kind);
                            continue;
                        }
                        if (kind==DatabaseKind::SunDb && value.userType()==QMetaType::QTime) {
                            fields << "TIME "+literal(value,kind);
                            continue;
                        }
                        const auto type=result.columnTypes.value(column).trimmed().toUpper();
                        const auto scalar=value.toString();
                        static const QRegularExpression number(R"(\A[+-]?[0-9]+(?:\.[0-9]+)?(?:[Ee][+-]?[0-9]+)?\z)");
                        if ((type.startsWith("DECIMAL") || type.startsWith("NUMERIC") || type.startsWith("DECFLOAT") ||
                             type.startsWith("INT128")) && number.match(scalar).hasMatch()) fields << scalar;
                        else fields << literal(value,kind);
                    }
                } else if (kind==DatabaseKind::DuckDb)
                    fields << duckDbInsertValue(value,result.columnTypes.value(column));
                else if (hasOlapWorkbench(kind) || kind==DatabaseKind::GBase8a)
                    fields << olapValue(value,result.columnTypes.value(column));
                else if (kind==DatabaseKind::Databend)
                    fields << databendScalar(value,result.columnTypes.value(column));
                else if (kind==DatabaseKind::ClickHouse)
                    fields << clickHouseCachedValue(value,result.columnTypes.value(column));
                else if (kind==DatabaseKind::Db2)
                    fields << db2InsertValue(value,result.columnTypes.value(column));
                else if (isCqlFamily(kind))
                    fields << cqlValueSql(value,result.columnTypes.value(column));
                else
                    fields << literal(value, kind);
            }
            if (format == ResultExportFormat::Csv) write((fields.join(',') + "\r\n").toUtf8());
            else write((prefix + fields.join(", ") + (kind==DatabaseKind::ClickHouse || kind==DatabaseKind::Snowflake || kind==DatabaseKind::Hive || usesTranswarpWarehouse(kind) || usesSparkObjectDialect(kind) || kind==DatabaseKind::Impala ? ";\n" : ");\n")).toUtf8());
        }
        ++done;
        if (context.report && (done % 64 == 0 || done == result.rows.size()))
            context.report({done, result.rows.size(), TaskUnit::Rows, "正在写入文件"});
    }
    if (postgresSettings) write("COMMIT;\n");
    if (format == ResultExportFormat::Json) {
        write(QByteArray("],\n\"truncated\":") + (result.truncated ? "true" : "false")
              + ",\n\"cellTruncated\":" + (result.cellTruncated ? "true" : "false") + "}\n");
    } else if (format == ResultExportFormat::Html) {
        write("</tbody>\n</table>\n</body>\n</html>\n");
    }
}
}

DatabaseKind cachedSqlDialect(DatabaseKind connectionKind,const QueryResult& result) {
    if (!isGenericJdbc(connectionKind)) return connectionKind;
    using K=DatabaseKind;
    static const QMap<QString,K> products{
        {"postgresql",K::PostgreSQL}, {"microsoft sql server",K::SQLServer},
        {"h2",K::H2}, {"hsql database engine",K::HsqlDb}, {"apache derby",K::Derby},
    };
    return products.value(result.jdbcProduct.toLower(),K::Unknown);
}

QByteArray exportResult(const QueryResult& result, ResultExportFormat format, DatabaseKind kind,
                        const QString& tableName, const ExportOptions& options) {
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    writeResult(buffer, result, format, kind, tableName, {cancellation(), {}}, {}, true, false, {}, options);
    return bytes;
}

QByteArray exportInsertRows(const QueryResult& result, DatabaseKind kind, const QString& schema,
                            const QString& tableName, const Cancellation& cancel, bool postgresIdentity,
                            const QString& database, const ExportOptions& options) {
    if (result.truncated || result.cellTruncated) fail("不能将截断的数据写入 SQL 转储");
    QByteArray bytes;
    QBuffer buffer(&bytes);
    buffer.open(QIODevice::WriteOnly);
    writeResult(buffer, result, ResultExportFormat::Sql, kind, tableName, {cancel, {}}, schema, false, postgresIdentity, database, options);
    return bytes;
}

TableInsertProjection projectTableInsert(const QueryResult& original, const TableDefinition& table, DatabaseKind kind) {
    const bool custom=isGenericJdbc(kind);
    if (custom) {
        kind=cachedSqlDialect(kind,original);
        if (kind==DatabaseKind::Unknown) fail("此 JDBC 结果没有已确认的 SQL 方言。");
    }
    if (kind==DatabaseKind::Tdengine && table.engine=="SUPER_TABLE")
        fail("超级表的采样记录属于子表。请使用整表 SQL 转储恢复原有子表");
    TableInsertProjection output;
    output.result.jdbcProduct=original.jdbcProduct;
    output.result.postgresOutputSettings = original.postgresOutputSettings;
    output.result.truncated = original.truncated;
    output.result.cellTruncated = original.cellTruncated;
    QVector<int> projected;
    for (int i = 0; i < original.columns.size(); ++i) {
        const auto& name = original.columns.at(i);
        const auto c = std::find_if(table.columns.cbegin(), table.columns.cend(),
            [&](const auto& column) { return column.name == name; });
        if (c == table.columns.cend()) fail("表数据缓存与字段定义不一致，请刷新后导出。");
        if (kind==DatabaseKind::ClickHouse ? !clickHouseStoredField(*c) :
            (!c->autoIncrement && !c->protectedReason.isEmpty()) ||
                (custom && kind==DatabaseKind::SQLServer &&
                    QStringList{"TIMESTAMP","ROWVERSION"}.contains(c->type.toUpper()))) continue;
        if (custom && c->autoIncrement && kind==DatabaseKind::Derby)
            fail("JDBC 目录无法确认目标表允许写入此标识列，请使用显式投影或 CSV 导出。");
        projected << i;
        output.result.columns << name;
        output.result.columnTypes << ((custom || usesPostgresResultValues(kind) || kind==DatabaseKind::DuckDb ||
            kind==DatabaseKind::Databend) ? original.columnTypes.value(i) : c->type);
        output.identityInsert |= c->autoIncrement &&
            (kind == DatabaseKind::SQLServer || c->generation == "ALWAYS" ||
                (custom && (kind==DatabaseKind::PostgreSQL || isH2Family(kind) || kind==DatabaseKind::HsqlDb)));
    }
    if (projected.isEmpty()) fail("结果没有可写入的字段。");
    output.result.rows.reserve(original.rows.size());
    for (const auto& row : original.rows) {
        if (row.size() != original.columns.size()) fail("结果列数不一致。");
        QVector<QVariant> values;
        values.reserve(projected.size());
        for (const auto i : projected) values << row.at(i);
        output.result.rows << std::move(values);
    }
    return output;
}


TaskResult exportResultFile(const QString& path, const QueryResult& result, ResultExportFormat format,
                            DatabaseKind kind, const QString& tableName, const TaskContext& context,
                            const QString& schema, bool identityInsert, const QString& database,
                            const ExportOptions& options) {
    if (format == ResultExportFormat::Xlsx) {
        auto outcome = writeXlsxFile(path, {resultToXlsxSheet(result, tableName, options)}, context.cancel, context.report);
        if (outcome.cancelled)
            fail(outcome.error.isEmpty() ? QStringLiteral("导出已停止") : outcome.error);
        if (!outcome.error.isEmpty())
            fail(outcome.error);
        return outcome;
    }
    const auto dialect=cachedSqlDialect(kind,result);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) fail(file.errorString());
    if (identityInsert && dialect == DatabaseKind::SQLServer) {
        if (format != ResultExportFormat::Sql || tableName.trimmed().isEmpty())
            fail("标识列导出需要有效的目标表。");
        const auto quoting = options.minimalIdentifierQuoting ? IdentifierQuoting::Minimal : IdentifierQuoting::Always;
        const auto qualified = (schema.isEmpty() ? QString{} : quoteIdentifier(schema, dialect, quoting) + '.') +
                               quoteIdentifier(tableName, dialect, quoting);
        const auto writeSetting = [&](const QString& value) {
            const auto bytes = ("SET IDENTITY_INSERT " + qualified + " " + value + ";\n").toUtf8();
            if (file.write(bytes) != bytes.size()) fail(file.errorString());
        };
        writeSetting("ON");
        writeResult(file, result, format, kind, tableName, context, schema, true, false, {}, options);
        writeSetting("OFF");
    } else {
        const bool postgresIdentity = identityInsert && (usesTypedPgwireValues(dialect) || dialect==DatabaseKind::Firebird ||
            (isGenericJdbc(kind) && (isH2Family(dialect) || dialect==DatabaseKind::HsqlDb))) && dialect!=DatabaseKind::Doltgres;
        writeResult(file, result, format, kind, tableName, context, schema, true, postgresIdentity, database, options);
    }
    if (context.cancel->load()) fail("导出已停止");
    if (!file.commit()) fail(file.errorString());
    TaskResult outcome;
    outcome.detail = quesail::trText(QString("已导出 %1 行")).arg(result.rows.size());
    outcome.artifacts << path;
    return outcome;
}

QByteArray readBoundedClobChunks(
    quint64 totalChars, int maxBytes, bool *truncated,
    const std::function<QByteArray(quint64 charOffset, quint64 charCount)> &readChunk) {
    if (truncated)
        *truncated = false;
    if (maxBytes <= 0 || totalChars == 0 || !readChunk) {
        if (truncated && totalChars > 0)
            *truncated = true;
        return {};
    }

    QByteArray out;
    out.reserve(int(qMin<quint64>(totalChars * 2, quint64(maxBytes))));
    quint64 consumedChars = 0;

    while (consumedChars < totalChars) {
        const int remainingBytes = maxBytes - out.size();
        if (remainingBytes <= 0) {
            if (truncated)
                *truncated = true;
            break;
        }
        const quint64 remainingChars = totalChars - consumedChars;
        const quint64 requestChars = qMin<quint64>(
            remainingChars,
            qMax<quint64>(1, qMin<quint64>(32768, quint64(remainingBytes))));
        const QByteArray chunk = readChunk(consumedChars + 1, requestChars);
        if (chunk.isEmpty())
            break;

        if (out.size() + chunk.size() > maxBytes) {
            int keep = maxBytes - out.size();
            while (keep > 0 && (static_cast<unsigned char>(chunk.at(keep)) & 0xC0) == 0x80)
                --keep;
            if (keep > 0)
                out.append(chunk.constData(), keep);
            if (truncated)
                *truncated = true;
            break;
        }

        out.append(chunk);
        quint64 charsInChunk = 0;
        for (int i = 0; i < chunk.size(); ++i) {
            if ((static_cast<unsigned char>(chunk.at(i)) & 0xC0) != 0x80)
                ++charsInChunk;
        }
        if (charsInChunk == 0)
            charsInChunk = quint64(chunk.size());
        consumedChars += charsInChunk;
    }

    if (consumedChars < totalChars && out.size() >= maxBytes && truncated)
        *truncated = true;
    return out;
}

QString sanitizeXlsxSheetName(const QString& rawName, QSet<QString>& usedLowerNames) {
    QString base = rawName.trimmed();
    for (const QChar ch : {QLatin1Char('\\'), QLatin1Char('/'), QLatin1Char('?'),
                          QLatin1Char('*'), QLatin1Char('['), QLatin1Char(']'), QLatin1Char(':')}) {
        base.replace(ch, QLatin1Char('_'));
    }
    while (base.startsWith(QLatin1Char('\'')))
        base.remove(0, 1);
    while (base.endsWith(QLatin1Char('\'')))
        base.chop(1);
    base = base.trimmed();
    if (base.isEmpty())
        base = QStringLiteral("Sheet");
    QString candidate = base.left(31);
    int suffixNum = 2;
    while (usedLowerNames.contains(candidate.toLower())) {
        const QString suffix = QLatin1Char('_') + QString::number(suffixNum++);
        candidate = base.left(qMax(1, 31 - suffix.size())) + suffix;
    }
    usedLowerNames.insert(candidate.toLower());
    return candidate;
}

void exportMultiTableXlsxFile(const QString& path, const QVector<NamedQueryResult>& tables,
                              const TaskContext& context) {
    if (tables.isEmpty())
        fail("请至少选择一个可导出的结果集");
    QSet<QString> usedNames;
    QVector<XlsxSheetData> sheets;
    sheets.reserve(tables.size());
    for (const auto& entry : tables) {
        if (context.cancel && context.cancel->load())
            fail("导出已停止");
        const QString safeName = sanitizeXlsxSheetName(entry.sheetName, usedNames);
        sheets.push_back(resultToXlsxSheet(entry.result, safeName, entry.options));
    }
    const auto bytes = writeXlsxBytes(sheets, context.cancel, context.report);
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
        fail(file.errorString().isEmpty() ? QStringLiteral("写入 Excel 文件失败") : file.errorString());
}

bool isBitColumnType(const QString& columnType) {
    const QString clean = columnType.trimmed().toUpper();
    return clean == QLatin1String("BIT") || clean.startsWith(QLatin1String("BIT("));
}

QString formatBitCellValue(const QVariant& value, const QString& /*columnType*/) {
    if (!value.isValid() || value.isNull())
        return {};
    if (value.userType() == QMetaType::QByteArray) {
        const QByteArray bytes = value.toByteArray();
        if (bytes.isEmpty())
            return {};
        if (bytes.size() <= 8) {
            quint64 numeric = 0;
            for (const unsigned char b : bytes)
                numeric = (numeric << 8) | b;
            return QString::number(numeric);
        }
        return QStringLiteral("0x") + QString::fromLatin1(bytes.toHex());
    }
    if (value.userType() == QMetaType::Bool)
        return value.toBool() ? QStringLiteral("1") : QStringLiteral("0");
    if (value.userType() == QMetaType::Int || value.userType() == QMetaType::UInt ||
        value.userType() == QMetaType::LongLong || value.userType() == QMetaType::ULongLong)
        return value.toString();
    const QString s = value.toString().trimmed();
    if (s.compare(QLatin1String("true"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("1");
    if (s.compare(QLatin1String("false"), Qt::CaseInsensitive) == 0)
        return QStringLiteral("0");
    return s;
}

namespace {
QString dictQualifiedTableName(const TableDefinition& table) {
    if (!table.node.schema.trimmed().isEmpty())
        return table.node.schema.trimmed() + QLatin1Char('.') + table.node.object.trimmed();
    if (!table.node.database.trimmed().isEmpty())
        return table.node.database.trimmed() + QLatin1Char('.') + table.node.object.trimmed();
    return table.node.object.trimmed();
}

QString dictEscMd(QString text) {
    text.replace(QLatin1Char('|'), QStringLiteral("\\|"));
    text.replace(QStringLiteral("\r\n"), QStringLiteral(" "));
    text.replace(QLatin1Char('\n'), QStringLiteral(" "));
    return text.trimmed();
}
} // namespace

QString formatDataDictionaryMarkdown(const QVector<TableDefinition>& tables, const QString& title) {
    const QString heading = title.trimmed().isEmpty() ? QStringLiteral("Quesail 数据字典") : title.trimmed();
    QStringList out;
    out << QStringLiteral("# ") + heading << QString{};
    out << quesail::trText(QStringLiteral("- 表数量：**%1**")).arg(tables.size()) << QString{};

    if (!tables.isEmpty()) {
        out << QStringLiteral("## 目录") << QString{};
        out << QStringLiteral("| # | 表名 | 引擎 | 字段数 | 表注释 |");
        out << QStringLiteral("|---:|---|---|---:|---|");
        for (int i = 0; i < tables.size(); ++i) {
            const auto& t = tables.at(i);
            out << QStringLiteral("| %1 | %2 | %3 | %4 | %5 |")
                       .arg(i + 1)
                       .arg(dictEscMd(dictQualifiedTableName(t)),
                            dictEscMd(t.engine.isEmpty() ? QStringLiteral("-") : t.engine))
                       .arg(t.columns.size())
                       .arg(dictEscMd(t.comment));
        }
        out << QString{};
    }

    for (const auto& t : tables) {
        out << QStringLiteral("## ") + dictQualifiedTableName(t) << QString{};
        if (!t.comment.trimmed().isEmpty())
            out << QStringLiteral("> ") + dictEscMd(t.comment) << QString{};
        out << QStringLiteral("| 列名 | 类型 | 可空 | 主键 | 自增 | 默认值 | 注释 |");
        out << QStringLiteral("|---|---|---:|---:|---:|---|---|");
        for (const auto& col : t.columns) {
            out << QStringLiteral("| %1 | %2 | %3 | %4 | %5 | %6 | %7 |")
                       .arg(dictEscMd(col.name),
                            dictEscMd(col.type),
                            col.nullable ? QStringLiteral("YES") : QStringLiteral("NO"),
                            col.primaryKey > 0 ? QStringLiteral("PK%1").arg(col.primaryKey) : QStringLiteral("-"),
                            col.autoIncrement ? QStringLiteral("YES") : QStringLiteral("-"),
                            dictEscMd(col.defaultExpression),
                            dictEscMd(col.comment));
        }
        out << QString{};
        if (!t.objects.isEmpty()) {
            out << QStringLiteral("### 索引与约束") << QString{};
            for (const auto& obj : t.objects) {
                const QString kindLabel = obj.kind == TableObjectKind::ForeignKey ? QStringLiteral("FK")
                                        : obj.kind == TableObjectKind::Check ? QStringLiteral("CHECK")
                                        : obj.kind == TableObjectKind::Trigger ? QStringLiteral("TRIGGER")
                                        : (obj.unique ? QStringLiteral("UNIQUE INDEX") : QStringLiteral("INDEX"));
                const QString detail = obj.columns.isEmpty() ? obj.expression : obj.columns.join(QStringLiteral(", "));
                out << QStringLiteral("- `%1` [%2] %3").arg(obj.name, kindLabel, dictEscMd(detail));
            }
            out << QString{};
        }
        if (!t.partitions.isEmpty()) {
            out << QStringLiteral("### 分区信息") << QString{};
            for (const auto& part : t.partitions) {
                out << QStringLiteral("- `%1` (%2) %3").arg(part.name, part.partitioningType, dictEscMd(part.highValue));
            }
            out << QString{};
        }
    }
    return out.join(QLatin1Char('\n'));
}

QString formatDataDictionaryHtml(const QVector<TableDefinition>& tables, const QString& title) {
    const QString heading = title.trimmed().isEmpty() ? QStringLiteral("Quesail 数据字典") : title.trimmed();
    QStringList out;
    out << QStringLiteral("<!DOCTYPE html><html lang=\"zh-CN\"><head><meta charset=\"utf-8\">")
        << QStringLiteral("<title>") + heading.toHtmlEscaped() + QStringLiteral("</title>")
        << QStringLiteral("<style>body{font-family:-apple-system,BlinkMacSystemFont,'Segoe UI',sans-serif;margin:24px;color:#1f2937;}"
                          "table{border-collapse:collapse;width:100%;margin:12px 0 24px;}"
                          "th,td{border:1px solid #d1d5db;padding:6px 10px;text-align:left;font-size:13px;}"
                          "th{background:#f3f4f6;}h2{margin-top:28px;border-bottom:1px solid #e5e7eb;padding-bottom:4px;}</style>")
        << QStringLiteral("</head><body><h1>") + heading.toHtmlEscaped() + QStringLiteral("</h1>")
        << quesail::trText(QStringLiteral("<p>共 %1 张表</p>")).arg(tables.size());

    for (const auto& t : tables) {
        out << QStringLiteral("<h2>") + dictQualifiedTableName(t).toHtmlEscaped() + QStringLiteral("</h2>");
        if (!t.comment.trimmed().isEmpty())
            out << QStringLiteral("<p>") + t.comment.trimmed().toHtmlEscaped() + QStringLiteral("</p>");
        out << QStringLiteral("<table><thead><tr><th>%1</th><th>%2</th><th>%3</th><th>%4</th><th>%5</th><th>%6</th><th>%7</th></tr></thead><tbody>")
                   .arg(quesail::trText(QStringLiteral("列名")).toHtmlEscaped(),
                        quesail::trText(QStringLiteral("类型")).toHtmlEscaped(),
                        quesail::trText(QStringLiteral("可空")).toHtmlEscaped(),
                        quesail::trText(QStringLiteral("主键")).toHtmlEscaped(),
                        quesail::trText(QStringLiteral("自增")).toHtmlEscaped(),
                        quesail::trText(QStringLiteral("默认值")).toHtmlEscaped(),
                        quesail::trText(QStringLiteral("注释")).toHtmlEscaped());
        for (const auto& col : t.columns) {
            out << QStringLiteral("<tr><td>%1</td><td>%2</td><td>%3</td><td>%4</td><td>%5</td><td>%6</td><td>%7</td></tr>")
                       .arg(col.name.toHtmlEscaped(),
                            col.type.toHtmlEscaped(),
                            col.nullable ? QStringLiteral("YES") : QStringLiteral("NO"),
                            col.primaryKey > 0 ? QStringLiteral("PK%1").arg(col.primaryKey) : QStringLiteral("-"),
                            col.autoIncrement ? QStringLiteral("YES") : QStringLiteral("-"),
                            col.defaultExpression.toHtmlEscaped(),
                            col.comment.toHtmlEscaped());
        }
        out << QStringLiteral("</tbody></table>");
    }
    out << QStringLiteral("</body></html>");
    return out.join(QLatin1Char('\n'));
}

QString formatBatchObjectsDdl(const QVector<QPair<QString, QString>>& namedDdls, bool includeHeaderComments) {
    QStringList blocks;
    blocks.reserve(namedDdls.size());
    for (const auto& entry : namedDdls) {
        const QString name = entry.first.trimmed();
        QString ddl = entry.second.trimmed();
        if (ddl.isEmpty())
            continue;
        if (!ddl.endsWith(QLatin1Char(';')))
            ddl += QLatin1Char(';');
        if (includeHeaderComments && !name.isEmpty())
            blocks.append(QStringLiteral("-- Object: %1\n%2").arg(name, ddl));
        else
            blocks.append(ddl);
    }
    return blocks.join(QStringLiteral("\n\n"));
}

QString formatExactDecimalText(const QString& rawNumeric) {
    const QString trimmed = rawNumeric.trimmed();
    if (trimmed.isEmpty())
        return {};
    static const QRegularExpression sciRe(
        QStringLiteral("\\A([+-]?)(\\d+)(?:\\.(\\d+))?[eE]([+-]?\\d+)\\z"));
    const auto m = sciRe.match(trimmed);
    if (m.hasMatch()) {
        const QString sign = m.captured(1);
        const QString intDigits = m.captured(2);
        const QString fracDigits = m.captured(3);
        bool ok = false;
        const int exp = m.captured(4).toInt(&ok);
        QString digits = intDigits + fracDigits;
        if (ok && std::abs(exp) <= 1024 && !digits.isEmpty()) {
            int pointPos = intDigits.size() + exp;
            QString plain;
            if (pointPos <= 0) {
                plain = QStringLiteral("0.") + QString(-pointPos, QLatin1Char('0')) + digits;
            } else if (pointPos >= digits.size()) {
                plain = digits + QString(pointPos - digits.size(), QLatin1Char('0'));
            } else {
                plain = digits.left(pointPos) + QLatin1Char('.') + digits.mid(pointPos);
            }
            if (plain.contains(QLatin1Char('.'))) {
                while (plain.endsWith(QLatin1Char('0')))
                    plain.chop(1);
                if (plain.endsWith(QLatin1Char('.')))
                    plain.chop(1);
            }
            int nz = 0;
            while (nz + 1 < plain.size() && plain.at(nz) == QLatin1Char('0') &&
                   plain.at(nz + 1) != QLatin1Char('.')) {
                ++nz;
            }
            plain = plain.mid(nz);
            if (plain == QLatin1String("0"))
                return QStringLiteral("0");
            return (sign == QLatin1String("-") ? QStringLiteral("-") : QString()) + plain;
        }
    }
    return trimmed;
}

namespace {

struct TableRefIndex {
    QHash<QString, int> exactQualified;
    QHash<QString, int> exactName;
    QHash<QString, int> foldedQualified;
    QHash<QString, int> foldedQualifiedCount;
    QHash<QString, int> foldedName;
    QHash<QString, int> foldedNameCount;

    static QString qualifiedKey(const QString& schema, const QString& object) {
        return schema + QLatin1Char('\0') + object;
    }

    static TableRefIndex build(const QVector<TableDefinition>& tables) {
        TableRefIndex index;
        const int n = tables.size();
        index.exactQualified.reserve(n);
        index.exactName.reserve(n);
        index.foldedQualified.reserve(n);
        index.foldedQualifiedCount.reserve(n);
        index.foldedName.reserve(n);
        index.foldedNameCount.reserve(n);
        for (int i = 0; i < n; ++i) {
            const QString schema = tables.at(i).node.schema.trimmed();
            const QString obj = tables.at(i).node.object.trimmed();
            if (obj.isEmpty())
                continue;
            if (!index.exactName.contains(obj))
                index.exactName.insert(obj, i);
            const QString foldedObj = obj.toCaseFolded();
            index.foldedNameCount[foldedObj] = index.foldedNameCount.value(foldedObj, 0) + 1;
            if (!index.foldedName.contains(foldedObj))
                index.foldedName.insert(foldedObj, i);
            if (!schema.isEmpty()) {
                const QString qExact = qualifiedKey(schema, obj);
                if (!index.exactQualified.contains(qExact))
                    index.exactQualified.insert(qExact, i);
                const QString qFolded = qualifiedKey(schema.toCaseFolded(), foldedObj);
                index.foldedQualifiedCount[qFolded] = index.foldedQualifiedCount.value(qFolded, 0) + 1;
                if (!index.foldedQualified.contains(qFolded))
                    index.foldedQualified.insert(qFolded, i);
            }
        }
        return index;
    }

    int resolveForeignKey(const TableDefinition& child, const TableObject& fk, bool caseSensitive) const {
        const QString refTable = fk.referenceTable.trimmed();
        if (refTable.isEmpty())
            return -1;
        const QString explicitSchema = fk.referenceSchema.trimmed();
        const QString effectiveSchema = explicitSchema.isEmpty() ? child.node.schema.trimmed() : explicitSchema;
        if (!effectiveSchema.isEmpty()) {
            const int idx = exactQualified.value(qualifiedKey(effectiveSchema, refTable), -1);
            if (idx >= 0)
                return idx;
        }
        if (explicitSchema.isEmpty()) {
            const int idx = exactName.value(refTable, -1);
            if (idx >= 0)
                return idx;
        }
        if (caseSensitive)
            return -1;
        const QString foldedRefTable = refTable.toCaseFolded();
        if (!effectiveSchema.isEmpty()) {
            const QString qFolded = qualifiedKey(effectiveSchema.toCaseFolded(), foldedRefTable);
            if (foldedQualifiedCount.value(qFolded, 0) == 1)
                return foldedQualified.value(qFolded, -1);
        }
        if (explicitSchema.isEmpty() && foldedNameCount.value(foldedRefTable, 0) == 1)
            return foldedName.value(foldedRefTable, -1);
        return -1;
    }

    int resolveTableName(const QString& rawName, bool caseSensitive) const {
        const QString trimmed = rawName.trimmed();
        if (trimmed.isEmpty())
            return -1;
        const int directExact = exactName.value(trimmed, -1);
        if (directExact >= 0)
            return directExact;
        const int dot = trimmed.indexOf(QLatin1Char('.'));
        if (dot > 0) {
            const QString schema = trimmed.left(dot).trimmed();
            const QString table = trimmed.mid(dot + 1).trimmed();
            const int qExact = exactQualified.value(qualifiedKey(schema, table), -1);
            if (qExact >= 0)
                return qExact;
            if (caseSensitive)
                return -1;
            const QString qFolded = qualifiedKey(schema.toCaseFolded(), table.toCaseFolded());
            if (foldedQualifiedCount.value(qFolded, 0) == 1)
                return foldedQualified.value(qFolded, -1);
        }
        if (caseSensitive)
            return -1;
        const QString folded = trimmed.toCaseFolded();
        if (foldedNameCount.value(folded, 0) == 1)
            return foldedName.value(folded, -1);
        return -1;
    }
};

} // namespace

bool isCaseSensitiveTableIdentifierDriver(DatabaseKind kind) {
    return kind != DatabaseKind::Unknown &&
           kind != DatabaseKind::SQLite &&
           !isMySqlFamily(kind) &&
           kind != DatabaseKind::SQLServer;
}

TableExportOrder orderTablesForSqlExport(const QVector<TableDefinition>& tables, bool caseSensitive) {
    TableExportOrder order;
    const int n = tables.size();
    if (n == 0)
        return order;

    const TableRefIndex refIndex = TableRefIndex::build(tables);

    QVector<int> inDegree(n, 0);
    QVector<QVector<int>> dependents(n);
    for (int i = 0; i < n; ++i) {
        QSet<int> uniqueParents;
        for (const auto& obj : tables.at(i).objects) {
            if (obj.kind != TableObjectKind::ForeignKey || !obj.enabled || obj.referenceTable.trimmed().isEmpty())
                continue;
            const int parentIdx = refIndex.resolveForeignKey(tables.at(i), obj, caseSensitive);
            if (parentIdx >= 0 && parentIdx != i && !uniqueParents.contains(parentIdx)) {
                uniqueParents.insert(parentIdx);
                dependents[parentIdx].push_back(i);
                ++inDegree[i];
            }
        }
    }

    const auto byName = [&](int a, int b) {
        const int cmpExact = tables.at(a).node.object.compare(tables.at(b).node.object, Qt::CaseSensitive);
        if (cmpExact != 0)
            return cmpExact < 0;
        const int cmpSchema = tables.at(a).node.schema.compare(tables.at(b).node.schema, Qt::CaseSensitive);
        return cmpSchema != 0 ? cmpSchema < 0 : a < b;
    };

    QVector<int> currentWave;
    currentWave.reserve(n);
    for (int i = 0; i < n; ++i) {
        if (inDegree[i] == 0)
            currentWave.push_back(i);
    }

    QVector<bool> visited(n, false);
    order.orderedIndices.reserve(n);
    while (!currentWave.isEmpty()) {
        std::sort(currentWave.begin(), currentWave.end(), byName);
        QVector<int> nextWave;
        for (int u : currentWave) {
            if (visited[u])
                continue;
            visited[u] = true;
            order.orderedIndices.push_back(u);
            for (int v : dependents[u]) {
                if (--inDegree[v] == 0)
                    nextWave.push_back(v);
            }
        }
        currentWave = std::move(nextWave);
    }

    if (order.orderedIndices.size() < n) {
        order.hasCycles = true;
        QVector<int> remaining;
        remaining.reserve(n - order.orderedIndices.size());
        for (int i = 0; i < n; ++i) {
            if (!visited[i])
                remaining.push_back(i);
        }
        std::sort(remaining.begin(), remaining.end(), byName);
        for (int u : remaining) {
            order.orderedIndices.push_back(u);
            order.cycleTables.append(tables.at(u).node.object);
        }
    }

    order.dropOrderIndices = order.orderedIndices;
    std::reverse(order.dropOrderIndices.begin(), order.dropOrderIndices.end());
    return order;
}

QString escapeSpreadsheetFormulaCell(const QString& cellText) {
    if (cellText.isEmpty())
        return cellText;
    const QChar first = cellText.at(0);
    if (first == QLatin1Char('=') || first == QLatin1Char('+') || first == QLatin1Char('-') ||
        first == QLatin1Char('@') || first == QLatin1Char('\t') || first == QLatin1Char('\r')) {
        if (first == QLatin1Char('-') || first == QLatin1Char('+')) {
            static const QRegularExpression pureNumRe(QStringLiteral("\\A[+-]?\\d+(?:\\.\\d+)?\\z"));
            if (pureNumRe.match(cellText.trimmed()).hasMatch())
                return cellText;
        }
        return QLatin1Char('\'') + cellText;
    }
    return cellText;
}

TableExportOrder selectTablesForExport(const QVector<TableDefinition>& tables,
                                         const QStringList& rootTableNames,
                                         bool includeReferencedParents,
                                         bool includeDependentChildren,
                                         bool caseSensitive) {
    const int n = tables.size();
    if (n == 0 || rootTableNames.isEmpty())
        return {};

    const TableRefIndex refIndex = TableRefIndex::build(tables);

    QVector<QVector<int>> parents(n);
    QVector<QVector<int>> children(n);
    for (int i = 0; i < n; ++i) {
        for (const auto& obj : tables.at(i).objects) {
            if (obj.kind != TableObjectKind::ForeignKey || !obj.enabled || obj.referenceTable.trimmed().isEmpty())
                continue;
            const int parentIdx = refIndex.resolveForeignKey(tables.at(i), obj, caseSensitive);
            if (parentIdx >= 0 && parentIdx != i) {
                parents[i].push_back(parentIdx);
                children[parentIdx].push_back(i);
            }
        }
    }

    QVector<bool> selected(n, false);
    QVector<int> queue;
    for (const QString& rawRoot : rootTableNames) {
        const int idx = refIndex.resolveTableName(rawRoot, caseSensitive);
        if (idx >= 0 && !selected[idx]) {
            selected[idx] = true;
            queue.push_back(idx);
        }
    }

    for (int head = 0; head < queue.size(); ++head) {
        const int u = queue.at(head);
        if (includeReferencedParents) {
            for (int p : parents.at(u)) {
                if (!selected[p]) {
                    selected[p] = true;
                    queue.push_back(p);
                }
            }
        }
        if (includeDependentChildren) {
            for (int c : children.at(u)) {
                if (!selected[c]) {
                    selected[c] = true;
                    queue.push_back(c);
                }
            }
        }
    }

    QVector<TableDefinition> subset;
    QVector<int> originalIndices;
    for (int i = 0; i < n; ++i) {
        if (selected[i]) {
            originalIndices.push_back(i);
            subset.push_back(tables.at(i));
        }
    }

    TableExportOrder subOrder = orderTablesForSqlExport(subset, caseSensitive);
    TableExportOrder result;
    result.hasCycles = subOrder.hasCycles;
    result.cycleTables = subOrder.cycleTables;
    result.orderedIndices.reserve(subOrder.orderedIndices.size());
    for (int subIdx : subOrder.orderedIndices)
        result.orderedIndices.push_back(originalIndices.at(subIdx));
    result.dropOrderIndices.reserve(subOrder.dropOrderIndices.size());
    for (int subIdx : subOrder.dropOrderIndices)
        result.dropOrderIndices.push_back(originalIndices.at(subIdx));
    return result;
}

QString dialectDumpStartTransactionSql(DatabaseKind kind) {
    if (kind == DatabaseKind::YashanDb || usesOracleSql(kind))
        return QStringLiteral("SET TRANSACTION READ ONLY");
    if (kind == DatabaseKind::SQLServer || kind == DatabaseKind::SQLite)
        return QStringLiteral("BEGIN TRANSACTION");
    if (isMySqlFamily(kind))
        return QStringLiteral("START TRANSACTION");
    return QStringLiteral("BEGIN");
}

QString dialectDropTableIfExistsSql(DatabaseKind kind, const QString& qualifiedTableName) {
    const QString trimmed = qualifiedTableName.trimmed();
    if (trimmed.isEmpty())
        return {};
    if (usesOracleSql(kind) && kind != DatabaseKind::YashanDb) {
        const QString esc = QString(trimmed).replace(QLatin1Char('\''), QStringLiteral("''"));
        return QStringLiteral(
                   "BEGIN EXECUTE IMMEDIATE 'DROP TABLE %1'; "
                   "EXCEPTION WHEN OTHERS THEN IF SQLCODE != -942 THEN RAISE; END IF; END;")
            .arg(esc);
    }
    return QStringLiteral("DROP TABLE IF EXISTS %1;").arg(trimmed);
}

ExportCompletionCheck evaluateExportCompletion(bool queryTimedOut,
                                               const QString& queryError,
                                               qint64 bytesWritten,
                                               bool expectNonEmptyHeader) {
    if (queryTimedOut) {
        return {false, true, QStringLiteral("Export aborted due to query timeout; partial output removed.")};
    }
    const QString trimmedErr = queryError.trimmed();
    if (!trimmedErr.isEmpty()) {
        return {false, true, QStringLiteral("Export aborted: %1").arg(trimmedErr)};
    }
    if (expectNonEmptyHeader && bytesWritten <= 0) {
        return {false, true, QStringLiteral("Export produced 0 bytes; aborting instead of saving an empty file.")};
    }
    return {true, false, {}};
}

QString formatSelectionAsMarkdownTable(const QStringList& columnHeaders,
                                       const QVector<QStringList>& rows,
                                       bool includeHeaders) {
    int colCount = columnHeaders.size();
    for (const QStringList& row : rows)
        colCount = qMax(colCount, row.size());
    if (colCount == 0)
        return {};

    auto escapeMdCell = [](QString raw) {
        raw.replace(QStringLiteral("\r\n"), QStringLiteral("<br>"));
        raw.replace(QLatin1Char('\n'), QStringLiteral("<br>"));
        raw.replace(QLatin1Char('\r'), QStringLiteral("<br>"));
        raw.replace(QLatin1Char('|'), QStringLiteral("\\|"));
        return raw;
    };

    QStringList lines;
    if (includeHeaders) {
        QStringList hdrs;
        QStringList sep;
        hdrs.reserve(colCount);
        sep.reserve(colCount);
        for (int c = 0; c < colCount; ++c) {
            const QString h = (c < columnHeaders.size() && !columnHeaders.at(c).isEmpty())
                ? columnHeaders.at(c)
                : QStringLiteral("col_%1").arg(c + 1);
            hdrs << escapeMdCell(h);
            sep << QStringLiteral("---");
        }
        lines << (QStringLiteral("| ") + hdrs.join(QStringLiteral(" | ")) + QStringLiteral(" |"));
        lines << (QStringLiteral("| ") + sep.join(QStringLiteral(" | ")) + QStringLiteral(" |"));
    }

    for (const QStringList& row : rows) {
        QStringList cells;
        cells.reserve(colCount);
        for (int c = 0; c < colCount; ++c)
            cells << escapeMdCell(c < row.size() ? row.at(c) : QString());
        lines << (QStringLiteral("| ") + cells.join(QStringLiteral(" | ")) + QStringLiteral(" |"));
    }
    return lines.join(QLatin1Char('\n'));
}

QJsonValue exportJsonCellValue(const QVariant& cell,
                               const QString& columnType,
                               bool unwrapJsonStrings) {
    if (!cell.isValid() || cell.isNull())
        return QJsonValue::Null;
    if (cell.userType() == QMetaType::QByteArray)
        return QStringLiteral("0x") + QString::fromLatin1(cell.toByteArray().toHex());

    if (unwrapJsonStrings && cell.userType() == QMetaType::QString) {
        const QString str = cell.toString().trimmed();
        const bool jsonTypeHint = columnType.contains(QLatin1String("JSON"), Qt::CaseInsensitive);
        if ((jsonTypeHint || str.startsWith(QLatin1Char('{')) || str.startsWith(QLatin1Char('['))) &&
            !str.isEmpty()) {
            QJsonParseError err;
            const QJsonDocument doc = QJsonDocument::fromJson(str.toUtf8(), &err);
            if (err.error == QJsonParseError::NoError) {
                if (doc.isObject())
                    return doc.object();
                if (doc.isArray())
                    return doc.array();
            }
        }
    }
    return QJsonValue::fromVariant(cell);
}

QByteArray encodeExportText(const QString& text,
                            const QString& encodingName,
                            bool includeBom) {
    QString enc = encodingName.trimmed().toUpper();
    if (enc == QLatin1String("UTF-8-BOM")) {
        enc = QStringLiteral("UTF-8");
        includeBom = true;
    }
    if (enc.isEmpty() || enc == QLatin1String("UTF-8") || enc == QLatin1String("UTF8")) {
        QByteArray out = text.toUtf8();
        if (includeBom)
            out.prepend("\xEF\xBB\xBF", 3);
        return out;
    }
    if (enc == QLatin1String("UTF-16LE")) {
        QByteArray out;
        if (includeBom) {
            out.append('\xFF');
            out.append('\xFE');
        }
        const ushort* utf16 = text.utf16();
        const int len = text.size();
        out.reserve(out.size() + len * 2);
        for (int i = 0; i < len; ++i) {
            out.append(static_cast<char>(utf16[i] & 0xFF));
            out.append(static_cast<char>((utf16[i] >> 8) & 0xFF));
        }
        return out;
    }
    if (enc == QLatin1String("UTF-16BE")) {
        QByteArray out;
        if (includeBom) {
            out.append('\xFE');
            out.append('\xFF');
        }
        const ushort* utf16 = text.utf16();
        const int len = text.size();
        out.reserve(out.size() + len * 2);
        for (int i = 0; i < len; ++i) {
            out.append(static_cast<char>((utf16[i] >> 8) & 0xFF));
            out.append(static_cast<char>(utf16[i] & 0xFF));
        }
        return out;
    }
    if (enc == QLatin1String("LATIN1") || enc == QLatin1String("ISO-8859-1")) {
        return text.toLatin1();
    }
    return encodeClientText(encodingName, text);
}

QString applyExportCellTransform(const QString& rawValue, const CellTransformRule& rule) {
    switch (rule.kind) {
    case CellTransformKind::None:
        return rawValue;
    case CellTransformKind::Trim:
        return rawValue.trimmed();
    case CellTransformKind::Upper:
        return rawValue.toUpper();
    case CellTransformKind::Lower:
        return rawValue.toLower();
    case CellTransformKind::Prefix:
        return rule.arg1 + rawValue;
    case CellTransformKind::Suffix:
        return rawValue + rule.arg1;
    case CellTransformKind::Replace:
        return rule.arg1.isEmpty() ? rawValue : QString(rawValue).replace(rule.arg1, rule.arg2);
    case CellTransformKind::MaskEmail: {
        const QString s = rawValue.trimmed();
        const int at = s.indexOf(QLatin1Char('@'));
        if (at <= 0 || at + 1 >= s.size())
            return s;
        return s.left(1) + QStringLiteral("***") + s.mid(at);
    }
    }
    return rawValue;
}

QString buildSqlInsertRowSkippingNulls(DatabaseKind kind,
                                         const QString& qualifiedTable,
                                         const QStringList& columns,
                                         const QVector<QVariant>& row,
                                         bool omitNullColumns) {
    const QString tbl = qualifiedTable.trimmed();
    const int n = qMin(columns.size(), row.size());
    if (tbl.isEmpty() || n == 0)
        return {};

    QStringList insertCols;
    QStringList insertVals;
    insertCols.reserve(n);
    insertVals.reserve(n);
    for (int i = 0; i < n; ++i) {
        const QString colName = columns.at(i).trimmed();
        if (colName.isEmpty())
            continue;
        const QVariant& val = row.at(i);
        const bool isNull = !val.isValid() || val.isNull();
        if (omitNullColumns && isNull)
            continue;
        insertCols.append(quoteIdentifier(colName, kind));
        insertVals.append(literal(val, kind));
    }

    if (insertCols.isEmpty()) {
        if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::SQLite || kind == DatabaseKind::SQLServer)
            return QStringLiteral("INSERT INTO %1 DEFAULT VALUES;").arg(tbl);
        return {};
    }
    return QStringLiteral("INSERT INTO %1 (%2) VALUES (%3);")
        .arg(tbl, insertCols.join(QStringLiteral(", ")), insertVals.join(QStringLiteral(", ")));
}

QString formatExcelSafeTsvCell(const QString& cellText, bool escapeFormulas) {
    QString val = escapeFormulas ? escapeSpreadsheetFormulaCell(cellText) : cellText;
    val.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    const bool needsQuotes = val.contains(QLatin1Char('\n')) ||
                             val.contains(QLatin1Char('\r')) ||
                             val.contains(QLatin1Char('\t')) ||
                             val.contains(QLatin1Char('"'));
    if (!needsQuotes)
        return val;
    val.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + val + QLatin1Char('"');
}

QString sanitizeXmlElementName(const QString& rawName) {
    const QString trimmed = rawName.trimmed();
    if (trimmed.isEmpty())
        return QStringLiteral("col");
    QString out;
    out.reserve(trimmed.size() + 1);
    for (int i = 0; i < trimmed.size(); ++i) {
        const QChar ch = trimmed.at(i);
        const bool okChar = ch.isLetterOrNumber() || ch == QLatin1Char('_') ||
                            ch == QLatin1Char('-') || ch == QLatin1Char('.');
        out.append(okChar ? ch : QLatin1Char('_'));
    }
    const QChar first = out.at(0);
    if (!first.isLetter() && first != QLatin1Char('_'))
        out.prepend(QLatin1Char('_'));
    if (out.startsWith(QLatin1String("xml"), Qt::CaseInsensitive))
        out.prepend(QLatin1Char('_'));
    return out;
}

QStringList sanitizeUniqueXmlElementNames(const QStringList& rawNames, bool asciiOnly) {
    QStringList result;
    result.reserve(rawNames.size());
    QSet<QString> used;
    for (int i = 0; i < rawNames.size(); ++i) {
        const QString trimmed = rawNames.at(i).trimmed();
        QString base;
        if (asciiOnly) {
            QString ascii;
            ascii.reserve(trimmed.size() + 2);
            bool anyAlnum = false;
            for (const QChar ch : trimmed) {
                const ushort u = ch.unicode();
                const bool okAscii = (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') ||
                                     (u >= '0' && u <= '9') || ch == QLatin1Char('_') ||
                                     ch == QLatin1Char('-') || ch == QLatin1Char('.');
                if (okAscii) {
                    if ((u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9'))
                        anyAlnum = true;
                    ascii.append(ch);
                } else {
                    ascii.append(QLatin1Char('_'));
                }
            }
            if (ascii.isEmpty() || !anyAlnum) {
                base = QStringLiteral("column_%1").arg(i + 1);
            } else {
                const QChar first = ascii.at(0);
                const ushort fu = first.unicode();
                const bool isAsciiLetter = (fu >= 'A' && fu <= 'Z') || (fu >= 'a' && fu <= 'z');
                if (!isAsciiLetter && first != QLatin1Char('_'))
                    ascii.prepend(QLatin1Char('_'));
                if (ascii.startsWith(QLatin1String("xml"), Qt::CaseInsensitive))
                    ascii.prepend(QLatin1Char('_'));
                base = ascii;
            }
        } else {
            base = sanitizeXmlElementName(
                trimmed.isEmpty() ? QStringLiteral("column_%1").arg(i + 1) : trimmed);
        }

        QString candidate = base;
        int suffix = 2;
        while (used.contains(candidate))
            candidate = QStringLiteral("%1_%2").arg(base).arg(suffix++);
        used.insert(candidate);
        result.append(candidate);
    }
    return result;
}

QString escapeXmlTextContent(const QString& rawText) {
    QString out;
    out.reserve(rawText.size());
    for (const QChar ch : rawText) {
        const ushort u = ch.unicode();
        if (u < 0x20 && u != 0x09 && u != 0x0A && u != 0x0D)
            continue;
        if (ch == QLatin1Char('&'))
            out.append(QStringLiteral("&amp;"));
        else if (ch == QLatin1Char('<'))
            out.append(QStringLiteral("&lt;"));
        else if (ch == QLatin1Char('>'))
            out.append(QStringLiteral("&gt;"));
        else if (ch == QLatin1Char('"'))
            out.append(QStringLiteral("&quot;"));
        else if (ch == QLatin1Char('\''))
            out.append(QStringLiteral("&apos;"));
        else
            out.append(ch);
    }
    return out;
}

QString exportQueryResultAsXml(const QueryResult& result,
                               const QString& rootTag,
                               const QString& rowTag) {
    const QString safeRoot = sanitizeXmlElementName(rootTag.isEmpty() ? QStringLiteral("rows") : rootTag);
    const QString safeRow = sanitizeXmlElementName(rowTag.isEmpty() ? QStringLiteral("row") : rowTag);

    const QStringList safeCols = sanitizeUniqueXmlElementNames(result.columns, false);

    QString out;
    out += QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
    out += QStringLiteral("<%1>\n").arg(safeRoot);
    for (const QVector<QVariant>& row : result.rows) {
        out += QStringLiteral("  <%1>\n").arg(safeRow);
        for (int c = 0; c < safeCols.size(); ++c) {
            const QString& tag = safeCols.at(c);
            const QVariant val = (c < row.size()) ? row.at(c) : QVariant();
            if (!val.isValid() || val.isNull()) {
                out += QStringLiteral("    <%1 nil=\"true\"/>\n").arg(tag);
            } else {
                out += QStringLiteral("    <%1>%2</%1>\n")
                           .arg(tag, escapeXmlTextContent(text(val)));
            }
        }
        out += QStringLiteral("  </%1>\n").arg(safeRow);
    }
    out += QStringLiteral("</%1>\n").arg(safeRoot);
    return out;
}

QString formatCsvFieldWithPolicy(const QString& text,
                                 bool isNumeric,
                                 bool isNull,
                                 QChar delimiter,
                                 CsvQuotingPolicy policy,
                                 const QString& nullText,
                                 bool escapeFormulas) {
    QString val = isNull ? nullText : text;
    if (!isNull && escapeFormulas)
        val = escapeSpreadsheetFormulaCell(val);

    const bool hasSpecial =
        val.contains(delimiter) ||
        val.contains(QLatin1Char('"')) ||
        val.contains(QLatin1Char('\r')) ||
        val.contains(QLatin1Char('\n')) ||
        (!val.isEmpty() && (val.at(0).isSpace() || val.at(val.size() - 1).isSpace()));

    bool mustQuote = hasSpecial;
    switch (policy) {
    case CsvQuotingPolicy::Minimal:
        break;
    case CsvQuotingPolicy::StringsOnly:
        if (!isNull && !isNumeric)
            mustQuote = true;
        break;
    case CsvQuotingPolicy::AllNonNull:
        if (!isNull)
            mustQuote = true;
        break;
    case CsvQuotingPolicy::All:
        mustQuote = true;
        break;
    }

    if (!mustQuote)
        return val;
    QString escaped = val;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

QStringList resolveExportColumnHeaders(const QStringList& rawColumnNames,
                                       const QStringList& columnAliases) {
    QStringList out;
    out.reserve(rawColumnNames.size());
    for (int i = 0; i < rawColumnNames.size(); ++i) {
        const QString alias = (i < columnAliases.size()) ? columnAliases.at(i).trimmed() : QString();
        out.append(alias.isEmpty() ? rawColumnNames.at(i) : alias);
    }
    return out;
}

QString formatCsvTimestampForExcel(const QString& rawTimestamp, bool stripFractionalSeconds) {
    if (!stripFractionalSeconds)
        return rawTimestamp;
    const QString s = rawTimestamp.trimmed();
    // Matches YYYY-MM-DD HH:MM:SS.ffffff (or T separator) -> strip .ffffff while keeping optional trailing Z/tz
    if (s.size() < 21 || s.at(4) != QLatin1Char('-') || s.at(7) != QLatin1Char('-') ||
        s.at(13) != QLatin1Char(':') || s.at(16) != QLatin1Char(':') ||
        s.at(19) != QLatin1Char('.')) {
        return rawTimestamp;
    }
    int fracEnd = 20;
    while (fracEnd < s.size() && s.at(fracEnd) >= QLatin1Char('0') && s.at(fracEnd) <= QLatin1Char('9'))
        ++fracEnd;
    if (fracEnd == 20)
        return rawTimestamp;
    return s.left(19) + s.mid(fracEnd);
}

QString formatLocalizedCsvDecimal(const QString& rawDecimal, QChar decimalSeparator) {
    const QString s = rawDecimal.trimmed();
    if (s.isEmpty() || decimalSeparator == QLatin1Char('.'))
        return rawDecimal;

    int start = 0;
    if (s.at(0) == QLatin1Char('+') || s.at(0) == QLatin1Char('-'))
        start = 1;
    const int dotPos = s.indexOf(QLatin1Char('.'), start);
    if (dotPos <= start || dotPos + 1 >= s.size())
        return rawDecimal;
    if (s.indexOf(QLatin1Char('.'), dotPos + 1) >= 0)
        return rawDecimal;

    for (int i = start; i < s.size(); ++i) {
        if (i == dotPos)
            continue;
        if (s.at(i) < QLatin1Char('0') || s.at(i) > QLatin1Char('9'))
            return rawDecimal;
    }
    QString out = s;
    out[dotPos] = decimalSeparator;
    return out;
}

QString stripMysqlDefinerClauses(const QString& sqlDump) {
    if (sqlDump.isEmpty())
        return sqlDump;

    static const QRegularExpression kVersionedDefinerRe(
        QStringLiteral("/\\*!50013\\s+DEFINER\\s*=\\s*[^*]+?\\*/\\s*"),
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kInlineDefinerRe(
        QStringLiteral("\\bDEFINER\\s*=\\s*(?:CURRENT_USER(?:\\s*\\(\\s*\\))?|`[^`]+`(?:@`[^`]+`)?|'[^']+'(?:@'[^']+')?|[A-Za-z0-9_.$]+@[A-Za-z0-9_.%-]+)\\s*"),
        QRegularExpression::CaseInsensitiveOption);

    // Strip DEFINER only outside single-quoted string literals
    QString result;
    result.reserve(sqlDump.size());
    const int n = sqlDump.size();
    int i = 0;
    int chunkStart = 0;
    while (i < n) {
        if (sqlDump.at(i) == QLatin1Char('\'')) {
            QString segment = sqlDump.mid(chunkStart, i - chunkStart);
            segment.remove(kVersionedDefinerRe);
            segment.remove(kInlineDefinerRe);
            result.append(segment);

            const int litStart = i++;
            while (i < n) {
                if (sqlDump.at(i) == QLatin1Char('\\') && i + 1 < n) {
                    i += 2;
                    continue;
                }
                if (sqlDump.at(i) == QLatin1Char('\'')) {
                    if (i + 1 < n && sqlDump.at(i + 1) == QLatin1Char('\'')) {
                        i += 2;
                        continue;
                    }
                    ++i;
                    break;
                }
                ++i;
            }
            result.append(sqlDump.mid(litStart, i - litStart));
            chunkStart = i;
            continue;
        }
        ++i;
    }
    if (chunkStart < n) {
        QString segment = sqlDump.mid(chunkStart);
        segment.remove(kVersionedDefinerRe);
        segment.remove(kInlineDefinerRe);
        result.append(segment);
    }
    return result;
}

QStringList filterSafeMysqlDumpExtraFlags(const QStringList& rawFlags,
                                          QStringList* rejectedFlags) {
    static const QSet<QString> kExactSafeFlags{
        QStringLiteral("--hex-blob"),
        QStringLiteral("--routines"),
        QStringLiteral("--triggers"),
        QStringLiteral("--events"),
        QStringLiteral("--no-tablespaces"),
        QStringLiteral("--skip-add-locks"),
        QStringLiteral("--skip-comments"),
        QStringLiteral("--compact"),
        QStringLiteral("--complete-insert"),
        QStringLiteral("--extended-insert"),
        QStringLiteral("--skip-extended-insert"),
        QStringLiteral("--insert-ignore"),
        QStringLiteral("--replace"),
        QStringLiteral("--no-data"),
        QStringLiteral("--no-create-info"),
        QStringLiteral("--single-transaction"),
        QStringLiteral("--quick"),
        QStringLiteral("--add-drop-database"),
        QStringLiteral("--add-drop-table"),
        QStringLiteral("--skip-triggers")
    };
    static const QRegularExpression kValueSafeFlagRe(
        QStringLiteral("^--(?:set-gtid-purged=(?:OFF|ON|AUTO)|default-character-set=[A-Za-z0-9_]+|max-allowed-packet=\\d+[KMG]?|column-statistics=[01])$"));

    QStringList accepted;
    for (const QString& raw : rawFlags) {
        const QString f = raw.trimmed();
        if (f.isEmpty())
            continue;
        if (kExactSafeFlags.contains(f) || kValueSafeFlagRe.match(f).hasMatch()) {
            if (!accepted.contains(f))
                accepted << f;
        } else if (rejectedFlags) {
            rejectedFlags->append(f);
        }
    }
    return accepted;
}

QStringList appendMysqlDumpCompressionFlag(const QStringList& baseArgs,
                                           bool enableCompression) {
    QStringList out = baseArgs;
    if (!enableCompression)
        return out;
    for (const QString& arg : out) {
        const QString trimmed = arg.trimmed();
        if (trimmed == QLatin1String("--compress") || trimmed == QLatin1String("-C"))
            return out;
    }
    out.append(QStringLiteral("--compress"));
    return out;
}

QStringList formatExportColumnHeadersWithDescriptions(const QStringList& columnNames,
                                                      const QStringList& columnDescriptions,
                                                      ExportHeaderFormat format) {
    QStringList out;
    out.reserve(columnNames.size());
    for (int i = 0; i < columnNames.size(); ++i) {
        const QString name = columnNames.at(i);
        const QString desc = (i < columnDescriptions.size()) ? columnDescriptions.at(i).trimmed() : QString();
        if (format == ExportHeaderFormat::DescriptionOnly) {
            out.append(desc.isEmpty() ? name : desc);
        } else if (format == ExportHeaderFormat::NameAndDescription) {
            if (!desc.isEmpty() && desc != name)
                out.append(QStringLiteral("%1 (%2)").arg(name, desc));
            else
                out.append(name);
        } else {
            out.append(name);
        }
    }
    return out;
}

QString formatGridSelectionAsCsvSafely(const QStringList& headers,
                                        const QVector<QStringList>& rows,
                                        const QVector<int>& selectedRows,
                                        const QVector<int>& selectedCols,
                                        bool includeHeaders,
                                        QChar delimiter) {
    if (rows.isEmpty() || selectedRows.isEmpty() || selectedCols.isEmpty())
        return {};

    QVector<int> validRows;
    validRows.reserve(selectedRows.size());
    QSet<int> seenRows;
    for (int r : selectedRows) {
        if (r >= 0 && r < rows.size() && !seenRows.contains(r)) {
            seenRows.insert(r);
            validRows.append(r);
        }
    }

    int maxCols = headers.size();
    for (int r : validRows)
        maxCols = qMax(maxCols, rows.at(r).size());

    QVector<int> validCols;
    validCols.reserve(selectedCols.size());
    QSet<int> seenCols;
    for (int c : selectedCols) {
        if (c >= 0 && c < maxCols && !seenCols.contains(c)) {
            seenCols.insert(c);
            validCols.append(c);
        }
    }

    if (validRows.isEmpty() || validCols.isEmpty())
        return {};

    auto quoteField = [delimiter](const QString& text) -> QString {
        if (!text.contains(delimiter) && !text.contains(QLatin1Char('"')) &&
            !text.contains(QLatin1Char('\n')) && !text.contains(QLatin1Char('\r'))) {
            return text;
        }
        QString escaped = text;
        escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QLatin1Char('"') + escaped + QLatin1Char('"');
    };

    QStringList lines;
    if (includeHeaders && !headers.isEmpty()) {
        QStringList hdrFields;
        hdrFields.reserve(validCols.size());
        for (int c : validCols)
            hdrFields.append(quoteField(c < headers.size() ? headers.at(c) : QString()));
        lines.append(hdrFields.join(delimiter));
    }

    for (int r : validRows) {
        const QStringList& row = rows.at(r);
        QStringList rowFields;
        rowFields.reserve(validCols.size());
        for (int c : validCols)
            rowFields.append(quoteField(c < row.size() ? row.at(c) : QString()));
        lines.append(rowFields.join(delimiter));
    }
    return lines.join(QLatin1Char('\n'));
}

QString formatExportTemporalCellThreadSafe(int year,
                                           int month,
                                           int day,
                                           int hour,
                                           int minute,
                                           int second,
                                           bool* valid) {
    auto setInvalid = [valid]() -> QString {
        if (valid)
            *valid = false;
        return {};
    };

    if (year < 1 || year > 9999 || month < 1 || month > 12 || day < 1)
        return setInvalid();

    static const int kDaysInMonth[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool isLeap = (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
    const int maxDay = (month == 2 && isLeap) ? 29 : kDaysInMonth[month - 1];
    if (day > maxDay)
        return setInvalid();

    const bool hasTime = (hour >= 0 || minute >= 0 || second >= 0);
    if (hasTime) {
        const int h = (hour < 0) ? 0 : hour;
        const int m = (minute < 0) ? 0 : minute;
        const int s = (second < 0) ? 0 : second;
        if (h > 23 || m > 59 || s > 59)
            return setInvalid();
        if (valid)
            *valid = true;
        return QStringLiteral("%1-%2-%3 %4:%5:%6")
            .arg(year, 4, 10, QLatin1Char('0'))
            .arg(month, 2, 10, QLatin1Char('0'))
            .arg(day, 2, 10, QLatin1Char('0'))
            .arg(h, 2, 10, QLatin1Char('0'))
            .arg(m, 2, 10, QLatin1Char('0'))
            .arg(s, 2, 10, QLatin1Char('0'));
    }

    if (valid)
        *valid = true;
    return QStringLiteral("%1-%2-%3")
        .arg(year, 4, 10, QLatin1Char('0'))
        .arg(month, 2, 10, QLatin1Char('0'))
        .arg(day, 2, 10, QLatin1Char('0'));
}

QString buildExportRowLimitClause(DatabaseKind kind, qint64 maxRows) {
    if (maxRows <= 0)
        return {};
    if (kind == DatabaseKind::SQLServer)
        return QStringLiteral("TOP %1").arg(maxRows);
    if (kind == DatabaseKind::Oracle || kind == DatabaseKind::Db2 || kind == DatabaseKind::Informix)
        return QStringLiteral("FETCH FIRST %1 ROWS ONLY").arg(maxRows);
    return QStringLiteral("LIMIT %1").arg(maxRows);
}

QString formatPostgresJsonbSqlLiteral(const QVariant& value) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL::jsonb");

    QString jsonText;
    const int ut = value.userType();
    if (ut == QMetaType::QVariantMap || ut == QMetaType::QVariantList) {
        const QJsonDocument doc = QJsonDocument::fromVariant(value);
        jsonText = QString::fromUtf8(doc.toJson(QJsonDocument::Compact));
    } else if (ut == QMetaType::Bool) {
        jsonText = value.toBool() ? QStringLiteral("true") : QStringLiteral("false");
    } else {
        jsonText = value.toString();
    }

    jsonText.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QStringLiteral("'%1'::jsonb").arg(jsonText);
}

QString formatArrayValueForCsvExport(const QString& rawArrayLiteral, CsvArrayExportStyle style) {
    const QString trimmed = rawArrayLiteral.trimmed();
    QString inner = trimmed;
    if ((trimmed.startsWith(QLatin1Char('{')) && trimmed.endsWith(QLatin1Char('}'))) ||
        (trimmed.startsWith(QLatin1Char('[')) && trimmed.endsWith(QLatin1Char(']')))) {
        if (trimmed.size() >= 2)
            inner = trimmed.mid(1, trimmed.size() - 2).trimmed();
    }

    switch (style) {
    case CsvArrayExportStyle::SquareBrackets:
        return QLatin1Char('[') + inner + QLatin1Char(']');
    case CsvArrayExportStyle::BareCsv:
        return inner;
    case CsvArrayExportStyle::CurlyBraces:
    default:
        return QLatin1Char('{') + inner + QLatin1Char('}');
    }
}

bool shouldCommitExportStagingFile(bool exportSucceeded,
                                   qint64 bytesWritten,
                                   bool allowEmptyResult) {
    if (!exportSucceeded || bytesWritten < 0)
        return false;
    if (bytesWritten == 0 && !allowEmptyResult)
        return false;
    return true;
}

QStringList preferredMysqlFamilyDumpBinaries(DatabaseKind kind) {
    if (kind == DatabaseKind::MariaDB)
        return {QStringLiteral("mariadb-dump"), QStringLiteral("mysqldump")};
    return {QStringLiteral("mysqldump"), QStringLiteral("mariadb-dump")};
}

QString formatBinaryCellForJsonExport(const QByteArray& bytes, bool base64Encoding) {
    if (base64Encoding)
        return QString::fromLatin1(bytes.toBase64());
    return QStringLiteral("0x") + QString::fromLatin1(bytes.toHex());
}

QString formatTimestampPreservingFractionalSeconds(const QString& rawTimestamp,
                                                   int maxFractionDigits) {
    QString s = rawTimestamp.trimmed();
    if (s.isEmpty())
        return {};
    if (s.endsWith(QLatin1Char('Z'), Qt::CaseInsensitive))
        s.chop(1);

    static const QRegularExpression kTsRe(
        QStringLiteral("^(\\d{4}-\\d{2}-\\d{2})[T ](\\d{2}:\\d{2}:\\d{2})(?:\\.(\\d+))?(.*)$"));
    const QRegularExpressionMatch m = kTsRe.match(s);
    if (!m.hasMatch())
        return s;

    const QString datePart = m.captured(1);
    const QString timePart = m.captured(2);
    const QString frac = m.captured(3);
    const QString suffix = m.captured(4).trimmed();
    const int cap = qBound(0, maxFractionDigits, 9);

    QString out = datePart + QLatin1Char(' ') + timePart;
    if (!frac.isEmpty() && cap > 0)
        out += QLatin1Char('.') + frac.left(cap);
    if (!suffix.isEmpty())
        out += suffix;
    return out;
}

QString expandExportFilenameTemplate(const QString& templateStr,
                                     const QString& table,
                                     const QString& schema,
                                     const QString& database,
                                     const QString& dateStamp) {
    auto sanitizeSegment = [](const QString& raw) {
        QString out;
        out.reserve(raw.size());
        for (const QChar ch : raw.trimmed()) {
            if (ch == QLatin1Char('/') || ch == QLatin1Char('\\') || ch == QLatin1Char(':') ||
                ch == QLatin1Char('*') || ch == QLatin1Char('?') || ch == QLatin1Char('"') ||
                ch == QLatin1Char('<') || ch == QLatin1Char('>') || ch == QLatin1Char('|') ||
                ch.unicode() < 0x20) {
                out.append(QLatin1Char('_'));
            } else {
                out.append(ch);
            }
        }
        out.replace(QStringLiteral(".."), QStringLiteral("__"));
        return out;
    };

    QString out = templateStr;
    out.replace(QStringLiteral("${table}"), sanitizeSegment(table));
    out.replace(QStringLiteral("${schema}"), sanitizeSegment(schema));
    out.replace(QStringLiteral("${database}"), sanitizeSegment(database));
    out.replace(QStringLiteral("${date}"), sanitizeSegment(dateStamp));
    return out;
}

int recommendedMultiRowInsertBatchSize(DatabaseKind kind, int columnCount) {
    const int cols = qMax(1, columnCount);
    if (kind == DatabaseKind::SQLite)
        return qBound(1, 900 / cols, 500);
    if (kind == DatabaseKind::SQLServer)
        return qBound(1, 2000 / cols, 500);
    if (kind == DatabaseKind::Oracle)
        return qBound(1, 1000 / cols, 250);
    if (kind == DatabaseKind::Redshift || kind == DatabaseKind::PostgreSQL)
        return qBound(1, 30000 / cols, 500);
    return 500;
}

QString escapeSqlStringLiteralForDialect(DatabaseKind kind, const QString& rawText) {
    QString out;
    out.reserve(rawText.size() + 8);
    out.append(QLatin1Char('\''));
    const bool backslashEscapes = isMySqlFamily(kind);
    for (const QChar ch : rawText) {
        if (ch == QLatin1Char('\'')) {
            out.append(QStringLiteral("''"));
        } else if (backslashEscapes && ch == QLatin1Char('\\')) {
            out.append(QStringLiteral("\\\\"));
        } else if (backslashEscapes && ch == QLatin1Char('\r')) {
            out.append(QStringLiteral("\\r"));
        } else if (backslashEscapes && ch == QLatin1Char('\n')) {
            out.append(QStringLiteral("\\n"));
        } else {
            out.append(ch);
        }
    }
    out.append(QLatin1Char('\''));
    return out;
}

QStringList buildMysqlDumpOptionalFlags(bool includeRoutines,
                                        bool includeTriggers,
                                        bool includeEvents,
                                        bool quietProgress) {
    QStringList flags;
    if (includeRoutines)
        flags.append(QStringLiteral("--routines"));
    flags.append(includeTriggers ? QStringLiteral("--triggers") : QStringLiteral("--skip-triggers"));
    if (includeEvents)
        flags.append(QStringLiteral("--events"));
    if (quietProgress)
        flags.append(QStringLiteral("--skip-comments"));
    return flags;
}

QString preserveExportPatternExtension(const QString& previousPattern,
                                       const QString& newBasePattern) {
    const QString prev = previousPattern.trimmed();
    const QString next = newBasePattern.trimmed();
    if (next.isEmpty())
        return prev;

    static const QStringList kExts{
        QStringLiteral(".backup"), QStringLiteral(".sql"), QStringLiteral(".dump"),
        QStringLiteral(".csv"), QStringLiteral(".xlsx"), QStringLiteral(".json")
    };
    for (const QString& ext : kExts) {
        if (next.endsWith(ext, Qt::CaseInsensitive))
            return next;
    }
    for (const QString& ext : kExts) {
        if (prev.endsWith(ext, Qt::CaseInsensitive))
            return next + ext;
    }
    return next;
}

QString formatCsvCellPreservingXmlAndCommas(const QString& cellText, QChar delimiter) {
    const bool needsQuote = cellText.contains(delimiter) ||
                            cellText.contains(QLatin1Char('"')) ||
                            cellText.contains(QLatin1Char('\r')) ||
                            cellText.contains(QLatin1Char('\n')) ||
                            cellText.contains(QLatin1Char('<')) ||
                            cellText.contains(QLatin1Char('>'));
    if (!needsQuote)
        return cellText;
    QString escaped = cellText;
    escaped.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + escaped + QLatin1Char('"');
}

XlsxDecimalCellValue formatExactDecimalCellForXlsx(const QString& rawDecimalText) {
    XlsxDecimalCellValue res;
    res.text = rawDecimalText.trimmed();
    static const QRegularExpression kNumRe(QStringLiteral("^[+-]?(\\d+)(?:\\.(\\d+))?$"));
    const QRegularExpressionMatch m = kNumRe.match(res.text);
    if (!m.hasMatch())
        return res;

    QString digits = m.captured(1) + m.captured(2);
    int firstNonZero = 0;
    while (firstNonZero < digits.size() && digits.at(firstNonZero) == QLatin1Char('0'))
        ++firstNonZero;
    const int sigDigits = digits.size() - firstNonZero;
    res.storeAsTextToPreservePrecision = (sigDigits > 15);
    return res;
}

QString quotePostgresColumnWithEmbeddedDoubleQuotes(const QString& columnName) {
    QString s = columnName;
    s.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + s + QLatin1Char('"');
}

QString escapeSnowflakeSqlStringLiteral(const QString& rawText) {
    QString out = rawText;
    out.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    out.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + out + QLatin1Char('\'');
}

QString formatSqlInsertValueOrNull(DatabaseKind kind, const QVariant& value) {
    if (!value.isValid() || value.isNull())
        return QStringLiteral("NULL");
    const int ut = value.userType();
    if (ut == QMetaType::Bool)
        return value.toBool() ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
    if (ut == QMetaType::Int || ut == QMetaType::UInt ||
        ut == QMetaType::LongLong || ut == QMetaType::ULongLong ||
        ut == QMetaType::Double) {
        return value.toString();
    }
    return escapeSqlStringLiteralForDialect(kind, value.toString());
}

QStringList orderPostgresSchemaDdlObjects(const QStringList& schemas,
                                          const QStringList& typesAndEnums,
                                          const QStringList& sequences,
                                          const QStringList& tables,
                                          const QStringList& constraintsAndIndexes,
                                          const QStringList& views,
                                          const QStringList& routinesAndTriggers) {
    QStringList ordered;
    ordered << schemas << typesAndEnums << sequences << tables
            << constraintsAndIndexes << views << routinesAndTriggers;
    return ordered;
}

QString sanitizeCsvOutputLineEndings(const QString& csvText, bool useCrlf) {
    QString normalized = csvText;
    normalized.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    normalized.replace(QLatin1Char('\r'), QLatin1Char('\n'));
    if (useCrlf)
        normalized.replace(QLatin1Char('\n'), QStringLiteral("\r\n"));
    return normalized;
}

QString resolveSqlInsertExportTableName(const QString& explicitTableName,
                                        const QString& sourceQuerySql,
                                        const QString& fallbackName) {
    const QString exp = explicitTableName.trimmed();
    if (!exp.isEmpty() && exp.compare(QLatin1String("UnknownTable"), Qt::CaseInsensitive) != 0)
        return exp;

    static const QRegularExpression fromTableRe(
        QStringLiteral("\\bFROM\\s+((?:[`\"\\[]?[A-Za-z_][A-Za-z0-9_$]*[`\"\\]]?\\.)?"
                       "[`\"\\[]?[A-Za-z_][A-Za-z0-9_$]*[`\"\\]]?)"),
        QRegularExpression::CaseInsensitiveOption);
    const auto m = fromTableRe.match(sourceQuerySql);
    if (m.hasMatch()) {
        QString candidate = m.captured(1).trimmed();
        candidate.remove(QLatin1Char('`')).remove(QLatin1Char('"'))
                 .remove(QLatin1Char('[')).remove(QLatin1Char(']'));
        if (!candidate.isEmpty() &&
            candidate.compare(QLatin1String("UnknownTable"), Qt::CaseInsensitive) != 0)
            return candidate;
    }
    const QString fb = fallbackName.trimmed();
    return fb.isEmpty() ? QStringLiteral("exported_rows") : fb;
}

QString buildPostgresDatabaseExportHeaderSql(const QString& databaseName,
                                             bool includeCreateDatabase,
                                             const QString& encoding) {
    QString db = databaseName.trimmed();
    QString enc = encoding.trimmed().isEmpty() ? QStringLiteral("UTF8") : encoding.trimmed();
    enc.replace(QLatin1Char('\''), QStringLiteral("''"));
    QStringList lines;
    if (includeCreateDatabase && !db.isEmpty() && !db.contains(QChar::Null)) {
        db.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        lines << QStringLiteral("CREATE DATABASE \"%1\" WITH ENCODING = '%2';").arg(db, enc);
    }
    lines << QStringLiteral("SET standard_conforming_strings = on;");
    return lines.join(QLatin1Char('\n'));
}

QString wrapExportDefaultFunctionExpression(DatabaseKind kind, const QString& defaultExpr) {
    Q_UNUSED(kind);
    const QString s = defaultExpr.trimmed();
    if (s.isEmpty())
        return s;
    if (s.startsWith(QLatin1Char('(')) && s.endsWith(QLatin1Char(')')))
        return s;
    if (s.startsWith(QLatin1Char('\'')) || s.compare(QLatin1String("NULL"), Qt::CaseInsensitive) == 0)
        return s;
    const bool looksLikeFunc = s.contains(QLatin1Char('(')) && s.endsWith(QLatin1Char(')'));
    const bool isMysql8FuncAlias = s.compare(QLatin1String("CURRENT_TIMESTAMP"), Qt::CaseInsensitive) == 0;
    if (looksLikeFunc || isMysql8FuncAlias)
        return QLatin1Char('(') + s + QLatin1Char(')');
    return s;
}

QStringList supportedExportCodePages() {
    return {
        QStringLiteral("UTF-8"),
        QStringLiteral("UTF-8-BOM"),
        QStringLiteral("Windows-1250"),
        QStringLiteral("Windows-1252"),
        QStringLiteral("GB18030"),
        QStringLiteral("Shift-JIS"),
    };
}

QString normalizeExportCodePageName(const QString& rawName) {
    const QString key = rawName.trimmed().toUpper();
    if (key == QLatin1String("WIN1250") || key == QLatin1String("CP1250") ||
        key == QLatin1String("WINDOWS-1250"))
        return QStringLiteral("Windows-1250");
    if (key == QLatin1String("WIN1252") || key == QLatin1String("CP1252") ||
        key == QLatin1String("WINDOWS-1252"))
        return QStringLiteral("Windows-1252");
    if (key == QLatin1String("UTF8") || key == QLatin1String("UTF-8"))
        return QStringLiteral("UTF-8");
    if (key == QLatin1String("UTF-8-BOM") || key == QLatin1String("UTF8BOM"))
        return QStringLiteral("UTF-8-BOM");
    if (key == QLatin1String("GBK") || key == QLatin1String("GB18030"))
        return QStringLiteral("GB18030");
    if (key == QLatin1String("SHIFT-JIS") || key == QLatin1String("SJIS"))
        return QStringLiteral("Shift-JIS");
    return QStringLiteral("UTF-8");
}

QString exportDatabaseOverviewReport(const QString& serverLabel,
                                     const QVector<DatabaseOverviewRow>& rows,
                                     const QString& format) {
    const QString fmt = format.trimmed().toLower();
    if (fmt == QLatin1String("json")) {
        QJsonArray arr;
        for (const auto& r : rows) {
            QJsonObject obj;
            obj.insert(QStringLiteral("name"), r.name);
            obj.insert(QStringLiteral("tableCount"), r.tableCount);
            obj.insert(QStringLiteral("estimatedBytes"), r.estimatedBytes);
            obj.insert(QStringLiteral("defaultCharset"), r.defaultCharset);
            arr.append(obj);
        }
        QJsonObject root;
        root.insert(QStringLiteral("server"), serverLabel);
        root.insert(QStringLiteral("databases"), arr);
        return QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Indented));
    }
    if (fmt == QLatin1String("csv")) {
        QStringList out{QStringLiteral("database,table_count,estimated_bytes,default_charset")};
        for (const auto& r : rows) {
            QString name = r.name;
            name.replace(QLatin1Char('"'), QStringLiteral("\"\""));
            QString cs = r.defaultCharset;
            cs.replace(QLatin1Char('"'), QStringLiteral("\"\""));
            out << QStringLiteral("\"%1\",%2,%3,\"%4\"")
                       .arg(name)
                       .arg(r.tableCount)
                       .arg(r.estimatedBytes)
                       .arg(cs);
        }
        return out.join(QLatin1Char('\n'));
    }
    QStringList md;
    md << QStringLiteral("# Server Overview: %1").arg(serverLabel)
       << QStringLiteral("| Database | Tables | Bytes | Charset |")
       << QStringLiteral("| --- | ---: | ---: | --- |");
    for (const auto& r : rows) {
        md << QStringLiteral("| %1 | %2 | %3 | %4 |")
                  .arg(r.name)
                  .arg(r.tableCount)
                  .arg(r.estimatedBytes)
                  .arg(r.defaultCharset);
    }
    return md.join(QLatin1Char('\n'));
}

QJsonObject serializeSavedExportPreset(const SavedExportPreset& preset) {
    QJsonObject obj;
    obj.insert(QStringLiteral("name"), preset.name);
    obj.insert(QStringLiteral("format"), preset.format);
    obj.insert(QStringLiteral("outputDirectory"), preset.outputDirectory);
    obj.insert(QStringLiteral("encoding"), normalizeExportCodePageName(preset.encoding));
    obj.insert(QStringLiteral("includeHeaders"), preset.includeHeaders);
    obj.insert(QStringLiteral("includeCreateDatabase"), preset.includeCreateDatabase);
    obj.insert(QStringLiteral("singleFilePerDatabase"), preset.singleFilePerDatabase);
    return obj;
}

SavedExportPreset parseSavedExportPreset(const QJsonObject& obj) {
    SavedExportPreset p;
    p.name = obj.value(QStringLiteral("name")).toString();
    p.format = obj.value(QStringLiteral("format")).toString(QStringLiteral("sql"));
    p.outputDirectory = obj.value(QStringLiteral("outputDirectory")).toString();
    p.encoding = normalizeExportCodePageName(obj.value(QStringLiteral("encoding")).toString(QStringLiteral("UTF-8")));
    p.includeHeaders = obj.value(QStringLiteral("includeHeaders")).toBool(true);
    p.includeCreateDatabase = obj.value(QStringLiteral("includeCreateDatabase")).toBool(false);
    p.singleFilePerDatabase = obj.value(QStringLiteral("singleFilePerDatabase")).toBool(false);
    return p;
}

QString buildConsolidatedDatabaseSqlExport(const QString& databaseName,
                                           const QStringList& ddlStatements,
                                           const QStringList& insertStatements,
                                           bool wrapInTransaction) {
    QStringList out;
    if (!databaseName.trimmed().isEmpty())
        out << QStringLiteral("-- Quesail Database Export: %1").arg(databaseName.trimmed());
    if (wrapInTransaction)
        out << QStringLiteral("BEGIN;");
    for (const QString& s : ddlStatements) {
        const QString t = s.trimmed();
        if (!t.isEmpty())
            out << (t.endsWith(QLatin1Char(';')) ? t : t + QLatin1Char(';'));
    }
    for (const QString& s : insertStatements) {
        const QString t = s.trimmed();
        if (!t.isEmpty())
            out << (t.endsWith(QLatin1Char(';')) ? t : t + QLatin1Char(';'));
    }
    if (wrapInTransaction)
        out << QStringLiteral("COMMIT;");
    return out.join(QLatin1Char('\n'));
}

QString formatHtmlExportCellText(const QString& rawText, bool useNbspForBlank) {
    if (rawText.isEmpty())
        return useNbspForBlank ? QStringLiteral("&nbsp;") : QString();
    QString out = rawText;
    out.replace(QLatin1Char('&'), QStringLiteral("&amp;"));
    out.replace(QLatin1Char('<'), QStringLiteral("&lt;"));
    out.replace(QLatin1Char('>'), QStringLiteral("&gt;"));
    out.replace(QLatin1Char('"'), QStringLiteral("&quot;"));
    return out;
}

QString formatCsvCellWithLineBreakPolicy(const QString& rawCell,
                                         CsvLineBreakPolicy policy,
                                         const QString& delimiter) {
    QString val = rawCell;
    if (policy == CsvLineBreakPolicy::ReplaceWithSpace) {
        val.replace(QStringLiteral("\r\n"), QStringLiteral(" "));
        val.replace(QLatin1Char('\r'), QLatin1Char(' '));
        val.replace(QLatin1Char('\n'), QLatin1Char(' '));
    } else if (policy == CsvLineBreakPolicy::EscapeBackslash) {
        val.replace(QStringLiteral("\r\n"), QStringLiteral("\\n"));
        val.replace(QLatin1Char('\r'), QStringLiteral("\\r"));
        val.replace(QLatin1Char('\n'), QStringLiteral("\\n"));
    }
    const bool needsQuote = val.contains(QLatin1Char('"')) ||
                            val.contains(QLatin1Char('\n')) ||
                            val.contains(QLatin1Char('\r')) ||
                            (!delimiter.isEmpty() && val.contains(delimiter));
    if (!needsQuote)
        return val;
    val.replace(QLatin1Char('"'), QStringLiteral("\"\""));
    return QLatin1Char('"') + val + QLatin1Char('"');
}

QString formatQueryResultForClipboard(const QStringList& columns,
                                      const QVector<QStringList>& rows,
                                      const QString& format) {
    const QString fmt = format.trimmed().toLower();
    if (fmt == QLatin1String("json")) {
        QJsonArray arr;
        for (const QStringList& row : rows) {
            QJsonObject obj;
            for (int c = 0; c < columns.size(); ++c) {
                obj.insert(columns.at(c), c < row.size() ? QJsonValue(row.at(c)) : QJsonValue());
            }
            arr.append(obj);
        }
        return QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Indented));
    }
    if (fmt == QLatin1String("markdown")) {
        QStringList out;
        out << (QStringLiteral("| ") + columns.join(QStringLiteral(" | ")) + QStringLiteral(" |"));
        QStringList seps;
        for (int i = 0; i < columns.size(); ++i)
            seps << QStringLiteral("---");
        out << (QStringLiteral("| ") + seps.join(QStringLiteral(" | ")) + QStringLiteral(" |"));
        for (const QStringList& row : rows) {
            QStringList cells;
            for (int c = 0; c < columns.size(); ++c) {
                QString v = (c < row.size()) ? row.at(c) : QString();
                v.replace(QLatin1Char('|'), QStringLiteral("\\|"));
                cells << v;
            }
            out << (QStringLiteral("| ") + cells.join(QStringLiteral(" | ")) + QStringLiteral(" |"));
        }
        return out.join(QLatin1Char('\n'));
    }
    const QString sep = (fmt == QLatin1String("csv")) ? QStringLiteral(",") : QStringLiteral("\t");
    QStringList lines;
    if (!columns.isEmpty()) {
        if (fmt == QLatin1String("csv")) {
            QStringList hdr;
            for (const QString& c : columns)
                hdr << formatCsvCellWithLineBreakPolicy(c, CsvLineBreakPolicy::Preserve, sep);
            lines << hdr.join(sep);
        } else {
            lines << columns.join(sep);
        }
    }
    for (const QStringList& row : rows) {
        QStringList cells;
        for (int c = 0; c < columns.size(); ++c) {
            const QString raw = (c < row.size()) ? row.at(c) : QString();
            if (fmt == QLatin1String("csv")) {
                cells << formatCsvCellWithLineBreakPolicy(raw, CsvLineBreakPolicy::Preserve, sep);
            } else {
                QString clean = raw;
                clean.replace(QLatin1Char('\t'), QLatin1Char(' '));
                clean.replace(QLatin1Char('\r'), QLatin1Char(' '));
                clean.replace(QLatin1Char('\n'), QLatin1Char(' '));
                cells << clean;
            }
        }
        lines << cells.join(sep);
    }
    return lines.join(QLatin1Char('\n'));
}

QString buildPrintableDataDictionaryHtml(const QString& databaseName,
                                         const QVector<QPair<QString, QStringList>>& tableColumns) {
    auto escHtml = [](const QString& s) { return formatHtmlExportCellText(s, false); };
    QStringList html;
    html << QStringLiteral("<!DOCTYPE html>")
         << QStringLiteral("<html><head><meta charset=\"utf-8\">")
         << QStringLiteral("<title>%1 - Data Dictionary</title>").arg(escHtml(databaseName))
         << QStringLiteral("<style>body{font-family:sans-serif;} @media print{section{page-break-inside:avoid;}}</style>")
         << QStringLiteral("</head><body>")
         << QStringLiteral("<h1>Database: %1</h1>").arg(escHtml(databaseName));
    for (const auto& entry : tableColumns) {
        html << QStringLiteral("<section><h2>%1</h2><ul>").arg(escHtml(entry.first));
        for (const QString& col : entry.second)
            html << QStringLiteral("<li>%1</li>").arg(escHtml(col));
        html << QStringLiteral("</ul></section>");
    }
    html << QStringLiteral("</body></html>");
    return html.join(QLatin1Char('\n'));
}

QJsonObject exportRowsAsGeoJsonFeatureCollection(const QStringList& columns,
                                                 const QVector<QStringList>& rows,
                                                 int geometryColumnIndex) {
    QJsonArray features;
    static const QRegularExpression pointRe(
        QStringLiteral("^\\s*POINT\\s*\\(\\s*([-+]?\\d+(?:\\.\\d+)?)\\s+([-+]?\\d+(?:\\.\\d+)?)\\s*\\)"),
        QRegularExpression::CaseInsensitiveOption);

    for (const QStringList& row : rows) {
        QJsonObject props;
        QJsonObject geomObj;
        for (int c = 0; c < columns.size(); ++c) {
            const QString val = (c < row.size()) ? row.at(c) : QString();
            if (c == geometryColumnIndex) {
                const QString trimmed = val.trimmed();
                if (trimmed.startsWith(QLatin1Char('{'))) {
                    const QJsonDocument gDoc = QJsonDocument::fromJson(trimmed.toUtf8());
                    if (gDoc.isObject())
                        geomObj = gDoc.object();
                } else {
                    const auto pm = pointRe.match(trimmed);
                    if (pm.hasMatch()) {
                        geomObj.insert(QStringLiteral("type"), QStringLiteral("Point"));
                        geomObj.insert(QStringLiteral("coordinates"),
                                       QJsonArray{pm.captured(1).toDouble(), pm.captured(2).toDouble()});
                    }
                }
            } else {
                props.insert(columns.at(c), val);
            }
        }
        QJsonObject feat;
        feat.insert(QStringLiteral("type"), QStringLiteral("Feature"));
        feat.insert(QStringLiteral("geometry"), geomObj.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(geomObj));
        feat.insert(QStringLiteral("properties"), props);
        features.append(feat);
    }
    QJsonObject fc;
    fc.insert(QStringLiteral("type"), QStringLiteral("FeatureCollection"));
    fc.insert(QStringLiteral("features"), features);
    return fc;
}

QJsonArray exportRowsAsJsonArray(const QStringList& columns,
                                 const QVector<QStringList>& rows) {
    QJsonArray arr;
    for (const QStringList& row : rows) {
        QJsonObject obj;
        for (int c = 0; c < columns.size(); ++c) {
            obj.insert(columns.at(c), c < row.size() ? QJsonValue(row.at(c)) : QJsonValue());
        }
        arr.append(obj);
    }
    return arr;
}

QString formatColumnAsSqlInList(const QStringList& values, bool quoteAsString) {
    if (values.isEmpty())
        return QStringLiteral("()");
    QStringList parts;
    parts.reserve(values.size());
    for (const QString& raw : values) {
        if (!quoteAsString) {
            parts.append(raw.trimmed().isEmpty() ? QStringLiteral("NULL") : raw.trimmed());
        } else {
            QString esc = raw;
            esc.replace(QLatin1Char('\''), QStringLiteral("''"));
            parts.append(QLatin1Char('\'') + esc + QLatin1Char('\''));
        }
    }
    return QLatin1Char('(') + parts.join(QStringLiteral(", ")) + QLatin1Char(')');
}

QString formatRowsWithCopyAsParameters(const QStringList& columns,
                                       const QVector<QStringList>& rows,
                                       const CopyAsParameters& params) {
    const QString delim = params.delimiter.isEmpty() ? QStringLiteral("\t") : params.delimiter;
    const QString rowSep = params.rowSeparator.isEmpty() ? QStringLiteral("\n") : params.rowSeparator;
    auto quoteField = [&](const QString& s) {
        const bool needQ = !params.quoteChar.isNull() &&
                           (s.contains(delim) || s.contains(params.quoteChar) ||
                            s.contains(QLatin1Char('\n')) || s.contains(QLatin1Char('\r')));
        if (!needQ)
            return s;
        QString esc = s;
        esc.replace(params.quoteChar, QString(2, params.quoteChar));
        return QString(params.quoteChar) + esc + params.quoteChar;
    };

    QStringList lines;
    if (params.includeHeaders && !columns.isEmpty()) {
        QStringList hdr;
        for (const QString& c : columns)
            hdr.append(quoteField(c));
        lines.append(hdr.join(delim));
    }
    for (const QStringList& row : rows) {
        QStringList cells;
        for (int c = 0; c < columns.size(); ++c) {
            if (c >= row.size())
                cells.append(params.nullLiteral);
            else
                cells.append(quoteField(row.at(c)));
        }
        lines.append(cells.join(delim));
    }
    return lines.join(rowSep);
}

QString buildSafeOverwriteStagingPath(const QString& targetFilePath) {
    const QString p = targetFilePath.trimmed();
    if (p.isEmpty() || p.contains(QChar::Null))
        return {};
    const QFileInfo fi(p);
    return fi.dir().filePath(QStringLiteral(".%1.quesail.tmp").arg(fi.fileName()));
}

QString buildSingleTableSqlExport(DatabaseKind kind,
                                  const QString& createTableDdl,
                                  const QString& tableName,
                                  const QStringList& columns,
                                  const QVector<QVariantList>& rows,
                                  const SingleTableSqlExportOptions& options) {
    QStringList blocks;
    const QString cleanTable = tableName.trimmed();
    if (cleanTable.isEmpty())
        return {};
    auto qIdent = [kind](QString id) {
        id = id.trimmed();
        if (quesail::isMySqlFamily(kind) || kind == DatabaseKind::Doris || kind == DatabaseKind::StarRocks) {
            id.replace(QLatin1Char('`'), QStringLiteral("``"));
            return QStringLiteral("`%1`").arg(id);
        }
        id.replace(QLatin1Char('"'), QStringLiteral("\"\""));
        return QStringLiteral("\"%1\"").arg(id);
    };
    if (options.includeDropTable)
        blocks << QStringLiteral("DROP TABLE IF EXISTS %1;").arg(qIdent(cleanTable));
    if (options.includeStructure && !createTableDdl.trimmed().isEmpty()) {
        QString ddl = createTableDdl.trimmed();
        if (!options.includePrimaryKey) {
            static const QRegularExpression pkLineRe(
                QStringLiteral(",?\\s*\\n?\\s*(?:CONSTRAINT\\s+[`\"\\[]?[A-Za-z0-9_]+[`\"\\]]?\\s+)?PRIMARY\\s+KEY\\s*\\([^)]*\\)"),
                QRegularExpression::CaseInsensitiveOption);
            ddl.remove(pkLineRe);
            static const QRegularExpression inlinePkRe(
                QStringLiteral("\\s+PRIMARY\\s+KEY\\b"),
                QRegularExpression::CaseInsensitiveOption);
            ddl.remove(inlinePkRe);
            static const QRegularExpression trailingCommaRe(QStringLiteral(",(\\s*\\))"));
            ddl.replace(trailingCommaRe, QStringLiteral("\\1"));
        }
        if (!ddl.endsWith(QLatin1Char(';')))
            ddl += QLatin1Char(';');
        blocks << ddl;
    }
    if (options.includeData && !columns.isEmpty() && !rows.isEmpty()) {
        QStringList quotedCols;
        for (const QString& c : columns)
            quotedCols << qIdent(c);
        const QString colList = quotedCols.join(QStringLiteral(", "));
        const QString qTable = qIdent(cleanTable);
        for (const QVariantList& row : rows) {
            QStringList vals;
            vals.reserve(columns.size());
            for (int c = 0; c < columns.size(); ++c)
                vals << literal(c < row.size() ? row.at(c) : QVariant(), kind);
            blocks << QStringLiteral("INSERT INTO %1 (%2) VALUES (%3);").arg(qTable, colList, vals.join(QStringLiteral(", ")));
        }
    }
    return blocks.join(QStringLiteral("\n\n"));
}

bool shouldPrefixSpreadsheetFormulaGuard(const QString& cellText) {
    if (cellText.isEmpty())
        return false;
    const QChar first = cellText.at(0);
    if (first == QLatin1Char('\t') || first == QLatin1Char('\r'))
        return true;
    if (first == QLatin1Char('=') || first == QLatin1Char('@') || first == QLatin1Char('+')) {
        // Pure positive numeric / ISO date literals should not trigger formula guard.
        static const QRegularExpression safePlusNumber(QStringLiteral("^\\+\\d+(?:\\.\\d+)?$"));
        if (first == QLatin1Char('+') && safePlusNumber.match(cellText.trimmed()).hasMatch())
            return false;
        return true;
    }
    if (first == QLatin1Char('-')) {
        static const QRegularExpression safeIsoDateOrNum(
            QStringLiteral("^-\\d+(?:\\.\\d+)?$"));
        if (safeIsoDateOrNum.match(cellText.trimmed()).hasMatch())
            return false;
        return true;
    }
    return false;
}

QString escapeMySqlCopyAsSqlLiteral(const QString& rawValue) {
    QString s = rawValue;
    s.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
    s.replace(QLatin1Char('\''), QStringLiteral("\\'"));
    s.replace(QLatin1Char('\r'), QStringLiteral("\\r"));
    s.replace(QLatin1Char('\n'), QStringLiteral("\\n"));
    s.replace(QLatin1Char('\t'), QStringLiteral("\\t"));
    return QStringLiteral("'%1'").arg(s);
}

bool verifyNonEmptyCsvExportPayload(const QString& csvPayload,
                                    int expectedHeaderColumns,
                                    int expectedDataRows) {
    if (expectedHeaderColumns <= 0 && expectedDataRows <= 0)
        return true;
    const QString cleaned = csvPayload.trimmed();
    if (cleaned.isEmpty())
        return false;
    const QStringList lines = cleaned.split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    if (expectedHeaderColumns > 0 && lines.isEmpty())
        return false;
    if (expectedDataRows > 0 && lines.size() < 2)
        return false;
    return true;
}

QString formatCopiedColumnNames(const QStringList& columnNames,
                                const QString& separator,
                                bool quoteIdentifiers) {
    QStringList out;
    out.reserve(columnNames.size());
    for (QString col : columnNames) {
        col = col.trimmed();
        if (col.isEmpty())
            continue;
        if (quoteIdentifiers) {
            col.replace(QLatin1Char('"'), QStringLiteral("\"\""));
            col = QStringLiteral("\"%1\"").arg(col);
        }
        out << col;
    }
    return out.join(separator);
}

QString formatRowsWithCustomRowDelimiter(const QVector<QStringList>& rows,
                                        const QString& columnDelimiter,
                                        const QString& rowDelimiter) {
    const QString rowSep = rowDelimiter.isEmpty() ? QStringLiteral("\n") : rowDelimiter;
    QStringList renderedRows;
    renderedRows.reserve(rows.size());
    for (const QStringList& r : rows)
        renderedRows << r.join(columnDelimiter);
    return renderedRows.join(rowSep);
}

SafeResult<TableInsertProjection> tryProjectTableInsert(
    const QueryResult& result, const TableDefinition& def, DatabaseKind driver) noexcept {
    return catchToSafeResult([&] { return projectTableInsert(result, def, driver); });
}

SafeResult<QByteArray> tryExportResult(
    const QueryResult& result, ResultExportFormat format, DatabaseKind driver,
    const QString& tableName, const ExportOptions& options) noexcept {
    return catchToSafeResult([&] { return exportResult(result, format, driver, tableName, options); });
}

SafeResult<QByteArray> tryExportInsertRows(
    const QueryResult& result, DatabaseKind driver, const QString& schema,
    const QString& tableName, const Cancellation& cancel,
    bool postgresIdentity, const QString& database, const ExportOptions& options) noexcept {
    return catchToSafeResult([&] {
        return exportInsertRows(result, driver, schema, tableName, cancel, postgresIdentity, database, options);
    });
}
}
