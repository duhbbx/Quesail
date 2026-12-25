#pragma once

#include "optimizer_internal.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/rex.hpp"
#include "quesail/sql/optimizer/rex_dialect_render.hpp"
#include <cctype>
#include <cmath>
#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace quesail::sql::optimizer::ir_render_detail {

inline std::string upperStr(std::string_view s) {
  std::string out(s);
  for (char &ch : out)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return out;
}

inline bool validIntBound(double v) {
  return std::isfinite(v) && v >= 0 && v <= 9007199254740991. && std::floor(v) == v;
}

inline std::string formatSimpleCastType(
    const compiler::BasicTypeSpec<std::vector<std::string>> &mt) {
  if (mt.name.empty() || mt.arrayDimensions > 0 || !mt.modifiers.empty() || mt.name.size() > 2)
    return {};
  std::string out = upperStr(mt.name[0]);
  for (std::size_t i = 1; i < mt.name.size(); ++i)
    out += " " + upperStr(mt.name[i]);
  if (!mt.arguments.empty()) {
    out.push_back('(');
    for (std::size_t i = 0; i < mt.arguments.size(); ++i) {
      if (i) out += ", ";
      out += mt.arguments[i].value;
    }
    out.push_back(')');
  }
  return out;
}

inline bool isPortableIrCall(std::string_view fn, bool allowWindowFns = false) {
  if (fn == "COALESCE" || fn == "NVL" || fn == "IFNULL" || fn == "ISNULL" ||
      fn == "ABS" || fn == "LOWER" || fn == "UPPER" || fn == "LENGTH" ||
      fn == "CHAR_LENGTH" || fn == "LEN" || fn == "NULLIF" || fn == "YEAR" ||
      fn == "DATE" || fn == "SUBSTR" || fn == "SUBSTRING" || fn == "CEIL" ||
      fn == "CEILING" || fn == "FLOOR" || fn == "ROUND" || fn == "TRIM" ||
      fn == "LTRIM" || fn == "RTRIM" || fn == "COUNT" || fn == "SUM" ||
      fn == "MIN" || fn == "MAX" || fn == "AVG")
    return true;
  if (!allowWindowFns) return false;
  return fn == "ROW_NUMBER" || fn == "RANK" || fn == "DENSE_RANK" ||
         fn == "NTILE" || fn == "LAG" || fn == "LEAD" ||
         fn == "FIRST_VALUE" || fn == "LAST_VALUE";
}

inline std::string emitPaginationSql(const RelNode &limitNode,
                                     const RelNode *sortNode,
                                     const OptimizerDialectPolicy &policy) {
  const auto uStr = [](double v) { return std::to_string(static_cast<std::uint64_t>(v)); };
  switch (policy.pagination) {
  case PlanPaginationStyle::LimitOffset: {
    std::string s;
    if (limitNode.rowLimit) s += " LIMIT " + uStr(*limitNode.rowLimit);
    if (limitNode.rowOffset && *limitNode.rowOffset) s += " OFFSET " + uStr(*limitNode.rowOffset);
    return s;
  }
  case PlanPaginationStyle::LimitMaxOffset:
  case PlanPaginationStyle::LimitNegOneOffset: {
    if (limitNode.rowLimit) {
      std::string s = " LIMIT " + uStr(*limitNode.rowLimit);
      if (limitNode.rowOffset && *limitNode.rowOffset)
        s += " OFFSET " + uStr(*limitNode.rowOffset);
      return s;
    }
    if (limitNode.rowOffset && *limitNode.rowOffset) {
      return std::string(policy.pagination == PlanPaginationStyle::LimitMaxOffset
                             ? " LIMIT 18446744073709551615 OFFSET "
                             : " LIMIT -1 OFFSET ") +
             uStr(*limitNode.rowOffset);
    }
    return {};
  }
  case PlanPaginationStyle::OffsetFetch: {
    std::string s;
    if (limitNode.rowOffset && *limitNode.rowOffset)
      s += " OFFSET " + uStr(*limitNode.rowOffset) + " ROWS";
    if (limitNode.rowLimit)
      s += " FETCH NEXT " + uStr(*limitNode.rowLimit) + " ROWS ONLY";
    return s;
  }
  case PlanPaginationStyle::TopOrOffsetFetch: {
    if (!sortNode && limitNode.rowOffset && *limitNode.rowOffset == 0)
      return {};
    std::string s;
    if (!sortNode) s += " ORDER BY (SELECT NULL)";
    s += " OFFSET " + uStr(limitNode.rowOffset.value_or(0.0)) + " ROWS";
    if (limitNode.rowLimit)
      s += " FETCH NEXT " + uStr(*limitNode.rowLimit) + " ROWS ONLY";
    return s;
  }
  }
  return {};
}

inline std::string resolveColumnRefSql(const compiler::ModelStatement &q,
                                       const ColumnRef &col,
                                       const OptimizerDialectPolicy &policy,
                                       bool qualify) {
  std::string tableIdent;
  if (col.query == q.id && col.table < q.tables.size()) {
    const auto &tbl = q.tables[col.table];
    if (!tbl.alias.empty()) tableIdent = tbl.alias;
    else if (qualify && !tbl.name.empty()) tableIdent = tbl.name.back();
  }
  if (!tableIdent.empty())
    return policy.quoteIdentifier(tableIdent) + "." + policy.quoteIdentifier(col.name);
  return policy.quoteIdentifier(col.name);
}

inline std::string renderBoundRexSql(const LogicalPlan &plan,
                                     const compiler::ModelStatement &q,
                                     RexId rid,
                                     const std::vector<ColumnRef> &scopeOutputs,
                                     const OptimizerDialectPolicy &policy,
                                     bool qualifyCols) {
  if (!rid || plan.rex.containsModelRef(rid)) return {};
  auto resolve = [&](std::size_t ord) -> std::string {
    if (ord >= scopeOutputs.size()) return policy.quoteIdentifier("col");
    return resolveColumnRefSql(q, scopeOutputs[ord], policy, qualifyCols);
  };
  return renderRexDialectSql(plan.rex, rid, policy, resolve, nullptr);
}

struct UnboundRexEnv {
  RexArena arena;
  RexSimplifyContext ctx;
  std::vector<std::string> colSql;
  std::unordered_map<std::string, std::size_t> keyToOrd;
  std::function<std::string(const ColumnRef &)> resolveColOverride;

  std::size_t internCol(const compiler::ModelStatement &q,
                        const compiler::ModelExpression &e,
                        const OptimizerDialectPolicy &policy,
                        bool qualifyWithTable) {
    std::string qual;
    std::string colName = e.name.empty() ? std::string{"col"} : e.name.back();
    std::string overrideSql;
    if (e.binding) {
      if (e.binding->scope == q.id && e.binding->table < q.tables.size()) {
        const auto &tbl = q.tables[e.binding->table];
        if (!tbl.alias.empty()) qual = tbl.alias;
        else if (qualifyWithTable && !tbl.name.empty()) qual = tbl.name.back();
        if (tbl.definition && e.binding->column < tbl.definition->columns.size())
          colName = tbl.definition->columns[e.binding->column].name;
      }
      if (resolveColOverride) {
        overrideSql = resolveColOverride(ColumnRef{e.binding->scope, e.binding->table, colName});
      }
    } else if (e.name.size() >= 2) {
      qual = e.name[e.name.size() - 2];
    }
    const std::string key = !overrideSql.empty()
                                ? ("@:" + upperStr(overrideSql))
                                : (upperStr(qual) + "." + upperStr(colName));
    auto it = keyToOrd.find(key);
    if (it != keyToOrd.end()) return it->second;
    const std::size_t ord = colSql.size();
    colSql.push_back(!overrideSql.empty()
                         ? overrideSql
                         : (qual.empty()
                                ? policy.quoteIdentifier(colName)
                                : (policy.quoteIdentifier(qual) + "." + policy.quoteIdentifier(colName))));
    ctx.nonNullInputs.push_back(false);
    ctx.inputTypes.push_back(compiler::TypeFamily::Unknown);
    keyToOrd.emplace(key, ord);
    return ord;
  }

  RexId lowerAst(const LogicalPlan &plan, const compiler::ModelStatement &q,
                 compiler::ExprId eid, const OptimizerDialectPolicy &policy,
                 bool qualifyWithTable, bool allowWindowFns = false,
                 std::size_t depth = 0) {
    if (!eid || eid >= q.expressions.size() || depth > 40) return 0;
    const auto &e = q.expressions[eid];
    if (e.extraOrEmpty().window || e.query != 0) return 0;
    using EK = compiler::ModelExprKind;
    switch (e.kind) {
    case EK::Null: {
      RexNode n;
      n.kind = RexKind::Null;
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case EK::Boolean: {
      if (e.extraOrEmpty().unresolvedBooleanName) return 0;
      RexNode n;
      n.kind = RexKind::Boolean;
      n.boolValue = upperStr(e.value) == "TRUE";
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case EK::Number: {
      RexNode n;
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      if (e.value.find('.') == std::string::npos &&
          e.value.find('e') == std::string::npos &&
          e.value.find('E') == std::string::npos) {
        try {
          std::size_t pos = 0;
          const long long v = std::stoll(e.value, &pos, 10);
          if (pos == e.value.size()) {
            n.kind = RexKind::Int64;
            n.intValue = static_cast<std::int64_t>(v);
            n.text = e.value;
            return arena.add(std::move(n));
          }
        } catch (...) {
        }
      }
      try {
        std::size_t pos = 0;
        const double dv = std::stod(e.value, &pos);
        if (pos == e.value.size() && std::isfinite(dv)) {
          n.kind = RexKind::Double;
          n.doubleValue = dv;
          n.text = e.value;
          return arena.add(std::move(n));
        }
      } catch (...) {
      }
      return 0;
    }
    case EK::String: {
      RexNode n;
      n.kind = RexKind::String;
      n.text = e.value;
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case EK::Name: {
      if (e.outputColumn && *e.outputColumn < q.projections.size())
        return lowerAst(plan, q, q.projections[*e.outputColumn].expression,
                        policy, qualifyWithTable, allowWindowFns, depth + 1);
      const std::size_t ord = internCol(q, e, policy, qualifyWithTable);
      RexNode n;
      n.kind = RexKind::InputRef;
      n.inputOrdinal = ord;
      n.column = ColumnRef{q.id, 0, e.name.empty() ? std::string{"col"} : e.name.back()};
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      if (ord < ctx.inputTypes.size() && ctx.inputTypes[ord] == compiler::TypeFamily::Unknown) {
        const auto fam = plan.program.types.get(e.sqlType).family;
        if (fam != compiler::TypeFamily::Unknown) ctx.inputTypes[ord] = fam;
      }
      return arena.add(std::move(n));
    }
    case EK::Unary: {
      if (e.operands.size() != 1) return 0;
      const RexId inner = lowerAst(plan, q, e.operands[0], policy, qualifyWithTable, allowWindowFns, depth + 1);
      if (!inner) return 0;
      const std::string op = upperStr(e.value);
      RexNode n;
      n.kind = (op == "NOT") ? RexKind::Not : RexKind::Unary;
      n.text = op;
      n.args = {inner};
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case EK::IsNull: {
      if (e.operands.size() != 1) return 0;
      const RexId inner = lowerAst(plan, q, e.operands[0], policy, qualifyWithTable, allowWindowFns, depth + 1);
      if (!inner) return 0;
      RexNode n;
      n.kind = (upperStr(e.value) == "IS NOT NULL") ? RexKind::IsNotNull : RexKind::IsNull;
      n.args = {inner};
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case EK::Binary: {
      if (e.operands.size() != 2) return 0;
      const RexId l = lowerAst(plan, q, e.operands[0], policy, qualifyWithTable, allowWindowFns, depth + 1);
      const RexId r = lowerAst(plan, q, e.operands[1], policy, qualifyWithTable, allowWindowFns, depth + 1);
      if (!l || !r) return 0;
      const std::string op = upperStr(e.value);
      if (op != "AND" && op != "OR" && op != "+" && op != "-" && op != "*" &&
          op != "/" && op != "%" && op != "=" && op != "<>" && op != "!=" &&
          op != "<" && op != "<=" && op != ">" && op != ">=" && op != "||" &&
          op != "LIKE" && op != "ILIKE" && op != "IS DISTINCT FROM" &&
          op != "IS NOT DISTINCT FROM")
        return 0;
      RexNode n;
      n.kind = (op == "AND") ? RexKind::And : (op == "OR" ? RexKind::Or : RexKind::Binary);
      n.text = (op == "!=") ? "<>" : op;
      n.args = {l, r};
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case EK::Between: {
      const std::string op = upperStr(e.value);
      if (e.operands.size() != 3 || (op != "BETWEEN" && op != "NOT BETWEEN")) return 0;
      const RexId v = lowerAst(plan, q, e.operands[0], policy, qualifyWithTable, allowWindowFns, depth + 1);
      const RexId lo = lowerAst(plan, q, e.operands[1], policy, qualifyWithTable, allowWindowFns, depth + 1);
      const RexId hi = lowerAst(plan, q, e.operands[2], policy, qualifyWithTable, allowWindowFns, depth + 1);
      if (!v || !lo || !hi) return 0;
      RexNode ge; ge.kind = RexKind::Binary; ge.text = ">="; ge.args = {v, lo};
      ge.sqlType = e.sqlType; ge.origin = e.origin;
      RexNode le; le.kind = RexKind::Binary; le.text = "<="; le.args = {v, hi};
      le.sqlType = e.sqlType; le.origin = e.origin;
      const RexId geId = arena.add(std::move(ge));
      const RexId leId = arena.add(std::move(le));
      RexNode both; both.kind = RexKind::And; both.args = {geId, leId};
      both.sqlType = e.sqlType; both.origin = e.origin;
      const RexId bothId = arena.add(std::move(both));
      if (op == "NOT BETWEEN") {
        RexNode neg; neg.kind = RexKind::Not; neg.text = "NOT"; neg.args = {bothId};
        neg.sqlType = e.sqlType; neg.origin = e.origin;
        return arena.add(std::move(neg));
      }
      return bothId;
    }
    case EK::In: {
      const std::string op = upperStr(e.value);
      if (e.query || (op != "IN" && op != "NOT IN") || e.operands.size() < 2) return 0;
      std::vector<RexId> args;
      args.reserve(e.operands.size());
      for (const auto opId : e.operands) {
        const RexId a = lowerAst(plan, q, opId, policy, qualifyWithTable, allowWindowFns, depth + 1);
        if (!a) return 0;
        args.push_back(a);
      }
      RexNode lst; lst.kind = RexKind::InList; lst.args = std::move(args);
      lst.sqlType = e.sqlType; lst.origin = e.origin;
      const RexId lstId = arena.add(std::move(lst));
      if (op == "NOT IN") {
        RexNode neg; neg.kind = RexKind::Not; neg.text = "NOT"; neg.args = {lstId};
        neg.sqlType = e.sqlType; neg.origin = e.origin;
        return arena.add(std::move(neg));
      }
      return lstId;
    }
    case EK::Cast: {
      if (e.operands.size() != 1) return 0;
      const std::string typeText = e.castType ? formatSimpleCastType(*e.castType) : upperStr(e.value);
      if (typeText.empty()) return 0;
      const RexId inner = lowerAst(plan, q, e.operands[0], policy, qualifyWithTable, allowWindowFns, depth + 1);
      if (!inner) return 0;
      RexNode n; n.kind = RexKind::Cast; n.text = typeText; n.args = {inner};
      n.sqlType = e.sqlType; n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case EK::Call: {
      if (e.name.size() != 1) return 0;
      const std::string fn = upperStr(e.name.back());
      if (!isPortableIrCall(fn, allowWindowFns)) return 0;
      if (allowWindowFns && fn == "COUNT" && e.operands.size() == 1 && e.operands[0] &&
          e.operands[0] < q.expressions.size() && q.expressions[e.operands[0]].kind == EK::Star)
        return 0; // Handled directly as COUNT(*)
      std::vector<RexId> args;
      args.reserve(e.operands.size());
      for (const auto opId : e.operands) {
        if (opId && opId < q.expressions.size() && q.expressions[opId].kind == EK::Star) return 0;
        const RexId a = lowerAst(plan, q, opId, policy, qualifyWithTable, allowWindowFns, depth + 1);
        if (!a) return 0;
        args.push_back(a);
      }
      RexNode n; n.kind = RexKind::Call; n.distinct = e.distinct; n.text = fn;
      n.args = std::move(args); n.sqlType = e.sqlType; n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case EK::Case: {
      if (e.operands.size() < 2 || (!e.value.empty() && e.value != "searched")) return 0;
      std::vector<RexId> args;
      args.reserve(e.operands.size());
      for (const auto opId : e.operands) {
        const RexId a = lowerAst(plan, q, opId, policy, qualifyWithTable, allowWindowFns, depth + 1);
        if (!a) return 0;
        args.push_back(a);
      }
      RexNode n; n.kind = RexKind::Case; n.args = std::move(args);
      n.sqlType = e.sqlType; n.origin = e.origin;
      return arena.add(std::move(n));
    }
    default:
      return 0;
    }
  }

  std::string renderUnbound(RexId rid, const OptimizerDialectPolicy &policy) const {
    auto resolve = [&](std::size_t ord) -> std::string {
      return ord < colSql.size() ? colSql[ord] : policy.quoteIdentifier("col");
    };
    return renderRexDialectSql(arena, rid, policy, resolve, nullptr);
  }
};

} // namespace quesail::sql::optimizer::ir_render_detail
