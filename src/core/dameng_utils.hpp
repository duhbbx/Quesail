#pragma once

#include <QRegularExpression>
#include <QString>

namespace quesail {

inline bool isDamengReadOnlyDdlError(const QString &message) {
    return message.contains(QStringLiteral("-6506")) ||
           message.contains(QStringLiteral("只读事务")) || // i18n-allow: 匹配达梦服务端原始中文报错
           message.contains(QStringLiteral("read-only"), Qt::CaseInsensitive) ||
           message.contains(QStringLiteral("read only"), Qt::CaseInsensitive);
}

inline bool isDamengMetadataUnavailableError(const QString &message) {
    if (message.contains(QStringLiteral("-20008")) ||
        message.contains(QStringLiteral("未找到对象或不允许查询系统定义的内部索引"))) { // i18n-allow: 匹配达梦服务端原始中文报错
        return true;
    }
    return message.contains(QStringLiteral("DBMS_METADATA.GET_DDL"), Qt::CaseInsensitive) &&
           (message.contains(QStringLiteral("未找到对象")) || // i18n-allow: 匹配达梦服务端原始中文报错
            message.contains(QStringLiteral("not found"), Qt::CaseInsensitive));
}

inline bool isDamengDdlFallbackError(const QString &message) {
    return isDamengReadOnlyDdlError(message) || isDamengMetadataUnavailableError(message);
}

inline QString damengTypeDefinitionSql(const QString &schemaLiteral, const QString &nameLiteral) {
    return QStringLiteral(
               "SELECT text AS definition FROM SYS.ALL_SOURCE WHERE owner=%1 AND name=%2 "
               "AND type IN ('TYPE','TYPE BODY','CLASS','CLASS BODY') ORDER BY type, line")
        .arg(schemaLiteral, nameLiteral);
}

inline QString upgradeDamengLegacyTypeDefinitionSqlImpl(const QString &sql) {
    static const QRegularExpression kLegacyTypeDdlRe(
        QStringLiteral(R"(^\s*SELECT\s+(?:SYS\.)?DBMS_METADATA\.GET_DDL\s*\(\s*'TYPE'\s*,\s*('(?:[^']|'')*')\s*,\s*('(?:[^']|'')*')\s*\)\s*(?:AS\s+definition\s+)?FROM\s+(?:SYS\.)?(?:SYS)?DUAL\s*;?\s*$)"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = kLegacyTypeDdlRe.match(sql);
    if (!m.hasMatch())
        return sql;
    return damengTypeDefinitionSql(m.captured(2), m.captured(1));
}

} // namespace quesail
