#include "quesail/sql/compiler/symbol_graph.hpp"
#include "quesail/sql/compiler/static_lookup.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/cst/editor.hpp"
#include "quesail/sql/cst/zero_copy_ast.hpp"
#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <unordered_map>

namespace quesail::sql::compiler {
namespace {

std::string upperFold(std::string s) {
  for (char &ch : s) {
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  }
  return s;
}

bool isIdentToken(const Token &t) {
  return t.kind == TokenKind::Word || t.kind == TokenKind::Identifier;
}

bool isValidRange(std::string_view source, SourceRange r) {
  return r.end > r.begin && r.end <= source.size();
}

const Token *tokenAtExactBegin(const std::vector<Token> &tokens, std::size_t begin) {
  auto it = std::lower_bound(tokens.begin(), tokens.end(), begin,
                             [](const Token &t, std::size_t pos) { return t.range.begin < pos; });
  while (it != tokens.end() && it->range.begin == begin) {
    if (it->kind != TokenKind::Comment && isIdentToken(*it)) return &*it;
    ++it;
  }
  return nullptr;
}

SourceRange findCteDeclRange(const Compilation &compilation,
                             const ModelStatement &ownerStmt,
                             const ModelStatement::CTE &cte) {
  std::size_t limitEnd = compilation.source.text().size();
  if (cte.query >= 1 && cte.query <= compilation.model.size()) {
    const auto &cq = compilation.model.at(cte.query - 1);
    if (cq.origin.end > cq.origin.begin) limitEnd = std::min(limitEnd, cq.origin.begin);
  }
  for (std::size_t i = 0; i < compilation.tokens.size(); ++i) {
    const auto &t = compilation.tokens[i];
    if (t.range.end > limitEnd) break;
    if (t.range.begin < ownerStmt.origin.begin || !isIdentToken(t)) continue;
    if (upperFold(t.value) == upperFold(cte.name)) {
      for (std::size_t j = i + 1; j < compilation.tokens.size(); ++j) {
        const auto &next = compilation.tokens[j];
        if (next.kind == TokenKind::Comment) continue;
        if ((next.kind == TokenKind::Symbol && next.value == "(") ||
            (next.kind == TokenKind::Word && upperFold(next.value) == "AS")) {
          return t.range;
        }
        break;
      }
    }
  }
  return {};
}

SourceRange findDdlTargetRange(const Compilation &compilation,
                               const ModelStatement &stmt,
                               const std::string &targetName) {
  const std::string targetUp = upperFold(targetName);
  SourceRange lastMatch{};
  bool seenTableOrView = false;
  for (std::size_t i = 0; i < compilation.tokens.size(); ++i) {
    const auto &t = compilation.tokens[i];
    if (t.range.begin < stmt.origin.begin) continue;
    if (stmt.origin.end > stmt.origin.begin && t.range.begin >= stmt.origin.end) break;
    if (t.kind == TokenKind::Word) {
      const auto up = upperFold(t.value);
      if (up == "TABLE" || up == "VIEW") {
        seenTableOrView = true;
        continue;
      }
      if (seenTableOrView && (up == "AS" || up == "(")) break;
    }
    if (t.kind == TokenKind::Symbol && (t.value == "(" || t.value == ";")) {
      if (seenTableOrView) break;
    }
    if (seenTableOrView && isIdentToken(t) && upperFold(t.value) == targetUp) {
      lastMatch = t.range;
    }
  }
  return lastMatch;
}

bool isSqlReservedWordUpper(std::string_view up) {
  static constexpr std::array<std::string_view, 60> reserved{{"ALL","ALTER","AND","AS","BETWEEN","BY","CASE","CREATE","CROSS","DELETE","DISTINCT","DROP","ELSE","END","EXCEPT","EXISTS","FALSE","FETCH","FOR","FROM","FULL","GROUP","HAVING","ILIKE","IN","INDEX","INNER","INSERT","INTERSECT","INTO","IS","JOIN","LEFT","LIKE","LIMIT","MERGE","NOT","NULL","OFFSET","ON","OR","ORDER","OVER","PARTITION","PREWHERE","QUALIFY","RIGHT","SELECT","SET","TABLE","THEN","TRUE","UNION","UPDATE","USING","VALUES","VIEW","WHEN","WHERE","WITH"}};
  static_assert(quesail::sql::compiler::isSortedWords(reserved));
  return quesail::sql::compiler::containsSortedWord(reserved, up) != 0;
}

bool isPlainIdentifier(std::string_view name) {
  if (name.empty()) return false;
  const unsigned char first = static_cast<unsigned char>(name.front());
  if (!(std::isalpha(first) || first == '_')) return false;
  for (std::size_t i = 1; i < name.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(name[i]);
    if (!(std::isalnum(c) || c == '_')) return false;
  }
  return !isSqlReservedWordUpper(upperFold(std::string(name)));
}

std::string stripExistingIdentifierQuotes(std::string_view s) {
  if (s.size() >= 2) {
    if ((s.front() == '"' && s.back() == '"') ||
        (s.front() == '`' && s.back() == '`') ||
        (s.front() == '[' && s.back() == ']')) {
      return std::string(s.substr(1, s.size() - 2));
    }
  }
  return std::string(s);
}

std::string formatIdentifierForDialect(Dialect dialect,
                                       SqlExtension extension,
                                       std::string_view rawNewName) {
  const std::string unquoted = stripExistingIdentifierQuotes(rawNewName);
  if (isPlainIdentifier(unquoted)) return unquoted;

  const auto style = dialectDescriptor(DialectProfile{dialect, extension}).quoteStyle;
  std::string out;
  switch (style) {
  case IdentifierQuoteStyle::Backtick:
    out.push_back('`');
    for (char c : unquoted) {
      if (c == '`') out += "``";
      else out.push_back(c);
    }
    out.push_back('`');
    return out;
  case IdentifierQuoteStyle::Bracket:
    out.push_back('[');
    for (char c : unquoted) {
      if (c == ']') out += "]]";
      else out.push_back(c);
    }
    out.push_back(']');
    return out;
  case IdentifierQuoteStyle::DoubleQuote:
  default:
    out.push_back('"');
    for (char c : unquoted) {
      if (c == '"') out += "\"\"";
      else out.push_back(c);
    }
    out.push_back('"');
    return out;
  }
}

} // namespace

const ScopeNode *SqlSymbolGraph::findScope(ScopeId id) const noexcept {
  if (id == 0 || id > scopes_.size()) return nullptr;
  return &scopes_[id - 1];
}

const SymbolDef *SqlSymbolGraph::findSymbol(SymbolId id) const noexcept {
  if (id == 0 || id > symbols_.size()) return nullptr;
  return &symbols_[id - 1];
}

const SymbolDef *SqlSymbolGraph::symbolAtOffset(std::size_t offset) const noexcept {
  const SymbolRef *best = nullptr;
  std::size_t bestLen = std::size_t(-1);
  for (const auto &ref : references_) {
    if (ref.range.begin <= offset && offset < ref.range.end) {
      const std::size_t len = ref.range.end - ref.range.begin;
      if (len < bestLen) {
        best = &ref;
        bestLen = len;
      }
    }
  }
  if (!best) {
    for (const auto &ref : references_) {
      if (offset == ref.range.end) {
        best = &ref;
        break;
      }
    }
  }
  return best ? findSymbol(best->symbol) : nullptr;
}

std::vector<SymbolRef> SqlSymbolGraph::referencesFor(SymbolId id) const {
  std::vector<SymbolRef> out;
  for (const auto &ref : references_) {
    if (ref.symbol == id) out.push_back(ref);
  }
  std::sort(out.begin(), out.end(), [](const SymbolRef &a, const SymbolRef &b) {
    return a.range.begin != b.range.begin ? a.range.begin < b.range.begin : a.range.end < b.range.end;
  });
  return out;
}

std::vector<const SymbolDef *> SqlSymbolGraph::unusedSymbols() const {
  std::vector<bool> used(symbols_.size() + 1, false);
  for (const auto &ref : references_) {
    if (ref.symbol > 0 && ref.symbol <= symbols_.size() && ref.role != SymbolRole::Declaration) {
      used[ref.symbol] = true;
    }
  }
  std::vector<const SymbolDef *> out;
  for (const auto &sym : symbols_) {
    if (sym.id == 0 || sym.id > symbols_.size()) continue;
    if ((sym.kind == SqlSymbolKind::Cte || sym.kind == SqlSymbolKind::Alias) &&
        !sym.isImplicit && !used[sym.id]) {
      out.push_back(&sym);
    }
  }
  return out;
}

SqlSymbolGraph SqlSymbolGraph::build(Dialect /*dialect*/,
                                     const std::string &source,
                                     const Compilation &compilation) {
  SqlSymbolGraph graph;

  // 1. Script root scope (id = 1).
  graph.scopes_.push_back(ScopeNode{1, 0, ScopeKind::Script, 0, {0, source.size()}});

  // Map QueryId (1-based) -> ScopeId.
  const std::size_t qCount = compilation.model.queries.size();
  std::vector<ScopeId> queryToScope(qCount + 1, 1);

  std::set<QueryId> cteQueries;
  for (const auto &q : compilation.model.queries) {
    for (const auto &cte : q.ctes) {
      if (cte.query >= 1 && cte.query <= qCount) cteQueries.insert(cte.query);
    }
  }

  for (std::size_t qi = 0; qi < qCount; ++qi) {
    const auto &q = compilation.model.queries[qi];
    const ScopeId sid = static_cast<ScopeId>(graph.scopes_.size() + 1);
    const ScopeKind kind = cteQueries.count(q.id)
        ? ScopeKind::Cte
        : (q.scope.parent ? ScopeKind::Subquery : ScopeKind::Statement);
    graph.scopes_.push_back(ScopeNode{sid, 1, kind, q.id, q.origin});
    if (q.id >= 1 && q.id <= qCount) queryToScope[q.id] = sid;
  }

  for (std::size_t qi = 0; qi < qCount; ++qi) {
    const auto &q = compilation.model.queries[qi];
    if (q.id < 1 || q.id > qCount) continue;
    const ScopeId sid = queryToScope[q.id];
    if (q.scope.parent && *q.scope.parent >= 1 && *q.scope.parent <= qCount) {
      graph.scopes_[sid - 1].parent = queryToScope[*q.scope.parent];
    }
  }

  std::set<std::pair<std::size_t, std::size_t>> seenRefs;
  auto addRef = [&](SymbolId symId, ScopeId scopeId, SourceRange r, SymbolRole role) {
    if (!symId || !isValidRange(source, r)) return;
    if (!seenRefs.insert({r.begin, r.end}).second) return;
    const Token *tok = tokenAtExactBegin(compilation.tokens, r.begin);
    const bool quoted = tok && tok->kind == TokenKind::Identifier;
    graph.references_.push_back(SymbolRef{symId, scopeId, r, role, quoted});
  };

  auto addSymbol = [&](ScopeId scopeId, SqlSymbolKind kind, const std::string &name,
                       SourceRange declRange, QueryId ownerQuery, std::size_t tableIndex,
                       bool isImplicit) -> SymbolId {
    const SymbolId id = static_cast<SymbolId>(graph.symbols_.size() + 1);
    graph.symbols_.push_back(SymbolDef{
        id, scopeId, kind, name, upperFold(name), declRange, ownerQuery, tableIndex, isImplicit});
    if (isValidRange(source, declRange)) {
      addRef(id, scopeId, declRange, SymbolRole::Declaration);
    }
    return id;
  };

  // Lookup helpers
  std::map<std::pair<QueryId, std::size_t>, SymbolId> aliasByTable;
  std::vector<SymbolId> scriptDdlSymbols;

  // 2. Register script-level DDL declarations (TEMP TABLE / TABLE / VIEW).
  for (const auto &q : compilation.model.queries) {
    if (q.kind == StatementKind::Create && q.ddl && !q.ddl->name.empty() &&
        (q.ddl->object == ObjectKind::Table || q.ddl->object == ObjectKind::View)) {
      const std::string &targetName = q.ddl->name.back();
      const SourceRange decl = findDdlTargetRange(compilation, q, targetName);
      if (isValidRange(source, decl)) {
        const SqlSymbolKind sk =
            q.ddl->object == ObjectKind::View ? SqlSymbolKind::View : SqlSymbolKind::Table;
        const SymbolId sid = addSymbol(1, sk, targetName, decl, q.id, std::size_t(-1), false);
        scriptDdlSymbols.push_back(sid);
      }
    }
  }

  // 3. Register CTE declarations and Table aliases per query scope.
  for (const auto &q : compilation.model.queries) {
    const ScopeId qScope = (q.id >= 1 && q.id <= qCount) ? queryToScope[q.id] : 1;
    for (const auto &cte : q.ctes) {
      const SourceRange decl = findCteDeclRange(compilation, q, cte);
      addSymbol(qScope, SqlSymbolKind::Cte, cte.name, decl, q.id, std::size_t(-1), false);
    }
  }

  auto findVisibleSymbol = [&](ScopeId startScope,
                               const std::string &canonName,
                               SqlSymbolKind wantKind) -> const SymbolDef * {
    for (ScopeId cur = startScope; cur != 0;) {
      for (auto it = graph.symbols_.rbegin(); it != graph.symbols_.rend(); ++it) {
        if (it->scope == cur && it->kind == wantKind && it->canonicalName == canonName) {
          return &*it;
        }
      }
      const ScopeNode *node = graph.findScope(cur);
      cur = node ? node->parent : 0;
    }
    return nullptr;
  };

  for (const auto &q : compilation.model.queries) {
    const ScopeId qScope = (q.id >= 1 && q.id <= qCount) ? queryToScope[q.id] : 1;
    for (std::size_t ti = 0; ti < q.tables.size(); ++ti) {
      const auto &tbl = q.tables[ti];
      // Resolve table name reference to CTE or script-declared relation if present.
      if (!tbl.name.empty() && isValidRange(source, tbl.sourceNameOrigin)) {
        const std::string canon = upperFold(tbl.name.back());
        if (tbl.query > 0) {
          if (const auto *cteSym = findVisibleSymbol(qScope, canon, SqlSymbolKind::Cte)) {
            addRef(cteSym->id, qScope, tbl.sourceNameOrigin, SymbolRole::Read);
          }
        } else {
          // Script DDL table/view declared before this reference
          const SymbolDef *foundDdl = nullptr;
          for (const SymbolId dId : scriptDdlSymbols) {
            const SymbolDef *def = graph.findSymbol(dId);
            if (def && def->canonicalName == canon &&
                def->declarationRange.end <= tbl.sourceNameOrigin.begin) {
              foundDdl = def;
            }
          }
          if (foundDdl) {
            addRef(foundDdl->id, qScope, tbl.sourceNameOrigin, SymbolRole::Read);
          }
        }
      }

      // Register explicit table alias declaration (distinct from CTE / DDL name ref).
      if (!tbl.alias.empty() && isValidRange(source, tbl.aliasOrigin)) {
        const SymbolId aid = addSymbol(qScope, SqlSymbolKind::Alias, tbl.alias,
                                       tbl.aliasOrigin, q.id, ti, false);
        aliasByTable[{q.id, ti}] = aid;
      }
    }
  }

  // 4. Resolve qualified column references and bare table/CTE qualifiers across scopes.
  for (const auto &q : compilation.model.queries) {
    const ScopeId qScope = (q.id >= 1 && q.id <= qCount) ? queryToScope[q.id] : 1;
    for (std::size_t ei = 1; ei < q.expressions.size(); ++ei) {
      const auto &e = q.expressions[ei];
      if (!isModelNameExpr(e) || e.name.size() < 2) continue;
      const Token *qualTok = tokenAtExactBegin(compilation.tokens, e.origin.begin);
      if (!qualTok) continue;
      const std::string canonQual = upperFold(e.name.front());
      if (upperFold(qualTok->value) != canonQual && stripExistingIdentifierQuotes(qualTok->value) != e.name.front()) {
        // Still match canonical uppercase comparison for quoted/unquoted identifier token
        if (upperFold(stripExistingIdentifierQuotes(qualTok->value)) != canonQual) continue;
      }

      SymbolId resolvedId = 0;
      if (e.binding && e.binding->scope >= 1 && e.binding->scope <= qCount) {
        const auto it = aliasByTable.find({e.binding->scope, e.binding->table});
        if (it != aliasByTable.end()) {
          resolvedId = it->second;
        } else {
          const auto &targetQ = compilation.model.queries[e.binding->scope - 1];
          if (e.binding->table < targetQ.tables.size()) {
            const auto &tbl = targetQ.tables[e.binding->table];
            if (!tbl.name.empty() && upperFold(tbl.name.back()) == canonQual) {
              const ScopeId bindScope = queryToScope[e.binding->scope];
              if (tbl.query > 0) {
                if (const auto *cte = findVisibleSymbol(bindScope, canonQual, SqlSymbolKind::Cte)) {
                  resolvedId = cte->id;
                }
              } else {
                for (const SymbolId dId : scriptDdlSymbols) {
                  const SymbolDef *def = graph.findSymbol(dId);
                  if (def && def->canonicalName == canonQual &&
                      def->declarationRange.end <= qualTok->range.begin) {
                    resolvedId = def->id;
                  }
                }
              }
            }
          }
        }
      }

      // Fallback scope-chain walk when expression binding didn't populate alias (e.g. correlated/recovered).
      if (resolvedId == 0) {
        for (ScopeId cur = qScope; cur != 0 && resolvedId == 0;) {
          for (auto it = graph.symbols_.rbegin(); it != graph.symbols_.rend(); ++it) {
            if (it->scope == cur && it->canonicalName == canonQual &&
                (it->kind == SqlSymbolKind::Alias || it->kind == SqlSymbolKind::Cte)) {
              resolvedId = it->id;
              break;
            }
          }
          const ScopeNode *node = graph.findScope(cur);
          cur = node ? node->parent : 0;
        }
      }

      if (resolvedId != 0) {
        addRef(resolvedId, qScope, qualTok->range, SymbolRole::Qualifier);
      }
    }
  }

  return graph;
}

RenamePlan computeSqlRenameEdits(Dialect dialect,
                                 const std::string &source,
                                 const Compilation &compilation,
                                 std::size_t offset,
                                 const std::string &newName,
                                 SqlExtension extension) {
  RenamePlan plan;
  plan.newName = newName;

  std::string trimmed = newName;
  while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.front()))) {
    trimmed.erase(trimmed.begin());
  }
  while (!trimmed.empty() && std::isspace(static_cast<unsigned char>(trimmed.back()))) {
    trimmed.pop_back();
  }
  if (trimmed.empty()) {
    plan.error = "New symbol name cannot be empty";
    return plan;
  }
  for (char c : trimmed) {
    if (c == '\r' || c == '\n' || c == '\0') {
      plan.error = "New symbol name cannot contain newlines or control characters";
      return plan;
    }
  }

  const auto graph = SqlSymbolGraph::build(dialect, source, compilation);
  const SymbolDef *sym = graph.symbolAtOffset(offset);
  if (!sym) {
    plan.error = "No renameable symbol at cursor";
    return plan;
  }
  if (sym->kind != SqlSymbolKind::Cte && sym->kind != SqlSymbolKind::Alias &&
      sym->kind != SqlSymbolKind::Table && sym->kind != SqlSymbolKind::View) {
    plan.error = "Symbol kind is not supported for graph rename";
    return plan;
  }

  plan.symbol = sym->id;
  plan.kind = sym->kind;
  plan.oldName = sym->name;

  const std::string unquotedNew = stripExistingIdentifierQuotes(trimmed);
  const std::string newCanon = upperFold(unquotedNew);
  for (const auto &other : graph.symbols()) {
    if (other.id == sym->id || other.scope != sym->scope) continue;
    if (other.canonicalName == newCanon) {
      plan.error = "Symbol '" + unquotedNew + "' already exists in the current scope";
      return plan;
    }
  }

  const std::string formatted = formatIdentifierForDialect(dialect, extension, trimmed);
  const auto refs = graph.referencesFor(sym->id);
  if (refs.empty()) {
    plan.error = "No editable symbol references found";
    return plan;
  }

  const auto parsedCst = cst::parseSqlCst(dialect, source);
  const auto cstRootRef = cst::SyntaxRef::root(parsedCst.green.get(), source);
  cst::CstEditor editor(dialect, source, parsedCst.redRoot());
  std::size_t lastEnd = 0;
  for (const auto &ref : refs) {
    if (!isValidRange(source, ref.range)) continue;
    if (!editor.empty() && ref.range.begin < lastEnd) continue;
    bool queued = false;
    const auto leaf = cstRootRef.deepestAt(ref.range.begin);
    if (leaf && leaf.isToken() && leaf.textRange().begin == ref.range.begin &&
        leaf.textRange().end == ref.range.end) {
      queued = editor.replaceRange(leaf.textRange(), formatted);
    }
    if (!queued) {
      if (auto tok = editor.findExactToken(ref.range)) queued = editor.replaceTokenText(*tok, formatted);
    }
    if (!queued) queued = editor.replaceRange(ref.range, formatted);
    if (queued) lastEnd = ref.range.end;
  }
  auto editResult = editor.commit(/*rebuildCst=*/false);
  if (!editResult.ok) {
    plan.error = editResult.error;
    return plan;
  }
  plan.edits = std::move(editResult.edits);
  if (plan.edits.empty()) {
    plan.error = "No editable symbol references found";
    return plan;
  }

  plan.ok = true;
  return plan;
}

std::vector<SqlInlayHint> computeSqlInlayHints(Dialect /*dialect*/,
                                               std::string_view source,
                                               const Compilation &compilation,
                                               const CatalogSnapshot *catalog) {
  std::vector<SqlInlayHint> hints;
  if (!compilation.syntaxValid || source.empty()) return hints;

  for (const auto &stmt : compilation.model.queries) {
    // 1. Positional ORDER BY ordinal -> output alias/column name hint
    for (const auto &ord : stmt.orderBy) {
      if (!ord.expression || ord.expression >= stmt.expressions.size()) continue;
      const auto &oe = stmt.expressions[ord.expression];
      if (!isModelNumberExpr(oe) || !isValidRange(source, oe.origin)) continue;
      if (oe.outputColumn && *oe.outputColumn < stmt.projections.size()) {
        const auto &proj = stmt.projections[*oe.outputColumn];
        std::string label = proj.alias;
        if (label.empty() && proj.expression && proj.expression < stmt.expressions.size()) {
          const auto &pe = stmt.expressions[proj.expression];
          if (isModelNameExpr(pe) && !pe.name.empty()) label = pe.name.back();
        }
        if (!label.empty()) {
          hints.push_back({oe.origin.end, SqlInlayHintKind::OrderByAlias, "/* " + label + " */"});
        }
      }
    }

    // 2. Positional INSERT INTO t (c1, c2) VALUES (v1, v2) column name hints
    if (stmt.kind == StatementKind::Insert && !stmt.rows.empty()) {
      std::vector<std::string> targetCols = stmt.columns;
      if (targetCols.empty() && stmt.target) {
        std::shared_ptr<const TableDefinition> targetDef = stmt.target->definition;
        if (!targetDef && catalog && !stmt.target->name.empty()) {
          if (auto found = catalog->findTable(stmt.context, stmt.target->name)) {
            targetDef = std::make_shared<const TableDefinition>(std::move(*found));
          }
        }
        if (targetDef) {
          for (const auto &c : targetDef->columns) {
            if (!c.hidden) targetCols.push_back(c.name);
          }
        }
      }
      if (!targetCols.empty()) {
        for (const auto &row : stmt.rows) {
          const std::size_t n = std::min(targetCols.size(), row.size());
          for (std::size_t ci = 0; ci < n; ++ci) {
            const ExprId eid = row[ci];
            if (eid && eid < stmt.expressions.size()) {
              const auto &ve = stmt.expressions[eid];
              if (isValidRange(source, ve.origin)) {
                hints.push_back({ve.origin.begin, SqlInlayHintKind::InsertColumn,
                                 targetCols[ci] + ": "});
              }
            }
          }
        }
      }
    }
  }

  std::sort(hints.begin(), hints.end(), [](const SqlInlayHint &a, const SqlInlayHint &b) {
    return a.offset < b.offset;
  });
  return hints;
}

} // namespace quesail::sql::compiler
