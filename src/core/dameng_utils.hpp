#pragma once

#include <QString>

namespace quesail {

inline bool isDamengReadOnlyDdlError(const QString &message) {
    return message.contains(QStringLiteral("-6506")) ||
           message.contains(QStringLiteral("只读事务")) || // i18n-allow: 匹配达梦服务端原始中文报错
           message.contains(QStringLiteral("read-only"), Qt::CaseInsensitive) ||
           message.contains(QStringLiteral("read only"), Qt::CaseInsensitive);
}

} // namespace quesail
