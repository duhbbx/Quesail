#pragma once

#include "conversion_internal.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <string>
#include <string_view>

namespace quesail::sql::compiler {

enum class CanonicalPaginationStyle {
  LimitOffset,
  FetchFirst,
  Top,
  FirstSkip,
  RowsTo,
};

struct TargetDialectCapabilities {
  DialectProfile profile;
  CanonicalPaginationStyle paginationStyle = CanonicalPaginationStyle::LimitOffset;
  bool supportsNullsOrdering = false;
  bool requiresOneRowFrom = false;
  std::string_view oneRowTable = {};
  bool supportsIfNull = false;
  bool supportsIsNull2 = false;
  bool supportsNvl = false;
  bool supportsIif = false;
  bool supportsMySqlIf = false;
  bool supportsNullSafeEqual = false;
  bool supportsIsDistinctFrom = false;
  bool supportsBooleanType = true;
};

inline TargetDialectCapabilities targetDialectCapabilities(DialectProfile target) {
  TargetDialectCapabilities caps;
  caps.profile = target;
  switch (target.dialect) {
  case Dialect::SQLServer:
    caps.paginationStyle = CanonicalPaginationStyle::Top;
    caps.supportsNullsOrdering = false;
    caps.supportsIsNull2 = true;
    caps.supportsIif = true;
    caps.supportsIsDistinctFrom = true;
    caps.supportsBooleanType = false;
    break;
  case Dialect::Oracle:
    caps.paginationStyle = CanonicalPaginationStyle::FetchFirst;
    caps.supportsNullsOrdering = true;
    caps.requiresOneRowFrom = true;
    caps.oneRowTable = target.extension == SqlExtension::Dameng ? "DUAL" : "SYS.DUAL";
    caps.supportsNvl = true;
    caps.supportsBooleanType = false;
    break;
  case Dialect::Firebird:
    caps.paginationStyle = CanonicalPaginationStyle::FetchFirst;
    caps.supportsNullsOrdering = true;
    caps.requiresOneRowFrom = true;
    caps.oneRowTable = "RDB$DATABASE";
    caps.supportsIif = true;
    caps.supportsIsDistinctFrom = true;
    caps.supportsBooleanType = true;
    break;
  case Dialect::Db2:
    caps.paginationStyle = CanonicalPaginationStyle::FetchFirst;
    caps.supportsNullsOrdering = true;
    caps.requiresOneRowFrom = true;
    caps.oneRowTable = "SYSIBM.SYSDUMMY1";
    caps.supportsNvl = true;
    caps.supportsIsDistinctFrom = true;
    caps.supportsBooleanType = true;
    break;
  case Dialect::MySQL:
  case Dialect::MariaDB:
  case Dialect::OceanBase:
  case Dialect::TiDB:
    caps.paginationStyle = CanonicalPaginationStyle::LimitOffset;
    caps.supportsNullsOrdering = false;
    caps.supportsIfNull = true;
    caps.supportsMySqlIf = true;
    caps.supportsNullSafeEqual = true;
    caps.supportsBooleanType = true;
    break;
  case Dialect::SQLite:
    caps.paginationStyle = CanonicalPaginationStyle::LimitOffset;
    caps.supportsNullsOrdering = true;
    caps.supportsIfNull = true;
    caps.supportsIif = true;
    caps.supportsIsDistinctFrom = true;
    caps.supportsBooleanType = false;
    break;
  case Dialect::Trino:
    caps.paginationStyle = CanonicalPaginationStyle::LimitOffset;
    caps.supportsNullsOrdering = true;
    caps.supportsIsDistinctFrom = true;
    caps.supportsBooleanType = true;
    break;
  default:
    caps.paginationStyle = CanonicalPaginationStyle::LimitOffset;
    caps.supportsNullsOrdering = true;
    caps.supportsIsDistinctFrom = true;
    caps.supportsBooleanType = true;
    break;
  }
  return caps;
}

inline std::string canonicalPaginationDescription(Dialect dialect, bool hasLimit, bool hasOffset, bool withTies) {
  if (dialect == Dialect::SQLServer && !hasOffset)
    return withTies ? "TOP WITH TIES" : "TOP";
  if (withTies) return "FETCH FIRST … WITH TIES";
  if (dialect == Dialect::Trino)
    return hasOffset ? (hasLimit ? "OFFSET … LIMIT" : "OFFSET") : "LIMIT";
  if (dialect == Dialect::Oracle || dialect == Dialect::SQLServer || dialect == Dialect::Firebird)
    return hasLimit ? (hasOffset ? "OFFSET … ROWS FETCH NEXT" : "FETCH NEXT") : "OFFSET … ROWS";
  return hasOffset ? (hasLimit ? "LIMIT … OFFSET" : "OFFSET") : "LIMIT";
}

inline std::string canonicalAsciiUpper(std::string_view text) {
  std::string out(text);
  for (auto &c : out) {
    if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
  }
  return out;
}

// Phase 4 Step 4.2: M -> Canonical normalization before target emission.
// Converts safe cross-dialect conditional sugar (e.g. IFNULL -> COALESCE when
// converting from dialects with IFNULL to targets that lack native IFNULL).
template <class ChangeFn>
inline void canonicalizeCrossDialectExpressions(ModelProgram &model, Dialect source,
                                                const TargetDialectCapabilities &targetCaps,
                                                const ChangeFn &recordChange) {
  if (source != Dialect::SQLite || targetCaps.supportsIfNull) return;
  for (auto &q : model.queries) {
    for (auto &expr : q.expressions) {
      if (expr.kind != ExprKind::Call || expr.routineResolved || expr.distinct ||
          expr.extraOrEmpty().window || expr.operands.size() != 2 ||
          expr.name.size() != 1 || (!expr.nameQuoted.empty() && expr.nameQuoted.front()))
        continue;
      if (canonicalAsciiUpper(expr.name.front()) == "IFNULL") {
        const auto &lhs = q.expressions.at(expr.operands.front());
        const auto &rhs = q.expressions.at(expr.operands.back());
        if (lhs.kind == ExprKind::Null && rhs.kind == ExprKind::Null) continue;
        expr.name = {"COALESCE"};
        expr.nameQuoted = {false};
        recordChange(ConversionChangeKind::ConditionalExpression, expr.origin, "IFNULL", "COALESCE");
      }
    }
  }
}

} // namespace quesail::sql::compiler
