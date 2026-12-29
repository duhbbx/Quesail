// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_spec.hpp"
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

/**
 * Unified pagination clause strategy shared by compiler/printer and
 * optimizer/ir_rel_to_sql.
 */
enum class PaginationStyle : std::uint8_t {
  LimitOffset, // LIMIT n [OFFSET m]
  FetchFirst,  // [OFFSET m ROWS] FETCH FIRST n ROWS ONLY
  TopN,        // TOP (n) when offset is absent/0; OFFSET m ROWS [FETCH NEXT n ROWS ONLY] otherwise
  OffsetFetch, // [OFFSET m ROWS] [FETCH NEXT n ROWS ONLY]
};

/**
 * Canonical dialect-independent SQL type kinds for cross-dialect CAST emission.
 */
enum class CanonicalRenderType : std::uint8_t {
  Int64,
  Float64,
  Decimal,
  String,
  Boolean,
  Date,
  Timestamp,
  Binary,
  Json,
};

/**
 * Pure, zero-Qt single-source rendering primitive authority for both
 * compiler/printer* and optimizer/ir_rel_to_sql*.
 *
 * Belongs to quesail_sql_syntax (C++17, zero Qt, no quesail_sql_sema dependency).
 */
struct DialectRenderSpec {
  IdentifierQuoteStyle quoteStyle = IdentifierQuoteStyle::DoubleQuote;
  PaginationStyle pagination = PaginationStyle::LimitOffset;
  bool concatUsesFunction = false;
  std::string_view concatOperator = "||";
  std::string_view boolLiteralTrue = "TRUE";
  std::string_view boolLiteralFalse = "FALSE";
  bool supportsNullsFirstLast = true;
  std::string_view currentTimestampExpr = "CURRENT_TIMESTAMP";
  std::string_view coalesceFunction = "COALESCE";

  // Optional offset-only LIMIT token (e.g. "18446744073709551615" for MySQL, "-1" for SQLite).
  std::string_view offsetOnlyLimitToken{};

  // Canonical CAST target type names.
  std::string_view castTypeInt64 = "BIGINT";
  std::string_view castTypeFloat64 = "DOUBLE PRECISION";
  std::string_view castTypeDecimal = "DECIMAL";
  std::string_view castTypeString = "VARCHAR";
  std::string_view castTypeBoolean = "BOOLEAN";
  std::string_view castTypeDate = "DATE";
  std::string_view castTypeTimestamp = "TIMESTAMP";
  std::string_view castTypeBinary = "VARBINARY";
  std::string_view castTypeJson = "JSON";

  std::string quoteIdent(std::string_view ident) const;
  std::string quoteQualified(const std::vector<std::string_view> &parts) const;
  std::string renderPagination(std::optional<std::int64_t> limit,
                               std::optional<std::int64_t> offset) const;
  std::string renderBooleanLiteral(bool value) const;
  std::string renderStringConcat(const std::vector<std::string> &parts) const;
  std::string renderCast(std::string_view expr, CanonicalRenderType type) const;
  std::string renderNullsOrder(bool nullsFirst) const;
  std::string renderCoalesce(std::string_view lhs, std::string_view rhs) const;
  std::string_view canonicalTypeName(CanonicalRenderType type) const noexcept;
};

/**
 * Returns the static rendering primitive spec for any Dialect (including
 * explicit coverage for all 52 Dialect enumerators).
 */
const DialectRenderSpec &dialectRenderSpec(Dialect dialect) noexcept;

/**
 * Returns the static rendering primitive spec for a DialectProfile, honoring
 * well-known extension overrides (e.g. Dameng, DuckDB, ClickHouse).
 */
const DialectRenderSpec &dialectRenderSpec(DialectProfile profile) noexcept;

} // namespace quesail::sql::compiler
