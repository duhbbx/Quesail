#include "quesail/sql/compiler/symbol_info.hpp"
#include "quesail/sql/compiler/symbol_graph.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include <algorithm>
#include <cctype>
#include <set>

namespace quesail::sql::compiler {
namespace {

std::string foldUpper(std::string s) {
  for (char &ch : s)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return s;
}

bool sameName(Dialect, std::string_view a, std::string_view b) {
  return foldUpper(std::string(a)) == foldUpper(std::string(b));
}

bool isIdentToken(const Token &t) {
  return t.kind == TokenKind::Word || t.kind == TokenKind::Identifier;
}

const Token *findTokenAt(const std::vector<Token> &tokens, std::size_t offset) {
  const Token *fallback = nullptr;
  for (const auto &t : tokens) {
    if (t.kind == TokenKind::End || t.kind == TokenKind::Comment) continue;
    if (!isIdentToken(t)) continue;
    if (t.range.begin <= offset && offset < t.range.end) return &t;
    if (offset == t.range.end) fallback = &t;
  }
  return fallback;
}

bool rangeContains(SourceRange outer, SourceRange inner) {
  return outer.end > outer.begin && inner.end >= inner.begin &&
         outer.begin <= inner.begin && inner.end <= outer.end;
}

const char *valueCategoryLabel(ValueType t) {
  switch (t) {
  case ValueType::Null: return "NULL";
  case ValueType::Boolean: return "BOOLEAN";
  case ValueType::Integer: return "INTEGER";
  case ValueType::Decimal: return "DECIMAL";
  case ValueType::String: return "STRING";
  case ValueType::Binary: return "BINARY";
  default: return "UNKNOWN";
  }
}

std::string formatSqlType(const SqlType &st, ValueType fallback) {
  switch (st.family) {
  case TypeFamily::Null: return "NULL";
  case TypeFamily::Boolean: return "BOOLEAN";
  case TypeFamily::Integer: return "INTEGER";
  case TypeFamily::Numeric: return "NUMERIC";
  case TypeFamily::Decimal: return "DECIMAL";
  case TypeFamily::Floating: return "DOUBLE";
  case TypeFamily::String: return "TEXT";
  case TypeFamily::Bytes: return "BYTES";
  case TypeFamily::Character: return "CHAR";
  case TypeFamily::VarCharacter: return "VARCHAR";
  case TypeFamily::Binary: return "BINARY";
  case TypeFamily::VarBinary: return "VARBINARY";
  case TypeFamily::Date: return "DATE";
  case TypeFamily::Time: return "TIME";
  case TypeFamily::Timestamp: return "TIMESTAMP";
  case TypeFamily::Interval: return "INTERVAL";
  default:
    return fallback == ValueType::Unknown ? std::string{} : std::string(valueCategoryLabel(fallback));
  }
}

std::string joinParts(const std::vector<std::string> &parts) {
  std::string out;
  for (std::size_t i = 0; i < parts.size(); ++i) {
    if (i > 0) out += ".";
    out += parts[i];
  }
  return out;
}

SourceRange findCteDeclRange(const Compilation &compilation,
                             const ModelStatement &ownerStmt,
                             const ModelStatement::CTE &cte) {
  std::size_t limitEnd = compilation.source.text().size();
  if (cte.query >= 1 && cte.query <= compilation.model.size()) {
    const auto &cteQuery = compilation.model.at(cte.query - 1);
    if (cteQuery.origin.end > cteQuery.origin.begin)
      limitEnd = std::min(limitEnd, cteQuery.origin.begin);
  }
  std::size_t searchBegin = ownerStmt.origin.begin;
  for (std::size_t i = 0; i < compilation.tokens.size(); ++i) {
    const auto &t = compilation.tokens[i];
    if (t.range.end > limitEnd) break;
    if (t.range.begin < searchBegin || !isIdentToken(t)) continue;
    if (sameName(compilation.dialect, t.value, cte.name)) {
      // Confirm followed by '(' or 'AS' (skipping comments).
      for (std::size_t j = i + 1; j < compilation.tokens.size(); ++j) {
        const auto &next = compilation.tokens[j];
        if (next.kind == TokenKind::Comment) continue;
        if ((next.kind == TokenKind::Symbol && next.value == "(") ||
            (next.kind == TokenKind::Word && foldUpper(next.value) == "AS"))
          return t.range;
        break;
      }
    }
  }
  return {};
}

struct CteLookupHit {
  const ModelStatement *owner = nullptr;
  const ModelStatement::CTE *cte = nullptr;
  SourceRange declRange;
};

std::optional<CteLookupHit> findVisibleCte(const Compilation &compilation,
                                           std::size_t offset,
                                           std::string_view name) {
  for (const auto &stmt : compilation.model.queries) {
    if (stmt.ctes.empty()) continue;
    if (stmt.origin.end > stmt.origin.begin &&
        !(stmt.origin.begin <= offset && offset <= stmt.origin.end))
      continue;
    for (const auto &cte : stmt.ctes) {
      if (sameName(compilation.dialect, cte.name, name))
        return CteLookupHit{&stmt, &cte, findCteDeclRange(compilation, stmt, cte)};
    }
  }
  return std::nullopt;
}

std::string summarizeTableDetail(const TableDefinition &def, const std::string &kindLabel) {
  std::string d = kindLabel + " (" + std::to_string(def.columns.size()) + " cols)";
  if (def.primaryKeyKnown && !def.primaryKey.empty()) {
    d += " · PK(";
    for (std::size_t i = 0; i < def.primaryKey.size(); ++i) {
      if (i > 0) d += ", ";
      d += def.primaryKey[i];
    }
    d += ")";
  }
  return d;
}

const ModelStatement *innermostStatementAt(const ModelProgram &program, SourceRange r) {
  const ModelStatement *best = nullptr;
  std::size_t bestLen = std::size_t(-1);
  for (const auto &stmt : program.queries) {
    if (stmt.origin.end <= stmt.origin.begin) continue;
    if (stmt.origin.begin <= r.begin && r.end <= stmt.origin.end) {
      const auto len = stmt.origin.end - stmt.origin.begin;
      if (len < bestLen) {
        best = &stmt;
        bestLen = len;
      }
    }
  }
  if (!best && !program.roots.empty()) {
    const auto root = program.roots.front();
    if (root >= 1 && root <= program.size()) return &program.at(root - 1);
  }
  return best;
}

} // namespace

SymbolInfo inspectSqlSymbol(Dialect dialect,
                            const std::string & /*source*/,
                            const Compilation &compilation,
                            const CatalogSnapshot *catalog,
                            const NameResolutionContext &names,
                            std::size_t offset) {
  const auto *tok = findTokenAt(compilation.tokens, offset);
  if (!tok) return {};

  const auto &model = compilation.model;
  const ModelStatement *enclosing = innermostStatementAt(model, tok->range);

  // 1. Check CTE declaration header directly under cursor.
  for (const auto &stmt : model.queries) {
    for (const auto &cte : stmt.ctes) {
      const auto decl = findCteDeclRange(compilation, stmt, cte);
      if (rangeContains(decl, tok->range)) {
        SymbolInfo info;
        info.kind = SqlSymbolKind::Cte;
        info.name = cte.name;
        info.qualifiedName = cte.name;
        info.symbolRange = tok->range;
        info.definitionRange = decl;
        info.canJumpToDefinition = false;
        info.detail = cte.definition
            ? summarizeTableDetail(*cte.definition, "CTE")
            : "CTE";
        return info;
      }
    }
  }

  // 2. Inspect bound expressions (columns, qualifiers, function calls) inside enclosing/any query.
  const ModelStatement *bestExprStmt = nullptr;
  const ModelExpression *bestExpr = nullptr;
  std::size_t bestExprLen = std::size_t(-1);
  for (const auto &stmt : model.queries) {
    for (std::size_t i = 1; i < stmt.expressions.size(); ++i) {
      const auto &e = stmt.expressions[i];
      if (e.origin.end <= e.origin.begin) continue;
      if (e.origin.begin <= tok->range.begin && tok->range.end <= e.origin.end) {
        const auto len = e.origin.end - e.origin.begin;
        if (len <= bestExprLen) {
          bestExprLen = len;
          bestExpr = &e;
          bestExprStmt = &stmt;
        }
      }
    }
  }

  if (bestExpr && bestExprStmt) {
    // 2a. Function call name at start of ExprKind::Call (or built-in syntax call like COALESCE/CAST/NULLIF)
    bool onCallName = false;
    std::vector<std::string> callParts;
    if (bestExpr->kind == ExprKind::Call && !bestExpr->name.empty()) {
      for (const auto &t : compilation.tokens) {
        if (t.range.begin < bestExpr->origin.begin) continue;
        if (t.range.begin >= bestExpr->origin.end) break;
        if (t.kind == TokenKind::Symbol && t.value == "(") break;
        if (t.range.begin == tok->range.begin && t.range.end == tok->range.end) {
          onCallName = true;
          callParts = bestExpr->name;
          break;
        }
      }
    } else if (bestExpr->kind != ExprKind::Name) {
      for (std::size_t ti = 0; ti < compilation.tokens.size(); ++ti) {
        if (compilation.tokens[ti].range.begin == tok->range.begin &&
            compilation.tokens[ti].range.end == tok->range.end) {
          std::size_t nj = ti + 1;
          while (nj < compilation.tokens.size() && compilation.tokens[nj].kind == TokenKind::Comment) ++nj;
          static const std::set<std::string> clauseWords = {
              "IN", "NOT", "EXISTS", "ANY", "ALL", "SOME", "AND", "OR", "ON", "USING",
              "SELECT", "FROM", "WHERE", "HAVING", "GROUP", "ORDER", "BY", "OVER",
              "PARTITION", "FILTER", "WITH", "AS", "VALUES", "SET", "CASE", "WHEN",
              "THEN", "ELSE", "CHECK", "PRIMARY", "UNIQUE", "REFERENCES", "INTO"};
          if (nj < compilation.tokens.size() && compilation.tokens[nj].kind == TokenKind::Symbol &&
              compilation.tokens[nj].value == "(" && !clauseWords.count(foldUpper(tok->value))) {
            onCallName = true;
            callParts.push_back(tok->value);
          }
          break;
        }
      }
    }
    if (onCallName && !callParts.empty()) {
      SymbolInfo info;
      info.kind = SqlSymbolKind::Function;
      info.name = tok->value;
      info.qualifiedName = joinParts(callParts);
      info.symbolRange = tok->range;
      info.typeName = formatSqlType(model.types.get(bestExpr->sqlType), bestExpr->type);
      if (catalog) {
        auto routines = catalog->findRoutines(names, callParts, false);
        if (routines.empty()) routines = catalog->findRoutines(names, callParts, true);
        if (!routines.empty()) {
          const auto &r = routines.front();
          info.documentation = r.comment;
          info.detail = (r.procedure ? "procedure(" : "function(") +
              std::to_string(r.minArguments) +
              (r.variadic ? "+ args)" : (r.maxArguments > r.minArguments ? ".." + std::to_string(r.maxArguments) + " args)" : " args)"));
        }
      }
      if (info.detail.empty()) {
        std::vector<bool> quoted(callParts.size(), false);
        if (auto op = builtinOperator(dialect, callParts, quoted, bestExpr->operands.size())) {
          info.detail = "built-in function";
          if (info.typeName.empty() && op->fixedResult != ValueType::Unknown)
            info.typeName = valueCategoryLabel(op->fixedResult);
        } else {
          info.detail = info.typeName.empty() ? "function" : ("returns " + info.typeName);
        }
      }
      return info;
    }

    // 2b. Qualified or unqualified column reference (`u.id` or `id`)
    if (bestExpr->kind == ExprKind::Name && !bestExpr->name.empty()) {
      // Did user click on the qualifier prefix of `alias.col`?
      const bool hasQualifierDot = bestExpr->name.size() >= 2 &&
          tok->range.end < bestExpr->origin.end;
      if (hasQualifierDot && sameName(dialect, tok->value, bestExpr->name.front())) {
        SymbolInfo info;
        info.symbolRange = tok->range;
        info.name = tok->value;
        if (bestExpr->ext && bestExpr->ext->qualifierDeclaration.end > bestExpr->ext->qualifierDeclaration.begin) {
          info.definitionRange = bestExpr->ext->qualifierDeclaration;
          info.canJumpToDefinition = (tok->range.begin != info.definitionRange.begin);
        }
        if (bestExpr->binding && bestExpr->binding->scope >= 1 && bestExpr->binding->scope <= model.size()) {
          const auto &scopeStmt = model.at(bestExpr->binding->scope - 1);
          if (bestExpr->binding->table < scopeStmt.tables.size()) {
            const auto &tbl = scopeStmt.tables[bestExpr->binding->table];
            if (!tbl.alias.empty() && !tbl.name.empty() && !sameName(dialect, tbl.alias, tbl.name.back())) {
              info.kind = SqlSymbolKind::Alias;
              info.qualifiedName = joinParts(tbl.name);
              info.detail = "alias for " + info.qualifiedName;
              if (tbl.aliasOrigin.end > tbl.aliasOrigin.begin) {
                info.definitionRange = tbl.aliasOrigin;
                info.canJumpToDefinition = (tok->range.begin != info.definitionRange.begin);
              }
            } else if (tbl.query > 0 && !tbl.name.empty()) {
              if (auto hit = findVisibleCte(compilation, tok->range.begin, tbl.name.back())) {
                info.kind = SqlSymbolKind::Cte;
                info.qualifiedName = hit->cte->name;
                info.definitionRange = hit->declRange;
                info.canJumpToDefinition = (hit->declRange.end > hit->declRange.begin &&
                                            tok->range.begin != hit->declRange.begin);
                info.detail = tbl.definition ? summarizeTableDetail(*tbl.definition, "CTE") : "CTE";
              }
            }
            if (info.kind == SqlSymbolKind::None) {
              info.kind = SqlSymbolKind::Alias;
              info.qualifiedName = tbl.name.empty() ? tbl.alias : joinParts(tbl.name);
              info.detail = tbl.definition ? summarizeTableDetail(*tbl.definition, "relation") : "relation";
              if (tbl.sourceNameOrigin.end > tbl.sourceNameOrigin.begin &&
                  info.definitionRange.end <= info.definitionRange.begin) {
                info.definitionRange = tbl.sourceNameOrigin;
                info.canJumpToDefinition = (tok->range.begin != info.definitionRange.begin);
              }
            }
            return info;
          }
        }
        if (info.definitionRange.end > info.definitionRange.begin) {
          info.kind = SqlSymbolKind::Alias;
          info.detail = "table alias";
          return info;
        }
      }

      // Column itself!
      SymbolInfo info;
      info.kind = SqlSymbolKind::Column;
      info.name = bestExpr->name.back();
      info.qualifiedName = joinParts(bestExpr->name);
      info.symbolRange = tok->range;
      info.typeName = formatSqlType(model.types.get(bestExpr->sqlType), bestExpr->type);
      if (bestExpr->binding && bestExpr->binding->scope >= 1 && bestExpr->binding->scope <= model.size()) {
        const auto &scopeStmt = model.at(bestExpr->binding->scope - 1);
        if (bestExpr->binding->table < scopeStmt.tables.size()) {
          const auto &tbl = scopeStmt.tables[bestExpr->binding->table];
          const std::string ownerLabel = !tbl.alias.empty() ? tbl.alias : joinParts(tbl.name);
          if (tbl.definition && bestExpr->binding->column < tbl.definition->columns.size()) {
            const auto &colDef = tbl.definition->columns[bestExpr->binding->column];
            info.name = colDef.name;
            if (!ownerLabel.empty()) info.qualifiedName = ownerLabel + "." + colDef.name;
            if (info.typeName.empty()) {
              info.typeName = colDef.sqlType
                  ? formatSqlType(*colDef.sqlType, colDef.type)
                  : valueCategoryLabel(colDef.type);
            }
            info.documentation = colDef.comment;
            std::string det = ownerLabel.empty() ? "column" : ("from " + ownerLabel);
            if (!info.typeName.empty()) det += " · " + info.typeName;
            if (colDef.nonNullKnown) det += " · NOT NULL";
            if (tbl.definition->primaryKeyKnown &&
                std::any_of(tbl.definition->primaryKey.begin(), tbl.definition->primaryKey.end(),
                            [&](const std::string &pk) { return sameName(dialect, pk, colDef.name); }))
              det += " · PK";
            info.detail = det;
          }
          // Jump to derived projection in CTE or subquery if available.
          if (tbl.query >= 1 && tbl.query <= model.size()) {
            const auto &sub = model.at(tbl.query - 1);
            if (bestExpr->binding->column < sub.projections.size()) {
              const auto &proj = sub.projections[bestExpr->binding->column];
              const auto defRange = proj.aliasOrigin.end > proj.aliasOrigin.begin
                  ? proj.aliasOrigin
                  : (proj.expression && proj.expression < sub.expressions.size()
                         ? sub.expressions[proj.expression].origin : SourceRange{});
              if (defRange.end > defRange.begin && defRange.begin != tok->range.begin) {
                info.definitionRange = defRange;
                info.canJumpToDefinition = true;
              }
            }
          }
        }
      }
      if (info.detail.empty()) {
        info.detail = info.typeName.empty() ? "column" : ("column · " + info.typeName);
      }
      return info;
    }
  }

  // 3. Check FROM/JOIN tables, CTE references, and explicit alias declarations across queries.
  for (const auto &stmt : model.queries) {
    for (const auto &tbl : stmt.tables) {
      if (rangeContains(tbl.aliasOrigin, tok->range)) {
        SymbolInfo info;
        info.kind = SqlSymbolKind::Alias;
        info.name = tbl.alias;
        info.qualifiedName = tbl.name.empty() ? tbl.alias : joinParts(tbl.name);
        info.symbolRange = tok->range;
        info.definitionRange = tbl.aliasOrigin;
        info.canJumpToDefinition = false;
        info.detail = tbl.definition
            ? summarizeTableDetail(*tbl.definition, "alias for " + info.qualifiedName)
            : ("alias for " + info.qualifiedName);
        if (tbl.definition) info.documentation = tbl.definition->comment;
        return info;
      }
      if (rangeContains(tbl.sourceNameOrigin, tok->range)) {
        SymbolInfo info;
        info.symbolRange = tok->range;
        if (tbl.query > 0 && !tbl.name.empty()) {
          if (auto hit = findVisibleCte(compilation, tok->range.begin, tbl.name.back())) {
            info.kind = SqlSymbolKind::Cte;
            info.name = hit->cte->name;
            info.qualifiedName = hit->cte->name;
            info.definitionRange = hit->declRange;
            info.canJumpToDefinition = (hit->declRange.end > hit->declRange.begin &&
                                        tok->range.begin != hit->declRange.begin);
            info.detail = tbl.definition ? summarizeTableDetail(*tbl.definition, "CTE") : "CTE";
            return info;
          }
        }
        const std::string qName = tbl.name.empty() ? tbl.alias : joinParts(tbl.name);
        bool isView = false;
        if (catalog && !tbl.name.empty()) {
          // Check catalog objects matching name for View kind cleanly.
          auto objs = catalog->matchingObjects(names, CatalogObjectKind::View, 32,
                                               [&](const std::string &, const std::string &,
                                                   const std::string &n, const std::string &) {
                                                 return sameName(dialect, n, tbl.name.back());
                                               });
          if (!objs.empty()) isView = true;
        }
        info.kind = isView ? SqlSymbolKind::View : SqlSymbolKind::Table;
        info.name = tbl.name.empty() ? tbl.alias : tbl.name.back();
        info.qualifiedName = qName;
        info.definitionRange = tbl.sourceNameOrigin;
        if (tbl.definition) {
          info.detail = summarizeTableDetail(*tbl.definition, isView ? "view" : "table");
          info.documentation = tbl.definition->comment;
        } else {
          info.detail = isView ? "view" : "table";
        }
        return info;
      }
    }
    for (const auto &proj : stmt.projections) {
      if (rangeContains(proj.aliasOrigin, tok->range)) {
        SymbolInfo info;
        info.kind = SqlSymbolKind::Column;
        info.name = proj.alias;
        info.qualifiedName = proj.alias;
        info.symbolRange = tok->range;
        info.definitionRange = proj.aliasOrigin;
        if (proj.expression && proj.expression < stmt.expressions.size()) {
          const auto &e = stmt.expressions[proj.expression];
          info.typeName = formatSqlType(model.types.get(e.sqlType), e.type);
        }
        info.detail = info.typeName.empty() ? "output alias" : ("output alias · " + info.typeName);
        return info;
      }
    }
  }

  // Fallback for built-in function keywords (e.g. COALESCE/NULLIF/CAST) whose lowered AST/model expression span might differ:
  {
    static const std::set<std::string> clauseWords = {
        "IN", "NOT", "EXISTS", "ANY", "ALL", "SOME", "AND", "OR", "ON", "USING",
        "SELECT", "FROM", "WHERE", "HAVING", "GROUP", "ORDER", "BY", "OVER",
        "PARTITION", "FILTER", "WITH", "AS", "VALUES", "SET", "CASE", "WHEN",
        "THEN", "ELSE", "CHECK", "PRIMARY", "UNIQUE", "REFERENCES", "INTO"};
    for (std::size_t ti = 0; ti < compilation.tokens.size(); ++ti) {
      if (compilation.tokens[ti].range.begin == tok->range.begin &&
          compilation.tokens[ti].range.end == tok->range.end) {
        std::size_t nj = ti + 1;
        while (nj < compilation.tokens.size() && compilation.tokens[nj].kind == TokenKind::Comment) ++nj;
        if (nj < compilation.tokens.size() && compilation.tokens[nj].kind == TokenKind::Symbol &&
            compilation.tokens[nj].value == "(" && !clauseWords.count(foldUpper(tok->value))) {
          SymbolInfo info;
          info.kind = SqlSymbolKind::Function;
          info.name = tok->value;
          info.qualifiedName = tok->value;
          info.symbolRange = tok->range;
          if (bestExpr)
            info.typeName = formatSqlType(model.types.get(bestExpr->sqlType), bestExpr->type);
          std::vector<bool> quoted(1, false);
          if (auto op = builtinOperator(dialect, {tok->value}, quoted, bestExpr ? bestExpr->operands.size() : 1)) {
            info.detail = "built-in function";
            if (info.typeName.empty() && op->fixedResult != ValueType::Unknown)
              info.typeName = valueCategoryLabel(op->fixedResult);
          } else {
            info.detail = info.typeName.empty() ? "function" : ("returns " + info.typeName);
          }
          return info;
        }
        break;
      }
    }
  }
  (void)enclosing;
  return {};
}

std::vector<SourceRange> collectSymbolOccurrences(Dialect dialect,
                                                  const std::string &source,
                                                  const Compilation &compilation,
                                                  std::size_t offset) {
  const auto *tok = findTokenAt(compilation.tokens, offset);
  if (!tok) return {};

  const auto graph = SqlSymbolGraph::build(dialect, source, compilation);
  if (const auto *sym = graph.symbolAtOffset(offset)) {
    const auto refs = graph.referencesFor(sym->id);
    if (!refs.empty()) {
      std::vector<SourceRange> out;
      out.reserve(refs.size());
      for (const auto &ref : refs) {
        if (ref.range.end > ref.range.begin) out.push_back(ref.range);
      }
      if (!out.empty()) return out;
    }
  }

  NameResolutionContext emptyCtx;
  const auto info = inspectSqlSymbol(dialect, source, compilation, nullptr, emptyCtx, offset);
  std::vector<SourceRange> ranges;
  std::set<std::pair<std::size_t, std::size_t>> seen;
  auto pushRange = [&](SourceRange r) {
    if (r.end > r.begin && seen.insert({r.begin, r.end}).second)
      ranges.push_back(r);
  };

  if (info.kind == SqlSymbolKind::Cte) {
    for (const auto &stmt : compilation.model.queries) {
      for (const auto &cte : stmt.ctes) {
        if (sameName(dialect, cte.name, info.name))
          pushRange(findCteDeclRange(compilation, stmt, cte));
      }
      for (const auto &tbl : stmt.tables) {
        if (tbl.query > 0 && !tbl.name.empty() && sameName(dialect, tbl.name.back(), info.name)) {
          pushRange(tbl.sourceNameOrigin);
          if (tbl.alias.empty() || sameName(dialect, tbl.alias, info.name)) {
            for (const auto &e : stmt.expressions) {
              if (e.kind == ExprKind::Name && e.name.size() >= 2 &&
                  sameName(dialect, e.name.front(), info.name)) {
                for (const auto &t : compilation.tokens) {
                  if (t.range.begin == e.origin.begin && sameName(dialect, t.value, info.name)) {
                    pushRange(t.range);
                    break;
                  }
                }
              }
            }
          }
        }
      }
    }
  } else if (info.kind == SqlSymbolKind::Alias) {
    for (const auto &stmt : compilation.model.queries) {
      for (const auto &tbl : stmt.tables) {
        const auto &label = tbl.alias.empty() ? (tbl.name.empty() ? std::string{} : tbl.name.back()) : tbl.alias;
        if (!sameName(dialect, label, info.name)) continue;
        if (tbl.aliasOrigin.end > tbl.aliasOrigin.begin) pushRange(tbl.aliasOrigin);
        else pushRange(tbl.sourceNameOrigin);
      }
      for (const auto &e : stmt.expressions) {
        if (e.kind == ExprKind::Name && e.name.size() >= 2 && sameName(dialect, e.name.front(), info.name)) {
          for (const auto &t : compilation.tokens) {
            if (t.range.begin == e.origin.begin && isIdentToken(t) && sameName(dialect, t.value, info.name)) {
              pushRange(t.range);
              break;
            }
          }
        }
      }
    }
  } else if (info.kind == SqlSymbolKind::Column) {
    for (const auto &stmt : compilation.model.queries) {
      for (const auto &e : stmt.expressions) {
        if (e.kind == ExprKind::Name && !e.name.empty() && sameName(dialect, e.name.back(), info.name)) {
          // Find the column identifier token at the tail of e.origin.
          const Token *lastTok = nullptr;
          for (const auto &t : compilation.tokens) {
            if (t.range.begin < e.origin.begin) continue;
            if (t.range.end > e.origin.end) break;
            if (isIdentToken(t)) lastTok = &t;
          }
          if (lastTok && sameName(dialect, lastTok->value, info.name))
            pushRange(lastTok->range);
        }
      }
    }
  }

  std::sort(ranges.begin(), ranges.end(), [](SourceRange a, SourceRange b) {
    return a.begin != b.begin ? a.begin < b.begin : a.end < b.end;
  });
  return ranges;
}

} // namespace quesail::sql::compiler
