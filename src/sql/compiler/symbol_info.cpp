#include "quesail/sql/compiler/symbol_info.hpp"
#include "quesail/sql/compiler/symbol_graph.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include "conversion_internal.hpp"
#include "parser.hpp"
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

std::string trimSlice(std::string_view src, SourceRange r) {
  if (r.end <= r.begin || r.end > src.size()) return {};
  auto b = r.begin;
  auto e = r.end;
  while (b < e && std::isspace(static_cast<unsigned char>(src[b]))) ++b;
  while (e > b && std::isspace(static_cast<unsigned char>(src[e - 1]))) --e;
  return std::string(src.substr(b, e - b));
}

SourceRange shiftRange(SourceRange r, std::size_t base) {
  if (r.end <= r.begin) return {};
  return {r.begin + base, r.end + base};
}

SourceRange findDdlTableNameRange(const std::vector<Token> &tokens,
                                  SourceRange stmtOrigin,
                                  const std::vector<std::string> &name,
                                  Dialect dialect) {
  if (name.empty()) return {};
  SourceRange lastMatch{};
  bool seenTableOrView = false;
  for (const auto &t : tokens) {
    if (t.kind == TokenKind::Comment) continue;
    if (t.range.begin < stmtOrigin.begin) continue;
    if (stmtOrigin.end > stmtOrigin.begin && t.range.begin >= stmtOrigin.end) break;
    if (t.kind == TokenKind::Word) {
      const auto up = foldUpper(t.value);
      if (up == "TABLE" || up == "TABLES" || up == "VIEW") {
        seenTableOrView = true;
        continue;
      }
      if (seenTableOrView && (up == "AS" || up == "LIKE" || up == "COMMENT")) break;
    }
    if (t.kind == TokenKind::Symbol && (t.value == "(" || t.value == ";")) {
      if (seenTableOrView) break;
    }
    if (seenTableOrView && isIdentToken(t) && sameName(dialect, t.value, name.back())) {
      lastMatch = t.range;
    }
  }
  return lastMatch;
}

SourceRange findFirstIdentInRange(const std::vector<Token> &tokens,
                                  SourceRange range,
                                  std::string_view name,
                                  Dialect dialect) {
  if (range.end <= range.begin) return {};
  for (const auto &t : tokens) {
    if (t.range.begin < range.begin) continue;
    if (t.range.end > range.end) break;
    if (isIdentToken(t) && sameName(dialect, t.value, name)) return t.range;
  }
  return {};
}

struct LocalTableDef {
  std::string name;
  std::string qualifiedName;
  bool temporary = false;
  SourceRange nameRange = {};
  std::vector<SymbolColumnInfo> columns;
  std::vector<SourceRange> columnRanges;
  std::vector<std::string> primaryKey;
};

void extractLocalTableDefs(const Compilation &comp, std::size_t baseOffset,
                           std::vector<LocalTableDef> &out) {
  const auto src = comp.source.text();
  for (auto rootId : comp.model.roots) {
    if (rootId < 1 || rootId > comp.model.size()) continue;
    const auto &stmt = comp.model.at(rootId - 1);
    if (stmt.kind != StatementKind::Create || !stmt.ddl ||
        stmt.ddl->object != ObjectKind::Table || stmt.ddl->name.empty())
      continue;
    LocalTableDef def;
    def.name = stmt.ddl->name.back();
    def.qualifiedName = joinParts(stmt.ddl->name);
    def.temporary = stmt.ddl->temporary || stmt.ddl->globalTemporary;
    def.nameRange = shiftRange(findDdlTableNameRange(comp.tokens, stmt.origin, stmt.ddl->name, comp.dialect), baseOffset);
    for (const auto &constraint : stmt.ddl->constraints) {
      if (constraint.kind != ConstraintKind::PrimaryKey) continue;
      for (const auto &pkCol : constraint.columns) def.primaryKey.push_back(pkCol);
    }
    def.columns.reserve(stmt.ddl->definitions.size());
    def.columnRanges.reserve(stmt.ddl->definitions.size());
    for (const auto &c : stmt.ddl->definitions) {
      SymbolColumnInfo col;
      col.name = c.name;
      col.type = trimSlice(src, c.type.origin);
      col.notNull = c.nullable.has_value() && !*c.nullable;
      for (const auto &cc : c.constraints) {
        if (cc.kind == ConstraintKind::PrimaryKey) {
          col.primaryKey = true;
          if (std::none_of(def.primaryKey.begin(), def.primaryKey.end(),
                           [&](const std::string &p) { return sameName(comp.dialect, p, col.name); }))
            def.primaryKey.push_back(col.name);
        }
      }
      if (!col.primaryKey &&
          std::any_of(def.primaryKey.begin(), def.primaryKey.end(),
                      [&](const std::string &p) { return sameName(comp.dialect, p, col.name); }))
        col.primaryKey = true;
      if (c.defaultValue >= 1 && c.defaultValue < stmt.expressions.size())
        col.defaultValue = trimSlice(src, stmt.expressions[c.defaultValue].origin);
      if (c.comment) col.comment = *c.comment;
      def.columnRanges.push_back(shiftRange(findFirstIdentInRange(comp.tokens, c.origin, col.name, comp.dialect), baseOffset));
      def.columns.push_back(std::move(col));
    }
    out.push_back(std::move(def));
  }
}

std::string summarizeLocalTableDetail(const LocalTableDef &def) {
  std::string d = std::string(def.temporary ? "temporary table" : "table") +
      " (" + std::to_string(def.columns.size()) + " cols)";
  if (!def.primaryKey.empty()) {
    d += " · PK(";
    for (std::size_t i = 0; i < def.primaryKey.size(); ++i) {
      if (i > 0) d += ", ";
      d += def.primaryKey[i];
    }
    d += ")";
  }
  return d;
}

std::string formatLocalTableDocumentation(const LocalTableDef &def) {
  std::string doc;
  for (const auto &col : def.columns) {
    if (!doc.empty()) doc += '\n';
    doc += col.name;
    if (!col.type.empty()) doc += " " + col.type;
    if (col.notNull) doc += " NOT NULL";
    if (!col.defaultValue.empty()) doc += " DEFAULT " + col.defaultValue;
    if (!col.comment.empty()) doc += " -- " + col.comment;
  }
  return doc;
}

const LocalTableDef *findBestLocalTable(Dialect dialect,
                                        const std::vector<LocalTableDef> &tables,
                                        std::string_view name,
                                        std::size_t refOffset) {
  const LocalTableDef *before = nullptr;
  const LocalTableDef *first = nullptr;
  for (const auto &t : tables) {
    if (!sameName(dialect, t.name, name)) continue;
    if (!first) first = &t;
    if (t.nameRange.begin <= refOffset) before = &t;
  }
  return before ? before : first;
}

void applyLocalTableDef(SymbolInfo &info, const LocalTableDef &def) {
  info.kind = SqlSymbolKind::Table;
  info.temporary = def.temporary;
  info.name = def.name;
  info.qualifiedName = def.qualifiedName;
  info.columns = def.columns;
  info.detail = summarizeLocalTableDetail(def);
  info.documentation = formatLocalTableDocumentation(def);
  info.definitionRange = def.nameRange;
  info.canJumpToDefinition = (def.nameRange.end > def.nameRange.begin &&
                              (info.symbolRange.begin != def.nameRange.begin ||
                               info.symbolRange.end != def.nameRange.end));
}

std::string leadingSqlVerb(std::string_view sql) {
  std::size_t pos = 0;
  while (pos < sql.size()) {
    const unsigned char ch = static_cast<unsigned char>(sql[pos]);
    if (ch <= ' ') {
      ++pos;
    } else if (sql[pos] == '-' && pos + 1 < sql.size() && sql[pos + 1] == '-') {
      pos += 2;
      while (pos < sql.size() && sql[pos] != '\n') ++pos;
    } else if (sql[pos] == '/' && pos + 1 < sql.size() && sql[pos + 1] == '*') {
      pos += 2;
      while (pos + 1 < sql.size() && !(sql[pos] == '*' && sql[pos + 1] == '/')) ++pos;
      pos = std::min(sql.size(), pos + 2);
    } else {
      break;
    }
  }
  std::size_t end = pos;
  while (end < sql.size() && std::isalpha(static_cast<unsigned char>(sql[end]))) ++end;
  return foldUpper(std::string(sql.substr(pos, end - pos)));
}

void observeDdlIntoContext(ScriptContext &script, const Compilation &comp) {
  for (auto rootId : comp.model.roots) {
    if (rootId < 1 || rootId > comp.model.size()) continue;
    const auto &stmt = comp.model.at(rootId - 1);
    if (stmt.ddl && stmt.ddl->object == ObjectKind::Table &&
        (stmt.kind == StatementKind::Create || stmt.kind == StatementKind::Drop ||
         stmt.kind == StatementKind::Alter)) {
      (void)script.observe(comp.model, rootId);
    }
  }
}

void enrichSymbolFromTables(Dialect dialect,
                            SymbolInfo &info,
                            std::size_t absOffset,
                            const std::vector<LocalTableDef> &primary,
                            const std::vector<LocalTableDef> &fallback) {
  const auto lookupTable = [&](std::string_view tblName) -> const LocalTableDef * {
    if (const auto *hit = findBestLocalTable(dialect, primary, tblName, absOffset)) return hit;
    return findBestLocalTable(dialect, fallback, tblName, absOffset);
  };
  if (info.kind == SqlSymbolKind::Table && !info.name.empty()) {
    if (const auto *def = lookupTable(info.name)) applyLocalTableDef(info, *def);
  } else if (info.kind == SqlSymbolKind::Column && !info.qualifiedName.empty()) {
    const auto dot = info.qualifiedName.rfind('.');
    if (dot != std::string::npos) {
      const auto ownerPart = info.qualifiedName.substr(0, dot);
      const auto ownerDot = ownerPart.rfind('.');
      const auto tblName = ownerDot == std::string::npos ? ownerPart : ownerPart.substr(ownerDot + 1);
      if (const auto *def = lookupTable(tblName)) {
        for (std::size_t i = 0; i < def->columns.size() && i < def->columnRanges.size(); ++i) {
          if (sameName(dialect, def->columns[i].name, info.name) &&
              def->columnRanges[i].end > def->columnRanges[i].begin) {
            info.definitionRange = def->columnRanges[i];
            info.canJumpToDefinition = (info.symbolRange.begin != def->columnRanges[i].begin);
            break;
          }
        }
      }
    }
  }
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
    // Check DML target table (INSERT/REPLACE/UPDATE/DELETE) and DDL target table (CREATE/DROP/ALTER TABLE).
    if (stmt.target && rangeContains(stmt.target->sourceNameOrigin, tok->range) && !stmt.target->name.empty()) {
      SymbolInfo info;
      info.kind = SqlSymbolKind::Table;
      info.name = stmt.target->name.back();
      info.qualifiedName = joinParts(stmt.target->name);
      info.symbolRange = tok->range;
      info.definitionRange = stmt.target->sourceNameOrigin;
      if (stmt.target->definition) {
        info.temporary = stmt.target->definition->sessionTemporary;
        info.detail = summarizeTableDetail(*stmt.target->definition, info.temporary ? "temporary table" : "table");
        info.documentation = stmt.target->definition->comment;
      } else {
        info.detail = "table";
      }
      return info;
    }
    if (stmt.ddl && stmt.ddl->object == ObjectKind::Table && !stmt.ddl->name.empty()) {
      const auto ddlNameRange = findDdlTableNameRange(compilation.tokens, stmt.origin, stmt.ddl->name, dialect);
      if (rangeContains(ddlNameRange, tok->range)) {
        SymbolInfo info;
        info.kind = SqlSymbolKind::Table;
        info.name = stmt.ddl->name.back();
        info.qualifiedName = joinParts(stmt.ddl->name);
        info.temporary = stmt.ddl->temporary || stmt.ddl->globalTemporary;
        info.symbolRange = tok->range;
        info.definitionRange = ddlNameRange;
        info.detail = info.temporary ? "temporary table" : "table";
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

SymbolInfo inspectSqlSymbolInScript(Dialect dialect,
                                    const std::string &source,
                                    const LanguageOptions &options,
                                    const CatalogSnapshot *catalog,
                                    const NameResolutionContext &names,
                                    std::size_t offset) {
  if (source.empty() || source.size() > options.limits.sourceBytes || offset > source.size())
    return {};
  std::vector<Diagnostic> normErrors;
  auto normalized = normalizeConversionScript(dialect, source, options, normErrors);
  if (!normErrors.empty()) normalized = source;

  Compilation scriptLex(dialect, normalized, options, "<symbol script>");
  lex(scriptLex, true);
  std::vector<Token> tokens;
  tokens.reserve(scriptLex.tokens.size());
  for (const auto &t : scriptLex.tokens)
    if (t.kind != TokenKind::Comment && t.kind != TokenKind::End) tokens.push_back(t);
  if (tokens.empty()) return {};

  auto isSep = [](const Token &t) { return t.kind == TokenKind::Symbol && t.value == ";"; };
  ScriptContext scriptCtx(dialect, catalog, names);
  std::vector<LocalTableDef> scriptTables;
  std::size_t i = 0;
  std::size_t stmtCount = 0;
  while (i < tokens.size() && stmtCount < options.limits.statements) {
    if (isSep(tokens[i])) {
      ++i;
      continue;
    }
    ++stmtCount;
    const std::size_t begin = tokens[i].range.begin;
    const bool routine = isRoutineStart(dialect, tokens, i, options);
    if (routine) {
      const auto routineText = normalized.substr(begin);
      const auto rc = compileRoutine(dialect, routineText, options, &scriptCtx, names);
      const std::size_t scriptEnd = rc.ast.scriptEnd();
      const std::size_t routineEnd = scriptEnd > 0 ? std::min(normalized.size(), begin + scriptEnd) : normalized.size();
      if (offset >= begin && offset <= routineEnd && rc.ast.nodes.size() > 1) {
        const std::size_t localOffset = offset - begin;
        ScriptContext localCtx(dialect, &scriptCtx, names);
        std::vector<LocalTableDef> routineTables;
        SymbolInfo hit;
        const ProceduralAstNode *hitNode = nullptr;
        std::size_t hitBase = 0;
        for (const auto &node : rc.ast.nodes) {
          if (node.kind != ProceduralKind::Sql || node.expression.end <= node.expression.begin ||
              node.expression.end > routineText.size())
            continue;
          const std::size_t nodeBase = begin + node.expression.begin;
          const std::string nodeSql = routineText.substr(node.expression.begin,
                                                         node.expression.end - node.expression.begin);
          const std::string verb = leadingSqlVerb(nodeSql);
          const bool isActive = (node.expression.begin <= localOffset && localOffset <= node.expression.end);
          const bool isDdl = (verb == "CREATE" || verb == "DROP" || verb == "ALTER");
          if (!isActive && !isDdl) continue;
          auto nodeComp = compile(dialect, nodeSql, options, &localCtx, names);
          if (!nodeComp) continue;
          if (isActive) {
            hit = inspectSqlSymbol(dialect, nodeSql, *nodeComp, &localCtx, names, localOffset - node.expression.begin);
            hit.symbolRange = shiftRange(hit.symbolRange, nodeBase);
            hit.definitionRange = shiftRange(hit.definitionRange, nodeBase);
            hitNode = &node;
            hitBase = nodeBase;
          }
          if (isDdl && nodeComp->syntaxValid) {
            extractLocalTableDefs(*nodeComp, nodeBase, routineTables);
            observeDdlIntoContext(localCtx, *nodeComp);
          }
        }
        if (hitNode) {
          enrichSymbolFromTables(dialect, hit, offset, routineTables, scriptTables);
          (void)hitBase;
          return hit;
        }
        return {};
      }
      if (scriptEnd > 0) {
        while (i < tokens.size() && tokens[i].range.begin < routineEnd) ++i;
        continue;
      }
    }

    const std::size_t next = statementEndIndex({dialect, options.extension}, tokens, i);
    const std::size_t last = std::min(next, tokens.size() - 1);
    const std::size_t end = tokens[last].range.end;
    const bool inside = (offset >= begin && offset <= end);
    const std::string stmtSql = normalized.substr(begin, end - begin);
    const std::string verb = leadingSqlVerb(stmtSql);
    const bool isDdl = (verb == "CREATE" || verb == "DROP" || verb == "ALTER");
    if (inside) {
      auto stmtComp = compile(dialect, stmtSql, options, &scriptCtx, names);
      if (!stmtComp) return {};
      if (isDdl && stmtComp->syntaxValid) extractLocalTableDefs(*stmtComp, begin, scriptTables);
      auto info = inspectSqlSymbol(dialect, stmtSql, *stmtComp, &scriptCtx, names, offset - begin);
      info.symbolRange = shiftRange(info.symbolRange, begin);
      info.definitionRange = shiftRange(info.definitionRange, begin);
      enrichSymbolFromTables(dialect, info, offset, scriptTables, {});
      return info;
    }
    if (isDdl && begin < offset) {
      auto stmtComp = compile(dialect, stmtSql, options, &scriptCtx, names);
      if (stmtComp && stmtComp->syntaxValid) {
        extractLocalTableDefs(*stmtComp, begin, scriptTables);
        observeDdlIntoContext(scriptCtx, *stmtComp);
      }
    }
    i = last + 1;
  }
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
