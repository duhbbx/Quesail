// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/server_output_helpers.hpp"
#include "client_codec.hpp"
#include <QElapsedTimer>
#include <QString>
#include <QThread>
#include <memory>

#ifdef QUESAIL_HAS_POSTGRES
#include <libpq-fe.h>
#endif

#ifdef QUESAIL_HAS_MYSQL
#include <mysql.h>
#endif

namespace quesail::detail {

#ifdef QUESAIL_HAS_POSTGRES
inline QString postgresNoticeFromResult(const PGresult* res, const ClientCodec& codec) {
    if (!res)
        return {};
    auto field = [&](int code) -> QString {
        const char* raw = PQresultErrorField(res, code);
        return (raw && *raw) ? codec.decode(raw) : QString{};
    };
    QString severity = field(PG_DIAG_SEVERITY_NONLOCALIZED);
    if (severity.isEmpty())
        severity = field(PG_DIAG_SEVERITY);
    const QString primary = field(PG_DIAG_MESSAGE_PRIMARY);
    const QString detail = field(PG_DIAG_MESSAGE_DETAIL);
    const QString hint = field(PG_DIAG_MESSAGE_HINT);
    const QString formatted = formatPostgresNotice(severity, primary, detail, hint);
    if (!formatted.isEmpty())
        return formatted;
    const char* fallback = PQresultErrorMessage(res);
    return (fallback && *fallback) ? codec.decode(fallback) : QString{};
}
#endif

#ifdef QUESAIL_HAS_MYSQL
inline QString mysqlResultType(const MYSQL_FIELD& field) {
    QString type;
    bool integer = false;
    switch (field.type) {
    case MYSQL_TYPE_TINY: type = QStringLiteral("TINYINT"); integer = true; break;
    case MYSQL_TYPE_SHORT: type = QStringLiteral("SMALLINT"); integer = true; break;
    case MYSQL_TYPE_LONG: type = QStringLiteral("INT"); integer = true; break;
    case MYSQL_TYPE_INT24: type = QStringLiteral("MEDIUMINT"); integer = true; break;
    case MYSQL_TYPE_LONGLONG: type = QStringLiteral("BIGINT"); integer = true; break;
    case MYSQL_TYPE_DECIMAL: case MYSQL_TYPE_NEWDECIMAL: type = QStringLiteral("DECIMAL"); break;
    case MYSQL_TYPE_FLOAT: type = QStringLiteral("FLOAT"); break;
    case MYSQL_TYPE_DOUBLE: type = QStringLiteral("DOUBLE"); break;
    case MYSQL_TYPE_NULL: type = QStringLiteral("NULL"); break;
    case MYSQL_TYPE_TIMESTAMP: case MYSQL_TYPE_TIMESTAMP2: type = QStringLiteral("TIMESTAMP"); break;
    case MYSQL_TYPE_DATE: case MYSQL_TYPE_NEWDATE: type = QStringLiteral("DATE"); break;
    case MYSQL_TYPE_TIME: case MYSQL_TYPE_TIME2: type = QStringLiteral("TIME"); break;
    case MYSQL_TYPE_DATETIME: case MYSQL_TYPE_DATETIME2: type = QStringLiteral("DATETIME"); break;
    case MYSQL_TYPE_YEAR: type = QStringLiteral("YEAR"); break;
    case MYSQL_TYPE_VARCHAR: case MYSQL_TYPE_VAR_STRING: type = field.charsetnr == 63 ? QStringLiteral("VARBINARY") : QStringLiteral("VARCHAR"); break;
    case MYSQL_TYPE_STRING: type = (field.flags & ENUM_FLAG) ? QStringLiteral("ENUM") : (field.flags & SET_FLAG) ? QStringLiteral("SET") : field.charsetnr == 63 ? QStringLiteral("BINARY") : QStringLiteral("CHAR"); break;
    case MYSQL_TYPE_BIT: type = QStringLiteral("BIT(%1)").arg(field.length); break;
    case MYSQL_TYPE_JSON: type = QStringLiteral("JSON"); break;
    case MYSQL_TYPE_ENUM: type = QStringLiteral("ENUM"); break;
    case MYSQL_TYPE_SET: type = QStringLiteral("SET"); break;
    case MYSQL_TYPE_TINY_BLOB: type = field.charsetnr == 63 ? QStringLiteral("TINYBLOB") : QStringLiteral("TINYTEXT"); break;
    case MYSQL_TYPE_MEDIUM_BLOB: type = field.charsetnr == 63 ? QStringLiteral("MEDIUMBLOB") : QStringLiteral("MEDIUMTEXT"); break;
    case MYSQL_TYPE_LONG_BLOB: type = field.charsetnr == 63 ? QStringLiteral("LONGBLOB") : QStringLiteral("LONGTEXT"); break;
    case MYSQL_TYPE_BLOB: type = field.charsetnr == 63 ? QStringLiteral("BLOB") : QStringLiteral("TEXT"); break;
    case MYSQL_TYPE_GEOMETRY: type = QStringLiteral("GEOMETRY"); break;
    default: type = QStringLiteral("TYPE %1").arg(int(field.type)); break;
    }
    if (integer && (field.flags & UNSIGNED_FLAG))
        type += QStringLiteral(" UNSIGNED");
    // MYSQL_FIELD.length is bytes, not character count: do not label UTF-8
    // VARCHAR lengths as if they were declared character limits.
    return type;
}

inline bool mysqlBinaryResult(const MYSQL_FIELD& field) {
    if (field.charsetnr != 63)
        return false;
    switch (field.type) {
    case MYSQL_TYPE_STRING:
    case MYSQL_TYPE_VAR_STRING:
    case MYSQL_TYPE_VARCHAR:
    case MYSQL_TYPE_BIT:
    case MYSQL_TYPE_TINY_BLOB:
    case MYSQL_TYPE_BLOB:
    case MYSQL_TYPE_MEDIUM_BLOB:
    case MYSQL_TYPE_LONG_BLOB:
    case MYSQL_TYPE_GEOMETRY:
        return true;
    default:
        return false;
    }
}

inline bool isShowWarningsQuery(const QString& query) {
    const QString normalized = query.trimmed().simplified().toUpper();
    return normalized.startsWith(QStringLiteral("SHOW WARNINGS")) ||
           normalized.startsWith(QStringLiteral("SHOW ERRORS"));
}

inline void collectMySqlServerOutput(MYSQL* db,
                                     const ClientCodec& codec,
                                     DatabaseKind kind,
                                     const QString& query,
                                     QueryResult& result,
                                     const Cancellation& cancel) {
    if (!db || result.cancelled || (cancel && cancel->load()) || kind == DatabaseKind::ManticoreSearch)
        return;
    ServerMessageBuffer buffer;
    if (const char* info = mysql_info(db); info && *info)
        buffer.append(codec.decode(info));
    const unsigned int warnCount = mysql_warning_count(db);
    if (warnCount > 0 && !isShowWarningsQuery(query)) {
        static constexpr const char* kShowWarningsSql = "SHOW WARNINGS LIMIT 200";
        if (mysql_real_query(db, kShowWarningsSql, 23) == 0) {
            std::unique_ptr<MYSQL_RES, decltype(&mysql_free_result)>
                res(mysql_store_result(db), mysql_free_result);
            if (res && mysql_num_fields(res.get()) >= 3) {
                unsigned int fetched = 0;
                MYSQL_ROW row = nullptr;
                while ((row = mysql_fetch_row(res.get())) != nullptr) {
                    const unsigned long* lengths = mysql_fetch_lengths(res.get());
                    auto cell = [&](int idx) -> QString {
                        if (!row[idx] || !lengths)
                            return {};
                        return codec.decode(row[idx], int(lengths[idx]));
                    };
                    buffer.append(formatMySqlWarning(cell(0), cell(1), cell(2)));
                    ++fetched;
                }
                if (warnCount > fetched)
                    buffer.truncated = true;
            }
            while (mysql_more_results(db)) {
                if (mysql_next_result(db) > 0)
                    break;
                if (MYSQL_RES* extra = mysql_store_result(db))
                    mysql_free_result(extra);
            }
        }
    }
    buffer.applyTo(result);
}
#endif

} // namespace quesail::detail
