// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_spec.hpp"
#include <string>
#include <string_view>

namespace quesail::sql::optimizer {

using compiler::IdentifierQuoteStyle;
using compiler::PlanPaginationStyle;
using compiler::StorageLayout;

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

  StorageLayout storageLayout = StorageLayout::RowStore;
  bool supportsHashJoin = true;
  bool supportsMergeJoin = true;
  bool supportsParallelScan = false;
  bool supportsPartitionPruning = true;
  bool supportsBitmapOrIndexScan = true;
  bool supportsTopNPerGroupPushdown = true;
  double scanIoMultiplier = 1.0;
  double hashJoinMultiplier = 1.0;
  bool usesStrictPostgresCatalogSemantics = false;
  bool usesDatabaseAsTwoPartQualifier = false;
  bool isExactPostgreSql = false;
  bool supportsNullSafeIntegerComparison = false;
  bool supportsTotalScalarNullTest = false;
  bool allowsWithTiesWithoutOrderBy = false;
  bool requiresNativeMergePlanner = false;
  bool singleRowEmptyAggregate = false;
  bool requiresScalarNullTestType = true;
  bool supportsImplicitHavingGrouping = true;
  bool usesSqlServerAnsiNullsContext = false;
  bool usesZeroOneBooleanComparison = false;
  bool treatsEmptyStringAsNull = false;
  bool supportsNullSafeEqualityOnNullLiteral = false;
  bool usesMySqlExactNullOrderSemantics = false;
  bool usesMySqlOrMariaDbCast = false;
  bool isExactSqlite = false;
  bool isExactOracle = false;
  bool isExactSqlServer = false;
  bool isExactMySql = false;
  std::string_view engineFamily = "generic";

  std::string quoteIdentifier(std::string_view text) const;
  bool isPostgresFamily() const noexcept { return usesStrictPostgresCatalogSemantics; }
};

OptimizerDialectPolicy optimizerDialectPolicy(compiler::DialectProfile profile);
bool supportsPlanSqlGeneration(compiler::DialectProfile profile);

} // namespace quesail::sql::optimizer
