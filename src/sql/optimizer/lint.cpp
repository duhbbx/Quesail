#include "quesail/sql/optimizer/lint.hpp"
#include "quesail/sql/optimizer/procedural_flow.hpp"
#include "quesail/sql/compiler/quick_fix.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/optimizer.hpp"
#include "quesail/sql/optimizer/rel_metadata.hpp"
#include "quesail/sql/optimizer/rex.hpp"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <optional>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace quesail::sql::optimizer {
namespace {

using namespace compiler;

std::string upperFold(std::string s) {
  for (char &ch : s)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return s;
}

bool asciiSame(std::string_view a, std::string_view b) {
  return upperFold(std::string(a)) == upperFold(std::string(b));
}

std::string sliceSource(const std::string &source, SourceRange r) {
  if (r.begin >= r.end || r.end > source.size()) return {};
  return source.substr(r.begin, r.end - r.begin);
}

bool validRange(const std::string &source, SourceRange r) {
  return r.begin < r.end && r.end <= source.size();
}

struct StatementRexEnv {
  LogicalPlan plan;
  RexArena arena;
  RexSimplifyContext ctx;
  std::vector<ColumnRef> inputs;
  std::vector<std::string> inputTexts;
  std::unordered_map<std::string, std::size_t> fallbackOrdinals;
  OptimizerDialectPolicy policy;

  StatementRexEnv(DialectProfile profile, const ModelProgram &prog, const ModelStatement &stmt,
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
      if (e.kind != ExprKind::Name || !validRange(source, e.origin)) continue;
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

  // Build RexId either via official lowerModelExpression or lossless syntactic fallback when schema is absent.
  RexId lowerWithFallback(const ModelStatement &stmt, ExprId id, const std::string &source,
                          std::size_t depth = 0) {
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
    case ExprKind::Name:
      return internFallbackCol(e);
    case ExprKind::Number: {
      RexNode n;
      try {
        std::size_t parsed = 0;
        const auto v = std::stoll(e.value, &parsed, 10);
        if (parsed == e.value.size()) {
          n.kind = RexKind::Int64;
          n.intValue = v;
        } else {
          n.kind = RexKind::Double;
          n.doubleValue = std::stod(e.value);
        }
      } catch (...) {
        return 0;
      }
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case ExprKind::String: {
      RexNode n;
      n.kind = RexKind::String;
      n.text = e.value;
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case ExprKind::Boolean: {
      RexNode n;
      n.kind = RexKind::Boolean;
      n.boolValue = upperFold(e.value) == "TRUE";
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case ExprKind::Null: {
      RexNode n;
      n.kind = RexKind::Null;
      n.sqlType = e.sqlType;
      n.origin = e.origin;
      return arena.add(std::move(n));
    }
    case ExprKind::Binary: {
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
    case ExprKind::Call: {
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

  std::string renderRex(RexId id) const {
    return arena.renderSql(
        id, policy,
        [&](std::size_t ord) -> std::string {
          return ord < inputTexts.size() ? inputTexts[ord] : ("col_" + std::to_string(ord));
        },
        [](ExpressionRef) -> std::string { return {}; });
  }
};

bool isComparisonOp(const std::string &op) {
  return op == "=" || op == "<>" || op == "!=" || op == "<" || op == "<=" || op == ">" || op == ">=";
}

void collectExprsInTree(const ModelStatement &stmt, ExprId root, std::vector<ExprId> &out,
                        std::size_t depth = 0) {
  if (!root || root >= stmt.expressions.size() || depth > 64) return;
  out.push_back(root);
  for (const auto child : stmt.expressions[root].operands)
    collectExprsInTree(stmt, child, out, depth + 1);
}

void flattenOrTerms(const ModelStatement &stmt, ExprId id, std::vector<ExprId> &terms, std::size_t depth = 0) {
  if (!id || id >= stmt.expressions.size() || depth > 64) return;
  const auto &e = stmt.expressions[id];
  if (e.kind == ExprKind::Binary && upperFold(e.value) == "OR" && e.operands.size() == 2) {
    flattenOrTerms(stmt, e.operands[0], terms, depth + 1);
    flattenOrTerms(stmt, e.operands[1], terms, depth + 1);
    return;
  }
  terms.push_back(id);
}

bool isLiteralLike(ExprKind k) {
  return k == ExprKind::Number || k == ExprKind::String || k == ExprKind::Boolean;
}

bool containsNonPureScalarCallOrColumn(const ModelStatement &stmt, ExprId id, std::size_t depth = 0) {
  if (!id || id >= stmt.expressions.size() || depth > 32) return false;
  const auto &e = stmt.expressions[id];
  if (e.kind == ExprKind::Name) return true;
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

using SuppressionMap = std::unordered_map<std::size_t, std::unordered_set<std::string>>;

struct SuppressionBlockSpan {
  std::size_t begin = 0;
  std::size_t end = 0;
  std::unordered_set<std::string> rules;
};

struct SuppressionInfo {
  SuppressionMap lines;
  std::vector<SuppressionBlockSpan> blocks;
};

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

std::optional<LintSeverity> parseSeverityString(std::string_view text) {
  const std::string low = lowerFoldLocal(std::string(text));
  if (low == "off" || low == "none" || low == "disabled" || low == "false") return LintSeverity::Off;
  if (low == "hint") return LintSeverity::Hint;
  if (low == "info" || low == "information") return LintSeverity::Info;
  if (low == "warn" || low == "warning") return LintSeverity::Warning;
  if (low == "error" || low == "err") return LintSeverity::Error;
  return std::nullopt;
}

class MiniJsonReader {
public:
  explicit MiniJsonReader(std::string_view src) : src_(src) {}

  bool skipWs() {
    while (pos_ < src_.size() &&
           (src_[pos_] == ' ' || src_[pos_] == '\t' || src_[pos_] == '\r' || src_[pos_] == '\n')) {
      ++pos_;
    }
    return pos_ < src_.size();
  }

  bool eof() {
    skipWs();
    return pos_ >= src_.size();
  }

  bool consume(char ch) {
    if (!skipWs() || src_[pos_] != ch) return false;
    ++pos_;
    return true;
  }

  char peek() {
    return skipWs() ? src_[pos_] : '\0';
  }

  bool readString(std::string &out) {
    if (!consume('"')) return false;
    out.clear();
    while (pos_ < src_.size()) {
      const char c = src_[pos_++];
      if (c == '"') return true;
      if (c == '\\') {
        if (pos_ >= src_.size()) return false;
        const char esc = src_[pos_++];
        switch (esc) {
        case '"': out.push_back('"'); break;
        case '\\': out.push_back('\\'); break;
        case '/': out.push_back('/'); break;
        case 'b': out.push_back('\b'); break;
        case 'f': out.push_back('\f'); break;
        case 'n': out.push_back('\n'); break;
        case 'r': out.push_back('\r'); break;
        case 't': out.push_back('\t'); break;
        default: out.push_back(esc); break;
        }
      } else {
        out.push_back(c);
      }
    }
    return false;
  }

  bool readBool(bool &out) {
    skipWs();
    if (src_.substr(pos_, 4) == "true") {
      pos_ += 4;
      out = true;
      return true;
    }
    if (src_.substr(pos_, 5) == "false") {
      pos_ += 5;
      out = false;
      return true;
    }
    return false;
  }

  bool readUInt(std::size_t &out) {
    if (!skipWs() || !std::isdigit(static_cast<unsigned char>(src_[pos_]))) return false;
    std::size_t v = 0;
    while (pos_ < src_.size() && std::isdigit(static_cast<unsigned char>(src_[pos_]))) {
      const std::size_t d = static_cast<std::size_t>(src_[pos_] - '0');
      if (v > (std::size_t(-1) - d) / 10) return false;
      v = v * 10 + d;
      ++pos_;
    }
    out = v;
    return true;
  }

  bool skipValue(int depth = 0) {
    if (depth > 32) return false;
    const char c = peek();
    if (c == '"') {
      std::string dummy;
      return readString(dummy);
    }
    if (c == 't' || c == 'f') {
      bool b = false;
      return readBool(b);
    }
    if (c == 'n' && src_.substr(pos_, 4) == "null") {
      pos_ += 4;
      return true;
    }
    if (c == '-' || std::isdigit(static_cast<unsigned char>(c))) {
      if (src_[pos_] == '-') ++pos_;
      if (pos_ >= src_.size() || !std::isdigit(static_cast<unsigned char>(src_[pos_]))) return false;
      while (pos_ < src_.size() &&
             (std::isdigit(static_cast<unsigned char>(src_[pos_])) || src_[pos_] == '.' ||
              src_[pos_] == 'e' || src_[pos_] == 'E' || src_[pos_] == '+' || src_[pos_] == '-'))
        ++pos_;
      return true;
    }
    if (c == '[') {
      ++pos_;
      if (consume(']')) return true;
      for (;;) {
        if (!skipValue(depth + 1)) return false;
        if (consume(']')) return true;
        if (!consume(',')) return false;
      }
    }
    if (c == '{') {
      ++pos_;
      if (consume('}')) return true;
      for (;;) {
        std::string k;
        if (!readString(k) || !consume(':') || !skipValue(depth + 1)) return false;
        if (consume('}')) return true;
        if (!consume(',')) return false;
      }
    }
    return false;
  }

private:
  std::string_view src_;
  std::size_t pos_ = 0;
};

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
                             std::size_t depth = 0) {
  if (!eid || eid >= stmt.expressions.size() || depth > 48) return;
  const auto &e = stmt.expressions[eid];
  if (e.kind == ExprKind::Call) {
    if (e.routineKind == RoutineKind::Aggregate ||
        (!e.name.empty() && isKnownAggregateName(e.name.back())))
      return;
  }
  if (e.kind == ExprKind::Name) {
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

} // namespace

std::vector<compiler::Diagnostic> lintSql(compiler::Dialect dialect,
                                          const std::string &source,
                                          const compiler::Compilation &compilation,
                                          const compiler::CatalogSnapshot *catalog,
                                          const compiler::NameResolutionContext &names,
                                          const LintOptions &options) {
  std::vector<Diagnostic> out;
  if (!options.enabled || !compilation.syntaxValid || source.empty()) return out;

  const auto &registry = LintRuleRegistry::instance();
  std::unordered_map<std::string, LintSeverity> normalizedSeverities;
  for (const auto &[k, sev] : options.ruleSeverities) {
    if (const auto ruleDesc = registry.findRule(k)) {
      normalizedSeverities[lowerFold(ruleDesc->id)] = sev;
    } else {
      normalizedSeverities[lowerFold(k)] = sev;
    }
  }
  std::unordered_set<std::string> normalizedDisabled;
  for (const auto &k : options.disabledRules) {
    if (const auto ruleDesc = registry.findRule(k)) {
      normalizedDisabled.insert(lowerFold(ruleDesc->id));
    } else {
      normalizedDisabled.insert(lowerFold(k));
    }
  }

  const auto lineStarts = buildLineStarts(source);
  const auto suppressionInfo = options.respectInlineSuppressions
      ? buildSuppressionInfo(compilation, source, lineStarts)
      : SuppressionInfo{};

  const auto allow = [&](const std::string &ruleId) {
    if (out.size() >= options.maxDiagnostics) return false;
    const std::string lowId = lowerFold(ruleId);
    if (normalizedDisabled.count(lowId) != 0) return false;
    const auto sevIt = normalizedSeverities.find(lowId);
    if (sevIt != normalizedSeverities.end() && sevIt->second == LintSeverity::Off) return false;
    return true;
  };

  std::set<std::string> dedup;
  auto emit = [&](Diagnostic d) {
    if (!allow(d.ruleId)) return;
    if (!validRange(source, d.range)) return;
    const std::string lowId = lowerFold(d.ruleId);
    const auto ruleDesc = registry.findRule(d.ruleId);
    const std::string lowCode = ruleDesc ? lowerFold(ruleDesc->code) : std::string{};

    if (const auto sevIt = normalizedSeverities.find(lowId); sevIt != normalizedSeverities.end()) {
      d.severity = toDiagnosticSeverity(sevIt->second);
    }

    if (options.respectInlineSuppressions) {
      const std::size_t line = lineOfOffset(lineStarts, d.range.begin);
      if (const auto it = suppressionInfo.lines.find(line); it != suppressionInfo.lines.end()) {
        if (it->second.count("*") || it->second.count(lowId) ||
            (!lowCode.empty() && it->second.count(lowCode))) {
          return;
        }
      }
      for (const auto &blk : suppressionInfo.blocks) {
        if (d.range.begin >= blk.begin && d.range.begin < blk.end) {
          if (blk.rules.count("*") || blk.rules.count(lowId) ||
              (!lowCode.empty() && blk.rules.count(lowCode))) {
            return;
          }
        }
      }
    }

    // Attach inline line suppression Quick Fix (appended after domain fixes).
    const std::size_t line = lineOfOffset(lineStarts, d.range.begin);
    std::size_t lineEnd = (line + 1 < lineStarts.size()) ? (lineStarts[line + 1] - 1) : source.size();
    while (lineEnd > lineStarts[line] && source[lineEnd - 1] == '\r') --lineEnd;
    d.quickFixes.push_back(QuickFix{
        "fix.suppress_lint_line",
        "Suppress " + d.ruleId + " on this line",
        false,
        {TextEdit{SourceRange{lineEnd, lineEnd}, " -- quesail-disable-line " + d.ruleId}}});

    const std::string sig = d.ruleId + "|" + std::to_string(d.range.begin) + ":" + std::to_string(d.range.end);
    if (dedup.insert(sig).second) out.push_back(std::move(d));
  };

  // Precompute SELECT * expansions once if needed for lint.select_star.
  std::vector<QuickFix> starFixes;
  if (allow("lint.select_star")) {
    for (auto &qf : computeSqlQuickFixes(dialect, source, compilation, catalog, names)) {
      if (qf.id == "fix.expand_star") starFixes.push_back(std::move(qf));
    }
  }

  for (const auto &stmt : compilation.model.queries) {
    if (out.size() >= options.maxDiagnostics) break;

    // 1. lint.dml_without_where
    if ((stmt.kind == StatementKind::Update || stmt.kind == StatementKind::Delete) && stmt.where == 0) {
      SourceRange r = stmt.origin;
      if (!validRange(source, r)) r = {0, std::min<std::size_t>(source.size(), 6)};
      Diagnostic d{DiagnosticCode::InvalidQueryShape, r,
                   "UPDATE/DELETE statement has no WHERE clause; all rows may be modified",
                   {}, {}, DiagnosticSeverity::Warning, "lint.dml_without_where"};
      emit(std::move(d));
    }

    // 2. lint.select_star
    if (stmt.kind == StatementKind::Select) {
      for (const auto &proj : stmt.projections) {
        if (!proj.expression || proj.expression >= stmt.expressions.size()) continue;
        const auto &e = stmt.expressions[proj.expression];
        if (e.kind == ExprKind::Star && validRange(source, e.origin)) {
          Diagnostic d{DiagnosticCode::InvalidQueryShape, e.origin,
                       "Avoid SELECT * in persistent queries; enumerate explicit columns",
                       {}, {}, DiagnosticSeverity::Hint, "lint.select_star"};
          for (const auto &sf : starFixes) {
            if (!sf.edits.empty() && sf.edits.front().range.begin == e.origin.begin &&
                sf.edits.front().range.end == e.origin.end) {
              d.quickFixes.push_back(sf);
            }
          }
          emit(std::move(d));
        }
      }
    }

    // Prepare StatementRexEnv for RexSimplify-backed predicate checks (#3, #4, #5)
    StatementRexEnv env(compilation.model.sourceProfile(stmt), compilation.model, stmt, source);
    env.ctx.unknownAsFalse = true;

    // 5. lint.constant_filter on WHERE
    if (stmt.where && stmt.where < stmt.expressions.size() && allow("lint.constant_filter")) {
      const auto &wExpr = stmt.expressions[stmt.where];
      if (validRange(source, wExpr.origin)) {
        if (const RexId wRex = env.lowerWithFallback(stmt, stmt.where, source)) {
          const RexId simp = env.arena.simplify(wRex, env.ctx);
          const auto &sn = env.arena.get(simp);
          if (sn.kind == RexKind::Boolean) {
            Diagnostic d{DiagnosticCode::InvalidQueryShape, wExpr.origin,
                         sn.boolValue
                             ? "WHERE predicate always evaluates to TRUE"
                             : "WHERE predicate always evaluates to FALSE (contradictory conditions)",
                         {}, {}, DiagnosticSeverity::Warning, "lint.constant_filter"};
            if (sn.boolValue) {
              if (const auto fullWhere = findWhereKeywordAndExprRange(compilation, wExpr.origin)) {
                // Include leading space if present so deleting leaves clean whitespace.
                SourceRange delRange = *fullWhere;
                if (delRange.begin > 0 && source[delRange.begin - 1] == ' ') --delRange.begin;
                d.quickFixes.push_back({"fix.remove_constant_where", "Remove redundant always-true WHERE clause",
                                        true, {{delRange, ""}}});
              }
            }
            emit(std::move(d));
          }
        }
      }
    }

    // Gather predicates in WHERE, HAVING, and JOIN ON for expression rules (#3, #4, #6, #8).
    std::vector<ExprId> roots;
    if (stmt.where) roots.push_back(stmt.where);
    if (stmt.having) roots.push_back(stmt.having);
    for (const auto &rel : stmt.relations)
      if (rel.condition) roots.push_back(rel.condition);

    for (const ExprId root : roots) {
      std::vector<ExprId> nodes;
      collectExprsInTree(stmt, root, nodes);
      std::unordered_set<ExprId> childOrNodes;
      for (const ExprId nid : nodes) {
        if (nid >= stmt.expressions.size()) continue;
        const auto &ne = stmt.expressions[nid];
        if (ne.kind == ExprKind::Binary && upperFold(ne.value) == "OR" && ne.operands.size() == 2) {
          childOrNodes.insert(ne.operands[0]);
          childOrNodes.insert(ne.operands[1]);
        }
      }
      for (const ExprId eid : nodes) {
        if (eid >= stmt.expressions.size()) continue;
        const auto &e = stmt.expressions[eid];
        if (!validRange(source, e.origin)) continue;

        // 4. lint.or_chain_to_in (3+ equalities chained with OR on same column, simplified via RexArena)
        if (e.kind == ExprKind::Binary && upperFold(e.value) == "OR" &&
            childOrNodes.count(eid) == 0) {
          std::vector<ExprId> orTerms;
          flattenOrTerms(stmt, eid, orTerms);
          if (orTerms.size() >= 3 && allow("lint.or_chain_to_in")) {
            // Check homogeneous `col = lit` on same column and verify via RexArena::simplify -> InList.
            std::string firstCol;
            bool sameCol = true;
            for (const ExprId tid : orTerms) {
              const auto &t = stmt.expressions[tid];
              if (t.kind != ExprKind::Binary || t.value != "=" || t.operands.size() != 2) {
                sameCol = false;
                break;
              }
              const auto &tl = stmt.expressions[t.operands[0]];
              const auto &tr = stmt.expressions[t.operands[1]];
              if (tl.kind != ExprKind::Name || !isLiteralLike(tr.kind)) {
                sameCol = false;
                break;
              }
              const std::string c = upperFold(sliceSource(source, tl.origin));
              if (firstCol.empty()) firstCol = c;
              else if (firstCol != c) { sameCol = false; break; }
            }
            if (sameCol) {
              if (const RexId orRex = env.lowerWithFallback(stmt, eid, source)) {
                const RexId simp = env.arena.simplify(orRex, env.ctx);
                if (env.arena.get(simp).kind == RexKind::InList) {
                  std::string rendered = env.renderRex(simp);
                  if (!rendered.empty()) {
                    Diagnostic d{DiagnosticCode::InvalidQueryShape, e.origin,
                                 "Repeated OR equalities can be simplified to an IN list",
                                 {}, {}, DiagnosticSeverity::Info, "lint.or_chain_to_in"};
                    d.quickFixes.push_back({"fix.or_to_in", "Rewrite OR chain as '" + rendered + "'",
                                            true, {{e.origin, rendered}}});
                    emit(std::move(d));
                  }
                }
              }
            }
          }
        }

        // 3. lint.non_sargable_predicate (arithmetic on column OR YEAR(col) = YYYY, simplified via RexArena)
        if (e.kind == ExprKind::Binary && isComparisonOp(e.value) && e.operands.size() == 2 &&
            allow("lint.non_sargable_predicate")) {
          const auto &lhs = stmt.expressions[e.operands[0]];
          const auto &rhs = stmt.expressions[e.operands[1]];
          const bool arithWrap = lhs.kind == ExprKind::Binary &&
              (lhs.value == "+" || lhs.value == "-") && lhs.operands.size() == 2 &&
              containsNonPureScalarCallOrColumn(stmt, e.operands[0]) && rhs.kind == ExprKind::Number;
          const bool fnWrap = lhs.kind == ExprKind::Call && !lhs.name.empty() &&
              containsNonPureScalarCallOrColumn(stmt, e.operands[0]) && isLiteralLike(rhs.kind);
          if (arithWrap || fnWrap) {
            Diagnostic d{DiagnosticCode::InvalidQueryShape, e.origin,
                         "Predicate wraps column in an expression and may prevent index usage",
                         {}, {}, DiagnosticSeverity::Warning, "lint.non_sargable_predicate"};
            // For arithmetic or YEAR(dt) = YYYY, use RexArena::simplify under dialect policy for rewrite.
            if (const RexId predRex = env.lowerWithFallback(stmt, eid, source)) {
              const auto &pn = env.arena.get(predRex);
              if (pn.kind == RexKind::Binary && pn.args.size() == 2 && arithWrap) {
                // Ensure integer type hint if unbound so simplify rewrites col + k = c -> col = c - k cleanly.
                const auto &ln = env.arena.get(pn.args[0]);
                if (ln.kind == RexKind::Binary && ln.args.size() == 2) {
                  for (const RexId a : ln.args) {
                    const auto &an = env.arena.get(a);
                    if (an.kind == RexKind::InputRef && an.inputOrdinal < env.ctx.inputTypes.size() &&
                        env.ctx.inputTypes[an.inputOrdinal] == TypeFamily::Unknown) {
                      env.ctx.inputTypes[an.inputOrdinal] = TypeFamily::Integer;
                    }
                  }
                }
              }
              const RexId simp = env.arena.simplify(predRex, env.ctx);
              if (!env.arena.structurallyEqual(predRex, simp)) {
                const auto &sn = env.arena.get(simp);
                if (sn.kind == RexKind::Binary || sn.kind == RexKind::And) {
                  std::string rewritten = env.renderRex(simp);
                  if (!rewritten.empty()) {
                    d.quickFixes.push_back({"fix.sargable_predicate", "Rewrite as '" + rewritten + "'",
                                            true, {{e.origin, rewritten}}});
                  }
                }
              }
            }
            emit(std::move(d));
          }
        }

        // 6. lint.null_comparison (`expr = NULL` / `expr != NULL` / `expr <> NULL`)
        if (e.kind == ExprKind::Binary && (e.value == "=" || e.value == "<>" || e.value == "!=") &&
            e.operands.size() == 2 && allow("lint.null_comparison")) {
          const auto &l = stmt.expressions[e.operands[0]];
          const auto &r = stmt.expressions[e.operands[1]];
          const bool rNull = r.kind == ExprKind::Null;
          const bool lNull = l.kind == ExprKind::Null;
          if (rNull || lNull) {
            const auto &targetExpr = rNull ? l : r;
            const bool isEq = e.value == "=";
            const std::string targetSql = sliceSource(source, targetExpr.origin);
            const std::string replacement = targetSql.empty()
                ? std::string{} : (targetSql + (isEq ? " IS NULL" : " IS NOT NULL"));
            Diagnostic d{DiagnosticCode::InvalidQueryShape, e.origin,
                         isEq ? "Comparison with NULL using '=' always evaluates to UNKNOWN; use IS NULL"
                              : "Comparison with NULL using '<>'/'!=' always evaluates to UNKNOWN; use IS NOT NULL",
                         {}, {}, DiagnosticSeverity::Warning, "lint.null_comparison"};
            if (!replacement.empty()) {
              d.quickFixes.push_back({"fix.null_comparison", "Replace with '" + replacement + "'",
                                      true, {{e.origin, replacement}}});
            }
            emit(std::move(d));
          }
        }

        // 8. lint.leading_wildcard_like (`LIKE '%...'` / `ILIKE '%...'`)
        if ((e.kind == ExprKind::Binary &&
             (upperFold(e.value) == "LIKE" || upperFold(e.value) == "ILIKE") &&
             e.operands.size() == 2) ||
            (e.kind == ExprKind::LikeEscape && e.operands.size() >= 2)) {
          const auto &pat = stmt.expressions[e.operands[1]];
          if (pat.kind == ExprKind::String && !pat.value.empty() && pat.value.front() == '%' &&
              validRange(source, pat.origin)) {
            emit({DiagnosticCode::InvalidQueryShape, e.origin,
                  "Leading wildcard '%' in LIKE pattern prevents B-tree index prefix lookup",
                  {}, {}, DiagnosticSeverity::Info, "lint.leading_wildcard_like"});
          }
        }

        // 11. lint.implicit_type_conversion (`str_col = 123` or `int_col = '123'` or `date_col = 20260101`)
        if (e.kind == ExprKind::Binary && isComparisonOp(e.value) && e.operands.size() == 2 &&
            allow("lint.implicit_type_conversion")) {
          const ExprId lId = e.operands[0];
          const ExprId rId = e.operands[1];
          const auto &l = stmt.expressions[lId];
          const auto &r = stmt.expressions[rId];
          const auto checkConv = [&](ExprId colId, const ModelExpression &litExpr) {
            if (colId >= stmt.expressions.size() || stmt.expressions[colId].kind != ExprKind::Name) return;
            if (!validRange(source, litExpr.origin)) return;
            const TypeFamily fam = resolveExprTypeFamily(stmt, compilation.model, colId);
            const bool isStringFam =
                fam == TypeFamily::String || fam == TypeFamily::Character || fam == TypeFamily::VarCharacter;
            const bool isNumericFam =
                fam == TypeFamily::Integer || fam == TypeFamily::Numeric ||
                fam == TypeFamily::Decimal || fam == TypeFamily::Floating;
            const bool isTemporalFam =
                fam == TypeFamily::Date || fam == TypeFamily::Timestamp;
            if (isStringFam && litExpr.kind == ExprKind::Number) {
              const std::string rawLit = sliceSource(source, litExpr.origin);
              Diagnostic d{DiagnosticCode::InvalidQueryShape, e.origin,
                           "Comparing string column with numeric literal causes implicit conversion and may prevent index usage",
                           {}, {}, DiagnosticSeverity::Warning, "lint.implicit_type_conversion"};
              if (!rawLit.empty()) {
                d.quickFixes.push_back({"fix.quote_literal",
                                        "Quote literal as '" + rawLit + "'",
                                        true, {{litExpr.origin, "'" + rawLit + "'"}}});
              }
              emit(std::move(d));
            } else if (isNumericFam && litExpr.kind == ExprKind::String) {
              Diagnostic d{DiagnosticCode::InvalidQueryShape, e.origin,
                           "Comparing numeric column with string literal causes implicit conversion and may prevent index usage",
                           {}, {}, DiagnosticSeverity::Warning, "lint.implicit_type_conversion"};
              if (isCleanNumericLiteral(litExpr.value)) {
                d.quickFixes.push_back({"fix.unquote_numeric_literal",
                                        "Use unquoted numeric literal " + litExpr.value,
                                        true, {{litExpr.origin, litExpr.value}}});
              }
              emit(std::move(d));
            } else if (isTemporalFam && litExpr.kind == ExprKind::Number) {
              emit({DiagnosticCode::InvalidQueryShape, e.origin,
                    "Comparing date/timestamp column with numeric literal causes implicit conversion",
                    {}, {}, DiagnosticSeverity::Warning, "lint.implicit_type_conversion"});
            }
          };
          checkConv(lId, r);
          checkConv(rId, l);
        }
      }
    }

    // 12. lint.index_prefix_mismatch (composite index constrained on non-leading column without leading key in WHERE)
    if (stmt.where && allow("lint.index_prefix_mismatch")) {
      std::vector<ExprId> whereNodes;
      collectExprsInTree(stmt, stmt.where, whereNodes);
      struct ConstrainedCol {
        std::string nameUpper;
        std::string nameOrig;
        SourceRange origin;
      };
      std::unordered_map<std::size_t, std::vector<ConstrainedCol>> constrainedByTable;
      for (const ExprId wid : whereNodes) {
        if (wid >= stmt.expressions.size()) continue;
        const auto &we = stmt.expressions[wid];
        if (!validRange(source, we.origin)) continue;
        ExprId colExprId = 0;
        if (we.kind == ExprKind::Binary && isComparisonOp(we.value) && we.operands.size() == 2) {
          if (stmt.expressions[we.operands[0]].kind == ExprKind::Name) colExprId = we.operands[0];
          else if (stmt.expressions[we.operands[1]].kind == ExprKind::Name) colExprId = we.operands[1];
        } else if ((we.kind == ExprKind::In || we.kind == ExprKind::Between) && !we.operands.empty()) {
          if (stmt.expressions[we.operands[0]].kind == ExprKind::Name) colExprId = we.operands[0];
        }
        if (!colExprId) continue;
        const auto &ce = stmt.expressions[colExprId];
        if (!ce.binding || ce.binding->scope != stmt.id || ce.binding->table >= stmt.tables.size()) continue;
        const auto &tbl = stmt.tables[ce.binding->table];
        if (!tbl.definition || ce.binding->column >= tbl.definition->columns.size()) continue;
        const std::string &cName = tbl.definition->columns[ce.binding->column].name;
        constrainedByTable[ce.binding->table].push_back({upperFold(cName), cName, we.origin});
      }
      for (const auto &[tIdx, cols] : constrainedByTable) {
        const auto &tbl = stmt.tables[tIdx];
        if (!tbl.definition || tbl.definition->indexPrefixes.empty()) continue;
        std::unordered_set<std::string> constrainedSet;
        for (const auto &c : cols) constrainedSet.insert(c.nameUpper);
        std::unordered_set<std::string> warnedCols;
        for (const auto &c : cols) {
          if (!warnedCols.insert(c.nameUpper).second) continue;
          bool hasLeadingIndex = false;
          for (const auto &idx : tbl.definition->indexPrefixes) {
            if (!idx.empty() && asciiSame(idx.front(), c.nameUpper)) {
              hasLeadingIndex = true;
              break;
            }
          }
          if (hasLeadingIndex) continue;
          for (const auto &idx : tbl.definition->indexPrefixes) {
            if (idx.size() < 2) continue;
            if (constrainedSet.count(upperFold(idx.front()))) continue;
            std::size_t foundPos = idx.size();
            for (std::size_t k = 1; k < idx.size(); ++k) {
              if (asciiSame(idx[k], c.nameUpper)) {
                foundPos = k;
                break;
              }
            }
            if (foundPos < idx.size()) {
              std::string idxDesc;
              for (std::size_t k = 0; k < idx.size(); ++k) {
                if (k > 0) idxDesc += ", ";
                idxDesc += idx[k];
              }
              emit({DiagnosticCode::InvalidQueryShape, c.origin,
                    "Column '" + c.nameOrig + "' is at position " + std::to_string(foundPos + 1) +
                        " of composite index (" + idxDesc + "); missing leading column '" +
                        idx.front() + "' may prevent index seek",
                    {}, {}, DiagnosticSeverity::Info, "lint.index_prefix_mismatch"});
              break;
            }
          }
        }
      }
    }

    // 13. lint.deep_offset_pagination (`OFFSET >= 1000`)
    if (stmt.offset && stmt.offset < stmt.expressions.size() && allow("lint.deep_offset_pagination")) {
      const auto &oe = stmt.expressions[stmt.offset];
      if (oe.kind == ExprKind::Number && validRange(source, oe.origin)) {
        const bool allDigits = !oe.value.empty() && std::all_of(oe.value.begin(), oe.value.end(),
            [](unsigned char ch) { return std::isdigit(ch); });
        if (allDigits) {
          const auto offVal = std::strtoull(oe.value.c_str(), nullptr, 10);
          if (offVal >= 1000ULL) {
            emit({DiagnosticCode::InvalidQueryShape, oe.origin,
                  "Large OFFSET (" + oe.value + ") scans and discards skipped rows; consider keyset/cursor pagination",
                  {}, {}, DiagnosticSeverity::Info, "lint.deep_offset_pagination"});
          }
        }
      }
    }

    // 14. lint.group_by_non_aggregated (SELECT projection column / wildcard omitted from GROUP BY)
    if (stmt.kind == StatementKind::Select && !stmt.groupBy.empty() &&
        !stmt.groupByAll && stmt.groupingSets.empty() &&
        allow("lint.group_by_non_aggregated")) {
      struct BindingKey {
        std::size_t table = 0;
        std::size_t col = 0;
        bool operator==(const BindingKey &o) const { return table == o.table && col == o.col; }
      };
      std::vector<BindingKey> groupedBindings;
      std::unordered_set<std::string> groupedQualifiedNames;
      std::unordered_set<std::string> groupedUnqualifiedNames;
      std::unordered_set<std::string> groupedRawTexts;
      bool hasPositionalGroupBy = false;
      for (const ExprId gid : stmt.groupBy) {
        if (!gid || gid >= stmt.expressions.size()) continue;
        const auto &ge = stmt.expressions[gid];
        if (ge.kind == ExprKind::Number && !ge.outputColumn) {
          hasPositionalGroupBy = true;
        }
        if (validRange(source, ge.origin)) {
          const std::string foldedRaw = upperFold(sliceSource(source, ge.origin));
          groupedRawTexts.insert(foldedRaw);
          if (foldedRaw.find('.') != std::string::npos)
            groupedQualifiedNames.insert(foldedRaw);
        }
        if (ge.kind == ExprKind::Name) {
          if (ge.binding && ge.binding->scope == stmt.id)
            groupedBindings.push_back({ge.binding->table, ge.binding->column});
          if (ge.name.size() >= 2) {
            groupedQualifiedNames.insert(upperFold(ge.name[ge.name.size() - 2]) + "." +
                                         upperFold(ge.name.back()));
          } else if (ge.name.size() == 1) {
            groupedUnqualifiedNames.insert(upperFold(ge.name.back()));
          }
        }
      }

      const auto tableQualifierUpper = [&](const ModelTable &tbl) -> std::string {
        if (!tbl.alias.empty()) return upperFold(tbl.alias);
        if (!tbl.name.empty()) return upperFold(tbl.name.back());
        return {};
      };
      const auto tableDisplayQualifier = [&](const ModelTable &tbl) -> std::string {
        if (!tbl.alias.empty()) return tbl.alias;
        if (!tbl.name.empty()) return tbl.name.back();
        return {};
      };
      const auto isTableColGrouped = [&](std::size_t tIdx, std::size_t colIdx,
                                         const std::string &colName) -> bool {
        for (const auto &gb : groupedBindings) {
          if (gb.table == tIdx && gb.col == colIdx)
            return true;
        }
        const auto &tbl = stmt.tables[tIdx];
        const std::string colUp = upperFold(colName);
        const std::string qualUp = tableQualifierUpper(tbl);
        if (!qualUp.empty() && groupedQualifiedNames.count(qualUp + "." + colUp) > 0)
          return true;
        if (stmt.tables.size() == 1 && groupedUnqualifiedNames.count(colUp) > 0)
          return true;
        return false;
      };

      // Tables whose complete primary key is grouped functionally determine all their columns.
      std::unordered_set<std::size_t> pkCoveredTables;
      for (std::size_t tIdx = 0; tIdx < stmt.tables.size(); ++tIdx) {
        const auto &tbl = stmt.tables[tIdx];
        if (!tbl.definition || !tbl.definition->primaryKeyKnown || tbl.definition->primaryKey.empty()) continue;
        bool allPk = true;
        for (const auto &pkCol : tbl.definition->primaryKey) {
          bool matched = false;
          for (std::size_t cIdx = 0; cIdx < tbl.definition->columns.size(); ++cIdx) {
            if (asciiSame(tbl.definition->columns[cIdx].name, pkCol) &&
                isTableColGrouped(tIdx, cIdx, pkCol)) {
              matched = true;
              break;
            }
          }
          if (!matched) { allPk = false; break; }
        }
        if (allPk) pkCoveredTables.insert(tIdx);
      }

      const ExprId lastGroupId = stmt.groupBy.back();
      const bool canAppendGroupBy = lastGroupId && lastGroupId < stmt.expressions.size() &&
                                    validRange(source, stmt.expressions[lastGroupId].origin);
      const std::size_t insertPos = canAppendGroupBy ? stmt.expressions[lastGroupId].origin.end : 0;

      std::vector<std::string> groupByTexts;
      for (const ExprId gid : stmt.groupBy) {
        if (gid && gid < stmt.expressions.size() && validRange(source, stmt.expressions[gid].origin))
          groupByTexts.push_back(sliceSource(source, stmt.expressions[gid].origin));
      }

      for (const auto &proj : stmt.projections) {
        if (!proj.expression || proj.expression >= stmt.expressions.size()) continue;
        const auto &pe = stmt.expressions[proj.expression];
        if (pe.kind == ExprKind::Star && !hasPositionalGroupBy &&
            proj.excludedColumns.empty() && proj.replacements.empty() &&
            !stmt.tables.empty() && validRange(source, pe.origin)) {
          std::vector<std::size_t> targets;
          if (pe.name.empty()) {
            for (std::size_t tIdx = 0; tIdx < stmt.tables.size(); ++tIdx)
              targets.push_back(tIdx);
          } else {
            const std::string qualUp = upperFold(pe.name.back());
            for (std::size_t tIdx = 0; tIdx < stmt.tables.size(); ++tIdx) {
              if (tableQualifierUpper(stmt.tables[tIdx]) == qualUp)
                targets.push_back(tIdx);
            }
          }
          std::vector<std::string> missingCols;
          bool unknownSchemaRisk = false;
          for (const std::size_t tIdx : targets) {
            if (pkCoveredTables.count(tIdx)) continue;
            const auto &tbl = stmt.tables[tIdx];
            if (tbl.definition && !tbl.definition->columns.empty()) {
              const std::string qPrefix =
                  stmt.tables.size() > 1 ? tableDisplayQualifier(tbl) : std::string{};
              for (std::size_t cIdx = 0; cIdx < tbl.definition->columns.size(); ++cIdx) {
                const auto &col = tbl.definition->columns[cIdx];
                if (col.hidden) continue;
                if (!isTableColGrouped(tIdx, cIdx, col.name)) {
                  missingCols.push_back(qPrefix.empty() ? col.name : (qPrefix + "." + col.name));
                }
              }
            } else {
              unknownSchemaRisk = true;
            }
          }
          if (!missingCols.empty() || unknownSchemaRisk) {
            std::string msg;
            if (!missingCols.empty()) {
              msg = "SELECT * with GROUP BY includes ungrouped column(s): ";
              const std::size_t previewCount = std::min<std::size_t>(missingCols.size(), 4);
              for (std::size_t i = 0; i < previewCount; ++i) {
                if (i > 0) msg += ", ";
                msg += missingCols[i];
              }
              if (missingCols.size() > previewCount)
                msg += " (+" + std::to_string(missingCols.size() - previewCount) + " more)";
            } else {
              msg = "SELECT * with GROUP BY may project ungrouped or non-aggregated columns";
            }
            Diagnostic d{DiagnosticCode::InvalidQueryShape, pe.origin, std::move(msg),
                         {}, {}, DiagnosticSeverity::Warning, "lint.group_by_non_aggregated"};
            if (!groupByTexts.empty()) {
              std::string joined;
              for (std::size_t i = 0; i < groupByTexts.size(); ++i) {
                if (i > 0) joined += ", ";
                joined += groupByTexts[i];
              }
              d.quickFixes.push_back({"fix.replace_star_with_group_by",
                                      "Replace '*' with GROUP BY columns",
                                      true, {{pe.origin, std::move(joined)}}});
            }
            emit(std::move(d));
          }
          continue;
        }

        const std::string aliasUp = !proj.alias.empty() ? upperFold(proj.alias) : std::string{};
        if (!aliasUp.empty() &&
            (groupedUnqualifiedNames.count(aliasUp) || groupedRawTexts.count(aliasUp))) {
          continue;
        }
        std::vector<ExprId> ungrouped;
        collectUngroupedColumns(stmt, proj.expression, ungrouped);
        for (const ExprId uid : ungrouped) {
          const auto &ue = stmt.expressions[uid];
          if (!validRange(source, ue.origin) || ue.localSymbol) continue;
          const std::string rawText = sliceSource(source, ue.origin);
          const std::string rawUp = upperFold(rawText);
          if (ue.binding && ue.binding->scope == stmt.id) {
            if (pkCoveredTables.count(ue.binding->table)) continue;
            const bool bound = std::any_of(groupedBindings.begin(), groupedBindings.end(), [&](const BindingKey &k) {
              return k.table == ue.binding->table && k.col == ue.binding->column;
            });
            if (bound) continue;
            if (groupedRawTexts.count(rawUp)) continue;
          } else {
            if (!ue.binding && stmt.tables.empty()) continue;
            if (groupedRawTexts.count(rawUp)) continue;
            if (ue.name.size() >= 2) {
              const std::string qualCol = upperFold(ue.name[ue.name.size() - 2]) + "." +
                                          upperFold(ue.name.back());
              if (groupedQualifiedNames.count(qualCol)) continue;
            } else if (ue.name.size() == 1 && stmt.tables.size() <= 1 &&
                       groupedUnqualifiedNames.count(upperFold(ue.name.back()))) {
              continue;
            }
          }
          Diagnostic d{DiagnosticCode::InvalidQueryShape, ue.origin,
                       "Column '" + rawText + "' is neither aggregated nor listed in GROUP BY",
                       {}, {}, DiagnosticSeverity::Warning, "lint.group_by_non_aggregated"};
          if (canAppendGroupBy && insertPos <= source.size()) {
            d.quickFixes.push_back({"fix.add_to_group_by",
                                    "Add '" + rawText + "' to GROUP BY",
                                    true, {{{insertPos, insertPos}, ", " + rawText}}});
          }
          emit(std::move(d));
        }
      }
    }

    // 7. lint.cross_join_implicit
    for (const auto &rel : stmt.relations) {
      if (rel.left == 0 || rel.right == 0) continue; // Leaf scan
      const bool implicitComma = rel.comma;
      const bool missingJoinCond = rel.join != JoinKind::Cross && !rel.natural &&
                                   rel.usingColumns.empty() && rel.condition == 0;
      if (!implicitComma && !missingJoinCond) continue;
      std::size_t tblIdx = rel.table;
      if (rel.right >= 1 && rel.right <= stmt.relations.size()) {
        const auto &rightRel = stmt.relations[rel.right - 1];
        if (!rightRel.left) tblIdx = rightRel.table;
      }
      SourceRange r = stmt.origin;
      if (tblIdx < stmt.tables.size() && validRange(source, stmt.tables[tblIdx].sourceNameOrigin))
        r = stmt.tables[tblIdx].sourceNameOrigin;
      emit({DiagnosticCode::InvalidQueryShape, r,
            implicitComma
                ? "Implicit comma join produces a Cartesian product; prefer explicit JOIN ... ON"
                : "JOIN clause is missing ON or USING condition",
            {}, {}, DiagnosticSeverity::Warning, "lint.cross_join_implicit"});
    }

    // 9. lint.unused_cte
    if (!stmt.ctes.empty() && allow("lint.unused_cte")) {
      std::set<std::string> referenced;
      for (const auto &other : compilation.model.queries) {
        for (const auto &t : other.tables) {
          if (t.query > 0 && !t.name.empty())
            referenced.insert(upperFold(t.name.back()));
          else if (t.name.size() == 1)
            referenced.insert(upperFold(t.name.front()));
        }
      }
      for (std::size_t cteIdx = 0; cteIdx < stmt.ctes.size(); ++cteIdx) {
        const auto &cte = stmt.ctes[cteIdx];
        if (referenced.count(upperFold(cte.name))) continue;
        if (const auto r = findCteNameToken(compilation, stmt, cte)) {
          Diagnostic d{DiagnosticCode::InvalidQueryShape, *r,
                       "CTE '" + cte.name + "' is defined but never referenced",
                       {}, {}, DiagnosticSeverity::Hint, "lint.unused_cte"};
          if (const auto delRange = findCteRemovalRange(compilation, stmt, stmt.ctes, cteIdx, source)) {
            d.quickFixes.push_back({"fix.remove_unused_cte",
                                    "Remove unused CTE '" + cte.name + "'",
                                    true, {{*delRange, ""}}});
          }
          emit(std::move(d));
        }
      }
    }

    // 10. lint.order_by_ordinal
    if (!stmt.orderBy.empty() && allow("lint.order_by_ordinal")) {
      for (const auto &item : stmt.orderBy) {
        if (!item.expression || item.expression >= stmt.expressions.size()) continue;
        const auto &oe = stmt.expressions[item.expression];
        if (oe.kind != ExprKind::Number || !validRange(source, oe.origin)) continue;
        bool allDigits = !oe.value.empty() && std::all_of(oe.value.begin(), oe.value.end(),
                                                          [](unsigned char c) { return std::isdigit(c); });
        if (!allDigits) continue;
        const std::size_t ord = static_cast<std::size_t>(std::strtoull(oe.value.c_str(), nullptr, 10));
        Diagnostic d{DiagnosticCode::InvalidQueryShape, oe.origin,
                     "ORDER BY ordinal position (" + oe.value + ") is fragile; prefer an explicit column or alias",
                     {}, {}, DiagnosticSeverity::Hint, "lint.order_by_ordinal"};
        if (ord >= 1 && ord <= stmt.projections.size()) {
          const auto &proj = stmt.projections[ord - 1];
          std::string rep;
          if (!proj.alias.empty() && !proj.implicitAlias) {
            rep = proj.alias;
          } else if (proj.expression && proj.expression < stmt.expressions.size()) {
            const auto &pe = stmt.expressions[proj.expression];
            if (pe.kind != ExprKind::Star && validRange(source, pe.origin))
              rep = sliceSource(source, pe.origin);
          }
          if (!rep.empty()) {
            d.quickFixes.push_back({"fix.order_by_ordinal", "Replace ordinal with '" + rep + "'",
                                    true, {{oe.origin, rep}}});
          }
        }
        emit(std::move(d));
      }
    }

    // 11. lint.insert_without_column_list + 12. lint.insert_column_value_mismatch
    if (stmt.kind == StatementKind::Insert && !stmt.rows.empty()) {
      std::shared_ptr<const TableDefinition> targetDef;
      if (stmt.target) {
        if (stmt.target->definition) targetDef = stmt.target->definition;
        else if (catalog && !stmt.target->name.empty()) {
          if (auto found = catalog->findTable(stmt.context, stmt.target->name))
            targetDef = std::make_shared<const TableDefinition>(std::move(*found));
        }
      }
      auto formatLintIdent = [&](const std::string &name) -> std::string {
        if (name.empty()) return name;
        const unsigned char c0 = static_cast<unsigned char>(name.front());
        bool simple = (std::isalpha(c0) || c0 == '_');
        for (std::size_t idx = 1; simple && idx < name.size(); ++idx) {
          const unsigned char ch = static_cast<unsigned char>(name[idx]);
          if (!std::isalnum(ch) && ch != '_') simple = false;
        }
        if (simple) return name;
        if (dialect == Dialect::MySQL || dialect == Dialect::MariaDB || dialect == Dialect::TiDB ||
            dialect == Dialect::SparkSql || dialect == Dialect::GoogleSql)
          return "`" + name + "`";
        if (dialect == Dialect::SQLServer || dialect == Dialect::Access) return "[" + name + "]";
        return "\"" + name + "\"";
      };

      std::size_t visibleTargetCols = 0;
      if (targetDef && targetDef->complete) {
        for (const auto &col : targetDef->columns)
          if (!col.hidden) ++visibleTargetCols;
      }

      if (stmt.columns.empty() && stmt.target && validRange(source, stmt.target->sourceNameOrigin) &&
          allow("lint.insert_without_column_list")) {
        Diagnostic d{DiagnosticCode::InvalidQueryShape, stmt.target->sourceNameOrigin,
                     "INSERT without explicit column list is fragile; specify target columns",
                     {}, {}, DiagnosticSeverity::Hint, "lint.insert_without_column_list"};
        if (targetDef && targetDef->complete && visibleTargetCols > 0) {
          std::string colList = " (";
          bool first = true;
          for (const auto &col : targetDef->columns) {
            if (col.hidden) continue;
            if (!first) colList += ", ";
            first = false;
            colList += formatLintIdent(col.name);
          }
          colList += ")";
          const std::size_t insAt = stmt.target->sourceNameOrigin.end;
          d.quickFixes.push_back({"fix.insert_add_column_list",
                                  "Add explicit column list",
                                  true,
                                  {{{insAt, insAt}, colList}}});
        }
        emit(std::move(d));
      }

      if (allow("lint.insert_column_value_mismatch")) {
        const std::size_t expectedArity = !stmt.columns.empty() ? stmt.columns.size() : visibleTargetCols;
        if (expectedArity > 0) {
          for (const auto &row : stmt.rows) {
            if (row.empty() || row.size() == expectedArity) continue;
            SourceRange rowRange = stmt.origin;
            if (row.front() < stmt.expressions.size() && row.back() < stmt.expressions.size()) {
              const auto r0 = stmt.expressions[row.front()].origin;
              const auto r1 = stmt.expressions[row.back()].origin;
              if (validRange(source, r0) && validRange(source, r1) && r0.begin <= r1.end)
                rowRange = {r0.begin, r1.end};
            }
            emit(Diagnostic{DiagnosticCode::InvalidQueryShape, rowRange,
                            "INSERT VALUES row has " + std::to_string(row.size()) +
                                " value(s), expected " + std::to_string(expectedArity),
                            {}, {}, DiagnosticSeverity::Warning, "lint.insert_column_value_mismatch"});
          }
        }
      }
    }

    // 13. lint.distinct_order_by_mismatch
    if (stmt.kind == StatementKind::Select && stmt.distinct && !stmt.orderBy.empty() &&
        !stmt.projections.empty() && allow("lint.distinct_order_by_mismatch")) {
      bool hasStar = false;
      std::unordered_set<std::string> projKeys;
      auto trimUpper = [&](std::string s) {
        std::size_t b = 0, e = s.size();
        while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
        while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
        return upperFold(s.substr(b, e - b));
      };
      for (const auto &proj : stmt.projections) {
        if (!proj.expression || proj.expression >= stmt.expressions.size()) continue;
        const auto &pe = stmt.expressions[proj.expression];
        if (pe.kind == ExprKind::Star) {
          hasStar = true;
          break;
        }
        if (!proj.alias.empty()) projKeys.insert(upperFold(proj.alias));
        if (pe.kind == ExprKind::Name && !pe.name.empty())
          projKeys.insert(upperFold(pe.name.back()));
        if (validRange(source, pe.origin))
          projKeys.insert(trimUpper(sliceSource(source, pe.origin)));
      }
      if (!hasStar) {
        for (const auto &item : stmt.orderBy) {
          if (!item.expression || item.expression >= stmt.expressions.size()) continue;
          const auto &oe = stmt.expressions[item.expression];
          if (oe.kind == ExprKind::Number) continue;
          bool matched = false;
          if (oe.kind == ExprKind::Name && !oe.name.empty() &&
              projKeys.count(upperFold(oe.name.back())) > 0) {
            matched = true;
          }
          if (!matched && validRange(source, oe.origin) &&
              projKeys.count(trimUpper(sliceSource(source, oe.origin))) > 0) {
            matched = true;
          }
          if (!matched) {
            SourceRange r = validRange(source, oe.origin) ? oe.origin : stmt.origin;
            emit(Diagnostic{DiagnosticCode::InvalidQueryShape, r,
                            "ORDER BY expression is not present in SELECT DISTINCT projection list",
                            {}, {}, DiagnosticSeverity::Warning, "lint.distinct_order_by_mismatch"});
          }
        }
      }
    }

    // 14. lint.duplicate_projection_alias
    if (stmt.kind == StatementKind::Select && stmt.projections.size() >= 2 &&
        allow("lint.duplicate_projection_alias")) {
      std::unordered_set<std::string> seenNames;
      for (const auto &proj : stmt.projections) {
        if (!proj.expression || proj.expression >= stmt.expressions.size()) continue;
        const auto &pe = stmt.expressions[proj.expression];
        if (pe.kind == ExprKind::Star) continue;
        std::string outName;
        if (!proj.alias.empty()) outName = upperFold(proj.alias);
        else if (pe.kind == ExprKind::Name && !pe.name.empty()) outName = upperFold(pe.name.back());
        if (outName.empty()) continue;
        if (!seenNames.insert(outName).second) {
          SourceRange r = validRange(source, pe.origin) ? pe.origin : stmt.origin;
          emit(Diagnostic{DiagnosticCode::InvalidQueryShape, r,
                          "Duplicate output column name '" +
                              (!proj.alias.empty() ? proj.alias : pe.name.back()) + "' in SELECT list",
                          {}, {}, DiagnosticSeverity::Warning, "lint.duplicate_projection_alias"});
        }
      }
    }

    // 15. lint.union_branch_arity_mismatch
    if (stmt.setOperation && stmt.setOperation->left && stmt.setOperation->right &&
        allow("lint.union_branch_arity_mismatch")) {
      const auto leftId = stmt.setOperation->left;
      const auto rightId = stmt.setOperation->right;
      if (leftId >= 1 && leftId <= compilation.model.queries.size() &&
          rightId >= 1 && rightId <= compilation.model.queries.size()) {
        const auto &leftQ = compilation.model.queries[leftId - 1];
        const auto &rightQ = compilation.model.queries[rightId - 1];
        auto explicitArity = [](const ModelStatement &q) -> std::optional<std::size_t> {
          if (q.setOperation || q.valuesQuery || q.projections.empty()) return std::nullopt;
          for (const auto &p : q.projections) {
            if (p.expression && p.expression < q.expressions.size() &&
                q.expressions[p.expression].kind == ExprKind::Star)
              return std::nullopt;
          }
          return q.projections.size();
        };
        const auto lArity = explicitArity(leftQ);
        const auto rArity = explicitArity(rightQ);
        if (lArity && rArity && *lArity != *rArity) {
          SourceRange r = validRange(source, stmt.setOperation->origin)
                              ? stmt.setOperation->origin
                              : (validRange(source, rightQ.origin) ? rightQ.origin : stmt.origin);
          emit(Diagnostic{DiagnosticCode::InvalidQueryShape, r,
                          "Set operation branches return different column counts (" +
                              std::to_string(*lArity) + " vs " + std::to_string(*rArity) + ")",
                          {}, {}, DiagnosticSeverity::Warning, "lint.union_branch_arity_mismatch"});
        }
      }
    }

    // 16. Phase 32 rules (QSQL020 - QSQL040)
    // QSQL020: lint.not_in_subquery
    if (allow("lint.not_in_subquery")) {
      for (std::size_t ei = 1; ei < stmt.expressions.size(); ++ei) {
        const auto &e = stmt.expressions[ei];
        const bool isSubq = e.kind == ExprKind::In &&
                            (e.query != 0 ||
                             (e.operands.size() >= 2 &&
                              stmt.expressions[e.operands[1]].kind == ExprKind::Subquery));
        if (isSubq && upperFold(e.value).find("NOT") != std::string::npos &&
            validRange(source, e.origin)) {
          emit({DiagnosticCode::InvalidQueryShape, e.origin,
                "NOT IN (SELECT ...) returns no rows if the subquery yields NULL; prefer NOT EXISTS",
                {}, {}, DiagnosticSeverity::Warning, "lint.not_in_subquery"});
        }
      }
    }

    // QSQL021: lint.implicit_comma_join
    if (allow("lint.implicit_comma_join") && stmt.tables.size() >= 2 &&
        std::any_of(stmt.relations.begin(), stmt.relations.end(),
                    [](const ModelRelation &r) { return r.comma; })) {
      SourceRange r = validRange(source, stmt.tables[1].sourceNameOrigin)
                          ? stmt.tables[1].sourceNameOrigin : stmt.origin;
      emit({DiagnosticCode::InvalidQueryShape, r,
            "Prefer explicit JOIN ... ON syntax over comma-separated FROM tables",
            {}, {}, DiagnosticSeverity::Info, "lint.implicit_comma_join"});
    }

    // QSQL022: lint.self_comparison
    if (allow("lint.self_comparison")) {
      for (std::size_t ei = 1; ei < stmt.expressions.size(); ++ei) {
        const auto &e = stmt.expressions[ei];
        if (e.kind == ExprKind::Binary &&
            (e.value == "=" || e.value == "<>" || e.value == "!=" || e.value == "<" || e.value == ">") &&
            e.operands.size() == 2) {
          const auto &l = stmt.expressions[e.operands[0]];
          const auto &r = stmt.expressions[e.operands[1]];
          if (l.kind == ExprKind::Name && r.kind == ExprKind::Name && !l.name.empty() &&
              l.name.size() == r.name.size()) {
            bool same = true;
            for (std::size_t k = 0; k < l.name.size(); ++k) {
              if (!asciiSame(l.name[k], r.name[k])) { same = false; break; }
            }
            if (same && validRange(source, e.origin)) {
              emit({DiagnosticCode::InvalidQueryShape, e.origin,
                    "Column compared against itself is always trivially true/false or a typo",
                    {}, {}, DiagnosticSeverity::Warning, "lint.self_comparison"});
            }
          }
        }
      }
    }

    // QSQL023: lint.group_by_ordinal
    if (allow("lint.group_by_ordinal")) {
      for (const ExprId gid : stmt.groupBy) {
        if (gid && gid < stmt.expressions.size() &&
            stmt.expressions[gid].kind == ExprKind::Number &&
            validRange(source, stmt.expressions[gid].origin)) {
          emit({DiagnosticCode::InvalidQueryShape, stmt.expressions[gid].origin,
                "Prefer explicit column names over ordinal positions in GROUP BY",
                {}, {}, DiagnosticSeverity::Info, "lint.group_by_ordinal"});
        }
      }
    }

    // QSQL024: lint.large_in_list (>= 10 items)
    if (allow("lint.large_in_list")) {
      for (std::size_t ei = 1; ei < stmt.expressions.size(); ++ei) {
        const auto &e = stmt.expressions[ei];
        if (e.kind == ExprKind::In && e.query == 0 && e.operands.size() >= 11 &&
            validRange(source, e.origin)) {
          emit({DiagnosticCode::InvalidQueryShape, e.origin,
                "Large IN (...) list with " + std::to_string(e.operands.size() - 1) +
                    " items; consider a JOIN or temporary table",
                {}, {}, DiagnosticSeverity::Info, "lint.large_in_list"});
        }
      }
    }

    // QSQL025: lint.union_without_all
    if (stmt.setOperation && allow("lint.union_without_all")) {
      SourceRange opRange = stmt.setOperation->origin;
      if (validRange(source, opRange)) {
        const std::string up = upperFold(sliceSource(source, opRange));
        if (up.find("UNION") != std::string::npos &&
            up.find("ALL") == std::string::npos &&
            up.find("DISTINCT") == std::string::npos) {
          emit({DiagnosticCode::InvalidQueryShape, opRange,
                "UNION deduplicates rows implicitly; prefer UNION ALL if duplicates are impossible or acceptable",
                {}, {}, DiagnosticSeverity::Hint, "lint.union_without_all"});
        }
      }
    }

    // QSQL026: lint.count_const_literal
    if (allow("lint.count_const_literal")) {
      for (std::size_t ei = 1; ei < stmt.expressions.size(); ++ei) {
        const auto &e = stmt.expressions[ei];
        if (e.kind == ExprKind::Call && !e.distinct && !e.name.empty() &&
            asciiSame(e.name.back(), "COUNT") && e.operands.size() == 1 &&
            e.operands[0] && e.operands[0] < stmt.expressions.size()) {
          const auto &arg = stmt.expressions[e.operands[0]];
          if ((arg.kind == ExprKind::Number || arg.kind == ExprKind::String) &&
              validRange(source, e.origin)) {
            emit({DiagnosticCode::InvalidQueryShape, e.origin,
                  "COUNT(<constant>) behaves identically to COUNT(*); prefer COUNT(*)",
                  {}, {}, DiagnosticSeverity::Hint, "lint.count_const_literal"});
          }
        }
      }
    }

    // QSQL027: lint.unbounded_order_by (subquery/CTE ORDER BY without LIMIT/FETCH)
    if (allow("lint.unbounded_order_by") && !stmt.orderBy.empty() &&
        stmt.limit == 0 && !stmt.offset && stmt.origin.end > stmt.origin.begin) {
      const bool isRoot = std::find(compilation.model.roots.begin(),
                                    compilation.model.roots.end(),
                                    stmt.id) != compilation.model.roots.end();
      if (!isRoot && validRange(source, stmt.orderBy.front().expression
                                            ? stmt.expressions[stmt.orderBy.front().expression].origin
                                            : stmt.origin)) {
        emit({DiagnosticCode::InvalidQueryShape,
              validRange(source, stmt.expressions[stmt.orderBy.front().expression].origin)
                  ? stmt.expressions[stmt.orderBy.front().expression].origin
                  : stmt.origin,
              "ORDER BY in a derived table or CTE without LIMIT/FETCH may be ignored by the optimizer",
              {}, {}, DiagnosticSeverity::Hint, "lint.unbounded_order_by"});
      }
    }

    // QSQL028: lint.missing_table_alias_multi_join
    if (allow("lint.missing_table_alias_multi_join") && stmt.tables.size() >= 2) {
      for (const auto &tbl : stmt.tables) {
        if (!tbl.pseudo && !tbl.query && tbl.alias.empty() &&
            validRange(source, tbl.sourceNameOrigin)) {
          emit({DiagnosticCode::InvalidQueryShape, tbl.sourceNameOrigin,
                "Multi-table query has an unaliased table; add a short alias for clarity",
                {}, {}, DiagnosticSeverity::Hint, "lint.missing_table_alias_multi_join"});
          break;
        }
      }
    }

    // QSQL030: lint.case_without_else
    if (allow("lint.case_without_else")) {
      for (std::size_t ei = 1; ei < stmt.expressions.size(); ++ei) {
        const auto &e = stmt.expressions[ei];
        if (e.kind == ExprKind::Case && validRange(source, e.origin)) {
          bool hasElse = false;
          for (const auto &tk : compilation.tokens) {
            if (tk.range.begin >= e.origin.begin && tk.range.end <= e.origin.end &&
                tk.kind == TokenKind::Word && asciiSame(tk.value, "ELSE")) {
              hasElse = true;
              break;
            }
          }
          if (!hasElse) {
            emit({DiagnosticCode::InvalidQueryShape, e.origin,
                  "CASE expression omits ELSE and implicitly returns NULL on unmatched branches",
                  {}, {}, DiagnosticSeverity::Hint, "lint.case_without_else"});
          }
        }
      }
    }

    // QSQL031: lint.having_without_group_by
    if (allow("lint.having_without_group_by") && stmt.having != 0 &&
        stmt.groupBy.empty() && !stmt.groupByAll &&
        validRange(source, stmt.expressions[stmt.having].origin)) {
      emit({DiagnosticCode::InvalidQueryShape, stmt.expressions[stmt.having].origin,
            "HAVING clause used without GROUP BY; consider moving row filters to WHERE",
            {}, {}, DiagnosticSeverity::Warning, "lint.having_without_group_by"});
    }

    // QSQL032: lint.redundant_distinct_with_group_by
    if (allow("lint.redundant_distinct_with_group_by") && stmt.distinct &&
        (!stmt.groupBy.empty() || stmt.groupByAll)) {
      emit({DiagnosticCode::InvalidQueryShape, stmt.origin,
            "SELECT DISTINCT is usually redundant when GROUP BY already deduplicates groups",
            {}, {}, DiagnosticSeverity::Info, "lint.redundant_distinct_with_group_by"});
    }

    // QSQL033: lint.mixed_order_by_direction
    if (allow("lint.mixed_order_by_direction") && stmt.orderBy.size() >= 2) {
      bool hasDesc = false;
      bool hasOmitted = false;
      for (const auto &ord : stmt.orderBy) {
        if (ord.descending) hasDesc = true;
        else if (!ord.explicitAscending) hasOmitted = true;
      }
      if (hasDesc && hasOmitted && stmt.orderBy.back().expression &&
          validRange(source, stmt.expressions[stmt.orderBy.back().expression].origin)) {
        emit({DiagnosticCode::InvalidQueryShape,
              stmt.expressions[stmt.orderBy.back().expression].origin,
              "ORDER BY mixes explicit DESC with implicit ascending; specify ASC explicitly for clarity",
              {}, {}, DiagnosticSeverity::Hint, "lint.mixed_order_by_direction"});
      }
    }

    // QSQL034: lint.negated_like_pattern
    if (allow("lint.negated_like_pattern")) {
      for (std::size_t ei = 1; ei < stmt.expressions.size(); ++ei) {
        const auto &e = stmt.expressions[ei];
        if ((e.kind == ExprKind::Binary || e.kind == ExprKind::LikeEscape) &&
            upperFold(e.value).find("NOT") != std::string::npos &&
            upperFold(e.value).find("LIKE") != std::string::npos &&
            validRange(source, e.origin)) {
          emit({DiagnosticCode::InvalidQueryShape, e.origin,
                "Negated LIKE prevents index range scans",
                {}, {}, DiagnosticSeverity::Hint, "lint.negated_like_pattern"});
        }
      }
    }

    // QSQL035: lint.empty_string_comparison
    if (allow("lint.empty_string_comparison")) {
      for (std::size_t ei = 1; ei < stmt.expressions.size(); ++ei) {
        const auto &e = stmt.expressions[ei];
        if (e.kind == ExprKind::Binary && (e.value == "=" || e.value == "<>" || e.value == "!=") &&
            e.operands.size() == 2) {
          const auto &l = stmt.expressions[e.operands[0]];
          const auto &r = stmt.expressions[e.operands[1]];
          if (((l.kind == ExprKind::String && l.value.empty()) ||
               (r.kind == ExprKind::String && r.value.empty())) &&
              validRange(source, e.origin)) {
            emit({DiagnosticCode::InvalidQueryShape, e.origin,
                  "Comparing against empty string '' has dialect portability differences (Oracle treats '' as NULL)",
                  {}, {}, DiagnosticSeverity::Info, "lint.empty_string_comparison"});
          }
        }
      }
    }

    // QSQL036: lint.select_for_update_without_where
    if (allow("lint.select_for_update_without_where") && stmt.kind == StatementKind::Select &&
        !stmt.rowLocks.empty() && stmt.where == 0) {
      emit({DiagnosticCode::InvalidQueryShape, stmt.origin,
            "SELECT ... FOR UPDATE/SHARE without WHERE locks all rows in the table",
            {}, {}, DiagnosticSeverity::Warning, "lint.select_for_update_without_where"});
    }

    // QSQL038: lint.delete_all_via_where_true
    if (allow("lint.delete_all_via_where_true") &&
        (stmt.kind == StatementKind::Delete || stmt.kind == StatementKind::Update) &&
        stmt.where != 0) {
      StatementRexEnv env(compilation.model.sourceProfile(stmt), compilation.model, stmt, source);
      if (const RexId whereRex = env.lowerWithFallback(stmt, stmt.where, source)) {
        const RexId simp = env.arena.simplify(whereRex, env.ctx);
        const auto &sn = env.arena.get(simp);
        if (sn.kind == RexKind::Boolean && sn.boolValue) {
          const auto &we = stmt.expressions[stmt.where];
          emit({DiagnosticCode::InvalidQueryShape,
                validRange(source, we.origin) ? we.origin : stmt.origin,
                "UPDATE/DELETE WHERE condition is trivially true and modifies every row",
                {}, {}, DiagnosticSeverity::Warning, "lint.delete_all_via_where_true"});
        }
      }
    }

    // QSQL040: lint.offset_without_order_by
    if (allow("lint.offset_without_order_by") &&
        (stmt.limit != 0 || stmt.offset != 0) && stmt.orderBy.empty() &&
        stmt.kind == StatementKind::Select && !stmt.tables.empty()) {
      const SourceRange r = (stmt.limit && validRange(source, stmt.expressions[stmt.limit].origin))
                                ? stmt.expressions[stmt.limit].origin
                                : stmt.origin;
      emit({DiagnosticCode::InvalidQueryShape, r,
            "LIMIT/OFFSET without ORDER BY yields nondeterministic pagination order",
            {}, {}, DiagnosticSeverity::Info, "lint.offset_without_order_by"});
    }
  }

  // Script-level Phase 32 rules: QSQL029 (deep nesting), QSQL037 (TRUNCATE TABLE), QSQL039 (double parens)
  if (allow("lint.deep_subquery_nesting")) {
    std::unordered_map<QueryId, int> depthCache;
    std::function<int(QueryId, int)> computeDepth = [&](QueryId qid, int seen) -> int {
      if (qid == 0 || qid > compilation.model.queries.size() || seen > 16) return 0;
      if (const auto it = depthCache.find(qid); it != depthCache.end()) return it->second;
      int maxChild = 0;
      const auto &q = compilation.model.queries[qid - 1];
      for (const auto &t : q.tables) {
        if (t.query) maxChild = std::max(maxChild, 1 + computeDepth(t.query, seen + 1));
      }
      for (const auto &e : q.expressions) {
        if (e.query) maxChild = std::max(maxChild, 1 + computeDepth(e.query, seen + 1));
      }
      depthCache[qid] = maxChild;
      return maxChild;
    };
    for (const auto rId : compilation.model.roots) {
      if (rId >= 1 && rId <= compilation.model.queries.size() && computeDepth(rId, 0) >= 3) {
        emit({DiagnosticCode::InvalidQueryShape, compilation.model.queries[rId - 1].origin,
              "Query nests subqueries >= 3 levels deep; consider extracting intermediate CTEs",
              {}, {}, DiagnosticSeverity::Info, "lint.deep_subquery_nesting"});
      }
    }
  }

  if (allow("lint.truncate_table_statement")) {
    for (std::size_t ti = 0; ti + 1 < compilation.tokens.size(); ++ti) {
      const auto &tk = compilation.tokens[ti];
      if (tk.kind == TokenKind::Word && asciiSame(tk.value, "TRUNCATE") &&
          validRange(source, tk.range)) {
        const bool isStmtStart = (ti == 0 || (compilation.tokens[ti - 1].kind == TokenKind::Symbol &&
                                              compilation.tokens[ti - 1].value == ";"));
        if (isStmtStart) {
          emit({DiagnosticCode::InvalidQueryShape, tk.range,
                "TRUNCATE TABLE irreversibly removes all table rows and resets storage",
                {}, {}, DiagnosticSeverity::Info, "lint.truncate_table_statement"});
        }
      }
    }
  }

  if (allow("lint.redundant_parentheses_predicate")) {
    for (std::size_t ti = 0; ti + 3 < compilation.tokens.size(); ++ti) {
      if (compilation.tokens[ti].kind == TokenKind::Symbol && compilation.tokens[ti].value == "(" &&
          compilation.tokens[ti + 1].kind == TokenKind::Symbol && compilation.tokens[ti + 1].value == "(") {
        // Match outer paren and inner paren to check if exact double-wrap `((...))`
        int outerDepth = 1;
        int innerCloseIdx = -1;
        int innerDepth = 1;
        for (std::size_t j = ti + 2; j < compilation.tokens.size() && outerDepth > 0; ++j) {
          const auto &tk = compilation.tokens[j];
          if (tk.kind == TokenKind::Symbol && tk.value == "(") {
            ++outerDepth;
            if (innerCloseIdx < 0) ++innerDepth;
          } else if (tk.kind == TokenKind::Symbol && tk.value == ")") {
            --outerDepth;
            if (innerCloseIdx < 0) {
              --innerDepth;
              if (innerDepth == 0) innerCloseIdx = static_cast<int>(j);
            } else if (outerDepth == 0 && static_cast<int>(j) == innerCloseIdx + 1) {
              const SourceRange r{compilation.tokens[ti].range.begin, tk.range.end};
              if (validRange(source, r)) {
                emit({DiagnosticCode::InvalidQueryShape, r,
                      "Redundant double parentheses '((...))' can be simplified",
                      {}, {}, DiagnosticSeverity::Hint, "lint.redundant_parentheses_predicate"});
              }
            }
          }
        }
      }
    }
  }

  // QSQL041-QSQL044: Procedural CFG / dataflow rules for PL/pgSQL, PL/SQL, T-SQL, MySQL, DMPL
  {
    std::vector<Token> headTokens;
    headTokens.reserve(16);
    for (const auto &tk : compilation.tokens) {
      if (tk.kind == TokenKind::Comment) continue;
      headTokens.push_back(tk);
      if (tk.kind == TokenKind::End || headTokens.size() >= 16) break;
    }
    if (!headTokens.empty() &&
        compiler::isRoutineStart(dialect, headTokens, 0, compilation.options)) {
      for (auto &pd : analyzeProceduralSql(dialect, source, compilation.options, catalog, names, options)) {
        emit(std::move(pd));
      }
    }
  }

  return out;
}

std::optional<std::string> formatColumnLineage(const compiler::ModelStatement &stmt,
                                               std::size_t projectionIndex,
                                               const compiler::ModelProgram &program) {
  if (projectionIndex >= stmt.projections.size()) return std::nullopt;
  const auto plan = buildLogicalPlan(program);
  if (!plan.root || plan.nodes.empty()) return std::nullopt;

  RelId targetRel = plan.root;
  for (std::size_t i = plan.nodes.size(); i > 1;) {
    --i;
    if (plan.nodes[i].query == stmt.id && plan.nodes[i].kind != RelKind::Scan) {
      targetRel = static_cast<RelId>(i);
      break;
    }
  }

  RelMetadataQuery mq(plan);
  const auto *lineage = mq.columnOrigins(targetRel, projectionIndex);
  if (!lineage || lineage->origins.empty()) return std::nullopt;

  std::string out = "source: ";
  for (std::size_t i = 0; i < lineage->origins.size(); ++i) {
    if (i > 0) out += ", ";
    const auto &o = lineage->origins[i];
    if (!o.schema.empty()) out += o.schema + ".";
    if (!o.table.empty()) out += o.table + ".";
    out += o.column;
    if (o.derived) out += " (derived)";
  }
  return out;
}

LintRuleRegistry::LintRuleRegistry() {
  rules_ = {
      {"lint.dml_without_where", "QSQL001", "UPDATE/DELETE without WHERE",
       "Detect UPDATE or DELETE statements lacking a WHERE predicate.",
       LintCategory::Safety, LintSeverity::Warning, false},
      {"lint.select_star", "QSQL002", "Avoid SELECT *",
       "Prefer explicit column projections in persistent SQL queries.",
       LintCategory::Maintainability, LintSeverity::Hint, true},
      {"lint.constant_filter", "QSQL003", "Constant or contradictory filter",
       "Detect WHERE predicates that fold to a constant boolean expression.",
       LintCategory::Correctness, LintSeverity::Warning, true},
      {"lint.or_chain_to_in", "QSQL004", "OR equality chain to IN",
       "Suggest replacing long equality OR chains on one column with IN (...).",
       LintCategory::Style, LintSeverity::Info, true},
      {"lint.non_sargable_predicate", "QSQL005", "Non-SARGable predicate",
       "Detect function calls wrapping indexed columns in WHERE predicates.",
       LintCategory::Performance, LintSeverity::Warning, true},
      {"lint.null_comparison", "QSQL006", "Comparison against NULL",
       "Replace = NULL / <> NULL with IS NULL / IS NOT NULL.",
       LintCategory::Correctness, LintSeverity::Warning, true},
      {"lint.leading_wildcard_like", "QSQL007", "Leading wildcard LIKE",
       "Warn on LIKE '%...' patterns that prevent B-tree index range scans.",
       LintCategory::Performance, LintSeverity::Info, false},
      {"lint.implicit_type_conversion", "QSQL008", "Implicit type conversion",
       "Warn when string columns are compared to unquoted numeric literals.",
       LintCategory::Performance, LintSeverity::Warning, true},
      {"lint.index_prefix_mismatch", "QSQL009", "Index prefix mismatch",
       "Warn when predicates skip leading key columns of catalog indexes.",
       LintCategory::Performance, LintSeverity::Info, false},
      {"lint.deep_offset_pagination", "QSQL010", "Deep OFFSET pagination",
       "Warn when large OFFSET values may cause expensive row skips.",
       LintCategory::Performance, LintSeverity::Info, false},
      {"lint.group_by_non_aggregated", "QSQL011", "Missing GROUP BY column",
       "Warn when non-aggregated SELECT expressions are omitted from GROUP BY.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.cross_join_implicit", "QSQL012", "Implicit Cartesian join",
       "Warn on multi-table joins missing ON or USING join conditions.",
       LintCategory::Safety, LintSeverity::Warning, false},
      {"lint.unused_cte", "QSQL013", "Unused CTE definition",
       "Detect WITH CTEs that are never referenced by downstream queries.",
       LintCategory::Maintainability, LintSeverity::Hint, true},
      {"lint.order_by_ordinal", "QSQL014", "ORDER BY ordinal position",
       "Prefer explicit column names over ordinal integers in ORDER BY.",
       LintCategory::Maintainability, LintSeverity::Hint, false},
      {"lint.insert_without_column_list", "QSQL015", "INSERT without column list",
       "Recommend explicit column lists in INSERT statements.",
       LintCategory::Maintainability, LintSeverity::Hint, true},
      {"lint.insert_column_value_mismatch", "QSQL016", "INSERT column/value arity mismatch",
       "Detect mismatched target column and VALUES tuple counts in INSERT.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.distinct_order_by_mismatch", "QSQL017", "DISTINCT ORDER BY mismatch",
       "Detect ORDER BY expressions outside SELECT DISTINCT output list.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.duplicate_projection_alias", "QSQL018", "Duplicate projection name",
       "Detect duplicate output column names or aliases in SELECT lists.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.union_branch_arity_mismatch", "QSQL019", "Set operation arity mismatch",
       "Detect UNION / INTERSECT / EXCEPT branches returning different column counts.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.not_in_subquery", "QSQL020", "NOT IN nullable subquery hazard",
       "Warn when NOT IN (SELECT ...) can silently evaluate empty on NULL values.",
       LintCategory::Correctness, LintSeverity::Warning, true},
      {"lint.implicit_comma_join", "QSQL021", "Implicit comma join",
       "Prefer explicit JOIN ... ON over comma-separated FROM tables.",
       LintCategory::Style, LintSeverity::Info, true},
      {"lint.self_comparison", "QSQL022", "Self comparison predicate",
       "Detect comparisons comparing a column against itself.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.group_by_ordinal", "QSQL023", "GROUP BY ordinal position",
       "Prefer explicit column names over ordinal integers in GROUP BY.",
       LintCategory::Maintainability, LintSeverity::Info, false},
      {"lint.large_in_list", "QSQL024", "Large IN literal list",
       "Suggest replacing very long IN (...) literal lists with a JOIN or temp table.",
       LintCategory::Performance, LintSeverity::Info, false},
      {"lint.union_without_all", "QSQL025", "UNION without ALL",
       "Suggest UNION ALL when duplicate elimination is unnecessary.",
       LintCategory::Performance, LintSeverity::Hint, false},
      {"lint.count_const_literal", "QSQL026", "COUNT with constant literal",
       "Prefer COUNT(*) over COUNT(1) or constant literals.",
       LintCategory::Style, LintSeverity::Hint, false},
      {"lint.unbounded_order_by", "QSQL027", "Unbounded subquery ORDER BY",
       "Detect ORDER BY inside subqueries/CTEs without LIMIT/FETCH.",
       LintCategory::Performance, LintSeverity::Hint, false},
      {"lint.missing_table_alias_multi_join", "QSQL028", "Unaliased table in multi-table join",
       "Encourage explicit short aliases when joining multiple relations.",
       LintCategory::Style, LintSeverity::Hint, false},
      {"lint.deep_subquery_nesting", "QSQL029", "Deep subquery nesting",
       "Suggest extracting CTEs when subqueries nest >= 3 levels.",
       LintCategory::Maintainability, LintSeverity::Info, false},
      {"lint.case_without_else", "QSQL030", "CASE expression without ELSE",
       "Highlight CASE expressions lacking an explicit ELSE fallback.",
       LintCategory::Maintainability, LintSeverity::Hint, false},
      {"lint.having_without_group_by", "QSQL031", "HAVING without GROUP BY",
       "Warn when HAVING filters are used without GROUP BY.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.redundant_distinct_with_group_by", "QSQL032", "DISTINCT with GROUP BY",
       "Detect redundant SELECT DISTINCT combined with GROUP BY.",
       LintCategory::Performance, LintSeverity::Info, false},
      {"lint.mixed_order_by_direction", "QSQL033", "Mixed ORDER BY directions",
       "Recommend explicit ASC/DESC when mixing sorted directions.",
       LintCategory::Style, LintSeverity::Hint, false},
      {"lint.negated_like_pattern", "QSQL034", "Negated LIKE pattern",
       "Highlight NOT LIKE predicates that bypass index scans.",
       LintCategory::Performance, LintSeverity::Hint, false},
      {"lint.empty_string_comparison", "QSQL035", "Empty string comparison portability",
       "Flag '' comparisons that behave differently on Oracle vs ANSI SQL.",
       LintCategory::Correctness, LintSeverity::Info, false},
      {"lint.select_for_update_without_where", "QSQL036", "SELECT FOR UPDATE without WHERE",
       "Warn on locking scans lacking a WHERE filter.",
       LintCategory::Safety, LintSeverity::Warning, false},
      {"lint.truncate_table_statement", "QSQL037", "Destructive TRUNCATE TABLE",
       "Highlight non-transactional or irreversible TRUNCATE TABLE statements.",
       LintCategory::Safety, LintSeverity::Info, false},
      {"lint.delete_all_via_where_true", "QSQL038", "Trivially true DELETE/UPDATE WHERE",
       "Warn when UPDATE/DELETE uses a constant true WHERE condition such as 1 = 1.",
       LintCategory::Safety, LintSeverity::Warning, false},
      {"lint.redundant_parentheses_predicate", "QSQL039", "Redundant double parentheses",
       "Highlight redundant '((...))' grouping.",
       LintCategory::Style, LintSeverity::Hint, false},
      {"lint.offset_without_order_by", "QSQL040", "LIMIT/OFFSET without ORDER BY",
       "Flag non-deterministic LIMIT/OFFSET pagination lacking ORDER BY.",
       LintCategory::Correctness, LintSeverity::Info, false},
      {"lint.proc_unused_variable", "QSQL041", "Unused procedural local variable",
       "Detect declared procedural local variables that are never read in the routine body.",
       LintCategory::Maintainability, LintSeverity::Hint, false},
      {"lint.proc_uninitialized_variable", "QSQL042", "Read of uninitialized procedural variable",
       "Warn when a procedural local variable without default initializer is read before definite assignment.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.proc_unreachable_code", "QSQL043", "Unreachable procedural statement",
       "Warn on statements appearing after an unconditional RETURN, RAISE, or LEAVE.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.proc_unclosed_cursor", "QSQL044", "Unclosed procedural cursor",
       "Warn when an opened procedural cursor has no matching CLOSE statement.",
       LintCategory::Safety, LintSeverity::Warning, false},
      {"lint.proc_variable_column_shadowing", "QSQL045", "Procedural variable shadows table column",
       "Warn when an unqualified name inside procedural SQL matches both a local variable/parameter and a referenced table column.",
       LintCategory::Correctness, LintSeverity::Warning, false},
      {"lint.proc_select_into_no_handler", "QSQL046", "SELECT INTO without EXCEPTION handler",
       "Highlight Oracle/PLpgSQL SELECT INTO statements that lack an enclosing EXCEPTION handler.",
       LintCategory::Correctness, LintSeverity::Info, false},
      {"lint.proc_commit_in_loop", "QSQL047", "COMMIT inside procedural loop",
       "Warn when COMMIT is executed repeatedly inside a procedural loop.",
       LintCategory::Performance, LintSeverity::Warning, false},
  };
}

LintRuleRegistry &LintRuleRegistry::instance() {
  static LintRuleRegistry registry;
  return registry;
}

std::vector<LintRuleDescriptor> LintRuleRegistry::allRules() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return rules_;
}

std::optional<LintRuleDescriptor> LintRuleRegistry::findRule(std::string_view idOrCode) const {
  const std::string needle = lowerFoldLocal(std::string(idOrCode));
  std::lock_guard<std::mutex> lock(mutex_);
  for (const auto &r : rules_) {
    if (lowerFoldLocal(r.id) == needle || lowerFoldLocal(r.code) == needle) {
      return r;
    }
  }
  return std::nullopt;
}

void LintRuleRegistry::registerRule(LintRuleDescriptor descriptor) {
  std::lock_guard<std::mutex> lock(mutex_);
  const std::string needle = lowerFoldLocal(descriptor.id);
  for (auto &r : rules_) {
    if (lowerFoldLocal(r.id) == needle) {
      r = std::move(descriptor);
      return;
    }
  }
  rules_.push_back(std::move(descriptor));
}

std::optional<LintOptions> LintOptions::parseJsonConfig(std::string_view jsonText,
                                                      std::string *errorOut) {
  auto fail = [&](std::string msg) -> std::optional<LintOptions> {
    if (errorOut) *errorOut = std::move(msg);
    return std::nullopt;
  };

  MiniJsonReader reader(jsonText);
  if (!reader.consume('{')) return fail("expected JSON object for SQL lint config");

  LintOptions opts;
  if (reader.consume('}')) {
    if (!reader.eof()) return fail("unexpected trailing content after JSON object");
    return opts;
  }

  for (;;) {
    std::string key;
    if (!reader.readString(key) || !reader.consume(':')) {
      return fail("expected JSON property name and ':'");
    }
    if (key == "enabled") {
      if (!reader.readBool(opts.enabled)) return fail("'enabled' must be a boolean");
    } else if (key == "respectInlineSuppressions") {
      if (!reader.readBool(opts.respectInlineSuppressions)) {
        return fail("'respectInlineSuppressions' must be a boolean");
      }
    } else if (key == "maxDiagnostics") {
      std::size_t n = 0;
      if (!reader.readUInt(n)) return fail("'maxDiagnostics' must be a non-negative integer");
      opts.maxDiagnostics = n;
    } else if (key == "disabledRules") {
      if (!reader.consume('[')) return fail("'disabledRules' must be a string array");
      if (!reader.consume(']')) {
        for (;;) {
          std::string ruleName;
          if (!reader.readString(ruleName)) return fail("'disabledRules' elements must be strings");
          if (!ruleName.empty()) opts.disabledRules.insert(ruleName);
          if (reader.consume(']')) break;
          if (!reader.consume(',')) return fail("expected ',' or ']' in 'disabledRules'");
        }
      }
    } else if (key == "rules") {
      if (!reader.consume('{')) return fail("'rules' must be a JSON object");
      if (!reader.consume('}')) {
        for (;;) {
          std::string ruleKey, sevStr;
          if (!reader.readString(ruleKey) || !reader.consume(':') || !reader.readString(sevStr)) {
            return fail("'rules' entries must map rule ID/code strings to severity strings");
          }
          const auto sev = parseSeverityString(sevStr);
          if (!sev) return fail("unknown lint severity '" + sevStr + "' for rule '" + ruleKey + "'");
          opts.ruleSeverities[ruleKey] = *sev;
          if (reader.consume('}')) break;
          if (!reader.consume(',')) return fail("expected ',' or '}' in 'rules'");
        }
      }
    } else if (LintRuleRegistry::instance().findRule(key)) {
      std::string sevStr;
      if (!reader.readString(sevStr)) return fail("severity override for '" + key + "' must be a string");
      const auto sev = parseSeverityString(sevStr);
      if (!sev) return fail("unknown lint severity '" + sevStr + "' for rule '" + key + "'");
      opts.ruleSeverities[key] = *sev;
    } else {
      if (!reader.skipValue()) return fail("invalid value for property '" + key + "'");
    }

    if (reader.consume('}')) break;
    if (!reader.consume(',')) return fail("expected ',' or '}' in JSON object");
  }

  if (!reader.eof()) return fail("unexpected trailing content after JSON object");
  return opts;
}

} // namespace quesail::sql::optimizer
