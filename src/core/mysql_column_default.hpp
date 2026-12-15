#pragma once
#include "mysql_metadata.hpp"

namespace quesail::design {
// MySQL exposes string literals without SQL quotes. Decode using the column
// type and EXTRA, never by treating a function-looking string as SQL.
inline QString mysqlColumnDefault(const QString &raw, const QString &type, const QString &extra,
                                  QString &protectedReason) {
    static const auto ci = QRegularExpression::CaseInsensitiveOption;
    static const QRegularExpression temporalType(R"(^(?:timestamp|datetime|date|time)\b)", ci);
    static const QRegularExpression clock(R"(^(?:CURRENT_TIMESTAMP|CURRENT_DATE|CURRENT_TIME)(?:\([0-9]*\))?$)", ci);
    static const QRegularExpression numericType(
        R"(^(?:tinyint|smallint|mediumint|int|integer|bigint|decimal|numeric|float|double|real|bit|boolean|bool)\b)", ci);
    static const QRegularExpression number(R"(^(?:-?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?|[bB]'[01]+')$)");
    if (temporalType.match(type).hasMatch() && clock.match(raw).hasMatch())
        return raw;
    if (extra.contains("DEFAULT_GENERATED", Qt::CaseInsensitive))
        return "(" + mysqlMetadataExpression(raw, protectedReason) + ")";
    if (numericType.match(type).hasMatch()) {
        if (!number.match(raw).hasMatch())
            protectedReason = "复杂数值默认值请使用 SQL 修改";
        return raw;
    }
    return raw.isEmpty() ? QString("''") : "0x" + QString::fromLatin1(raw.toUtf8().toHex());
}
} // namespace quesail::design
