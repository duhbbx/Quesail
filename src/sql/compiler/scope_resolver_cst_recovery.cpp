// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "scope_resolver_cst_recovery.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"
#include <algorithm>
#include <cctype>
#include <unordered_map>
#include <vector>

namespace quesail::sql::compiler::scope_detail {
namespace {

struct RawTok {
  TokenKind kind = TokenKind::Word;
  std::string_view raw;
  std::string unquoted;
  std::string upper;
  SourceRange range{};
  bool isMissing = false;
};

std::string toUpperAscii(std::string_view s) {
  std::string out(s);
  for (char &ch : out) {
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  return out;
}

std::string stripQuotes(std::string_view s) {
  if (s.size() >= 2) {
    const char f = s.front();
    const char b = s.back();
    if ((f == '"' && b == '"') || (f == '`' && b == '`') || (f == '[' && b == ']')) {
      return std::string(s.substr(1, s.size() - 2));
    }
  }
  return std::string(s);
}

bool isIdentTok(const RawTok &t) {
  return !t.isMissing && (t.kind == TokenKind::Word || t.kind == TokenKind::Identifier) &&
         !t.unquoted.empty();
}

bool isClauseStopWord(const std::string &u) {
  return u == "WHERE" || u == "ON" || u == "USING" || u == "JOIN" || u == "INNER" ||
         u == "LEFT" || u == "RIGHT" || u == "FULL" || u == "CROSS" || u == "NATURAL" ||
         u == "OUTER" || u == "GROUP" || u == "HAVING" || u == "ORDER" || u == "LIMIT" ||
         u == "OFFSET" || u == "FETCH" || u == "UNION" || u == "INTERSECT" || u == "EXCEPT" ||
         u == "SET" || u == "VALUES" || u == "SELECT" || u == "WINDOW" || u == "QUALIFY" ||
         u == "RETURNING" || u == "FOR" || u == "INTO" || u == "FROM";
}

bool isSentinelIdent(const std::string &upper) {
  return upper == "__QS_CURSOR__";
}

void collectClauseTokens(cst::SyntaxRef ref, std::vector<RawTok> &out, std::size_t depth = 0) {
  if (!ref || depth > 64) return;
  if (ref.isMissing()) {
    out.push_back({TokenKind::Word, {}, {}, {}, ref.fullRange(), true});
    return;
  }
  if (ref.isToken()) {
    const auto k = ref.kind();
    if (k == cst::SyntaxKind::Semicolon || k == cst::SyntaxKind::EndOfFile) return;
    const auto *gt = ref.greenToken();
    if (!gt || gt->tokenKind == TokenKind::Comment || gt->tokenKind == TokenKind::End) return;
    const std::string_view raw = ref.text();
    if (raw.empty()) return;
    const std::string unq = stripQuotes(gt->value.empty() ? raw : std::string_view(gt->value));
    out.push_back({gt->tokenKind, raw, unq, toUpperAscii(unq), ref.textRange(), false});
    return;
  }
  for (const auto child : ref.children()) {
    collectClauseTokens(child, out, depth + 1);
  }
}

void addRelationAndColumns(
    const std::vector<std::string> &tableName,
    const std::string &alias,
    bool isCte,
    const CatalogSnapshot *catalog,
    const NameResolutionContext &names,
    CompletionCstContext &result,
    std::set<std::string> &seen,
    const std::unordered_map<std::string, std::shared_ptr<const TableDefinition>> &cteDefs,
    std::vector<std::pair<std::string, std::shared_ptr<const TableDefinition>>> *outDepth0Rels) {
  if (tableName.empty()) return;
  const std::string effAlias = !alias.empty() ? alias : tableName.back();
  const std::string effUpper = toUpperAscii(effAlias);
  if (isSentinelIdent(effUpper)) return;

  std::shared_ptr<const TableDefinition> def;
  if (tableName.size() == 1) {
    if (const auto it = cteDefs.find(toUpperAscii(tableName.back())); it != cteDefs.end()) {
      def = it->second;
      isCte = true;
    }
  }
  if (!def && catalog) {
    if (auto found = catalog->findTable(names, tableName)) {
      def = std::make_shared<TableDefinition>(std::move(*found));
    }
  }

  const bool dupRel = std::any_of(result.visibleRelations.begin(),
                                  result.visibleRelations.end(),
                                  [&](const CstTableScopeEntry &e) {
                                    return toUpperAscii(e.alias) == effUpper;
                                  });
  if (!dupRel) {
    CstTableScopeEntry entry;
    entry.alias = effAlias;
    entry.tableName = tableName;
    entry.definition = def;
    entry.depth = 0;
    entry.isCte = isCte;
    result.visibleRelations.push_back(std::move(entry));
  }
  if (def && outDepth0Rels) {
    const bool dupJoin = std::any_of(outDepth0Rels->begin(), outDepth0Rels->end(),
        [&](const auto &pair) { return toUpperAscii(pair.first) == effUpper; });
    if (!dupJoin) outDepth0Rels->emplace_back(effAlias, def);
  }

  const std::string aliasKey = "." + effUpper + "#" +
                               std::to_string(static_cast<int>(ScopeSymbolKind::TableAlias)) + "#0";
  if (seen.insert(aliasKey).second) {
    ScopeEntry sym;
    sym.name = effAlias;
    sym.kind = ScopeSymbolKind::TableAlias;
    sym.depth = 0;
    result.visibleSymbols.push_back(std::move(sym));
  }

  if (def) {
    for (const auto &col : def->columns) {
      if (col.name.empty()) continue;
      const std::string colKey = effUpper + "." + toUpperAscii(col.name) + "#" +
                                 std::to_string(static_cast<int>(ScopeSymbolKind::Column)) + "#0";
      if (seen.insert(colKey).second) {
        ScopeEntry sym;
        sym.name = col.name;
        sym.qualifier = effAlias;
        sym.kind = ScopeSymbolKind::Column;
        sym.valueType = col.type;
        if (col.sqlType) sym.typeFamily = col.sqlType->family;
        sym.depth = 0;
        result.visibleSymbols.push_back(std::move(sym));
      }
    }
  }
}

void scanTableRefsInTokens(
    const std::vector<RawTok> &toks,
    const CatalogSnapshot *catalog,
    const NameResolutionContext &names,
    CompletionCstContext &result,
    std::set<std::string> &seen,
    const std::unordered_map<std::string, std::shared_ptr<const TableDefinition>> &cteDefs,
    std::vector<std::pair<std::string, std::shared_ptr<const TableDefinition>>> *outDepth0Rels) {
  std::size_t i = 0;
  int parenDepth = 0;
  while (i < toks.size()) {
    const auto &t = toks[i];
    if (t.isMissing) {
      ++i;
      continue;
    }
    if (t.kind == TokenKind::Symbol && t.raw == "(") {
      ++parenDepth;
      ++i;
      continue;
    }
    if (t.kind == TokenKind::Symbol && t.raw == ")") {
      if (parenDepth > 0) --parenDepth;
      ++i;
      continue;
    }
    if (parenDepth == 0 && (t.upper == "FROM" || t.upper == "JOIN")) {
      ++i;
      while (i < toks.size()) {
        if (toks[i].isMissing) break;
        if (toks[i].kind == TokenKind::Symbol && toks[i].raw == "(") {
          // Skip derived table subquery body.
          int d = 1;
          ++i;
          while (i < toks.size() && d > 0) {
            if (toks[i].kind == TokenKind::Symbol && toks[i].raw == "(") ++d;
            else if (toks[i].kind == TokenKind::Symbol && toks[i].raw == ")") --d;
            ++i;
          }
          if (i < toks.size() && toks[i].kind == TokenKind::Word && toks[i].upper == "AS") ++i;
          if (i < toks.size() && isIdentTok(toks[i]) && !isClauseStopWord(toks[i].upper)) ++i;
          if (i < toks.size() && toks[i].kind == TokenKind::Symbol && toks[i].raw == ",") {
            ++i;
            continue;
          }
          break;
        }
        if (!isIdentTok(toks[i]) || isClauseStopWord(toks[i].upper)) break;
        std::vector<std::string> qname;
        qname.push_back(toks[i].unquoted);
        ++i;
        while (i + 1 < toks.size() && toks[i].kind == TokenKind::Symbol && toks[i].raw == "." &&
               isIdentTok(toks[i + 1])) {
          qname.push_back(toks[i + 1].unquoted);
          i += 2;
        }
        std::string alias;
        if (i < toks.size() && toks[i].kind == TokenKind::Word && toks[i].upper == "AS") {
          if (i + 1 < toks.size() && isIdentTok(toks[i + 1]) && !isSentinelIdent(toks[i + 1].upper)) {
            alias = toks[i + 1].unquoted;
            i += 2;
          } else {
            ++i;
          }
        } else if (i < toks.size() && isIdentTok(toks[i]) &&
                   !isClauseStopWord(toks[i].upper) && !isSentinelIdent(toks[i].upper)) {
          alias = toks[i].unquoted;
          ++i;
        }
        addRelationAndColumns(qname, alias, false, catalog, names, result, seen, cteDefs, outDepth0Rels);
        if (i < toks.size() && toks[i].kind == TokenKind::Symbol && toks[i].raw == ",") {
          ++i;
          continue;
        }
        break;
      }
      continue;
    }
    ++i;
  }
}

void scanCtesInTokens(
    const std::vector<RawTok> &toks,
    std::size_t cursorOffset,
    CompletionCstContext &result,
    std::set<std::string> &seen,
    std::unordered_map<std::string, std::shared_ptr<const TableDefinition>> &cteDefs) {
  std::size_t i = 0;
  if (i >= toks.size() || toks[i].kind != TokenKind::Word || toks[i].upper != "WITH") return;
  ++i;
  if (i < toks.size() && toks[i].kind == TokenKind::Word && toks[i].upper == "RECURSIVE") ++i;
  while (i < toks.size() && isIdentTok(toks[i]) && !isClauseStopWord(toks[i].upper)) {
    const std::string cteName = toks[i].unquoted;
    const SourceRange decl = toks[i].range;
    const std::string cteUpper = toks[i].upper;
    ++i;
    std::shared_ptr<TableDefinition> explicitDef;
    if (!isSentinelIdent(cteUpper)) {
      if (decl.end < cursorOffset &&
          std::find_if(result.visibleCtes.begin(), result.visibleCtes.end(),
                       [&](const std::string &existing) {
                         return toUpperAscii(existing) == cteUpper;
                       }) == result.visibleCtes.end()) {
        result.visibleCtes.push_back(cteName);
      }
      const std::string cteKey = "." + cteUpper + "#" +
                                 std::to_string(static_cast<int>(ScopeSymbolKind::Cte)) + "#0";
      if (seen.insert(cteKey).second) {
        ScopeEntry sym;
        sym.name = cteName;
        sym.kind = ScopeSymbolKind::Cte;
        sym.depth = 0;
        sym.declaration = decl;
        result.visibleSymbols.push_back(std::move(sym));
      }
    }
    // Parse optional explicit CTE column list and expose columns in scope.
    if (i < toks.size() && toks[i].kind == TokenKind::Symbol && toks[i].raw == "(") {
      int d = 1;
      ++i;
      while (i < toks.size() && d > 0) {
        if (toks[i].kind == TokenKind::Symbol && toks[i].raw == "(") { ++d; ++i; continue; }
        if (toks[i].kind == TokenKind::Symbol && toks[i].raw == ")") { --d; ++i; continue; }
        if (d == 1 && isIdentTok(toks[i]) && !isSentinelIdent(toks[i].upper) && !isSentinelIdent(cteUpper)) {
          if (!explicitDef) {
            explicitDef = std::make_shared<TableDefinition>();
            explicitDef->name = cteName;
          }
          ColumnDefinition cd;
          cd.name = toks[i].unquoted;
          explicitDef->columns.push_back(std::move(cd));
          const std::string colKey = cteUpper + "." + toks[i].upper + "#" +
                                     std::to_string(static_cast<int>(ScopeSymbolKind::Column)) + "#0";
          if (seen.insert(colKey).second) {
            ScopeEntry cs;
            cs.name = toks[i].unquoted;
            cs.qualifier = cteName;
            cs.kind = ScopeSymbolKind::Column;
            cs.depth = 0;
            cs.declaration = toks[i].range;
            result.visibleSymbols.push_back(std::move(cs));
          }
        }
        ++i;
      }
    }
    if (!isSentinelIdent(cteUpper)) {
      if (explicitDef && !explicitDef->columns.empty()) {
        explicitDef->arityKnown = true;
        explicitDef->complete = true;
        cteDefs.emplace(cteUpper, explicitDef);
      } else {
        cteDefs.emplace(cteUpper, std::shared_ptr<const TableDefinition>{});
      }
    }
    if (i < toks.size() && toks[i].kind == TokenKind::Word && toks[i].upper == "AS") ++i;
    if (i < toks.size() && toks[i].kind == TokenKind::Word && toks[i].upper == "NOT") ++i;
    if (i < toks.size() && toks[i].kind == TokenKind::Word && toks[i].upper == "MATERIALIZED") ++i;
    if (i < toks.size() && toks[i].kind == TokenKind::Symbol && toks[i].raw == "(") {
      int d = 1;
      ++i;
      while (i < toks.size() && d > 0) {
        if (toks[i].kind == TokenKind::Symbol && toks[i].raw == "(") ++d;
        else if (toks[i].kind == TokenKind::Symbol && toks[i].raw == ")") --d;
        ++i;
      }
    } else {
      break;
    }
    if (i < toks.size() && toks[i].kind == TokenKind::Symbol && toks[i].raw == ",") ++i;
    else break;
  }
}

cst::SyntaxRef findEnclosingStatement(const cst::GreenNode &green,
                                     std::string_view source,
                                     std::size_t cursorOffset) {
  if (green.kind == cst::SyntaxKind::Statement) {
    return cst::SyntaxRef::root(&green, source);
  }
  const auto script = cst::ScriptRef::root(&green, source);
  cst::SyntaxRef lastValid;
  for (const auto stmt : script.statements()) {
    lastValid = stmt;
    const auto r = stmt.fullRange();
    if (r.begin <= cursorOffset && cursorOffset <= r.end) {
      return stmt;
    }
  }
  return lastValid;
}

} // namespace

void scanProjectionAliasesInTokens(
    const std::vector<RawTok> &toks,
    CompletionCstContext &result,
    std::set<std::string> &seen) {
  std::size_t i = 0;
  int parenDepth = 0;
  while (i < toks.size()) {
    if (toks[i].kind == TokenKind::Symbol && toks[i].raw == "(") { ++parenDepth; ++i; continue; }
    if (toks[i].kind == TokenKind::Symbol && toks[i].raw == ")") { if (parenDepth > 0) --parenDepth; ++i; continue; }
    if (parenDepth == 0 && toks[i].kind == TokenKind::Word && toks[i].upper == "SELECT") {
      ++i;
      if (i < toks.size() && toks[i].kind == TokenKind::Word &&
          (toks[i].upper == "DISTINCT" || toks[i].upper == "ALL")) ++i;
      break;
    }
    ++i;
  }
  auto emitItem = [&](const std::vector<const RawTok *> &item) {
    if (item.empty()) return;
    const RawTok *aliasTok = nullptr;
    const std::size_t n = item.size();
    if (n >= 2 && item[n - 2]->kind == TokenKind::Word && item[n - 2]->upper == "AS" &&
        isIdentTok(*item.back())) {
      aliasTok = item.back();
    } else if (n >= 2 && isIdentTok(*item.back()) && !isClauseStopWord(item.back()->upper)) {
      const auto &prev = *item[n - 2];
      const bool afterOp = prev.kind == TokenKind::Symbol &&
          (prev.raw == "+" || prev.raw == "-" || prev.raw == "*" || prev.raw == "/" ||
           prev.raw == "=" || prev.raw == "||" || prev.raw == "::");
      if (!afterOp) aliasTok = item.back();
    } else if (n == 1 && isIdentTok(*item[0]) && !isClauseStopWord(item[0]->upper)) {
      aliasTok = item[0];
    }
    if (!aliasTok || isSentinelIdent(aliasTok->upper)) return;
    const std::string key = "." + aliasTok->upper + "#" +
                            std::to_string(static_cast<int>(ScopeSymbolKind::ProjectionAlias)) + "#0";
    if (seen.insert(key).second) {
      ScopeEntry entry;
      entry.name = aliasTok->unquoted;
      entry.kind = ScopeSymbolKind::ProjectionAlias;
      entry.depth = 0;
      entry.declaration = aliasTok->range;
      result.visibleSymbols.push_back(std::move(entry));
    }
  };
  std::vector<const RawTok *> current;
  parenDepth = 0;
  for (; i < toks.size(); ++i) {
    const auto &t = toks[i];
    if (t.isMissing) continue;
    if (t.kind == TokenKind::Symbol && t.raw == "(") { ++parenDepth; current.push_back(&t); continue; }
    if (t.kind == TokenKind::Symbol && t.raw == ")") { if (parenDepth > 0) --parenDepth; current.push_back(&t); continue; }
    if (parenDepth == 0 && t.kind == TokenKind::Symbol && t.raw == ",") {
      emitItem(current);
      current.clear();
      continue;
    }
    if (parenDepth == 0 && t.kind == TokenKind::Word && isClauseStopWord(t.upper)) break;
    if (isSentinelIdent(t.upper)) continue;
    current.push_back(&t);
  }
  emitItem(current);
}

void collectRelationsFromIncompleteCst(
    const cst::GreenNode &green,
    std::string_view source,
    std::size_t cursorOffset,
    const CatalogSnapshot *catalog,
    const NameResolutionContext &names,
    CompletionCstContext &result,
    std::set<std::string> &seen,
    std::vector<std::pair<std::string, std::shared_ptr<const TableDefinition>>> *outDepth0Rels) {
  const auto stmt = findEnclosingStatement(green, source, cursorOffset);
  if (!stmt) return;

  std::vector<RawTok> stmtToks;
  collectClauseTokens(stmt, stmtToks);
  if (stmtToks.empty()) return;

  std::unordered_map<std::string, std::shared_ptr<const TableDefinition>> cteDefs;
  scanCtesInTokens(stmtToks, cursorOffset, result, seen, cteDefs);
  scanProjectionAliasesInTokens(stmtToks, result, seen);
  scanTableRefsInTokens(stmtToks, catalog, names, result, seen, cteDefs, outDepth0Rels);

  if (!result.visibleRelations.empty() || !result.visibleCtes.empty()) {
    result.resolvedFromAstOrCst = true;
  }
}

} // namespace quesail::sql::compiler::scope_detail
