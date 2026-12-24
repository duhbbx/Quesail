// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/database_types.hpp"
#include "quesail/table_design.hpp"

#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>

namespace quesail {

/**
 * Supported CRUD and analytics SQL template kinds generated from a TableDefinition.
 */
enum class TableCrudTemplateKind {
    SelectExplicit,
    InsertNamed,
    UpdateByPk,
    DeleteByPk,
    UpsertMerge,
    SelectCountGroupBy
};

/**
 * Returns the localized display label for a table CRUD template kind.
 */
QString tableCrudTemplateLabel(TableCrudTemplateKind kind);

/**
 * Builds dialect-aware SQL for the requested CRUD/UPSERT template from `def`.
 *
 * Uses dialect-appropriate identifier quoting, schema qualification, primary key
 * extraction from `def.columns` / `def.objects`, and native UPSERT / MERGE syntax
 * where supported. Emits a clear SQL warning comment when no primary key is detected.
 */
QString buildTableCrudTemplateSql(const TableDefinition &def,
                                  DatabaseKind kind,
                                  TableCrudTemplateKind templateKind);

/**
 * Character span of an identifier occurrence in SQL text.
 */
struct SqlWordOccurrence {
    int start = 0;
    int length = 0;
};

/**
 * Extracts the SQL identifier word at or immediately before `cursorPos`.
 * When `wordStartOut` is non-null, writes the starting UTF-16 offset of the word.
 */
QString extractWordAtSqlCursor(const QString &text,
                               int cursorPos,
                               int *wordStartOut = nullptr);

/**
 * Finds all whole-word occurrences of `targetWord` in `text` outside single-quoted
 * string literals (`'...'` with `''` / `\'` escapes), `--` line comments, and
 * block comments.
 */
QVector<SqlWordOccurrence> findAllWordOccurrencesInSql(const QString &text,
                                                       const QString &targetWord,
                                                       bool caseSensitive = false);

/**
 * Extracts unique parameter names referenced as `:param` (skipping PostgreSQL `::`
 * casts, strings, and comments) or `{{param}}` (skipping `{{snippet:...}}` and
 * `{{query:...}}` references) in order of first appearance.
 */
QStringList extractFavoriteQueryParams(const QString &sql);

/**
 * Replaces `:param` and `{{param}}` placeholders (and delegates `${param}` handling
 * to `replaceSnippetPlaceholdersSafely`) using `values`, skipping single-quoted
 * string literals, comments, and PostgreSQL `::` type casts.
 */
QString applyFavoriteQueryParams(const QString &sql,
                                 const QHash<QString, QString> &values);

} // namespace quesail
