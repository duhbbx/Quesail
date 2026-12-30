#pragma once
#include "quesail/types.hpp"
#include "quesail/sql.hpp"
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
namespace quesail::native {
[[noreturn]] inline void fail(const QString& s) { throw std::runtime_error(s.toUtf8().constData()); }
inline bool isSqlServerCompoundBatch(std::string_view source, sql::Dialect dialect) {
    if (dialect != sql::Dialect::SQLServer) return false;
    const auto spans = sql::splitStatements(source, dialect);
    return spans.size() == 1 && spans.front().compound &&
           spans.front().begin == 0 && spans.front().end == source.size();
}
inline void validate(const QString& sql, sql::Dialect dialect,bool definitionMode=false) {
    auto bytes = sql.toUtf8(); std::string error;
    if (bytes.contains('\0')) fail("SQL 包含空字符");
    if(definitionMode && sql::isCompoundDefinition(bytes.toStdString(),dialect))return;
    const auto source = std::string_view(bytes.constData(), std::size_t(bytes.size()));
    if (definitionMode && isSqlServerCompoundBatch(source, dialect)) return;
    if (!sql::isSingleStatement(bytes.toStdString(), dialect, error)) fail(QString::fromStdString(error));
}
struct Collector {
    QueryResult result; QueryLimits limits;
    explicit Collector(QueryLimits l): limits(l) {
        if (!l.isValid())
            fail(QStringLiteral("%1 (%2)").arg(QStringLiteral("结果缓存限制无效"), l.validationDetail()));
    }
    bool add(QVector<QVariant> row) {
        qint64 bytes = 64 + row.size()*48;
        for (const auto& v : row) bytes += v.userType() == QMetaType::QByteArray ? v.toByteArray().size() : v.toString().size()*2;
        if (result.rows.size() >= limits.maxRows || result.cachedBytes + bytes > limits.maxBytes) { result.truncated = true; return false; }
        result.cachedBytes += bytes; result.rows.push_back(std::move(row)); return true;
    }
};
}
