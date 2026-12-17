#include "quesail/sql/optimizer/dialect_policy.hpp"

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
  OptimizerDialectPolicy policy;
  policy.profile = profile;

  const auto isPgCompatExtension = [](compiler::SqlExtension ext) {
    return ext == compiler::SqlExtension::None ||
           ext == compiler::SqlExtension::HighGo ||
           ext == compiler::SqlExtension::Vastbase ||
           ext == compiler::SqlExtension::PolarDbPostgres ||
           ext == compiler::SqlExtension::IvorySql;
  };

  if (profile.dialect == compiler::Dialect::PostgreSQL &&
      (isPgCompatExtension(profile.extension) ||
       profile.extension == compiler::SqlExtension::OpenGauss)) {
    policy.supportsPlanSql = true;
    policy.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
    policy.pagination = PlanPaginationStyle::LimitOffset;
    policy.supportsNullsOrdering = true;
    policy.supportsCteMaterializedHint = true;
    policy.supportsRecursiveKeyword = true;
    policy.supportsAsOnDerivedTable = true;
    policy.requiresDualForTablelessSelect = false;
    policy.supportsBooleanLiterals = true;
    policy.supportsNativeValues = true;
    policy.supportsParallelScan = true;
    policy.engineFamily = profile.extension == compiler::SqlExtension::OpenGauss
                              ? "opengauss"
                              : "postgresql";
    return policy;
  }

  if (profile.dialect == compiler::Dialect::PostgreSQL &&
      profile.extension == compiler::SqlExtension::DuckDb) {
    // Keep supportsPlanSql = false so DuckDB does not route to the PostgreSQL SQL emitter.
    policy.supportsPlanSql = false;
    policy.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
    policy.pagination = PlanPaginationStyle::LimitOffset;
    policy.supportsNullsOrdering = true;
    policy.supportsCteMaterializedHint = true;
    policy.supportsRecursiveKeyword = true;
    policy.supportsAsOnDerivedTable = true;
    policy.requiresDualForTablelessSelect = false;
    policy.supportsBooleanLiterals = true;
    policy.supportsNativeValues = true;
    policy.storageLayout = StorageLayout::Columnar;
    policy.supportsParallelScan = true;
    policy.supportsBitmapOrIndexScan = false;
    policy.scanIoMultiplier = 0.25;
    policy.hashJoinMultiplier = 0.7;
    policy.engineFamily = "duckdb";
    return policy;
  }

  if ((profile.dialect == compiler::Dialect::MySQL ||
       profile.dialect == compiler::Dialect::MariaDB) &&
      profile.extension == compiler::SqlExtension::None) {
    policy.supportsPlanSql = true;
    policy.quoteStyle = IdentifierQuoteStyle::Backtick;
    policy.pagination = PlanPaginationStyle::LimitMaxOffset;
    policy.supportsNullsOrdering = false;
    policy.supportsCteMaterializedHint = false;
    policy.supportsRecursiveKeyword = true;
    policy.supportsAsOnDerivedTable = true;
    policy.requiresDualForTablelessSelect = false;
    policy.supportsBooleanLiterals = true;
    policy.supportsNativeValues = false;
    policy.supportsMergeJoin = false;
    policy.engineFamily = profile.dialect == compiler::Dialect::MariaDB ? "mariadb" : "mysql";
    return policy;
  }

  if (profile.dialect == compiler::Dialect::MySQL &&
      profile.extension == compiler::SqlExtension::ClickHouse) {
    policy.supportsPlanSql = true;
    policy.quoteStyle = IdentifierQuoteStyle::Backtick;
    policy.pagination = PlanPaginationStyle::LimitOffset;
    policy.supportsNullsOrdering = true;
    policy.supportsCteMaterializedHint = false;
    policy.supportsRecursiveKeyword = false;
    policy.supportsAsOnDerivedTable = true;
    policy.requiresDualForTablelessSelect = false;
    policy.supportsBooleanLiterals = true;
    policy.supportsNativeValues = false;
    policy.storageLayout = StorageLayout::Columnar;
    policy.supportsMergeJoin = false;
    policy.supportsParallelScan = true;
    policy.supportsBitmapOrIndexScan = false;
    policy.scanIoMultiplier = 0.2;
    policy.hashJoinMultiplier = 0.75;
    policy.engineFamily = "clickhouse";
    return policy;
  }

  if (profile.dialect == compiler::Dialect::OceanBase &&
      profile.extension == compiler::SqlExtension::None) {
    policy.supportsPlanSql = true;
    policy.quoteStyle = IdentifierQuoteStyle::Backtick;
    policy.pagination = PlanPaginationStyle::LimitMaxOffset;
    policy.supportsNullsOrdering = false;
    policy.supportsCteMaterializedHint = false;
    policy.supportsRecursiveKeyword = true;
    policy.supportsAsOnDerivedTable = true;
    policy.requiresDualForTablelessSelect = false;
    policy.supportsBooleanLiterals = true;
    policy.supportsNativeValues = false;
    policy.storageLayout = StorageLayout::HybridHtap;
    policy.supportsParallelScan = true;
    policy.scanIoMultiplier = 0.9;
    policy.engineFamily = "oceanbase-mysql";
    return policy;
  }

  if (profile.dialect == compiler::Dialect::TiDB &&
      profile.extension == compiler::SqlExtension::None) {
    policy.supportsPlanSql = true;
    policy.quoteStyle = IdentifierQuoteStyle::Backtick;
    policy.pagination = PlanPaginationStyle::LimitMaxOffset;
    policy.supportsNullsOrdering = false;
    policy.supportsCteMaterializedHint = false;
    policy.supportsRecursiveKeyword = true;
    policy.supportsAsOnDerivedTable = true;
    policy.requiresDualForTablelessSelect = false;
    policy.supportsBooleanLiterals = true;
    policy.supportsNativeValues = false;
    policy.storageLayout = StorageLayout::HybridHtap;
    policy.supportsParallelScan = true;
    policy.scanIoMultiplier = 0.85;
    policy.engineFamily = "tidb";
    return policy;
  }

  if (profile.dialect == compiler::Dialect::SQLite &&
      profile.extension == compiler::SqlExtension::None) {
    policy.supportsPlanSql = true;
    policy.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
    policy.pagination = PlanPaginationStyle::LimitNegOneOffset;
    policy.supportsNullsOrdering = true;
    policy.supportsCteMaterializedHint = false;
    policy.supportsRecursiveKeyword = true;
    policy.supportsAsOnDerivedTable = true;
    policy.requiresDualForTablelessSelect = false;
    policy.supportsBooleanLiterals = true;
    policy.supportsNativeValues = true;
    policy.supportsHashJoin = false;
    policy.supportsMergeJoin = false;
    policy.supportsPartitionPruning = false;
    policy.engineFamily = "sqlite";
    return policy;
  }

  if (profile.dialect == compiler::Dialect::Oracle &&
      (profile.extension == compiler::SqlExtension::None ||
       profile.extension == compiler::SqlExtension::Dameng ||
       profile.extension == compiler::SqlExtension::OceanBaseOracle)) {
    policy.supportsPlanSql = true;
    policy.quoteStyle = IdentifierQuoteStyle::DoubleQuote;
    policy.pagination = PlanPaginationStyle::OffsetFetch;
    policy.supportsNullsOrdering = true;
    policy.supportsCteMaterializedHint = false;
    policy.supportsRecursiveKeyword = false;
    policy.supportsAsOnDerivedTable = false;
    policy.requiresDualForTablelessSelect = true;
    policy.supportsBooleanLiterals = false;
    policy.supportsNativeValues = false;
    policy.supportsParallelScan = true;
    if (profile.extension == compiler::SqlExtension::Dameng) {
      policy.engineFamily = "dameng";
    } else if (profile.extension == compiler::SqlExtension::OceanBaseOracle) {
      policy.storageLayout = StorageLayout::HybridHtap;
      policy.scanIoMultiplier = 0.9;
      policy.engineFamily = "oceanbase-oracle";
    } else {
      policy.engineFamily = "oracle";
    }
    return policy;
  }

  if (profile.dialect == compiler::Dialect::SQLServer &&
      profile.extension == compiler::SqlExtension::None) {
    policy.supportsPlanSql = true;
    policy.quoteStyle = IdentifierQuoteStyle::Bracket;
    policy.pagination = PlanPaginationStyle::TopOrOffsetFetch;
    policy.supportsNullsOrdering = false;
    policy.supportsCteMaterializedHint = false;
    policy.supportsRecursiveKeyword = false;
    policy.supportsAsOnDerivedTable = true;
    policy.requiresDualForTablelessSelect = false;
    policy.supportsBooleanLiterals = false;
    policy.supportsNativeValues = true;
    policy.supportsParallelScan = true;
    policy.engineFamily = "sqlserver";
    return policy;
  }

  return policy;
}

bool supportsPlanSqlGeneration(compiler::DialectProfile profile) {
  return optimizerDialectPolicy(profile).supportsPlanSql;
}

} // namespace quesail::sql::optimizer
