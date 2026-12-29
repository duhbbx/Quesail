// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/dag_extractor.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/optimizer/dialect_policy.hpp"
#include "quesail/sql/optimizer/ir_rel_to_sql.hpp"
#include "quesail/sql/optimizer/rex_lowering.hpp"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <functional>
#include <limits>
#include <map>
#include <unordered_map>
#include <unordered_set>

namespace quesail::sql::optimizer {
namespace {

constexpr std::size_t kInvalidIdx = std::numeric_limits<std::size_t>::max();
constexpr double kEps = 1e-9;

bool hasCompileError(const compiler::Compilation &comp) {
  return !comp.syntaxValid || std::any_of(comp.diagnostics.begin(), comp.diagnostics.end(),
      [](const auto &d) { return d.severity == compiler::DiagnosticSeverity::Error; });
}

bool isIdentStart(char c) {
  return std::isalpha(static_cast<unsigned char>(c)) || c == '_' || c == '$';
}
bool isIdentPart(char c) {
  return std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == '$';
}
std::string toUpperAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return out;
}
std::string trimAscii(std::string_view s) {
  std::size_t b = 0, e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
  return std::string(s.substr(b, e - b));
}
bool isBareLeafKind(RelKind kind) { return kind == RelKind::Scan || kind == RelKind::Values; }

struct DagEval {
  double cost = 0.0;
  bool acyclic = true;
  std::size_t uniqueClasses = 0;
  std::size_t totalRefs = 0;
  std::unordered_map<EClassId, std::size_t> useCounts;
};

DagEval evaluateDag(const RelEGraph &egraph, EClassId rootCls,
                    const std::vector<std::size_t> &chosenIdx,
                    const RelDialectCostModel &model) {
  DagEval eval;
  const std::size_t nClasses = egraph.rawClassCount();
  if (rootCls >= nClasses || chosenIdx[rootCls] == kInvalidIdx) {
    eval.acyclic = false;
    eval.cost = std::numeric_limits<double>::infinity();
    return eval;
  }
  std::vector<std::uint8_t> state(nClasses, 0); // 0=new, 1=active, 2=done
  std::function<void(EClassId)> dfs = [&](EClassId cid) {
    if (cid >= nClasses) { eval.acyclic = false; return; }
    const EClassId r = egraph.find(cid);
    ++eval.totalRefs;
    ++eval.useCounts[r];
    if (state[r] == 1) { eval.acyclic = false; return; }
    if (state[r] == 2) return; // Shared subplan: cost counted once in true DAG cost.
    state[r] = 1;
    ++eval.uniqueClasses;
    const auto &nodes = egraph.classNodes(r);
    const std::size_t idx = chosenIdx[r];
    if (idx == kInvalidIdx || idx >= nodes.size() || !egraph.canExtractNode(nodes[idx])) {
      eval.acyclic = false;
      return;
    }
    eval.cost += egraph.evaluateNodeCost(nodes[idx], model);
    for (EClassId ch : nodes[idx].children) {
      dfs(ch);
      if (!eval.acyclic) return;
    }
    state[r] = 2;
  };
  dfs(rootCls);
  if (!eval.acyclic) eval.cost = std::numeric_limits<double>::infinity();
  return eval;
}

void collectReachableCanonical(const RelEGraph &egraph, EClassId rootCls,
                               const std::vector<std::size_t> &chosenIdx,
                               std::vector<EClassId> &outOrder) {
  outOrder.clear();
  const std::size_t nClasses = egraph.rawClassCount();
  std::vector<std::uint8_t> visited(nClasses, 0);
  std::function<void(EClassId)> dfs = [&](EClassId cid) {
    if (cid >= nClasses) return;
    const EClassId r = egraph.find(cid);
    if (visited[r]) return;
    visited[r] = 1;
    outOrder.push_back(r);
    const std::size_t idx = chosenIdx[r];
    if (idx == kInvalidIdx) return;
    const auto &nodes = egraph.classNodes(r);
    if (idx >= nodes.size()) return;
    for (EClassId ch : nodes[idx].children) dfs(ch);
  };
  dfs(rootCls);
  std::sort(outOrder.begin(), outOrder.end());
}

std::size_t countSharedHits(const RelEGraph &egraph, EClassId owner, const RelENode &node,
                            const std::unordered_map<EClassId, std::size_t> &useCounts) {
  std::size_t hits = 0;
  for (EClassId ch : node.children) {
    if (ch < egraph.rawClassCount() && egraph.find(ch) != owner && useCounts.count(egraph.find(ch)) > 0) ++hits;
  }
  return hits;
}

std::string normalizeSimple(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  bool prevSpace = true;
  for (char c : text) {
    if (std::isspace(static_cast<unsigned char>(c))) {
      if (!prevSpace) { out.push_back(' '); prevSpace = true; }
    } else {
      out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
      prevSpace = false;
    }
  }
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out;
}

bool containsTokenSequence(std::string_view haystack, std::string_view needle) {
  const std::string n = normalizeSimple(needle);
  return !n.empty() && normalizeSimple(haystack).find(n) != std::string::npos;
}

// --- Lightweight comment/string-aware SQL scanner for duplicate subqueries ---

enum class ScanTokKind { Word, QuotedIdent, StringLit, Number, LParen, RParen, Comma, Dot, Semicolon, Other };

struct ScanTok {
  ScanTokKind kind = ScanTokKind::Other;
  std::size_t start = 0;
  std::size_t end = 0;
  std::string raw;
  std::string upper;
};

std::size_t scanDelimited(std::string_view sql, std::size_t start, char closeChar, bool allowBackslash) {
  const std::size_t n = sql.size();
  std::size_t i = start + 1;
  while (i < n) {
    if (allowBackslash && sql[i] == '\\' && i + 1 < n) { i += 2; continue; }
    if (sql[i] == closeChar) {
      if (i + 1 < n && sql[i + 1] == closeChar) { i += 2; continue; }
      return i + 1;
    }
    ++i;
  }
  return n;
}

std::vector<ScanTok> scanSqlTokens(std::string_view sql, const OptimizerDialectPolicy &policy) {
  std::vector<ScanTok> tokens;
  const std::size_t n = sql.size();
  const bool allowHash = (policy.quoteStyle == IdentifierQuoteStyle::Backtick);
  const bool allowBracket = (policy.quoteStyle == IdentifierQuoteStyle::Bracket);
  std::size_t i = 0;
  while (i < n) {
    const char c = sql[i];
    if (std::isspace(static_cast<unsigned char>(c))) { ++i; continue; }
    if ((c == '-' && i + 1 < n && sql[i + 1] == '-') || (allowHash && c == '#')) {
      i += (c == '#') ? 1 : 2;
      while (i < n && sql[i] != '\n') ++i;
      continue;
    }
    if (c == '/' && i + 1 < n && sql[i + 1] == '*') {
      i += 2;
      while (i + 1 < n && !(sql[i] == '*' && sql[i + 1] == '/')) ++i;
      i = (i + 1 < n) ? (i + 2) : n;
      continue;
    }
    if (c == '\'' || c == '"' || c == '`' || (allowBracket && c == '[')) {
      const std::size_t end = scanDelimited(sql, i, c == '[' ? ']' : c, c == '\'' && allowHash);
      const std::string raw(sql.substr(i, end - i));
      tokens.push_back(ScanTok{c == '\'' ? ScanTokKind::StringLit : ScanTokKind::QuotedIdent, i, end, raw, raw});
      i = end;
    } else if (isIdentStart(c)) {
      const std::size_t start = i++;
      while (i < n && isIdentPart(sql[i])) ++i;
      const std::string raw(sql.substr(start, i - start));
      tokens.push_back(ScanTok{ScanTokKind::Word, start, i, raw, toUpperAscii(raw)});
    } else if (std::isdigit(static_cast<unsigned char>(c))) {
      const std::size_t start = i++;
      while (i < n && (std::isdigit(static_cast<unsigned char>(sql[i])) || sql[i] == '.')) ++i;
      const std::string raw(sql.substr(start, i - start));
      tokens.push_back(ScanTok{ScanTokKind::Number, start, i, raw, raw});
    } else if (i + 1 < n && (sql.substr(i, 2) == "<>" || sql.substr(i, 2) == "!=" ||
                             sql.substr(i, 2) == "<=" || sql.substr(i, 2) == ">=" || sql.substr(i, 2) == "||")) {
      const std::string raw(sql.substr(i, 2));
      tokens.push_back(ScanTok{ScanTokKind::Other, i, i + 2, raw, raw});
      i += 2;
    } else {
      const ScanTokKind kind = (c == '(') ? ScanTokKind::LParen : (c == ')') ? ScanTokKind::RParen
          : (c == ',') ? ScanTokKind::Comma : (c == '.') ? ScanTokKind::Dot
          : (c == ';') ? ScanTokKind::Semicolon : ScanTokKind::Other;
      const std::string raw(1, c);
      tokens.push_back(ScanTok{kind, i, i + 1, raw, raw});
      ++i;
    }
  }
  return tokens;
}

std::string normalizeTokenSlice(const std::vector<ScanTok> &toks, std::size_t b, std::size_t e) {
  std::string out;
  for (std::size_t i = b; i < e; ++i) {
    if (i > b) out.push_back(' ');
    out += (toks[i].kind == ScanTokKind::Word) ? toks[i].upper : toks[i].raw;
  }
  return out;
}

std::vector<std::size_t> buildMatchingParens(const std::vector<ScanTok> &toks) {
  std::vector<std::size_t> match(toks.size(), kInvalidIdx);
  std::vector<std::size_t> st;
  for (std::size_t i = 0; i < toks.size(); ++i) {
    if (toks[i].kind == ScanTokKind::LParen) st.push_back(i);
    else if (toks[i].kind == ScanTokKind::RParen && !st.empty()) {
      const std::size_t open = st.back();
      st.pop_back();
      match[open] = i;
      match[i] = open;
    }
  }
  return match;
}

double estimateTokenSliceCost(const std::vector<ScanTok> &toks, std::size_t b, std::size_t e,
                              const RelDialectCostModel &model) {
  double cost = 0.0;
  std::string prev;
  for (std::size_t i = b; i < e; ++i) {
    if (toks[i].kind != ScanTokKind::Word) continue;
    const auto &u = toks[i].upper;
    if (u == "SELECT") cost += model.projectCost;
    else if (u == "FROM") cost += model.scanCost;
    else if (u == "JOIN") {
      if (prev == "LEFT") cost += model.leftJoinCost;
      else if (prev == "RIGHT") cost += model.rightJoinCost;
      else if (prev == "FULL") cost += model.fullJoinCost;
      else if (prev == "CROSS") cost += model.crossJoinCost;
      else cost += model.innerJoinCost;
      cost += model.scanCost * 0.5;
    } else if (u == "WHERE" || u == "HAVING") cost += model.filterCost;
    else if (u == "GROUP") cost += model.aggregateCost;
    else if (u == "DISTINCT") cost += model.distinctCost * 0.5;
    else if (u == "UNION" || u == "INTERSECT" || u == "EXCEPT") cost += model.setOperationCost;
    prev = u;
  }
  return cost;
}

bool hasTopLevelFrom(const std::vector<ScanTok> &toks, std::size_t b, std::size_t e) {
  int depth = 0;
  for (std::size_t i = b; i < e; ++i) {
    if (toks[i].kind == ScanTokKind::LParen) ++depth;
    else if (toks[i].kind == ScanTokKind::RParen) --depth;
    else if (depth == 0 && toks[i].kind == ScanTokKind::Word && toks[i].upper == "FROM") return true;
  }
  return false;
}

bool isClauseTerminator(const std::string &u) {
  return u == "WHERE" || u == "GROUP" || u == "HAVING" || u == "ORDER" || u == "LIMIT" ||
         u == "OFFSET" || u == "UNION" || u == "INTERSECT" || u == "EXCEPT" || u == "ON" ||
         u == "USING" || u == "JOIN" || u == "LEFT" || u == "RIGHT" || u == "FULL" ||
         u == "INNER" || u == "CROSS" || u == "NATURAL" || u == "SET" || u == "FETCH";
}

bool isSubqueryLikelyCorrelated(const std::vector<ScanTok> &toks, std::size_t b, std::size_t e) {
  std::unordered_set<std::string> local;
  for (std::size_t i = b; i < e; ++i) {
    if (toks[i].kind != ScanTokKind::Word || (toks[i].upper != "FROM" && toks[i].upper != "JOIN")) continue;
    std::size_t j = i + 1;
    while (j < e && (toks[j].kind == ScanTokKind::Word || toks[j].kind == ScanTokKind::QuotedIdent)) {
      local.insert(toks[j].upper);
      if (j + 2 < e && toks[j + 1].kind == ScanTokKind::Dot) { j += 2; continue; }
      ++j;
      break;
    }
    if (j < e && toks[j].kind == ScanTokKind::Word && toks[j].upper == "AS") ++j;
    if (j < e && (toks[j].kind == ScanTokKind::Word || toks[j].kind == ScanTokKind::QuotedIdent) &&
        !(toks[j].kind == ScanTokKind::Word && isClauseTerminator(toks[j].upper))) local.insert(toks[j].upper);
  }
  for (std::size_t i = b; i + 2 < e; ++i) {
    if (toks[i + 1].kind == ScanTokKind::Dot &&
        (toks[i].kind == ScanTokKind::Word || toks[i].kind == ScanTokKind::QuotedIdent) &&
        !(i > b && toks[i - 1].kind == ScanTokKind::Dot) &&
        !(i + 3 < e && toks[i + 3].kind == ScanTokKind::Dot) &&
        local.find(toks[i].upper) == local.end()) return true;
  }
  return false;
}

std::string allocateCteName(const std::unordered_set<std::string> &used, std::size_t &nextIdx) {
  while (true) {
    const std::string name = "cte_" + std::to_string(nextIdx++);
    if (used.find(toUpperAscii(name)) == used.end()) return name;
  }
}

struct SubqueryOccurrence {
  std::size_t tokBegin = 0, tokEnd = 0;
  std::size_t byteStart = 0, byteEnd = 0;
  std::size_t innerStart = 0, innerEnd = 0;
  bool isDerivedTable = false;
  bool isSetOpBranch = false;
};

struct SubqueryGroup {
  std::string rawInnerSql;
  double singleEvalCost = 0.0;
  double savedCost = 0.0;
  std::vector<SubqueryOccurrence> occs;
};

struct TextEdit {
  std::size_t byteStart = 0, byteEnd = 0;
  std::string replacement;
};

bool rangesOverlap(std::size_t a0, std::size_t a1, std::size_t b0, std::size_t b1) {
  return a0 < b1 && b0 < a1;
}

struct SqlRewriteOutcome {
  bool valid = false;
  double treeCost = 0.0, dagCost = 0.0, costSaving = 0.0, savingRatio = 0.0;
  std::vector<SharedSubplanCte> ctes;
  std::string rewrittenSql;
};

SqlRewriteOutcome trySqlLevelCteRewrite(compiler::DialectProfile profile,
                                        std::string_view rawSql,
                                        const compiler::CatalogSnapshot *catalog,
                                        const DagExtractionOptions &options,
                                        const RelDialectCostModel &model) {
  SqlRewriteOutcome outcome;
  if (options.maxExtractedCtes == 0) return outcome;

  std::string sql = trimAscii(rawSql);
  bool hadSemi = false;
  while (!sql.empty() && sql.back() == ';') {
    hadSemi = true;
    sql.pop_back();
    sql = trimAscii(sql);
  }
  if (sql.empty()) return outcome;

  const auto toks = scanSqlTokens(sql, optimizerDialectPolicy(profile));
  if (toks.size() < 6) return outcome;
  for (const auto &t : toks) {
    if (t.kind == ScanTokKind::Semicolon) return outcome;
  }
  const std::string &firstWord = toks[0].upper;
  if (toks[0].kind != ScanTokKind::Word || (firstWord != "SELECT" && firstWord != "WITH")) return outcome;
  if (firstWord == "WITH" && toks.size() > 1 && toks[1].kind == ScanTokKind::Word &&
      toks[1].upper == "RECURSIVE") return outcome;

  const auto parenMatch = buildMatchingParens(toks);
  const bool hasExistingWith = (firstWord == "WITH");
  std::size_t mainSelectIdx = 0;
  if (hasExistingWith) {
    std::size_t p = 1;
    while (p < toks.size()) {
      if (toks[p].kind != ScanTokKind::Word && toks[p].kind != ScanTokKind::QuotedIdent) return outcome;
      if (++p < toks.size() && toks[p].kind == ScanTokKind::LParen) {
        if (parenMatch[p] == kInvalidIdx) return outcome;
        p = parenMatch[p] + 1;
      }
      if (p >= toks.size() || toks[p].kind != ScanTokKind::Word || toks[p].upper != "AS") return outcome;
      ++p;
      if (p < toks.size() && toks[p].kind == ScanTokKind::Word && toks[p].upper == "NOT") ++p;
      if (p < toks.size() && toks[p].kind == ScanTokKind::Word && toks[p].upper == "MATERIALIZED") ++p;
      if (p >= toks.size() || toks[p].kind != ScanTokKind::LParen || parenMatch[p] == kInvalidIdx) return outcome;
      p = parenMatch[p] + 1;
      if (p < toks.size() && toks[p].kind == ScanTokKind::Comma) { ++p; continue; }
      break;
    }
    if (p >= toks.size() || toks[p].kind != ScanTokKind::Word || toks[p].upper != "SELECT") return outcome;
    mainSelectIdx = p;
  }

  std::unordered_set<std::string> existingWords;
  for (const auto &t : toks) {
    if (t.kind == ScanTokKind::Word || t.kind == ScanTokKind::QuotedIdent) existingWords.insert(t.upper);
  }

  std::map<std::string, std::vector<SubqueryOccurrence>> groups;

  // Pattern 1: Parenthesized (SELECT ...) derived tables / non-correlated subqueries.
  for (std::size_t i = 0; i < toks.size(); ++i) {
    if (toks[i].kind != ScanTokKind::LParen) continue;
    const std::size_t close = parenMatch[i];
    if (close == kInvalidIdx || close <= i + 2) continue;
    if (toks[i + 1].kind != ScanTokKind::Word || toks[i + 1].upper != "SELECT") continue;
    if (!hasTopLevelFrom(toks, i + 1, close)) continue;

    const std::string prev = (i > 0 && toks[i - 1].kind == ScanTokKind::Word) ? toks[i - 1].upper : "";
    if (prev == "LATERAL") continue;
    const bool isDerived = (prev == "FROM" || prev == "JOIN");
    if (!isDerived && isSubqueryLikelyCorrelated(toks, i + 1, close)) continue;

    SubqueryOccurrence occ{i, close + 1, toks[i].start, toks[close].end,
                           toks[i].end, toks[close].start, isDerived, false};
    groups[normalizeTokenSlice(toks, i + 1, close)].push_back(occ);
  }

  // Pattern 2: Identical top-level UNION / INTERSECT / EXCEPT branches.
  std::vector<std::pair<std::size_t, std::size_t>> branches;
  std::size_t brStart = mainSelectIdx;
  int depth = 0;
  for (std::size_t i = mainSelectIdx; i < toks.size(); ++i) {
    if (toks[i].kind == ScanTokKind::LParen) ++depth;
    else if (toks[i].kind == ScanTokKind::RParen) --depth;
    else if (depth == 0 && toks[i].kind == ScanTokKind::Word &&
             (toks[i].upper == "UNION" || toks[i].upper == "INTERSECT" || toks[i].upper == "EXCEPT")) {
      branches.emplace_back(brStart, i);
      std::size_t next = i + 1;
      if (next < toks.size() && toks[next].kind == ScanTokKind::Word &&
          (toks[next].upper == "ALL" || toks[next].upper == "DISTINCT")) ++next;
      brStart = next;
      i = next - 1;
    }
  }
  if (brStart < toks.size()) branches.emplace_back(brStart, toks.size());
  if (branches.size() >= 2) {
    for (const auto &br : branches) {
      if (br.second <= br.first + 2 || toks[br.first].kind != ScanTokKind::Word ||
          toks[br.first].upper != "SELECT" || !hasTopLevelFrom(toks, br.first, br.second)) continue;
      int d = 0;
      bool outerTrailer = false;
      for (std::size_t k = br.first; k < br.second; ++k) {
        if (toks[k].kind == ScanTokKind::LParen) ++d;
        else if (toks[k].kind == ScanTokKind::RParen) --d;
        else if (d == 0 && toks[k].kind == ScanTokKind::Word &&
                 (toks[k].upper == "ORDER" || toks[k].upper == "LIMIT" ||
                  toks[k].upper == "OFFSET" || toks[k].upper == "FETCH")) {
          outerTrailer = true;
          break;
        }
      }
      if (outerTrailer) continue;
      const std::size_t b0 = toks[br.first].start, b1 = toks[br.second - 1].end;
      groups[normalizeTokenSlice(toks, br.first, br.second)].push_back(
          SubqueryOccurrence{br.first, br.second, b0, b1, b0, b1, false, true});
    }
  }

  std::vector<SubqueryGroup> candidates;
  for (auto &kv : groups) {
    auto &occs = kv.second;
    if (occs.size() < 2) continue;
    std::sort(occs.begin(), occs.end(), [](const SubqueryOccurrence &a, const SubqueryOccurrence &b) {
      return a.byteStart < b.byteStart;
    });
    std::vector<SubqueryOccurrence> disjoint;
    for (const auto &o : occs) {
      const bool hit = std::any_of(disjoint.begin(), disjoint.end(), [&](const SubqueryOccurrence &d) {
        return rangesOverlap(o.byteStart, o.byteEnd, d.byteStart, d.byteEnd);
      });
      if (!hit) disjoint.push_back(o);
    }
    if (disjoint.size() < 2) continue;
    const double singleCost = estimateTokenSliceCost(toks, disjoint[0].tokBegin, disjoint[0].tokEnd, model);
    if (singleCost < options.minSubtreeCostForCte) continue;
    const double uses = static_cast<double>(disjoint.size());
    const double saved = (uses - 1.0) * singleCost - options.cteMaterializeOverhead - uses * options.cteScanCost;
    if (saved <= kEps) continue;
    candidates.push_back(SubqueryGroup{
        trimAscii(sql.substr(disjoint[0].innerStart, disjoint[0].innerEnd - disjoint[0].innerStart)),
        singleCost, saved, std::move(disjoint)});
  }
  if (candidates.empty()) return outcome;

  std::sort(candidates.begin(), candidates.end(), [](const SubqueryGroup &a, const SubqueryGroup &b) {
    if (std::fabs(a.savedCost - b.savedCost) > kEps) return a.savedCost > b.savedCost;
    return a.occs.front().byteStart < b.occs.front().byteStart;
  });

  std::vector<SubqueryGroup> chosen;
  std::vector<std::pair<std::size_t, std::size_t>> reserved;
  for (auto &cand : candidates) {
    if (chosen.size() >= options.maxExtractedCtes) break;
    const bool hit = std::any_of(cand.occs.begin(), cand.occs.end(), [&](const SubqueryOccurrence &o) {
      return std::any_of(reserved.begin(), reserved.end(), [&](const auto &r) {
        return rangesOverlap(o.byteStart, o.byteEnd, r.first, r.second);
      });
    });
    if (hit) continue;
    for (const auto &o : cand.occs) reserved.emplace_back(o.byteStart, o.byteEnd);
    chosen.push_back(std::move(cand));
  }
  if (chosen.empty()) return outcome;

  const double treeCost = estimateTokenSliceCost(toks, 0, toks.size(), model);
  double totalSaved = 0.0;
  for (const auto &c : chosen) totalSaved += c.savedCost;
  const double dagCost = std::max(0.0, treeCost - totalSaved);
  const double ratio = (treeCost > 0.0) ? (totalSaved / treeCost) : 0.0;
  if (options.minSavingRatio > 0.0 && ratio + kEps < options.minSavingRatio) return outcome;

  std::size_t nextNum = 1;
  std::vector<SharedSubplanCte> ctes;
  std::vector<TextEdit> edits;
  std::string cteDefs;
  for (std::size_t idx = 0; idx < chosen.size(); ++idx) {
    const auto &grp = chosen[idx];
    const std::string cteName = allocateCteName(existingWords, nextNum);
    existingWords.insert(toUpperAscii(cteName));
    if (idx > 0) cteDefs += ", ";
    cteDefs += cteName + " AS (" + grp.rawInnerSql + ")";
    ctes.push_back(SharedSubplanCte{cteName, kInvalidEClass, grp.occs.size(), grp.singleEvalCost, grp.savedCost, grp.rawInnerSql});
    for (const auto &o : grp.occs) {
      const std::string repl = o.isDerivedTable ? cteName
                                                : (o.isSetOpBranch ? ("SELECT * FROM " + cteName)
                                                                   : ("(SELECT * FROM " + cteName + ")"));
      edits.push_back(TextEdit{o.byteStart, o.byteEnd, repl});
    }
  }

  std::string rewritten = sql;
  if (hadSemi) rewritten.reserve(rewritten.size() + 1);
  // Keep original check order without unused helper overhead.
  std::sort(edits.begin(), edits.end(), [](const TextEdit &a, const TextEdit &b) { return a.byteStart > b.byteStart; });
  for (const auto &e : edits) rewritten.replace(e.byteStart, e.byteEnd - e.byteStart, e.replacement);
  rewritten.insert(hasExistingWith ? toks[0].end : toks[0].start,
                   hasExistingWith ? (" " + cteDefs + ",") : ("WITH " + cteDefs + " "));
  compiler::NameResolutionContext names;
  names.dialect = profile.dialect;
  const auto recheck = compiler::compile(profile.dialect, rewritten, compiler::LanguageOptions{}, catalog, names);
  if (!recheck || hasCompileError(*recheck)) return outcome;
  if (hadSemi) rewritten.push_back(';');
  outcome = SqlRewriteOutcome{true, treeCost, dagCost, totalSaved, ratio, std::move(ctes), std::move(rewritten)};
  return outcome;
}

} // namespace

DagExtractionResult extractDagWithCtes(const RelEGraph &egraph, EClassId root,
                                       const LogicalPlan &basePlan,
                                       compiler::DialectProfile target,
                                       const DagExtractionOptions &options,
                                       const RelDialectCostModel *customCost) {
  (void)options.requiredColorMask;
  DagExtractionResult result;
  result.extractedPlan = basePlan;
  const std::size_t nClasses = egraph.rawClassCount();
  if (root == kInvalidEClass || root >= nClasses) return result;

  const EClassId rootCls = egraph.find(root);
  const RelDialectCostModel model = customCost ? *customCost : RelDialectCostModel::forDialect(target);
  constexpr double kInf = std::numeric_limits<double>::infinity();

  // 1. Cycle-safe bottom-up tree cost pass over extractable nodes.
  std::vector<double> bestTreeCost(nClasses, kInf);
  std::vector<std::size_t> chosenIdx(nClasses, kInvalidIdx);
  for (std::size_t round = 0; round < nClasses + 1; ++round) {
    bool changed = false;
    for (std::size_t cid = 0; cid < nClasses; ++cid) {
      if (egraph.find(static_cast<EClassId>(cid)) != cid) continue;
      const auto &nodes = egraph.classNodes(static_cast<EClassId>(cid));
      for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (!egraph.canExtractNode(nodes[i])) continue;
        double c = egraph.evaluateNodeCost(nodes[i], model);
        bool valid = std::isfinite(c);
        for (EClassId ch : nodes[i].children) {
          if (ch >= nClasses || !std::isfinite(bestTreeCost[egraph.find(ch)])) { valid = false; break; }
          c += bestTreeCost[egraph.find(ch)];
        }
        if (valid && c + kEps < bestTreeCost[cid]) {
          bestTreeCost[cid] = c;
          chosenIdx[cid] = i;
          changed = true;
        }
      }
    }
    if (!changed) break;
  }
  if (!std::isfinite(bestTreeCost[rootCls]) || chosenIdx[rootCls] == kInvalidIdx) return result;
  result.treeCost = bestTreeCost[rootCls];

  // 2. Exact DAG evaluation & iterative sharing-aware local search.
  DagEval currentEval = evaluateDag(egraph, rootCls, chosenIdx, model);
  if (!currentEval.acyclic) return result;

  std::vector<EClassId> reachable;
  for (std::size_t round = 0; round < options.maxLocalSearchRounds; ++round) {
    bool improved = false;
    collectReachableCanonical(egraph, rootCls, chosenIdx, reachable);
    for (EClassId cid : reachable) {
      const auto &nodes = egraph.classNodes(cid);
      const std::size_t origIdx = chosenIdx[cid];
      if (nodes.size() <= 1 || origIdx == kInvalidIdx) continue;
      std::size_t bestAltIdx = origIdx;
      DagEval bestAltEval = currentEval;
      std::size_t bestAltHits = countSharedHits(egraph, cid, nodes[origIdx], currentEval.useCounts);
      for (std::size_t i = 0; i < nodes.size(); ++i) {
        if (i == origIdx || !egraph.canExtractNode(nodes[i])) continue;
        bool ok = true;
        for (EClassId ch : nodes[i].children) {
          if (ch >= nClasses || chosenIdx[egraph.find(ch)] == kInvalidIdx) { ok = false; break; }
        }
        if (!ok) continue;
        chosenIdx[cid] = i;
        DagEval candEval = evaluateDag(egraph, rootCls, chosenIdx, model);
        if (!candEval.acyclic) continue;
        const std::size_t hits = countSharedHits(egraph, cid, nodes[i], currentEval.useCounts);
        if (candEval.cost + kEps < bestAltEval.cost ||
            (std::fabs(candEval.cost - bestAltEval.cost) <= kEps && hits > bestAltHits)) {
          bestAltIdx = i;
          bestAltEval = std::move(candEval);
          bestAltHits = hits;
        }
      }
      chosenIdx[cid] = bestAltIdx;
      if (bestAltIdx != origIdx) { currentEval = std::move(bestAltEval); improved = true; }
    }
    if (!improved) break;
  }

  result.dagCost = currentEval.cost;
  result.costSaving = std::max(0.0, result.treeCost - result.dagCost);
  result.savingRatio = (result.treeCost > 0.0) ? (result.costSaving / result.treeCost) : 0.0;
  result.uniqueEClassesSelected = currentEval.uniqueClasses;
  result.totalNodeReferences = currentEval.totalRefs;
  result.extractedPlan = egraph.extractBestPlan(rootCls, basePlan, target, customCost);

  // 3. Shared-subplan CTE selection.
  if (options.maxExtractedCtes > 0 &&
      (options.minSavingRatio <= 0.0 || result.savingRatio + kEps >= options.minSavingRatio)) {
    std::vector<SharedSubplanCte> cands;
    for (const auto &kv : currentEval.useCounts) {
      const EClassId cid = kv.first;
      const std::size_t uses = kv.second;
      if (uses < 2 || cid >= nClasses || chosenIdx[cid] == kInvalidIdx) continue;
      const auto &nodes = egraph.classNodes(cid);
      if (chosenIdx[cid] >= nodes.size() || isBareLeafKind(nodes[chosenIdx[cid]].kind)) continue;
      const double single = bestTreeCost[cid];
      if (!std::isfinite(single) || single < options.minSubtreeCostForCte) continue;
      const double u = static_cast<double>(uses);
      const double saved = (u - 1.0) * single - options.cteMaterializeOverhead - u * options.cteScanCost;
      if (saved <= kEps) continue;
      cands.push_back(SharedSubplanCte{"", cid, uses, single, saved, ""});
    }
    std::sort(cands.begin(), cands.end(), [](const SharedSubplanCte &a, const SharedSubplanCte &b) {
      if (std::fabs(a.savedCost - b.savedCost) > kEps) return a.savedCost > b.savedCost;
      return a.eclass < b.eclass;
    });
    if (cands.size() > options.maxExtractedCtes) cands.resize(options.maxExtractedCtes);

    const bool canRender = supportsPlanSqlGeneration(target);
    for (std::size_t i = 0; i < cands.size(); ++i) {
      cands[i].cteName = "cte_" + std::to_string(i + 1);
      if (!canRender) continue;
      const LogicalPlan subPlan = egraph.extractBestPlan(cands[i].eclass, basePlan, target, customCost);
      if (subPlan.root != 0) {
        const auto rendered = renderUnifiedRelSql(subPlan, subPlan.root, target);
        if (rendered.diagnostics.empty() && !rendered.sql.empty()) cands[i].cteSql = rendered.sql;
      }
    }
    result.extractedCtes = std::move(cands);

    if (canRender && !result.extractedCtes.empty() && result.extractedPlan.root != 0) {
      const auto mainRendered = renderUnifiedRelSql(result.extractedPlan, result.extractedPlan.root, target);
      if (mainRendered.diagnostics.empty() && !mainRendered.sql.empty()) {
        bool allMatch = true;
        for (const auto &cte : result.extractedCtes) {
          if (cte.cteSql.empty() || !containsTokenSequence(mainRendered.sql, cte.cteSql)) {
            allMatch = false;
            break;
          }
        }
        if (allMatch) {
          const SqlRewriteOutcome rw = trySqlLevelCteRewrite(target, mainRendered.sql, nullptr, options, model);
          if (rw.valid) result.rewrittenWithCteSql = rw.rewrittenSql;
        }
      }
    }
  }
  return result;
}

DagExtractionResult extractDagWithCtesForSql(compiler::DialectProfile profile,
                                             std::string_view sql,
                                             const compiler::CatalogSnapshot *catalog,
                                             const DagExtractionOptions &options) {
  DagExtractionResult result;
  if (sql.empty()) return result;

  compiler::NameResolutionContext names;
  names.dialect = profile.dialect;
  const compiler::CatalogSnapshot *effectiveCatalog = catalog;
  auto comp = compiler::compile(profile.dialect, std::string(sql), compiler::LanguageOptions{}, effectiveCatalog, names);
  if ((!comp || hasCompileError(*comp)) && effectiveCatalog != nullptr) {
    effectiveCatalog = nullptr;
    comp = compiler::compile(profile.dialect, std::string(sql), compiler::LanguageOptions{}, nullptr, names);
  }
  if (!comp || hasCompileError(*comp)) return result;

  const RelDialectCostModel model = RelDialectCostModel::forDialect(profile);
  if (comp->model.roots.size() == 1) {
    LogicalPlan plan = buildLogicalPlan(comp->model);
    if (plan.root != 0) {
      lowerAllRelExpressionsToRex(plan, 32768, false, true);
      RelEGraph egraph;
      const EClassId rootCls = egraph.addPlan(plan, plan.root, effectiveCatalog);
      if (rootCls != kInvalidEClass) {
        egraph.saturate(RelEGraphLimits{4, 512, 256});
        result = extractDagWithCtes(egraph, rootCls, plan, profile, options, &model);
      } else {
        result.extractedPlan = std::move(plan);
      }
    }
  }

  SqlRewriteOutcome sqlRewrite = trySqlLevelCteRewrite(profile, sql, effectiveCatalog, options, model);
  if (!sqlRewrite.valid && effectiveCatalog != nullptr) {
    sqlRewrite = trySqlLevelCteRewrite(profile, sql, nullptr, options, model);
  }
  if (sqlRewrite.valid &&
      (result.rewrittenWithCteSql.empty() || sqlRewrite.costSaving > result.costSaving + kEps)) {
    result.treeCost = sqlRewrite.treeCost; result.dagCost = sqlRewrite.dagCost;
    result.costSaving = sqlRewrite.costSaving; result.savingRatio = sqlRewrite.savingRatio;
    result.extractedCtes = std::move(sqlRewrite.ctes);
    result.rewrittenWithCteSql = std::move(sqlRewrite.rewrittenSql);
  }
  return result;
}

} // namespace quesail::sql::optimizer
