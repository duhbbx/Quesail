#include "quesail/sql/optimizer/rex_dialect_render.hpp"
#include "quesail/sql/optimizer/dialect_spec.hpp"
#include <cctype>
#include <sstream>
#include <string>
#include <string_view>

namespace quesail::sql::optimizer {
namespace {

std::string escapeSqlString(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 2);
  out.push_back('\'');
  for (const char ch : text) {
    if (ch == '\'') out.push_back('\'');
    out.push_back(ch);
  }
  out.push_back('\'');
  return out;
}

} // namespace

std::string renderRexDialectSql(
    const RexArena &arena, RexId id, const OptimizerDialectPolicy &policy,
    const std::function<std::string(std::size_t)> &resolveInput,
    const std::function<std::string(ExpressionRef)> &renderModelFallback) {
  if (id == 0 || id >= arena.nodes.size())
    return "NULL";
  const auto &n = arena.nodes[id];
  const auto rec = [&](RexId child) {
    return renderRexDialectSql(arena, child, policy, resolveInput, renderModelFallback);
  };
  const DialectSpec &spec = dialectSpecFor(policy.profile);

  switch (n.kind) {
  case RexKind::Null:
    return "NULL";
  case RexKind::Boolean:
    if (policy.supportsBooleanLiterals)
      return n.boolValue ? "TRUE" : "FALSE";
    return n.boolValue ? "(1 = 1)" : "(1 = 0)";
  case RexKind::Int64:
    return n.text.empty() ? std::to_string(n.intValue) : n.text;
  case RexKind::Double:
    if (!n.text.empty()) return n.text;
    {
      std::ostringstream ss;
      ss << n.doubleValue;
      return ss.str();
    }
  case RexKind::String:
    return escapeSqlString(n.text);
  case RexKind::InputRef:
    return resolveInput ? resolveInput(n.inputOrdinal)
                        : policy.quoteIdentifier(n.column ? n.column->name : "col");
  case RexKind::Parameter:
    return n.text.empty() ? "?" : n.text;
  case RexKind::ModelRef:
    return renderModelFallback ? renderModelFallback(n.modelRef) : "NULL";
  case RexKind::Unary:
    if (n.args.size() != 1) return "NULL";
    return "(" + n.text + " " + rec(n.args[0]) + ")";
  case RexKind::Not:
    if (n.args.size() != 1) return "NULL";
    return "(NOT " + rec(n.args[0]) + ")";
  case RexKind::IsNull:
    if (n.args.size() != 1) return "NULL";
    return "(" + rec(n.args[0]) + " IS NULL)";
  case RexKind::IsNotNull:
    if (n.args.size() != 1) return "NULL";
    return "(" + rec(n.args[0]) + " IS NOT NULL)";
  case RexKind::Binary: {
    if (n.args.size() != 2) return "NULL";
    const std::string l = rec(n.args[0]);
    const std::string r = rec(n.args[1]);
    if (n.text == "||" && spec.concatUsesFunction)
      return "CONCAT(" + l + ", " + r + ")";
    if (n.text == "IS NOT DISTINCT FROM") {
      if (!spec.distinctFromOperator.empty())
        return "(" + l + " " + std::string(spec.distinctFromOperator) + " " + r + ")";
      if (!spec.distinctFromSupported)
        return "((" + l + " = " + r + ") OR (" + l + " IS NULL AND " + r + " IS NULL))";
    }
    if (n.text == "IS DISTINCT FROM") {
      if (!spec.distinctFromOperator.empty())
        return "(NOT (" + l + " " + std::string(spec.distinctFromOperator) + " " + r + "))";
      if (!spec.distinctFromSupported)
        return "((" + l + " <> " + r + ") OR (" + l + " IS NULL AND " + r +
               " IS NOT NULL) OR (" + l + " IS NOT NULL AND " + r + " IS NULL))";
    }
    return "(" + l + " " + n.text + " " + r + ")";
  }
  case RexKind::And:
  case RexKind::Or: {
    if (n.args.empty())
      return n.kind == RexKind::And ? (policy.supportsBooleanLiterals ? "TRUE" : "(1 = 1)")
                                    : (policy.supportsBooleanLiterals ? "FALSE" : "(1 = 0)");
    const char *sep = (n.kind == RexKind::And) ? " AND " : " OR ";
    std::string out = "(";
    for (std::size_t i = 0; i < n.args.size(); ++i) {
      if (i) out += sep;
      out += rec(n.args[i]);
    }
    out.push_back(')');
    return out;
  }
  case RexKind::Call: {
    const std::string fn = spec.mapScalarFunction(n.text);
    if ((fn == "NOW" || fn == "GETDATE") && n.args.empty())
      return "CURRENT_TIMESTAMP";
    std::string out = fn + "(";
    if (n.distinct && !n.args.empty())
      out += "DISTINCT ";
    for (std::size_t i = 0; i < n.args.size(); ++i) {
      if (i) out += ", ";
      out += rec(n.args[i]);
    }
    out.push_back(')');
    return out;
  }
  case RexKind::Cast:
    if (n.args.size() != 1) return "NULL";
    return "CAST(" + rec(n.args[0]) + " AS " + spec.mapCastType(n.text) + ")";
  case RexKind::InList: {
    if (n.args.size() < 2)
      return policy.supportsBooleanLiterals ? "FALSE" : "(1 = 0)";
    std::string out = "(" + rec(n.args[0]) + " IN (";
    for (std::size_t i = 1; i < n.args.size(); ++i) {
      if (i > 1) out += ", ";
      out += rec(n.args[i]);
    }
    out += "))";
    return out;
  }
  case RexKind::Case: {
    if (n.args.size() < 2) return "NULL";
    const std::size_t pairCount = n.args.size() / 2;
    const bool hasElse = (n.args.size() % 2) == 1;
    std::string out = "CASE";
    for (std::size_t i = 0; i < pairCount; ++i) {
      out += " WHEN " + rec(n.args[i * 2]) + " THEN " + rec(n.args[i * 2 + 1]);
    }
    if (hasElse) out += " ELSE " + rec(n.args.back());
    out += " END";
    return out;
  }
  }
  return "NULL";
}

} // namespace quesail::sql::optimizer
