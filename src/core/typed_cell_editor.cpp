// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/typed_cell_editor.hpp"
#include "quesail/i18n.hpp"

#include <QDate>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QJsonValue>
#include <QMetaType>
#include <QRegularExpression>
#include <QTime>
#include <QUuid>

namespace quesail {
namespace {

QString extractBaseTypeToken(const QString &trimmedLower) {
    int end = 0;
    const int n = int(trimmedLower.size());
    while (end < n) {
        const QChar ch = trimmedLower.at(end);
        if (ch == QLatin1Char('(') || ch.isSpace() || ch == QLatin1Char('['))
            break;
        ++end;
    }
    QString token = trimmedLower.mid(0, end);
    // Strip schema prefixes such as public.my_enum or dbo.custom_type if present.
    const int dotPos = token.lastIndexOf(QLatin1Char('.'));
    if (dotPos >= 0 && dotPos + 1 < int(token.size()))
        token = token.mid(dotPos + 1);
    token.remove(QLatin1Char('"'));
    token.remove(QLatin1Char('`'));
    token.remove(QLatin1Char('['));
    token.remove(QLatin1Char(']'));
    return token;
}

bool isMaxSizedCharacterType(const QString &trimmedLower, const QString &base) {
    if (base != QLatin1String("varchar") && base != QLatin1String("nvarchar") &&
        base != QLatin1String("varchar2") && base != QLatin1String("nvarchar2") &&
        base != QLatin1String("character") && base != QLatin1String("char") &&
        base != QLatin1String("nchar")) {
        return false;
    }
    static const QRegularExpression maxRe(QStringLiteral("\\(\\s*max\\s*\\)"),
                                          QRegularExpression::CaseInsensitiveOption);
    return maxRe.match(trimmedLower).hasMatch();
}

bool isSingleBitType(const QString &trimmedLower, const QString &base) {
    if (base != QLatin1String("bit"))
        return false;
    static const QRegularExpression bitWidthRe(QStringLiteral("^bit\\s*\\(\\s*(\\d+)\\s*\\)"),
                                               QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = bitWidthRe.match(trimmedLower);
    if (m.hasMatch())
        return m.captured(1).toInt() == 1;
    // Bare BIT (SQL Server / PostgreSQL / MySQL without explicit width) represents a 1-bit flag.
    return true;
}

bool isBooleanBaseType(const QString &trimmedLower, const QString &base) {
    return base == QLatin1String("bool") ||
           base == QLatin1String("boolean") ||
           base == QLatin1String("logical") ||
           isSingleBitType(trimmedLower, base);
}

bool isJsonBaseType(const QString &base) {
    return base == QLatin1String("json") ||
           base == QLatin1String("jsonb") ||
           base == QLatin1String("super");
}

bool isUuidBaseType(const QString &base) {
    return base == QLatin1String("uuid") ||
           base == QLatin1String("uniqueidentifier") ||
           base == QLatin1String("guid");
}

bool isDateTimeBaseType(const QString &trimmedLower, const QString &base) {
    if (base == QLatin1String("datetime") ||
        base == QLatin1String("datetime2") ||
        base == QLatin1String("smalldatetime") ||
        base == QLatin1String("datetimeoffset") ||
        base == QLatin1String("timestamp") ||
        base == QLatin1String("timestamptz") ||
        base == QLatin1String("timestamp_tz") ||
        base == QLatin1String("timestamp_ltz") ||
        base == QLatin1String("timestamp_ntz") ||
        base == QLatin1String("timestamp64")) {
        return true;
    }
    if (trimmedLower.contains(QLatin1String("timestamp with time zone")) ||
        trimmedLower.contains(QLatin1String("timestamp without time zone")) ||
        trimmedLower.contains(QLatin1String("timestamp with local time zone"))) {
        return true;
    }
    return false;
}

bool isTimeBaseType(const QString &trimmedLower, const QString &base) {
    if (base == QLatin1String("time") ||
        base == QLatin1String("timetz")) {
        return true;
    }
    if (trimmedLower.contains(QLatin1String("time with time zone")) ||
        trimmedLower.contains(QLatin1String("time without time zone"))) {
        return true;
    }
    return false;
}

bool isDateBaseType(const QString &base) {
    return base == QLatin1String("date") || base == QLatin1String("date32");
}

bool isMultilineTextBaseType(const QString &trimmedLower, const QString &base) {
    if (base == QLatin1String("text") ||
        base == QLatin1String("tinytext") ||
        base == QLatin1String("mediumtext") ||
        base == QLatin1String("longtext") ||
        base == QLatin1String("clob") ||
        base == QLatin1String("nclob") ||
        base == QLatin1String("ntext") ||
        base == QLatin1String("xml") ||
        base == QLatin1String("xmltype") ||
        base == QLatin1String("citext") ||
        base == QLatin1String("memo")) {
        return true;
    }
    return isMaxSizedCharacterType(trimmedLower, base);
}

bool isNumericBaseType(const QString &base) {
    return base == QLatin1String("int") ||
           base == QLatin1String("integer") ||
           base == QLatin1String("int2") ||
           base == QLatin1String("int4") ||
           base == QLatin1String("int8") ||
           base == QLatin1String("int16") ||
           base == QLatin1String("int32") ||
           base == QLatin1String("int64") ||
           base == QLatin1String("int128") ||
           base == QLatin1String("uint8") ||
           base == QLatin1String("uint16") ||
           base == QLatin1String("uint32") ||
           base == QLatin1String("uint64") ||
           base == QLatin1String("tinyint") ||
           base == QLatin1String("smallint") ||
           base == QLatin1String("mediumint") ||
           base == QLatin1String("bigint") ||
           base == QLatin1String("serial") ||
           base == QLatin1String("smallserial") ||
           base == QLatin1String("bigserial") ||
           base == QLatin1String("decimal") ||
           base == QLatin1String("dec") ||
           base == QLatin1String("numeric") ||
           base == QLatin1String("fixed") ||
           base == QLatin1String("float") ||
           base == QLatin1String("float4") ||
           base == QLatin1String("float8") ||
           base == QLatin1String("float32") ||
           base == QLatin1String("float64") ||
           base == QLatin1String("double") ||
           base == QLatin1String("real") ||
           base == QLatin1String("binary_float") ||
           base == QLatin1String("binary_double") ||
           base == QLatin1String("number") ||
           base == QLatin1String("money") ||
           base == QLatin1String("smallmoney") ||
           base == QLatin1String("currency");
}

bool isEnumOrSetDecl(const QString &trimmedLower, bool *isSetOut = nullptr) {
    static const QRegularExpression declRe(
        QStringLiteral("^(enum|set)\\s*\\("),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = declRe.match(trimmedLower);
    if (!m.hasMatch())
        return false;
    if (isSetOut)
        *isSetOut = (m.captured(1).compare(QLatin1String("set"), Qt::CaseInsensitive) == 0);
    return true;
}

bool isValidJsonScalarFallback(const QString &trimmed, QString *prettyOut) {
    // Qt's QJsonDocument::fromJson only parses objects and arrays at the top level.
    // Wrap the trimmed text inside a single-element JSON array so RFC 8259 scalars validate accurately.
    const QByteArray wrapped = QByteArray("[") + trimmed.toUtf8() + QByteArray("]");
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(wrapped, &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray())
        return false;
    const QJsonArray arr = doc.array();
    if (arr.size() != 1)
        return false;
    if (prettyOut) {
        const QJsonValue v = arr.at(0);
        if (v.isNull())
            *prettyOut = QStringLiteral("null");
        else if (v.isBool())
            *prettyOut = v.toBool() ? QStringLiteral("true") : QStringLiteral("false");
        else if (v.isString() || v.isDouble()) {
            const QByteArray compact = doc.toJson(QJsonDocument::Compact);
            const QString s = QString::fromUtf8(compact).trimmed();
            if (int(s.size()) >= 2 && s.at(0) == QLatin1Char('[') && s.at(int(s.size()) - 1) == QLatin1Char(']'))
                *prettyOut = s.mid(1, int(s.size()) - 2).trimmed();
            else
                *prettyOut = trimmed;
        } else {
            *prettyOut = trimmed;
        }
    }
    return true;
}

} // namespace

QString cellEditorKindKey(CellEditorKind kind) {
    switch (kind) {
    case CellEditorKind::PlainText:
        return QStringLiteral("plain_text");
    case CellEditorKind::Boolean:
        return QStringLiteral("boolean");
    case CellEditorKind::Date:
        return QStringLiteral("date");
    case CellEditorKind::Time:
        return QStringLiteral("time");
    case CellEditorKind::DateTime:
        return QStringLiteral("datetime");
    case CellEditorKind::Enum:
        return QStringLiteral("enum");
    case CellEditorKind::Set:
        return QStringLiteral("set");
    case CellEditorKind::Json:
        return QStringLiteral("json");
    case CellEditorKind::MultilineText:
        return QStringLiteral("multiline_text");
    case CellEditorKind::Uuid:
        return QStringLiteral("uuid");
    case CellEditorKind::ForeignKey:
        return QStringLiteral("foreign_key");
    case CellEditorKind::Numeric:
        return QStringLiteral("numeric");
    }
    return QStringLiteral("plain_text");
}

QString cellEditorKindDisplayName(CellEditorKind kind) {
    switch (kind) {
    case CellEditorKind::PlainText:
        return trText(QStringLiteral("文本"));
    case CellEditorKind::Boolean:
        return trText(QStringLiteral("布尔值"));
    case CellEditorKind::Date:
        return trText(QStringLiteral("日期"));
    case CellEditorKind::Time:
        return trText(QStringLiteral("时间"));
    case CellEditorKind::DateTime:
        return trText(QStringLiteral("日期时间"));
    case CellEditorKind::Enum:
        return trText(QStringLiteral("枚举"));
    case CellEditorKind::Set:
        return trText(QStringLiteral("集合"));
    case CellEditorKind::Json:
        return trText(QStringLiteral("JSON"));
    case CellEditorKind::MultilineText:
        return trText(QStringLiteral("多行文本"));
    case CellEditorKind::Uuid:
        return trText(QStringLiteral("UUID"));
    case CellEditorKind::ForeignKey:
        return trText(QStringLiteral("外键关联"));
    case CellEditorKind::Numeric:
        return trText(QStringLiteral("数值"));
    }
    return trText(QStringLiteral("文本"));
}

QStringList parseEnumValuesFromColumnType(const QString &typeDecl) {
    const QString trimmed = typeDecl.trimmed();
    static const QRegularExpression headRe(
        QStringLiteral("^(?:enum|set)\\s*\\("),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = headRe.match(trimmed);
    if (!m.hasMatch())
        return {};

    const int n = int(trimmed.size());
    int pos = m.capturedEnd();
    QStringList values;
    bool inQuote = false;
    QString current;

    while (pos < n) {
        const QChar ch = trimmed.at(pos);
        const QChar next = (pos + 1 < n) ? trimmed.at(pos + 1) : QChar();
        if (!inQuote) {
            if (ch == QLatin1Char('\'')) {
                inQuote = true;
                current.clear();
                ++pos;
                continue;
            }
            if (ch == QLatin1Char(')')) {
                break;
            }
            ++pos;
            continue;
        }

        if (ch == QLatin1Char('\\') && pos + 1 < n) {
            if (next == QLatin1Char('n'))
                current.append(QLatin1Char('\n'));
            else if (next == QLatin1Char('r'))
                current.append(QLatin1Char('\r'));
            else if (next == QLatin1Char('t'))
                current.append(QLatin1Char('\t'));
            else if (next == QLatin1Char('0'))
                current.append(QChar(0));
            else
                current.append(next);
            pos += 2;
            continue;
        }
        if (ch == QLatin1Char('\'')) {
            if (next == QLatin1Char('\'')) {
                current.append(QLatin1Char('\''));
                pos += 2;
                continue;
            }
            values.append(current);
            inQuote = false;
            ++pos;
            continue;
        }
        current.append(ch);
        ++pos;
    }

    return values;
}

CellEditorSpec classifyColumnEditorSpec(const TableColumn &col,
                                        DatabaseKind dialect,
                                        bool hasOutgoingFk) {
    Q_UNUSED(dialect);
    CellEditorSpec spec;
    spec.nullable = col.nullable;
    spec.hasForeignKey = hasOutgoingFk;

    const QString trimmedLower = col.type.trimmed().toLower();
    const QString base = extractBaseTypeToken(trimmedLower);

    // Compute intrinsic capabilities even when overridden by ForeignKey.
    if (isUuidBaseType(base)) {
        spec.supportsUuid = true;
    } else if (isDateTimeBaseType(trimmedLower, base) ||
               isDateBaseType(base) ||
               isTimeBaseType(trimmedLower, base)) {
        spec.supportsNow = true;
    }

    if (hasOutgoingFk) {
        spec.kind = CellEditorKind::ForeignKey;
        spec.formatHint = trText(QStringLiteral("外键引用，可点击关联按钮查找"));
        return spec;
    }

    bool isSet = false;
    if (isEnumOrSetDecl(trimmedLower, &isSet)) {
        const QStringList members = parseEnumValuesFromColumnType(col.type);
        if (!members.isEmpty()) {
            spec.kind = isSet ? CellEditorKind::Set : CellEditorKind::Enum;
            spec.enumValues = members;
            spec.formatHint = isSet
                                  ? trText(QStringLiteral("多选集合，值以英文逗号分隔"))
                                  : trText(QStringLiteral("从预设枚举值中选择"));
            return spec;
        }
    }

    if (isBooleanBaseType(trimmedLower, base)) {
        spec.kind = CellEditorKind::Boolean;
        spec.formatHint = QStringLiteral("true / false");
        return spec;
    }

    if (isDateTimeBaseType(trimmedLower, base)) {
        spec.kind = CellEditorKind::DateTime;
        spec.supportsNow = true;
        spec.formatHint = QStringLiteral("yyyy-MM-dd HH:mm:ss");
        return spec;
    }

    if (isTimeBaseType(trimmedLower, base)) {
        spec.kind = CellEditorKind::Time;
        spec.supportsNow = true;
        spec.formatHint = QStringLiteral("HH:mm:ss");
        return spec;
    }

    if (isDateBaseType(base)) {
        spec.kind = CellEditorKind::Date;
        spec.supportsNow = true;
        spec.formatHint = QStringLiteral("yyyy-MM-dd");
        return spec;
    }

    if (isJsonBaseType(base)) {
        spec.kind = CellEditorKind::Json;
        spec.formatHint = trText(QStringLiteral("JSON 对象、数组或标量值"));
        return spec;
    }

    if (isUuidBaseType(base)) {
        spec.kind = CellEditorKind::Uuid;
        spec.supportsUuid = true;
        spec.formatHint = QStringLiteral("xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx");
        return spec;
    }

    if (isMultilineTextBaseType(trimmedLower, base)) {
        spec.kind = CellEditorKind::MultilineText;
        spec.formatHint = trText(QStringLiteral("支持多行编辑"));
        return spec;
    }

    if (isNumericBaseType(base)) {
        spec.kind = CellEditorKind::Numeric;
        spec.formatHint = trText(QStringLiteral("数值"));
        return spec;
    }

    spec.kind = CellEditorKind::PlainText;
    return spec;
}

QVariant generateCellQuickValue(CellQuickValueKind kind, DatabaseKind dialect) {
    Q_UNUSED(dialect);
    switch (kind) {
    case CellQuickValueKind::Null:
        return QVariant();
    case CellQuickValueKind::NowUtc:
        return QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    case CellQuickValueKind::NowLocal:
        return QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    case CellQuickValueKind::TodayDate:
        return QDate::currentDate().toString(QStringLiteral("yyyy-MM-dd"));
    case CellQuickValueKind::UuidV4:
        return QUuid::createUuid().toString(QUuid::WithoutBraces).toLower();
    case CellQuickValueKind::EmptyString:
        return QStringLiteral("");
    }
    return QVariant();
}

QString formatEditedDateTimeValue(const QDateTime &dt, CellEditorKind kind) {
    if (!dt.isValid())
        return {};
    switch (kind) {
    case CellEditorKind::Date:
        return dt.date().toString(QStringLiteral("yyyy-MM-dd"));
    case CellEditorKind::Time:
        return dt.time().toString(QStringLiteral("HH:mm:ss"));
    case CellEditorKind::DateTime:
    default:
        return dt.toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    }
}

bool parseCellDateTimeValue(const QVariant &value, CellEditorKind kind, QDateTime *out) {
    if (!out)
        return false;
    if (value.isNull() || !value.isValid())
        return false;

    if (value.userType() == QMetaType::QDateTime) {
        const QDateTime dt = value.toDateTime();
        if (dt.isValid()) {
            *out = dt;
            return true;
        }
    }
    if (value.userType() == QMetaType::QDate) {
        const QDate d = value.toDate();
        if (d.isValid()) {
            *out = QDateTime(d, QTime(0, 0, 0));
            return true;
        }
    }
    if (value.userType() == QMetaType::QTime) {
        const QTime t = value.toTime();
        if (t.isValid()) {
            *out = QDateTime(QDate::currentDate(), t);
            return true;
        }
    }

    const QString text = value.toString().trimmed();
    if (text.isEmpty())
        return false;

    if (kind == CellEditorKind::Date) {
        QDate d = QDate::fromString(text, QStringLiteral("yyyy-MM-dd"));
        if (!d.isValid())
            d = QDate::fromString(text, Qt::ISODate);
        if (!d.isValid() && int(text.size()) >= 10)
            d = QDate::fromString(text.mid(0, 10), QStringLiteral("yyyy-MM-dd"));
        if (d.isValid()) {
            *out = QDateTime(d, QTime(0, 0, 0));
            return true;
        }
        return false;
    }

    if (kind == CellEditorKind::Time) {
        QTime t = QTime::fromString(text, QStringLiteral("HH:mm:ss"));
        if (!t.isValid())
            t = QTime::fromString(text, QStringLiteral("HH:mm:ss.zzz"));
        if (!t.isValid())
            t = QTime::fromString(text, QStringLiteral("HH:mm"));
        if (!t.isValid())
            t = QTime::fromString(text, Qt::ISODate);
        if (t.isValid()) {
            *out = QDateTime(QDate::currentDate(), t);
            return true;
        }
        return false;
    }

    QDateTime dt = QDateTime::fromString(text, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    if (!dt.isValid())
        dt = QDateTime::fromString(text, QStringLiteral("yyyy-MM-dd HH:mm:ss.zzz"));
    if (!dt.isValid())
        dt = QDateTime::fromString(text, Qt::ISODate);
    if (!dt.isValid())
        dt = QDateTime::fromString(text, Qt::ISODateWithMs);
    if (!dt.isValid() && int(text.size()) >= 19)
        dt = QDateTime::fromString(text.mid(0, 19), QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    if (dt.isValid()) {
        *out = dt;
        return true;
    }
    return false;
}

std::optional<bool> parseCellBooleanValue(const QVariant &value) {
    if (value.isNull() || !value.isValid())
        return std::nullopt;
    const int typeId = value.userType();
    if (typeId == QMetaType::Bool)
        return value.toBool();
    if (typeId == QMetaType::Int || typeId == QMetaType::UInt ||
        typeId == QMetaType::LongLong || typeId == QMetaType::ULongLong ||
        typeId == QMetaType::Short || typeId == QMetaType::UShort) {
        const qlonglong n = value.toLongLong();
        if (n == 0)
            return false;
        if (n == 1)
            return true;
        return std::nullopt;
    }
    const QString s = value.toString().trimmed().toLower();
    if (s == QLatin1String("true") || s == QLatin1String("1") ||
        s == QLatin1String("t") || s == QLatin1String("yes") ||
        s == QLatin1String("y") || s == QLatin1String("on")) {
        return true;
    }
    if (s == QLatin1String("false") || s == QLatin1String("0") ||
        s == QLatin1String("f") || s == QLatin1String("no") ||
        s == QLatin1String("n") || s == QLatin1String("off")) {
        return false;
    }
    return std::nullopt;
}

QString formatCellBooleanValue(bool value, DatabaseKind dialect) {
    if (usesOracleSql(dialect) || dialect == DatabaseKind::SQLServer ||
        dialect == DatabaseKind::SQLite || isMySqlFamily(dialect)) {
        return value ? QStringLiteral("1") : QStringLiteral("0");
    }
    return value ? QStringLiteral("true") : QStringLiteral("false");
}

bool validateAndFormatJsonCell(const QString &raw,
                               QString *prettyOut,
                               QString *errorOut) {
    const QString trimmed = raw.trimmed();
    if (trimmed.isEmpty()) {
        if (errorOut)
            *errorOut = trText(QStringLiteral("JSON 内容不能为空"));
        return false;
    }

    QJsonParseError parseError{};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &parseError);
    if (parseError.error == QJsonParseError::NoError && (doc.isObject() || doc.isArray())) {
        if (prettyOut) {
            QString formatted = QString::fromUtf8(doc.toJson(QJsonDocument::Indented));
            while (formatted.endsWith(QLatin1Char('\n')) || formatted.endsWith(QLatin1Char('\r')))
                formatted.chop(1);
            *prettyOut = formatted;
        }
        if (errorOut)
            errorOut->clear();
        return true;
    }

    if (isValidJsonScalarFallback(trimmed, prettyOut)) {
        if (errorOut)
            errorOut->clear();
        return true;
    }

    if (errorOut) {
        *errorOut = trText(QStringLiteral("JSON 语法错误（位置 %1）：%2"))
                        .arg(parseError.offset)
                        .arg(parseError.errorString());
    }
    return false;
}

} // namespace quesail
