#pragma once

#include "quesail/sql.hpp"
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

struct InsertColumnValueMatch {
    bool valid = false;
    int columnIndex = -1;
    int columnCount = 0;
    QString columnName;
    int colStart = 0;
    int colLength = 0;
    int valStart = 0;
    int valLength = 0;
};

struct ObjectIdentifierAtCursor {
    bool valid = false;
    QString schema;
    QString object;
    int start = 0;
    int length = 0;
};

struct ColumnCompletionTarget {
    bool active = false;
    QStringList tables;
};

struct RoutineOutlineMember {
    QString kind; // "FUNCTION" or "PROCEDURE"
    QString name;
    int line = 1;
    int offset = 0; // UTF-16 offset in sql
};

InsertColumnValueMatch findInsertColumnValuePair(const QString &sql, int cursorOffset, sql::Dialect dialect);
ObjectIdentifierAtCursor findObjectIdentifierAtCursor(const QString &sql, int cursorOffset, sql::Dialect dialect);
ColumnCompletionTarget findSelectOrSetCompletionTargets(const QString &sql, int cursorOffset, sql::Dialect dialect);
QVector<RoutineOutlineMember> extractRoutineOutlineMembers(const QString &sql, sql::Dialect dialect);

/// Formats comma/newline/tab/semicolon-separated values into a SQL IN list `(...)`.
QString formatDelimitedTextAsInList(const QString &input, bool quoteAllStrings = true);

struct SqlAliasRenameResult {
    bool valid = false;
    QString oldAlias;
    QString rewrittenSql;
    int replacements = 0;
};

/// Extracts a concise display title from leading SQL comments (`--`, `#`, `/* ... */`).
QString extractLeadingSqlCommentTitle(const QString &sql);

/// Safely renames the table/subquery alias at cursorOffset and its `alias.col` qualifiers in the current statement.
SqlAliasRenameResult renameSqlAliasInStatement(const QString &sql, int cursorOffset,
                                               const QString &newAlias, sql::Dialect dialect);

} // namespace quesail
