// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/sql.hpp"
#include <QString>
#include <QStringList>
#include <QVector>
#include <optional>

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
    bool schemaQuoted = false;
    bool objectQuoted = false;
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

struct QualifiedPathPrefix {
    QStringList qualifiers;
    QString partial;
    int replacementStart = 0; // UTF-16 offset where `partial` starts
    bool afterTableKeyword = false;
};

/// Extracts dot-qualified catalog/schema/table prefixes before cursorOffset (used for federated SQL completion).
std::optional<QualifiedPathPrefix> extractQualifiedCompletionPrefix(
    const QString &sql, int utf16CursorOffset, sql::Dialect dialect);

/// Returns true if an Oracle SQL statement contains hierarchical query clauses (CONNECT BY / START WITH).
bool sqlContainsOracleHierarchicalClause(const QString &sql);

/// Returns true when Oracle ROWNUM pagination wrapping should be bypassed in favor of native cursor limits.
bool shouldBypassOracleRownumWrapper(DatabaseKind kind, const QString &sql);

struct SnippetTabStop {
    int index = 0;
    int start = 0;  // UTF-16 offset in expanded text
    int length = 0; // UTF-16 length of placeholder default text
};

struct SnippetExpansion {
    QString text;
    QVector<SnippetTabStop> tabStops; // Ordered: >0 ascending, 0 last
};

/// Expands $N and braced stops (with optional inner $ and default text).
/// Only for editor insertion. Stored query references keep their original SQL.
SnippetExpansion expandSnippetPlaceholders(const QString &rawSnippet);

struct DuplicateLineEdit {
    QString newText;
    int newCursorPos = 0;
};

DuplicateLineEdit duplicateEditorLineAtCursor(const QString &text,
                                              int cursorPos,
                                              bool placeCursorOnCopy = true);

QString sanitizeClipboardTextForSqlEditorPaste(const QString &rawClipboardText);

int findPreviousSqlStatementOffset(const QString &sql, int cursorOffset);
QString suggestFirstLetterTableAlias(const QString &tableName,
                                    const QStringList &usedAliases = {});
bool sqlTableReferenceAlreadyHasAlias(const QString &tableReferenceClause);
QString wrapPastedTextToColumnWidth(const QString &rawText, int maxLineWidth = 80);
bool isClickHouseWithFillReadQuery(const QString &sql);
QString toggleSqlLineComments(const QString &selectedSql,
                              bool insertSpaceAfterDashes = true);
QString duplicateEditorSelectionOrLine(const QString &text,
                                     int selectionStart,
                                     int selectionEnd,
                                     int *outNewStart = nullptr,
                                     int *outNewEnd = nullptr);
QString trimTrailingSpacesPerLine(const QString &sql);
QString sanitizePlainTextForClipboardCopy(const QString &text);
enum class AdvancedPasteMode { QuotedCsv, SqlInClause, MultiRowValues };
QString transformTextForAdvancedPaste(const QString &clipboardText, AdvancedPasteMode mode);
QString computeRoutineEditorNextLineIndent(const QString &previousLine, int indentWidth = 4);
QString extractSelectedSqlStatementsInclusive(const QString &fullText,
                                              int selectionStart,
                                              int selectionEnd);
QString normalizeMultilineEditorPaste(const QString &clipboardText);
QString selectSqlWordIncludingTempPrefix(const QString &text,
                                          int cursorOffset,
                                          int *outStart = nullptr,
                                          int *outEnd = nullptr);
bool validateExternalEditorCommand(const QString &editorCommandPath, QString *errorOut = nullptr);
QStringList buildSqlOpenDialogFilters(bool includeExtensionlessAllFiles = true);

} // namespace quesail
