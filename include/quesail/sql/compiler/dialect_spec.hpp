#pragma once

#include "quesail/sql/compiler/dialect.hpp"
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

enum class PlanPaginationStyle {
  LimitOffset,       // LIMIT n [OFFSET m] (PostgreSQL)
  LimitMaxOffset,    // LIMIT n [OFFSET m] / LIMIT 18446744073709551615 OFFSET m (MySQL / MariaDB)
  LimitNegOneOffset, // LIMIT n [OFFSET m] / LIMIT -1 OFFSET m (SQLite)
  OffsetFetch,       // [OFFSET m ROWS] [FETCH NEXT n ROWS ONLY] (Oracle / Dameng)
  TopOrOffsetFetch   // SELECT TOP (n) ... / ORDER BY ... OFFSET m ROWS FETCH NEXT n ROWS ONLY (SQL Server)
};

enum class IdentifierQuoteStyle {
  DoubleQuote, // "..."
  Backtick,    // `...`
  Bracket      // [...]
};

enum class StorageLayout {
  RowStore,
  Columnar,
  HybridHtap
};

/**
 * Single declarative source of truth shared by frontend completion/conversion
 * and backend IR/optimizer/plan-SQL layers.
 */
struct DialectSpec {
  DialectProfile profile{};
  std::string_view engineFamily = "generic";

  // Syntax & SQL emission properties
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
  bool emptyStringIsNull = false;
  std::string_view exceptKeyword = "EXCEPT";
  bool concatUsesFunction = false;
  bool distinctFromSupported = true;
  std::string_view distinctFromOperator; // e.g. "<=>" on MySQL family
  bool supportsReturning = false;
  bool supportsIlike = false;
  bool supportsFullOuterJoin = true;
  bool supportsLateral = true;
  bool supportsQualify = false;
  bool supportsDistinctOn = false;
  bool nullsSortHighByDefault = true;

  // Storage & optimizer cost characteristics
  StorageLayout storageLayout = StorageLayout::RowStore;
  bool supportsHashJoin = true;
  bool supportsMergeJoin = true;
  bool supportsParallelScan = false;
  bool supportsPartitionPruning = true;
  bool supportsBitmapOrIndexScan = true;
  bool supportsTopNPerGroupPushdown = true;
  double scanIoMultiplier = 1.0;
  double hashJoinMultiplier = 1.0;

  std::string quoteIdentifier(std::string_view ident) const;
  std::string mapCastType(std::string_view rawType) const;
  std::string mapScalarFunction(std::string_view rawFn) const;
};

const DialectSpec &dialectSpecFor(DialectProfile profile);
std::vector<std::string_view> registeredDialectFamilies();

} // namespace quesail::sql::compiler
