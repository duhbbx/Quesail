// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/procedural_taint_ai.hpp"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <iterator>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {
namespace {

std::string toUpperAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    out.push_back(static_cast<char>(std::toupper(c)));
  }
  return out;
}

std::string toLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    out.push_back(static_cast<char>(std::tolower(c)));
  }
  return out;
}

bool isIdentChar(unsigned char c) noexcept {
  return std::isalnum(c) != 0 || c == '_' || c == '@' || c == '$';
}

std::string trimAscii(std::string_view s) {
  std::size_t b = 0;
  std::size_t e = s.size();
  while (b < e && std::isspace(static_cast<unsigned char>(s[b])) != 0) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1])) != 0) --e;
  return std::string(s.substr(b, e - b));
}

bool containsWordCI(std::string_view text, std::string_view word) {
  if (word.empty() || text.size() < word.size()) return false;
  const std::string up = toUpperAscii(text);
  const std::string uw = toUpperAscii(word);
  std::size_t pos = 0;
  while ((pos = up.find(uw, pos)) != std::string::npos) {
    const bool leftOk = (pos == 0) || !isIdentChar(static_cast<unsigned char>(up[pos - 1]));
    const std::size_t end = pos + uw.size();
    const bool rightOk = (end == up.size()) || !isIdentChar(static_cast<unsigned char>(up[end]));
    if (leftOk && rightOk) return true;
    ++pos;
  }
  return false;
}

std::string stripSingleQuotedLiterals(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  bool inStr = false;
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\'') {
      if (inStr && i + 1 < text.size() && text[i + 1] == '\'') {
        ++i;
        continue;
      }
      inStr = !inStr;
      out.push_back(' ');
      continue;
    }
    if (!inStr) out.push_back(text[i]);
  }
  return out;
}

std::vector<std::string> extractIdentifiers(std::string_view text) {
  const std::string stripped = stripSingleQuotedLiterals(text);
  std::vector<std::string> ids;
  std::size_t i = 0;
  while (i < stripped.size()) {
    const unsigned char c = static_cast<unsigned char>(stripped[i]);
    if (std::isalpha(c) != 0 || c == '_' || c == '@') {
      const std::size_t start = i++;
      while (i < stripped.size() && isIdentChar(static_cast<unsigned char>(stripped[i]))) {
        ++i;
      }
      ids.push_back(toLowerAscii(std::string_view(stripped).substr(start, i - start)));
    } else {
      ++i;
    }
  }
  return ids;
}

// Returns: 1 = always true, -1 = always false, 0 = unknown
int evaluateConstantCondition(std::string_view rawCond) {
  std::string cond = trimAscii(rawCond);
  while (cond.size() >= 2 && cond.front() == '(' && cond.back() == ')') {
    cond = trimAscii(std::string_view(cond).substr(1, cond.size() - 2));
  }
  std::string compact;
  compact.reserve(cond.size());
  for (unsigned char c : cond) {
    if (std::isspace(c) == 0) compact.push_back(static_cast<char>(std::toupper(c)));
  }
  if (compact == "FALSE" || compact == "1=0" || compact == "0=1" ||
      compact == "1!=1" || compact == "1<>1" || compact == "NULL=NULL" ||
      compact == "0=2" || compact == "2=1") {
    return -1;
  }
  if (compact == "TRUE" || compact == "1=1" || compact == "0=0" ||
      compact == "1!=0" || compact == "1<>0") {
    return 1;
  }
  return 0;
}

std::set<std::string> parseInputParameters(std::string_view headerSql) {
  std::set<std::string> params;
  const std::size_t open = headerSql.find('(');
  const std::size_t close = headerSql.rfind(')');
  if (open == std::string_view::npos || close == std::string_view::npos || close <= open) {
    return params;
  }
  const std::string_view paramList = headerSql.substr(open + 1, close - open - 1);
  std::size_t start = 0;
  int parenDepth = 0;
  for (std::size_t i = 0; i <= paramList.size(); ++i) {
    const bool atEnd = (i == paramList.size());
    if (!atEnd) {
      if (paramList[i] == '(') ++parenDepth;
      else if (paramList[i] == ')' && parenDepth > 0) --parenDepth;
    }
    if (atEnd || (paramList[i] == ',' && parenDepth == 0)) {
      std::string part = trimAscii(paramList.substr(start, i - start));
      start = i + 1;
      if (part.empty()) continue;
      // Extract first identifier as parameter name (skip leading IN/OUT/INOUT if any).
      std::vector<std::string> words = extractIdentifiers(part);
      if (words.empty()) continue;
      std::size_t idx = 0;
      while (idx < words.size() &&
             (words[idx] == "in" || words[idx] == "out" || words[idx] == "inout")) {
        ++idx;
      }
      if (idx < words.size()) {
        // Ignore OUT-only parameters? Keep all declared params unless strictly OUT.
        const bool isOutOnly = (words[0] == "out" && idx == 1);
        if (!isOutOnly) {
          params.insert(words[idx]);
        }
      }
    }
  }
  return params;
}

struct DeclaredVarInfo {
  std::string name;
  bool initialized = false;
};

std::vector<DeclaredVarInfo> parseDeclarations(const std::vector<std::string> &declarations) {
  std::vector<DeclaredVarInfo> out;
  for (const auto &decl : declarations) {
    std::string trimmed = trimAscii(decl);
    if (trimmed.empty()) continue;
    const std::string up = toUpperAscii(trimmed);
    if (up.rfind("CURSOR ", 0) == 0 || up.rfind("DECLARE CURSOR", 0) == 0 ||
        containsWordCI(up, "CURSOR FOR") || containsWordCI(up, "CURSOR IS")) {
      continue;
    }
    if (up.rfind("DECLARE ", 0) == 0) {
      trimmed = trimAscii(std::string_view(trimmed).substr(8));
    }
    const bool hasInit = (trimmed.find(":=") != std::string::npos) ||
                         (trimmed.find('=') != std::string::npos) ||
                         containsWordCI(trimmed, "DEFAULT");
    // Support comma-separated SQL Server declarations: DECLARE @a INT, @b INT = 1
    std::size_t start = 0;
    int paren = 0;
    for (std::size_t i = 0; i <= trimmed.size(); ++i) {
      const bool atEnd = (i == trimmed.size());
      if (!atEnd) {
        if (trimmed[i] == '(') ++paren;
        else if (trimmed[i] == ')' && paren > 0) --paren;
      }
      if (atEnd || (trimmed[i] == ',' && paren == 0)) {
        const std::string part = trimAscii(std::string_view(trimmed).substr(start, i - start));
        start = i + 1;
        const auto ids = extractIdentifiers(part);
        if (ids.empty()) continue;
        const std::string &name = ids[0];
        if (name == "type" || name == "subtype" || name == "exception" || name == "pragma") {
          continue;
        }
        const bool partInit = (part.find(":=") != std::string::npos) ||
                              (part.find('=') != std::string::npos) ||
                              containsWordCI(part, "DEFAULT") ||
                              (start == trimmed.size() + 1 && hasInit && paren == 0 &&
                               trimmed.find(',') == std::string::npos);
        out.push_back(DeclaredVarInfo{name, partInit});
      }
    }
  }
  return out;
}

bool parseAssignment(std::string_view text, std::string &lhsOut, std::string &rhsOut) {
  std::string t = trimAscii(text);
  const std::string up = toUpperAscii(t);
  if (up.rfind("SET ", 0) == 0) {
    t = trimAscii(std::string_view(t).substr(4));
  } else if (up.rfind("SELECT ", 0) == 0) {
    return false;
  }
  const std::size_t colonEq = t.find(":=");
  if (colonEq != std::string::npos) {
    lhsOut = toLowerAscii(trimAscii(std::string_view(t).substr(0, colonEq)));
    rhsOut = trimAscii(std::string_view(t).substr(colonEq + 2));
    return !lhsOut.empty();
  }
  const std::size_t eq = t.find('=');
  if (eq != std::string::npos && (eq == 0 || (t[eq - 1] != '<' && t[eq - 1] != '>' && t[eq - 1] != '!')) &&
      (eq + 1 >= t.size() || t[eq + 1] != '=')) {
    const std::string candidate = trimAscii(std::string_view(t).substr(0, eq));
    if (!candidate.empty() && std::all_of(candidate.begin(), candidate.end(),
                                          [](unsigned char c) { return isIdentChar(c); })) {
      lhsOut = toLowerAscii(candidate);
      rhsOut = trimAscii(std::string_view(t).substr(eq + 1));
      return true;
    }
  }
  return false;
}

bool isDynamicSqlSink(std::string_view upText) {
  return upText.find("EXECUTE IMMEDIATE") != std::string_view::npos ||
         upText.find("SP_EXECUTESQL") != std::string_view::npos ||
         upText.find("EXEC(") != std::string_view::npos ||
         upText.find("EXEC (") != std::string_view::npos ||
         upText.find("EXECUTE(") != std::string_view::npos ||
         upText.find("EXECUTE (") != std::string_view::npos ||
         (upText.rfind("EXECUTE ", 0) == 0 && upText.find("EXECUTE FUNCTION") == std::string_view::npos);
}

bool isSanitizedExpression(std::string_view upText) {
  return upText.find("QUOTE_IDENT") != std::string_view::npos ||
         upText.find("QUOTE_LITERAL") != std::string_view::npos ||
         upText.find("DBMS_ASSERT") != std::string_view::npos ||
         upText.find("FORMAT(") != std::string_view::npos;
}

bool usesBindOnlyExec(std::string_view upText) {
  // e.g. EXECUTE IMMEDIATE 'SELECT * FROM t WHERE id = :1' USING p_id
  // If string concatenation operators are absent and USING is present, safe.
  const bool hasConcat = upText.find("||") != std::string_view::npos ||
                         upText.find("CONCAT(") != std::string_view::npos ||
                         upText.find('+') != std::string_view::npos;
  return !hasConcat && (upText.find(" USING ") != std::string_view::npos);
}

bool isDmlText(std::string_view upText) {
  return containsWordCI(upText, "INSERT") ||
         containsWordCI(upText, "UPDATE") ||
         containsWordCI(upText, "DELETE") ||
         containsWordCI(upText, "MERGE");
}

struct FlowState {
  std::set<std::string> initializedVars;
  std::set<std::string> taintedVars;
  std::set<std::string> openCursors;
  bool hasPendingTxMutation = false;
};

FlowState intersectState(const FlowState &a, const FlowState &b) {
  FlowState out;
  std::set_intersection(a.initializedVars.begin(), a.initializedVars.end(),
                        b.initializedVars.begin(), b.initializedVars.end(),
                        std::inserter(out.initializedVars, out.initializedVars.begin()));
  // Taint and open cursors use may-analysis (union) so leaks/taint on any branch are caught.
  out.taintedVars = a.taintedVars;
  out.taintedVars.insert(b.taintedVars.begin(), b.taintedVars.end());
  out.openCursors = a.openCursors;
  out.openCursors.insert(b.openCursors.begin(), b.openCursors.end());
  out.hasPendingTxMutation = a.hasPendingTxMutation || b.hasPendingTxMutation;
  return out;
}

void buildNodeIndex(const RvsdgRoutineGraph &graph,
                    std::map<std::uint32_t, const RvsdgNode *> &byId) {
  for (const auto &n : graph.nodes) {
    byId[n.id] = &n;
  }
}

void analyzeNodeSequence(const std::vector<std::uint32_t> &ids,
                         const std::map<std::uint32_t, const RvsdgNode *> &byId,
                         const std::set<std::string> &declaredVars,
                         FlowState &state,
                         ProceduralAiReport &report,
                         std::set<std::string> &reportedUninit,
                         std::set<std::string> &reportedTaintSinks) {
  for (const std::uint32_t nid : ids) {
    const auto it = byId.find(nid);
    if (it == byId.end()) continue;
    const RvsdgNode &node = *it->second;
    const std::string upText = toUpperAscii(node.text);

    // Track cursors opened / closed on the node itself.
    for (const auto &c : node.cursorsOpened) {
      state.openCursors.insert(toLowerAscii(c));
    }
    for (const auto &c : node.cursorsClosed) {
      state.openCursors.erase(toLowerAscii(c));
    }
    if (node.touchesTx || isDmlText(upText)) {
      if (containsWordCI(upText, "COMMIT") || containsWordCI(upText, "ROLLBACK")) {
        state.hasPendingTxMutation = false;
      } else {
        state.hasPendingTxMutation = true;
      }
    }

    if (node.kind == RvsdgNodeKind::Gamma) {
      const int constVal = evaluateConstantCondition(node.condition);
      if (constVal == -1) {
        ++report.deadBranchCount;
        ProceduralAiFinding f;
        f.kind = ProceduralAiKind::DeadBranch;
        f.code = "RVSDG_AI_DEAD_BRANCH";
        f.message = "Conditional branch is always false (dead THEN branch): " + node.condition;
        f.nodeId = node.id;
        f.line = node.line;
        report.findings.push_back(std::move(f));
      } else if (constVal == 1 && !node.elseChildren.empty()) {
        ++report.deadBranchCount;
        ProceduralAiFinding f;
        f.kind = ProceduralAiKind::DeadBranch;
        f.code = "RVSDG_AI_DEAD_BRANCH";
        f.message = "Conditional branch is always true (dead ELSE branch): " + node.condition;
        f.nodeId = node.id;
        f.line = node.line;
        report.findings.push_back(std::move(f));
      }

      // Check condition reads for uninitialized variables.
      for (const auto &id : extractIdentifiers(node.condition)) {
        if (declaredVars.count(id) > 0 && state.initializedVars.count(id) == 0 &&
            reportedUninit.insert(id).second) {
          ProceduralAiFinding f;
          f.kind = ProceduralAiKind::UninitializedVariable;
          f.code = "RVSDG_AI_UNINIT_VAR";
          f.message = "Variable '" + id + "' may be uninitialized when evaluated in condition.";
          f.nodeId = node.id;
          f.line = node.line;
          f.variableOrCursor = id;
          report.findings.push_back(std::move(f));
        }
      }

      FlowState thenState = state;
      analyzeNodeSequence(node.children, byId, declaredVars, thenState, report,
                          reportedUninit, reportedTaintSinks);
      FlowState elseState = state;
      analyzeNodeSequence(node.elseChildren, byId, declaredVars, elseState, report,
                          reportedUninit, reportedTaintSinks);

      if (constVal == 1) {
        state = thenState;
      } else if (constVal == -1) {
        state = elseState;
      } else {
        state = intersectState(thenState, elseState);
      }
      continue;
    }

    if (node.kind == RvsdgNodeKind::TryCatch) {
      FlowState tryState = state;
      analyzeNodeSequence(node.children, byId, declaredVars, tryState, report,
                          reportedUninit, reportedTaintSinks);
      const bool tryHasTx = state.hasPendingTxMutation || tryState.hasPendingTxMutation;
      for (const auto &branch : node.exceptionBranches) {
        FlowState exState = tryState;
        bool hasRollbackOrRaise = false;
        for (const std::uint32_t bn : branch.bodyNodes) {
          const auto bit = byId.find(bn);
          if (bit == byId.end()) continue;
          const std::string bup = toUpperAscii(bit->second->text);
          if (containsWordCI(bup, "ROLLBACK") || containsWordCI(bup, "RAISE") ||
              containsWordCI(bup, "THROW") || containsWordCI(bup, "RESIGNAL")) {
            hasRollbackOrRaise = true;
          }
        }
        if (tryHasTx && !hasRollbackOrRaise) {
          ProceduralAiFinding f;
          f.kind = ProceduralAiKind::ExceptionMissingRollback;
          f.code = "RVSDG_AI_EXC_NO_ROLLBACK";
          f.message = "Exception handler '" + branch.condition +
                      "' does not ROLLBACK or re-RAISE after prior transactional/DML work.";
          f.nodeId = node.id;
          f.line = node.line;
          f.variableOrCursor = branch.condition;
          report.findings.push_back(std::move(f));
        }
        analyzeNodeSequence(branch.bodyNodes, byId, declaredVars, exState, report,
                            reportedUninit, reportedTaintSinks);
        tryState.taintedVars.insert(exState.taintedVars.begin(), exState.taintedVars.end());
        tryState.openCursors.insert(exState.openCursors.begin(), exState.openCursors.end());
      }
      state = tryState;
      continue;
    }

    if (node.kind == RvsdgNodeKind::Theta || node.kind == RvsdgNodeKind::Region ||
        node.kind == RvsdgNodeKind::CursorLoop || node.kind == RvsdgNodeKind::GotoStateMachine) {
      FlowState bodyState = state;
      analyzeNodeSequence(node.children, byId, declaredVars, bodyState, report,
                          reportedUninit, reportedTaintSinks);
      state.taintedVars.insert(bodyState.taintedVars.begin(), bodyState.taintedVars.end());
      state.openCursors.insert(bodyState.openCursors.begin(), bodyState.openCursors.end());
      state.hasPendingTxMutation = state.hasPendingTxMutation || bodyState.hasPendingTxMutation;
      continue;
    }

    // Simple node: check assignment, uninitialized reads, and dynamic SQL taint sink.
    std::string lhs, rhs;
    const bool isAssign = parseAssignment(node.text, lhs, rhs);
    if (isAssign) {
      const auto rhsIds = extractIdentifiers(rhs);
      for (const auto &id : rhsIds) {
        if (declaredVars.count(id) > 0 && state.initializedVars.count(id) == 0 &&
            reportedUninit.insert(id).second) {
          ProceduralAiFinding f;
          f.kind = ProceduralAiKind::UninitializedVariable;
          f.code = "RVSDG_AI_UNINIT_VAR";
          f.message = "Variable '" + id + "' may be read before initialization.";
          f.nodeId = node.id;
          f.line = node.line;
          f.variableOrCursor = id;
          report.findings.push_back(std::move(f));
        }
      }

      const std::string rhsUp = toUpperAscii(rhs);
      bool rhsTainted = false;
      for (const auto &id : rhsIds) {
        if (state.taintedVars.count(id) > 0) {
          rhsTainted = true;
          break;
        }
      }
      if (isSanitizedExpression(rhsUp)) {
        state.taintedVars.erase(lhs);
      } else if (rhsTainted) {
        state.taintedVars.insert(lhs);
      } else {
        state.taintedVars.erase(lhs);
      }
      state.initializedVars.insert(lhs);
    } else {
      // Check non-assignment statement for uninitialized variable reads.
      const auto ids = extractIdentifiers(node.text);
      for (const auto &id : ids) {
        if (declaredVars.count(id) > 0 && state.initializedVars.count(id) == 0 &&
            reportedUninit.insert(id).second) {
          ProceduralAiFinding f;
          f.kind = ProceduralAiKind::UninitializedVariable;
          f.code = "RVSDG_AI_UNINIT_VAR";
          f.message = "Variable '" + id + "' may be read before initialization.";
          f.nodeId = node.id;
          f.line = node.line;
          f.variableOrCursor = id;
          report.findings.push_back(std::move(f));
        }
      }
    }

    // Dynamic SQL injection taint sink detection.
    if (isDynamicSqlSink(upText) && !usesBindOnlyExec(upText) && !isSanitizedExpression(upText)) {
      const auto ids = extractIdentifiers(node.text);
      for (const auto &id : ids) {
        if (state.taintedVars.count(id) > 0) {
          const std::string sinkKey = std::to_string(node.id) + ":" + id;
          if (reportedTaintSinks.insert(sinkKey).second) {
            ProceduralAiFinding f;
            f.kind = ProceduralAiKind::DynamicSqlInjectionTaint;
            f.code = "RVSDG_AI_SQLI_TAINT";
            f.message = "Potential SQL injection: tainted variable/parameter '" + id +
                        "' flows into dynamic SQL execution without bind parameters or escaping.";
            f.nodeId = node.id;
            f.line = node.line;
            f.variableOrCursor = id;
            f.isSecurityCritical = true;
            report.findings.push_back(std::move(f));
          }
          break;
        }
      }
    }
  }
}

} // namespace

ProceduralAiReport analyzeProceduralRvsdg(const RvsdgRoutineGraph &graph) {
  ProceduralAiReport report;
  std::map<std::uint32_t, const RvsdgNode *> byId;
  buildNodeIndex(graph, byId);

  FlowState state;
  const std::set<std::string> params = parseInputParameters(graph.headerSql);
  for (const auto &p : params) {
    state.initializedVars.insert(p);
    state.taintedVars.insert(p);
  }

  std::set<std::string> declaredVars;
  for (const auto &decl : parseDeclarations(graph.declarations)) {
    declaredVars.insert(decl.name);
    if (decl.initialized) {
      state.initializedVars.insert(decl.name);
    }
  }

  std::set<std::string> reportedUninit;
  std::set<std::string> reportedTaintSinks;
  analyzeNodeSequence(graph.rootChildren, byId, declaredVars, state, report,
                      reportedUninit, reportedTaintSinks);

  for (const auto &c : state.openCursors) {
    report.liveCursorsAtExit.push_back(c);
    ProceduralAiFinding f;
    f.kind = ProceduralAiKind::CursorLeak;
    f.code = "RVSDG_AI_CURSOR_LEAK";
    f.message = "Cursor '" + c + "' may remain open on one or more exit paths.";
    f.variableOrCursor = c;
    report.findings.push_back(std::move(f));
  }

  for (const auto &tv : state.taintedVars) {
    report.taintedVariables.push_back(tv);
  }

  return report;
}

const char *proceduralAiKindName(ProceduralAiKind kind) noexcept {
  switch (kind) {
  case ProceduralAiKind::DeadBranch:
    return "DeadBranch";
  case ProceduralAiKind::UninitializedVariable:
    return "UninitializedVariable";
  case ProceduralAiKind::CursorLeak:
    return "CursorLeak";
  case ProceduralAiKind::ExceptionMissingRollback:
    return "ExceptionMissingRollback";
  case ProceduralAiKind::DynamicSqlInjectionTaint:
    return "DynamicSqlInjectionTaint";
  }
  return "Unknown";
}

} // namespace quesail::sql::compiler
