// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "editor_completion.hpp"
#include "quesail/sql/compiler/completion.hpp"
#include "quesail/sql/compiler/signature_help.hpp"
#include <QByteArray>
#include <QHash>
#include <QString>
#include <QStringList>
#include <QVector>
#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace quesail::editor_bridge {

namespace sc = quesail::sql::compiler;

// Request parameters used to construct compiler/LSP completion options.
struct CompletionRequestParams {
  quesail::DatabaseKind kind = quesail::DatabaseKind::Unknown;
  sc::DialectProfile profile{};
  bool calciteExtensions = false;
  bool qualifyColumnsWithAlias = false;
  sc::AutoTableAliasMode autoTableAlias = sc::AutoTableAliasMode::Off;
  sc::TableAliasStyle tableAliasStyle = sc::TableAliasStyle::Initials;
  bool tableAliasUseAs = false;
  bool tableAliasUppercase = false;
  bool suggestSequenceNames = true;
  bool explicitRequest = false;
  sc::KeywordCase keywordCase = sc::KeywordCase::Upper;
  quesail::sql::compiler::ServerVersionOptions versions;
  SqlCompletionController::Activation activation = SqlCompletionController::Activation::Automatic;
  std::shared_ptr<std::atomic_bool> cancel;
  int deadlineMs = 200;
};

using Utf16OffsetFn = std::function<int(std::size_t byteOffset)>;

// Builds bounded CompletionOptions aligned with quesail_sql_ide / quesail_sql_lsp.
sc::CompletionOptions buildCompilerCompletionOptions(const CompletionRequestParams &params);

// Normalizes surrounding quotes / identifier casing for insertion text.
QString normalizeInsertTextQuote(const QString &insertText,
                                 quesail::DatabaseKind kind,
                                 bool preserveQuoted);

// Computes a deterministic prefix / fuzzy match score for ranking desktop items.
// Higher score ranks first; negative indicates no match when filter is non-empty.
int scorePrefixOrFuzzyMatch(const QString &label, const QString &prefix);

// Merges extra items into base with case-insensitive (label, kind) deduplication.
void mergeAndDeduplicateItems(QVector<EditorCompletionItem> &base,
                              const QVector<EditorCompletionItem> &extra,
                              int maxItems);

// Sorts items by prefix/fuzzy match quality against prefix while preserving
// relative order for equal scores.
void rankCompletionItems(QVector<EditorCompletionItem> &items, const QString &prefix);

// Maps a single compiler/LSP CompletionItem into a desktop EditorCompletionItem.
bool mapCompilerCompletionItem(const sc::CompletionItem &item,
                               std::size_t sourceByteSize,
                               std::size_t byteCursor,
                               bool projectionStar,
                               const Utf16OffsetFn &toUtf16Offset,
                               EditorCompletionItem &out);

// Maps all eligible compiler/LSP CompletionItems into result.items.
void mapCompilerCompletionResult(const sc::CompletionResult &completed,
                                 std::size_t sourceByteSize,
                                 std::size_t byteCursor,
                                 bool projectionStar,
                                 const Utf16OffsetFn &toUtf16Offset,
                                 EditorCompletionResult &result);

// Maps compiler/LSP SignatureHelpResult to EditorSignatureHelp.
EditorSignatureHelp mapSignatureHelpResult(const sc::SignatureHelpResult &raw,
                                           const QByteArray &sourceBytes);

// Formats the status bar string for a completed SQL completion pass.
QString completionStatusText(const sc::CompletionResult &completed,
                             bool hasMetadata,
                             const quesail::MetadataSnapshotPtr &metadata);

// Offers linked projection-alias snippet choices beside top Oracle table matches.
void addProjectionAliasChoices(const sc::CompletionResult &completed,
                               const QByteArray &bytes,
                               const QString &text,
                               int cursor,
                               int limit,
                               EditorCompletionResult &result);

// Merges federated catalog/schema/table items from metadata snapshots with dedup.
void appendFederatedCatalogItems(quesail::DatabaseKind kind,
                                 const QString &text,
                                 int cursor,
                                 const quesail::MetadataSnapshotPtr &metadata,
                                 const QVector<quesail::MetadataSnapshotPtr> &related,
                                 const sc::CompletionOptions &options,
                                 const QStringList &qualifiers,
                                 int begin,
                                 int end,
                                 EditorCompletionResult &result);

// Dialect-specific keyword additions merged when not inside a qualified member access.
QStringList dialectKeywordAdditions(quesail::DatabaseKind kind);

// Merges dialect keywords into result.items with prefix filtering and dedup.
void mergeKeywordAdditions(quesail::DatabaseKind kind,
                           const QString &text,
                           int begin,
                           int end,
                           int cursor,
                           int maxItems,
                           EditorCompletionResult &result);

// Applies an exact statement abbreviation expansion when authorized by the compiler.
void applyStatementAbbreviation(quesail::DatabaseKind kind,
                                const quesail::sql::compiler::ServerVersionOptions &versions,
                                const QString &text,
                                int cursor,
                                int begin,
                                const QHash<QString, QString> &abbreviations,
                                int maxItems,
                                EditorCompletionResult &result);

// Detects whether cursorOffset sits inside a CTE column list header.
bool isInsideCteColumnList(const QString &sql, int cursorOffset);

// Strips table qualifiers from column insert text inside CTE column lists.
QString normalizeCteColumnInsertText(const QString &sql,
                                     int cursorOffset,
                                     const QString &insertText,
                                     const QString &itemKind);

// Queries the shared background LSP session when the document is synchronized.
// Returns std::nullopt when absent, cancelled, or empty without a parsed scope
// so callers can gracefully fall back to the direct compiler completion path.
std::optional<sc::CompletionResult> tryCompleteViaLspSession(
    const std::string &uri,
    std::size_t byteOffset,
    const sc::CompletionOptions &options);

// Redis command/key completion helper used by desktop editor completion.
void fillRedisCompletions(const QString &text,
                          int cursor,
                          int recentInputLength,
                          const QVector<QByteArray> &redisKeys,
                          EditorCompletionResult &result);

} // namespace quesail::editor_bridge
