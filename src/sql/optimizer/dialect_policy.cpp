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

  if (profile.dialect == compiler::Dialect::PostgreSQL &&
      profile.extension == compiler::SqlExtension::None) {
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
    return policy;
  }

  if (profile.dialect == compiler::Dialect::Oracle &&
      profile.extension == compiler::SqlExtension::None) {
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
    return policy;
  }

  return policy;
}

bool supportsPlanSqlGeneration(compiler::DialectProfile profile) {
  return optimizerDialectPolicy(profile).supportsPlanSql;
}

} // namespace quesail::sql::optimizer
