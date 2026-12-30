// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "lint_internal.hpp"
#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/lint_custom_rules.hpp"
#include "quesail/sql/optimizer/procedural_flow.hpp"
#include "quesail/sql/compiler/number_parse.hpp"
#include "quesail/sql/compiler/quick_fix.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/rel_metadata.hpp"
#include "quesail/sql/optimizer/rex.hpp"
#include "quesail/sql/optimizer/rex_algebra.hpp"
#include "quesail/sql/optimizer/rex_equivalence.hpp"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace quesail::sql::optimizer {
namespace lint_detail {
using namespace compiler;

std::string upperFold(std::string s) {
  for (char &ch : s)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return s;
}

bool validRange(const std::string &source, SourceRange r) { return r.begin < r.end && r.end <= source.size(); }
SourceRange firstTokenRange(const std::vector<Token> &tokens, SourceRange origin) {
  for (const auto &t : tokens) if (t.kind != TokenKind::Comment && t.kind != TokenKind::End && t.range.begin >= origin.begin && t.range.end <= origin.end && t.range.begin < t.range.end) return t.range;
  return origin;
}
std::string sliceSource(const std::string &source, SourceRange r) { return (r.begin >= r.end || r.end > source.size()) ? std::string{} : source.substr(r.begin, r.end - r.begin); }
bool asciiSame(std::string_view a, std::string_view b) { return upperFold(std::string(a)) == upperFold(std::string(b)); }

StatementRexEnv::StatementRexEnv(DialectProfile profile, const ModelProgram &prog, const ModelStatement &stmt,
                                 const std::string &source)
      : policy(optimizerDialectPolicy(profile)) {
    plan.program = prog;
    ctx.dialect = profile;
    for (std::size_t t = 0; t < stmt.tables.size(); ++t) {
      const auto &tbl = stmt.tables[t];
      if (!tbl.definition) continue;
      const std::string qual = !tbl.alias.empty()
          ? tbl.alias : (!tbl.name.empty() ? tbl.name.back() : std::string{});
      for (const auto &col : tbl.definition->columns) {
        inputs.push_back({stmt.id, t, col.name});
        ctx.nonNullInputs.push_back(col.nonNullKnown);
        ctx.inputTypes.push_back(col.sqlType ? col.sqlType->family : TypeFamily::Unknown);
        const std::string disp = (stmt.tables.size() > 1 && !qual.empty())
            ? (qual + "." + col.name) : col.name;
        inputTexts.push_back(disp);
      }
    }
    // Harvest source spelling overrides from written Name expressions inside stmt.
    for (std::size_t i = 1; i < stmt.expressions.size(); ++i) {
      const auto &e = stmt.expressions[i];
      if (e.kind != ModelExprKind::Name || !validRange(source, e.origin)) continue;
      if (e.binding && e.binding->scope == stmt.id && e.binding->table < stmt.tables.size()) {
        const auto &tbl = stmt.tables[e.binding->table];
        if (tbl.definition && e.binding->column < tbl.definition->columns.size()) {
          const auto &colName = tbl.definition->columns[e.binding->column].name;
          for (std::size_t k = 0; k < inputs.size(); ++k) {
            if (inputs[k].table == e.binding->table && inputs[k].name == colName) {
              inputTexts[k] = sliceSource(source, e.origin);
              break;
            }
          }
        }
      }
    }
  }

RexId StatementRexEnv::lowerWithFallback(const ModelStatement &stmt, ExprId id, const std::string &source,
                                         std::size_t depth) {
    if (!id || id >= stmt.expressions.size() || depth > 32) return 0;
    const RexId modelAttempt = arena.lowerModelExpression(plan, {stmt.id, id}, inputs);
    if (modelAttempt && !arena.containsModelRef(modelAttempt)) return modelAttempt;

    const auto &e = stmt.expressions[id];
    auto internFallbackCol = [&](const ModelExpression &ne) -> RexId {
      std::string text = validRange(source, ne.origin) ? sliceSource(source, ne.origin)
                                                       : (ne.name.empty() ? std::string{"col"} : ne.name.back());
      const auto key = upperFold(text);
      auto it = fallbackOrdinals.find(key);
      std::size_t ord = 0;
      if (it == fallbackOrdinals.end()) {
        ord = inputs.size();
        ColumnRef cr{stmt.id, 0, text};
        inputs.push_back(cr);
        inputTexts.push_back(text);
        ctx.nonNullInputs.push_back(false);
        ctx.inputTypes.push_back(plan.program.types.get(ne.sqlType).family);
        fallbackOrdinals.emplace(key, ord);
      } else {
        ord = it->second;
      }
      RexNode n;
      n.kind = RexKind::InputRef;
      n.inputOrdinal = ord;
      n.column = inputs[ord];
      n.sqlType = ne.sqlType;
      n.origin = ne.origin;
      return arena.add(std::move(n));
    };

    switch (e.kind) {
    case ModelExprKind::Name:
      return internFallbackCol(e);
    case ModelExprKind::Number: {
      RexNode n;
      if (const auto v = compiler::parseStrictInt64(e.value)) {
        n.kind = RexKind::Int64;
        n.intValue = *v;
      } else {
        std::size_t parsed = 0;
        const auto dv = compiler::parsePrefixDouble(e.value, parsed);
        if (!dv) return 0;
        n.kind = RexKind::Double;
        n.doubleValue = *dv;
      }
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case ModelExprKind::String: {
      RexNode n;
      n.kind = RexKind::String;
      n.text = e.value;
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case ModelExprKind::Boolean: {
      RexNode n;
      n.kind = RexKind::Boolean;
      n.boolValue = upperFold(e.value) == "TRUE";
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case ModelExprKind::Null: {
      RexNode n;
      n.kind = RexKind::Null;
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case ModelExprKind::Binary: {
      if (e.operands.size() != 2) return 0;
      const RexId lhs = lowerWithFallback(stmt, e.operands[0], source, depth + 1);
      const RexId rhs = lowerWithFallback(stmt, e.operands[1], source, depth + 1);
      if (!lhs || !rhs) return 0;
      const auto op = upperFold(e.value);
      RexNode n;
      if (op == "AND") { n.kind = RexKind::And; n.args = {lhs, rhs}; }
      else if (op == "OR") { n.kind = RexKind::Or; n.args = {lhs, rhs}; }
      else if (op == "=" || op == "<>" || op == "!=" || op == "<" || op == "<=" ||
               op == ">" || op == ">=" || op == "+" || op == "-") {
        n.kind = RexKind::Binary;
        n.text = (op == "!=") ? "<>" : op;
        n.args = {lhs, rhs};
      } else {
        return 0;
      }
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case ModelExprKind::Call: {
      if (e.name.empty() || e.operands.size() != 1) return 0;
      const auto fn = upperFold(e.name.back());
      if (fn != "YEAR" && fn != "ABS" && fn != "LOWER" && fn != "UPPER" && fn != "COALESCE")
        return 0;
      const RexId arg = lowerWithFallback(stmt, e.operands.front(), source, depth + 1);
      if (!arg) return 0;
      if (fn == "YEAR") {
        // Ensure DATE/TIMESTAMP type is marked on InputRef so RexSimplify::simplify can prove YEAR range rewrite.
        const auto &argNode = arena.get(arg);
        if (argNode.kind == RexKind::InputRef && argNode.inputOrdinal < ctx.inputTypes.size() &&
            ctx.inputTypes[argNode.inputOrdinal] == TypeFamily::Unknown) {
          ctx.inputTypes[argNode.inputOrdinal] = TypeFamily::Date;
        }
      }
      RexNode n;
      n.kind = RexKind::Call;
      n.text = fn;
      n.args = {arg};
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    default:
      return 0;
    }
  }

std::string StatementRexEnv::renderRex(RexId id) const {
    return arena.renderSql(
        id, policy,
        [&](std::size_t ord) -> std::string {
          return ord < inputTexts.size() ? inputTexts[ord] : ("col_" + std::to_string(ord));
        },
        {});
  }


bool isComparisonOp(const std::string &op) {
  return op == "=" || op == "<>" || op == "!=" || op == "<" || op == "<=" || op == ">" || op == ">=";
}

void collectExprsInTree(const ModelStatement &stmt, ExprId root, std::vector<ExprId> &out,
                        std::size_t depth) {
  if (!root || root >= stmt.expressions.size() || depth > 64) return;
  out.push_back(root);
  for (const auto child : stmt.expressions[root].operands)
    collectExprsInTree(stmt, child, out, depth + 1);
}

void flattenOrTerms(const ModelStatement &stmt, ExprId id, std::vector<ExprId> &terms, std::size_t depth) {
  if (!id || id >= stmt.expressions.size() || depth > 64) return;
  const auto &e = stmt.expressions[id];
  if (e.kind == ModelExprKind::Binary && upperFold(e.value) == "OR" && e.operands.size() == 2) {
    flattenOrTerms(stmt, e.operands[0], terms, depth + 1);
    flattenOrTerms(stmt, e.operands[1], terms, depth + 1);
    return;
  }
  terms.push_back(id);
}

bool isLiteralLike(ModelExprKind k) {
  return k == ModelExprKind::Number || k == ModelExprKind::String || k == ModelExprKind::Boolean;
}

bool containsNonPureScalarCallOrColumn(const ModelStatement &stmt, ExprId id, std::size_t depth) {
  if (!id || id >= stmt.expressions.size() || depth > 32) return false;
  const auto &e = stmt.expressions[id];
  if (e.kind == ModelExprKind::Name) return true;
  for (const auto c : e.operands)
    if (containsNonPureScalarCallOrColumn(stmt, c, depth + 1)) return true;
  return false;
}

std::optional<SourceRange> findWhereKeywordAndExprRange(const Compilation &comp, SourceRange exprOrigin) {
  for (auto it = comp.tokens.rbegin(); it != comp.tokens.rend(); ++it) {
    if (it->range.end > exprOrigin.begin) continue;
    if (it->kind == TokenKind::Comment) continue;
    if (it->kind == TokenKind::Word && upperFold(it->value) == "WHERE")
      return SourceRange{it->range.begin, exprOrigin.end};
    break;
  }
  return std::nullopt;
}

std::optional<SourceRange> findCteNameToken(const Compilation &comp,
                                            const ModelStatement &stmt,
                                            const ModelStatement::CTE &cte) {
  std::size_t limitEnd = comp.source.text().size();
  if (cte.query >= 1 && cte.query <= comp.model.size()) {
    const auto &cq = comp.model.at(cte.query - 1);
    if (cq.origin.end > cq.origin.begin) limitEnd = std::min(limitEnd, cq.origin.begin);
  }
  for (std::size_t i = 0; i < comp.tokens.size(); ++i) {
    const auto &t = comp.tokens[i];
    if (t.range.end > limitEnd) break;
    if (t.range.begin < stmt.origin.begin || (t.kind != TokenKind::Word && t.kind != TokenKind::Identifier))
      continue;
    if (asciiSame(t.value, cte.name)) {
      for (std::size_t j = i + 1; j < comp.tokens.size(); ++j) {
        if (comp.tokens[j].kind == TokenKind::Comment) continue;
        if ((comp.tokens[j].kind == TokenKind::Symbol && comp.tokens[j].value == "(") ||
            (comp.tokens[j].kind == TokenKind::Word && upperFold(comp.tokens[j].value) == "AS"))
          return t.range;
        break;
      }
    }
  }
  return std::nullopt;
}

std::string lowerFold(std::string s) {
  for (char &ch : s)
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return s;
}

bool isCleanNumericLiteral(std::string_view s) {
  if (s.empty()) return false;
  std::size_t i = 0;
  if (s[i] == '+' || s[i] == '-') ++i;
  if (i >= s.size()) return false;
  bool seenDigit = false, seenDot = false;
  for (; i < s.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (std::isdigit(c)) {
      seenDigit = true;
    } else if (s[i] == '.' && !seenDot) {
      seenDot = true;
    } else {
      return false;
    }
  }
  return seenDigit;
}

std::vector<std::size_t> buildLineStarts(const std::string &source) {
  std::vector<std::size_t> starts = {0};
  for (std::size_t i = 0; i < source.size(); ++i) {
    if (source[i] == '\n') starts.push_back(i + 1);
  }
  return starts;
}

std::size_t lineOfOffset(const std::vector<std::size_t> &starts, std::size_t offset) {
  auto it = std::upper_bound(starts.begin(), starts.end(), offset);
  return it == starts.begin() ? 0 : static_cast<std::size_t>(std::distance(starts.begin(), it) - 1);
}



std::string lowerFoldLocal(std::string s) {
  for (char &ch : s)
    ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
  return s;
}

std::vector<std::string> parseDirectiveRuleTokens(std::string_view args) {
  std::vector<std::string> rules;
  std::size_t i = 0;
  while (i < args.size()) {
    while (i < args.size() && (std::isspace(static_cast<unsigned char>(args[i])) ||
                               args[i] == ',' || args[i] == ':' || args[i] == ';'))
      ++i;
    const std::size_t begin = i;
    while (i < args.size() && !std::isspace(static_cast<unsigned char>(args[i])) &&
           args[i] != ',' && args[i] != ';')
      ++i;
    if (i > begin) {
      std::string tokRule(args.substr(begin, i - begin));
      if (tokRule == "all" || tokRule == "*") {
        rules.clear();
        rules.push_back("*");
        break;
      }
      rules.push_back(std::move(tokRule));
    }
  }
  if (rules.empty()) rules.push_back("*");
  return rules;
}

SuppressionInfo buildSuppressionInfo(const Compilation &comp,
                                     const std::string &source,
                                     const std::vector<std::size_t> &lineStarts) {
  SuppressionInfo info;
  std::unordered_map<std::string, std::size_t> activeBlocks; // rule key -> start offset

  for (const auto &tok : comp.tokens) {
    if (tok.kind != TokenKind::Comment || !validRange(source, tok.range)) continue;
    const std::string raw = sliceSource(source, tok.range);
    const std::string low = lowerFoldLocal(raw);

    auto parseLineDirective = [&](std::string_view marker, bool nextLine) {
      std::size_t pos = low.find(marker);
      while (pos != std::string::npos) {
        std::size_t argPos = pos + marker.size();
        const std::size_t lineEnd = low.find('\n', argPos);
        const std::size_t blockEnd = low.find("*/", argPos);
        const std::size_t limit = std::min(lineEnd == std::string::npos ? low.size() : lineEnd,
                                           blockEnd == std::string::npos ? low.size() : blockEnd);
        const auto rules = parseDirectiveRuleTokens(std::string_view(low).substr(argPos, limit - argPos));
        const std::size_t targetLine = nextLine
            ? lineOfOffset(lineStarts, tok.range.end > 0 ? tok.range.end - 1 : tok.range.begin) + 1
            : lineOfOffset(lineStarts, tok.range.begin);
        auto &set = info.lines[targetLine];
        for (const auto &r : rules) set.insert(r);
        pos = low.find(marker, argPos);
      }
    };

    parseLineDirective("quesail-lint-disable-next-line", true);
    parseLineDirective("quesail-lint-disable-line", false);
    parseLineDirective("quesail-disable-next-line", true);
    parseLineDirective("quesail-disable-line", false);

    // Block directives /* quesail-disable [rules] */ and /* quesail-enable [rules] */
    // (Exclude -line and -next-line already handled above.)
    auto extractBlockArgs = [&](std::size_t afterMarker) -> std::vector<std::string> {
      const std::size_t lineEnd = low.find('\n', afterMarker);
      const std::size_t blockEnd = low.find("*/", afterMarker);
      const std::size_t limit = std::min(lineEnd == std::string::npos ? low.size() : lineEnd,
                                         blockEnd == std::string::npos ? low.size() : blockEnd);
      return parseDirectiveRuleTokens(std::string_view(low).substr(afterMarker, limit - afterMarker));
    };

    for (const std::string_view disMarker : {"quesail-lint-disable", "quesail-disable"}) {
      std::size_t pos = low.find(disMarker);
      while (pos != std::string::npos) {
        const std::size_t endM = pos + disMarker.size();
        const bool isLineVariant =
            low.compare(endM, 5, "-line") == 0 || low.compare(endM, 10, "-next-line") == 0;
        if (!isLineVariant) {
          for (const auto &r : extractBlockArgs(endM)) {
            if (activeBlocks.find(r) == activeBlocks.end()) {
              activeBlocks[r] = tok.range.end;
            }
          }
        }
        pos = low.find(disMarker, endM);
      }
    }

    for (const std::string_view enMarker : {"quesail-lint-enable", "quesail-enable"}) {
      std::size_t pos = low.find(enMarker);
      while (pos != std::string::npos) {
        const std::size_t endM = pos + enMarker.size();
        const auto rules = extractBlockArgs(endM);
        const bool allRules = rules.size() == 1 && rules.front() == "*";
        if (allRules) {
          for (auto it = activeBlocks.begin(); it != activeBlocks.end();) {
            if (it->second <= tok.range.begin) {
              info.blocks.push_back({it->second, tok.range.begin, {it->first}});
            }
            it = activeBlocks.erase(it);
          }
        } else {
          for (const auto &r : rules) {
            const auto it = activeBlocks.find(r);
            if (it != activeBlocks.end()) {
              if (it->second <= tok.range.begin) {
                info.blocks.push_back({it->second, tok.range.begin, {it->first}});
              }
              activeBlocks.erase(it);
            }
          }
        }
        pos = low.find(enMarker, endM);
      }
    }
  }

  for (const auto &[ruleKey, startOff] : activeBlocks) {
    if (startOff <= source.size()) {
      info.blocks.push_back({startOff, source.size(), {ruleKey}});
    }
  }
  return info;
}

DiagnosticSeverity toDiagnosticSeverity(LintSeverity s) {
  switch (s) {
  case LintSeverity::Hint:
    return DiagnosticSeverity::Hint;
  case LintSeverity::Info:
    return DiagnosticSeverity::Info;
  case LintSeverity::Warning:
    return DiagnosticSeverity::Warning;
  case LintSeverity::Error:
    return DiagnosticSeverity::Error;
  case LintSeverity::Off:
  default:
    return DiagnosticSeverity::Warning;
  }
}

TypeFamily resolveExprTypeFamily(const ModelStatement &stmt,
                                 const ModelProgram &prog,
                                 ExprId id) {
  if (!id || id >= stmt.expressions.size()) return TypeFamily::Unknown;
  const auto &e = stmt.expressions[id];
  if (e.binding && e.binding->scope == stmt.id && e.binding->table < stmt.tables.size()) {
    const auto &tbl = stmt.tables[e.binding->table];
    if (tbl.definition && e.binding->column < tbl.definition->columns.size()) {
      const auto &col = tbl.definition->columns[e.binding->column];
      if (col.sqlType && col.sqlType->family != TypeFamily::Unknown)
        return col.sqlType->family;
    }
  }
  if (e.sqlType) {
    const auto f = prog.types.get(e.sqlType).family;
    if (f != TypeFamily::Unknown) return f;
  }
  return TypeFamily::Unknown;
}

bool isKnownAggregateName(std::string_view raw) {
  const std::string u = upperFold(std::string(raw));
  return u == "COUNT" || u == "SUM" || u == "AVG" || u == "MIN" || u == "MAX" ||
         u == "GROUP_CONCAT" || u == "STRING_AGG" || u == "ARRAY_AGG" ||
         u == "JSON_AGG" || u == "JSONB_AGG" || u == "LISTAGG" || u == "ANY_VALUE" ||
         u == "BIT_AND" || u == "BIT_OR" || u == "BOOL_AND" || u == "BOOL_OR" ||
         u == "STDDEV" || u == "STDDEV_POP" || u == "STDDEV_SAMP" ||
         u == "VARIANCE" || u == "VAR_POP" || u == "VAR_SAMP" || u == "MEDIAN" ||
         u == "PERCENTILE_CONT" || u == "PERCENTILE_DISC";
}

void collectUngroupedColumns(const ModelStatement &stmt,
                             ExprId eid,
                             std::vector<ExprId> &out,
                             std::size_t depth) {
  if (!eid || eid >= stmt.expressions.size() || depth > 48) return;
  const auto &e = stmt.expressions[eid];
  if (e.kind == ModelExprKind::Call) {
    if (e.routineKind == RoutineKind::Aggregate ||
        (!e.name.empty() && isKnownAggregateName(e.name.back())))
      return;
  }
  if (e.kind == ModelExprKind::Name) {
    out.push_back(eid);
    return;
  }
  for (const ExprId child : e.operands)
    collectUngroupedColumns(stmt, child, out, depth + 1);
}

std::optional<SourceRange> findCteRemovalRange(const Compilation &comp,
                                               const ModelStatement &stmt,
                                               const std::vector<ModelStatement::CTE> &ctes,
                                               std::size_t cteIdx,
                                               const std::string &source) {
  if (cteIdx >= ctes.size()) return std::nullopt;
  const auto nameRange = findCteNameToken(comp, stmt, ctes[cteIdx]);
  if (!nameRange) return std::nullopt;

  // Locate the token index for nameRange.
  std::size_t nameTokIdx = comp.tokens.size();
  for (std::size_t i = 0; i < comp.tokens.size(); ++i) {
    if (comp.tokens[i].range.begin == nameRange->begin &&
        comp.tokens[i].range.end == nameRange->end) {
      nameTokIdx = i;
      break;
    }
  }
  if (nameTokIdx >= comp.tokens.size()) return std::nullopt;

  // Walk past optional column list (...) and AS, then match balanced body (...).
  std::size_t i = nameTokIdx + 1;
  auto skipComments = [&](std::size_t idx) {
    while (idx < comp.tokens.size() && comp.tokens[idx].kind == TokenKind::Comment) ++idx;
    return idx;
  };
  i = skipComments(i);
  if (i < comp.tokens.size() && comp.tokens[i].kind == TokenKind::Symbol && comp.tokens[i].value == "(") {
    int depth = 1;
    ++i;
    while (i < comp.tokens.size() && depth > 0) {
      if (comp.tokens[i].kind == TokenKind::Symbol) {
        if (comp.tokens[i].value == "(") ++depth;
        else if (comp.tokens[i].value == ")") --depth;
      }
      ++i;
    }
    i = skipComments(i);
  }
  // Find `AS` then body opening `(`.
  while (i < comp.tokens.size() &&
         !(comp.tokens[i].kind == TokenKind::Word && upperFold(comp.tokens[i].value) == "AS")) {
    ++i;
  }
  if (i >= comp.tokens.size()) return std::nullopt;
  ++i;
  while (i < comp.tokens.size() &&
         !(comp.tokens[i].kind == TokenKind::Symbol && comp.tokens[i].value == "(")) {
    ++i;
  }
  if (i >= comp.tokens.size()) return std::nullopt;
  int bodyDepth = 1;
  ++i;
  std::size_t closeTokIdx = comp.tokens.size();
  while (i < comp.tokens.size() && bodyDepth > 0) {
    if (comp.tokens[i].kind == TokenKind::Symbol) {
      if (comp.tokens[i].value == "(") ++bodyDepth;
      else if (comp.tokens[i].value == ")") {
        --bodyDepth;
        if (bodyDepth == 0) {
          closeTokIdx = i;
          break;
        }
      }
    }
    ++i;
  }
  if (closeTokIdx >= comp.tokens.size()) return std::nullopt;

  if (ctes.size() == 1) {
    // Remove `WITH [RECURSIVE] cte AS (...)` plus trailing horizontal whitespace/newline.
    std::size_t beginPos = nameRange->begin;
    for (std::size_t j = nameTokIdx; j > 0;) {
      --j;
      const auto &tk = comp.tokens[j];
      if (tk.kind == TokenKind::Symbol && tk.value == ";") break;
      if (tk.kind == TokenKind::Word && upperFold(tk.value) == "WITH") {
        beginPos = tk.range.begin;
        break;
      }
    }
    std::size_t endPos = comp.tokens[closeTokIdx].range.end;
    while (endPos < source.size() && (source[endPos] == ' ' || source[endPos] == '\t')) ++endPos;
    if (endPos < source.size() && source[endPos] == '\r') ++endPos;
    if (endPos < source.size() && source[endPos] == '\n') ++endPos;
    return SourceRange{beginPos, endPos};
  }

  // Multiple CTEs: remove `cte AS (...), ` if not last, else `, cte AS (...)`.
  if (cteIdx + 1 < ctes.size()) {
    std::size_t j = skipComments(closeTokIdx + 1);
    if (j < comp.tokens.size() && comp.tokens[j].kind == TokenKind::Symbol && comp.tokens[j].value == ",") {
      std::size_t endPos = comp.tokens[j].range.end;
      while (endPos < source.size() && (source[endPos] == ' ' || source[endPos] == '\t' ||
                                        source[endPos] == '\r' || source[endPos] == '\n'))
        ++endPos;
      return SourceRange{nameRange->begin, endPos};
    }
  } else {
    for (std::size_t j = nameTokIdx; j > 0;) {
      --j;
      const auto &tk = comp.tokens[j];
      if (tk.kind == TokenKind::Comment) continue;
      if (tk.kind == TokenKind::Symbol && tk.value == ",") {
        return SourceRange{tk.range.begin, comp.tokens[closeTokIdx].range.end};
      }
      break;
    }
  }
  return std::nullopt;
}

} // namespace lint_detail
} // namespace quesail::sql::optimizer
