// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/ir/procedural_ir.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"
#include <algorithm>
#include <cctype>
#include <unordered_map>
#include <vector>

namespace quesail::sql::ir {
namespace {

using namespace compiler;

constexpr std::size_t kMaxCfgBlocks = 4096;
constexpr int kMaxDepth = 64;

struct ProcTok {
  enum class Kind { Word, String, Number, Symbol };
  Kind kind = Kind::Word;
  std::string text;
  std::string upper;
  SourceRange range{};
};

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

bool isIdentStart(unsigned char c) {
  return std::isalpha(c) || c == '_' || c == '@';
}

bool isIdentCont(unsigned char c) {
  return std::isalnum(c) || c == '_' || c == '$' || c == '#';
}

void tokenizeSlice(std::string_view src, std::size_t baseOffset, std::vector<ProcTok> &out) {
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
    const std::size_t start = i;
    if (src[i] == '\'') {
      ++i;
      while (i < src.size()) {
        if (src[i] == '\'') {
          if (i + 1 < src.size() && src[i + 1] == '\'') { i += 2; continue; }
          ++i;
          break;
        }
        ++i;
      }
      out.push_back({ProcTok::Kind::String,
                     std::string(src.substr(start, i - start)),
                     {},
                     {baseOffset + start, baseOffset + i}});
      continue;
    }
    if (src[i] == '"') {
      ++i;
      while (i < src.size() && src[i] != '"') ++i;
      if (i < src.size()) ++i;
      const std::string inner =
          (i >= start + 2) ? std::string(src.substr(start + 1, i - start - 2)) : std::string{};
      out.push_back({ProcTok::Kind::Word,
                     inner,
                     toUpperAscii(inner),
                     {baseOffset + start, baseOffset + i}});
      continue;
    }
    if (src[i] == '$' && i + 1 < src.size()) {
      std::size_t tagEnd = i + 1;
      while (tagEnd < src.size() &&
             (std::isalnum(static_cast<unsigned char>(src[tagEnd])) || src[tagEnd] == '_')) {
        ++tagEnd;
      }
      if (tagEnd < src.size() && src[tagEnd] == '$') {
        const std::string_view tag = src.substr(i, tagEnd - i + 1);
        const std::size_t bodyStart = tagEnd + 1;
        const std::size_t closePos = src.find(tag, bodyStart);
        if (closePos != std::string_view::npos) {
          out.push_back({ProcTok::Kind::String,
                         std::string(src.substr(start, closePos + tag.size() - start)),
                         {},
                         {baseOffset + start, baseOffset + closePos + tag.size()}});
          i = closePos + tag.size();
          continue;
        }
      }
    }
    if (std::isdigit(ch)) {
      while (i < src.size() && (std::isdigit(static_cast<unsigned char>(src[i])) || src[i] == '.')) {
        ++i;
      }
      out.push_back({ProcTok::Kind::Number,
                     std::string(src.substr(start, i - start)),
                     {},
                     {baseOffset + start, baseOffset + i}});
      continue;
    }
    if (isIdentStart(ch)) {
      ++i;
      while (i < src.size() && isIdentCont(static_cast<unsigned char>(src[i]))) ++i;
      const std::string_view raw = src.substr(start, i - start);
      out.push_back({ProcTok::Kind::Word,
                     std::string(raw),
                     toUpperAscii(raw),
                     {baseOffset + start, baseOffset + i}});
      continue;
    }
    if (src[i] == ':' && i + 1 < src.size() && src[i + 1] == '=') {
      i += 2;
      out.push_back({ProcTok::Kind::Symbol, ":=", {}, {baseOffset + start, baseOffset + i}});
      continue;
    }
    if ((src[i] == '<' || src[i] == '>' || src[i] == '!') && i + 1 < src.size() &&
        src[i + 1] == '=') {
      i += 2;
      out.push_back({ProcTok::Kind::Symbol,
                     std::string(src.substr(start, 2)),
                     {},
                     {baseOffset + start, baseOffset + i}});
      continue;
    }
    if (src[i] == '<' && i + 1 < src.size() && src[i + 1] == '>') {
      i += 2;
      out.push_back({ProcTok::Kind::Symbol, "<>", {}, {baseOffset + start, baseOffset + i}});
      continue;
    }
    ++i;
    out.push_back({ProcTok::Kind::Symbol,
                   std::string(src.substr(start, 1)),
                   {},
                   {baseOffset + start, baseOffset + i}});
  }
}

std::string_view dollarQuoteBody(std::string_view raw, std::size_t &bodyOffset) {
  bodyOffset = 0;
  if (raw.size() < 2 || raw.front() != '$') return {};
  const std::size_t closeFirst = raw.find('$', 1);
  if (closeFirst == std::string_view::npos) return {};
  for (std::size_t k = 1; k < closeFirst; ++k) {
    const unsigned char ch = static_cast<unsigned char>(raw[k]);
    if (!std::isalnum(ch) && ch != '_') return {};
  }
  const std::string_view tag = raw.substr(0, closeFirst + 1);
  bodyOffset = tag.size();
  if (raw.size() >= tag.size() * 2 && raw.substr(raw.size() - tag.size()) == tag) {
    return raw.substr(tag.size(), raw.size() - tag.size() * 2);
  }
  // Support unterminated dollar-quoted bodies while editing incomplete routines.
  return raw.substr(tag.size());
}

void collectGreenTokens(cst::SyntaxRef ref, std::vector<ProcTok> &out, std::size_t depth = 0) {
  if (!ref || depth > 96) return;
  if (ref.isToken()) {
    const auto k = ref.kind();
    const auto *gt = ref.greenToken();
    if (!gt) return;
    if (k == cst::SyntaxKind::EndOfFile) {
      std::size_t off = ref.offset();
      for (std::size_t ti = 0; ti < gt->leadingTrivia.size(); ++ti) {
        const auto &tr = gt->leadingTrivia[ti];
        if (tr.kind == cst::SyntaxKind::OpaqueTrivia && !tr.text.empty() && tr.text.front() == '$') {
          std::size_t bodyOff = 0;
          const std::size_t startOff = off;
          std::string joined = tr.text;
          for (std::size_t tj = ti + 1; tj < gt->leadingTrivia.size(); ++tj) {
            joined += gt->leadingTrivia[tj].text;
          }
          const std::string_view inner = dollarQuoteBody(joined, bodyOff);
          if (!inner.empty()) {
            tokenizeSlice(inner, startOff + bodyOff, out);
            break;
          }
        }
        off += tr.text.size();
      }
      return;
    }
    if (gt->tokenKind == TokenKind::Comment || gt->tokenKind == TokenKind::End) return;
    const std::string_view txt = ref.text();
    if (txt.empty()) return;
    const SourceRange r = ref.textRange();
    if (gt->tokenKind == TokenKind::String) {
      std::size_t bodyOff = 0;
      const std::string_view inner = dollarQuoteBody(txt, bodyOff);
      if (!inner.empty()) {
        tokenizeSlice(inner, r.begin + bodyOff, out);
        return;
      }
      out.push_back({ProcTok::Kind::String, std::string(txt), {}, r});
    } else if (gt->tokenKind == TokenKind::Number) {
      out.push_back({ProcTok::Kind::Number, std::string(txt), {}, r});
    } else if (gt->tokenKind == TokenKind::Symbol || k == cst::SyntaxKind::Semicolon) {
      out.push_back({ProcTok::Kind::Symbol, std::string(txt), {}, r});
    } else {
      const std::string_view unq = gt->value.empty() ? txt : std::string_view(gt->value);
      out.push_back({ProcTok::Kind::Word, std::string(unq), toUpperAscii(unq), r});
    }
    return;
  }
  for (const auto child : ref.children()) {
    collectGreenTokens(child, out, depth + 1);
  }
}

void pushUniqueSym(std::vector<ProceduralSymbolId> &vec, ProceduralSymbolId id) {
  if (id == 0) return;
  if (std::find(vec.begin(), vec.end(), id) == vec.end()) vec.push_back(id);
}

void pushUniqueCur(std::vector<ProceduralCursorId> &vec, ProceduralCursorId id) {
  if (id == 0) return;
  if (std::find(vec.begin(), vec.end(), id) == vec.end()) vec.push_back(id);
}

bool isSqlIntoStop(const std::string &u) {
  return u == "FROM" || u == "WHERE" || u == "GROUP" || u == "HAVING" || u == "ORDER" ||
         u == "LIMIT" || u == "OFFSET" || u == "UNION" || u == "INTERSECT" || u == "EXCEPT" ||
         u == "RETURNING" || u == "VALUES" || u == "JOIN" || u == "INNER" || u == "LEFT" ||
         u == "RIGHT" || u == "FULL" || u == "CROSS" || u == "FOR" || u == "BULK" || u == "STRICT";
}

class CstCfgBuilder {
public:
  explicit CstCfgBuilder(const std::vector<ProcTok> &tokens) : toks_(tokens) {
    cfg_.symbols.emplace_back(); // Reserve 0
    cfg_.cursors.emplace_back(); // Reserve 0
  }

  ProceduralCfg build() {
    if (toks_.empty()) return cfg_;
    cfg_.origin = {toks_.front().range.begin, toks_.back().range.end};
    cfg_.entryBlock = newBlock(cfg_.origin, false, false);
    cfg_.exitBlock = newBlock({cfg_.origin.end, cfg_.origin.end}, false, false);

    parseHeaderParams();
    std::size_t pos = findTopLevelDeclareOrBegin();
    if (pos < toks_.size() && isWord(pos, "DECLARE")) {
      ++pos;
      parseDeclarations(pos);
    } else if (pos < toks_.size() && (isWord(pos, "IS") || isWord(pos, "AS"))) {
      ++pos;
      parseDeclarations(pos);
    }

    if (pos < toks_.size() && isWord(pos, "BEGIN")) {
      ++pos;
    }
    CfgBlockId cur = cfg_.entryBlock;
    cur = parseStatements(pos, cur, false, false, 0, true);
    if (cur != kInvalidCfgBlock) {
      addEdge(cur, cfg_.exitBlock, CfgEdgeKind::Normal);
    }
    cfg_.buildStats.blocksCreated = cfg_.blocks.size();
    for (const auto &b : cfg_.blocks) {
      cfg_.buildStats.edgesCreated += b.succs.size();
    }
    return cfg_;
  }

private:
  const std::vector<ProcTok> &toks_;
  ProceduralCfg cfg_;
  std::unordered_map<std::string, ProceduralSymbolId> symByLower_;
  std::unordered_map<std::string, ProceduralCursorId> curByLower_;

  bool at(std::size_t i) const { return i < toks_.size(); }
  bool isWord(std::size_t i, std::string_view upper) const {
    return at(i) && toks_[i].kind == ProcTok::Kind::Word && toks_[i].upper == upper;
  }
  bool isSym(std::size_t i, std::string_view sym) const {
    return at(i) && toks_[i].kind == ProcTok::Kind::Symbol && toks_[i].text == sym;
  }

  CfgBlockId newBlock(SourceRange origin, bool inLoop, bool inExc) {
    if (cfg_.blocks.size() >= kMaxCfgBlocks) {
      cfg_.buildStats.truncated = true;
      return kInvalidCfgBlock;
    }
    BasicBlock b;
    b.id = static_cast<CfgBlockId>(cfg_.blocks.size());
    b.origin = origin;
    b.inLoop = inLoop;
    b.inExceptionHandler = inExc;
    cfg_.blocks.push_back(std::move(b));
    return static_cast<CfgBlockId>(cfg_.blocks.size() - 1);
  }

  void addEdge(CfgBlockId from, CfgBlockId to, CfgEdgeKind kind) {
    if (from == kInvalidCfgBlock || to == kInvalidCfgBlock) return;
    if (from >= cfg_.blocks.size() || to >= cfg_.blocks.size()) return;
    cfg_.blocks[from].succs.push_back({from, to, kind});
    cfg_.blocks[to].preds.push_back(from);
  }

  ProceduralSymbolId addSymbol(const std::string &name,
                               SymbolKind kind,
                               SourceRange origin,
                               SourceRange initRange = {}) {
    const std::string key = toLowerAscii(name);
    if (const auto it = symByLower_.find(key); it != symByLower_.end()) {
      return it->second;
    }
    ProceduralSymbol sym;
    sym.id = static_cast<ProceduralSymbolId>(cfg_.symbols.size());
    sym.kind = kind;
    sym.name = name;
    sym.origin = origin;
    sym.initializer = initRange;
    cfg_.symbols.push_back(std::move(sym));
    symByLower_.emplace(key, static_cast<ProceduralSymbolId>(cfg_.symbols.size() - 1));
    return static_cast<ProceduralSymbolId>(cfg_.symbols.size() - 1);
  }

  ProceduralCursorId addCursor(const std::string &name, SourceRange origin) {
    const std::string key = toLowerAscii(name);
    if (const auto it = curByLower_.find(key); it != curByLower_.end()) {
      return it->second;
    }
    ProceduralCursor cur;
    cur.id = static_cast<ProceduralCursorId>(cfg_.cursors.size());
    cur.name = name;
    cur.origin = origin;
    cfg_.cursors.push_back(std::move(cur));
    curByLower_.emplace(key, static_cast<ProceduralCursorId>(cfg_.cursors.size() - 1));
    return static_cast<ProceduralCursorId>(cfg_.cursors.size() - 1);
  }

  void emitStmt(CfgBlockId blockId, CfgStatement st) {
    if (blockId == kInvalidCfgBlock || blockId >= cfg_.blocks.size()) return;
    auto &blk = cfg_.blocks[blockId];
    for (const auto d : st.defs) pushUniqueSym(blk.defs, d);
    for (const auto u : st.uses) pushUniqueSym(blk.uses, u);
    if (st.cursor != 0) {
      if (st.kind == CfgStatementKind::CursorOpen || st.kind == CfgStatementKind::CursorClose) {
        pushUniqueCur(blk.cursorDefs, st.cursor);
      } else {
        pushUniqueCur(blk.cursorUses, st.cursor);
      }
    }
    if (st.isCommit) blk.hasCommit = true;
    blk.stmts.push_back(std::move(st));
  }

  void collectUses(std::size_t from, std::size_t to, bool skipSqlInto,
                   std::vector<ProceduralSymbolId> &uses,
                   std::vector<ProceduralSymbolId> *intoDefs = nullptr) {
    bool inInto = false;
    for (std::size_t i = from; i < to && at(i); ++i) {
      const auto &t = toks_[i];
      if (t.kind != ProcTok::Kind::Word) continue;
      if (skipSqlInto) {
        if (t.upper == "INTO") { inInto = true; continue; }
        if (inInto) {
          if (isSqlIntoStop(t.upper)) {
            inInto = (t.upper == "STRICT");
          } else {
            if (intoDefs) {
              if (const auto it = symByLower_.find(toLowerAscii(t.text)); it != symByLower_.end()) {
                pushUniqueSym(*intoDefs, it->second);
              }
            }
            continue;
          }
        }
      }
      const bool prevDot = (i > from && isSym(i - 1, "."));
      const bool nextParen = (i + 1 < to && isSym(i + 1, "("));
      if (!prevDot && !nextParen) {
        if (const auto it = symByLower_.find(toLowerAscii(t.text)); it != symByLower_.end()) {
          pushUniqueSym(uses, it->second);
        }
      }
    }
  }

  void parseHeaderParams() {
    if (!at(0) || !isWord(0, "CREATE")) return;
    std::size_t i = 0;
    while (at(i) && !isWord(i, "PROCEDURE") && !isWord(i, "FUNCTION")) ++i;
    if (!at(i)) return;
    while (at(i) && !isSym(i, "(") && !isWord(i, "AS") && !isWord(i, "IS") && !isWord(i, "BEGIN")) {
      ++i;
    }
    if (!at(i) || !isSym(i, "(")) return;
    ++i;
    std::size_t itemStart = i;
    int depth = 1;
    auto commitParam = [&](std::size_t b, std::size_t e) {
      std::size_t p = b;
      while (p < e && (isWord(p, "IN") || isWord(p, "OUT") || isWord(p, "INOUT") || isWord(p, "VARIADIC"))) {
        ++p;
      }
      if (p < e && toks_[p].kind == ProcTok::Kind::Word) {
        addSymbol(toks_[p].text, SymbolKind::Parameter, toks_[p].range, toks_[p].range);
      }
    };
    while (at(i) && depth > 0) {
      if (isSym(i, "(")) ++depth;
      else if (isSym(i, ")")) {
        --depth;
        if (depth == 0) {
          commitParam(itemStart, i);
          break;
        }
      } else if (depth == 1 && isSym(i, ",")) {
        commitParam(itemStart, i);
        itemStart = i + 1;
      }
      ++i;
    }
  }

  std::size_t findTopLevelDeclareOrBegin() const {
    for (std::size_t i = 0; at(i); ++i) {
      if (isWord(i, "DECLARE") || isWord(i, "BEGIN")) return i;
      if ((isWord(i, "IS") || isWord(i, "AS")) && i + 1 < toks_.size()) {
        if (isWord(i + 1, "BEGIN") || isWord(i + 1, "DECLARE") || isWord(i + 1, "CURSOR")) return i;
        // Oracle style: IS <var> <type>; ... BEGIN
        for (std::size_t j = i + 1; j < toks_.size(); ++j) {
          if (isWord(j, "BEGIN")) return i;
          if (isWord(j, "END")) break;
        }
      }
    }
    return toks_.size();
  }

  void parseDeclarations(std::size_t &pos) {
    while (at(pos) && !isWord(pos, "BEGIN") && !isWord(pos, "END")) {
      if (isWord(pos, "DECLARE")) { ++pos; continue; }
      const std::size_t stmtStart = pos;
      std::size_t semi = pos;
      int pd = 0;
      while (at(semi)) {
        if (isSym(semi, "(")) ++pd;
        else if (isSym(semi, ")") && pd > 0) --pd;
        else if (pd == 0 && isSym(semi, ";")) break;
        ++semi;
      }
      if (stmtStart < semi) {
        if (isWord(stmtStart, "CURSOR") && stmtStart + 1 < semi &&
            toks_[stmtStart + 1].kind == ProcTok::Kind::Word) {
          addCursor(toks_[stmtStart + 1].text, toks_[stmtStart + 1].range);
        } else if (stmtStart + 1 < semi && isWord(stmtStart + 1, "CURSOR") &&
                   toks_[stmtStart].kind == ProcTok::Kind::Word) {
          addCursor(toks_[stmtStart].text, toks_[stmtStart].range);
        } else if (toks_[stmtStart].kind == ProcTok::Kind::Word) {
          SourceRange initRange{};
          for (std::size_t k = stmtStart + 1; k < semi; ++k) {
            if (isSym(k, ":=") || isSym(k, "=") || isWord(k, "DEFAULT")) {
              if (k + 1 < semi) {
                initRange = {toks_[k + 1].range.begin, toks_[semi - 1].range.end};
              }
              break;
            }
          }
          addSymbol(toks_[stmtStart].text, SymbolKind::Variable, toks_[stmtStart].range, initRange);
        }
      }
      pos = at(semi) ? semi + 1 : semi;
    }
  }

  std::size_t findStatementEnd(std::size_t pos) const {
    int pd = 0;
    while (at(pos)) {
      if (isSym(pos, "(")) ++pd;
      else if (isSym(pos, ")") && pd > 0) --pd;
      else if (pd == 0 && isSym(pos, ";")) return pos;
      ++pos;
    }
    return pos;
  }

  bool blockHasReraiseOrRollback(std::size_t begin, std::size_t end) const {
    for (std::size_t i = begin; i < end && at(i); ++i) {
      if (isWord(i, "ROLLBACK") || isWord(i, "RESIGNAL") || isWord(i, "THROW")) return true;
      if (isWord(i, "RAISE")) {
        if (i + 1 < end && (isWord(i + 1, "EXCEPTION") || isSym(i + 1, ";"))) return true;
      }
    }
    return false;
  }

  CfgBlockId parseStatements(std::size_t &pos,
                             CfgBlockId cur,
                             bool inLoop,
                             bool inExc,
                             int depth,
                             bool topLevel = false) {
    if (depth > kMaxDepth) {
      cfg_.buildStats.truncated = true;
      return cur;
    }
    while (at(pos)) {
      if (isWord(pos, "END")) {
        break;
      }
      if (!topLevel && (isWord(pos, "ELSE") || isWord(pos, "ELSIF") || isWord(pos, "ELSEIF") ||
                        isWord(pos, "WHEN"))) {
        break;
      }
      if (isWord(pos, "EXCEPTION")) {
        ++cfg_.buildStats.exceptionHandlersFound;
        ++pos;
        const CfgBlockId excOrigin = cur;
        while (at(pos) && !isWord(pos, "END")) {
          if (!isWord(pos, "WHEN")) { ++pos; continue; }
          ++pos;
          const bool isBroad = isWord(pos, "OTHERS") || isWord(pos, "SQLEXCEPTION");
          while (at(pos) && !isWord(pos, "THEN")) ++pos;
          if (isWord(pos, "THEN")) ++pos;
          const std::size_t handlerStart = pos;
          CfgBlockId hBlk = newBlock(at(pos) ? toks_[pos].range : SourceRange{}, inLoop, true);
          addEdge(cfg_.entryBlock, hBlk, CfgEdgeKind::Exception);
          if (excOrigin != kInvalidCfgBlock && excOrigin != cfg_.entryBlock) {
            addEdge(excOrigin, hBlk, CfgEdgeKind::Exception);
          }
          CfgBlockId hEnd = parseStatements(pos, hBlk, inLoop, true, depth + 1, false);
          if (isBroad && hBlk != kInvalidCfgBlock && !blockHasReraiseOrRollback(handlerStart, pos)) {
            cfg_.blocks[hBlk].isBroadExceptionHandler = true;
          }
          if (hEnd != kInvalidCfgBlock) addEdge(hEnd, cfg_.exitBlock, CfgEdgeKind::Normal);
        }
        return kInvalidCfgBlock;
      }
      if (isSym(pos, ";")) { ++pos; continue; }

      if (isWord(pos, "IF")) {
        const SourceRange ifOrigin = toks_[pos].range;
        ++pos;
        const std::size_t condStart = pos;
        while (at(pos) && !isWord(pos, "THEN")) ++pos;
        CfgStatement condSt;
        condSt.kind = CfgStatementKind::Other;
        condSt.origin = ifOrigin;
        collectUses(condStart, pos, false, condSt.uses);
        emitStmt(cur, std::move(condSt));
        if (isWord(pos, "THEN")) ++pos;

        CfgBlockId merge = newBlock(ifOrigin, inLoop, inExc);
        CfgBlockId trueBlk = newBlock(at(pos) ? toks_[pos].range : ifOrigin, inLoop, inExc);
        addEdge(cur, trueBlk, CfgEdgeKind::TrueBranch);
        CfgBlockId trueEnd = parseStatements(pos, trueBlk, inLoop, inExc, depth + 1, false);
        if (trueEnd != kInvalidCfgBlock) addEdge(trueEnd, merge, CfgEdgeKind::Normal);

        CfgBlockId lastFalseFrom = cur;
        bool sawElse = false;
        while (at(pos) && (isWord(pos, "ELSIF") || isWord(pos, "ELSEIF"))) {
          const SourceRange eOrigin = toks_[pos].range;
          ++pos;
          const std::size_t ecStart = pos;
          while (at(pos) && !isWord(pos, "THEN")) ++pos;
          CfgBlockId condBlk = newBlock(eOrigin, inLoop, inExc);
          addEdge(lastFalseFrom, condBlk, CfgEdgeKind::FalseBranch);
          CfgStatement ecSt;
          ecSt.kind = CfgStatementKind::Other;
          ecSt.origin = eOrigin;
          collectUses(ecStart, pos, false, ecSt.uses);
          emitStmt(condBlk, std::move(ecSt));
          if (isWord(pos, "THEN")) ++pos;
          CfgBlockId branchBlk = newBlock(at(pos) ? toks_[pos].range : eOrigin, inLoop, inExc);
          addEdge(condBlk, branchBlk, CfgEdgeKind::TrueBranch);
          CfgBlockId branchEnd = parseStatements(pos, branchBlk, inLoop, inExc, depth + 1, false);
          if (branchEnd != kInvalidCfgBlock) addEdge(branchEnd, merge, CfgEdgeKind::Normal);
          lastFalseFrom = condBlk;
        }
        if (isWord(pos, "ELSE")) {
          sawElse = true;
          ++pos;
          CfgBlockId elseBlk = newBlock(at(pos) ? toks_[pos].range : ifOrigin, inLoop, inExc);
          addEdge(lastFalseFrom, elseBlk, CfgEdgeKind::FalseBranch);
          CfgBlockId elseEnd = parseStatements(pos, elseBlk, inLoop, inExc, depth + 1, false);
          if (elseEnd != kInvalidCfgBlock) addEdge(elseEnd, merge, CfgEdgeKind::Normal);
        }
        if (!sawElse) addEdge(lastFalseFrom, merge, CfgEdgeKind::FalseBranch);
        if (isWord(pos, "END")) {
          ++pos;
          if (isWord(pos, "IF")) ++pos;
          if (isSym(pos, ";")) ++pos;
        }
        cur = merge;
        continue;
      }

      if (isWord(pos, "WHILE") || isWord(pos, "FOR") || isWord(pos, "LOOP")) {
        ++cfg_.buildStats.loopsFound;
        const SourceRange loopOrigin = toks_[pos].range;
        const bool isPlainLoop = isWord(pos, "LOOP");
        ++pos;
        const std::size_t condStart = pos;
        if (!isPlainLoop) {
          while (at(pos) && !isWord(pos, "LOOP")) ++pos;
        }
        CfgBlockId header = newBlock(loopOrigin, true, inExc);
        addEdge(cur, header, CfgEdgeKind::Normal);
        if (!isPlainLoop) {
          CfgStatement lc;
          lc.kind = CfgStatementKind::Other;
          lc.origin = loopOrigin;
          collectUses(condStart, pos, false, lc.uses);
          emitStmt(header, std::move(lc));
        }
        if (isWord(pos, "LOOP")) ++pos;
        CfgBlockId body = newBlock(at(pos) ? toks_[pos].range : loopOrigin, true, inExc);
        CfgBlockId after = newBlock(loopOrigin, inLoop, inExc);
        addEdge(header, body, CfgEdgeKind::TrueBranch);
        addEdge(header, after, CfgEdgeKind::LoopExit);
        CfgBlockId bodyEnd = parseStatements(pos, body, true, inExc, depth + 1, false);
        if (bodyEnd != kInvalidCfgBlock) addEdge(bodyEnd, header, CfgEdgeKind::LoopBack);
        if (isWord(pos, "END")) {
          ++pos;
          if (isWord(pos, "LOOP")) ++pos;
          if (isSym(pos, ";")) ++pos;
        }
        cur = after;
        continue;
      }

      const std::size_t sStart = pos;
      const std::size_t sEnd = findStatementEnd(pos);
      const SourceRange sRange =
          sStart < sEnd ? SourceRange{toks_[sStart].range.begin, toks_[sEnd - 1].range.end}
                        : toks_[sStart].range;

      CfgStatement st;
      st.origin = sRange;
      if (isWord(sStart, "RETURN")) {
        st.kind = CfgStatementKind::Return;
        collectUses(sStart + 1, sEnd, false, st.uses);
        emitStmt(cur, std::move(st));
        addEdge(cur, cfg_.exitBlock, CfgEdgeKind::Return);
        pos = at(sEnd) ? sEnd + 1 : sEnd;
        cur = newBlock(at(pos) ? toks_[pos].range : sRange, inLoop, inExc);
        continue;
      }
      if (isWord(sStart, "COMMIT")) {
        st.kind = CfgStatementKind::Commit;
        st.isCommit = true;
        emitStmt(cur, std::move(st));
      } else if (isWord(sStart, "ROLLBACK")) {
        st.kind = CfgStatementKind::Rollback;
        emitStmt(cur, std::move(st));
      } else if (isWord(sStart, "OPEN") && sStart + 1 < sEnd) {
        st.kind = CfgStatementKind::CursorOpen;
        if (const auto it = curByLower_.find(toLowerAscii(toks_[sStart + 1].text));
            it != curByLower_.end()) {
          st.cursor = it->second;
        }
        emitStmt(cur, std::move(st));
      } else if (isWord(sStart, "CLOSE") && sStart + 1 < sEnd) {
        st.kind = CfgStatementKind::CursorClose;
        if (const auto it = curByLower_.find(toLowerAscii(toks_[sStart + 1].text));
            it != curByLower_.end()) {
          st.cursor = it->second;
        }
        emitStmt(cur, std::move(st));
      } else if (isWord(sStart, "FETCH") && sStart + 1 < sEnd) {
        st.kind = CfgStatementKind::CursorFetch;
        if (const auto it = curByLower_.find(toLowerAscii(toks_[sStart + 1].text));
            it != curByLower_.end()) {
          st.cursor = it->second;
        }
        for (std::size_t k = sStart + 2; k < sEnd; ++k) {
          if (isWord(k, "INTO")) {
            for (std::size_t v = k + 1; v < sEnd; ++v) {
              if (toks_[v].kind == ProcTok::Kind::Word) {
                if (const auto sit = symByLower_.find(toLowerAscii(toks_[v].text));
                    sit != symByLower_.end()) {
                  pushUniqueSym(st.defs, sit->second);
                }
              }
            }
            break;
          }
        }
        emitStmt(cur, std::move(st));
      } else if (isWord(sStart, "RAISE") || isWord(sStart, "THROW")) {
        st.kind = CfgStatementKind::Raise;
        collectUses(sStart + 1, sEnd, false, st.uses);
        emitStmt(cur, std::move(st));
      } else if (isWord(sStart, "CALL") || isWord(sStart, "PERFORM")) {
        st.kind = CfgStatementKind::Call;
        collectUses(sStart + 1, sEnd, false, st.uses);
        emitStmt(cur, std::move(st));
      } else if (sStart + 1 < sEnd && (isSym(sStart + 1, ":=") || isSym(sStart + 1, "="))) {
        st.kind = CfgStatementKind::Assign;
        if (const auto it = symByLower_.find(toLowerAscii(toks_[sStart].text));
            it != symByLower_.end()) {
          pushUniqueSym(st.defs, it->second);
        }
        collectUses(sStart + 2, sEnd, false, st.uses);
        emitStmt(cur, std::move(st));
      } else if (isWord(sStart, "SET") && sStart + 2 < sEnd && isSym(sStart + 2, "=")) {
        st.kind = CfgStatementKind::Assign;
        if (const auto it = symByLower_.find(toLowerAscii(toks_[sStart + 1].text));
            it != symByLower_.end()) {
          pushUniqueSym(st.defs, it->second);
        }
        collectUses(sStart + 3, sEnd, false, st.uses);
        emitStmt(cur, std::move(st));
      } else if (isWord(sStart, "SELECT") || isWord(sStart, "INSERT") ||
                 isWord(sStart, "UPDATE") || isWord(sStart, "DELETE") || isWord(sStart, "WITH")) {
        st.kind = CfgStatementKind::Sql;
        collectUses(sStart, sEnd, true, st.uses, &st.defs);
        emitStmt(cur, std::move(st));
      } else {
        st.kind = CfgStatementKind::Other;
        collectUses(sStart, sEnd, false, st.uses);
        emitStmt(cur, std::move(st));
      }

      pos = at(sEnd) ? sEnd + 1 : sEnd;
    }
    return cur;
  }
};

} // namespace

ProceduralCfg buildProceduralCfgFromCst(const cst::GreenNode &root, std::string_view source) {
  std::vector<ProcTok> toks;
  collectGreenTokens(cst::SyntaxRef::root(&root, source), toks);
  CstCfgBuilder builder(toks);
  return builder.build();
}

} // namespace quesail::sql::ir
