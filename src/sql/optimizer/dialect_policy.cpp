#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/dialect_spec.hpp"

namespace quesail::sql::optimizer {

std::string OptimizerDialectPolicy::quoteIdentifier(std::string_view text) const {
  std::string out;
  out.reserve(text.size() + 4);
  switch (quoteStyle) {
  case IdentifierQuoteStyle::DoubleQuote:
    out.push_back('"');
    for (const char ch : text) {
      if (ch == '"')
        out.push_back('"');
      out.push_back(ch);
    }
    out.push_back('"');
    break;
  case IdentifierQuoteStyle::Backtick:
    out.push_back('`');
    for (const char ch : text) {
      if (ch == '`')
        out.push_back('`');
      out.push_back(ch);
    }
    out.push_back('`');
    break;
  case IdentifierQuoteStyle::Bracket:
    out.push_back('[');
    for (const char ch : text) {
      if (ch == ']')
        out.push_back(']');
      out.push_back(ch);
    }
    out.push_back(']');
    break;
  }
  return out;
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
  out.engineFamily = s.engineFamily;
  return out;
}

bool supportsPlanSqlGeneration(compiler::DialectProfile profile) {
  return optimizerDialectPolicy(profile).supportsPlanSql;
}

} // namespace quesail::sql::optimizer
