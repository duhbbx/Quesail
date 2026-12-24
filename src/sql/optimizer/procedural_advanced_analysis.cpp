// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/procedural_advanced_analysis.hpp"
#include <algorithm>
#include <cctype>
#include <set>
#include <unordered_set>

namespace quesail::sql::optimizer {
namespace {

std::string upperAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out) {
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::string sliceRange(std::string_view source, compiler::SourceRange r) {
  if (r.begin >= r.end || r.end > source.size()) return {};
  return std::string(source.substr(r.begin, r.end - r.begin));
}

bool containsWord(std::string_view upperText, std::string_view word) {
  std::size_t pos = 0;
  while ((pos = upperText.find(word, pos)) != std::string_view::npos) {
    const bool leftOk = pos == 0 || (!std::isalnum(static_cast<unsigned char>(upperText[pos - 1])) &&
                                     upperText[pos - 1] != '_');
    const std::size_t end = pos + word.size();
    const bool rightOk = end >= upperText.size() ||
                         (!std::isalnum(static_cast<unsigned char>(upperText[end])) &&
                          upperText[end] != '_');
    if (leftOk && rightOk) return true;
    pos = end;
  }
  return false;
}

bool hasSanitizerCall(std::string_view upperText) {
  return containsWord(upperText, "QUOTE_LITERAL") ||
         containsWord(upperText, "QUOTE_IDENT") ||
         containsWord(upperText, "QUOTE_NULLABLE") ||
         containsWord(upperText, "QUOTENAME") ||
         containsWord(upperText, "DBMS_ASSERT");
}

bool isDynamicSqlSink(std::string_view upperText, std::string &sinkKindOut) {
  if (containsWord(upperText, "EXECUTE") && containsWord(upperText, "IMMEDIATE")) {
    sinkKindOut = "EXECUTE IMMEDIATE";
    return true;
  }
  if (containsWord(upperText, "PREPARE") && containsWord(upperText, "FROM")) {
    sinkKindOut = "PREPARE ... FROM";
    return true;
  }
  if (containsWord(upperText, "SP_EXECUTESQL")) {
    sinkKindOut = "sp_executesql";
    return true;
  }
  if (containsWord(upperText, "EXECUTE")) {
    sinkKindOut = "EXECUTE";
    return true;
  }
  if (containsWord(upperText, "EXEC")) {
    sinkKindOut = "EXEC";
    return true;
  }
  return false;
}

std::string findSymbolName(const ir::ProceduralCfg &cfg, compiler::ProceduralSymbolId id) {
  for (const auto &sym : cfg.symbols) {
    if (sym.id == id) return sym.name;
  }
  return {};
}

std::string detectDmlVerb(std::string_view upperStmt) {
  if (containsWord(upperStmt, "UPDATE")) return "UPDATE";
  if (containsWord(upperStmt, "INSERT")) return "INSERT";
  if (containsWord(upperStmt, "DELETE")) return "DELETE";
  return {};
}

void detectRbarCursorLoops(const ir::ProceduralCfg &cfg,
                           std::string_view source,
                           std::vector<CursorToSetCandidate> &out,
                           std::vector<compiler::Diagnostic> &diags) {
  const std::string upSrc = upperAscii(source);
  for (const auto &block : cfg.blocks) {
    if (!block.inLoop) continue;
    bool hasTransactionControl = block.hasCommit;
    bool hasCursorActivity = !block.cursorUses.empty() || !block.cursorDefs.empty();
    std::string foundDml;
    compiler::SourceRange dmlRange = block.origin;
    for (const auto &st : block.stmts) {
      if (st.kind == ir::CfgStatementKind::Commit || st.kind == ir::CfgStatementKind::Rollback || st.isCommit) {
        hasTransactionControl = true;
      }
      if (st.kind == ir::CfgStatementKind::CursorOpen ||
          st.kind == ir::CfgStatementKind::CursorFetch ||
          st.kind == ir::CfgStatementKind::CursorClose) {
        hasCursorActivity = true;
      }
      if (st.kind == ir::CfgStatementKind::Sql && foundDml.empty()) {
        const std::string upStmt = upperAscii(sliceRange(source, st.origin));
        const std::string verb = detectDmlVerb(upStmt);
        if (!verb.empty()) {
          foundDml = verb;
          dmlRange = st.origin;
        }
      }
    }
    if (!hasCursorActivity && containsWord(upSrc, "FOR") && containsWord(upSrc, "LOOP") &&
        containsWord(upSrc, "SELECT")) {
      hasCursorActivity = true;
    }
    if (hasTransactionControl || !hasCursorActivity || foundDml.empty()) continue;

    std::string cursorLabel = "cursor";
    for (const auto cid : block.cursorUses) {
      for (const auto &c : cfg.cursors) {
        if (c.id == cid && !c.name.empty()) {
          cursorLabel = c.name;
          break;
        }
      }
    }
    CursorToSetCandidate cand;
    cand.loopBlock = block.id;
    cand.range = dmlRange.end > dmlRange.begin ? dmlRange : block.origin;
    cand.cursorName = cursorLabel;
    cand.dmlVerb = foundDml;
    cand.suggestedRewrite = foundDml == "UPDATE"
                                ? "MERGE INTO target USING (SELECT ...) s ON (...) WHEN MATCHED THEN UPDATE SET ..."
                                : (foundDml == "INSERT"
                                       ? "INSERT INTO target SELECT ... FROM ..."
                                       : "DELETE FROM target WHERE EXISTS (SELECT 1 FROM ...)");
    cand.rationale = "Row-by-row " + foundDml + " inside cursor loop has no COMMIT/ROLLBACK and can be replaced with a set-based statement.";

    compiler::Diagnostic d;
    d.code = compiler::DiagnosticCode::InvalidQueryShape;
    d.severity = compiler::DiagnosticSeverity::Warning;
    d.ruleId = "lint.proc_rbar_cursor_loop";
    d.range = cand.range;
    d.message = "RBAR cursor loop executing " + foundDml + " per row; consider set-based rewrite: " + cand.suggestedRewrite;
    const std::size_t lineStart = [&]() {
      std::size_t p = std::min(cand.range.begin, source.size());
      while (p > 0 && source[p - 1] != '\n') --p;
      return p;
    }();
    d.quickFixes.push_back(compiler::QuickFix{
        "fix.proc_rbar_cursor_to_set",
        "Insert set-based rewrite guidance comment",
        false,
        {compiler::TextEdit{{lineStart, lineStart},
                            "-- TODO(QSQL054): refactor cursor loop into set-based UPDATE/INSERT...SELECT\n"}}});
    diags.push_back(std::move(d));
    out.push_back(std::move(cand));
  }
}

void analyzeDynamicSqlTaint(const ir::ProceduralCfg &cfg,
                            const ProceduralSsaGraph &ssa,
                            std::string_view source,
                            std::vector<DynamicSqlTaintFinding> &out,
                            std::vector<compiler::Diagnostic> &diags) {
  (void)ssa;
  struct TaintOrigin {
    std::string sourceSymbol;
    std::vector<std::string> path;
  };
  std::unordered_map<compiler::ProceduralSymbolId, TaintOrigin> tainted;

  // Seed taint from routine parameters.
  for (const auto &sym : cfg.symbols) {
    if (sym.kind == compiler::SymbolKind::Parameter && sym.id != 0 && !sym.name.empty()) {
      tainted[sym.id] = TaintOrigin{sym.name, {sym.name}};
    }
  }

  // Fixed-point propagation across statements in CFG.
  for (std::size_t pass = 0; pass < 4; ++pass) {
    bool changed = false;
    for (const auto &block : cfg.blocks) {
      for (const auto &st : block.stmts) {
        if (st.kind != ir::CfgStatementKind::Assign || st.defs.empty()) continue;
        const std::string upText = upperAscii(sliceRange(source, st.origin));
        if (hasSanitizerCall(upText)) {
          for (const auto defSym : st.defs) {
            if (tainted.erase(defSym) > 0) changed = true;
          }
          continue;
        }
        const bool hasConcat = upText.find("||") != std::string::npos ||
                               upText.find('+') != std::string::npos ||
                               containsWord(upText, "CONCAT");
        for (const auto useSym : st.uses) {
          const auto it = tainted.find(useSym);
          if (it == tainted.end()) continue;
          if (!hasConcat && st.uses.size() == 1) {
            // Simple copy propagates taint directly.
          }
          for (const auto defSym : st.defs) {
            if (tainted.count(defSym)) continue;
            TaintOrigin next = it->second;
            const std::string defName = findSymbolName(cfg, defSym);
            if (!defName.empty()) next.path.push_back(defName);
            tainted[defSym] = std::move(next);
            changed = true;
          }
          break;
        }
      }
    }
    if (!changed) break;
  }

  // Also check literal source-level assignment fallback when CFG omits symbol uses.
  const std::size_t paramCount = static_cast<std::size_t>(std::count_if(
      cfg.symbols.begin(), cfg.symbols.end(), [](const auto &s) {
        return s.kind == compiler::SymbolKind::Parameter;
      }));
  if (tainted.size() == paramCount) {
    const std::string upSrc = upperAscii(source);
    for (const auto &sym : cfg.symbols) {
      if (sym.kind == compiler::SymbolKind::Parameter || sym.id == 0 || sym.name.empty()) continue;
      const std::string upDef = upperAscii(sym.name);
      const std::size_t assignPos = upSrc.find(upDef);
      if (assignPos == std::string::npos) continue;
      const std::size_t semi = upSrc.find(';', assignPos);
      const std::string_view stmt =
          std::string_view(upSrc).substr(assignPos, (semi == std::string::npos ? upSrc.size() : semi) - assignPos);
      if (hasSanitizerCall(stmt)) continue;
      for (const auto &param : cfg.symbols) {
        if (param.kind != compiler::SymbolKind::Parameter) continue;
        if (containsWord(stmt, upperAscii(param.name)) &&
            (stmt.find("||") != std::string_view::npos || stmt.find('+') != std::string_view::npos ||
             containsWord(stmt, "CONCAT"))) {
          tainted[sym.id] = TaintOrigin{param.name, {param.name, sym.name}};
          break;
        }
      }
    }
  }

  // Check dynamic SQL sinks.
  std::set<std::pair<ir::CfgBlockId, std::size_t>> reported;
  for (const auto &block : cfg.blocks) {
    for (const auto &st : block.stmts) {
      const std::string raw = sliceRange(source, st.origin);
      const std::string up = upperAscii(raw);
      std::string sinkKind;
      if (!isDynamicSqlSink(up, sinkKind)) continue;

      // Ignore parameterized execution that only passes variables through USING (no concat).
      const bool usesBind = containsWord(up, "USING") && up.find("||") == std::string::npos &&
                            up.find('+') == std::string::npos && !containsWord(up, "CONCAT");
      if (usesBind && st.origin.end > st.origin.begin) {
        const std::size_t usingPos = up.find("USING");
        const std::string_view sqlPart = std::string_view(up).substr(0, usingPos);
        bool taintedBeforeUsing = false;
        for (const auto &kv : tainted) {
          const std::string symName = findSymbolName(cfg, kv.first);
          if (!symName.empty() && containsWord(sqlPart, upperAscii(symName))) {
            taintedBeforeUsing = true;
            break;
          }
        }
        if (!taintedBeforeUsing) continue;
      }

      if (hasSanitizerCall(up)) continue;

      for (const auto &kv : tainted) {
        const bool usedByCfg = std::find(st.uses.begin(), st.uses.end(), kv.first) != st.uses.end();
        const std::string symName = findSymbolName(cfg, kv.first);
        const bool usedByText = !symName.empty() && containsWord(up, upperAscii(symName));
        if (!usedByCfg && !usedByText) continue;

        const auto key = std::make_pair(block.id, st.origin.begin);
        if (!reported.insert(key).second) continue;

        DynamicSqlTaintFinding f;
        f.sinkBlock = block.id;
        f.sinkRange = st.origin;
        f.sinkKind = sinkKind;
        f.sourceSymbol = kv.second.sourceSymbol;
        f.propagationPath = kv.second.path;
        f.propagationPath.push_back(sinkKind);

        std::string pathStr;
        for (std::size_t i = 0; i < f.propagationPath.size(); ++i) {
          if (i > 0) pathStr += " -> ";
          pathStr += f.propagationPath[i];
        }
        f.message = "Potential dynamic SQL injection: unsanitized taint path " + pathStr;

        compiler::Diagnostic d;
        d.code = compiler::DiagnosticCode::InvalidQueryShape;
        d.severity = compiler::DiagnosticSeverity::Warning;
        d.ruleId = "lint.proc_dynamic_sql_taint";
        d.range = f.sinkRange;
        d.message = f.message;
        const std::size_t lineStart = [&]() {
          std::size_t p = std::min(f.sinkRange.begin, source.size());
          while (p > 0 && source[p - 1] != '\n') --p;
          return p;
        }();
        d.quickFixes.push_back(compiler::QuickFix{
            "fix.proc_dynamic_sql_bind_params",
            "Insert parameterized dynamic SQL guidance comment",
            false,
            {compiler::TextEdit{{lineStart, lineStart},
                                "-- TODO(QSQL055): use bound parameters (USING / sp_executesql) instead of string concatenation\n"}}});
        diags.push_back(std::move(d));
        out.push_back(std::move(f));
        break;
      }
    }
  }
}

} // namespace

ProceduralRegionTree buildProceduralRegionTree(const ir::ProceduralCfg &cfg) {
  ProceduralRegionTree tree;
  ProceduralRegion root;
  root.id = 0;
  root.kind = ProceduralRegionKind::Sequence;
  root.parent = 0;
  root.range = cfg.origin;
  root.label = "root";
  tree.regions.push_back(std::move(root));
  tree.root = 0;

  for (const auto &block : cfg.blocks) {
    ProceduralRegionKind kind = ProceduralRegionKind::Sequence;
    std::string label = "seq";
    if (block.inExceptionHandler) {
      kind = ProceduralRegionKind::ExceptionHandler;
      label = "exception";
    } else if (block.inLoop) {
      kind = (!block.cursorUses.empty() || !block.cursorDefs.empty())
                 ? ProceduralRegionKind::CursorLoop
                 : ProceduralRegionKind::Loop;
      label = (kind == ProceduralRegionKind::CursorLoop) ? "cursor_loop" : "loop";
    } else if (block.succs.size() > 1) {
      kind = ProceduralRegionKind::Branch;
      label = "branch";
    }
    const std::uint32_t rid = static_cast<std::uint32_t>(tree.regions.size());
    ProceduralRegion r;
    r.id = rid;
    r.kind = kind;
    r.parent = 0;
    r.blocks.push_back(block.id);
    r.range = block.origin;
    r.label = std::move(label);
    tree.regions[0].children.push_back(rid);
    tree.regions.push_back(std::move(r));
  }
  return tree;
}

ProceduralSsaGraph buildProceduralSsa(const ir::ProceduralCfg &cfg) {
  // Braun et al. (2013) on-the-fly minimal SSA construction with trivial-phi
  // elimination (no precomputed dominator tree or dominance frontiers needed).
  ProceduralSsaGraph ssa;
  using SymId = compiler::ProceduralSymbolId;

  // currentDef[symbol][block] = version (0 = initial/entry value)
  std::unordered_map<SymId, std::unordered_map<ir::CfgBlockId, std::uint32_t>> currentDef;
  std::unordered_map<SymId, std::uint32_t> nextVer;
  struct PendingPhi {
    ir::CfgBlockId blockId = 0;
    SymId symbol = 0;
    std::uint32_t version = 0;
    bool removed = false;
    std::vector<std::pair<ir::CfgBlockId, std::uint32_t>> incoming;
  };
  std::vector<PendingPhi> phiPool;
  std::unordered_map<std::uint64_t, std::size_t> verToPhi;
  auto phiKey = [](SymId sym, std::uint32_t ver) -> std::uint64_t {
    return (static_cast<std::uint64_t>(sym) << 32) | ver;
  };

  auto freshVersion = [&](SymId sym) -> std::uint32_t {
    return ++nextVer[sym];
  };

  auto writeVariable = [&](SymId sym, ir::CfgBlockId block, std::uint32_t ver) {
    currentDef[sym][block] = ver;
  };

  // Iterative/bounded recursive readVariable matching Braun et al. Algorithm 2.
  std::unordered_map<ir::CfgBlockId, std::size_t> visiting;
  std::function<std::uint32_t(SymId, ir::CfgBlockId)> readVariable;
  auto tryRemoveTrivialPhi = [&](std::size_t phiIdx) -> std::uint32_t {
    PendingPhi &phi = phiPool[phiIdx];
    std::uint32_t same = 0;
    bool hasSame = false;
    for (const auto &in : phi.incoming) {
      if (in.second == phi.version || (hasSame && in.second == same)) continue;
      if (hasSame) return phi.version; // Non-trivial: at least two distinct operands
      same = in.second;
      hasSame = true;
    }
    if (!hasSame) return phi.version;
    phi.removed = true;
    ++ssa.trivialPhisEliminated;
    // Update currentDef slots pointing directly to the removed trivial phi.
    auto &symMap = currentDef[phi.symbol];
    for (auto &kv : symMap) {
      if (kv.second == phi.version) kv.second = same;
    }
    return same;
  };

  readVariable = [&](SymId sym, ir::CfgBlockId block) -> std::uint32_t {
    auto sIt = currentDef.find(sym);
    if (sIt != currentDef.end()) {
      auto bIt = sIt->second.find(block);
      if (bIt != sIt->second.end()) return bIt->second;
    }
    if (block >= cfg.blocks.size()) return 0;
    const auto &preds = cfg.blocks[block].preds;
    if (preds.empty()) {
      writeVariable(sym, block, 0);
      return 0;
    }
    if (preds.size() == 1) {
      if (visiting[block] > 2) return 0;
      ++visiting[block];
      const std::uint32_t val = readVariable(sym, preds.front());
      --visiting[block];
      writeVariable(sym, block, val);
      return val;
    }
    // Multiple predecessors: insert operandless Phi first to break cycles, then populate.
    const std::uint32_t ver = freshVersion(sym);
    writeVariable(sym, block, ver);
    PendingPhi phi;
    phi.blockId = block;
    phi.symbol = sym;
    phi.version = ver;
    const std::size_t idx = phiPool.size();
    phiPool.push_back(std::move(phi));
    verToPhi[phiKey(sym, ver)] = idx;

    std::vector<std::pair<ir::CfgBlockId, std::uint32_t>> operands;
    operands.reserve(preds.size());
    for (const auto predId : preds) {
      if (visiting[predId] > 2) {
        operands.emplace_back(predId, 0);
      } else {
        ++visiting[predId];
        operands.emplace_back(predId, readVariable(sym, predId));
        --visiting[predId];
      }
    }
    phiPool[idx].incoming = std::move(operands);
    return tryRemoveTrivialPhi(idx);
  };

  // Seed entry versions for declared symbols.
  for (const auto &sym : cfg.symbols) {
    if (sym.id != 0) {
      nextVer[sym.id] = 0;
      if (cfg.entryBlock != ir::kInvalidCfgBlock) {
        writeVariable(sym.id, cfg.entryBlock, 0);
      }
    }
  }

  // First pass: walk statements defining variables so branch defs are recorded.
  for (const auto &block : cfg.blocks) {
    for (std::size_t si = 0; si < block.stmts.size(); ++si) {
      const auto &st = block.stmts[si];
      std::vector<SsaValueRef> uses;
      uses.reserve(st.uses.size());
      for (const auto u : st.uses) {
        uses.push_back(SsaValueRef{u, readVariable(u, block.id)});
      }
      for (const auto d : st.defs) {
        const std::uint32_t v = freshVersion(d);
        writeVariable(d, block.id, v);
        ssa.defs.push_back(SsaDefSite{block.id, si, SsaValueRef{d, v}, uses, st.origin});
      }
    }
  }

  // Second pass: resolve block-level uses at merge blocks (triggers Braun Phi + trivial elimination).
  for (const auto &block : cfg.blocks) {
    if (block.preds.size() >= 2) {
      for (const auto symId : block.uses) {
        if (symId == 0) continue;
        (void)readVariable(symId, block.id);
      }
    }
  }

  for (const auto &phi : phiPool) {
    if (phi.removed) continue;
    SsaPhiNode out;
    out.blockId = phi.blockId;
    out.result = SsaValueRef{phi.symbol, phi.version};
    out.incoming.reserve(phi.incoming.size());
    for (const auto &in : phi.incoming) {
      out.incoming.emplace_back(in.first, SsaValueRef{phi.symbol, in.second});
    }
    ssa.phis.push_back(std::move(out));
  }
  ssa.latestVersion = std::move(nextVer);
  return ssa;
}

ProceduralAdvancedReport analyzeProceduralAdvanced(
    const compiler::RoutineCompilation &rc,
    std::string_view source) {
  ProceduralAdvancedReport report;
  const ir::ProceduralCfg cfg = ir::buildProceduralCfg(rc.ast, source);
  if (!cfg.valid()) return report;
  report.regions = buildProceduralRegionTree(cfg);
  report.ssa = buildProceduralSsa(cfg);
  detectRbarCursorLoops(cfg, source, report.rbarCandidates, report.diagnostics);
  analyzeDynamicSqlTaint(cfg, report.ssa, source, report.taintFindings, report.diagnostics);
  return report;
}

ProceduralAdvancedReport analyzeProceduralAdvancedSql(
    compiler::Dialect dialect,
    std::string_view source,
    const compiler::LanguageOptions &langOpts) {
  const auto rc = compiler::compileRoutine(dialect, std::string(source), langOpts);
  return analyzeProceduralAdvanced(rc, source);
}

} // namespace quesail::sql::optimizer
