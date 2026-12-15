#pragma once

#include "quesail/database.hpp"
#include <stdexcept>

namespace quesail::design {
// Retry only our read-only catalog statements. The nested batch scopes SET
// to sp_executesql, including when the metadata read itself fails.
template<class Read>
QueryResult readSqlServerCatalog(const QString &sql, const Cancellation &cancel, Read read) {
    try {
        return read(sql);
    } catch (const std::runtime_error &e) {
        const auto message = QString::fromUtf8(e.what());
        if ((cancel && cancel->load()) || !sql.startsWith("SELECT ") ||
            !message.contains("ARITHABORT",Qt::CaseInsensitive) ||
            (!message.contains("1934") && !message.contains("SET ",Qt::CaseInsensitive)))
            throw;
    }
    auto escaped = sql;
    escaped.replace("'", "''");
    return read("EXEC sys.sp_executesql N'SET ARITHABORT ON; " + escaped + "'");
}
} // namespace quesail::design
