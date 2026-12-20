// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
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
    Comment,
    NamedRegion,
    Join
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

// Half-open UTF-8 ranges shared by the background outline and immediate fold actions.
struct SqlFoldSpan {
    std::size_t begin, end;
    QString label;
    int depth = 0;
};
std::vector<SqlFoldSpan> sqlNamedFolds(std::string_view source, const std::vector<sql::Token> &tokens);
std::vector<SqlFoldSpan> sqlJoinFolds(std::string_view source, const std::vector<sql::Token> &tokens);

/// Finds multi-line lexical fold regions (`endLine > startLine`), sorted by `(startLine, -endLine)`
/// with identical `(startLine, endLine)` pairs deduplicated.
QVector<SqlFoldRegion> findSqlFoldRegions(const QString &sql, sql::Dialect dialect = sql::Dialect::PostgreSQL);

// Whole-line editor folds leave trailing SQL outside the fold visible.
// Unlike the structural API above, these may omit the closing line.
int sqlFoldDisplayEnd(std::string_view source, const std::vector<std::size_t> &lineStarts,
                      std::size_t end);
QVector<SqlFoldRegion> sqlEditorFoldRegions(const QString &sql, sql::Dialect dialect);

} // namespace quesail
