// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "quesail/sql/compiler/dialect_kind.hpp"
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {

enum class DialectFamily {
  Postgres,
  MySql,
  Oracle,
  SqlServer,
  Sqlite,
  Db2,
  Firebird,
  Warehouse,
  Lakehouse,
  Mpp,
  TimeSeries,
  EmbeddedJava,
  InterSystems,
  Other,
};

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

enum class IdentifierCaseFolding {
  Preserve,
  Upper,
  Lower
};

enum class DorisTargetKind {
  Other,
  StarRocks,
  ClickHouse,
  Postgres,
  MySqlFamily,
  SqlServer,
  BigQuery,
  DuckDb
};

/**
 * Single declarative source of truth shared by frontend lexer/parser/types/
 * completion/conversion and backend IR/optimizer/plan-SQL layers.
 */
struct DialectSpec {
  // Identity
  DialectProfile profile{};
  std::string_view canonicalName;
  std::string_view engineFamily = "generic";
  DialectFamily family = DialectFamily::Other;
  std::string_view defaultSchema;
  bool caseInsensitiveIdentifiers = false;
  bool usesCoreSqlGrammar = true;
  bool analysisOnly = false;

  // Lexical & Syntax capabilities
  IdentifierQuoteStyle quoteStyle = IdentifierQuoteStyle::DoubleQuote;
  char preferredStringLiteralQuote = '\'';
  PlanPaginationStyle pagination = PlanPaginationStyle::LimitOffset;
  bool supportsPlanSql = false;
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
  bool supportsOnConflict = false;
  bool supportsOnDuplicateKey = false;
  bool supportsIlike = false;
  bool supportsRegexp = false;
  bool supportsRlike = false;
  bool supportsSimilarTo = false;
  bool supportsHierarchyClauses = false;
  bool supportsPrewhere = false;
  bool supportsSqlJsonValueQuery = false;
  bool supportsFullOuterJoin = true;
  bool supportsLateral = true;
  bool supportsQualify = false;
  bool supportsDistinctOn = false;
  bool nullsSortHighByDefault = true;
  bool supportsGroupingSets = true;
  std::size_t maxQualifiedNameParts = 3;
  std::size_t maxCaseNestingDepth = 0;
  bool supportsSqlServerIdentityPseudoCols = false;
  bool supportsSqliteLooseKeywords = false;
  bool allowsEmptyIdentifierName = false;
  int truthTestPrecedence = 4;

  // Types & Semantic capabilities
  bool collapsesArrayDimensionsToOne = false;
  bool preservesOpaqueTypeModifiers = false;
  bool supportsComplexCollectionTypes = false;
  bool supportsSysQualifiedTypes = false;
  bool supportsSqlServerXmlType = false;
  bool supportsUntypedStringLiteral = false;
  bool supportsNullableEmptyString = false;
  std::string_view canonicalIntegerType = "INTEGER";

  // Conversion & DDL capabilities
  bool supportsSequenceObject = false;
  std::string_view sequenceNoCacheSpelling = "NO CACHE";
  bool supportsCreateSequenceIfNotExists = true;
  bool supportsDeleteUsing = false;
  bool supportsDeleteMultiFrom = false;
  bool supportsOracleIntegerNumberMapping = false;
  IdentifierCaseFolding identifierCaseFolding = IdentifierCaseFolding::Preserve;
  IdentifierQuoteStyle quickFixQuoteStyle = IdentifierQuoteStyle::DoubleQuote;
  IdentifierQuoteStyle migrationQuoteStyle = IdentifierQuoteStyle::DoubleQuote;
  bool supportsCreateOrAlterView = false;
  bool supportsCreateOrReplaceView = true;
  bool supportsTransactionalDdl = false;
  bool usesTransactionKeywordInBeginCommit = false;
  bool supportsExecutableFkCascade = true;
  bool usesMySqlForeignKeyDropSyntax = false;
  bool usesMySqlRenameTableSyntax = false;
  bool usesSpRenameForRename = false;
  DorisTargetKind dorisTargetKind = DorisTargetKind::Other;
  IdentifierQuoteStyle dorisQuoteStyle = IdentifierQuoteStyle::DoubleQuote;
  bool dorisSupportsNativeTryCast = false;
  bool emitsStandardPrimaryKeyForDoris = false;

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

  bool isFamily(DialectFamily f) const noexcept { return family == f; }
  std::string quoteIdentifier(std::string_view ident) const;
  std::string mapCastType(std::string_view rawType) const;
  std::string mapScalarFunction(std::string_view rawFn) const;
};

DialectSpec buildBuiltinDialectSpec(DialectProfile profile);
const DialectSpec &dialectSpecFor(DialectProfile profile);
inline const DialectSpec &dialectSpecFor(Dialect dialect) {
  return dialectSpecFor(DialectProfile{dialect, SqlExtension::None});
}
std::vector<std::string_view> registeredDialectFamilies();

} // namespace quesail::sql::compiler
