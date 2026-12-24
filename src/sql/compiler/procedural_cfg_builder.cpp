// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/ir/procedural_ir.hpp"
#include <algorithm>
#include <cctype>
#include <unordered_map>

namespace quesail::sql::ir {
namespace {

using namespace compiler;

constexpr std::size_t kMaxCfgBlocks = 4096;
constexpr int kMaxWalkDepth = 64;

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

std::string_view spanText(std::string_view src, SourceRange r) {
  if (!validSpan(src, r)) return {};
  return src.substr(r.begin, r.end - r.begin);
}

bool isIdentStart(unsigned char c) {
  return std::isalpha(c) || c == '_' || c == '@';
}

bool isIdentCont(unsigned char c) {
  return std::isalnum(c) || c == '_' || c == '$' || c == '#';
}

std::string_view leadingKeyword(std::string_view text) {
  std::size_t p = 0;
  while (p < text.size()) {
    while (p < text.size() && std::isspace(static_cast<unsigned char>(text[p]))) ++p;
    if (p + 1 < text.size() && text[p] == '-' && text[p + 1] == '-') {
      p += 2;
      while (p < text.size() && text[p] != '\n') ++p;
      continue;
    }
    if (p + 1 < text.size() && text[p] == '/' && text[p + 1] == '*') {
      p += 2;
      while (p + 1 < text.size() && !(text[p] == '*' && text[p + 1] == '/')) ++p;
      p = (p + 1 < text.size()) ? p + 2 : text.size();
      continue;
    }
    break;
  }
  const std::size_t start = p;
  while (p < text.size() && (std::isalnum(static_cast<unsigned char>(text[p])) ||
                             text[p] == '_' || text[p] == '$')) {
    ++p;
  }
  return text.substr(start, p - start);
}

bool equalsIgnoreCase(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (std::toupper(static_cast<unsigned char>(a[i])) !=
        std::toupper(static_cast<unsigned char>(b[i]))) {
      return false;
    }
  }
  return true;
}

void pushUniqueSym(std::vector<ProceduralSymbolId> &vec, ProceduralSymbolId id) {
  if (id == 0) return;
  if (std::find(vec.begin(), vec.end(), id) == vec.end()) {
    vec.push_back(id);
  }
}

void pushUniqueCursor(std::vector<ProceduralCursorId> &vec, ProceduralCursorId id) {
  if (id == 0) return;
  if (std::find(vec.begin(), vec.end(), id) == vec.end()) {
    vec.push_back(id);
  }
}

bool isSqlIntoTerminator(std::string_view lowerTok) {
  return lowerTok == "from" || lowerTok == "where" || lowerTok == "group" ||
         lowerTok == "having" || lowerTok == "order" || lowerTok == "limit" ||
         lowerTok == "offset" || lowerTok == "union" || lowerTok == "intersect" ||
         lowerTok == "except" || lowerTok == "returning" || lowerTok == "values" ||
         lowerTok == "join" || lowerTok == "inner" || lowerTok == "left" ||
         lowerTok == "right" || lowerTok == "full" || lowerTok == "cross" ||
         lowerTok == "for" || lowerTok == "bulk" || lowerTok == "strict";
}

void extractSymbolUses(
    std::string_view text,
    const std::unordered_map<std::string, ProceduralSymbolId> &symByLower,
    bool skipSqlIntoClause,
    std::vector<ProceduralSymbolId> &outUses) {
  if (text.empty() || symByLower.empty()) return;
  std::size_t i = 0;
  bool inIntoTargets = false;
  char prevSig = '\0';
  while (i < text.size()) {
    const unsigned char ch = static_cast<unsigned char>(text[i]);
    if (std::isspace(ch)) { ++i; continue; }
    if (text[i] == '-' && i + 1 < text.size() && text[i + 1] == '-') {
      i += 2;
      while (i < text.size() && text[i] != '\n') ++i;
      continue;
    }
    if (text[i] == '/' && i + 1 < text.size() && text[i + 1] == '*') {
      i += 2;
      while (i + 1 < text.size() && !(text[i] == '*' && text[i + 1] == '/')) ++i;
      i = (i + 1 < text.size()) ? i + 2 : text.size();
      continue;
    }
    if (text[i] == '\'') {
      ++i;
      while (i < text.size()) {
        if (text[i] == '\'') {
          if (i + 1 < text.size() && text[i + 1] == '\'') { i += 2; continue; }
          ++i;
          break;
        }
        ++i;
      }
      prevSig = '\'';
      continue;
    }
    if (text[i] == '"') {
      ++i;
      while (i < text.size() && text[i] != '"') ++i;
      if (i < text.size()) ++i;
      prevSig = '"';
      continue;
    }
    if (text[i] == ';') {
      inIntoTargets = false;
      prevSig = ';';
      ++i;
      continue;
    }
    if (isIdentStart(ch)) {
      const std::size_t start = i++;
      while (i < text.size() && isIdentCont(static_cast<unsigned char>(text[i]))) ++i;
      const std::string low = lowerAscii(text.substr(start, i - start));
      std::size_t look = i;
      while (look < text.size() && std::isspace(static_cast<unsigned char>(text[look]))) ++look;
      const bool followedByParen = (look < text.size() && text[look] == '(');
      if (skipSqlIntoClause) {
        if (low == "into") {
          inIntoTargets = true;
          prevSig = 'w';
          continue;
        }
        if (inIntoTargets) {
          if (isSqlIntoTerminator(low)) {
            inIntoTargets = (low == "strict");
          } else {
            prevSig = 'w';
            continue;
          }
        }
      }
      if (prevSig != '.' && !followedByParen) {
        const auto it = symByLower.find(low);
        if (it != symByLower.end()) {
          pushUniqueSym(outUses, it->second);
        }
      }
      prevSig = 'w';
      continue;
    }
    prevSig = text[i];
    ++i;
  }
}

bool isReraiseOrRollback(const RoutineAst &ast, std::uint32_t nodeId, std::string_view src,
                         int depth = 0) {
  if (nodeId == 0 || nodeId >= ast.nodes.size() || depth > 32) return false;
  const auto &node = ast.nodes[nodeId];
  switch (node.kind) {
  case ProceduralKind::Rethrow:
  case ProceduralKind::TsqlThrow:
  case ProceduralKind::FirebirdRaise:
  case ProceduralKind::MySqlResignal:
  case ProceduralKind::MySqlSignal:
    return true;
  case ProceduralKind::PostgresRaise:
    return !node.pgRaise || !node.pgRaise->level ||
           *node.pgRaise->level == PgRaiseLevel::Exception;
  case ProceduralKind::Sql: {
    const std::string_view kw = leadingKeyword(spanText(src, node.origin));
    if (equalsIgnoreCase(kw, "ROLLBACK")) return true;
    break;
  }
  default:
    break;
  }
  for (const auto cid : node.children) {
    if (isReraiseOrRollback(ast, cid, src, depth + 1)) return true;
  }
  return false;
}

bool isBroadHandlerCondition(const ProceduralAstNode &node) {
  if (node.kind == ProceduralKind::ExceptionHandler || node.kind == ProceduralKind::MySqlHandler) {
    for (const auto &cond : node.conditions) {
      if (cond.kind == ExceptionConditionKind::Others ||
          cond.kind == ExceptionConditionKind::SqlException) {
        return true;
      }
    }
  }
  return false;
}

struct LoopContext {
  CfgBlockId continueTarget = kInvalidCfgBlock;
  CfgBlockId breakTarget = kInvalidCfgBlock;
  std::string label;
};

class CfgBuilder {
public:
  CfgBuilder(const RoutineAst &ast, std::string_view source)
      : ast_(ast), source_(source) {
    cfg_.symbols = ast.symbols;
    cfg_.cursors = ast.cursors;
    cfg_.origin = ast.origin;
    for (std::size_t i = 1; i < ast.symbols.size(); ++i) {
      const auto &sym = ast.symbols[i];
      if (sym.name.empty()) continue;
      if (sym.kind == SymbolKind::Variable || sym.kind == SymbolKind::Parameter ||
          sym.kind == SymbolKind::OutputParameter || sym.kind == SymbolKind::LoopIndex ||
          sym.kind == SymbolKind::LoopRecord) {
        symByLower_.emplace(lowerAscii(sym.name), static_cast<ProceduralSymbolId>(i));
      }
    }
  }

  ProceduralCfg build(std::uint32_t rootNodeId) {
    cfg_.entryBlock = newBlock(ast_.origin);
    cfg_.exitBlock = newBlock(ast_.origin);
    if (rootNodeId == 0 || rootNodeId >= ast_.nodes.size()) {
      addEdge(cfg_.entryBlock, cfg_.exitBlock, CfgEdgeKind::Normal);
      return std::move(cfg_);
    }

    for (std::size_t i = 1; i < ast_.symbols.size(); ++i) {
      const auto &sym = ast_.symbols[i];
      if (!validSpan(source_, sym.initializer)) continue;
      std::vector<ProceduralSymbolId> initUses;
      extractSymbolUses(spanText(source_, sym.initializer), symByLower_, false, initUses);
      if (!initUses.empty()) {
        CfgStatement st;
        st.kind = CfgStatementKind::Assign;
        st.origin = sym.initializer;
        st.uses = std::move(initUses);
        st.defs.push_back(static_cast<ProceduralSymbolId>(i));
        appendStmt(cfg_.entryBlock, std::move(st));
      }
    }

    CfgBlockId cur = cfg_.entryBlock;
    const bool terminated = emitNode(rootNodeId, cur, /*depth=*/0);
    if (!terminated && cur != kInvalidCfgBlock && cur != cfg_.exitBlock) {
      addEdge(cur, cfg_.exitBlock, CfgEdgeKind::Normal);
    }
    return std::move(cfg_);
  }

private:
  const RoutineAst &ast_;
  std::string_view source_;
  ProceduralCfg cfg_;
  std::unordered_map<std::string, ProceduralSymbolId> symByLower_;
  std::vector<LoopContext> loops_;
  int loopDepth_ = 0;
  int handlerDepth_ = 0;

  CfgBlockId newBlock(SourceRange origin = {}) {
    if (cfg_.blocks.size() >= kMaxCfgBlocks) {
      cfg_.buildStats.truncated = true;
      return cfg_.exitBlock;
    }
    BasicBlock b;
    b.id = static_cast<CfgBlockId>(cfg_.blocks.size());
    b.inLoop = (loopDepth_ > 0);
    b.inExceptionHandler = (handlerDepth_ > 0);
    b.origin = origin;
    cfg_.blocks.push_back(std::move(b));
    ++cfg_.buildStats.blocksCreated;
    return static_cast<CfgBlockId>(cfg_.blocks.size() - 1);
  }

  void addEdge(CfgBlockId from, CfgBlockId to, CfgEdgeKind kind) {
    if (from == kInvalidCfgBlock || to == kInvalidCfgBlock) return;
    if (from >= cfg_.blocks.size() || to >= cfg_.blocks.size()) return;
    for (const auto &existing : cfg_.blocks[from].succs) {
      if (existing.to == to && existing.kind == kind) return;
    }
    cfg_.blocks[from].succs.push_back(CfgEdge{from, to, kind});
    cfg_.blocks[to].preds.push_back(from);
    ++cfg_.buildStats.edgesCreated;
  }

  void appendStmt(CfgBlockId blockId, CfgStatement st) {
    if (blockId == kInvalidCfgBlock || blockId >= cfg_.blocks.size()) return;
    BasicBlock &b = cfg_.blocks[blockId];
    if (!validSpan(source_, b.origin) && validSpan(source_, st.origin)) {
      b.origin = st.origin;
    }
    for (const auto d : st.defs) pushUniqueSym(b.defs, d);
    for (const auto u : st.uses) pushUniqueSym(b.uses, u);
    if (st.cursor != 0) {
      if (st.kind == CfgStatementKind::CursorOpen) {
        pushUniqueCursor(b.cursorDefs, st.cursor);
      } else if (st.kind == CfgStatementKind::CursorFetch ||
                 st.kind == CfgStatementKind::CursorClose) {
        pushUniqueCursor(b.cursorUses, st.cursor);
      }
    }
    if (st.isCommit) b.hasCommit = true;
    if (st.isBroadExceptionHandler) b.isBroadExceptionHandler = true;
    b.stmts.push_back(std::move(st));
  }

  void collectNodeWrites(const ProceduralAstNode &node,
                         std::vector<ProceduralSymbolId> &defs) const {
    if (node.kind == ProceduralKind::Assign || node.kind == ProceduralKind::NumericFor ||
        node.kind == ProceduralKind::QueryForSource || node.kind == ProceduralKind::ArrayForSource) {
      pushUniqueSym(defs, node.target);
    } else if (node.kind == ProceduralKind::Declare) {
      if (node.target > 0 && node.target < ast_.symbols.size() &&
          ast_.symbols[node.target].initializer.end >
              ast_.symbols[node.target].initializer.begin) {
        pushUniqueSym(defs, node.target);
      }
    }
    if (node.selectInto) {
      for (const auto sid : node.selectInto->targets) pushUniqueSym(defs, sid);
    }
    if (node.postgresDynamicInto) {
      for (const auto &t : node.postgresDynamicInto->targets) pushUniqueSym(defs, t.symbol);
    }
    if (node.firebirdReturningInto) {
      for (const auto &t : node.firebirdReturningInto->targets) pushUniqueSym(defs, t.symbol);
    }
    if (node.oracleDynamicSql) {
      for (const auto &t : node.oracleDynamicSql->targets) pushUniqueSym(defs, t.symbol);
      for (const auto &b : node.oracleDynamicSql->binds) {
        if (b.mode == ParameterMode::Out || b.mode == ParameterMode::InOut) {
          if (const auto *wt = std::get_if<ProceduralWriteTarget>(&b.value)) {
            pushUniqueSym(defs, wt->symbol);
          }
        }
      }
    }
    if (node.pgDiagnostics) {
      for (const auto &t : node.pgDiagnostics->targets) pushUniqueSym(defs, t.symbol);
    }
    if (node.mysqlDiagnostics) {
      for (const auto &t : node.mysqlDiagnostics->targets) {
        if (const auto *sid = std::get_if<ProceduralSymbolId>(&t.destination)) {
          pushUniqueSym(defs, *sid);
        }
      }
    }
    if (node.cursor) {
      for (const auto sid : node.cursor->targets) pushUniqueSym(defs, sid);
      for (const auto &d : node.cursor->destinations) pushUniqueSym(defs, d.symbol);
    }
    if (node.arrayFor) {
      for (const auto &t : node.arrayFor->targets) pushUniqueSym(defs, t.symbol);
    }
    if (node.queryFor) {
      for (const auto &t : node.queryFor->targets) pushUniqueSym(defs, t.symbol);
    }
  }

  CfgBlockId findLoopTarget(const std::string &label, bool isContinue) const {
    if (loops_.empty()) return kInvalidCfgBlock;
    if (!label.empty()) {
      const std::string low = lowerAscii(label);
      for (auto it = loops_.rbegin(); it != loops_.rend(); ++it) {
        if (lowerAscii(it->label) == low) {
          return isContinue ? it->continueTarget : it->breakTarget;
        }
      }
    }
    return isContinue ? loops_.back().continueTarget : loops_.back().breakTarget;
  }

  bool emitSequence(const std::vector<std::uint32_t> &children, CfgBlockId &cur, int depth) {
    bool terminated = false;
    for (const auto childId : children) {
      if (childId == 0 || childId >= ast_.nodes.size()) continue;
      if (terminated) {
        const auto &ch = ast_.nodes[childId];
        if (ch.kind != ProceduralKind::Null) {
          cur = newBlock(ch.origin);
          if (cfg_.buildStats.truncated) return true;
        }
      }
      if (emitNode(childId, cur, depth + 1)) {
        terminated = true;
      }
    }
    return terminated;
  }

  bool emitNode(std::uint32_t nodeId, CfgBlockId &cur, int depth) {
    if (nodeId == 0 || nodeId >= ast_.nodes.size() || depth > kMaxWalkDepth) {
      if (depth > kMaxWalkDepth) cfg_.buildStats.truncated = true;
      return false;
    }
    if (cfg_.buildStats.truncated) return true;
    ++cfg_.buildStats.astNodesVisited;
    const auto &node = ast_.nodes[nodeId];

    switch (node.kind) {
    case ProceduralKind::Null:
    case ProceduralKind::Declare:
    case ProceduralKind::CursorDeclare:
    case ProceduralKind::MySqlCondition:
    case ProceduralKind::SetNoCountOn:
    case ProceduralKind::SetNoCountOff:
    case ProceduralKind::OracleRefCursorDeclaration:
    case ProceduralKind::OracleRecordDeclaration:
    case ProceduralKind::OracleCollectionDeclaration:
    case ProceduralKind::SqlServerTableDeclaration:
      return false;

    case ProceduralKind::Block: {
      const CfgBlockId blockStart = cur;
      const bool terminated = emitSequence(node.children, cur, depth);
      if (node.handlers.empty()) return terminated;

      const CfgBlockId afterBlock = newBlock(node.origin);
      if (!terminated) addEdge(cur, afterBlock, CfgEdgeKind::Normal);
      bool allHandlersTerm = true;
      for (const auto hId : node.handlers) {
        CfgBlockId hEntry = newBlock(hId < ast_.nodes.size() ? ast_.nodes[hId].origin : node.origin);
        cfg_.blocks[hEntry].inExceptionHandler = true;
        addEdge(blockStart, hEntry, CfgEdgeKind::Exception);
        ++handlerDepth_;
        const bool hTerm = emitNode(hId, hEntry, depth + 1);
        --handlerDepth_;
        if (!hTerm) {
          addEdge(hEntry, afterBlock, CfgEdgeKind::Normal);
          allHandlersTerm = false;
        }
      }
      cur = afterBlock;
      return terminated && allHandlersTerm;
    }

    case ProceduralKind::ExceptionHandler:
    case ProceduralKind::MySqlHandler: {
      ++cfg_.buildStats.exceptionHandlersFound;
      const bool broad = isBroadHandlerCondition(node);
      bool swallows = false;
      if (broad) {
        bool hasEscape = false;
        for (const auto cid : node.children) {
          if (isReraiseOrRollback(ast_, cid, source_)) {
            hasEscape = true;
            break;
          }
        }
        swallows = !hasEscape;
      }
      if (swallows) {
        CfgStatement marker;
        marker.kind = CfgStatementKind::Other;
        marker.astNode = nodeId;
        marker.origin = node.origin;
        marker.isBroadExceptionHandler = true;
        appendStmt(cur, std::move(marker));
      }
      return emitSequence(node.children, cur, depth);
    }

    case ProceduralKind::TsqlTryCatch: {
      ++cfg_.buildStats.exceptionHandlersFound;
      const CfgBlockId tryStart = cur;
      const bool tryTerm = emitSequence(node.children, cur, depth);
      const CfgBlockId afterTry = newBlock(node.origin);
      if (!tryTerm) addEdge(cur, afterTry, CfgEdgeKind::Normal);
      CfgBlockId catchEntry = newBlock(node.origin);
      cfg_.blocks[catchEntry].inExceptionHandler = true;
      addEdge(tryStart, catchEntry, CfgEdgeKind::Exception);
      ++handlerDepth_;
      const bool catchTerm = emitSequence(node.otherwise, catchEntry, depth);
      --handlerDepth_;
      if (!catchTerm) addEdge(catchEntry, afterTry, CfgEdgeKind::Normal);
      cur = afterTry;
      return tryTerm && catchTerm;
    }

    case ProceduralKind::If: {
      CfgStatement cond;
      cond.kind = CfgStatementKind::Other;
      cond.astNode = nodeId;
      cond.origin = validSpan(source_, node.expression) ? node.expression : node.origin;
      extractSymbolUses(spanText(source_, node.expression), symByLower_, false, cond.uses);
      appendStmt(cur, std::move(cond));

      const CfgBlockId branchFrom = cur;
      const bool hasElse = node.hasElse || !node.otherwise.empty();

      CfgBlockId thenEntry = newBlock(node.origin);
      addEdge(branchFrom, thenEntry, CfgEdgeKind::TrueBranch);
      CfgBlockId thenCur = thenEntry;
      const bool thenTerm = emitSequence(node.children, thenCur, depth);

      CfgBlockId merge = newBlock(node.origin);
      if (!thenTerm) addEdge(thenCur, merge, CfgEdgeKind::Normal);

      bool elseTerm = false;
      if (hasElse) {
        CfgBlockId elseEntry = newBlock(node.origin);
        addEdge(branchFrom, elseEntry, CfgEdgeKind::FalseBranch);
        CfgBlockId elseCur = elseEntry;
        elseTerm = emitSequence(node.otherwise, elseCur, depth);
        if (!elseTerm) addEdge(elseCur, merge, CfgEdgeKind::Normal);
      } else {
        addEdge(branchFrom, merge, CfgEdgeKind::FalseBranch);
      }
      cur = merge;
      return thenTerm && elseTerm && hasElse;
    }

    case ProceduralKind::Case: {
      CfgStatement opSt;
      opSt.kind = CfgStatementKind::Other;
      opSt.astNode = nodeId;
      opSt.origin = node.origin;
      for (const auto oid : node.caseOperands) {
        if (oid < ast_.nodes.size()) {
          extractSymbolUses(spanText(source_, ast_.nodes[oid].expression), symByLower_, false,
                            opSt.uses);
        }
      }
      appendStmt(cur, std::move(opSt));

      CfgBlockId testCur = cur;
      const CfgBlockId merge = newBlock(node.origin);
      bool allTerm = node.hasElse && !node.children.empty();
      for (const auto brId : node.children) {
        if (brId >= ast_.nodes.size()) continue;
        const auto &br = ast_.nodes[brId];
        CfgStatement test;
        test.kind = CfgStatementKind::Other;
        test.astNode = brId;
        test.origin = validSpan(source_, br.expression) ? br.expression : br.origin;
        extractSymbolUses(spanText(source_, br.expression), symByLower_, false, test.uses);
        appendStmt(testCur, std::move(test));

        CfgBlockId bodyEntry = newBlock(br.origin);
        addEdge(testCur, bodyEntry, CfgEdgeKind::TrueBranch);
        CfgBlockId bodyCur = bodyEntry;
        const bool bTerm = emitSequence(br.children, bodyCur, depth + 1);
        if (!bTerm) {
          allTerm = false;
          addEdge(bodyCur, merge, CfgEdgeKind::Normal);
        }
        CfgBlockId nextTest = newBlock(br.origin);
        addEdge(testCur, nextTest, CfgEdgeKind::FalseBranch);
        testCur = nextTest;
      }
      if (!node.otherwise.empty()) {
        const bool eTerm = emitSequence(node.otherwise, testCur, depth);
        if (!eTerm) {
          allTerm = false;
          addEdge(testCur, merge, CfgEdgeKind::Normal);
        }
      } else {
        addEdge(testCur, merge, CfgEdgeKind::Normal);
      }
      cur = merge;
      return allTerm;
    }

    case ProceduralKind::Loop:
    case ProceduralKind::While:
    case ProceduralKind::Repeat:
    case ProceduralKind::NumericFor:
    case ProceduralKind::QueryFor:
    case ProceduralKind::ArrayFor: {
      ++cfg_.buildStats.loopsFound;
      CfgBlockId header = newBlock(node.origin);
      addEdge(cur, header, CfgEdgeKind::Normal);
      CfgBlockId afterLoop = newBlock(node.origin);
      ++loopDepth_;
      header = (header < cfg_.blocks.size()) ? header : cfg_.exitBlock;
      if (header < cfg_.blocks.size()) cfg_.blocks[header].inLoop = true;

      CfgStatement hdrStmt;
      hdrStmt.kind = CfgStatementKind::Other;
      hdrStmt.astNode = nodeId;
      hdrStmt.origin = validSpan(source_, node.expression) ? node.expression : node.origin;
      extractSymbolUses(spanText(source_, node.expression), symByLower_, false, hdrStmt.uses);
      collectNodeWrites(node, hdrStmt.defs);
      if (!hdrStmt.uses.empty() || !hdrStmt.defs.empty()) {
        appendStmt(header, std::move(hdrStmt));
      }

      if (node.kind == ProceduralKind::Repeat) {
        CfgBlockId bodyEntry = newBlock(node.origin);
        addEdge(header, bodyEntry, CfgEdgeKind::Normal);
        loops_.push_back(LoopContext{bodyEntry, afterLoop, node.loopLabel});
        CfgBlockId bodyCur = bodyEntry;
        const bool bTerm = emitSequence(node.children, bodyCur, depth);
        loops_.pop_back();
        if (!bTerm) {
          CfgBlockId condBlock = newBlock(node.expression);
          addEdge(bodyCur, condBlock, CfgEdgeKind::Normal);
          addEdge(condBlock, afterLoop, CfgEdgeKind::LoopExit);
          addEdge(condBlock, bodyEntry, CfgEdgeKind::LoopBack);
        }
      } else {
        CfgBlockId bodyEntry = newBlock(node.origin);
        if (node.kind == ProceduralKind::Loop) {
          addEdge(header, bodyEntry, CfgEdgeKind::Normal);
        } else {
          addEdge(header, bodyEntry, CfgEdgeKind::TrueBranch);
          addEdge(header, afterLoop, CfgEdgeKind::FalseBranch);
        }
        loops_.push_back(LoopContext{header, afterLoop, node.loopLabel});
        CfgBlockId bodyCur = bodyEntry;
        const bool bTerm = emitSequence(node.children, bodyCur, depth);
        loops_.pop_back();
        if (!bTerm) {
          addEdge(bodyCur, header, CfgEdgeKind::LoopBack);
        }
      }
      --loopDepth_;
      cur = afterLoop;
      return false;
    }

    case ProceduralKind::Exit:
    case ProceduralKind::Continue: {
      const bool conditional = validSpan(source_, node.expression);
      if (conditional) {
        CfgStatement test;
        test.kind = CfgStatementKind::Other;
        test.astNode = nodeId;
        test.origin = node.expression;
        extractSymbolUses(spanText(source_, node.expression), symByLower_, false, test.uses);
        appendStmt(cur, std::move(test));
      }
      const bool isCont = (node.kind == ProceduralKind::Continue);
      const CfgBlockId target = findLoopTarget(node.loopLabel, isCont);
      if (target != kInvalidCfgBlock) {
        addEdge(cur, target, isCont ? CfgEdgeKind::LoopBack : CfgEdgeKind::LoopExit);
      }
      if (conditional) {
        CfgBlockId fall = newBlock(node.origin);
        addEdge(cur, fall, CfgEdgeKind::FalseBranch);
        cur = fall;
        return false;
      }
      return true;
    }

    case ProceduralKind::Return:
    case ProceduralKind::FirebirdExit: {
      CfgStatement st;
      st.kind = CfgStatementKind::Return;
      st.astNode = nodeId;
      st.origin = node.origin;
      extractSymbolUses(spanText(source_, node.expression), symByLower_, false, st.uses);
      appendStmt(cur, std::move(st));
      addEdge(cur, cfg_.exitBlock, CfgEdgeKind::Return);
      return true;
    }

    case ProceduralKind::Rethrow:
    case ProceduralKind::TsqlThrow:
    case ProceduralKind::FirebirdRaise:
    case ProceduralKind::PostgresRaise: {
      CfgStatement st;
      st.kind = CfgStatementKind::Raise;
      st.astNode = nodeId;
      st.origin = node.origin;
      extractSymbolUses(spanText(source_, node.expression), symByLower_, false, st.uses);
      appendStmt(cur, std::move(st));
      const bool fatal = node.kind != ProceduralKind::PostgresRaise || !node.pgRaise ||
                         !node.pgRaise->level ||
                         *node.pgRaise->level == PgRaiseLevel::Exception;
      if (fatal) {
        addEdge(cur, cfg_.exitBlock, CfgEdgeKind::Exception);
        return true;
      }
      return false;
    }

    case ProceduralKind::Assign: {
      CfgStatement st;
      st.kind = CfgStatementKind::Assign;
      st.astNode = nodeId;
      st.origin = node.origin;
      if (node.sqlServerOperation != SqlServerScalarOperator::Assign && node.target != 0) {
        pushUniqueSym(st.uses, node.target);
      }
      extractSymbolUses(spanText(source_, node.expression), symByLower_, false, st.uses);
      if (node.target != 0) pushUniqueSym(st.defs, node.target);
      appendStmt(cur, std::move(st));
      return false;
    }

    case ProceduralKind::CursorOpen: {
      CfgStatement st;
      st.kind = CfgStatementKind::CursorOpen;
      st.astNode = nodeId;
      st.origin = node.origin;
      if (node.cursor) {
        st.cursor = node.cursor->cursor;
        if (node.cursor->variable != 0) pushUniqueSym(st.uses, node.cursor->variable);
        for (const auto &arg : node.cursor->arguments) {
          if (arg.expression != 0 && arg.expression < ast_.nodes.size()) {
            extractSymbolUses(spanText(source_, ast_.nodes[arg.expression].expression), symByLower_,
                              false, st.uses);
          }
        }
      }
      appendStmt(cur, std::move(st));
      return false;
    }

    case ProceduralKind::CursorFetch: {
      CfgStatement st;
      st.kind = CfgStatementKind::CursorFetch;
      st.astNode = nodeId;
      st.origin = node.origin;
      if (node.cursor) {
        st.cursor = node.cursor->cursor;
        if (node.cursor->variable != 0) pushUniqueSym(st.uses, node.cursor->variable);
        for (const auto sid : node.cursor->targets) pushUniqueSym(st.defs, sid);
        for (const auto &d : node.cursor->destinations) pushUniqueSym(st.defs, d.symbol);
      }
      appendStmt(cur, std::move(st));
      return false;
    }

    case ProceduralKind::CursorClose: {
      CfgStatement st;
      st.kind = CfgStatementKind::CursorClose;
      st.astNode = nodeId;
      st.origin = node.origin;
      if (node.cursor) {
        st.cursor = node.cursor->cursor;
        if (node.cursor->variable != 0) pushUniqueSym(st.uses, node.cursor->variable);
      }
      appendStmt(cur, std::move(st));
      return false;
    }

    case ProceduralKind::Sql: {
      const std::string_view text = spanText(source_, node.origin);
      const std::string_view kw = leadingKeyword(text);
      CfgStatement st;
      st.astNode = nodeId;
      st.origin = node.origin;
      if (equalsIgnoreCase(kw, "COMMIT")) {
        st.kind = CfgStatementKind::Commit;
        st.isCommit = true;
      } else if (equalsIgnoreCase(kw, "ROLLBACK")) {
        st.kind = CfgStatementKind::Rollback;
      } else {
        st.kind = CfgStatementKind::Sql;
        extractSymbolUses(text, symByLower_, /*skipSqlIntoClause=*/true, st.uses);
        collectNodeWrites(node, st.defs);
      }
      appendStmt(cur, std::move(st));
      return false;
    }

    default: {
      CfgStatement st;
      st.kind = (node.kind == ProceduralKind::OracleLocalSubprogram) ? CfgStatementKind::Call
                                                                     : CfgStatementKind::Other;
      st.astNode = nodeId;
      st.origin = node.origin;
      extractSymbolUses(spanText(source_, node.expression), symByLower_, false, st.uses);
      collectNodeWrites(node, st.defs);
      if (node.oracleDynamicSql) {
        for (const auto &b : node.oracleDynamicSql->binds) {
          if (b.mode == ParameterMode::In || b.mode == ParameterMode::InOut) {
            if (const auto *wt = std::get_if<ProceduralWriteTarget>(&b.value)) {
              pushUniqueSym(st.uses, wt->symbol);
            }
          }
        }
      }
      if (!st.uses.empty() || !st.defs.empty()) {
        appendStmt(cur, std::move(st));
      }
      return emitSequence(node.children, cur, depth);
    }
    }
  }
};

} // namespace

ProceduralCfg buildProceduralCfgFromRoot(const compiler::RoutineAst &ast,
                                         std::uint32_t rootNodeId,
                                         std::string_view source) {
  CfgBuilder builder(ast, source);
  return builder.build(rootNodeId);
}

ProceduralCfg buildProceduralCfg(const compiler::RoutineAst &ast,
                                 std::string_view source) {
  return buildProceduralCfgFromRoot(ast, ast.body, source);
}

ProceduralCfg buildProceduralCfg(const compiler::RoutineCompilation &rc,
                                 std::string_view source) {
  return buildProceduralCfgFromRoot(rc.ast, rc.ast.body, source);
}

ProceduralCfg buildProceduralCfgForPackageMember(const compiler::RoutineCompilation &rc,
                                                 std::size_t declarationIndex,
                                                 std::string_view source) {
  if (!rc.ast.oraclePackageBody ||
      declarationIndex >= rc.ast.oraclePackageBody->declarations.size()) {
    return {};
  }
  const auto *member = std::get_if<OraclePackageMember>(
      &rc.ast.oraclePackageBody->declarations[declarationIndex]);
  if (!member || member->body == 0) return {};
  return buildProceduralCfgFromRoot(rc.ast, member->body, source);
}

} // namespace quesail::sql::ir
