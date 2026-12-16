#pragma once

#include "quesail/sql/compiler/dialect.hpp"
#include <string>
#include <string_view>

namespace quesail::sql::optimizer {

enum class PlanPaginationStyle {
  LimitOffset,      // LIMIT n [OFFSET m] (PostgreSQL)
  LimitMaxOffset,   // LIMIT n [OFFSET m] / LIMIT 18446744073709551615 OFFSET m (MySQL / MariaDB)
  LimitNegOneOffset,// LIMIT n [OFFSET m] / LIMIT -1 OFFSET m (SQLite)
  OffsetFetch,      // [OFFSET m ROWS] [FETCH NEXT n ROWS ONLY] (Oracle)
  TopOrOffsetFetch  // SELECT TOP (n) ... / ORDER BY ... OFFSET m ROWS FETCH NEXT n ROWS ONLY (SQL Server)
};

enum class IdentifierQuoteStyle {
  DoubleQuote, // "..."
  Backtick,    // `...`
  Bracket      // [...]
};

struct OptimizerDialectPolicy {
  compiler::DialectProfile profile{};
  bool supportsPlanSql = false;
  IdentifierQuoteStyle quoteStyle = IdentifierQuoteStyle::DoubleQuote;
  PlanPaginationStyle pagination = PlanPaginationStyle::LimitOffset;
  bool supportsNullsOrdering = true;
  bool supportsCteMaterializedHint = false;
  bool supportsRecursiveKeyword = true;
  bool supportsAsOnDerivedTable = true;
  bool requiresDualForTablelessSelect = false;
  bool supportsBooleanLiterals = true;
  bool supportsNativeValues = true;

  std::string quoteIdentifier(std::string_view text) const;
};

OptimizerDialectPolicy optimizerDialectPolicy(compiler::DialectProfile profile);
bool supportsPlanSqlGeneration(compiler::DialectProfile profile);

} // namespace quesail::sql::optimizer
