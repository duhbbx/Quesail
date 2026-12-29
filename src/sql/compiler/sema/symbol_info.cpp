#include "symbol_info_internal.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"
#include "quesail/sql/compiler/query_inspection.hpp"
#include "quesail/sql/compiler/flow_type_analysis.hpp"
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
using namespace symbol_detail;

bool isNamespaceBeforeObject(Dialect dialect, const NameResolutionContext &names,
                             const std::vector<Token> &tokens,
                             const std::vector<std::string> &parts,
                             SourceRange fullRange,
                             const Token &tok,
                             const CatalogSnapshot *catalog,
                             const std::vector<LocalPackageSpecDef> &specs,
                             SymbolInfo &info) {
  if (parts.size() < 2) return false;
  // Find which part index in `parts` corresponds to `tok`.
  std::vector<Token> partTokens;
  for (const auto &t : tokens) {
    if (t.kind == TokenKind::Comment) continue;
    if (t.range.begin < fullRange.begin) continue;
    if (fullRange.end > fullRange.begin && t.range.end > fullRange.end) break;
    if (isIdentToken(t)) partTokens.push_back(t);
  }
  if (partTokens.size() < 2) return false;
  std::size_t idx = partTokens.size();
  for (std::size_t i = 0; i < partTokens.size(); ++i) {
    if (partTokens[i].range.begin == tok.range.begin && partTokens[i].range.end == tok.range.end) {
      idx = i;
      break;
    }
  }
  if (idx + 1 >= partTokens.size()) return false;
  const std::size_t rem = partTokens.size() - 1 - idx;
  info.name = tok.value;
  info.qualifiedName = tok.value;
  info.symbolRange = tok.range;
  info.definitionRange = tok.range;
  if (rem == 2) {
    info.kind = SqlSymbolKind::Database;
    info.detail = "database";
    enrichCatalogNamespaceHover(dialect, catalog, names, info);
    return true;
  }
  if (rem == 1) {
    const std::string schemaHint = partTokens.size() >= 3 ? partTokens[partTokens.size() - 3].value : std::string{};
    if (const auto *spec = findPackageSpec(specs, schemaHint, tok.value)) {
      info.kind = SqlSymbolKind::Package;
      info.qualifiedName = spec->qualifiedName;
      info.detail = summarizePackageSpec(*spec);
      info.documentation = formatPackageSpecDoc(*spec);
      info.definitionRange = spec->nameRange;
      info.canJumpToDefinition = (spec->nameRange.end > spec->nameRange.begin && spec->nameRange.begin != tok.range.begin);
      return true;
    }
    if (catalog) {
      const auto pkgs = catalog->matchingObjects(names, CatalogObjectKind::Package, 8,
          [&](const std::string &, const std::string &, const std::string &n, const std::string &) {
            return sameName(n, tok.value);
          });
      if (!pkgs.empty()) {
        info.kind = SqlSymbolKind::Package;
        info.detail = pkgs.front().detail.empty() ? "package" : pkgs.front().detail;
        info.documentation = pkgs.front().comment;
        enrichCatalogObjectHover(dialect, catalog, names, info);
        return true;
      }
    }
    const bool mysqlDbOnly = syntaxDialectTraits(dialect).isMySql && !names.separateMySqlSchema;
    info.kind = mysqlDbOnly ? SqlSymbolKind::Database : SqlSymbolKind::Schema;
    info.detail = mysqlDbOnly ? "database" : "schema";
    enrichCatalogNamespaceHover(dialect, catalog, names, info);
    return true;
  }
  return false;
}

SqlSymbolKind ddlObjectToSymbolKind(ObjectKind ok, const char *&labelOut) {
  switch (ok) {
  case ObjectKind::Table: labelOut = "table"; return SqlSymbolKind::Table;
  case ObjectKind::View: labelOut = "view"; return SqlSymbolKind::View;
  case ObjectKind::MaterializedView: labelOut = "materialized view"; return SqlSymbolKind::View;
  case ObjectKind::Function: labelOut = "function"; return SqlSymbolKind::Function;
  case ObjectKind::Procedure: labelOut = "procedure"; return SqlSymbolKind::Procedure;
  case ObjectKind::Schema: labelOut = "schema"; return SqlSymbolKind::Schema;
  case ObjectKind::Database: labelOut = "database"; return SqlSymbolKind::Database;
  case ObjectKind::Sequence: labelOut = "sequence"; return SqlSymbolKind::Sequence;
  case ObjectKind::Index: labelOut = "index"; return SqlSymbolKind::Index;
  case ObjectKind::Type: labelOut = "type"; return SqlSymbolKind::Type;
  default: labelOut = ""; return SqlSymbolKind::None;
  }
}

SourceRange findDdlObjectNameRange(const std::vector<Token> &tokens,
                                   SourceRange stmtOrigin,
                                   const std::vector<std::string> &name,
                                   ObjectKind kind) {
  if (name.empty()) return {};
  SourceRange lastMatch{};
  bool armed = false;
  for (const auto &t : tokens) {
    if (t.kind == TokenKind::Comment) continue;
    if (t.range.begin < stmtOrigin.begin) continue;
    if (stmtOrigin.end > stmtOrigin.begin && t.range.begin >= stmtOrigin.end) break;
    if (t.kind == TokenKind::Word) {
      const auto up = foldUpper(t.value);
      if (up == "TABLE" || up == "TABLES" || up == "VIEW" || up == "FUNCTION" ||
          up == "PROCEDURE" || up == "TRIGGER" || up == "SCHEMA" || up == "DATABASE" ||
          up == "SEQUENCE" || up == "INDEX" || up == "EVENT" || up == "TYPE" ||
          up == "PACKAGE") {
        armed = true;
        continue;
      }
      if (armed && (up == "AS" || up == "IS" || up == "ON" || up == "LIKE" || up == "COMMENT" ||
                    up == "BEFORE" || up == "AFTER" || up == "INSTEAD"))
        break;
    }
    if (t.kind == TokenKind::Symbol && (t.value == "(" || t.value == ";")) {
      if (armed && kind != ObjectKind::Schema && kind != ObjectKind::Database) break;
    }
    if (armed && isIdentToken(t) && sameName(t.value, name.back()))
      lastMatch = t.range;
  }
  return lastMatch;
}





bool sameName(Dialect, std::string_view a, std::string_view b) {
  return symbol_detail::sameName(a, b);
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

const Token *findParameterTokenAt(const std::vector<Token> &tokens, std::size_t offset) {
  const Token *fallback = nullptr;
  for (const auto &t : tokens) {
    if (t.kind != TokenKind::Parameter) continue;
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
  return formatSqlTypeName(st, fallback);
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
                                  Dialect) {
  return symbol_detail::findFirstIdentInRange(tokens, range, name);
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
  if (!tok) {
    if (const auto *paramTok = findParameterTokenAt(compilation.tokens, offset)) {
      const auto &model = compilation.model;
      for (std::size_t qi = 0; qi < model.queries.size(); ++qi) {
        const auto expectedList = inferBidirectionalExpectedTypes(model, qi);
        for (const auto &exp : expectedList) {
          if (exp.exprId != 0 && exp.exprId < model.queries[qi].expressions.size()) {
            const auto &pe = model.queries[qi].expressions[exp.exprId];
            if (isModelParameterExpr(pe) && rangeContains(pe.origin, paramTok->range)) {
              SymbolInfo info;
              info.kind = SqlSymbolKind::Parameter;
              info.name = paramTok->value;
              info.qualifiedName = paramTok->value;
              info.symbolRange = paramTok->range;
              info.typeName = formatSqlType(exp.expectedType, ValueType::Unknown);
              info.detail = info.typeName.empty() ? "parameter" : ("expected " + info.typeName);
              info.documentation = exp.reason;
              return info;
            }
          }
        }
      }
    }
    return {};
  }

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
    // 2a. Function call name at start of call expression (or built-in syntax call like COALESCE/CAST/NULLIF)
    bool onCallName = false;
    std::vector<std::string> callParts;
    if (isModelCallExpr(*bestExpr) && !bestExpr->name.empty()) {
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
    } else if (!isModelNameExpr(*bestExpr)) {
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
      if (callParts.size() >= 2 &&
          isNamespaceBeforeObject(dialect, names, compilation.tokens, callParts, bestExpr->origin, *tok, catalog, {}, info)) {
        return info;
      }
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
          info.kind = r.procedure ? SqlSymbolKind::Procedure : SqlSymbolKind::Function;
          info.documentation = r.comment;
          info.detail = formatRoutineSignature(r);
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
    if (isModelNameExpr(*bestExpr) && !bestExpr->name.empty()) {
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
      const auto classifyRelationKind = [&](const ModelTable &t) -> std::string {
        if (t.query > 0) {
          if (!t.name.empty() && findVisibleCte(compilation, tok->range.begin, t.name.back()))
            return "cte";
          return "subquery";
        }
        if (t.definition) {
          if (t.definition->kind == ObjectKind::MaterializedView) return "materialized_view";
          if (t.definition->kind == ObjectKind::View) return "view";
          if (catalog && !t.definition->name.empty()) {
            const auto views = catalog->matchingObjects(
                names, CatalogObjectKind::View, 16,
                [&](const std::string &, const std::string &s, const std::string &n, const std::string &) {
                  return sameName(dialect, n, t.definition->name) &&
                         (t.definition->schema.empty() || s.empty() || sameName(dialect, s, t.definition->schema));
                });
            if (!views.empty()) {
              for (const auto &v : views) {
                if (v.detail.find("materialized") != std::string::npos ||
                    v.detail.find("MATERIALIZED") != std::string::npos)
                  return "materialized_view";
              }
              return "view";
            }
          }
          if (t.definition->kind == ObjectKind::Table) return "table";
        }
        return {};
      };
      const auto traceInternalColumnOrigin = [&](const ModelTable &startTbl, std::size_t startCol) {
        const ModelTable *curTbl = &startTbl;
        std::size_t curCol = startCol;
        std::set<std::pair<QueryId, std::size_t>> visited;
        for (int depth = 0; depth < 6; ++depth) {
          if (curTbl->query == 0) {
            if (curTbl->definition && curCol < curTbl->definition->columns.size()) {
              const auto &srcCol = curTbl->definition->columns[curCol];
              info.ownerDatabase = curTbl->definition->database;
              info.ownerSchema = curTbl->definition->schema;
              info.ownerRelation = curTbl->definition->name;
              info.ownerKind = classifyRelationKind(*curTbl);
              if (info.documentation.empty() && !srcCol.comment.empty())
                info.documentation = srcCol.comment;
              if (info.typeName.empty()) {
                info.typeName = srcCol.sqlType
                    ? formatSqlType(*srcCol.sqlType, srcCol.type)
                    : valueCategoryLabel(srcCol.type);
              }
              if (!info.nullabilityKnown && srcCol.nonNullKnown) {
                info.nullabilityKnown = true;
                info.isNotNull = true;
              }
              if (!info.isPrimaryKey && curTbl->definition->primaryKeyKnown &&
                  std::any_of(curTbl->definition->primaryKey.begin(), curTbl->definition->primaryKey.end(),
                              [&](const std::string &pk) { return sameName(dialect, pk, srcCol.name); })) {
                info.isPrimaryKey = true;
              }
            }
            break;
          }
          if (curTbl->query > model.size()) break;
          if (!visited.insert({curTbl->query, curCol}).second) break;
          const auto &sub = model.at(curTbl->query - 1);
          if (curCol >= sub.projections.size()) break;
          const auto &proj = sub.projections[curCol];
          if (!proj.expression || proj.expression >= sub.expressions.size()) break;
          const auto &pe = sub.expressions[proj.expression];
          if (!isModelNameExpr(pe) || !pe.binding) {
            if (info.ownerKind.empty()) info.ownerKind = classifyRelationKind(*curTbl);
            break;
          }
          if (pe.binding->scope < 1 || pe.binding->scope > model.size()) break;
          const auto &nextScope = model.at(pe.binding->scope - 1);
          if (pe.binding->table >= nextScope.tables.size()) break;
          curTbl = &nextScope.tables[pe.binding->table];
          curCol = pe.binding->column;
        }
      };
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
            info.nullabilityKnown = colDef.nonNullKnown;
            info.isNotNull = colDef.nonNullKnown;
            std::string det = ownerLabel.empty() ? "column" : ("from " + ownerLabel);
            if (!info.typeName.empty()) det += " · " + info.typeName;
            if (colDef.nonNullKnown) det += " · NOT NULL";
            else if (bestExpr->binding && bestExpr->binding->scope >= 1 &&
                     bestExpr->binding->scope <= model.size()) {
              const auto flowNull = analyzeFlowNullability(model, bestExpr->binding->scope - 1);
              if (flowNull.isProvenNonNull(bestExpr->binding->table, bestExpr->binding->column)) {
                info.flowNonNull = true;
                det += " · NOT NULL [WHERE/JOIN]";
              }
            }
            if (tbl.definition->primaryKeyKnown &&
                std::any_of(tbl.definition->primaryKey.begin(), tbl.definition->primaryKey.end(),
                            [&](const std::string &pk) { return sameName(dialect, pk, colDef.name); })) {
              info.isPrimaryKey = true;
              det += " · PK";
            }
            info.detail = det;
            traceInternalColumnOrigin(tbl, bestExpr->binding->column);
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
        if (tbl.name.size() >= 2 &&
            isNamespaceBeforeObject(dialect, names, compilation.tokens, tbl.name, tbl.sourceNameOrigin, *tok, catalog, {}, info)) {
          return info;
        }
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
    // Check DML target table (INSERT/REPLACE/UPDATE/DELETE) and CALL/USE/DDL targets.
    if (stmt.target && stmt.target->definition && stmt.parseOrigins &&
        stmt.parseOrigins->columns.size() == stmt.columns.size()) {
      for (std::size_t ci = 0; ci < stmt.parseOrigins->columns.size(); ++ci) {
        if (!rangeContains(stmt.parseOrigins->columns[ci], tok->range)) continue;
        const auto &targetDef = *stmt.target->definition;
        for (const auto &colDef : targetDef.columns) {
          if (!sameName(dialect, colDef.name, stmt.columns[ci])) continue;
          SymbolInfo info;
          info.kind = SqlSymbolKind::Column;
          info.name = colDef.name;
          const std::string ownerLabel = !stmt.target->name.empty() ? joinParts(stmt.target->name) : targetDef.name;
          info.qualifiedName = ownerLabel.empty() ? colDef.name : (ownerLabel + "." + colDef.name);
          info.symbolRange = tok->range;
          info.typeName = colDef.sqlType ? formatSqlType(*colDef.sqlType, colDef.type) : valueCategoryLabel(colDef.type);
          info.documentation = colDef.comment;
          info.ownerDatabase = targetDef.database;
          info.ownerSchema = targetDef.schema;
          info.ownerRelation = targetDef.name;
          info.ownerKind = targetDef.kind == ObjectKind::MaterializedView ? "materialized_view"
              : (targetDef.kind == ObjectKind::View ? "view" : "table");
          info.nullabilityKnown = colDef.nonNullKnown;
          info.isNotNull = colDef.nonNullKnown;
          info.isPrimaryKey = targetDef.primaryKeyKnown &&
              std::any_of(targetDef.primaryKey.begin(), targetDef.primaryKey.end(),
                          [&](const std::string &pk) { return sameName(dialect, pk, colDef.name); });
          std::string det = ownerLabel.empty() ? "column" : ("from " + ownerLabel);
          if (!info.typeName.empty()) det += " · " + info.typeName;
          if (info.isNotNull) det += " · NOT NULL";
          if (info.isPrimaryKey) det += " · PK";
          info.detail = det;
          return info;
        }
        break;
      }
    }
    if (stmt.target && rangeContains(stmt.target->sourceNameOrigin, tok->range) && !stmt.target->name.empty()) {
      SymbolInfo info;
      if (stmt.target->name.size() >= 2 &&
          isNamespaceBeforeObject(dialect, names, compilation.tokens, stmt.target->name, stmt.target->sourceNameOrigin, *tok, catalog, {}, info)) {
        return info;
      }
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
    if (stmt.kind == StatementKind::Call && !stmt.routine.empty() && rangeContains(stmt.origin, tok->range)) {
      SymbolInfo info;
      if (stmt.routine.size() >= 2 &&
          isNamespaceBeforeObject(dialect, names, compilation.tokens, stmt.routine, stmt.origin, *tok, catalog, {}, info)) {
        return info;
      }
      if (sameName(dialect, tok->value, stmt.routine.back())) {
        info.kind = SqlSymbolKind::Procedure;
        info.name = stmt.routine.back();
        info.qualifiedName = joinParts(stmt.routine);
        info.symbolRange = tok->range;
        info.detail = "procedure";
        if (catalog) {
          auto rs = catalog->findRoutines(names, stmt.routine, true);
          if (rs.empty()) rs = catalog->findRoutines(names, stmt.routine, false);
          if (!rs.empty()) {
            info.kind = rs.front().procedure ? SqlSymbolKind::Procedure : SqlSymbolKind::Function;
            info.detail = formatRoutineSignature(rs.front());
            info.documentation = rs.front().comment;
          }
        }
        return info;
      }
    }
    if (stmt.inspection && stmt.inspection->kind == InspectionKind::Databases &&
        !stmt.inspection->target.empty() && rangeContains(stmt.origin, tok->range) &&
        sameName(dialect, tok->value, stmt.inspection->target.back())) {
      SymbolInfo info;
      info.kind = SqlSymbolKind::Database;
      info.name = stmt.inspection->target.back();
      info.qualifiedName = joinParts(stmt.inspection->target);
      info.symbolRange = tok->range;
      info.detail = "database";
      enrichCatalogNamespaceHover(dialect, catalog, names, info);
      return info;
    }
    if (stmt.package && !stmt.package->name.empty() && rangeContains(stmt.origin, tok->range)) {
      SymbolInfo info;
      if (stmt.package->name.size() >= 2 &&
          isNamespaceBeforeObject(dialect, names, compilation.tokens, stmt.package->name, stmt.origin, *tok, catalog, {}, info)) {
        return info;
      }
      const auto pkgRange = findDdlObjectNameRange(compilation.tokens, stmt.origin, stmt.package->name, ObjectKind::Table);
      if (rangeContains(pkgRange, tok->range)) {
        info.kind = SqlSymbolKind::Package;
        info.name = stmt.package->name.back();
        info.qualifiedName = joinParts(stmt.package->name);
        info.symbolRange = tok->range;
        info.definitionRange = pkgRange;
        info.detail = "package";
        enrichCatalogObjectHover(dialect, catalog, names, info);
        return info;
      }
    }
    if (stmt.ddl && !stmt.ddl->name.empty()) {
      const char *ddlLabel = "";
      const auto ddlKind = ddlObjectToSymbolKind(stmt.ddl->object, ddlLabel);
      if (ddlKind != SqlSymbolKind::None) {
        if (stmt.ddl->name.size() >= 2 && rangeContains(stmt.origin, tok->range)) {
          SymbolInfo nsInfo;
          if (isNamespaceBeforeObject(dialect, names, compilation.tokens, stmt.ddl->name, stmt.origin, *tok, catalog, {}, nsInfo)) {
            return nsInfo;
          }
        }
        const auto ddlNameRange = findDdlObjectNameRange(compilation.tokens, stmt.origin, stmt.ddl->name, stmt.ddl->object);
        if (rangeContains(ddlNameRange, tok->range)) {
          SymbolInfo info;
          info.kind = ddlKind;
          info.name = stmt.ddl->name.back();
          info.qualifiedName = joinParts(stmt.ddl->name);
          info.temporary = ddlKind == SqlSymbolKind::Table && (stmt.ddl->temporary || stmt.ddl->globalTemporary);
          info.symbolRange = tok->range;
          info.definitionRange = ddlNameRange;
          info.detail = info.temporary ? "temporary table" : ddlLabel;
          if (ddlKind == SqlSymbolKind::Schema || ddlKind == SqlSymbolKind::Database)
            enrichCatalogNamespaceHover(dialect, catalog, names, info);
          else if (ddlKind != SqlSymbolKind::Table && ddlKind != SqlSymbolKind::View)
            enrichCatalogObjectHover(dialect, catalog, names, info);
          return info;
        }
      }
    }
  }

  // Fallback for DDL TRIGGER/EVENT statements whose model representation omits ObjectKind::Trigger/Event.
  if (!compilation.tokens.empty()) {
    std::size_t k = 0;
    while (k < compilation.tokens.size() && compilation.tokens[k].kind == TokenKind::Comment) ++k;
    if (k < compilation.tokens.size() && compilation.tokens[k].kind == TokenKind::Word) {
      const auto head = foldUpper(compilation.tokens[k].value);
      if (head == "DROP" || head == "ALTER" || head == "CREATE") {
        std::size_t m = k + 1;
        while (m < compilation.tokens.size() &&
               (compilation.tokens[m].kind == TokenKind::Comment ||
                (compilation.tokens[m].kind == TokenKind::Word &&
                 (foldUpper(compilation.tokens[m].value) == "OR" ||
                  foldUpper(compilation.tokens[m].value) == "REPLACE" ||
                  foldUpper(compilation.tokens[m].value) == "EDITIONABLE" ||
                  foldUpper(compilation.tokens[m].value) == "NONEDITIONABLE"))))
          ++m;
        if (m < compilation.tokens.size() && compilation.tokens[m].kind == TokenKind::Word) {
          const auto kw = foldUpper(compilation.tokens[m].value);
          if (kw == "TRIGGER" || kw == "EVENT") {
            std::size_t n = m + 1;
            while (n < compilation.tokens.size() &&
                   (compilation.tokens[n].kind == TokenKind::Comment ||
                    (compilation.tokens[n].kind == TokenKind::Word &&
                     (foldUpper(compilation.tokens[n].value) == "IF" ||
                      foldUpper(compilation.tokens[n].value) == "EXISTS" ||
                      foldUpper(compilation.tokens[n].value) == "NOT"))))
              ++n;
            if (n < compilation.tokens.size() && isIdentToken(compilation.tokens[n]) &&
                rangeContains(compilation.tokens[n].range, tok->range)) {
              SymbolInfo info;
              info.kind = kw == "TRIGGER" ? SqlSymbolKind::Trigger : SqlSymbolKind::Event;
              info.name = compilation.tokens[n].value;
              info.qualifiedName = info.name;
              info.symbolRange = tok->range;
              info.definitionRange = compilation.tokens[n].range;
              info.detail = kw == "TRIGGER" ? "trigger" : "event";
              enrichCatalogObjectHover(dialect, catalog, names, info);
              return info;
            }
          }
        }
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
  // Fallback: bidirectional expected-type hint for SQL parameters ($1, ?, :param).
  if (bestExpr && isModelParameterExpr(*bestExpr)) {
    std::size_t qIdx = 0;
    const ModelStatement *paramStmt = bestExprStmt ? bestExprStmt : enclosing;
    if (paramStmt) {
      for (std::size_t qi = 0; qi < model.queries.size(); ++qi) {
        if (&model.queries[qi] == paramStmt) {
          qIdx = qi;
          break;
        }
      }
    }
    const auto expectedList = inferBidirectionalExpectedTypes(model, qIdx);
    for (const auto &exp : expectedList) {
      if (exp.exprId != 0 && qIdx < model.size() &&
          exp.exprId < model.at(qIdx).expressions.size()) {
        const auto &pe = model.at(qIdx).expressions[exp.exprId];
        if (rangeContains(pe.origin, tok->range)) {
          SymbolInfo info;
          info.kind = SqlSymbolKind::Parameter;
          info.name = tok->value;
          info.qualifiedName = tok->value;
          info.symbolRange = tok->range;
          info.typeName = formatSqlType(exp.expectedType, ValueType::Unknown);
          info.detail = info.typeName.empty() ? "parameter" : ("expected " + info.typeName);
          info.documentation = exp.reason;
          return info;
        }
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
  std::vector<LocalPackageSpecDef> scriptPackageSpecs;
  std::vector<LocalScriptObjectDef> scriptObjects;
  const auto enrichScriptObjects = [&](SymbolInfo &info) {
    if (info.kind == SqlSymbolKind::None) return;
    if (info.kind == SqlSymbolKind::Package) {
      const auto dot = info.qualifiedName.rfind('.');
      const std::string sc = dot == std::string::npos ? std::string{} : info.qualifiedName.substr(0, dot);
      if (const auto *spec = findPackageSpec(scriptPackageSpecs, sc, info.name)) {
        info.detail = summarizePackageSpec(*spec);
        info.documentation = formatPackageSpecDoc(*spec);
        info.definitionRange = spec->nameRange;
        info.canJumpToDefinition = (spec->nameRange.end > spec->nameRange.begin && spec->nameRange.begin != info.symbolRange.begin);
      }
      return;
    }
    if (info.definitionRange.end <= info.definitionRange.begin || info.definitionRange.begin == info.symbolRange.begin) {
      if (const auto *obj = findScriptObject(scriptObjects, info.kind, info.name)) {
        if (obj->nameRange.end > obj->nameRange.begin && obj->nameRange.begin != info.symbolRange.begin) {
          info.definitionRange = obj->nameRange;
          info.canJumpToDefinition = true;
        }
        if (info.detail.empty() || info.detail == "function" || info.detail == "procedure" || info.detail == "trigger")
          if (!obj->detail.empty()) info.detail = obj->detail;
      }
    }
  };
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
      Compilation rLex(dialect, routineText, options, "<routine lex>");
      lex(rLex, true);
      expandDollarQuotedRoutineTokens(dialect, routineText, options, rLex.tokens);
      const auto rc = compileRoutine(dialect, routineText, options, &scriptCtx, names);
      const std::size_t scriptEnd = extractRoutineScriptEnd(rc);
      const std::size_t routineEnd = scriptEnd > 0 ? std::min(normalized.size(), begin + scriptEnd) : normalized.size();
      extractRoutineObjectDef(rc, rLex.tokens, routineText, begin, scriptObjects);
      if (offset >= begin && offset <= routineEnd) {
        const std::size_t localOffset = offset - begin;
        ScriptContext localCtx(dialect, &scriptCtx, names);
        std::vector<LocalTableDef> routineTables;
        SymbolInfo sqlHit;
        bool insideSql = false;
        for (const auto &node : extractRoutineEmbeddedSqlNodes(rc)) {
          if (node.expression.end > routineText.size()) continue;
          const std::size_t nodeBase = begin + node.expression.begin;
          std::string nodeSql = routineText.substr(node.expression.begin,
                                                   node.expression.end - node.expression.begin);
          if (node.intoRange && node.intoRange->begin >= node.expression.begin &&
              node.intoRange->end <= node.expression.end) {
            for (std::size_t pos = node.intoRange->begin; pos < node.intoRange->end; ++pos) {
              const std::size_t idx = pos - node.expression.begin;
              if (idx < nodeSql.size() && nodeSql[idx] != '\n' && nodeSql[idx] != '\r')
                nodeSql[idx] = ' ';
            }
          }
          const std::string verb = leadingSqlVerb(nodeSql);
          const bool isActive = (node.expression.begin <= localOffset && localOffset <= node.expression.end);
          const bool isDdl = (verb == "CREATE" || verb == "DROP" || verb == "ALTER");
          if (!isActive && !isDdl) continue;
          auto nodeComp = compile(dialect, nodeSql, options, &localCtx, names);
          if (!nodeComp) continue;
          if (isActive) {
            insideSql = true;
            sqlHit = inspectSqlSymbol(dialect, nodeSql, *nodeComp, &localCtx, names, localOffset - node.expression.begin);
            sqlHit.symbolRange = shiftRange(sqlHit.symbolRange, nodeBase);
            sqlHit.definitionRange = shiftRange(sqlHit.definitionRange, nodeBase);
          }
          if (isDdl && nodeComp->syntaxValid) {
            extractLocalTableDefs(*nodeComp, nodeBase, routineTables);
            observeDdlIntoContext(localCtx, *nodeComp);
          }
        }
        // Inside embedded SQL, prefer concrete relation/namespace/bound-column hits;
        // otherwise let routine symbol inspection resolve variables, constants, parameters, and package calls.
        if (insideSql &&
            (sqlHit.kind == SqlSymbolKind::Table || sqlHit.kind == SqlSymbolKind::View ||
             sqlHit.kind == SqlSymbolKind::Cte || sqlHit.kind == SqlSymbolKind::Alias ||
             sqlHit.kind == SqlSymbolKind::Schema || sqlHit.kind == SqlSymbolKind::Database ||
             sqlHit.kind == SqlSymbolKind::Package ||
             (sqlHit.kind == SqlSymbolKind::Column && sqlHit.detail.rfind("from ", 0) == 0))) {
          enrichSymbolFromTables(dialect, sqlHit, offset, routineTables, scriptTables);
          enrichScriptObjects(sqlHit);
          return sqlHit;
        }
        SymbolInfo routineHit;
        if (inspectRoutineSymbol(dialect, rc, rLex.tokens, routineText, begin, localOffset,
                                 &scriptCtx, names, scriptPackageSpecs, scriptObjects, routineHit)) {
          enrichScriptObjects(routineHit);
          return routineHit;
        }
        if (insideSql && sqlHit.kind != SqlSymbolKind::None) {
          enrichSymbolFromTables(dialect, sqlHit, offset, routineTables, scriptTables);
          enrichScriptObjects(sqlHit);
          return sqlHit;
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
      if (isDdl && stmtComp->syntaxValid) {
        extractLocalTableDefs(*stmtComp, begin, scriptTables);
        extractPackageSpecDef(*stmtComp, begin, scriptPackageSpecs);
        extractScriptObjectDefs(*stmtComp, begin, scriptObjects);
      }
      SymbolInfo pkgHit;
      if (inspectPackageSpecSymbol(dialect, *stmtComp, begin, offset - begin,
                                   &scriptCtx, names, scriptPackageSpecs, pkgHit)) {
        return pkgHit;
      }
      auto info = inspectSqlSymbol(dialect, stmtSql, *stmtComp, &scriptCtx, names, offset - begin);
      info.symbolRange = shiftRange(info.symbolRange, begin);
      info.definitionRange = shiftRange(info.definitionRange, begin);
      enrichSymbolFromTables(dialect, info, offset, scriptTables, {});
      enrichScriptObjects(info);
      return info;
    }
    if (isDdl && begin < offset) {
      auto stmtComp = compile(dialect, stmtSql, options, &scriptCtx, names);
      if (stmtComp && stmtComp->syntaxValid) {
        extractLocalTableDefs(*stmtComp, begin, scriptTables);
        extractPackageSpecDef(*stmtComp, begin, scriptPackageSpecs);
        extractScriptObjectDefs(*stmtComp, begin, scriptObjects);
        observeDdlIntoContext(scriptCtx, *stmtComp);
        for (auto rootId : stmtComp->model.roots) {
          if (rootId < 1 || rootId > stmtComp->model.size()) continue;
          const auto &s = stmtComp->model.at(rootId - 1);
          if (s.package) (void)scriptCtx.observe(stmtComp->model, rootId);
        }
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
              if (isModelNameExpr(e) && e.name.size() >= 2 &&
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
        if (isModelNameExpr(e) && e.name.size() >= 2 && sameName(dialect, e.name.front(), info.name)) {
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
        if (isModelNameExpr(e) && !e.name.empty() && sameName(dialect, e.name.back(), info.name)) {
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
