#include "quesail/sql/optimizer/procedural_flow.hpp"
#include "quesail/sql/compiler/procedural_flow_view.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/ir/procedural_ir.hpp"
#include "quesail/sql/optimizer/procedural_advanced_analysis.hpp"
#include "quesail/sql/optimizer/rex.hpp"
#include "quesail/sql/optimizer/rex_algebra.hpp"
#include <algorithm>
#include <cctype>
#include <set>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace quesail::sql::optimizer {
namespace {

using namespace compiler;

std::string lowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    out.push_back(static_cast<char>(std::tolower(c)));
  }
  return out;
}

bool validSpan(std::string_view src, SourceRange r) {
  return r.begin < r.end && r.end <= src.size();
}

std::vector<std::size_t> computeLineStarts(std::string_view source) {
  std::vector<std::size_t> starts{0};
  for (std::size_t i = 0; i < source.size(); ++i) {
    if (source[i] == '\n') starts.push_back(i + 1);
  }
  return starts;
}

std::size_t lineOfByte(const std::vector<std::size_t> &starts, std::size_t offset) {
  auto it = std::upper_bound(starts.begin(), starts.end(), offset);
  if (it == starts.begin()) return 0;
  return static_cast<std::size_t>((it - starts.begin()) - 1);
}

bool startsWithCommitKeyword(std::string_view src, SourceRange range) {
  if (range.begin >= range.end || range.end > src.size()) return false;
  std::size_t p = range.begin;
  while (p < range.end) {
    while (p < range.end && std::isspace(static_cast<unsigned char>(src[p]))) ++p;
    if (p + 1 < range.end && src[p] == '-' && src[p + 1] == '-') {
      p += 2;
      while (p < range.end && src[p] != '\n') ++p;
      continue;
    }
    if (p + 1 < range.end && src[p] == '/' && src[p + 1] == '*') {
      p += 2;
      while (p + 1 < range.end && !(src[p] == '*' && src[p + 1] == '/')) ++p;
      p = (p + 1 < range.end) ? p + 2 : range.end;
      continue;
    }
    break;
  }
  constexpr std::string_view kCommit = "COMMIT";
  if (p + kCommit.size() > range.end) return false;
  for (std::size_t i = 0; i < kCommit.size(); ++i) {
    if (std::toupper(static_cast<unsigned char>(src[p + i])) != kCommit[i]) return false;
  }
  if (p + kCommit.size() < range.end) {
    const unsigned char next = static_cast<unsigned char>(src[p + kCommit.size()]);
    if (std::isalnum(next) || next == '_' || next == '$') return false;
  }
  return true;
}

enum class ProcTokKind {
  Eof, Invalid, Number, String, Ident, LParen, RParen,
  Plus, Minus, Star, Slash, Eq, Neq, Lt, Le, Gt, Ge
};

struct ProcTok {
  ProcTokKind kind = ProcTokKind::Eof;
  std::string text;
};

std::vector<ProcTok> tokenizeProcExpr(std::string_view src) {
  std::vector<ProcTok> out;
  std::size_t i = 0;
  while (i < src.size()) {
    const unsigned char ch = static_cast<unsigned char>(src[i]);
    if (std::isspace(ch)) { ++i; continue; }
    if (src[i] == '-' && i + 1 < src.size() && src[i + 1] == '-') {
      i += 2;
      while (i < src.size() && src[i] != '\n') ++i;
      continue;
    }
    if (src[i] == '/' && i + 1 < src.size() && src[i + 1] == '*') {
      i += 2;
      while (i + 1 < src.size() && !(src[i] == '*' && src[i + 1] == '/')) ++i;
      i = (i + 1 < src.size()) ? i + 2 : src.size();
      continue;
    }
    if (src[i] == '\'') {
      ++i;
      std::string lit;
      bool closed = false;
      while (i < src.size()) {
        if (src[i] == '\'') {
          if (i + 1 < src.size() && src[i + 1] == '\'') {
            lit.push_back('\'');
            i += 2;
            continue;
          }
          ++i;
          closed = true;
          break;
        }
        lit.push_back(src[i++]);
      }
      if (!closed) { out.push_back({ProcTokKind::Invalid, {}}); return out; }
      out.push_back({ProcTokKind::String, std::move(lit)});
      continue;
    }
    if (std::isdigit(ch)) {
      const std::size_t start = i;
      while (i < src.size() && std::isdigit(static_cast<unsigned char>(src[i]))) ++i;
      if (i < src.size() && src[i] == '.') { out.push_back({ProcTokKind::Invalid, {}}); return out; }
      out.push_back({ProcTokKind::Number, std::string(src.substr(start, i - start))});
      continue;
    }
    if (std::isalpha(ch) || ch == '_' || ch == '@') {
      const std::size_t start = i++;
      while (i < src.size()) {
        const unsigned char nc = static_cast<unsigned char>(src[i]);
        if (!std::isalnum(nc) && nc != '_' && nc != '$' && nc != '.') break;
        ++i;
      }
      out.push_back({ProcTokKind::Ident, std::string(src.substr(start, i - start))});
      continue;
    }
    if (src[i] == '(') { out.push_back({ProcTokKind::LParen, "("}); ++i; continue; }
    if (src[i] == ')') { out.push_back({ProcTokKind::RParen, ")"}); ++i; continue; }
    if (src[i] == '+') { out.push_back({ProcTokKind::Plus, "+"}); ++i; continue; }
    if (src[i] == '-') { out.push_back({ProcTokKind::Minus, "-"}); ++i; continue; }
    if (src[i] == '*') { out.push_back({ProcTokKind::Star, "*"}); ++i; continue; }
    if (src[i] == '/') { out.push_back({ProcTokKind::Slash, "/"}); ++i; continue; }
    if (src[i] == '=') { out.push_back({ProcTokKind::Eq, "="}); ++i; continue; }
    if (src[i] == '<') {
      if (i + 1 < src.size() && src[i + 1] == '>') { out.push_back({ProcTokKind::Neq, "<>"}); i += 2; continue; }
      if (i + 1 < src.size() && src[i + 1] == '=') { out.push_back({ProcTokKind::Le, "<="}); i += 2; continue; }
      out.push_back({ProcTokKind::Lt, "<"}); ++i; continue;
    }
    if (src[i] == '>') {
      if (i + 1 < src.size() && src[i + 1] == '=') { out.push_back({ProcTokKind::Ge, ">="}); i += 2; continue; }
      out.push_back({ProcTokKind::Gt, ">"}); ++i; continue;
    }
    if (src[i] == '!' && i + 1 < src.size() && src[i + 1] == '=') {
      out.push_back({ProcTokKind::Neq, "<>"}); i += 2; continue;
    }
    out.push_back({ProcTokKind::Invalid, {}});
    return out;
  }
  out.push_back({ProcTokKind::Eof, {}});
  return out;
}

class ProcRexParser {
public:
  ProcRexParser(const std::vector<ProcTok> &toks, RexArena &arena,
                const std::unordered_map<std::string, RexId> &env)
      : toks_(toks), arena_(arena), env_(env) {}

  RexId parse() {
    const RexId root = parseOr();
    if (!root || peek().kind != ProcTokKind::Eof) return 0;
    return root;
  }

private:
  const std::vector<ProcTok> &toks_;
  RexArena &arena_;
  const std::unordered_map<std::string, RexId> &env_;
  std::size_t pos_ = 0;
  std::unordered_map<std::string, std::size_t> symOrds_;

  const ProcTok &peek() const { return toks_[std::min(pos_, toks_.size() - 1)]; }
  bool isKw(std::string_view kw) const {
    return peek().kind == ProcTokKind::Ident && lowerAscii(peek().text) == kw;
  }

  RexId parseOr(int depth = 0) {
    if (depth > 32) return 0;
    RexId lhs = parseAnd(depth + 1);
    if (!lhs) return 0;
    while (isKw("or")) {
      ++pos_;
      const RexId rhs = parseAnd(depth + 1);
      if (!rhs) return 0;
      RexNode n;
      n.kind = RexKind::Or;
      n.args = {lhs, rhs};
      lhs = arena_.add(std::move(n));
    }
    return lhs;
  }

  RexId parseAnd(int depth) {
    if (depth > 32) return 0;
    RexId lhs = parseNot(depth + 1);
    if (!lhs) return 0;
    while (isKw("and")) {
      ++pos_;
      const RexId rhs = parseNot(depth + 1);
      if (!rhs) return 0;
      RexNode n;
      n.kind = RexKind::And;
      n.args = {lhs, rhs};
      lhs = arena_.add(std::move(n));
    }
    return lhs;
  }

  RexId parseNot(int depth) {
    if (depth > 32) return 0;
    if (isKw("not")) {
      ++pos_;
      const RexId inner = parseNot(depth + 1);
      if (!inner) return 0;
      RexNode n;
      n.kind = RexKind::Not;
      n.text = "NOT";
      n.args = {inner};
      return arena_.add(std::move(n));
    }
    return parseCmp(depth + 1);
  }

  RexId parseCmp(int depth) {
    RexId lhs = parseAdd(depth + 1);
    if (!lhs) return 0;
    if (isKw("is")) {
      ++pos_;
      bool negate = false;
      if (isKw("not")) { negate = true; ++pos_; }
      if (!isKw("null")) return 0;
      ++pos_;
      RexNode n;
      n.kind = negate ? RexKind::IsNotNull : RexKind::IsNull;
      n.args = {lhs};
      return arena_.add(std::move(n));
    }
    const ProcTokKind k = peek().kind;
    if (k == ProcTokKind::Eq || k == ProcTokKind::Neq || k == ProcTokKind::Lt ||
        k == ProcTokKind::Le || k == ProcTokKind::Gt || k == ProcTokKind::Ge) {
      const std::string op = peek().text;
      ++pos_;
      const RexId rhs = parseAdd(depth + 1);
      if (!rhs) return 0;
      return makeBinaryNode(arena_, op, lhs, rhs);
    }
    return lhs;
  }

  RexId parseAdd(int depth) {
    RexId lhs = parseMul(depth + 1);
    if (!lhs) return 0;
    while (peek().kind == ProcTokKind::Plus || peek().kind == ProcTokKind::Minus) {
      const std::string op = peek().text;
      ++pos_;
      const RexId rhs = parseMul(depth + 1);
      if (!rhs) return 0;
      lhs = makeBinaryNode(arena_, op, lhs, rhs);
    }
    return lhs;
  }

  RexId parseMul(int depth) {
    RexId lhs = parsePrimary(depth + 1);
    if (!lhs) return 0;
    while (peek().kind == ProcTokKind::Star || peek().kind == ProcTokKind::Slash) {
      const std::string op = peek().text;
      ++pos_;
      const RexId rhs = parsePrimary(depth + 1);
      if (!rhs) return 0;
      lhs = makeBinaryNode(arena_, op, lhs, rhs);
    }
    return lhs;
  }

  RexId parsePrimary(int depth) {
    if (depth > 32) return 0;
    const ProcTok &t = peek();
    if (t.kind == ProcTokKind::Minus || t.kind == ProcTokKind::Plus) {
      const std::string op = t.text;
      ++pos_;
      const RexId inner = parsePrimary(depth + 1);
      if (!inner) return 0;
      RexNode n;
      n.kind = RexKind::Unary;
      n.text = op;
      n.args = {inner};
      return arena_.add(std::move(n));
    }
    if (t.kind == ProcTokKind::LParen) {
      ++pos_;
      const RexId inner = parseOr(depth + 1);
      if (!inner || peek().kind != ProcTokKind::RParen) return 0;
      ++pos_;
      return inner;
    }
    if (t.kind == ProcTokKind::Number) {
      ++pos_;
      try {
        std::size_t p = 0;
        const long long v = std::stoll(t.text, &p, 10);
        if (p == t.text.size()) return makeIntNode(arena_, static_cast<std::int64_t>(v));
      } catch (...) {
      }
      return 0;
    }
    if (t.kind == ProcTokKind::String) {
      ++pos_;
      RexNode n; n.kind = RexKind::String; n.text = t.text;
      return arena_.add(std::move(n));
    }
    if (t.kind == ProcTokKind::Ident) {
      const std::string low = lowerAscii(t.text);
      ++pos_;
      if (peek().kind == ProcTokKind::LParen) return 0; // Do not guess arbitrary functions
      if (low == "true" || low == "false") { RexNode n; n.kind = RexKind::Boolean; n.boolValue = (low == "true"); return arena_.add(std::move(n)); }
      if (low == "null") { RexNode n; n.kind = RexKind::Null; return arena_.add(std::move(n)); }
      auto it = env_.find(low);
      if (it != env_.end() && it->second != 0) return it->second;
      auto [ordIt, inserted] = symOrds_.emplace(low, symOrds_.size());
      (void)inserted;
      RexNode n;
      n.kind = RexKind::InputRef;
      n.inputOrdinal = ordIt->second;
      return arena_.add(std::move(n));
    }
    return 0;
  }
};

std::string_view stripAssignPrefix(std::string_view s) {
  auto trim = [](std::string_view v) {
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.front()))) v.remove_prefix(1);
    while (!v.empty() && std::isspace(static_cast<unsigned char>(v.back()))) v.remove_suffix(1);
    return v;
  };
  s = trim(s);
  if (s.size() >= 2 && s[0] == ':' && s[1] == '=') return trim(s.substr(2));
  if (!s.empty() && s[0] == '=') return trim(s.substr(1));
  if (s.size() >= 7) {
    std::string head(s.substr(0, 7));
    if (lowerAscii(head) == "default" &&
        (s.size() == 7 || std::isspace(static_cast<unsigned char>(s[7]))))
      return trim(s.substr(7));
  }
  return s;
}

bool isScalarRexConst(const RexArena &arena, RexId id) {
  if (id == 0 || id >= arena.nodes.size()) return false;
  const RexKind k = arena.get(id).kind;
  return k == RexKind::Int64 || k == RexKind::Boolean ||
         k == RexKind::String || k == RexKind::Null;
}

RexId evalProcExprSpan(std::string_view spanText, RexArena &arena,
                       const std::unordered_map<std::string, RexId> &envByName) {
  const std::string_view cleaned = stripAssignPrefix(spanText);
  if (cleaned.empty()) return 0;
  const auto toks = tokenizeProcExpr(cleaned);
  if (toks.empty() || toks.back().kind != ProcTokKind::Eof) return 0;
  ProcRexParser parser(toks, arena, envByName);
  const RexId root = parser.parse();
  if (!root) return 0;
  RexSimplifyContext ctx;
  ctx.unknownAsFalse = false;
  const RexId s1 = arena.simplify(root, ctx);
  return simplifyThreeValuedLogic(arena, s1, ctx);
}

struct FlowContext {
  const RoutineCompilation &rc;
  const ProceduralFlowProgram &flow;
  std::string_view source;
  std::size_t symCount = 0;
  int loopDepth = 0;
  int enclosingHandlerDepth = 0;
  std::unordered_map<std::string, ProceduralSymbolId> localVarAndParamByLower;
  std::vector<bool> usedSymbols;
  std::vector<bool> uninitReported;
  std::set<std::string> dedup;
  std::set<ProceduralCursorId> openedCursors;
  std::set<ProceduralCursorId> closedCursors;
  std::unordered_map<ProceduralCursorId, SourceRange> firstOpenOrigin;
  std::vector<Diagnostic> diagnostics;
  RexArena rexArena;
  std::unordered_map<ProceduralSymbolId, RexId> constEnv;

  FlowContext(const RoutineCompilation &r, const ProceduralFlowProgram &f, std::string_view s)
      : rc(r),
        flow(f),
        source(s),
        symCount(f.symbols.size()),
        usedSymbols(symCount, false),
        uninitReported(symCount, false) {
    for (std::size_t i = 1; i < flow.symbols.size(); ++i) {
      const auto &sym = flow.symbols[i];
      if (sym.name.empty()) continue;
      if (sym.isLocalVarOrParam) {
        localVarAndParamByLower.emplace(lowerAscii(sym.name), static_cast<ProceduralSymbolId>(i));
      }
      if (sym.isTrackedLocalVar && validSpan(source, sym.initializer)) {
        const auto envMap = namedConstEnv();
        const RexId val = evalProcExprSpan(
            source.substr(sym.initializer.begin, sym.initializer.end - sym.initializer.begin),
            rexArena, envMap);
        if (isScalarRexConst(rexArena, val))
          constEnv[static_cast<ProceduralSymbolId>(i)] = val;
      }
    }
  }

  std::unordered_map<std::string, RexId> namedConstEnv() const {
    std::unordered_map<std::string, RexId> out;
    for (const auto &kv : constEnv) {
      if (kv.first > 0 && kv.first < symCount && !flow.symbols[kv.first].name.empty())
        out.emplace(lowerAscii(flow.symbols[kv.first].name), kv.second);
    }
    return out;
  }

  static std::unordered_map<ProceduralSymbolId, RexId> intersectConstEnv(
      const std::unordered_map<ProceduralSymbolId, RexId> &a,
      const std::unordered_map<ProceduralSymbolId, RexId> &b) {
    std::unordered_map<ProceduralSymbolId, RexId> out;
    for (const auto &kv : a) {
      auto it = b.find(kv.first);
      if (it != b.end() && it->second == kv.second) out.emplace(kv.first, kv.second);
    }
    return out;
  }

  void updateConstForNodeWrites(const ProceduralFlowNode &node) {
    if (node.isPlainAssign && validSpan(source, node.expression)) {
      const auto envMap = namedConstEnv();
      const RexId val = evalProcExprSpan(
          source.substr(node.expression.begin, node.expression.end - node.expression.begin),
          rexArena, envMap);
      if (isScalarRexConst(rexArena, val)) {
        constEnv[node.target] = val;
      } else {
        constEnv.erase(node.target);
      }
      return;
    }
    for (const auto sid : node.constEraseTargets) constEnv.erase(sid);
  }

  void markUsed(ProceduralSymbolId id) {
    if (id > 0 && id < symCount) usedSymbols[id] = true;
  }

  void emitDiag(DiagnosticSeverity sev, SourceRange range, std::string msg, std::string ruleId,
                std::vector<QuickFix> quickFixes = {}) {
    if (!validSpan(source, range)) {
      if (flow.origin.begin < flow.origin.end && flow.origin.end <= source.size()) {
        range = flow.origin;
      } else {
        return;
      }
    }
    const std::string key = ruleId + "|" + std::to_string(range.begin) + ":" +
                            std::to_string(range.end) + "|" + msg;
    if (dedup.insert(key).second) {
      Diagnostic d{DiagnosticCode::InvalidQueryShape, range, std::move(msg),
                   {}, {}, sev, std::move(ruleId)};
      d.quickFixes = std::move(quickFixes);
      diagnostics.push_back(std::move(d));
    }
  }

  void inspectExprReads(std::uint32_t nodeId, std::vector<bool> &initState,
                        bool checkUninitialized) {
    if (nodeId == 0 || nodeId >= rc.model.nodes.size()) return;
    const auto &mNode = rc.model.nodes[nodeId];
    for (const auto &stmt : mNode.code.queries) {
      std::vector<bool> skipReturning(stmt.expressions.size(), false);
      auto work = stmt.returningInto;
      while (!work.empty()) {
        const auto eid = work.back();
        work.pop_back();
        if (!eid || eid >= stmt.expressions.size() || skipReturning[eid]) continue;
        skipReturning[eid] = true;
        const auto &ex = stmt.expressions[eid];
        work.insert(work.end(), ex.operands.begin(), ex.operands.end());
      }
      for (std::size_t eid = 1; eid < stmt.expressions.size(); ++eid) {
        if (skipReturning[eid]) continue;
        const auto &ex = stmt.expressions[eid];
        if (ex.localSymbol > 0 && ex.localSymbol < symCount) {
          const auto symId = ex.localSymbol;
          markUsed(symId);
          if (checkUninitialized && !initState[symId] && !uninitReported[symId] &&
              flow.symbols[symId].isTrackedLocalVar) {
            uninitReported[symId] = true;
            emitDiag(DiagnosticSeverity::Warning,
                     validSpan(source, ex.origin) ? ex.origin : mNode.syntax.origin,
                     "Procedural variable '" + flow.symbols[symId].name +
                         "' may be read before initialization",
                     "lint.proc_uninitialized_variable");
          }
        }
      }
    }
    if (checkUninitialized) {
      for (const auto &stmt : mNode.code.queries) {
        for (const auto eid : stmt.returningInto) {
          if (eid > 0 && eid < stmt.expressions.size()) {
            const auto sid = stmt.expressions[eid].localSymbol;
            if (sid > 0 && sid < symCount) initState[sid] = true;
          }
        }
      }
    }
  }

  void applyWrites(const ProceduralFlowNode &node, std::vector<bool> &initState) {
    for (const auto sid : node.readTargets) markUsed(sid);
    for (const auto sid : node.initTargets) {
      if (sid > 0 && sid < symCount) initState[sid] = true;
    }
  }

  std::vector<bool> intersectStates(const std::vector<bool> &a, const std::vector<bool> &b) const {
    std::vector<bool> out(symCount, false);
    for (std::size_t i = 0; i < symCount; ++i) {
      out[i] = a[i] && b[i];
    }
    return out;
  }

  bool walkNode(std::uint32_t nodeId, std::vector<bool> &initState, int depth = 0) {
    if (nodeId == 0 || nodeId >= flow.nodes.size() || depth > 64) return false;
    const auto &node = flow.nodes[nodeId];

    switch (node.kind) {
    case ProceduralFlowNodeKind::Block: {
      bool terminated = false;
      bool emittedUnreach = false;
      const bool hasBlockHandlers = !node.handlers.empty();
      if (hasBlockHandlers) ++enclosingHandlerDepth;
      for (const auto childId : node.children) {
        if (childId >= flow.nodes.size()) continue;
        const auto &child = flow.nodes[childId];
        if (terminated && !emittedUnreach && child.kind != ProceduralFlowNodeKind::Null &&
            validSpan(source, child.origin)) {
          emittedUnreach = true;
          emitDiag(DiagnosticSeverity::Warning, child.origin,
                   "Unreachable statement after unconditional control transfer",
                   "lint.proc_unreachable_code");
        }
        const bool childTerm = walkNode(childId, initState, depth + 1);
        if (childTerm) terminated = true;
      }
      if (hasBlockHandlers) --enclosingHandlerDepth;
      for (const auto hId : node.handlers) {
        std::vector<bool> hInit = initState;
        walkNode(hId, hInit, depth + 1);
      }
      return terminated;
    }

    case ProceduralFlowNodeKind::If: {
      inspectExprReads(nodeId, initState, /*checkUninitialized=*/true);

      std::optional<bool> foldedCond;
      if (validSpan(source, node.expression)) {
        const auto envMap = namedConstEnv();
        const RexId condRex = evalProcExprSpan(
            source.substr(node.expression.begin, node.expression.end - node.expression.begin),
            rexArena, envMap);
        if (condRex != 0 && rexArena.get(condRex).kind == RexKind::Boolean) {
          foldedCond = rexArena.get(condRex).boolValue;
          emitDiag(DiagnosticSeverity::Warning, node.expression,
                   *foldedCond ? "Procedural condition always evaluates to TRUE"
                               : "Procedural condition always evaluates to FALSE",
                   "lint.proc_constant_condition");
        }
      }

      const auto savedConst = constEnv;
      std::vector<bool> thenInit = initState;
      bool thenTerm = false;
      bool emittedThenUnreach = false;
      for (const auto childId : node.children) {
        if (childId >= flow.nodes.size()) continue;
        const auto &child = flow.nodes[childId];
        if (((foldedCond && !*foldedCond) || thenTerm) && !emittedThenUnreach &&
            child.kind != ProceduralFlowNodeKind::Null && validSpan(source, child.origin)) {
          emittedThenUnreach = true;
          emitDiag(DiagnosticSeverity::Warning, child.origin,
                   (foldedCond && !*foldedCond)
                       ? "Unreachable THEN branch: procedural condition always evaluates to FALSE"
                       : "Unreachable statement after unconditional control transfer",
                   "lint.proc_unreachable_code");
        }
        if (walkNode(childId, thenInit, depth + 1)) thenTerm = true;
      }
      auto thenConst = constEnv;

      constEnv = savedConst;
      std::vector<bool> elseInit = initState;
      bool elseTerm = false;
      bool emittedElseUnreach = false;
      for (const auto childId : node.otherwise) {
        if (childId >= flow.nodes.size()) continue;
        const auto &child = flow.nodes[childId];
        if (((foldedCond && *foldedCond) || elseTerm) && !emittedElseUnreach &&
            child.kind != ProceduralFlowNodeKind::Null && validSpan(source, child.origin)) {
          emittedElseUnreach = true;
          emitDiag(DiagnosticSeverity::Warning, child.origin,
                   (foldedCond && *foldedCond)
                       ? "Unreachable ELSE branch: preceding condition always evaluates to TRUE"
                       : "Unreachable statement after unconditional control transfer",
                   "lint.proc_unreachable_code");
        }
        if (walkNode(childId, elseInit, depth + 1)) elseTerm = true;
      }
      auto elseConst = constEnv;

      const bool hasElseBranch = node.hasElse || !node.otherwise.empty();
      if (thenTerm && elseTerm && hasElseBranch) return true;
      if (thenTerm && hasElseBranch) {
        initState = std::move(elseInit);
        constEnv = std::move(elseConst);
      } else if (elseTerm && hasElseBranch) {
        initState = std::move(thenInit);
        constEnv = std::move(thenConst);
      } else if (hasElseBranch) {
        initState = intersectStates(thenInit, elseInit);
        constEnv = intersectConstEnv(thenConst, elseConst);
      } else {
        constEnv = intersectConstEnv(thenConst, savedConst);
      }
      return false;
    }

    case ProceduralFlowNodeKind::Case: {
      inspectExprReads(nodeId, initState, /*checkUninitialized=*/true);
      std::vector<bool> joined;
      bool haveNonTermBranch = false;
      bool allTerm = node.hasElse && !node.children.empty();
      for (const auto branchId : node.children) {
        if (branchId >= flow.nodes.size()) continue;
        std::vector<bool> bInit = initState;
        const bool bTerm = walkNode(branchId, bInit, depth + 1);
        if (!bTerm) {
          allTerm = false;
          joined = haveNonTermBranch ? intersectStates(joined, bInit) : std::move(bInit);
          haveNonTermBranch = true;
        }
      }
      if (!node.otherwise.empty()) {
        std::vector<bool> elseInit = initState;
        bool elseTerm = false;
        for (const auto childId : node.otherwise) {
          if (walkNode(childId, elseInit, depth + 1)) elseTerm = true;
        }
        if (!elseTerm) {
          allTerm = false;
          joined = haveNonTermBranch ? intersectStates(joined, elseInit) : std::move(elseInit);
          haveNonTermBranch = true;
        }
      }
      if (allTerm) return true;
      if (node.hasElse && haveNonTermBranch) initState = std::move(joined);
      return false;
    }

    case ProceduralFlowNodeKind::CaseWhen: {
      inspectExprReads(nodeId, initState, /*checkUninitialized=*/true);
      bool terminated = false;
      bool emittedUnreach = false;
      for (const auto childId : node.children) {
        if (childId >= flow.nodes.size()) continue;
        const auto &child = flow.nodes[childId];
        if (terminated && !emittedUnreach && child.kind != ProceduralFlowNodeKind::Null &&
            validSpan(source, child.origin)) {
          emittedUnreach = true;
          emitDiag(DiagnosticSeverity::Warning, child.origin,
                   "Unreachable statement after unconditional control transfer",
                   "lint.proc_unreachable_code");
        }
        if (walkNode(childId, initState, depth + 1)) terminated = true;
      }
      return terminated;
    }

    case ProceduralFlowNodeKind::While:
    case ProceduralFlowNodeKind::Loop:
    case ProceduralFlowNodeKind::Repeat:
    case ProceduralFlowNodeKind::NumericFor:
    case ProceduralFlowNodeKind::QueryFor:
    case ProceduralFlowNodeKind::ArrayFor:
    case ProceduralFlowNodeKind::MySqlSetAssignments: {
      inspectExprReads(nodeId, initState, /*checkUninitialized=*/true);
      for (const auto ks : node.subtreeWriteTargets) constEnv.erase(ks);

      if (node.kind == ProceduralFlowNodeKind::While && validSpan(source, node.expression)) {
        const auto envMap = namedConstEnv();
        const RexId condRex = evalProcExprSpan(
            source.substr(node.expression.begin, node.expression.end - node.expression.begin),
            rexArena, envMap);
        if (condRex != 0 && rexArena.get(condRex).kind == RexKind::Boolean) {
          emitDiag(DiagnosticSeverity::Warning, node.expression,
                   rexArena.get(condRex).boolValue
                       ? "Procedural WHILE condition always evaluates to TRUE"
                       : "Procedural WHILE condition always evaluates to FALSE",
                   "lint.proc_constant_condition");
        }
      }

      std::vector<bool> bodyInit = initState;
      applyWrites(node, bodyInit);
      updateConstForNodeWrites(node);
      if (node.kind == ProceduralFlowNodeKind::MySqlSetAssignments) {
        for (const auto childId : node.children) walkNode(childId, initState, depth + 1);
        return false;
      }
      const auto loopSavedConst = constEnv;
      bool bodyTerm = false;
      bool emittedUnreach = false;
      ++loopDepth;
      for (const auto childId : node.children) {
        if (childId >= flow.nodes.size()) continue;
        const auto &child = flow.nodes[childId];
        if (bodyTerm && !emittedUnreach && child.kind != ProceduralFlowNodeKind::Null &&
            validSpan(source, child.origin)) {
          emittedUnreach = true;
          emitDiag(DiagnosticSeverity::Warning, child.origin,
                   "Unreachable statement after unconditional control transfer",
                   "lint.proc_unreachable_code");
        }
        if (walkNode(childId, bodyInit, depth + 1)) bodyTerm = true;
      }
      --loopDepth;
      constEnv = intersectConstEnv(loopSavedConst, constEnv);
      return false;
    }

    case ProceduralFlowNodeKind::ExceptionHandler:
    case ProceduralFlowNodeKind::TsqlTryCatch: {
      const bool isTryCatch = (node.kind == ProceduralFlowNodeKind::TsqlTryCatch);
      if (isTryCatch) ++enclosingHandlerDepth;
      std::vector<bool> tryInit = initState;
      for (const auto childId : node.children) walkNode(childId, tryInit, depth + 1);
      if (isTryCatch) --enclosingHandlerDepth;
      for (const auto childId : node.otherwise) {
        std::vector<bool> cInit = initState;
        walkNode(childId, cInit, depth + 1);
      }
      return false;
    }

    case ProceduralFlowNodeKind::CursorOpen: {
      inspectExprReads(nodeId, initState, /*checkUninitialized=*/true);
      if (node.cursorVariable) markUsed(node.cursorVariable);
      if (node.cursorId != 0) {
        openedCursors.insert(node.cursorId);
        if (firstOpenOrigin.find(node.cursorId) == firstOpenOrigin.end()) {
          firstOpenOrigin[node.cursorId] = node.origin;
        }
      }
      for (const auto argNode : node.cursorArgNodes) {
        inspectExprReads(argNode, initState, /*checkUninitialized=*/true);
      }
      for (const auto childId : node.children) walkNode(childId, initState, depth + 1);
      return false;
    }

    case ProceduralFlowNodeKind::CursorClose: {
      if (node.cursorVariable) markUsed(node.cursorVariable);
      if (node.cursorId != 0) closedCursors.insert(node.cursorId);
      return false;
    }

    case ProceduralFlowNodeKind::Sql: {
      inspectExprReads(nodeId, initState, /*checkUninitialized=*/true);
      if (nodeId < rc.model.nodes.size()) {
        const auto &mNode = rc.model.nodes[nodeId];

        if (!localVarAndParamByLower.empty()) {
          if (!mNode.code.queries.empty()) {
            for (const auto &stmt : mNode.code.queries) {
              std::unordered_set<std::string> tableCols;
              for (const auto &tbl : stmt.tables) {
                if (!tbl.definition) continue;
                for (const auto &col : tbl.definition->columns) {
                  if (!col.name.empty()) tableCols.insert(lowerAscii(col.name));
                }
              }
              if (tableCols.empty()) continue;
              for (std::size_t eid = 1; eid < stmt.expressions.size(); ++eid) {
                const auto &ex = stmt.expressions[eid];
                if (!isModelNameExpr(ex) || ex.name.size() != 1) continue;
                if (ex.localSymbol == 0 && !ex.binding.has_value()) continue;
                const std::string lowName = lowerAscii(ex.name[0]);
                if (tableCols.count(lowName) != 0 && localVarAndParamByLower.count(lowName) != 0) {
                  emitDiag(DiagnosticSeverity::Warning,
                           validSpan(source, ex.origin) ? ex.origin : node.origin,
                           "Unqualified identifier '" + ex.name[0] +
                               "' matches both a procedural variable/parameter and a table column; qualify it explicitly",
                           "lint.proc_variable_column_shadowing");
                }
              }
            }
          } else if (validSpan(source, node.origin)) {
            for (const auto &d : rc.diagnostics) {
              if (!validSpan(source, d.range) ||
                  d.range.begin < node.origin.begin || d.range.end > node.origin.end) {
                continue;
              }
              const std::string lowMsg = lowerAscii(d.message);
              if (d.code != DiagnosticCode::AmbiguousColumn &&
                  lowMsg.find("conflicts with") == std::string::npos &&
                  lowMsg.find("ambiguous") == std::string::npos) {
                continue;
              }
              const std::string ident(source.substr(d.range.begin, d.range.end - d.range.begin));
              if (localVarAndParamByLower.count(lowerAscii(ident)) != 0) {
                emitDiag(DiagnosticSeverity::Warning, d.range,
                         "Unqualified identifier '" + ident +
                             "' matches both a procedural variable/parameter and a table column; qualify it explicitly",
                         "lint.proc_variable_column_shadowing");
              }
            }
          }
        }

        if (flow.checkSelectIntoNoHandler &&
            node.hasSelectInto && enclosingHandlerDepth == 0) {
          emitDiag(DiagnosticSeverity::Info,
                   validSpan(source, node.origin) ? node.origin : mNode.syntax.origin,
                   "SELECT INTO without an enclosing EXCEPTION handler may fail on NO_DATA_FOUND or TOO_MANY_ROWS",
                   "lint.proc_select_into_no_handler");
        }

        if (loopDepth > 0) {
          bool hasCommit = false;
          for (const auto &stmt : mNode.code.queries) {
            if (stmt.kind == StatementKind::Transaction &&
                startsWithCommitKeyword(
                    source, validSpan(source, stmt.origin) ? stmt.origin : node.origin)) {
              hasCommit = true;
              break;
            }
          }
          if (!hasCommit && mNode.code.queries.empty() &&
              startsWithCommitKeyword(source, node.origin)) {
            hasCommit = true;
          }
          if (hasCommit) {
            emitDiag(DiagnosticSeverity::Warning,
                     validSpan(source, node.origin) ? node.origin : flow.origin,
                     "COMMIT inside a procedural loop increases transaction overhead and breaks atomicity; consider batching outside the loop",
                     "lint.proc_commit_in_loop");
          }
        }
      }

      for (const auto childId : node.children) walkNode(childId, initState, depth + 1);
      applyWrites(node, initState);
      updateConstForNodeWrites(node);
      return node.isDirectTerminator;
    }

    default: {
      inspectExprReads(nodeId, initState, /*checkUninitialized=*/true);
      for (const auto childId : node.children) walkNode(childId, initState, depth + 1);
      applyWrites(node, initState);
      updateConstForNodeWrites(node);
      return node.isDirectTerminator;
    }
    }
  }
};

std::string stripRulePrefix(std::string_view token) {
  std::string low = lowerAscii(token);
  if (low.compare(0, 4, "qsql") == 0) return low;
  if (low.compare(0, 5, "lint.") == 0) return low;
  return low;
}

bool isRuleDisabledAtLine(std::string_view source,
                          const std::vector<std::size_t> &lineStarts,
                          const Diagnostic &d,
                          const std::string &qsqlCode) {
  const std::size_t diagLine = lineOfByte(lineStarts, d.range.begin);
  const std::string lowId = lowerAscii(d.ruleId);
  const std::string lowCode = lowerAscii(qsqlCode);

  auto lineText = [&](std::size_t ln) -> std::string_view {
    if (ln >= lineStarts.size()) return {};
    const std::size_t b = lineStarts[ln];
    const std::size_t e = (ln + 1 < lineStarts.size()) ? lineStarts[ln + 1] : source.size();
    return source.substr(b, e - b);
  };

  auto checkLine = [&](std::size_t ln, std::string_view directive) -> bool {
    const std::string lowLine = lowerAscii(lineText(ln));
    const std::size_t pos = lowLine.find(directive);
    if (pos == std::string::npos) return false;
    const std::string_view tail = std::string_view(lowLine).substr(pos + directive.size());
    std::string cur;
    bool hasAnyRuleToken = false;
    for (unsigned char ch : tail) {
      if (std::isalnum(ch) || ch == '.' || ch == '_' || ch == '-' || ch == '*') {
        cur.push_back(static_cast<char>(ch));
      } else if (!cur.empty()) {
        hasAnyRuleToken = true;
        if (cur == "*" || stripRulePrefix(cur) == lowId || stripRulePrefix(cur) == lowCode) {
          return true;
        }
        cur.clear();
      }
    }
    if (!cur.empty()) {
      hasAnyRuleToken = true;
      if (cur == "*" || stripRulePrefix(cur) == lowId || stripRulePrefix(cur) == lowCode) {
        return true;
      }
    }
    return !hasAnyRuleToken;
  };

  if (checkLine(diagLine, "quesail-disable-line") ||
      checkLine(diagLine, "quesail-lint-disable-line")) {
    return true;
  }
  if (diagLine > 0 &&
      (checkLine(diagLine - 1, "quesail-disable-next-line") ||
       checkLine(diagLine - 1, "quesail-lint-disable-next-line"))) {
    return true;
  }
  return false;
}

std::vector<Diagnostic> filterProceduralFlowDiagnostics(
    std::vector<Diagnostic> rawDiags,
    std::string_view source,
    const LintOptions &opts) {
  const auto &registry = LintRuleRegistry::instance();
  std::unordered_map<std::string, LintSeverity> normSev;
  for (const auto &[k, sev] : opts.ruleSeverities) {
    if (const auto d = registry.findRule(k)) normSev[lowerAscii(d->id)] = sev;
    else normSev[lowerAscii(k)] = sev;
  }
  std::unordered_set<std::string> normDis;
  for (const auto &k : opts.disabledRules) {
    if (const auto d = registry.findRule(k)) normDis.insert(lowerAscii(d->id));
    else normDis.insert(lowerAscii(k));
  }

  const auto lineStarts = computeLineStarts(source);
  std::vector<Diagnostic> out;
  out.reserve(rawDiags.size());
  for (auto &d : rawDiags) {
    if (out.size() >= opts.maxDiagnostics) break;
    const std::string lowId = lowerAscii(d.ruleId);
    if (normDis.count(lowId) != 0) continue;
    if (const auto it = normSev.find(lowId); it != normSev.end()) {
      if (it->second == LintSeverity::Off) continue;
      if (it->second == LintSeverity::Hint) d.severity = DiagnosticSeverity::Hint;
      else if (it->second == LintSeverity::Info) d.severity = DiagnosticSeverity::Info;
      else if (it->second == LintSeverity::Warning) d.severity = DiagnosticSeverity::Warning;
      else if (it->second == LintSeverity::Error) d.severity = DiagnosticSeverity::Error;
    }
    if (opts.respectInlineSuppressions) {
      std::string qsqlCode;
      if (const auto desc = registry.findRule(d.ruleId)) qsqlCode = desc->code;
      if (isRuleDisabledAtLine(source, lineStarts, d, qsqlCode)) continue;
    }
    out.push_back(std::move(d));
  }
  return out;
}

} // namespace

std::vector<Diagnostic> analyzeProceduralFlow(const RoutineCompilation &rc,
                                              std::string_view source,
                                              const LintOptions &opts) {
  if (!opts.enabled) return {};
  const ProceduralFlowProgram flow = extractProceduralFlowProgram(rc);
  if (!flow.hasExecutableBody()) return {};

  FlowContext ctx(rc, flow, source);
  std::vector<bool> initState(flow.symbols.size(), true);
  for (std::size_t i = 1; i < flow.symbols.size(); ++i) {
    initState[i] = flow.symbols[i].startsInitialized;
  }

  ctx.walkNode(flow.rootBody, initState);

  for (const auto &member : flow.oraclePackageMembers) {
    std::vector<bool> mInit(flow.symbols.size(), true);
    for (std::size_t i = 1; i < flow.symbols.size(); ++i) {
      mInit[i] = flow.symbols[i].startsInitialized;
    }
    ctx.walkNode(member.body, mInit);
  }

  // QSQL041: unused local variables
  for (std::size_t i = 1; i < flow.symbols.size(); ++i) {
    const auto &sym = flow.symbols[i];
    if (!sym.isTrackedLocalVar || ctx.usedSymbols[i]) continue;
    ctx.emitDiag(DiagnosticSeverity::Hint, sym.origin,
                 "Procedural variable '" + sym.name + "' is declared but never read",
                 "lint.proc_unused_variable");
  }

  // QSQL044: unclosed cursors
  for (const auto cid : ctx.openedCursors) {
    if (ctx.closedCursors.count(cid) != 0 || cid >= flow.cursors.size()) continue;
    const auto &cur = flow.cursors[cid];
    const auto openIt = ctx.firstOpenOrigin.find(cid);
    const SourceRange range = openIt != ctx.firstOpenOrigin.end() ? openIt->second : cur.origin;
    ctx.emitDiag(DiagnosticSeverity::Warning, range,
                 "Cursor '" + cur.name + "' is opened but never closed in this routine",
                 "lint.proc_unclosed_cursor");
  }

  // Augment with the dialect-neutral procedural CFG & dataflow IR pass.
  {
    const auto hasDiagAt = [&](std::string_view ruleId, SourceRange range) {
      return std::any_of(ctx.diagnostics.begin(), ctx.diagnostics.end(), [&](const Diagnostic &d) {
        return d.ruleId == ruleId && d.range.begin == range.begin && d.range.end == range.end;
      });
    };
    const ir::ProceduralCfg cfg = ir::buildProceduralCfg(rc, source);
    const ir::ProceduralDataflowReport report = ir::analyzeProceduralCfg(cfg);
    for (const auto &f : report.findings) {
      if (f.kind == ir::ProceduralDataflowFindingKind::UnreachableBlock &&
          !hasDiagAt("lint.proc_unreachable_code", f.range)) {
        ctx.emitDiag(DiagnosticSeverity::Warning, f.range,
                     "Unreachable statement after unconditional control transfer",
                     "lint.proc_unreachable_code");
      } else if (f.kind == ir::ProceduralDataflowFindingKind::ImplicitCommitInLoop &&
                 !hasDiagAt("lint.proc_commit_in_loop", f.range)) {
        ctx.emitDiag(DiagnosticSeverity::Warning, f.range,
                     "COMMIT inside a procedural loop increases transaction overhead and breaks atomicity; consider batching outside the loop",
                     "lint.proc_commit_in_loop");
      } else if (f.kind == ir::ProceduralDataflowFindingKind::UnclosedCursor &&
                 ctx.closedCursors.count(f.cursorId) != 0) {
        ctx.emitDiag(DiagnosticSeverity::Warning, f.range, f.message,
                     "lint.proc_unclosed_cursor");
      }
    }
  }

  // Augment with Region/SSA RBAR cursor-to-set (QSQL054) and dynamic SQL taint (QSQL055).
  {
    const auto adv = analyzeProceduralAdvanced(rc, source);
    for (const auto &d : adv.diagnostics) {
      ctx.emitDiag(d.severity, d.range, d.message, d.ruleId, d.quickFixes);
    }
  }

  return filterProceduralFlowDiagnostics(std::move(ctx.diagnostics), source, opts);
}

std::vector<Diagnostic> analyzeProceduralMemberFlow(const RoutineCompilation &rc,
                                                    std::size_t declarationIndex,
                                                    std::string_view source,
                                                    const LintOptions &opts) {
  if (!opts.enabled) return {};
  const ProceduralFlowProgram flow = extractProceduralFlowProgram(rc);
  const ProceduralFlowPackageMember *member = nullptr;
  for (const auto &m : flow.oraclePackageMembers) {
    if (m.declarationIndex == declarationIndex) {
      member = &m;
      break;
    }
  }
  if (!member || member->body == 0) return {};

  FlowContext ctx(rc, flow, source);
  std::vector<bool> mInit(flow.symbols.size(), true);
  for (std::size_t i = 1; i < flow.symbols.size(); ++i) {
    mInit[i] = flow.symbols[i].startsInitialized;
  }
  ctx.walkNode(member->body, mInit);

  const auto inMember = [&](SourceRange r) {
    return member->origin.end <= member->origin.begin ||
           (r.begin >= member->origin.begin && r.end <= member->origin.end);
  };

  for (std::size_t i = 1; i < flow.symbols.size(); ++i) {
    const auto &sym = flow.symbols[i];
    if (!sym.isTrackedLocalVar || ctx.usedSymbols[i]) continue;
    if (inMember(sym.origin)) {
      ctx.emitDiag(DiagnosticSeverity::Hint, sym.origin,
                   "Procedural variable '" + sym.name + "' is declared but never read",
                   "lint.proc_unused_variable");
    }
  }

  for (const auto cid : ctx.openedCursors) {
    if (ctx.closedCursors.count(cid) != 0 || cid >= flow.cursors.size()) continue;
    const auto &cur = flow.cursors[cid];
    const auto openIt = ctx.firstOpenOrigin.find(cid);
    const SourceRange range = openIt != ctx.firstOpenOrigin.end() ? openIt->second : cur.origin;
    if (inMember(range)) {
      ctx.emitDiag(DiagnosticSeverity::Warning, range,
                   "Cursor '" + cur.name + "' is opened but never closed in this routine",
                   "lint.proc_unclosed_cursor");
    }
  }

  {
    const ir::ProceduralCfg cfg =
        ir::buildProceduralCfgForPackageMember(rc, declarationIndex, source);
    const ir::ProceduralDataflowReport report = ir::analyzeProceduralCfg(cfg);
    for (const auto &f : report.findings) {
      if (f.kind == ir::ProceduralDataflowFindingKind::UnclosedCursor &&
          ctx.closedCursors.count(f.cursorId) != 0 && inMember(f.range)) {
        ctx.emitDiag(DiagnosticSeverity::Warning, f.range, f.message,
                     "lint.proc_unclosed_cursor");
      }
    }
  }

  // Augment with Region/SSA RBAR cursor-to-set (QSQL054) and dynamic SQL taint (QSQL055).
  {
    const auto adv = analyzeProceduralAdvanced(rc, source);
    for (const auto &d : adv.diagnostics) {
      if (inMember(d.range)) {
        ctx.emitDiag(d.severity, d.range, d.message, d.ruleId, d.quickFixes);
      }
    }
  }

  return filterProceduralFlowDiagnostics(std::move(ctx.diagnostics), source, opts);
}

std::vector<Diagnostic> analyzeProceduralCst(const cst::GreenNode &root,
                                             std::string_view source,
                                             const LintOptions &opts) {
  if (!opts.enabled || source.empty()) return {};
  const ir::ProceduralCfg cfg = ir::buildProceduralCfgFromCst(root, source);
  if (!cfg.valid()) return {};
  const ir::ProceduralDataflowReport report = ir::analyzeProceduralCfg(cfg);
  std::vector<Diagnostic> raw;
  raw.reserve(report.findings.size());
  for (const auto &f : report.findings) {
    Diagnostic d;
    d.range = f.range;
    d.message = f.message;
    switch (f.kind) {
    case ir::ProceduralDataflowFindingKind::UnusedVariable:
      d.severity = DiagnosticSeverity::Hint;
      d.ruleId = "lint.proc_unused_variable";
      break;
    case ir::ProceduralDataflowFindingKind::UninitializedRead:
      d.severity = DiagnosticSeverity::Warning;
      d.ruleId = "lint.proc_uninitialized_variable";
      break;
    case ir::ProceduralDataflowFindingKind::UnreachableBlock:
      d.severity = DiagnosticSeverity::Warning;
      d.ruleId = "lint.proc_unreachable_code";
      break;
    case ir::ProceduralDataflowFindingKind::ImplicitCommitInLoop:
      d.severity = DiagnosticSeverity::Warning;
      d.ruleId = "lint.proc_commit_in_loop";
      break;
    case ir::ProceduralDataflowFindingKind::BroadExceptionSwallow:
      d.severity = DiagnosticSeverity::Warning;
      d.ruleId = "lint.proc_broad_exception";
      break;
    case ir::ProceduralDataflowFindingKind::UnclosedCursor:
      d.severity = DiagnosticSeverity::Warning;
      d.ruleId = "lint.proc_unclosed_cursor";
      break;
    }
    raw.push_back(std::move(d));
  }
  return filterProceduralFlowDiagnostics(std::move(raw), source, opts);
}

std::vector<Diagnostic> analyzeProceduralSql(Dialect dialect,
                                             std::string_view source,
                                             const LanguageOptions &langOpts,
                                             const CatalogSnapshot *catalog,
                                             const NameResolutionContext &names,
                                             const LintOptions &opts) {
  if (!opts.enabled || source.empty()) return {};
  RoutineCompilation rc =
      compileRoutine(dialect, std::string(source), langOpts, catalog, names);
  if (!inspectRoutineBodyCacheInfo(rc).hasBody) return {};
  return analyzeProceduralFlow(rc, source, opts);
}

} // namespace quesail::sql::optimizer
