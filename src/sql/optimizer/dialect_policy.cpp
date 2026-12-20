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
  out.engineFamily = s.engineFamily;
  return out;
}

bool supportsPlanSqlGeneration(compiler::DialectProfile profile) {
  return optimizerDialectPolicy(profile).supportsPlanSql;
}

} // namespace quesail::sql::optimizer
