#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/dialect_spec.hpp"

namespace quesail::sql::optimizer {

std::string OptimizerDialectPolicy::quoteIdentifier(std::string_view text) const {
  compiler::DialectSpec tmp;
  tmp.quoteStyle = quoteStyle;
  return tmp.quoteIdentifier(text);
}

OptimizerDialectPolicy optimizerDialectPolicy(compiler::DialectProfile profile) {
  OptimizerDialectPolicy out;
  const compiler::DialectSpec &s = compiler::dialectSpecFor(profile);
  out.profile = profile;
  out.supportsPlanSql = s.supportsPlanSql;
  out.quoteStyle = s.quoteStyle;
  out.pagination = s.pagination;
  out.supportsNullsOrdering = s.supportsNullsOrdering;
  out.supportsCteMaterializedHint = s.supportsCteMaterializedHint;
  out.supportsRecursiveKeyword = s.supportsRecursiveKeyword;
  out.supportsAsOnDerivedTable = s.supportsAsOnDerivedTable;
  out.requiresDualForTablelessSelect = s.requiresDualForTablelessSelect;
  out.supportsBooleanLiterals = s.supportsBooleanLiterals;
  out.supportsNativeValues = s.supportsNativeValues;
  out.storageLayout = s.storageLayout;
  out.supportsHashJoin = s.supportsHashJoin;
  out.supportsMergeJoin = s.supportsMergeJoin;
  out.supportsParallelScan = s.supportsParallelScan;
  out.supportsPartitionPruning = s.supportsPartitionPruning;
  out.supportsBitmapOrIndexScan = s.supportsBitmapOrIndexScan;
  out.supportsTopNPerGroupPushdown = s.supportsTopNPerGroupPushdown;
  out.scanIoMultiplier = s.scanIoMultiplier;
  out.hashJoinMultiplier = s.hashJoinMultiplier;
  out.usesStrictPostgresCatalogSemantics = s.isFamily(compiler::DialectFamily::Postgres);
  out.usesDatabaseAsTwoPartQualifier = compiler::isMySqlDialect(profile.dialect);
  out.isExactPostgreSql = (profile.dialect == compiler::Dialect::PostgreSQL);
  const auto d = profile.dialect;
  out.supportsNullSafeIntegerComparison =
      (d == compiler::Dialect::PostgreSQL || d == compiler::Dialect::MySQL ||
       d == compiler::Dialect::MariaDB || d == compiler::Dialect::TiDB ||
       d == compiler::Dialect::H2 || d == compiler::Dialect::SQLServer);
  out.supportsTotalScalarNullTest =
      (d == compiler::Dialect::PostgreSQL || d == compiler::Dialect::SQLServer);
  out.allowsWithTiesWithoutOrderBy = (d == compiler::Dialect::Oracle);
  out.requiresNativeMergePlanner = (d == compiler::Dialect::Db2);
  out.singleRowEmptyAggregate =
      (d == compiler::Dialect::Oracle || d == compiler::Dialect::PostgreSQL);
  out.requiresScalarNullTestType = (d != compiler::Dialect::SQLite);
  out.supportsImplicitHavingGrouping =
      (!compiler::isMySqlDialect(d) && d != compiler::Dialect::SQLite);
  out.usesSqlServerAnsiNullsContext = (d == compiler::Dialect::SQLServer);
  out.usesZeroOneBooleanComparison =
      (compiler::isMySqlDialect(d) || d == compiler::Dialect::SQLite);
  out.treatsEmptyStringAsNull = (d == compiler::Dialect::Oracle);
  out.supportsNullSafeEqualityOnNullLiteral = (d == compiler::Dialect::SQLite);
  out.usesMySqlExactNullOrderSemantics = (d == compiler::Dialect::MySQL);
  out.usesMySqlOrMariaDbCast =
      (d == compiler::Dialect::MySQL || d == compiler::Dialect::MariaDB);
  out.isExactSqlite = (d == compiler::Dialect::SQLite);
  out.isExactOracle =
      (d == compiler::Dialect::Oracle && profile.extension == compiler::SqlExtension::None);
  out.isExactSqlServer =
      (d == compiler::Dialect::SQLServer && profile.extension == compiler::SqlExtension::None);
  out.isExactMySql =
      (d == compiler::Dialect::MySQL && profile.extension == compiler::SqlExtension::None);
  out.engineFamily = s.engineFamily;
  return out;
}

bool supportsPlanSqlGeneration(compiler::DialectProfile profile) {
  return optimizerDialectPolicy(profile).supportsPlanSql;
}

} // namespace quesail::sql::optimizer
