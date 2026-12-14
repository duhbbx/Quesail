#pragma once

#include "quesail/sql.hpp"
#include <QString>
#include <QVector>

namespace quesail {

/// Lexical fold region categories for SQL scripts.
enum class SqlFoldKind {
    Statement,
    Cte,
    Subquery,
    Block,
    Comment
};

/// 0-based multi-line fold region detected by lexical scanning (not a full SQL parser).
struct SqlFoldRegion {
    int startLine = 0;
    int endLine = 0;
    SqlFoldKind kind = SqlFoldKind::Statement;
    QString label;
};

// Ranges are UTF-8 byte offsets into the same SQL used for lexing.
struct SqlBlockPair {
    sql::Token opening, closing;
};
std::vector<SqlBlockPair> sqlBlockPairs(std::string_view source, sql::Dialect dialect,
                                        const std::vector<sql::Token> &tokens);

/// Finds multi-line lexical fold regions (`endLine > startLine`), sorted by `(startLine, -endLine)`
/// with identical `(startLine, endLine)` pairs deduplicated.
QVector<SqlFoldRegion> findSqlFoldRegions(const QString &sql, sql::Dialect dialect = sql::Dialect::PostgreSQL);

} // namespace quesail
