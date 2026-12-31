#include "generation_rules.hpp"
#include "data_generation_unique.hpp"
#include "quesail/i18n.hpp"
#include "generation_regex.hpp"
#include <QDateTime>
#include <QRegularExpression>
#include <QTimeZone>
#include <QSet>
#include <QUuid>
#include <algorithm>
#include <cmath>
#include <limits>

namespace quesail::generation {
[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}

namespace {
QStringList enumValues(const QString& definition) {
    auto pos = definition.indexOf('(');
    if (pos < 0) return {};
    const auto size = definition.size();
    const auto skipSpace = [&] {
        while (pos < size && definition.at(pos).isSpace()) ++pos;
    };
    QStringList values;
    // MySQL, MariaDB, and DuckDB serialize ENUM literals with doubled quotes or backslash escapes.
    while (++pos < size) {
        skipSpace();
        if (pos == size || definition.at(pos++) != '\'') return {};
        QString value = QStringLiteral("");
        bool closed = false;
        while (pos < size) {
            const auto ch = definition.at(pos++);
            if (ch == '\'' && (pos == size || definition.at(pos) != '\'')) {
                closed = true;
                break;
            }
            if (ch == '\'') ++pos;
            if (ch != '\\') {
                value += ch;
                continue;
            }
            if (pos == size) return {};
            switch (definition.at(pos++).unicode()) {
            case '0': value += QChar::Null; break;
            case 'b': value += '\b'; break;
            case 'n': value += '\n'; break;
            case 'r': value += '\r'; break;
            case 't': value += '\t'; break;
            case 'Z': value += QChar(0x1a); break;
            case '\'': value += '\''; break;
            case '\\': value += '\\'; break;
            default: return {};
            }
        }
        if (!closed) return {};
        values << std::move(value);
        skipSpace();
        if (pos == size) return {};
        if (definition.at(pos) == ',') continue;
        if (definition.at(pos++) != ')') return {};
        skipSpace();
        return pos == size ? values : QStringList{};
    }
    return {};
}

QStringList clickHouseEnumValues(const QString& definition) {
    const int open = definition.indexOf(QLatin1Char('('));
    const int close = definition.lastIndexOf(QLatin1Char(')'));
    if (open < 0 || close <= open) return {};
    const QString body = definition.mid(open + 1, close - open - 1);
    QStringList values;
    static const QRegularExpression entry(R"('((?:\\.|''|[^'\\])*)'\s*=\s*-?\d+)");
    auto it = entry.globalMatch(body);
    while (it.hasNext()) {
        const auto m = it.next();
        QString label = m.captured(1);
        label.replace(QStringLiteral("''"), QStringLiteral("'"));
        label.replace(QStringLiteral("\\'"), QStringLiteral("'"));
        label.replace(QStringLiteral("\\\\"), QStringLiteral("\\"));
        values << label;
    }
    return values;
}

QStringList splitTopLevel(const QString& body, QChar sep) {
    QStringList parts;
    int depth = 0;
    bool inSingle = false;
    bool inDouble = false;
    int start = 0;
    for (int i = 0; i < int(body.size()); ++i) {
        const QChar ch = body.at(i);
        if (ch == QLatin1Char('\'') && !inDouble) {
            if (inSingle && i + 1 < int(body.size()) && body.at(i + 1) == QLatin1Char('\'')) {
                ++i;
                continue;
            }
            inSingle = !inSingle;
        } else if (ch == QLatin1Char('"') && !inSingle) {
            inDouble = !inDouble;
        } else if (!inSingle && !inDouble) {
            if (ch == QLatin1Char('(') || ch == QLatin1Char('<')) ++depth;
            else if ((ch == QLatin1Char(')') || ch == QLatin1Char('>')) && depth > 0) --depth;
            else if (ch == sep && depth == 0) {
                parts << body.mid(start, i - start).trimmed();
                start = i + 1;
            }
        }
    }
    if (start < int(body.size()))
        parts << body.mid(start).trimmed();
    return parts;
}

QVector<TableColumnCompositeField> parseStructFields(const QString& definition) {
    const int open = definition.indexOf(QLatin1Char('('));
    const int close = definition.lastIndexOf(QLatin1Char(')'));
    if (open < 0 || close <= open) return {};
    const QString body = definition.mid(open + 1, close - open - 1).trimmed();
    if (body.isEmpty()) return {};
    QVector<TableColumnCompositeField> out;
    for (const QString& part : splitTopLevel(body, QLatin1Char(','))) {
        if (part.isEmpty()) continue;
        int sep = -1;
        bool inDouble = false;
        for (int i = 0; i < int(part.size()); ++i) {
            const QChar ch = part.at(i);
            if (ch == QLatin1Char('"')) inDouble = !inDouble;
            else if (!inDouble && ch.isSpace()) {
                sep = i;
                break;
            }
        }
        if (sep <= 0) continue;
        QString name = part.left(sep).trimmed();
        if (name.size() >= 2 && name.startsWith(QLatin1Char('"')) && name.endsWith(QLatin1Char('"')))
            name = name.mid(1, int(name.size()) - 2);
        const QString type = part.mid(sep + 1).trimmed();
        if (name.isEmpty() || type.isEmpty()) continue;
        TableColumnCompositeField f;
        f.name = name;
        f.type = type;
        f.nullable = true;
        out.append(std::move(f));
    }
    return out;
}

QString unwrapPgInternalArray(const QString& lowerType) {
    static const QHash<QString, QString> kMap{
        {QStringLiteral("_int2"), QStringLiteral("smallint")},
        {QStringLiteral("_int4"), QStringLiteral("integer")},
        {QStringLiteral("_int8"), QStringLiteral("bigint")},
        {QStringLiteral("_float4"), QStringLiteral("real")},
        {QStringLiteral("_float8"), QStringLiteral("double precision")},
        {QStringLiteral("_numeric"), QStringLiteral("numeric")},
        {QStringLiteral("_text"), QStringLiteral("text")},
        {QStringLiteral("_varchar"), QStringLiteral("varchar")},
        {QStringLiteral("_bpchar"), QStringLiteral("char")},
        {QStringLiteral("_bool"), QStringLiteral("boolean")},
        {QStringLiteral("_uuid"), QStringLiteral("uuid")},
        {QStringLiteral("_date"), QStringLiteral("date")},
        {QStringLiteral("_time"), QStringLiteral("time")},
        {QStringLiteral("_timestamp"), QStringLiteral("timestamp")},
        {QStringLiteral("_timestamptz"), QStringLiteral("timestamptz")},
        {QStringLiteral("_json"), QStringLiteral("json")},
        {QStringLiteral("_jsonb"), QStringLiteral("jsonb")},
        {QStringLiteral("_inet"), QStringLiteral("inet")},
        {QStringLiteral("_bytea"), QStringLiteral("bytea")}
    };
    return kMap.value(lowerType);
}

QString generateUuidV4(Random& random) {
    QByteArray bytes(16, Qt::Uninitialized);
    for (int i = 0; i < 16; ++i)
        bytes[i] = char(random() & 0xff);
    bytes[6] = char((quint8(bytes[6]) & 0x0f) | 0x40);
    bytes[8] = char((quint8(bytes[8]) & 0x3f) | 0x80);
    return QUuid::fromRfc4122(bytes).toString(QUuid::WithoutBraces);
}

QString quotePgCompositeElement(const QString& value) {
    bool needsQuote = value.isEmpty();
    for (const QChar ch : value) {
        if (ch == QLatin1Char(',') || ch == QLatin1Char('(') || ch == QLatin1Char(')') ||
            ch == QLatin1Char('"') || ch == QLatin1Char('\\') || ch.isSpace()) {
            needsQuote = true;
            break;
        }
    }
    if (!needsQuote)
        return value;
    QString out;
    out.reserve(int(value.size()) + 4);
    out += QLatin1Char('"');
    for (const QChar ch : value) {
        if (ch == QLatin1Char('"') || ch == QLatin1Char('\\'))
            out += ch;
        out += ch;
    }
    out += QLatin1Char('"');
    return out;
}

QString quotePgArrayElement(const QString& value) {
    bool needsQuote = value.isEmpty() || value.compare(QStringLiteral("NULL"), Qt::CaseInsensitive) == 0;
    for (const QChar ch : value) {
        if (ch == QLatin1Char(',') || ch == QLatin1Char('{') || ch == QLatin1Char('}') ||
            ch == QLatin1Char('"') || ch == QLatin1Char('\\') || ch.isSpace()) {
            needsQuote = true;
            break;
        }
    }
    if (!needsQuote)
        return value;
    QString out;
    out.reserve(int(value.size()) + 4);
    out += QLatin1Char('"');
    for (const QChar ch : value) {
        if (ch == QLatin1Char('"') || ch == QLatin1Char('\\'))
            out += QLatin1Char('\\');
        out += ch;
    }
    out += QLatin1Char('"');
    return out;
}

QString escapeSqlSingleQuoted(QString value) {
    value.replace(QLatin1Char('\''), QStringLiteral("''"));
    return QLatin1Char('\'') + value + QLatin1Char('\'');
}
} // namespace

FieldType fieldType(const TableColumn& column, DatabaseKind driver) {
    if (!column.enumValues.isEmpty()) {
        FieldType out;
        out.family = Family::Enum;
        out.name = column.type.toLower().trimmed();
        out.enumValues = column.enumValues;
        out.domainCheckExpression = column.domainCheckExpression;
        return out;
    }
    if (!column.compositeFields.isEmpty()) {
        FieldType out;
        out.family = Family::Composite;
        out.name = column.type.toLower().trimmed();
        out.compositeFields = column.compositeFields;
        out.domainCheckExpression = column.domainCheckExpression;
        return out;
    }
    if (!column.resolvedBaseType.isEmpty()) {
        TableColumn mapped = column;
        mapped.type = column.resolvedBaseType;
        mapped.resolvedBaseType.clear();
        auto out = fieldType(mapped, driver);
        out.domainCheckExpression = column.domainCheckExpression;
        return out;
    }
    if (driver == DatabaseKind::IoTDb && column.type == QLatin1String("INT32")) {
        auto mapped = column;
        mapped.type = QStringLiteral("integer");
        return fieldType(mapped);
    }
    if (driver == DatabaseKind::QuestDb) {
        auto mapped = column;
        if (column.type == QLatin1String("BYTE")) mapped.type = QStringLiteral("tinyint");
        else if (column.type == QLatin1String("SHORT")) mapped.type = QStringLiteral("smallint");
        else if (column.type == QLatin1String("LONG")) mapped.type = QStringLiteral("bigint");
        else if (column.type == QLatin1String("SYMBOL")) mapped.type = QStringLiteral("varchar");
        else if (column.type == QLatin1String("TIMESTAMP_NS")) mapped.type = QStringLiteral("timestamp");
        return fieldType(mapped);
    }
    const QString trimmedType = column.type.trimmed();
    if (driver == DatabaseKind::ClickHouse) {
        auto mapped = column;
        mapped.type = trimmedType;
        while (mapped.type.endsWith(QLatin1Char(')')) &&
               (mapped.type.startsWith(QLatin1String("Nullable(")) ||
                mapped.type.startsWith(QLatin1String("LowCardinality(")))) {
            mapped.type = mapped.type.mid(mapped.type.indexOf(QLatin1Char('(')) + 1).chopped(1).trimmed();
        }
        if (mapped.type.startsWith(QLatin1String("Enum8("), Qt::CaseInsensitive) ||
            mapped.type.startsWith(QLatin1String("Enum16("), Qt::CaseInsensitive)) {
            FieldType out;
            out.family = Family::Enum;
            out.name = QStringLiteral("enum");
            out.enumValues = clickHouseEnumValues(mapped.type);
            return out;
        }
        if (mapped.type.startsWith(QLatin1String("Array("), Qt::CaseInsensitive) &&
            mapped.type.endsWith(QLatin1Char(')'))) {
            FieldType out;
            out.family = Family::Array;
            out.name = QStringLiteral("array");
            out.elementType = mapped.type.mid(6, int(mapped.type.size()) - 7).trimmed();
            return out;
        }
        static const QRegularExpression chDecimal(R"(^Decimal(32|64|128|256)\s*\(\s*(\d+)\s*\)$)",
                                                  QRegularExpression::CaseInsensitiveOption);
        const auto decMatch = chDecimal.match(mapped.type);
        if (decMatch.hasMatch()) {
            FieldType out;
            out.family = Family::Decimal;
            out.name = QStringLiteral("decimal");
            const int bits = decMatch.captured(1).toInt();
            out.precision = bits == 32 ? 9 : bits == 64 ? 18 : bits == 128 ? 38 : 76;
            out.scale = decMatch.captured(2).toInt();
            return out;
        }
        if (mapped.type.startsWith(QLatin1String("DateTime64"), Qt::CaseInsensitive)) {
            mapped.type = QStringLiteral("timestamp");
            return fieldType(mapped);
        }
        static const QRegularExpression integer(R"(^(U?)Int(8|16|32|64|128|256)$)");
        const auto match = integer.match(mapped.type);
        if (match.hasMatch()) {
            const auto name = match.captured(2);
            mapped.type = name == QLatin1String("8") ? QStringLiteral("tinyint")
                : name == QLatin1String("16") ? QStringLiteral("smallint")
                : name == QLatin1String("32") ? QStringLiteral("integer")
                : QStringLiteral("bigint");
            if (!match.captured(1).isEmpty()) mapped.type += QStringLiteral(" unsigned");
        } else if (mapped.type.startsWith(QLatin1String("FixedString("))) {
            mapped.type = QStringLiteral("binary") + mapped.type.mid(11);
        } else if (mapped.type == QLatin1String("Float32")) {
            mapped.type = QStringLiteral("float");
        } else if (mapped.type == QLatin1String("Date32")) {
            mapped.type = QStringLiteral("date");
        } else if (mapped.type.compare(QLatin1String("UUID"), Qt::CaseInsensitive) == 0) {
            mapped.type = QStringLiteral("uuid");
        } else if (mapped.type.compare(QLatin1String("IPv4"), Qt::CaseInsensitive) == 0 ||
                   mapped.type.compare(QLatin1String("IPv6"), Qt::CaseInsensitive) == 0) {
            mapped.type = mapped.type.toLower();
        } else if (mapped.type.compare(QLatin1String("JSON"), Qt::CaseInsensitive) == 0) {
            mapped.type = QStringLiteral("json");
        }
        return fieldType(mapped);
    }

    // Inline ENUM(...) (MySQL, MariaDB, DuckDB, etc.)
    if (trimmedType.section(QLatin1Char('('), 0, 0).trimmed().compare(QLatin1String("enum"), Qt::CaseInsensitive) == 0 &&
        trimmedType.contains(QLatin1Char('('))) {
        FieldType out;
        out.family = Family::Enum;
        out.name = QStringLiteral("enum");
        out.enumValues = enumValues(trimmedType);
        return out;
    }
    // Inline SET(...) (MySQL / MariaDB)
    if (trimmedType.section(QLatin1Char('('), 0, 0).trimmed().compare(QLatin1String("set"), Qt::CaseInsensitive) == 0 &&
        trimmedType.contains(QLatin1Char('('))) {
        FieldType out;
        out.family = Family::Set;
        out.name = QStringLiteral("set");
        out.setValues = enumValues(trimmedType);
        return out;
    }
    // Inline STRUCT(...) (DuckDB / Hive / Spark)
    if (trimmedType.section(QLatin1Char('('), 0, 0).trimmed().compare(QLatin1String("struct"), Qt::CaseInsensitive) == 0 &&
        trimmedType.contains(QLatin1Char('('))) {
        const auto fields = parseStructFields(trimmedType);
        if (!fields.isEmpty()) {
            FieldType out;
            out.family = Family::Composite;
            out.name = QStringLiteral("struct");
            out.compositeFields = fields;
            return out;
        }
    }
    // Array types: T[], ARRAY<T>, ARRAY(T), and PG internal _int4/_text/...
    if (trimmedType.endsWith(QStringLiteral("[]")) && trimmedType.size() > 2) {
        FieldType out;
        out.family = Family::Array;
        out.name = QStringLiteral("array");
        out.elementType = trimmedType.left(int(trimmedType.size()) - 2).trimmed();
        return out;
    }
    if ((trimmedType.startsWith(QStringLiteral("ARRAY<"), Qt::CaseInsensitive) && trimmedType.endsWith(QLatin1Char('>'))) ||
        (trimmedType.startsWith(QStringLiteral("ARRAY("), Qt::CaseInsensitive) && trimmedType.endsWith(QLatin1Char(')')))) {
        FieldType out;
        out.family = Family::Array;
        out.name = QStringLiteral("array");
        out.elementType = trimmedType.mid(6, int(trimmedType.size()) - 7).trimmed();
        return out;
    }

    FieldType out;
    const auto type = trimmedType.toLower().simplified();
    if (const QString pgElem = unwrapPgInternalArray(type); !pgElem.isEmpty()) {
        out.family = Family::Array;
        out.name = QStringLiteral("array");
        out.elementType = pgElem;
        return out;
    }

    static const QRegularExpression modifiers(R"rx(\((\d+)(?:\s*,\s*(-?\d+))?(?:\s+(byte|char))?\))rx");
    const auto match = modifiers.match(type);
    if (match.hasMatch()) {
        out.width = match.captured(1).toInt();
        out.precision = out.width;
        out.scale = match.captured(2).toInt();
        out.widthInBytes = match.captured(3) == QLatin1String("byte");
    }
    out.name = type.section(QLatin1Char('('), 0, 0).trimmed();
    out.name.remove(QRegularExpression(QStringLiteral(" (unsigned|zerofill)$")));
    out.unsignedNumber = type.contains(QRegularExpression(QStringLiteral("\\bunsigned\\b")));
    out.timeZone = type.contains(QStringLiteral("with time zone")) || out.name == QLatin1String("timestamptz");
    const auto base = out.name.section(QLatin1Char(' '), 0, 0);
    if (QStringList{QStringLiteral("tinyint"), QStringLiteral("smallint"), QStringLiteral("mediumint"),
                    QStringLiteral("int"), QStringLiteral("integer"), QStringLiteral("bigint"),
                    QStringLiteral("int2"), QStringLiteral("int4"), QStringLiteral("int8"),
                    QStringLiteral("int64"), QStringLiteral("serial"), QStringLiteral("smallserial"),
                    QStringLiteral("bigserial"), QStringLiteral("utinyint"), QStringLiteral("usmallint"),
                    QStringLiteral("uinteger"), QStringLiteral("ubigint"), QStringLiteral("hugeint"),
                    QStringLiteral("uhugeint"), QStringLiteral("int128"), QStringLiteral("uint128"),
                    QStringLiteral("varint"), QStringLiteral("long"), QStringLiteral("short"),
                    QStringLiteral("byte")}.contains(base)) {
        out.family = Family::Integer;
        if (base == QLatin1String("utinyint") || base == QLatin1String("usmallint") ||
            base == QLatin1String("uinteger") || base == QLatin1String("ubigint") ||
            base == QLatin1String("uhugeint") || base == QLatin1String("uint128")) {
            out.unsignedNumber = true;
        }
    } else if (QStringList{QStringLiteral("decimal"), QStringLiteral("numeric"), QStringLiteral("number"),
                           QStringLiteral("real"), QStringLiteral("float"), QStringLiteral("double"),
                           QStringLiteral("binary_float"), QStringLiteral("binary_double"),
                           QStringLiteral("float64"), QStringLiteral("bignumeric"),
                           QStringLiteral("money"), QStringLiteral("smallmoney")}.contains(base)) {
        out.family = Family::Decimal;
    } else if (QStringList{QStringLiteral("char"), QStringLiteral("character"), QStringLiteral("varchar"),
                           QStringLiteral("varchar2"), QStringLiteral("nvarchar"), QStringLiteral("nvarchar2"),
                           QStringLiteral("nchar"), QStringLiteral("text"), QStringLiteral("tinytext"),
                           QStringLiteral("mediumtext"), QStringLiteral("longtext"), QStringLiteral("ntext"),
                           QStringLiteral("clob"), QStringLiteral("nclob"), QStringLiteral("citext"),
                           QStringLiteral("name"), QStringLiteral("string"), QStringLiteral("ascii")}.contains(base)) {
        out.family = Family::Text;
    } else if (base == QLatin1String("date")) {
        out.family = Family::Date;
    } else if (base == QLatin1String("time")) {
        out.family = Family::Time;
    } else if (QStringList{QStringLiteral("timestamp"), QStringLiteral("timestamptz"),
                           QStringLiteral("datetime"), QStringLiteral("datetime2"),
                           QStringLiteral("datetimeoffset"), QStringLiteral("smalldatetime")}.contains(base)) {
        out.family = Family::DateTime;
    } else if (base == QLatin1String("bool") || base == QLatin1String("boolean") ||
               (base == QLatin1String("bit") && out.width <= 1)) {
        out.family = Family::Boolean;
    } else if (QStringList{QStringLiteral("blob"), QStringLiteral("binary"), QStringLiteral("varbinary"),
                           QStringLiteral("bytea"), QStringLiteral("tinyblob"), QStringLiteral("mediumblob"),
                           QStringLiteral("longblob"), QStringLiteral("raw"), QStringLiteral("image")}.contains(base)) {
        out.family = Family::Binary;
    } else if (base == QLatin1String("uuid") || base == QLatin1String("uniqueidentifier") ||
               base == QLatin1String("timeuuid")) {
        out.family = Family::Uuid;
    } else if (base == QLatin1String("json") || base == QLatin1String("jsonb") ||
               base == QLatin1String("variant") || base == QLatin1String("super")) {
        out.family = Family::Json;
    } else if (base == QLatin1String("xml") || base == QLatin1String("xmltype")) {
        out.family = Family::Xml;
    } else if (base == QLatin1String("inet") || base == QLatin1String("cidr") ||
               base == QLatin1String("macaddr") || base == QLatin1String("macaddr8") ||
               base == QLatin1String("ipv4") || base == QLatin1String("ipv6")) {
        out.family = Family::Inet;
    } else if (base == QLatin1String("interval") || base == QLatin1String("duration")) {
        out.family = Family::Interval;
    } else if (base == QLatin1String("year")) {
        out.family = Family::Year;
    } else if (base == QLatin1String("bit") && out.width > 1) {
        out.family = Family::Text;
    }
    // A MySQL integer display width and a timestamp precision are not text length limits.
    if (out.family != Family::Text && out.family != Family::Binary) out.width = 0;
    return out;
}

bool readOnlyColumn(const TableColumn& column) {
    return column.autoIncrement || !column.generatedExpression.isEmpty() ||
           !column.generation.isEmpty() || column.protectedReason.contains(QStringLiteral("标识")) ||
           column.protectedReason.contains(QStringLiteral("生成")) ||
           column.protectedReason.contains(QStringLiteral("计算"));
}

bool requiresEnumRule(const TableColumn& column, const FieldType& type, DatabaseKind) {
    return type.family == Family::Enum && !type.enumValues.isEmpty() && !readOnlyColumn(column) &&
           !column.nullable && column.defaultExpression.isEmpty();
}

bool isAutoGeneratableFamily(Family family) {
    return family == Family::Uuid || family == Family::Json || family == Family::Xml ||
           family == Family::Inet || family == Family::Interval || family == Family::Array ||
           family == Family::Composite || family == Family::Set || family == Family::Year ||
           family == Family::Binary;
}

IntegerBounds integerBounds(const FieldType& type, DatabaseKind driver) {
    if (driver == DatabaseKind::SQLite) return {};
    const auto name = type.name.section(QLatin1Char(' '), 0, 0);
    if (driver == DatabaseKind::ManticoreSearch && (name == QLatin1String("int") || name == QLatin1String("integer")))
        return {0, std::numeric_limits<quint32>::max()};
    int bits = 64;
    if (name == QLatin1String("tinyint") || name == QLatin1String("utinyint") || name == QLatin1String("byte")) bits = 8;
    else if (name == QLatin1String("smallint") || name == QLatin1String("usmallint") ||
             name == QLatin1String("int2") || name == QLatin1String("smallserial") || name == QLatin1String("short")) bits = 16;
    else if (name == QLatin1String("mediumint")) bits = 24;
    else if (name == QLatin1String("int") || name == QLatin1String("integer") ||
             name == QLatin1String("uinteger") || name == QLatin1String("int4") || name == QLatin1String("serial")) bits = 32;
    if (type.unsignedNumber || (driver == DatabaseKind::SQLServer && name == QLatin1String("tinyint")))
        return {0, bits == 64 ? std::numeric_limits<qint64>::max() : (qint64(1) << bits) - 1};
    if (bits == 64) return {};
    const auto half = qint64(1) << (bits - 1);
    return {-half, half - 1};
}

namespace {
QString normalizeCheckExpression(QString expression) {
    expression.remove(QLatin1Char('('));
    expression.remove(QLatin1Char(')'));
    static const QRegularExpression quotedNumCast(
        R"('([+-]?\d+(?:\.\d+)?)'::(?:double\s+precision|[A-Za-z_][A-Za-z0-9_]*))",
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression numCast(
        R"((?<![A-Za-z0-9_])([+-]?\d+(?:\.\d+)?)::(?:double\s+precision|[A-Za-z_][A-Za-z0-9_]*))",
        QRegularExpression::CaseInsensitiveOption);
    expression.replace(quotedNumCast, QStringLiteral("\\1"));
    expression.replace(numCast, QStringLiteral("\\1"));
    return expression.simplified();
}

void applyIntegerCheckExpr(const QString& rawExpression, const QString& fieldPattern, IntegerBounds& bounds) {
    const auto expression = normalizeCheckExpression(rawExpression);
    if (expression.isEmpty() ||
        expression.contains(QRegularExpression(QStringLiteral("\\b(OR|NOT|CASE)\\b"), QRegularExpression::CaseInsensitiveOption)))
        return;
    const QRegularExpression between(QStringLiteral("^") + fieldPattern + QStringLiteral("\\s+BETWEEN\\s+(-?\\d+)\\s+AND\\s+(-?\\d+)$"),
                                     QRegularExpression::CaseInsensitiveOption);
    const QRegularExpression limit(QStringLiteral("^") + fieldPattern + QStringLiteral("\\s*(<=|>=|<|>|=)\\s*(-?\\d+)$"),
                                   QRegularExpression::CaseInsensitiveOption);
    const auto full = between.match(expression);
    if (full.hasMatch()) {
        bool okLow = false, okHigh = false;
        const auto low = full.captured(1).toLongLong(&okLow);
        const auto high = full.captured(2).toLongLong(&okHigh);
        if (okLow && okHigh) {
            bounds.min = std::max(bounds.min, low);
            bounds.max = std::min(bounds.max, high);
        }
        return;
    }
    for (const auto& term : expression.split(QRegularExpression(QStringLiteral("\\s+AND\\s+"), QRegularExpression::CaseInsensitiveOption))) {
        const auto match = limit.match(term);
        if (!match.hasMatch()) continue;
        bool ok = false;
        const auto number = match.captured(2).toLongLong(&ok);
        if (!ok) continue;
        const auto op = match.captured(1);
        if (op == QLatin1String(">=") || op == QLatin1String("=")) bounds.min = std::max(bounds.min, number);
        if (op == QLatin1String("<=") || op == QLatin1String("=")) bounds.max = std::min(bounds.max, number);
        if (op == QLatin1String(">") && number < std::numeric_limits<qint64>::max())
            bounds.min = std::max(bounds.min, number + 1);
        if (op == QLatin1String("<") && number > std::numeric_limits<qint64>::min())
            bounds.max = std::min(bounds.max, number - 1);
    }
}

bool parseScaledLiteral(const QString& raw, int scale, qint64& out) {
    static const QRegularExpression syntax(R"rx(^([+-]?)([0-9]+)(?:\.([0-9]+))?$)rx");
    const auto m = syntax.match(raw.trimmed());
    if (!m.hasMatch()) return false;
    QString frac = m.captured(3);
    if (int(frac.size()) > scale)
        frac = frac.left(scale);
    const QString digits = m.captured(1) + m.captured(2) + frac.leftJustified(scale, QLatin1Char('0'));
    bool ok = false;
    const auto value = digits.toLongLong(&ok);
    if (!ok) return false;
    out = value;
    return true;
}

void applyDecimalCheckExpr(const QString& rawExpression, const QString& fieldPattern, int scale, IntegerBounds& bounds) {
    const auto expression = normalizeCheckExpression(rawExpression);
    if (expression.isEmpty() ||
        expression.contains(QRegularExpression(QStringLiteral("\\b(OR|NOT|CASE)\\b"), QRegularExpression::CaseInsensitiveOption)))
        return;
    const QRegularExpression between(QStringLiteral("^") + fieldPattern +
                                     QStringLiteral("\\s+BETWEEN\\s+([+-]?\\d+(?:\\.\\d+)?)\\s+AND\\s+([+-]?\\d+(?:\\.\\d+)?)$"),
                                     QRegularExpression::CaseInsensitiveOption);
    const QRegularExpression limit(QStringLiteral("^") + fieldPattern +
                                   QStringLiteral("\\s*(<=|>=|<|>|=)\\s*([+-]?\\d+(?:\\.\\d+)?)$"),
                                   QRegularExpression::CaseInsensitiveOption);
    const auto full = between.match(expression);
    if (full.hasMatch()) {
        qint64 low = 0, high = 0;
        if (parseScaledLiteral(full.captured(1), scale, low) &&
            parseScaledLiteral(full.captured(2), scale, high)) {
            bounds.min = std::max(bounds.min, low);
            bounds.max = std::min(bounds.max, high);
        }
        return;
    }
    for (const auto& term : expression.split(QRegularExpression(QStringLiteral("\\s+AND\\s+"), QRegularExpression::CaseInsensitiveOption))) {
        const auto match = limit.match(term);
        if (!match.hasMatch()) continue;
        qint64 number = 0;
        if (!parseScaledLiteral(match.captured(2), scale, number)) continue;
        const auto op = match.captured(1);
        if (op == QLatin1String(">=") || op == QLatin1String("=")) bounds.min = std::max(bounds.min, number);
        if (op == QLatin1String("<=") || op == QLatin1String("=")) bounds.max = std::min(bounds.max, number);
        if (op == QLatin1String(">") && number < std::numeric_limits<qint64>::max())
            bounds.min = std::max(bounds.min, number + 1);
        if (op == QLatin1String("<") && number > std::numeric_limits<qint64>::min())
            bounds.max = std::min(bounds.max, number - 1);
    }
}
} // namespace

IntegerBounds checkBounds(const TableDefinition& table, const QString& column, IntegerBounds bounds,
                          const QString& domainCheck) {
    const auto escaped = QRegularExpression::escape(column);
    const auto field = QStringLiteral("(?:%1|\"%1\"|`%1`|\\[%1\\])").arg(escaped);
    for (const auto& constraint : table.objects) {
        if (constraint.kind != TableObjectKind::Check || !constraint.enabled) continue;
        applyIntegerCheckExpr(constraint.expression, field, bounds);
    }
    if (!domainCheck.isEmpty()) {
        const QString domField = QStringLiteral("(?:VALUE|%1|\"%1\"|`%1`|\\[%1\\])").arg(escaped);
        applyIntegerCheckExpr(domainCheck, domField, bounds);
    }
    return bounds;
}

namespace {
QString stripPgLiteralCast(QString raw) {
    raw = raw.trimmed();
    static const QRegularExpression castSuffix(
        R"(::(?:character\s+varying|double\s+precision|[A-Za-z_][A-Za-z0-9_]*)(?:\s*\(\s*\d+(?:\s*,\s*\d+)?\s*\))?(?:\s*\[\s*\])*\s*$)",
        QRegularExpression::CaseInsensitiveOption);
    raw.remove(castSuffix);
    return raw.trimmed();
}

QString unquoteSqlLiteral(QString raw) {
    raw = stripPgLiteralCast(raw);
    if (raw.size() >= 2 && raw.startsWith(QLatin1Char('\'')) && raw.endsWith(QLatin1Char('\''))) {
        raw = raw.mid(1, int(raw.size()) - 2);
        raw.replace(QStringLiteral("''"), QStringLiteral("'"));
    }
    return raw;
}

void extractChoiceValuesFromExpr(const QString& rawExpression, const QString& fieldPattern, QStringList& out) {
    QString expr = rawExpression.trimmed();
    if (expr.isEmpty())
        return;
    const QRegularExpression anyArrayRe(
        QStringLiteral("(?:\\(\\s*)*") + fieldPattern +
            QStringLiteral("(?:\\s*\\))*(?:\\s*::\\s*[A-Za-z_][A-Za-z0-9_ ]*)?(?:\\s*\\))*\\s*=\\s*ANY\\s*\\(\\s*(?:\\(\\s*)*ARRAY\\s*\\[(.*?)\\]\\s*(?:\\)\\s*::\\s*[^\\)]+)?\\s*\\)"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);
    const QRegularExpression inListRe(
        QStringLiteral("(?:\\(\\s*)*") + fieldPattern +
            QStringLiteral("(?:\\s*\\))*(?:\\s*::\\s*[A-Za-z_][A-Za-z0-9_ ]*)?(?:\\s*\\))*\\s+IN\\s*\\(([^\\)]+)\\)"),
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::DotMatchesEverythingOption);

    auto collect = [&](const QString& listBody) {
        if (expr.contains(QRegularExpression(QStringLiteral("\\b(OR|CASE)\\b"), QRegularExpression::CaseInsensitiveOption)))
            return;
        for (const QString& part : splitTopLevel(listBody, QLatin1Char(','))) {
            const QString val = unquoteSqlLiteral(part);
            if (!val.isEmpty() && !out.contains(val))
                out.append(val);
        }
    };

    auto anyMatch = anyArrayRe.match(expr);
    if (anyMatch.hasMatch()) {
        collect(anyMatch.captured(1));
        return;
    }
    if (expr.contains(QRegularExpression(QStringLiteral("\\bNOT\\s+IN\\b"), QRegularExpression::CaseInsensitiveOption)))
        return;
    auto inMatch = inListRe.match(expr);
    if (inMatch.hasMatch())
        collect(inMatch.captured(1));
}

void applyLengthCheckExpr(const QString& rawExpression, const QString& fieldPattern,
                          std::optional<int>& minLen, std::optional<int>& maxLen) {
    const QString expr = normalizeCheckExpression(rawExpression);
    if (expr.isEmpty() ||
        expr.contains(QRegularExpression(QStringLiteral("\\b(OR|NOT|CASE)\\b"), QRegularExpression::CaseInsensitiveOption)))
        return;
    const QString fn = QStringLiteral("(?:char_length|character_length|length|octet_length)");
    const QRegularExpression betweenRe(
        QStringLiteral("^") + fn + QStringLiteral("\\s*") + fieldPattern +
            QStringLiteral("\\s+BETWEEN\\s+(\\d+)\\s+AND\\s+(\\d+)$"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpression cmpRe(
        QStringLiteral("^") + fn + QStringLiteral("\\s*") + fieldPattern +
            QStringLiteral("\\s*(<=|>=|<|>|=)\\s*(\\d+)$"),
        QRegularExpression::CaseInsensitiveOption);
    const auto bm = betweenRe.match(expr);
    if (bm.hasMatch()) {
        const int lo = bm.captured(1).toInt();
        const int hi = bm.captured(2).toInt();
        minLen = minLen ? std::max(*minLen, lo) : lo;
        maxLen = maxLen ? std::min(*maxLen, hi) : hi;
        return;
    }
    for (const QString& term : expr.split(QRegularExpression(QStringLiteral("\\s+AND\\s+"), QRegularExpression::CaseInsensitiveOption))) {
        const auto m = cmpRe.match(term);
        if (!m.hasMatch()) continue;
        const int n = m.captured(2).toInt();
        const QString op = m.captured(1);
        if (op == QLatin1String(">=") || op == QLatin1String("="))
            minLen = minLen ? std::max(*minLen, n) : n;
        if (op == QLatin1String("<=") || op == QLatin1String("="))
            maxLen = maxLen ? std::min(*maxLen, n) : n;
        if (op == QLatin1String(">"))
            minLen = minLen ? std::max(*minLen, n + 1) : (n + 1);
        if (op == QLatin1String("<") && n > 0)
            maxLen = maxLen ? std::min(*maxLen, n - 1) : (n - 1);
    }
}
} // namespace

QStringList checkChoiceValues(const TableDefinition& table, const QString& column,
                              const QString& domainCheck) {
    const auto escaped = QRegularExpression::escape(column);
    const auto field = QStringLiteral("(?:%1|\"%1\"|`%1`|\\[%1\\])").arg(escaped);
    QStringList result;
    for (const auto& constraint : table.objects) {
        if (constraint.kind != TableObjectKind::Check || !constraint.enabled) continue;
        extractChoiceValuesFromExpr(constraint.expression, field, result);
    }
    if (!domainCheck.isEmpty()) {
        const QString domField = QStringLiteral("(?:VALUE|%1|\"%1\"|`%1`|\\[%1\\])").arg(escaped);
        extractChoiceValuesFromExpr(domainCheck, domField, result);
    }
    return result;
}

std::optional<QPair<int, int>> checkLengthBounds(const TableDefinition& table, const QString& column,
                                                 const QString& domainCheck) {
    const auto escaped = QRegularExpression::escape(column);
    const auto field = QStringLiteral("(?:%1|\"%1\"|`%1`|\\[%1\\])").arg(escaped);
    std::optional<int> minLen;
    std::optional<int> maxLen;
    for (const auto& constraint : table.objects) {
        if (constraint.kind != TableObjectKind::Check || !constraint.enabled) continue;
        applyLengthCheckExpr(constraint.expression, field, minLen, maxLen);
    }
    if (!domainCheck.isEmpty()) {
        const QString domField = QStringLiteral("(?:VALUE|%1|\"%1\"|`%1`|\\[%1\\])").arg(escaped);
        applyLengthCheckExpr(domainCheck, domField, minLen, maxLen);
    }
    if (!minLen && !maxLen)
        return std::nullopt;
    const int lo = minLen ? *minLen : 1;
    const int hi = maxLen ? *maxLen : std::max(lo, 16);
    if (lo > hi)
        return std::nullopt;
    return qMakePair(lo, hi);
}

QString semanticAutoModeForColumn(const TableColumn& column, const FieldType& type,
                                  int maxLen, bool asciiOnly) {
    if (type.family != Family::Text)
        return {};
    const int limit = (type.width > 0 && maxLen > 0) ? std::min(type.width, maxLen)
                    : (type.width > 0) ? type.width
                    : maxLen;
    const auto fits = [limit](int required) { return limit <= 0 || limit >= required; };
    const QString n = column.name.trimmed().toLower();

    if (n == QLatin1String("uuid") || n == QLatin1String("guid") ||
        n == QLatin1String("trace_id") || n == QLatin1String("request_id") ||
        n == QLatin1String("correlation_id")) {
        return fits(36) ? QStringLiteral("uuid") : QString{};
    }
    if (column.primaryKey)
        return {};
    if (n == QLatin1String("email") || n == QLatin1String("e_mail") || n == QLatin1String("mail") ||
        n.endsWith(QStringLiteral("_email")) || n == QStringLiteral("邮箱")) {
        return fits(24) ? QStringLiteral("email") : QString{};
    }
    if (n == QLatin1String("phone") || n == QLatin1String("mobile") || n == QLatin1String("tel") ||
        n == QLatin1String("telephone") || n == QLatin1String("cellphone") ||
        n.endsWith(QStringLiteral("_phone")) || n.endsWith(QStringLiteral("_mobile")) ||
        n == QStringLiteral("手机") || n == QStringLiteral("手机号") || n == QStringLiteral("电话")) {
        return fits(11) ? QStringLiteral("phone") : QString{};
    }
    if (n == QLatin1String("url") || n == QLatin1String("website") || n == QLatin1String("homepage") ||
        n == QLatin1String("avatar") || n == QLatin1String("avatar_url") || n == QLatin1String("link") ||
        n.endsWith(QStringLiteral("_url")) || n == QStringLiteral("网址") || n == QStringLiteral("链接")) {
        return fits(28) ? QStringLiteral("url") : QString{};
    }
    if (n == QLatin1String("ip") || n == QLatin1String("ip_addr") || n == QLatin1String("ip_address") ||
        n == QLatin1String("client_ip") || n == QLatin1String("host_ip") || n == QLatin1String("ipv4")) {
        return fits(15) ? QStringLiteral("ipv4") : QString{};
    }
    if (n == QLatin1String("city") || n.endsWith(QStringLiteral("_city")) || n == QStringLiteral("城市")) {
        if (asciiOnly)
            return fits(10) ? QStringLiteral("city_en") : QString{};
        return fits(4) ? QStringLiteral("city") : QString{};
    }
    if (n == QLatin1String("address") || n == QLatin1String("street") || n == QLatin1String("addr") ||
        n.endsWith(QStringLiteral("_address")) || n == QStringLiteral("地址") || n == QStringLiteral("详细地址")) {
        if (asciiOnly)
            return fits(16) ? QStringLiteral("address_en") : QString{};
        return fits(16) ? QStringLiteral("address") : QString{};
    }
    if (n == QLatin1String("company") || n == QLatin1String("org_name") || n == QLatin1String("enterprise") ||
        n == QLatin1String("company_name") || n == QStringLiteral("公司") || n == QStringLiteral("企业")) {
        if (asciiOnly)
            return fits(12) ? QStringLiteral("company_en") : QString{};
        return fits(10) ? QStringLiteral("company") : QString{};
    }
    return {};
}

IntegerBounds decimalCheckBounds(const TableDefinition& table, const QString& column, int scale,
                                 IntegerBounds bounds, const QString& domainCheck) {
    const auto escaped = QRegularExpression::escape(column);
    const auto field = QStringLiteral("(?:%1|\"%1\"|`%1`|\\[%1\\])").arg(escaped);
    for (const auto& constraint : table.objects) {
        if (constraint.kind != TableObjectKind::Check || !constraint.enabled) continue;
        applyDecimalCheckExpr(constraint.expression, field, scale, bounds);
    }
    if (!domainCheck.isEmpty()) {
        const QString domField = QStringLiteral("(?:VALUE|%1|\"%1\"|`%1`|\\[%1\\])").arg(escaped);
        applyDecimalCheckExpr(domainCheck, domField, scale, bounds);
    }
    return bounds;
}

int decimalScale(const FieldType& type) {
    if (type.precision && (type.name == QLatin1String("decimal") ||
                           type.name == QLatin1String("numeric") ||
                           type.name == QLatin1String("number"))) {
        return std::clamp(type.scale, 0, 9);
    }
    return 2;
}

IntegerBounds decimalBounds(const FieldType& type, int scale) {
    IntegerBounds result;
    if (type.unsignedNumber) result.min = 0;
    if (!type.precision || type.scale < 0 ||
        (type.name != QLatin1String("numeric") && type.name != QLatin1String("decimal") &&
         type.name != QLatin1String("number")))
        return result;
    const auto digits = std::clamp(type.precision - type.scale + scale, 0, 19);
    if (digits >= 19) return result;
    qint64 power = 1;
    for (int i = 0; i < digits; ++i) power *= 10;
    result.max = power - 1;
    if (!type.unsignedNumber) result.min = -result.max;
    return result;
}

namespace {
enum class Shape { Uniform, Low, High, Bell };
Shape shapeFrom(const QString& value) {
    const auto mode = value.trimmed().toLower();
    if (mode.isEmpty() || mode == QLatin1String("uniform") || mode == QStringLiteral("均匀")) return Shape::Uniform;
    if (mode == QLatin1String("low") || mode == QStringLiteral("偏低")) return Shape::Low;
    if (mode == QLatin1String("high") || mode == QStringLiteral("偏高")) return Shape::High;
    if (mode == QLatin1String("bell") || mode == QStringLiteral("钟形")) return Shape::Bell;
    fail(QStringLiteral("分布应为均匀、偏低、偏高、钟形，或填写区间权重"));
}

struct Interval {
    qint64 low, high;
    double cumulative;
};
double weight(const QString& text) {
    bool ok = false;
    const auto value = text.toDouble(&ok);
    if (!ok || !std::isfinite(value) || value <= 0 || value > 1.e9)
        fail(QStringLiteral("权重须大于零且不超过 10 亿"));
    return value;
}

qint64 integer(const QString& value) {
    bool ok = false;
    const auto result = value.trimmed().toLongLong(&ok);
    if (!ok) fail(QStringLiteral("需要有效的 64 位整数"));
    return result;
}

qint64 fixed(const QString& value, int scale) {
    static const QRegularExpression syntax(R"rx(^([+-]?)([0-9]+)(?:\.([0-9]+))?$)rx");
    const auto m = syntax.match(value.trimmed());
    if (!m.hasMatch() || m.captured(3).size() > scale)
        fail(quesail::trText(QStringLiteral("请输入最多 %1 位小数")).arg(scale));
    auto digits = m.captured(2) + m.captured(3).leftJustified(scale, QLatin1Char('0'));
    return integer(m.captured(1) + digits);
}

QString decimalValue(qint64 fixedVal, int scale) {
    auto text = QString::number(fixedVal);
    if (!scale) return text;
    const bool negative = text.startsWith(QLatin1Char('-'));
    if (negative) text.remove(0, 1);
    text = text.rightJustified(scale + 1, QLatin1Char('0'));
    text.insert(int(text.size()) - scale, QLatin1Char('.'));
    if (negative) text.prepend(QLatin1Char('-'));
    return text;
}

template<class Parse>
QVector<Interval> ranges(const QString& text, Parse parse, IntegerBounds bounds = {}) {
    const auto parts = text.split(QLatin1Char(';'), Qt::SkipEmptyParts);
    if (parts.isEmpty() || parts.size() > 128) fail(QStringLiteral("至少输入一个区间，最多 128 个"));
    QVector<Interval> result;
    double sum = 0;
    for (const auto& part : parts) {
        const int at = part.lastIndexOf(QLatin1Char('@'));
        if (parts.size() > 1 && at < 0) fail(QStringLiteral("多个区间需要分别填写 @权重"));
        const auto limits = (at < 0 ? part : part.left(at)).split(QStringLiteral(".."));
        if (limits.size() < 1 || limits.size() > 2) fail(QStringLiteral("区间格式为 起点..终点"));
        const qint64 low = parse(limits.front().trimmed());
        const qint64 high = limits.size() == 1 ? low : parse(limits.back().trimmed());
        if (low > high || low < bounds.min || high > bounds.max)
            fail(QStringLiteral("区间超出字段类型或 CHECK 的范围，或起点大于终点"));
        sum += at < 0 ? 1 : weight(part.mid(at + 1).trimmed());
        result << Interval{low, high, sum};
    }
    return result;
}

template<class T>
const T& weighted(const QVector<T>& entries, Random& random) {
    const auto draw = std::uniform_real_distribution<double>(0, entries.back().cumulative)(random);
    const auto entry = std::upper_bound(entries.begin(), entries.end(), draw,
                                         [](double x, const T& candidate) { return x < candidate.cumulative; });
    return entry == entries.end() ? entries.back() : *entry;
}
qint64 sample(const QVector<Interval>& intervals, Shape shape, Random& engine) {
    const auto& interval = weighted(intervals, engine);
    auto values = std::uniform_int_distribution<qint64>(interval.low, interval.high);
    const auto a = values(engine);
    if (shape == Shape::Uniform) return a;
    const auto b = values(engine);
    if (shape == Shape::Low) return std::min(a, b);
    if (shape == Shape::High) return std::max(a, b);
    const auto average = (static_cast<long double>(a) + b + values(engine)) / 3;
    if (average <= interval.low) return interval.low;
    if (average >= interval.high) return interval.high;
    return static_cast<qint64>(average);
}

struct Choice {
    QVariant value;
    double cumulative = 0;
};
QVariant scalar(const QString& text, const FieldType& type, DatabaseKind driver) {
    if (type.family == Family::Integer || type.family == Family::Year) {
        if (type.unsignedNumber && type.name.startsWith(QStringLiteral("bigint"))) {
            bool ok = false;
            auto unsignedValue = text.toULongLong(&ok);
            if (ok && unsignedValue > quint64(std::numeric_limits<qint64>::max()) && !text.startsWith(QLatin1Char('-')))
                return QString::number(unsignedValue);
        }
        const auto n = integer(text);
        const auto bounds = type.family == Family::Year ? IntegerBounds{1901, 2155} : integerBounds(type, driver);
        if (n < bounds.min || n > bounds.max) fail(QStringLiteral("整数超出字段类型范围"));
        return QVariant::fromValue(n);
    }
    if (type.family == Family::Boolean) {
        if (text.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0 || text == QLatin1String("1")) return true;
        if (text.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0 || text == QLatin1String("0")) return false;
        fail(QStringLiteral("布尔值应为 true、false、1 或 0"));
    }
    if (type.family == Family::Binary) {
        if (!text.startsWith(QStringLiteral("hex:")) || (text.size() - 4) % 2 != 0 ||
            text.mid(4).contains(QRegularExpression(QStringLiteral("[^0-9a-fA-F]"))))
            fail(QStringLiteral("二进制固定值用 hex: 开头，后接成对的十六进制字符"));
        return QByteArray::fromHex(text.mid(4).toLatin1());
    }
    return text.isNull() ? QStringLiteral("") : text;
}
QVector<Choice> choices(const QString& text, const FieldType& type, DatabaseKind driver) {
    const auto parts = text.split(QLatin1Char(';'), Qt::SkipEmptyParts);
    if (parts.isEmpty() || parts.size() > 256) fail(QStringLiteral("填写 1 至 256 个候选值"));
    double total = 0;
    QVector<Choice> values;
    for (const auto& part : parts) {
        const int at = part.lastIndexOf(QLatin1Char('@'));
        total += at < 0 ? 1 : weight(part.mid(at + 1).trimmed());
        values << Choice{scalar((at < 0 ? part : part.left(at)).trimmed(), type, driver), total};
    }
    return values;
}

QDateTime utc(const QString& text) {
    const auto date = QDate::fromString(text, Qt::ISODate);
    if (date.isValid()) return QDateTime(date, QTime(0, 0), QTimeZone::utc());
    auto dateTime = QDateTime::fromString(text, Qt::ISODate);
    if (!dateTime.isValid()) fail(QStringLiteral("日期时间需使用 ISO 格式，如 2026-01-10T22:30:00Z"));
    if (dateTime.timeSpec() == Qt::LocalTime)
        return QDateTime(dateTime.date(), dateTime.time(), QTimeZone::utc());
    return dateTime.toUTC();
}

Rule temporal(const QString& text, const QString& distribution, const FieldType& type) {
    const bool hourly = distribution.contains(QLatin1Char('@')) || distribution.contains(QStringLiteral(".."));
    const auto shape = hourly ? Shape::Uniform : shapeFrom(distribution);
    if (type.family == Family::Date) {
        if (hourly) fail(QStringLiteral("DATE 字段不能设置小时权重"));
        const auto days = ranges(text, [](const QString& s) {
            const auto date = QDate::fromString(s, Qt::ISODate);
            if (!date.isValid()) fail(QStringLiteral("日期格式为 YYYY-MM-DD"));
            return date.toJulianDay();
        });
        return {QStringLiteral("temporal"), [days, shape](qint64, Random& random) {
            return QDate::fromJulianDay(sample(days, shape, random)).toString(Qt::ISODate);
        }, {}};
    }
    if (type.family == Family::Time) {
        if (hourly) {
            if (text.trimmed() != QStringLiteral("00:00:00..23:59:59"))
                fail(QStringLiteral("小时权重需要完整时间范围 00:00:00..23:59:59"));
            const auto hours = ranges(distribution, integer, {0, 23});
            return {QStringLiteral("temporal"), [hours](qint64, Random& random) {
                const auto hour = int(sample(hours, Shape::Uniform, random));
                return QTime(hour, std::uniform_int_distribution<int>(0, 59)(random),
                             std::uniform_int_distribution<int>(0, 59)(random)).toString(QStringLiteral("HH:mm:ss"));
            }, {}};
        }
        const auto seconds = ranges(text, [](const QString& s) {
            const auto time = QTime::fromString(s, QStringLiteral("HH:mm:ss"));
            if (!time.isValid()) fail(QStringLiteral("时间格式为 HH:mm:ss"));
            return qint64(QTime(0, 0).secsTo(time));
        });
        return {QStringLiteral("temporal"), [seconds, shape](qint64, Random& random) {
            return QTime(0, 0).addSecs(int(sample(seconds, shape, random))).toString(QStringLiteral("HH:mm:ss"));
        }, {}};
    }
    if (type.family != Family::DateTime) fail(QStringLiteral("时间分布需要 DATE、TIME 或日期时间字段"));
    const auto parts = text.split(QStringLiteral(".."));
    if (parts.size() != 2) fail(QStringLiteral("日期时间范围需填写 起点..终点"));
    const auto first = utc(parts.front().trimmed());
    auto end = utc(parts.back().trimmed());
    const auto dateOnly = [](const QString& value) { return QDate::fromString(value.trimmed(), Qt::ISODate).isValid(); };
    if (dateOnly(parts.back())) end = end.addSecs(86399);
    if (first > end) fail(QStringLiteral("时间范围的起点应早于或等于终点"));
    if (hourly && (!dateOnly(parts.front()) || !dateOnly(parts.back())))
        fail(QStringLiteral("设置小时权重时，请用完整自然日范围 YYYY-MM-DD..YYYY-MM-DD"));
    const QVector<Interval> seconds{{first.toSecsSinceEpoch(), end.toSecsSinceEpoch(), 1}};
    const auto hours = hourly ? ranges(distribution, integer, {0, 23}) : QVector<Interval>{};
    const auto countDays = first.date().daysTo(end.date());
    return {QStringLiteral("temporal"), [=](qint64, Random& random) {
        auto instant = QDateTime::fromSecsSinceEpoch(sample(seconds, shape, random), QTimeZone::utc());
        if (hourly) {
            const auto date = first.date().addDays(std::uniform_int_distribution<qint64>(0, countDays)(random));
            const auto hour = int(sample(hours, Shape::Uniform, random));
            instant = QDateTime(date, QTime(hour, 0).addSecs(std::uniform_int_distribution<int>(0, 3599)(random)), QTimeZone::utc());
        }
        auto value = instant.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        if (type.timeZone) value += QStringLiteral("+00:00");
        return value;
    }, {}};
}

QVariant generateAutoValue(const FieldType& type, DatabaseKind driver, qint64 row, Random& random, int depth) {
    if (depth > 3)
        return QStringLiteral("sample_%1").arg(row + 1);
    switch (type.family) {
    case Family::Uuid:
        return generateUuidV4(random);
    case Family::Json:
        return QStringLiteral(R"({"id":%1,"tag":"sample_%1"})").arg(row + 1);
    case Family::Xml:
        return QStringLiteral(R"(<item id="%1">sample</item>)").arg(row + 1);
    case Family::Inet: {
        const auto byte = [&] { return std::uniform_int_distribution<int>(1, 254)(random); };
        const auto hexByte = [&] {
            return QString::number(std::uniform_int_distribution<int>(0, 255)(random), 16)
                .rightJustified(2, QLatin1Char('0'));
        };
        if (type.name == QLatin1String("macaddr8"))
            return QStringLiteral("02:%1:%2:%3:%4:%5:%6:%7")
                .arg(hexByte(), hexByte(), hexByte(), hexByte(), hexByte(), hexByte(), hexByte());
        if (type.name == QLatin1String("macaddr"))
            return QStringLiteral("02:%1:%2:%3:%4:%5")
                .arg(hexByte(), hexByte(), hexByte(), hexByte(), hexByte());
        if (type.name == QLatin1String("ipv6"))
            return QStringLiteral("fd00::%1:%2")
                .arg(QString::number(std::uniform_int_distribution<int>(1, 65535)(random), 16),
                     QString::number(std::uniform_int_distribution<int>(1, 65535)(random), 16));
        if (type.name == QLatin1String("cidr"))
            return QStringLiteral("10.%1.%2.0/24").arg(byte()).arg(byte());
        return QStringLiteral("10.%1.%2.%3").arg(byte()).arg(byte()).arg(byte());
    }
    case Family::Interval:
        if (type.name == QLatin1String("duration"))
            return QStringLiteral("%1d%2h").arg(std::uniform_int_distribution<int>(1, 30)(random))
                .arg(std::uniform_int_distribution<int>(0, 23)(random));
        return QStringLiteral("%1 days").arg(std::uniform_int_distribution<int>(1, 30)(random));
    case Family::Year:
        return QVariant::fromValue(qint64(std::uniform_int_distribution<int>(2020, 2026)(random)));
    case Family::Set: {
        if (type.setValues.isEmpty())
            return QStringLiteral("");
        const int idx = std::uniform_int_distribution<int>(0, int(type.setValues.size()) - 1)(random);
        return type.setValues.at(idx);
    }
    case Family::Array: {
        TableColumn elemCol;
        elemCol.name = QStringLiteral("elem");
        elemCol.type = type.elementType.isEmpty() ? QStringLiteral("text") : type.elementType;
        const auto elemType = fieldType(elemCol, driver);
        const QString v1 = generateAutoValue(elemType, driver, row, random, depth + 1).toString();
        if (usesPostgresCompatibleSql(driver))
            return QLatin1Char('{') + quotePgArrayElement(v1) + QLatin1Char('}');
        const bool isNumeric = elemType.family == Family::Integer || elemType.family == Family::Decimal ||
                               elemType.family == Family::Boolean || elemType.family == Family::Year;
        return QLatin1Char('[') + (isNumeric ? v1 : escapeSqlSingleQuoted(v1)) + QLatin1Char(']');
    }
    case Family::Composite: {
        if (driver == DatabaseKind::DuckDb) {
            QStringList pairs;
            for (const auto& member : type.compositeFields) {
                TableColumn mc;
                mc.name = member.name;
                mc.type = member.type;
                mc.resolvedBaseType = member.resolvedBaseType;
                mc.enumValues = member.enumValues;
                const auto mt = fieldType(mc, driver);
                const QString mv = generateAutoValue(mt, driver, row, random, depth + 1).toString();
                const bool isNum = mt.family == Family::Integer || mt.family == Family::Decimal ||
                                   mt.family == Family::Boolean || mt.family == Family::Year;
                pairs << escapeSqlSingleQuoted(member.name) + QStringLiteral(": ") +
                             (isNum ? mv : escapeSqlSingleQuoted(mv));
            }
            return QLatin1Char('{') + pairs.join(QStringLiteral(", ")) + QLatin1Char('}');
        }
        QStringList elems;
        for (const auto& member : type.compositeFields) {
            TableColumn mc;
            mc.name = member.name;
            mc.type = member.type;
            mc.resolvedBaseType = member.resolvedBaseType;
            mc.enumValues = member.enumValues;
            const auto mt = fieldType(mc, driver);
            const QString mv = generateAutoValue(mt, driver, row, random, depth + 1).toString();
            elems << quotePgCompositeElement(mv);
        }
        return QLatin1Char('(') + elems.join(QLatin1Char(',')) + QLatin1Char(')');
    }
    case Family::Enum:
        if (!type.enumValues.isEmpty())
            return type.enumValues.at(std::uniform_int_distribution<int>(0, int(type.enumValues.size()) - 1)(random));
        return QStringLiteral("");
    case Family::Integer:
        return QVariant::fromValue(row + 1);
    case Family::Decimal:
        return decimalValue((row + 1) * 100, decimalScale(type));
    case Family::Boolean:
        return (row % 2 == 0);
    case Family::Date:
        return QDate::currentDate().addDays(-int(row % 30)).toString(Qt::ISODate);
    case Family::Time:
        return QTime(12, int(row % 60), 0).toString(QStringLiteral("HH:mm:ss"));
    case Family::DateTime: {
        QString s = QDateTime::currentDateTimeUtc().addSecs(-row * 60).toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        if (type.timeZone) s += QStringLiteral("+00:00");
        return s;
    }
    case Family::Binary: {
        const int len = type.width > 0 ? std::min(type.width, 8) : 4;
        QByteArray bytes(len, Qt::Uninitialized);
        for (int i = 0; i < len; ++i)
            bytes[i] = char(random() & 0xff);
        return bytes;
    }
    case Family::Text:
    case Family::Other:
    default: {
        QString text = QStringLiteral("sample_%1").arg(row + 1);
        if (type.width > 0 && int(text.size()) > type.width)
            text = text.left(type.width);
        return text;
    }
    }
}
} // namespace

QString numericRuleExample(const FieldType& type, std::optional<IntegerBounds> boundsOverride) {
    if (type.family == Family::Year) return QStringLiteral("2020..2026");
    if (type.family != Family::Decimal) return QStringLiteral("1..100");
    const int scale = decimalScale(type);
    const auto bounds = boundsOverride ? *boundsOverride : decimalBounds(type, scale);
    qint64 unit = 1;
    for (int i = 0; i < scale; ++i) unit *= 10;
    qint64 low = unit;
    qint64 high = 100 * unit;
    if (bounds.min > bounds.max)
        return decimalValue(0, scale) + QStringLiteral("..") + decimalValue(0, scale);
    low = std::clamp(low, bounds.min, bounds.max);
    high = std::clamp(high, low, bounds.max);
    return decimalValue(low, scale) + QStringLiteral("..") + decimalValue(high, scale);
}

QString autoRuleExample(const FieldType& type) {
    switch (type.family) {
    case Family::Uuid: return QStringLiteral("uuid-v4");
    case Family::Json: return QStringLiteral(R"({"id":1,"tag":"sample_1"})");
    case Family::Xml: return QStringLiteral(R"(<item id="1">sample</item>)");
    case Family::Inet: return type.name.startsWith(QLatin1String("macaddr")) ? QStringLiteral("mac") : type.name;
    case Family::Interval: return type.name == QLatin1String("duration") ? QStringLiteral("1d2h") : QStringLiteral("1..30 days");
    case Family::Array: return QStringLiteral("[elem]");
    case Family::Composite: return QStringLiteral("(...)");
    case Family::Set: return type.setValues.join(QLatin1Char(','));
    case Family::Year: return QStringLiteral("2020..2026");
    case Family::Binary: return QStringLiteral("random-bytes");
    default: return QStringLiteral("auto");
    }
}

bool isSafeSqlCastType(const QString& typeName) {
    const QString t = typeName.trimmed();
    if (t.isEmpty() || t.size() > 128) return false;
    static const QRegularExpression safeType(
        R"(\A(?:"[^";]+"|[A-Za-z_][A-Za-z0-9_$]*)(?:\.(?:"[^";]+"|[A-Za-z_][A-Za-z0-9_$]*))?(?:\s+(?:varying|precision|with(?:out)?\s+time\s+zone|character))*(?:\s*\(\s*\d+(?:\s*,\s*-?\d+)?\s*\))?(?:\s*\[\s*\])*\z)",
        QRegularExpression::CaseInsensitiveOption);
    return safeType.match(t).hasMatch();
}

Rule prepareRule(const TableColumn& column, const FieldType& type, DatabaseKind driver,
                 IntegerBounds bounds, const QJsonObject& config, std::optional<qint64> nextId,
                 std::optional<IntegerBounds> decBoundsOverride) {
    auto kind = config.value(QStringLiteral("kind")).toString(QStringLiteral("default"));
    if (kind == QLatin1String("default") && requiresEnumRule(column, type, driver))
        kind = QStringLiteral("enum");
    const auto value = config.value(QStringLiteral("value")).toString();
    const auto distribution = config.value(QStringLiteral("distribution")).toString();
    if (value.size() > 32768 || distribution.size() > 4096) fail(QStringLiteral("字段规则的参数过长"));
    if (kind == QLatin1String("default")) return {kind, {}, {}};
    if (readOnlyColumn(column)) fail(QStringLiteral("标识或计算字段需使用数据库默认值"));
    if (kind == QLatin1String("foreign")) return {kind, {}, {}};
    if (kind == QLatin1String("auto")) {
        const QString mode = value.trimmed().toLower();
        if (!mode.isEmpty() && mode != QLatin1String("auto") &&
            QStringList{QStringLiteral("email"), QStringLiteral("phone"), QStringLiteral("url"),
                        QStringLiteral("ipv4"), QStringLiteral("uuid"), QStringLiteral("city"),
                        QStringLiteral("city_en"), QStringLiteral("address"), QStringLiteral("address_en"),
                        QStringLiteral("company"), QStringLiteral("company_en")}.contains(mode)) {
            return {kind, [mode](qint64 row, Random& random) -> QVariant {
                if (mode == QLatin1String("email"))
                    return QStringLiteral("user_%1@example.com").arg(row + 1);
                if (mode == QLatin1String("phone"))
                    return QStringLiteral("138%1").arg(std::uniform_int_distribution<qint64>(10000000, 99999999)(random));
                if (mode == QLatin1String("url"))
                    return QStringLiteral("https://example.com/item/%1").arg(row + 1);
                if (mode == QLatin1String("ipv4")) {
                    const auto b = [&] { return std::uniform_int_distribution<int>(1, 254)(random); };
                    return QStringLiteral("10.%1.%2.%3").arg(b()).arg(b()).arg(b());
                }
                if (mode == QLatin1String("uuid"))
                    return generateUuidV4(random);
                static const QStringList citiesZh{QStringLiteral("北京"), QStringLiteral("上海"), QStringLiteral("深圳"),
                                                  QStringLiteral("杭州"), QStringLiteral("成都"), QStringLiteral("广州")};
                static const QStringList citiesEn{QStringLiteral("Beijing"), QStringLiteral("Shanghai"),
                                                  QStringLiteral("Shenzhen"), QStringLiteral("Hangzhou"),
                                                  QStringLiteral("Chengdu"), QStringLiteral("Austin")};
                if (mode == QLatin1String("city"))
                    return citiesZh.at(std::uniform_int_distribution<int>(0, int(citiesZh.size()) - 1)(random));
                if (mode == QLatin1String("city_en"))
                    return citiesEn.at(std::uniform_int_distribution<int>(0, int(citiesEn.size()) - 1)(random));
                if (mode == QLatin1String("address"))
                    return quesail::trText(QStringLiteral("北京市朝阳区建国路%1号")).arg(std::uniform_int_distribution<int>(1, 999)(random));
                if (mode == QLatin1String("address_en"))
                    return QStringLiteral("%1 Main St").arg(std::uniform_int_distribution<int>(1, 999)(random));
                static const QStringList compZh{QStringLiteral("星航科技有限公司"), QStringLiteral("云启数据集团"),
                                                QStringLiteral("远景软件股份"), QStringLiteral("明德信息技术")};
                static const QStringList compEn{QStringLiteral("Acme Corp"), QStringLiteral("Northstar"),
                                                QStringLiteral("Peak Labs"), QStringLiteral("Orbit Tech")};
                if (mode == QLatin1String("company"))
                    return compZh.at(std::uniform_int_distribution<int>(0, int(compZh.size()) - 1)(random));
                return compEn.at(std::uniform_int_distribution<int>(0, int(compEn.size()) - 1)(random));
            }, {}};
        }
        return {kind, [type, driver](qint64 row, Random& random) {
            return generateAutoValue(type, driver, row, random, 0);
        }, {}};
    }
    if (kind == QLatin1String("enum")) {
        if (type.family != Family::Enum) fail(QStringLiteral("枚举候选值规则需要 ENUM 枚举字段"));
        if (type.enumValues.isEmpty()) fail(QStringLiteral("无法读取 ENUM 候选值，请重新读取字段或手动指定固定值"));
        return {kind, [values = type.enumValues](qint64, Random& random) {
            return values.at(std::uniform_int_distribution<int>(0, int(values.size()) - 1)(random));
        }, {}};
    }
    if (kind == QLatin1String("null")) {
        if (!column.nullable || column.primaryKey) fail(QStringLiteral("字段不允许 NULL"));
        return {kind, [](qint64, Random&) { return QVariant{}; }, {}};
    }
    if (kind == QLatin1String("constant")) {
        const auto constant = scalar(value, type, driver);
        return {kind, [constant](qint64, Random&) { return constant; }, {}};
    }
    if (kind == QLatin1String("sequence")) {
        if (type.family != Family::Integer && type.family != Family::Decimal)
            fail(QStringLiteral("递增整数需要数值字段"));
        const auto start = nextId ? *nextId : integer(value);
        if (start < bounds.min || start > bounds.max) fail(QStringLiteral("起始值超出字段类型范围"));
        return {kind, [start, bounds](qint64 row, Random&) {
            if (start > std::numeric_limits<qint64>::max() - row || start + row > bounds.max)
                fail(QStringLiteral("递增值超出字段类型范围"));
            return QVariant::fromValue(start + row);
        }, start};
    }
    if (kind == QLatin1String("series")) {
        if (type.family != Family::Text) fail(QStringLiteral("文本加序号需要字符字段"));
        const qint64 start = nextId ? *nextId : 1;
        return {kind, [value, start, type](qint64 row, Random&) {
            return formatSeriesValue(value, start + row, type);
        }, start};
    }
    if (kind == QLatin1String("number")) {
        if (type.family != Family::Integer && type.family != Family::Decimal && type.family != Family::Year)
            fail(QStringLiteral("数值分布需要整数或数值字段"));
        const auto shape = shapeFrom(distribution);
        if (type.family == Family::Integer || type.family == Family::Year) {
            const auto effBounds = type.family == Family::Year ? IntegerBounds{1901, 2155} : bounds;
            const auto bins = ranges(value, integer, effBounds);
            return {kind, [bins, shape](qint64, Random& random) {
                return QVariant::fromValue(sample(bins, shape, random));
            }, {}};
        }
        const int scale = decimalScale(type);
        const auto dBounds = decBoundsOverride ? *decBoundsOverride : decimalBounds(type, scale);
        const auto bins = ranges(value, [scale](const QString& s) { return fixed(s, scale); }, dBounds);
        return {kind, [bins, scale, shape](qint64, Random& random) {
            return decimalValue(sample(bins, shape, random), scale);
        }, {}};
    }
    if (kind == QLatin1String("choice")) {
        const auto entries = choices(value, type, driver);
        return {kind, [entries](qint64, Random& random) { return weighted(entries, random).value; }, {}};
    }
    if (kind == QLatin1String("temporal")) return temporal(value, distribution, type);
    if (kind == QLatin1String("regex")) {
        if (type.family != Family::Text) fail(QStringLiteral("正则生成需要字符字段"));
        const Regex pattern(value);
        return {kind, [pattern, type](qint64, Random& random) {
            return pattern.generate(random, type.width > 0 ? type.width : 8192);
        }, {}};
    }
    if (kind == QLatin1String("name")) {
        if (type.family != Family::Text) fail(QStringLiteral("姓名生成需要字符字段"));
        const bool chinese = value == QStringLiteral("中文") || value.compare(QStringLiteral("zh"), Qt::CaseInsensitive) == 0;
        if (!chinese && value != QStringLiteral("英文") && value.compare(QStringLiteral("en"), Qt::CaseInsensitive) != 0)
            fail(QStringLiteral("姓名参数可填中文或英文"));
        return {kind, [chinese](qint64, Random& engine) {
            static const QStringList lastZh{QStringLiteral("陈"), QStringLiteral("林"), QStringLiteral("周"),
                                            QStringLiteral("张"), QStringLiteral("王"), QStringLiteral("徐"),
                                            QStringLiteral("黄"), QStringLiteral("李"), QStringLiteral("杨"),
                                            QStringLiteral("郑"), QStringLiteral("刘"), QStringLiteral("喻")};
            static const QStringList firstZh{QStringLiteral("可欣"), QStringLiteral("若宁"), QStringLiteral("子安"),
                                             QStringLiteral("欣然"), QStringLiteral("文远"), QStringLiteral("思雨"),
                                             QStringLiteral("明杰"), QStringLiteral("佳宜"), QStringLiteral("晓悦"),
                                             QStringLiteral("涵"), QStringLiteral("浩"), QStringLiteral("婧")};
            static const QStringList lastEn{QStringLiteral("Smith"), QStringLiteral("Walker"), QStringLiteral("Brown"),
                                            QStringLiteral("Green"), QStringLiteral("Clark"), QStringLiteral("Lopez"),
                                            QStringLiteral("Wilson"), QStringLiteral("Patel")};
            static const QStringList firstEn{QStringLiteral("Alex"), QStringLiteral("Jordan"), QStringLiteral("Sam"),
                                             QStringLiteral("Taylor"), QStringLiteral("Drew"), QStringLiteral("Casey"),
                                             QStringLiteral("Morgan"), QStringLiteral("Riley")};
            const auto choose = [&](const QStringList& names) {
                return names.at(std::uniform_int_distribution<int>(0, int(names.size()) - 1)(engine));
            };
            if (chinese) return choose(lastZh) + choose(firstZh);
            return choose(firstEn) + QLatin1Char(' ') + choose(lastEn);
        }, {}};
    }
    fail(QStringLiteral("未知的生成规则"));
}
}
