#include "quesail/sql/optimizer/procedural_flow.hpp"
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

bool isTrackedLocalVar(const ProceduralSymbol &sym) {
  if (sym.id == 0 || sym.kind != SymbolKind::Variable) return false;
  if (sym.constant || sym.record || sym.sqlServerTableVariable) return false;
  if (sym.oracleCollectionType != 0 || sym.oracleRecordType != 0 || sym.oracleRefCursorType != 0)
    return false;
  if (!sym.name.empty() && sym.name.front() == '_') return false;
  return true;
}

bool startsInitialized(const ProceduralSymbol &sym) {
  if (!isTrackedLocalVar(sym)) return true;
  if (sym.initializer.end > sym.initializer.begin) return true;
  // Cursors/records/complex types and variables whose name starts with OUT/INOUT are pre-bound
  return false;
}

bool containsSqlServerOutputBind(const ProceduralAstNode &node, ProceduralSymbolId id) {
  (void)node;
  (void)id;
  return false;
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

struct FlowContext {
  const RoutineCompilation &rc;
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

  FlowContext(const RoutineCompilation &r, std::string_view s)
      : rc(r),
        source(s),
        symCount(r.ast.symbols.size()),
        usedSymbols(symCount, false),
        uninitReported(symCount, false) {
    for (std::size_t i = 1; i < rc.ast.symbols.size(); ++i) {
      const auto &sym = rc.ast.symbols[i];
      if (sym.name.empty()) continue;
      if (sym.kind == SymbolKind::Variable || sym.kind == SymbolKind::Parameter) {
        localVarAndParamByLower.emplace(lowerAscii(sym.name), static_cast<ProceduralSymbolId>(i));
      }
    }
  }

  void markUsed(ProceduralSymbolId id) {
    if (id > 0 && id < symCount) usedSymbols[id] = true;
  }

  void emitDiag(DiagnosticSeverity sev, SourceRange range, std::string msg, std::string ruleId) {
    if (!validSpan(source, range)) {
      if (rc.ast.origin.begin < rc.ast.origin.end && rc.ast.origin.end <= source.size()) {
        range = rc.ast.origin;
      } else {
        return;
      }
    }
    const std::string key = ruleId + "|" + std::to_string(range.begin) + ":" +
                            std::to_string(range.end) + "|" + msg;
    if (dedup.insert(key).second) {
      diagnostics.push_back(Diagnostic{DiagnosticCode::InvalidQueryShape, range, std::move(msg),
                                       {}, {}, sev, std::move(ruleId)});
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
              isTrackedLocalVar(rc.ast.symbols[symId])) {
            // Skip plain variable name if this Assign's target happens to appear inside subscript AST
            uninitReported[symId] = true;
            emitDiag(DiagnosticSeverity::Warning,
                     validSpan(source, ex.origin) ? ex.origin : mNode.syntax.origin,
                     "Procedural variable '" + rc.ast.symbols[symId].name +
                         "' may be read before initialization",
                     "lint.proc_uninitialized_variable");
          }
        }
      }
    }
    if (checkUninitialized) {
      // RETURNING INTO targets become initialized after the DML executes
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

  void applyWrites(const ProceduralAstNode &node, std::vector<bool> &initState) {
    auto markInit = [&](ProceduralSymbolId id) {
      if (id > 0 && id < symCount) initState[id] = true;
    };
    if (node.kind == ProceduralKind::Assign ||
        node.kind == ProceduralKind::NumericFor ||
        node.kind == ProceduralKind::QueryForSource ||
        node.kind == ProceduralKind::ArrayForSource ||
        node.kind == ProceduralKind::Declare) {
      if (node.kind != ProceduralKind::Declare ||
          (node.target > 0 && node.target < symCount &&
           rc.ast.symbols[node.target].initializer.end >
               rc.ast.symbols[node.target].initializer.begin)) {
        markInit(node.target);
      }
    }
    if (node.selectInto) {
      for (const auto sid : node.selectInto->targets) markInit(sid);
    }
    if (node.postgresDynamicInto) {
      for (const auto &t : node.postgresDynamicInto->targets) markInit(t.symbol);
    }
    if (node.firebirdReturningInto) {
      for (const auto &t : node.firebirdReturningInto->targets) markInit(t.symbol);
    }
    if (node.oracleDynamicSql) {
      for (const auto &t : node.oracleDynamicSql->targets) markInit(t.symbol);
      for (const auto &b : node.oracleDynamicSql->binds) {
        if (b.mode == ParameterMode::In || b.mode == ParameterMode::InOut) {
          if (const auto *nId = std::get_if<std::uint32_t>(&b.value)) {
            (void)nId;
          } else if (const auto *wt = std::get_if<ProceduralWriteTarget>(&b.value)) {
            markUsed(wt->symbol);
          }
        }
        if (b.mode == ParameterMode::Out || b.mode == ParameterMode::InOut) {
          if (const auto *wt = std::get_if<ProceduralWriteTarget>(&b.value)) {
            markInit(wt->symbol);
          }
        }
      }
    }
    if (node.pgDiagnostics) {
      for (const auto &t : node.pgDiagnostics->targets) markInit(t.symbol);
    }
    if (node.mysqlDiagnostics) {
      for (const auto &t : node.mysqlDiagnostics->targets) {
        if (const auto *sid = std::get_if<ProceduralSymbolId>(&t.destination)) {
          markInit(*sid);
        }
      }
    }
    if (node.cursor) {
      for (const auto sid : node.cursor->targets) markInit(sid);
      for (const auto &dest : node.cursor->destinations) markInit(dest.symbol);
    }
    if (node.arrayFor) {
      for (const auto &t : node.arrayFor->targets) markInit(t.symbol);
    }
    if (node.queryFor) {
      for (const auto &t : node.queryFor->targets) markInit(t.symbol);
    }
    (void)containsSqlServerOutputBind(node, 0);
  }

  bool isDirectTerminator(const ProceduralAstNode &node) const {
    switch (node.kind) {
    case ProceduralKind::Return:
    case ProceduralKind::Rethrow:
    case ProceduralKind::TsqlThrow:
    case ProceduralKind::FirebirdExit:
    case ProceduralKind::FirebirdRaise:
      return true;
    case ProceduralKind::PostgresRaise:
      return !node.pgRaise || !node.pgRaise->level ||
             *node.pgRaise->level == PgRaiseLevel::Exception;
    case ProceduralKind::Exit:
    case ProceduralKind::Continue:
      return node.expression.end <= node.expression.begin;
    default:
      return false;
    }
  }

  std::vector<bool> intersectStates(const std::vector<bool> &a, const std::vector<bool> &b) const {
    std::vector<bool> out(symCount, false);
    for (std::size_t i = 0; i < symCount; ++i) {
      out[i] = a[i] && b[i];
    }
    return out;
  }

  // Returns true if the node unconditionally terminates control flow on all paths
  bool walkNode(std::uint32_t nodeId, std::vector<bool> &initState, int depth = 0) {
    if (nodeId == 0 || nodeId >= rc.ast.nodes.size() || depth > 64) return false;
    const auto &node = rc.ast.nodes[nodeId];

    switch (node.kind) {
    case ProceduralKind::Block: {
      bool terminated = false;
      bool emittedUnreach = false;
      const bool hasBlockHandlers = !node.handlers.empty();
      if (hasBlockHandlers) ++enclosingHandlerDepth;
      for (const auto childId : node.children) {
        if (childId >= rc.ast.nodes.size()) continue;
        const auto &child = rc.ast.nodes[childId];
        if (terminated && !emittedUnreach && child.kind != ProceduralKind::Null &&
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

    case ProceduralKind::If: {
      inspectExprReads(nodeId, initState, /*checkUninitialized=*/true);
      std::vector<bool> thenInit = initState;
      bool thenTerm = false;
      bool emittedThenUnreach = false;
      for (const auto childId : node.children) {
        if (childId >= rc.ast.nodes.size()) continue;
        const auto &child = rc.ast.nodes[childId];
        if (thenTerm && !emittedThenUnreach && child.kind != ProceduralKind::Null &&
            validSpan(source, child.origin)) {
          emittedThenUnreach = true;
          emitDiag(DiagnosticSeverity::Warning, child.origin,
                   "Unreachable statement after unconditional control transfer",
                   "lint.proc_unreachable_code");
        }
        if (walkNode(childId, thenInit, depth + 1)) thenTerm = true;
      }

      std::vector<bool> elseInit = initState;
      bool elseTerm = false;
      bool emittedElseUnreach = false;
      for (const auto childId : node.otherwise) {
        if (childId >= rc.ast.nodes.size()) continue;
        const auto &child = rc.ast.nodes[childId];
        if (elseTerm && !emittedElseUnreach && child.kind != ProceduralKind::Null &&
            validSpan(source, child.origin)) {
          emittedElseUnreach = true;
          emitDiag(DiagnosticSeverity::Warning, child.origin,
                   "Unreachable statement after unconditional control transfer",
                   "lint.proc_unreachable_code");
        }
        if (walkNode(childId, elseInit, depth + 1)) elseTerm = true;
      }

      const bool hasElseBranch = node.hasElse || !node.otherwise.empty();
      if (thenTerm && elseTerm && hasElseBranch) return true;
      if (thenTerm && hasElseBranch) {
        initState = std::move(elseInit);
      } else if (elseTerm && hasElseBranch) {
        initState = std::move(thenInit);
      } else if (hasElseBranch) {
        initState = intersectStates(thenInit, elseInit);
      }
      return false;
    }

    case ProceduralKind::Case: {
      inspectExprReads(nodeId, initState, /*checkUninitialized=*/true);
      std::vector<bool> joined;
      bool haveNonTermBranch = false;
      bool allTerm = node.hasElse && !node.children.empty();
      for (const auto branchId : node.children) {
        if (branchId >= rc.ast.nodes.size()) continue;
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

    case ProceduralKind::CaseWhen: {
      inspectExprReads(nodeId, initState, /*checkUninitialized=*/true);
      bool terminated = false;
      bool emittedUnreach = false;
      for (const auto childId : node.children) {
        if (childId >= rc.ast.nodes.size()) continue;
        const auto &child = rc.ast.nodes[childId];
        if (terminated && !emittedUnreach && child.kind != ProceduralKind::Null &&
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

    case ProceduralKind::While:
    case ProceduralKind::Loop:
    case ProceduralKind::Repeat:
    case ProceduralKind::NumericFor:
    case ProceduralKind::QueryFor:
    case ProceduralKind::ArrayFor:
    case ProceduralKind::MySqlSetAssignments: {
      inspectExprReads(nodeId, initState, /*checkUninitialized=*/true);
      std::vector<bool> bodyInit = initState;
      applyWrites(node, bodyInit);
      if (node.kind == ProceduralKind::MySqlSetAssignments) {
        for (const auto childId : node.children) walkNode(childId, initState, depth + 1);
        return false;
      }
      bool bodyTerm = false;
      bool emittedUnreach = false;
      ++loopDepth;
      for (const auto childId : node.children) {
        if (childId >= rc.ast.nodes.size()) continue;
        const auto &child = rc.ast.nodes[childId];
        if (bodyTerm && !emittedUnreach && child.kind != ProceduralKind::Null &&
            validSpan(source, child.origin)) {
          emittedUnreach = true;
          emitDiag(DiagnosticSeverity::Warning, child.origin,
                   "Unreachable statement after unconditional control transfer",
                   "lint.proc_unreachable_code");
        }
        if (walkNode(childId, bodyInit, depth + 1)) bodyTerm = true;
      }
      --loopDepth;
      return false;
    }

    case ProceduralKind::ExceptionHandler:
    case ProceduralKind::TsqlTryCatch: {
      const bool isTryCatch = (node.kind == ProceduralKind::TsqlTryCatch);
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

    case ProceduralKind::CursorOpen: {
      inspectExprReads(nodeId, initState, /*checkUninitialized=*/true);
      if (node.cursor) {
        if (node.cursor->variable) markUsed(node.cursor->variable);
        if (node.cursor->cursor != 0) {
          openedCursors.insert(node.cursor->cursor);
          if (firstOpenOrigin.find(node.cursor->cursor) == firstOpenOrigin.end()) {
            firstOpenOrigin[node.cursor->cursor] = node.origin;
          }
        }
        for (const auto &arg : node.cursor->arguments) {
          if (arg.expression) inspectExprReads(arg.expression, initState, /*checkUninitialized=*/true);
        }
      }
      for (const auto childId : node.children) walkNode(childId, initState, depth + 1);
      return false;
    }

    case ProceduralKind::CursorClose: {
      if (node.cursor) {
        if (node.cursor->variable) markUsed(node.cursor->variable);
        if (node.cursor->cursor != 0) {
          closedCursors.insert(node.cursor->cursor);
        }
      }
      return false;
    }

    case ProceduralKind::Sql: {
      inspectExprReads(nodeId, initState, /*checkUninitialized=*/true);
      if (nodeId < rc.model.nodes.size()) {
        const auto &mNode = rc.model.nodes[nodeId];

        // QSQL045: Unqualified name matches both a local variable/parameter and a table column.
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
                if (ex.kind != ExprKind::Name || ex.name.size() != 1) continue;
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
            // In dialects like PL/pgSQL with ErrorOnConflict, ambiguity stops IR lowering early
            // and records an ambiguity diagnostic on the conflicting identifier.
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

        // QSQL046: Oracle / PL/pgSQL SELECT INTO without an enclosing EXCEPTION handler.
        if ((rc.ast.dialect == Dialect::Oracle || rc.ast.dialect == Dialect::PostgreSQL) &&
            node.selectInto.has_value() && enclosingHandlerDepth == 0) {
          emitDiag(DiagnosticSeverity::Info,
                   validSpan(source, node.origin) ? node.origin : mNode.syntax.origin,
                   "SELECT INTO without an enclosing EXCEPTION handler may fail on NO_DATA_FOUND or TOO_MANY_ROWS",
                   "lint.proc_select_into_no_handler");
        }

        // QSQL047: COMMIT inside a procedural loop.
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
                     validSpan(source, node.origin) ? node.origin : rc.ast.origin,
                     "COMMIT inside a procedural loop increases transaction overhead and breaks atomicity; consider batching outside the loop",
                     "lint.proc_commit_in_loop");
          }
        }
      }

      for (const auto childId : node.children) walkNode(childId, initState, depth + 1);
      applyWrites(node, initState);
      return isDirectTerminator(node);
    }

    default: {
      inspectExprReads(nodeId, initState, /*checkUninitialized=*/true);
      for (const auto childId : node.children) walkNode(childId, initState, depth + 1);
      applyWrites(node, initState);
      return isDirectTerminator(node);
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
  if (!opts.enabled || rc.ast.body == 0 || rc.ast.nodes.empty()) return {};

  FlowContext ctx(rc, source);
  std::vector<bool> initState(rc.ast.symbols.size(), true);
  for (std::size_t i = 1; i < rc.ast.symbols.size(); ++i) {
    initState[i] = startsInitialized(rc.ast.symbols[i]);
  }

  ctx.walkNode(rc.ast.body, initState);

  if (rc.ast.oraclePackageBody) {
    for (const auto &decl : rc.ast.oraclePackageBody->declarations) {
      if (const auto *member = std::get_if<OraclePackageMember>(&decl)) {
        if (member->body != 0) {
          std::vector<bool> mInit(rc.ast.symbols.size(), true);
          for (std::size_t i = 1; i < rc.ast.symbols.size(); ++i) {
            mInit[i] = startsInitialized(rc.ast.symbols[i]);
          }
          ctx.walkNode(member->body, mInit);
        }
      }
    }
  }

  // QSQL041: unused local variables
  for (std::size_t i = 1; i < rc.ast.symbols.size(); ++i) {
    const auto &sym = rc.ast.symbols[i];
    if (!isTrackedLocalVar(sym) || ctx.usedSymbols[i]) continue;
    ctx.emitDiag(DiagnosticSeverity::Hint, sym.origin,
                 "Procedural variable '" + sym.name + "' is declared but never read",
                 "lint.proc_unused_variable");
  }

  // QSQL044: unclosed cursors
  for (const auto cid : ctx.openedCursors) {
    if (ctx.closedCursors.count(cid) != 0 || cid >= rc.ast.cursors.size()) continue;
    const auto &cur = rc.ast.cursors[cid];
    const auto openIt = ctx.firstOpenOrigin.find(cid);
    const SourceRange range = openIt != ctx.firstOpenOrigin.end() ? openIt->second : cur.origin;
    ctx.emitDiag(DiagnosticSeverity::Warning, range,
                 "Cursor '" + cur.name + "' is opened but never closed in this routine",
                 "lint.proc_unclosed_cursor");
  }

  return filterProceduralFlowDiagnostics(std::move(ctx.diagnostics), source, opts);
}

std::vector<Diagnostic> analyzeProceduralMemberFlow(const RoutineCompilation &rc,
                                                    std::size_t declarationIndex,
                                                    std::string_view source,
                                                    const LintOptions &opts) {
  if (!opts.enabled || !rc.ast.oraclePackageBody ||
      declarationIndex >= rc.ast.oraclePackageBody->declarations.size()) {
    return {};
  }
  const auto *member = std::get_if<OraclePackageMember>(
      &rc.ast.oraclePackageBody->declarations[declarationIndex]);
  if (!member || member->body == 0) return {};

  FlowContext ctx(rc, source);
  std::vector<bool> mInit(rc.ast.symbols.size(), true);
  for (std::size_t i = 1; i < rc.ast.symbols.size(); ++i) {
    mInit[i] = startsInitialized(rc.ast.symbols[i]);
  }
  ctx.walkNode(member->body, mInit);

  const auto inMember = [&](SourceRange r) {
    return member->origin.end <= member->origin.begin ||
           (r.begin >= member->origin.begin && r.end <= member->origin.end);
  };

  for (std::size_t i = 1; i < rc.ast.symbols.size(); ++i) {
    const auto &sym = rc.ast.symbols[i];
    if (!isTrackedLocalVar(sym) || ctx.usedSymbols[i]) continue;
    if (inMember(sym.origin)) {
      ctx.emitDiag(DiagnosticSeverity::Hint, sym.origin,
                   "Procedural variable '" + sym.name + "' is declared but never read",
                   "lint.proc_unused_variable");
    }
  }

  for (const auto cid : ctx.openedCursors) {
    if (ctx.closedCursors.count(cid) != 0 || cid >= rc.ast.cursors.size()) continue;
    const auto &cur = rc.ast.cursors[cid];
    const auto openIt = ctx.firstOpenOrigin.find(cid);
    const SourceRange range = openIt != ctx.firstOpenOrigin.end() ? openIt->second : cur.origin;
    if (inMember(range)) {
      ctx.emitDiag(DiagnosticSeverity::Warning, range,
                   "Cursor '" + cur.name + "' is opened but never closed in this routine",
                   "lint.proc_unclosed_cursor");
    }
  }

  return filterProceduralFlowDiagnostics(std::move(ctx.diagnostics), source, opts);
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
  if (rc.ast.body == 0 || rc.ast.nodes.empty()) return {};
  return analyzeProceduralFlow(rc, source, opts);
}

} // namespace quesail::sql::optimizer
