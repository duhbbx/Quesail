#include "quesail/sql/cst/zero_copy_ast.hpp"
#include "quesail/sql/compiler/scope_resolver.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/dialect_registry.hpp"
#include "quesail/sql/compiler/signature_help.hpp"
#include "quesail/sql/cst/parser_events.hpp"
#include "quesail/sql/cst/typed_nodes.hpp"
#include "conversion_internal.hpp"
#include "index_hints.hpp"
#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <utility>

namespace quesail::sql::compiler {
namespace {

constexpr std::string_view kSentinel = "__qs_cursor__";

std::string upperCopy(std::string_view text) {
  std::string out(text);
  for (char &ch : out)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  return out;
}

std::string foldKey(std::string_view text) {
  return upperCopy(text);
}

std::string trimCopy(std::string_view text) {
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front())))
    text.remove_prefix(1);
  while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back())))
    text.remove_suffix(1);
  return std::string(text);
}

std::string unquoteIdentifier(std::string_view text) {
  const std::string trimmed = trimCopy(text);
  if (trimmed.size() >= 2) {
    const char a = trimmed.front();
    const char b = trimmed.back();
    if ((a == '"' && b == '"') || (a == '`' && b == '`') || (a == '[' && b == ']'))
      return trimmed.substr(1, trimmed.size() - 2);
  }
  return trimmed;
}

bool isWordChar(unsigned char c) {
  return std::isalnum(c) != 0 || c == '_' || c == '$';
}

bool looksLikeRoutineHeader(std::string_view sql) {
  std::string head = upperCopy(sql.substr(0, std::min<std::size_t>(sql.size(), 512)));
  return head.find("PROCEDURE") != std::string::npos ||
         head.find("FUNCTION") != std::string::npos ||
         head.find("TRIGGER") != std::string::npos ||
         head.find("DECLARE") != std::string::npos ||
         head.find("BEGIN") != std::string::npos;
}

std::string formatSqlTypeName(const std::shared_ptr<const SqlType> &sqlType, ValueType fallback) {
  if (sqlType && !sqlType->opaqueName.empty()) {
    std::string joined;
    for (std::size_t i = 0; i < sqlType->opaqueName.size(); ++i) {
      if (i) joined += '.';
      joined += sqlType->opaqueName[i];
    }
    return joined;
  }
  if (sqlType) {
    switch (sqlType->family) {
    case TypeFamily::Integer: return "INTEGER";
    case TypeFamily::Numeric:
    case TypeFamily::Decimal: return "DECIMAL";
    case TypeFamily::Floating: return "DOUBLE";
    case TypeFamily::Boolean: return "BOOLEAN";
    case TypeFamily::Character:
    case TypeFamily::VarCharacter:
    case TypeFamily::String: return "VARCHAR";
    case TypeFamily::Bytes:
    case TypeFamily::Binary:
    case TypeFamily::VarBinary: return "VARBINARY";
    case TypeFamily::Date: return "DATE";
    case TypeFamily::Time: return "TIME";
    case TypeFamily::Timestamp: return "TIMESTAMP";
    case TypeFamily::Interval: return "INTERVAL";
    case TypeFamily::Unknown:
    case TypeFamily::Null:
      break;
    }
  }
  switch (fallback) {
  case ValueType::Boolean: return "BOOLEAN";
  case ValueType::Integer: return "INTEGER";
  case ValueType::Decimal: return "DECIMAL";
  case ValueType::String: return "VARCHAR";
  case ValueType::Binary: return "VARBINARY";
  case ValueType::Null: return "NULL";
  case ValueType::Unknown:
    break;
  }
  return {};
}

TypeFamily inferTypeFamilyFromName(std::string_view typeName) {
  const std::string up = upperCopy(typeName);
  if (up.find("TIMESTAMP") != std::string::npos || up.find("DATETIME") != std::string::npos)
    return TypeFamily::Timestamp;
  if (up == "DATE")
    return TypeFamily::Date;
  if (up.find("TIME") != std::string::npos)
    return TypeFamily::Time;
  if (up.find("BOOL") != std::string::npos)
    return TypeFamily::Boolean;
  if (up.find("INT") != std::string::npos)
    return TypeFamily::Integer;
  if (up.find("DEC") != std::string::npos || up.find("NUM") != std::string::npos)
    return TypeFamily::Decimal;
  if (up.find("FLOAT") != std::string::npos || up.find("DOUBLE") != std::string::npos ||
      up.find("REAL") != std::string::npos)
    return TypeFamily::Floating;
  if (up.find("CHAR") != std::string::npos || up.find("TEXT") != std::string::npos ||
      up.find("CLOB") != std::string::npos || up.find("STRING") != std::string::npos)
    return TypeFamily::String;
  if (up.find("BLOB") != std::string::npos || up.find("BIN") != std::string::npos ||
      up.find("BYTEA") != std::string::npos)
    return TypeFamily::Binary;
  return TypeFamily::Unknown;
}

std::string resolveTypeNameSpec(const BasicTypeSpec<std::vector<std::string>> &spec) {
  std::string out;
  for (std::size_t i = 0; i < spec.name.size(); ++i) {
    if (i) out += '.';
    out += spec.name[i];
  }
  return out;
}

void appendRoutineSymbols(Dialect dialect,
                          const std::string &sql,
                          std::size_t cursor,
                          const CatalogSnapshot *catalog,
                          const NameResolutionContext &names,
                          LanguageOptions options,
                          std::vector<ScopeEntry> &out,
                          bool &insideRoutine) {
  if (!looksLikeRoutineHeader(sql))
    return;
  const std::string prefix = sql.substr(0, std::min(cursor, sql.size()));
  RoutineCompletionSite site;
  site.offset = std::min(cursor, sql.size());
  RoutineCompilation rc = parseRoutineForCompletion(dialect, sql, options, &site, false, catalog, &names);
  if (rc.ast.symbols.empty())
    rc = parseRoutineForCompletion(dialect, prefix + " END;", options, &site, false, catalog, &names);
  if (rc.ast.symbols.empty())
    rc = compileRoutinePrefix(dialect, prefix, options, catalog, names, false);
  if (rc.ast.scopes.empty() && rc.ast.symbols.empty())
    return;

  insideRoutine = true;
  ProceduralScopeId activeScope = 0;
  for (const auto &s : rc.ast.scopes)
    if (s.id && s.origin.begin <= cursor && (s.origin.end <= s.origin.begin || s.origin.end >= cursor) &&
        (!activeScope || s.origin.begin >= rc.ast.scopes[activeScope].origin.begin)) activeScope = s.id;
  std::set<ProceduralScopeId> ancestorScopes;
  for (auto sid = activeScope; sid; sid = rc.ast.scopes[sid].parent) ancestorScopes.insert(sid);
  std::set<std::string> seen;
  for (const auto &sym : rc.ast.symbols) {
    if (sym.name.empty() || sym.name == kSentinel) continue;
    if (activeScope ? !ancestorScopes.count(sym.scope) : sym.kind == SymbolKind::ExceptionStatus) continue;
    if (sym.origin.begin > cursor && sym.kind != SymbolKind::Parameter &&
        sym.kind != SymbolKind::OutputParameter && sym.kind != SymbolKind::Implicit)
      continue;
    ScopeEntry entry;
    entry.name = sym.name;
    entry.declaration = sym.origin;
    entry.sqlTypeName = resolveTypeNameSpec(sym.type);
    entry.valueType = typeCategory(sym.type.name, dialect);
    entry.typeFamily = inferTypeFamilyFromName(entry.sqlTypeName);
    if (sym.kind == SymbolKind::Parameter || sym.kind == SymbolKind::OutputParameter ||
        sym.kind == SymbolKind::CursorParameter) {
      entry.kind = ScopeSymbolKind::Parameter;
    } else if (sym.kind == SymbolKind::Implicit) {
      entry.kind = (sym.name == ":NEW" || sym.name == ":OLD" ||
                    upperCopy(sym.name) == "NEW" || upperCopy(sym.name) == "OLD")
                       ? ScopeSymbolKind::TriggerRecord
                       : ScopeSymbolKind::LocalVariable;
    } else if (sym.typeCursor) {
      entry.kind = ScopeSymbolKind::Cursor;
    } else {
      entry.kind = ScopeSymbolKind::LocalVariable;
    }
    if (seen.insert(foldKey(entry.name) + "#" + std::to_string(static_cast<int>(entry.kind))).second)
      out.push_back(std::move(entry));
  }
  for (const auto &cur : rc.ast.cursors) {
    if (cur.name.empty() || cur.origin.begin > cursor)
      continue;
    if (seen.insert(foldKey(cur.name) + "#CUR").second) {
      ScopeEntry entry;
      entry.name = cur.name;
      entry.kind = ScopeSymbolKind::Cursor;
      entry.declaration = cur.origin;
      entry.sqlTypeName = "CURSOR";
      out.push_back(std::move(entry));
    }
  }
}

void collectFromQueryModel(const ModelProgram &program,
                           const ModelStatement &stmt,
                           const CatalogSnapshot *catalog,
                           const NameResolutionContext &names,
                           std::size_t depth,
                           std::vector<ScopeEntry> &out,
                           std::set<std::string> &seen,
                           std::vector<std::pair<std::string, std::shared_ptr<const TableDefinition>>> &depth0Rels,
                           std::vector<CstTableScopeEntry> &outRels,
                           std::vector<std::string> &outCtes,
                           std::size_t cursorPos) {
  auto pushUnique = [&](ScopeEntry e) {
    const std::string key = foldKey(e.qualifier) + "." + foldKey(e.name) + "#" +
                            std::to_string(static_cast<int>(e.kind)) + "#" + std::to_string(e.depth);
    if (seen.insert(key).second)
      out.push_back(std::move(e));
  };

  for (const auto &cte : stmt.ctes) {
    if (cte.name.empty() || cte.name == kSentinel) continue;
    if (cte.query && cte.query <= program.queries.size() &&
        program.queries[cte.query - 1].origin.end < cursorPos) {
      if (std::find(outCtes.begin(), outCtes.end(), cte.name) == outCtes.end())
        outCtes.push_back(cte.name);
    }
    ScopeEntry e;
    e.name = cte.name;
    e.kind = ScopeSymbolKind::Cte;
    e.depth = depth;
    pushUnique(std::move(e));
    if (cte.definition) {
      for (const auto &col : cte.definition->columns) {
        if (col.name.empty() || col.name == kSentinel) continue;
        ScopeEntry ce;
        ce.name = col.name;
        ce.qualifier = cte.name;
        ce.kind = ScopeSymbolKind::Column;
        ce.valueType = col.type;
        ce.typeFamily = col.sqlType ? col.sqlType->family : inferTypeFamilyFromName(formatSqlTypeName(col.sqlType, col.type));
        ce.sqlTypeName = formatSqlTypeName(col.sqlType, col.type);
        ce.depth = depth + 1;
        pushUnique(std::move(ce));
      }
    }
  }

  for (const auto &proj : stmt.projections) {
    std::string colName = proj.alias;
    ValueType vt = ValueType::Unknown;
    TypeFamily tf = TypeFamily::Unknown;
    std::string typeName;
    if (proj.expression > 0 && proj.expression <= stmt.expressions.size()) {
      const auto &ex = stmt.expressions[proj.expression - 1];
      if (colName.empty() && ex.kind == ExprKind::Name && !ex.name.empty())
        colName = ex.name.back();
      if (ex.sqlType != 0) {
        const auto &st = program.types.get(ex.sqlType);
        tf = st.family;
        vt = valueCategory(st);
        if (!st.opaqueName.empty()) {
          for (std::size_t i = 0; i < st.opaqueName.size(); ++i) {
            if (i) typeName += '.';
            typeName += st.opaqueName[i];
          }
        }
      }
    }
    if (colName.empty() || colName == kSentinel) continue;
    ScopeEntry e;
    e.name = colName;
    e.kind = ScopeSymbolKind::ProjectionAlias;
    e.valueType = vt;
    e.typeFamily = tf;
    e.sqlTypeName = typeName;
    e.depth = depth;
    if (proj.expression > 0 && proj.expression <= stmt.expressions.size())
      e.declaration = stmt.expressions[proj.expression - 1].origin;
    pushUnique(std::move(e));
  }

  for (const auto &tbl : stmt.tables) {
    std::string alias = !tbl.alias.empty() ? tbl.alias : (!tbl.name.empty() ? tbl.name.back() : std::string{});
    if (alias == kSentinel) continue;
    std::shared_ptr<const TableDefinition> def = tbl.definition;
    if (!def && catalog && !tbl.name.empty()) {
      if (auto found = catalog->findTable(names, tbl.name))
        def = std::make_shared<const TableDefinition>(std::move(*found));
    }
    if (alias.empty() && tbl.query && def) {
      CstTableScopeEntry relEntry;
      relEntry.tableName = tbl.name;
      relEntry.definition = def;
      relEntry.depth = depth;
      outRels.push_back(std::move(relEntry));
    } else if (!alias.empty()) {
      ScopeEntry te;
      te.name = alias;
      te.kind = ScopeSymbolKind::TableAlias;
      te.depth = depth;
      te.declaration = tbl.sourceNameOrigin;
      pushUnique(std::move(te));
      CstTableScopeEntry relEntry;
      relEntry.alias = alias;
      relEntry.tableName = tbl.name;
      relEntry.definition = def;
      if (tbl.oracleDatabaseLink) {
        relEntry.oracleDatabaseLink = tbl.oracleDatabaseLink->name;
        relEntry.oracleDatabaseLinkRange = tbl.oracleDatabaseLink->origin;
      }
      relEntry.depth = depth;
      outRels.push_back(std::move(relEntry));
      if (depth == 0 && def)
        depth0Rels.emplace_back(alias, def);
    }
    if (def) {
      for (const auto &col : def->columns) {
        if (col.name.empty() || col.name == kSentinel) continue;
        ScopeEntry ce;
        ce.name = col.name;
        ce.qualifier = alias;
        ce.kind = ScopeSymbolKind::Column;
        ce.valueType = col.type;
        ce.typeFamily = col.sqlType ? col.sqlType->family : inferTypeFamilyFromName(formatSqlTypeName(col.sqlType, col.type));
        ce.sqlTypeName = formatSqlTypeName(col.sqlType, col.type);
        ce.depth = depth;
        pushUnique(std::move(ce));
      }
    }
  }
}

void collectFromRecoveredSelect(Dialect dialect,
                                const Compilation &comp,
                                const SelectStatement &sel,
                                const CatalogSnapshot *catalog,
                                const NameResolutionContext &names,
                                std::vector<ScopeEntry> &out,
                                std::set<std::string> &seen,
                                std::vector<std::pair<std::string, std::shared_ptr<const TableDefinition>>> &depth0Rels,
                                std::vector<CstTableScopeEntry> &outRels,
                                std::vector<std::string> &outCtes,
                                std::size_t cursorPos) {
  auto pushUnique = [&](ScopeEntry e) {
    const std::string key = foldKey(e.qualifier) + "." + foldKey(e.name) + "#" +
                            std::to_string(static_cast<int>(e.kind)) + "#" + std::to_string(e.depth);
    if (seen.insert(key).second)
      out.push_back(std::move(e));
  };
  const auto canonical = [&](const NamePart &part) {
    return canonicalIdentifier(dialect, comp.ast.identifier(part.identifier), part.quoted);
  };
  for (const auto &cte : sel.ctes) {
    const std::string cteName = canonical(cte.name);
    if (cteName.empty() || cteName == kSentinel) continue;
    if (cte.range.end < cursorPos &&
        std::find(outCtes.begin(), outCtes.end(), cteName) == outCtes.end()) {
      outCtes.push_back(cteName);
    }
    ScopeEntry e;
    e.name = cteName;
    e.kind = ScopeSymbolKind::Cte;
    e.depth = 0;
    e.declaration = cte.range;
    pushUnique(std::move(e));
    for (const auto &col : cte.columns) {
      ScopeEntry ce;
      ce.name = canonical(col);
      ce.qualifier = cteName;
      ce.kind = ScopeSymbolKind::Column;
      ce.depth = 0;
      pushUnique(std::move(ce));
    }
  }
  for (const auto &proj : sel.projections) {
    std::string colName;
    if (proj.alias) colName = canonical(*proj.alias);
    else if (proj.expression > 0 && proj.expression <= comp.ast.size()) {
      const auto &ex = comp.ast.expression(proj.expression);
      if (ex.kind == ExprKind::Name && !ex.name.empty())
        colName = canonical(ex.name.back());
    }
    if (colName.empty() || colName == kSentinel) continue;
    ScopeEntry e;
    e.name = colName;
    e.kind = ScopeSymbolKind::ProjectionAlias;
    e.depth = 0;
    if (proj.expression > 0 && proj.expression <= comp.ast.size())
      e.declaration = comp.ast.expression(proj.expression).range;
    pushUnique(std::move(e));
  }
  for (const auto &tbl : sel.tables) {
    std::vector<std::string> parts;
    for (const auto &p : tbl.name) parts.push_back(canonical(p));
    std::string alias = tbl.alias ? canonical(*tbl.alias)
                                  : (!parts.empty() ? parts.back() : std::string{});
    if (alias == kSentinel) continue;
    std::shared_ptr<const TableDefinition> def;
    if (catalog && !parts.empty()) {
      if (auto found = catalog->findTable(names, parts))
        def = std::make_shared<const TableDefinition>(std::move(*found));
    }
    if (!alias.empty()) {
      ScopeEntry te;
      te.name = alias;
      te.kind = ScopeSymbolKind::TableAlias;
      te.depth = 0;
      te.declaration = tbl.range;
      pushUnique(std::move(te));
      CstTableScopeEntry relEntry;
      relEntry.alias = alias;
      relEntry.tableName = parts;
      relEntry.definition = def;
      relEntry.depth = 0;
      outRels.push_back(std::move(relEntry));
      if (def) depth0Rels.emplace_back(alias, def);
    }
    if (def) {
      for (const auto &col : def->columns) {
        if (col.name.empty()) continue;
        ScopeEntry ce;
        ce.name = col.name;
        ce.qualifier = alias;
        ce.kind = ScopeSymbolKind::Column;
        ce.valueType = col.type;
        ce.typeFamily = col.sqlType ? col.sqlType->family : TypeFamily::Unknown;
        ce.sqlTypeName = formatSqlTypeName(col.sqlType, col.type);
        ce.depth = 0;
        pushUnique(std::move(ce));
      }
    }
  }
}

std::vector<ForeignKeyJoinHint> computeJoinHints(
    const std::vector<std::pair<std::string, std::shared_ptr<const TableDefinition>>> &rels) {
  std::vector<ForeignKeyJoinHint> hints;
  if (rels.size() < 2) return hints;
  std::set<std::string> dedup;
  auto addHint = [&](ForeignKeyJoinHint h) {
    const std::string k = foldKey(h.leftAlias) + "." + foldKey(h.leftColumn) + "=" +
                          foldKey(h.rightAlias) + "." + foldKey(h.rightColumn);
    if (dedup.insert(k).second)
      hints.push_back(std::move(h));
  };
  auto hasCol = [](const TableDefinition &def, std::string_view colName) -> const ColumnDefinition * {
    const std::string target = foldKey(colName);
    for (const auto &c : def.columns)
      if (foldKey(c.name) == target) return &c;
    return nullptr;
  };
  for (std::size_t i = 0; i < rels.size(); ++i) {
    for (std::size_t j = 0; j < rels.size(); ++j) {
      if (i == j || !rels[i].second || !rels[j].second) continue;
      const auto &leftAlias = rels[i].first;
      const auto &leftDef = *rels[i].second;
      const auto &rightAlias = rels[j].first;
      const auto &rightDef = *rels[j].second;
      for (const auto &fk : leftDef.foreignKeys) {
        if (fk.columns.empty() || fk.columns.size() != fk.refColumns.size()) continue;
        if (foldKey(fk.refTable) != foldKey(rightDef.name)) continue;
        if (!fk.refSchema.empty() && !rightDef.schema.empty() &&
            foldKey(fk.refSchema) != foldKey(rightDef.schema))
          continue;
        for (std::size_t c = 0; c < fk.columns.size(); ++c) {
          addHint({leftAlias, fk.columns[c], rightAlias, fk.refColumns[c], fk.name, false});
        }
      }
    }
  }
  if (hints.empty()) {
    // Soft fallback: matching primary-key or *_id columns with compatible types
    for (std::size_t i = 0; i + 1 < rels.size(); ++i) {
      const auto &aAlias = rels[i].first;
      const auto &aDef = rels[i].second;
      const auto &bAlias = rels.back().first;
      const auto &bDef = rels.back().second;
      if (!aDef || !bDef) continue;
      for (const auto &ca : aDef->columns) {
        if (const auto *cb = hasCol(*bDef, ca.name)) {
          const std::string up = foldKey(ca.name);
          if (up == "ID" || (up.size() > 3 && up.rfind("_ID") == up.size() - 3)) {
            if (ca.type == ValueType::Unknown || cb->type == ValueType::Unknown || ca.type == cb->type)
              addHint({aAlias, ca.name, bAlias, cb->name, {}, true});
          }
        }
      }
    }
  }
  return hints;
}

std::string injectSentinelAtCursor(const std::string &sql,
                                   std::size_t cursor,
                                   std::size_t &sentinelBegin,
                                   std::size_t &sentinelEnd) {
  std::size_t clamped = std::min(cursor, sql.size());
  std::size_t wordBegin = clamped;
  while (wordBegin > 0 && isWordChar(static_cast<unsigned char>(sql[wordBegin - 1])))
    --wordBegin;
  std::size_t wordEnd = clamped;
  while (wordEnd < sql.size() && isWordChar(static_cast<unsigned char>(sql[wordEnd])))
    ++wordEnd;
  std::string patched;
  patched.reserve(sql.size() + kSentinel.size() + 2);
  patched.append(sql.substr(0, wordBegin));
  sentinelBegin = patched.size();
  patched.append(kSentinel);
  sentinelEnd = patched.size();
  patched.append(sql.substr(wordEnd));
  return patched;
}

std::shared_ptr<const cst::RedNode> findSentinelNode(const std::shared_ptr<const cst::RedNode> &root,
                                                     std::size_t sentinelBegin) {
  if (!root) return nullptr;
  auto leaf = root->deepestTokenAt(sentinelBegin);
  if (leaf && leaf->token && leaf->token->value == kSentinel) return leaf;
  // Linear scan fallback if whitespace/trivia offset shifted slightly
  std::vector<std::shared_ptr<const cst::RedNode>> stack{root};
  while (!stack.empty()) {
    auto cur = std::move(stack.back());
    stack.pop_back();
    if (cur->isToken() && cur->token && cur->token->value == kSentinel)
      return cur;
    for (const auto &ch : cur->children())
      stack.push_back(ch);
  }
  return leaf;
}

bool containsSentinel(const std::shared_ptr<const cst::RedNode> &node) {
  if (!node) return false;
  if (node->isToken()) return node->token && node->token->value == kSentinel;
  std::vector<cst::SyntaxRef> stack{cst::SyntaxRef::root(node->green.get(), {})};
  while (!stack.empty()) {
    const auto cur = stack.back(); stack.pop_back();
    if (cur.isToken() && cur.greenToken() && cur.greenToken()->value == kSentinel) return true;
    for (const auto ch : cur.children()) stack.push_back(ch);
  }
  return false;
}

std::pair<std::string, std::string> extractColAndQualifier(const std::shared_ptr<const cst::RedNode> &node) {
  if (!node) return {};
  std::string raw = trimCopy(node->toText());
  if (raw.empty()) return {};
  const auto dotPos = raw.rfind('.');
  if (dotPos == std::string::npos)
    return {{}, unquoteIdentifier(raw)};
  return {unquoteIdentifier(raw.substr(0, dotPos)), unquoteIdentifier(raw.substr(dotPos + 1))};
}

bool tokIsSymbol(const Token &tok, std::string_view sym) {
  return tok.kind == TokenKind::Symbol && tok.value == sym;
}

bool tokIsWord(const std::vector<Token> &toks, std::size_t idx, std::string_view upperWord) {
  if (idx >= toks.size() || toks[idx].kind != TokenKind::Word) return false;
  return foldKey(toks[idx].value) == upperWord;
}

bool tokIsIdent(const Token &tok) {
  return tok.kind == TokenKind::Word || tok.kind == TokenKind::Identifier;
}

std::shared_ptr<const cst::RedNode> findEnclosingQueryScopeNode(
    const std::shared_ptr<const cst::RedNode> &sentinelNode) {
  std::shared_ptr<const cst::RedNode> bestStmt;
  for (auto p = sentinelNode ? sentinelNode->parentNode() : nullptr; p; p = p->parentNode()) {
    const auto k = p->kind();
    if (k == cst::SyntaxKind::SubqueryExpression || k == cst::SyntaxKind::BeginEndBlock) {
      return p;
    }
    if (k == cst::SyntaxKind::Statement && !bestStmt) {
      bestStmt = p;
    }
  }
  return bestStmt;
}

void collectCteDefsFromCst(
    Dialect dialect,
    LanguageOptions options,
    const std::shared_ptr<const cst::RedNode> &sentinelNode,
    std::size_t sentinelBegin,
    std::vector<std::string> &outCtes,
    std::unordered_map<std::string, std::shared_ptr<TableDefinition>> &cteDefs,
    std::vector<ScopeEntry> &outSymbols,
    std::set<std::string> &seenSymbols) {
  for (auto p = sentinelNode ? sentinelNode->parentNode() : nullptr; p; p = p->parentNode()) {
    for (const auto &ch : p->children()) {
      if (ch->kind() != cst::SyntaxKind::WithClause) continue;
      for (const auto &sub : ch->children()) {
        if (sub->kind() != cst::SyntaxKind::CteDefinition) continue;
        if (sub->textRange().end > sentinelBegin) continue;
        cst::CteDefinitionView cv(sub);
        const auto nameTok = cv.nameToken();
        if (!nameTok) continue;
        const std::string cteName = unquoteIdentifier(nameTok->toText());
        if (cteName.empty() || cteName == kSentinel) continue;
        if (std::find(outCtes.begin(), outCtes.end(), cteName) == outCtes.end())
          outCtes.push_back(cteName);
        const std::string cteKey = foldKey(cteName) + "#1#0";
        if (seenSymbols.insert(cteKey).second) {
          ScopeEntry e;
          e.name = cteName;
          e.kind = ScopeSymbolKind::Cte;
          e.declaration = nameTok->textRange();
          outSymbols.push_back(std::move(e));
        }
        if (cteDefs.find(foldKey(cteName)) == cteDefs.end()) {
          auto def = std::make_shared<TableDefinition>();
          def->name = cteName;
          if (const auto subq = cv.subquery()) {
            std::string body = trimCopy(subq->toText());
            if (body.size() >= 2 && body.front() == '(' && body.back() == ')') {
              body = body.substr(1, body.size() - 2);
              if (auto compiled = compile(dialect, body, options)) {
                if (!compiled->model.queries.empty()) {
                  const auto &q = compiled->model.queries.front();
                  for (const auto &proj : q.projections) {
                    if (proj.alias.empty()) continue;
                    ColumnDefinition cd;
                    cd.name = proj.alias;
                    def->columns.push_back(std::move(cd));
                  }
                }
              }
            }
          }
          cteDefs.emplace(foldKey(cteName), std::move(def));
        }
      }
    }
  }
}

void collectEnclosingCstScopeFallback(
    Dialect dialect,
    const Compilation &comp,
    const std::shared_ptr<const cst::RedNode> &sentinelNode,
    std::size_t sentinelBegin,
    const CatalogSnapshot *catalog,
    const NameResolutionContext &names,
    LanguageOptions options,
    const std::unordered_map<std::string, std::shared_ptr<TableDefinition>> &cteDefs,
    CompletionCstContext &result,
    std::set<std::string> &seenSymbols,
    std::vector<std::pair<std::string, std::shared_ptr<const TableDefinition>>> &depth0Rels) {
  const auto scopeNode = findEnclosingQueryScopeNode(sentinelNode);
  const auto scopeRange = scopeNode ? scopeNode->textRange() : SourceRange{0, 0};

  std::vector<Token> scopeToks;
  scopeToks.reserve(comp.tokens.size());
  for (const auto &tok : comp.tokens) {
    if (tok.kind == TokenKind::End) break;
    if (scopeRange.end > scopeRange.begin) {
      if (tok.range.end <= scopeRange.begin || tok.range.begin >= scopeRange.end) continue;
    }
    scopeToks.push_back(tok);
  }
  if (scopeToks.empty()) return;

  std::vector<std::size_t> levels(scopeToks.size(), 0);
  std::vector<std::size_t> open;
  std::size_t at = 0;
  for (; at < scopeToks.size() && scopeToks[at].range.begin < sentinelBegin; ++at) {
    const auto &tok = scopeToks[at];
    levels[at] = open.size();
    if (tokIsSymbol(tok, "(")) open.push_back(at);
    else if (tokIsSymbol(tok, ")") && !open.empty()) open.pop_back();
  }
  auto level = open.size();
  for (std::size_t i = at; i < scopeToks.size(); ++i) {
    levels[i] = level;
    if (tokIsSymbol(scopeToks[i], "(")) ++level;
    else if (tokIsSymbol(scopeToks[i], ")") && level) --level;
  }

  std::size_t start = 0;
  std::size_t queryLevel = open.empty() ? 0 : levels[open.back()] + 1;
  if (open.empty()) queryLevel = 0;
  for (std::size_t i = at; i > 0;) {
    --i;
    const auto depth = levels[i];
    if (depth > open.size() || (depth && i <= open[depth - 1])) continue;
    if (tokIsWord(scopeToks, i, "SELECT") || tokIsSymbol(scopeToks[i], ";")) {
      start = i;
      queryLevel = depth;
      break;
    }
  }
  if (start == 0 && !open.empty() && open.back() + 1 < scopeToks.size()) {
    // Inside a parenthesized subquery before/without matching a prior SELECT
    if (levels[open.back()] < queryLevel) start = open.back() + 1;
  }

  const auto isClauseEnd = [](const std::string &w) {
    return isUniversalClauseBoundary(w) && w != "SELECT" && w != "FROM" && w != "JOIN" &&
           w != "APPLY" && w != "ON" && w != "USING" && w != "INTO" && w != "UPDATE" &&
           w != "DELETE" && w != "MERGE" && w != "WHEN" && w != "THEN" && w != "ELSE";
  };
  static const std::set<std::string> joinWords = {
      "JOIN", "LEFT", "RIGHT", "INNER", "OUTER", "CROSS", "FULL", "ON", "USING", "APPLY"};
  const auto canonicalTok = [&](const Token &tok) {
    return canonicalIdentifier(dialect, tok.value, tok.kind == TokenKind::Identifier);
  };
  const auto canName = [&](std::size_t i) {
    if (i >= scopeToks.size() || !tokIsIdent(scopeToks[i])) return false;
    if (scopeToks[i].kind == TokenKind::Identifier) return true;
    const auto word = foldKey(scopeToks[i].value);
    return !isUniversalClauseBoundary(word) && !joinWords.count(word) &&
           word != "AS" && word != "PARTITION" && word != "SUBPARTITION";
  };
  const auto significant = [&](std::size_t pos) {
    while (pos < scopeToks.size() && scopeToks[pos].kind == TokenKind::Comment) ++pos;
    return pos;
  };
  const auto predicateFrom = [&](std::size_t pos) {
    const auto back = [&](std::string_view keyword) {
      while (pos > start && scopeToks[pos - 1].kind == TokenKind::Comment) --pos;
      if (pos == start || !tokIsWord(scopeToks, pos - 1, keyword)) return false;
      --pos;
      return true;
    };
    if (!back("DISTINCT")) return false;
    back("NOT");
    return back("IS");
  };
  const auto sourceModifier = [&](std::size_t pos) {
    if (dialect == Dialect::SQLServer && tokIsWord(scopeToks, pos, "WITH")) return true;
    if ((dialect == Dialect::PostgreSQL || dialect == Dialect::SQLServer) &&
        tokIsWord(scopeToks, pos, "TABLESAMPLE")) return true;
    if (dialect == Dialect::SQLite)
      return tokIsWord(scopeToks, pos, "INDEXED") ||
             (tokIsWord(scopeToks, pos, "NOT") && tokIsWord(scopeToks, significant(pos + 1), "INDEXED"));
    return supportsMySqlIndexHints(dialect, options.extension) &&
           (tokIsWord(scopeToks, pos, "USE") || tokIsWord(scopeToks, pos, "IGNORE") ||
            tokIsWord(scopeToks, pos, "FORCE")) &&
           (tokIsWord(scopeToks, significant(pos + 1), "INDEX") ||
            tokIsWord(scopeToks, significant(pos + 1), "KEY"));
  };

  const bool partialSelect = tokIsWord(scopeToks, start, "SELECT");
  bool inExpression = partialSelect;
  bool setOrder = false;
  const auto setOperand = [&] {
    auto prev = start;
    while (prev > 0) {
      --prev;
      if (scopeToks[prev].kind == TokenKind::Comment) continue;
      if (levels[prev] != queryLevel) break;
      if (tokIsWord(scopeToks, prev, "ALL") || tokIsWord(scopeToks, prev, "DISTINCT")) continue;
      return tokIsWord(scopeToks, prev, "UNION") || tokIsWord(scopeToks, prev, "INTERSECT") ||
             tokIsWord(scopeToks, prev, "EXCEPT") || tokIsWord(scopeToks, prev, "MINUS");
    }
    return false;
  };
  const bool setBranch = partialSelect && setOperand();

  std::optional<std::size_t> chain;
  bool inFrom = false, inOn = false, inOrderOrGroup = false;
  for (std::size_t i = start; i < at; ++i) {
    if (levels[i] != queryLevel) continue;
    const auto &t = scopeToks[i];
    const std::string word = t.kind == TokenKind::Word ? foldKey(t.value) : std::string{};
    if (word == "FROM" && predicateFrom(i)) continue;
    if (partialSelect) {
      if (word == "ORDER" && tokIsWord(scopeToks, significant(i + 1), "BY")) {
        inExpression = true;
        inOrderOrGroup = true;
        if (setBranch) setOrder = true;
      } else if (word == "GROUP") {
        inExpression = tokIsWord(scopeToks, significant(i + 1), "BY");
        inOrderOrGroup = false;
      } else if (word == "HAVING") {
        inExpression = true;
        inOrderOrGroup = false;
      } else if (word == "ON" || word == "WHERE" || word == "QUALIFY") {
        inExpression = true;
        inOrderOrGroup = false;
      } else if (word == "FROM" || word == "JOIN" || word == "APPLY" || word == "USING" ||
                 word == "INTO" || word == "LIMIT" || word == "OFFSET" || word == "FETCH" ||
                 (word != "END" && isClauseEnd(word))) {
        inExpression = false;
        if (word == "LIMIT" || word == "OFFSET" || word == "FETCH")
          inOrderOrGroup = false;
      }
    }
    if (word == "FROM") {
      inFrom = true;
      inOn = false;
      chain.reset();
    } else if (inFrom && isClauseEnd(word)) {
      inFrom = inOn = false;
    } else if (inFrom && tokIsSymbol(t, ",")) {
      chain = i;
      inOn = false;
    } else if (inFrom && word == "JOIN") {
      inOn = false;
    } else if (inFrom && word == "ON") {
      inOn = true;
    }
  }
  result.partialOrderOrGroupClause = inOrderOrGroup;
  result.setFinalOrderBy = setOrder;
  if (setOrder) return;
  result.partialSelectExpression = inExpression;

  const bool afterComma = inOn && chain && dialect != Dialect::SQLite;
  bool fromList = afterComma;
  std::set<std::string> seenRels;

  for (std::size_t i = afterComma ? *chain : start; i < scopeToks.size(); ++i) {
    const auto &token = scopeToks[i];
    if (levels[i] < queryLevel ||
        (levels[i] == queryLevel &&
         (tokIsSymbol(token, ")") || (i != start && tokIsSymbol(token, ";"))))) {
      break;
    }
    if (levels[i] != queryLevel) continue;
    const std::string word = token.kind == TokenKind::Word ? foldKey(token.value) : std::string{};
    if (word == "SELECT" && i != start && tokIsWord(scopeToks, start, "SELECT")) break;
    if (word == "FROM" && predicateFrom(i)) continue;
    if ((word == "INTO" || word == "UPDATE") && tokIsWord(scopeToks, start, "SELECT")) continue;
    if (inOn && i >= at && (word == "JOIN" || word == "APPLY" || tokIsSymbol(token, ","))) break;
    if (isClauseEnd(word)) fromList = false;
    if (word == "FROM" || word == "JOIN" || word == "APPLY") fromList = true;
    if (word != "FROM" && word != "JOIN" && word != "APPLY" &&
        word != "UPDATE" && word != "INTO" && !(fromList && tokIsSymbol(token, ","))) {
      continue;
    }
    std::size_t j = significant(i + 1);
    while (tokIsWord(scopeToks, j, "LATERAL") || tokIsWord(scopeToks, j, "IGNORE") ||
           tokIsWord(scopeToks, j, "LOW_PRIORITY")) {
      j = significant(j + 1);
    }
    const bool only = tokIsWord(scopeToks, j, "ONLY");
    if (only) j = significant(j + 1);
    const bool wrapped = only && dialect == Dialect::PostgreSQL &&
                         j < scopeToks.size() && tokIsSymbol(scopeToks[j], "(");
    if (wrapped) j = significant(j + 1);
    if (!canName(j)) continue;

    CstTableScopeEntry relEntry;
    relEntry.tableName.push_back(canonicalTok(scopeToks[j]));
    j = significant(j + 1);
    while (j < scopeToks.size() && tokIsSymbol(scopeToks[j], ".")) {
      auto part = significant(j + 1);
      if (dialect == Dialect::SQLServer && relEntry.tableName.size() == 1 &&
          part < scopeToks.size() && tokIsSymbol(scopeToks[part], ".")) {
        relEntry.tableName.emplace_back();
        part = significant(part + 1);
      }
      if (part >= scopeToks.size() || !tokIsIdent(scopeToks[part])) break;
      relEntry.tableName.push_back(canonicalTok(scopeToks[part]));
      j = significant(part + 1);
    }
    if (j < scopeToks.size() && tokIsSymbol(scopeToks[j], ".")) continue;
    if (relEntry.tableName.empty() || relEntry.tableName.back() == kSentinel) continue;
    if (wrapped) {
      if (j >= scopeToks.size() || !tokIsSymbol(scopeToks[j], ")")) continue;
      j = significant(j + 1);
    } else if (!only && dialect == Dialect::PostgreSQL &&
               j < scopeToks.size() && tokIsSymbol(scopeToks[j], "*")) {
      j = significant(j + 1);
    }
    if (j < scopeToks.size() && tokIsSymbol(scopeToks[j], "(") && fromList) {
      if (dialect != Dialect::SQLServer) continue;
      const auto hint = significant(j + 1);
      if (hint >= scopeToks.size() || scopeToks[hint].kind != TokenKind::Word) continue;
      const auto hkind = sqlServerTableHintKind(foldKey(scopeToks[hint].value));
      const auto close = significant(hint + 1);
      if (!hkind || !sqlServerLegacyTableHint(*hkind) ||
          close >= scopeToks.size() || !tokIsSymbol(scopeToks[close], ")")) continue;
      j = significant(close + 1);
    }
    if (dialect == Dialect::Oracle && options.extension == SqlExtension::None &&
        j < scopeToks.size() && tokIsSymbol(scopeToks[j], "@")) {
      const auto begin = scopeToks[j].range.begin;
      j = significant(j + 1);
      if (j >= scopeToks.size() || !tokIsIdent(scopeToks[j])) continue;
      std::string link = foldKey(scopeToks[j].value);
      auto end = scopeToks[j].range.end;
      j = significant(j + 1);
      bool incomplete = false;
      while (j < scopeToks.size() && (tokIsSymbol(scopeToks[j], ".") ||
             (tokIsSymbol(scopeToks[j], "@") && scopeToks[j].range.begin == end))) {
        const bool connection = tokIsSymbol(scopeToks[j], "@");
        const auto component = significant(j + 1);
        if (component >= scopeToks.size() || !tokIsIdent(scopeToks[component])) {
          incomplete = true;
          break;
        }
        link += scopeToks[j].value + foldKey(scopeToks[component].value);
        end = scopeToks[component].range.end;
        j = significant(component + 1);
        if (connection || link.size() > 128) break;
      }
      i = j - 1;
      if (incomplete || link.empty() || link.size() > 128) continue;
      relEntry.oracleDatabaseLink = std::move(link);
      relEntry.oracleDatabaseLinkRange = {begin, end};
    }
    while (tokIsWord(scopeToks, j, "PARTITION") || tokIsWord(scopeToks, j, "SUBPARTITION")) {
      j = significant(j + 1);
      if (tokIsWord(scopeToks, j, "FOR")) j = significant(j + 1);
      if (j >= scopeToks.size() || !tokIsSymbol(scopeToks[j], "(")) break;
      int pDepth = 1;
      ++j;
      while (j < scopeToks.size() && pDepth > 0) {
        if (tokIsSymbol(scopeToks[j], "(")) ++pDepth;
        else if (tokIsSymbol(scopeToks[j], ")")) --pDepth;
        ++j;
      }
      j = significant(j);
    }
    const bool explicitAlias = tokIsWord(scopeToks, j, "AS");
    if (explicitAlias) j = significant(j + 1);
    std::string alias;
    if (canName(j) && (explicitAlias || !sourceModifier(j))) alias = canonicalTok(scopeToks[j]);
    if (alias.empty()) alias = relEntry.tableName.back();
    if (alias.empty() || alias == kSentinel) continue;
    relEntry.alias = alias;

    if (relEntry.tableName.size() == 1 && relEntry.oracleDatabaseLink.empty()) {
      const auto cteIt = cteDefs.find(foldKey(relEntry.tableName.front()));
      if (cteIt != cteDefs.end()) {
        relEntry.definition = cteIt->second;
        relEntry.isCte = true;
      }
    }
    if (!relEntry.definition && catalog && relEntry.oracleDatabaseLink.empty()) {
      if (auto found = catalog->findTable(names, relEntry.tableName)) {
        relEntry.definition = std::make_shared<const TableDefinition>(std::move(*found));
      } else if (dialect == Dialect::Oracle) {
        std::vector<std::string> lowerParts = relEntry.tableName;
        for (auto &part : lowerParts) {
          for (char &ch : part)
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        if (auto lowerFound = catalog->findTable(names, lowerParts))
          relEntry.definition = std::make_shared<const TableDefinition>(std::move(*lowerFound));
      }
    }

    const std::string relDedupKey = foldKey(alias) + "|" + std::to_string(relEntry.tableName.size());
    if (seenRels.insert(relDedupKey).second) {
      const std::string symKey = "." + foldKey(alias) + "#" +
                                 std::to_string(static_cast<int>(ScopeSymbolKind::TableAlias)) + "#0";
      if (seenSymbols.insert(symKey).second) {
        ScopeEntry te;
        te.name = alias;
        te.kind = ScopeSymbolKind::TableAlias;
        result.visibleSymbols.push_back(std::move(te));
      }
      if (relEntry.definition) {
        depth0Rels.emplace_back(alias, relEntry.definition);
        for (const auto &col : relEntry.definition->columns) {
          if (col.name.empty()) continue;
          const std::string colKey = foldKey(alias) + "." + foldKey(col.name) + "#" +
                                     std::to_string(static_cast<int>(ScopeSymbolKind::Column)) + "#0";
          if (seenSymbols.insert(colKey).second) {
            ScopeEntry ce;
            ce.name = col.name;
            ce.qualifier = alias;
            ce.kind = ScopeSymbolKind::Column;
            ce.valueType = col.type;
            ce.typeFamily = col.sqlType ? col.sqlType->family
                                        : inferTypeFamilyFromName(formatSqlTypeName(col.sqlType, col.type));
            ce.sqlTypeName = formatSqlTypeName(col.sqlType, col.type);
            result.visibleSymbols.push_back(std::move(ce));
          }
        }
      }
      result.visibleRelations.push_back(std::move(relEntry));
    }
  }
}

std::size_t findLastInnerDmlStart(std::string_view up) {
  static constexpr std::string_view kKeywords[] = {
      "SELECT", "WITH", "UPDATE", "DELETE", "INSERT", "MERGE"};
  std::size_t best = std::string::npos;
  for (const std::string_view kw : kKeywords) {
    std::size_t pos = up.size();
    while (pos > 0) {
      const std::size_t found = up.rfind(kw, pos - 1);
      if (found == std::string::npos) break;
      const bool leftOk =
          (found == 0) || !isWordChar(static_cast<unsigned char>(up[found - 1]));
      const std::size_t after = found + kw.size();
      const bool rightOk =
          after < up.size() &&
          (std::isspace(static_cast<unsigned char>(up[after])) != 0 || up[after] == '(');
      if (leftOk && rightOk) {
        if (best == std::string::npos || found > best) best = found;
        break;
      }
      pos = found;
    }
  }
  return best;
}

void inferInsertOrCaseTarget(const std::vector<Token> &pre,
                             const CatalogSnapshot *catalog,
                             const NameResolutionContext &names,
                             CompletionCstContext &result) {
  if (!result.comparisonColumn.empty() || pre.empty()) return;
  auto isSym = [](const Token &t, std::string_view s) {
    return t.kind == TokenKind::Symbol && t.value == s;
  };
  auto isKw = [](const Token &t, std::string_view w) {
    return t.kind == TokenKind::Word && upperCopy(t.value) == w;
  };
  // CASE [qual.]col WHEN |
  if (pre.size() >= 3 && isKw(pre.back(), "WHEN")) {
    const auto &id = pre[pre.size() - 2];
    if ((id.kind == TokenKind::Word || id.kind == TokenKind::Identifier) &&
        isKw(pre[pre.size() - 3], "CASE")) {
      result.comparisonColumn = unquoteIdentifier(id.value);
      return;
    }
    if (pre.size() >= 5 && isSym(pre[pre.size() - 3], ".") &&
        (id.kind == TokenKind::Word || id.kind == TokenKind::Identifier) &&
        (pre[pre.size() - 4].kind == TokenKind::Word ||
         pre[pre.size() - 4].kind == TokenKind::Identifier) &&
        isKw(pre[pre.size() - 5], "CASE")) {
      result.comparisonQualifier = unquoteIdentifier(pre[pre.size() - 4].value);
      result.comparisonColumn = unquoteIdentifier(id.value);
      return;
    }
  }
  // INSERT INTO <tbl> [(c1, c2, ...)] VALUES (v1, |
  std::size_t valuesIdx = std::string::npos;
  int parenDepth = 0;
  for (std::size_t i = pre.size(); i > 0;) {
    --i;
    if (isSym(pre[i], ")")) ++parenDepth;
    else if (isSym(pre[i], "(")) {
      if (parenDepth == 0 && i > 0 && isKw(pre[i - 1], "VALUES")) {
        valuesIdx = i - 1;
        break;
      }
      if (parenDepth > 0) --parenDepth;
    } else if (parenDepth == 0 && isSym(pre[i], ";")) {
      return;
    }
  }
  if (valuesIdx == std::string::npos || valuesIdx + 1 >= pre.size()) return;
  std::size_t valueOrdinal = 0;
  int depth = 0;
  for (std::size_t i = valuesIdx + 2; i < pre.size(); ++i) {
    if (isSym(pre[i], "(")) ++depth;
    else if (isSym(pre[i], ")")) { if (depth > 0) --depth; }
    else if (depth == 0 && isSym(pre[i], ",")) ++valueOrdinal;
  }
  std::size_t intoIdx = std::string::npos;
  for (std::size_t i = valuesIdx; i > 0;) {
    --i;
    if (isSym(pre[i], ";")) return;
    if (isKw(pre[i], "INTO") && i > 0 && isKw(pre[i - 1], "INSERT")) {
      intoIdx = i;
      break;
    }
  }
  if (intoIdx == std::string::npos || intoIdx + 1 >= valuesIdx) return;
  std::vector<std::string> tblParts;
  std::size_t j = intoIdx + 1;
  while (j < valuesIdx && (pre[j].kind == TokenKind::Word || pre[j].kind == TokenKind::Identifier)) {
    tblParts.push_back(unquoteIdentifier(pre[j].value));
    ++j;
    if (j < valuesIdx && isSym(pre[j], ".")) ++j;
    else break;
  }
  if (j < valuesIdx && isSym(pre[j], "(")) {
    std::vector<std::string> colList;
    std::size_t k = j + 1;
    while (k < valuesIdx && !isSym(pre[k], ")")) {
      if (pre[k].kind == TokenKind::Word || pre[k].kind == TokenKind::Identifier)
        colList.push_back(unquoteIdentifier(pre[k].value));
      ++k;
    }
    if (valueOrdinal < colList.size()) {
      result.insertTargetColumn = colList[valueOrdinal];
      result.comparisonColumn = colList[valueOrdinal];
    }
  }
  if (catalog && !tblParts.empty()) {
    if (auto found = catalog->findTable(names, tblParts)) {
      if (result.insertTargetColumn.empty() && valueOrdinal < found->columns.size()) {
        result.insertTargetColumn = found->columns[valueOrdinal].name;
        result.comparisonColumn = result.insertTargetColumn;
      }
      if (!result.insertTargetColumn.empty()) {
        const std::string want = foldKey(result.insertTargetColumn);
        for (const auto &col : found->columns) {
          if (foldKey(col.name) == want) {
            result.expectedType = col.type;
            result.expectedTypeFamily =
                col.sqlType ? col.sqlType->family
                            : inferTypeFamilyFromName(formatSqlTypeName(col.sqlType, col.type));
            break;
          }
        }
      }
    }
  }
}

} // namespace

std::vector<ScopeEntry> resolveLexicalScopeAt(Dialect dialect,
                                              const std::string &sql,
                                              std::size_t cursor,
                                              const CatalogSnapshot *catalog,
                                              const NameResolutionContext &names,
                                              LanguageOptions options) {
  CompletionCstContext ctx = analyzeCompletionContext(dialect, sql, cursor, catalog, names, options);
  return std::move(ctx.visibleSymbols);
}

CompletionCstContext analyzeCompletionContext(Dialect dialect,
                                              const std::string &sql,
                                              std::size_t cursor,
                                              const CatalogSnapshot *catalog,
                                              const NameResolutionContext &names,
                                              LanguageOptions options,
                                              const CompletionPreparsedHint *preparsed) {
  CompletionCstContext result;
  std::size_t sentinelBegin = 0, sentinelEnd = 0;
  const std::string patched = injectSentinelAtCursor(sql, cursor, sentinelBegin, sentinelEnd);

  std::set<std::string> seen;
  std::vector<std::pair<std::string, std::shared_ptr<const TableDefinition>>> depth0Rels;
  appendRoutineSymbols(dialect, sql, cursor, catalog, names, options, result.visibleSymbols, result.insideRoutine);
  for (const auto &sym : result.visibleSymbols)
    seen.insert(foldKey(sym.qualifier) + "." + foldKey(sym.name) + "#" +
                std::to_string(static_cast<int>(sym.kind)) + "#" + std::to_string(sym.depth));

  const Compilation *comp = nullptr;
  std::size_t modelSentinel = sentinelBegin;
  cst::CstParseResult cstParsed;
  std::shared_ptr<const Compilation> ownedComp;
  const bool canReuseCachedCst =
      preparsed && preparsed->cachedCst && preparsed->cachedCstSource == sql &&
      cursor > 0 && cursor <= sql.size() &&
      isWordChar(static_cast<unsigned char>(sql[cursor - 1]));
  if (preparsed && preparsed->compilation && !preparsed->compilation->model.empty()) {
    comp = preparsed->compilation;
    modelSentinel = preparsed->sentinelBegin;
    result.reusedPreparsedModel = true;
    if (canReuseCachedCst) {
      cstParsed.green = preparsed->cachedCst;
      result.reusedCachedCst = true;
    } else {
      cstParsed = cst::parseSqlCst(dialect, patched, options);
    }
  } else if (canReuseCachedCst) {
    cstParsed.green = preparsed->cachedCst;
    result.reusedCachedCst = true;
    ownedComp = std::shared_ptr<const Compilation>(compile(dialect, sql, options, catalog, names));
    comp = ownedComp.get();
    modelSentinel = cursor;
  } else {
    auto mainCst = cst::parseSqlCstWithMainParser(dialect, patched, options, catalog, names);
    ownedComp = std::move(mainCst.compilation);
    comp = ownedComp.get();
    cstParsed = std::move(mainCst.cst);
  }
  if (comp && !comp->model.empty()) {
    const ModelStatement *enclosing = nullptr;
    std::size_t bestSpan = std::size_t(-1);
    for (const auto &q : comp->model.queries) {
      if (q.origin.begin <= modelSentinel && modelSentinel <= q.origin.end) {
        const std::size_t span = q.origin.end - q.origin.begin;
        if (span < bestSpan) {
          bestSpan = span;
          enclosing = &q;
        }
      }
    }
    if (!enclosing) {
      for (auto it = comp->model.queries.rbegin(); it != comp->model.queries.rend(); ++it) {
        if (!it->tables.empty() || !it->ctes.empty() || !it->projections.empty()) {
          enclosing = &*it;
          break;
        }
      }
    }
    std::size_t depth = 0;
    const ModelStatement *cur = enclosing;
    while (cur) {
      collectFromQueryModel(comp->model, *cur, catalog, names, depth++, result.visibleSymbols, seen,
                            depth0Rels, result.visibleRelations, result.visibleCtes, modelSentinel);
      if (!cur->scope.parent || *cur->scope.parent == 0 || *cur->scope.parent > comp->model.queries.size())
        break;
      cur = &comp->model.queries[*cur->scope.parent - 1];
    }
  } else if (comp && !comp->recoveredStatements.empty()) {
    const SelectStatement *best = nullptr;
    std::size_t bestSpan = std::size_t(-1);
    for (const auto &s : comp->recoveredStatements) {
      if (s.range.begin <= modelSentinel && (s.range.end == 0 || modelSentinel <= s.range.end)) {
        const std::size_t span = s.range.end >= s.range.begin ? s.range.end - s.range.begin : std::size_t(-1);
        if (span < bestSpan) {
          bestSpan = span;
          best = &s;
        }
      }
    }
    if (!best) best = &comp->recoveredStatements.back();
    if (best)
      collectFromRecoveredSelect(dialect, *comp, *best, catalog, names, result.visibleSymbols, seen,
                                 depth0Rels, result.visibleRelations, result.visibleCtes, modelSentinel);
  }

  // If the cursor is inside a procedural query whose SQL body failed top-level parse because
  // of CREATE PROCEDURE wrapper tokens, also parse the extracted inner SQL query slice around cursor.
  if (depth0Rels.empty() && result.insideRoutine) {
    const std::string up = upperCopy(patched.substr(0, sentinelBegin));
    const std::size_t queryStart = findLastInnerDmlStart(up);
    if (queryStart != std::string::npos) {
      const std::string querySlice = patched.substr(queryStart);
      if (auto inner = compile(dialect, querySlice, options, catalog, names)) {
        const std::size_t relSentinel = sentinelBegin >= queryStart ? sentinelBegin - queryStart : 0;
        if (!inner->model.empty()) {
          for (const auto &q : inner->model.queries)
            collectFromQueryModel(inner->model, q, catalog, names, 0, result.visibleSymbols, seen,
                                  depth0Rels, result.visibleRelations, result.visibleCtes, relSentinel);
        } else if (!inner->recoveredStatements.empty()) {
          collectFromRecoveredSelect(dialect, *inner, inner->recoveredStatements.back(), catalog, names,
                                     result.visibleSymbols, seen, depth0Rels,
                                     result.visibleRelations, result.visibleCtes, relSentinel);
        }
      }
    }
  }

  if ((result.reusedPreparsedModel || result.reusedCachedCst) && result.visibleRelations.empty()) {
    auto mainCst = cst::parseSqlCstWithMainParser(dialect, patched, options, catalog, names);
    ownedComp = std::move(mainCst.compilation);
    comp = ownedComp.get();
    cstParsed = std::move(mainCst.cst);
    result.reusedPreparsedModel = false;
    result.reusedCachedCst = false;
  }
  const auto root = cstParsed.redRoot();
  const auto sentinelNode = result.reusedCachedCst && root
      ? root->deepestTokenAt(cursor > 0 ? cursor - 1 : 0)
      : findSentinelNode(root, sentinelBegin);

  if (result.visibleRelations.empty() && comp) {
    std::unordered_map<std::string, std::shared_ptr<TableDefinition>> cstCteDefs;
    collectCteDefsFromCst(dialect, options, sentinelNode, sentinelBegin, result.visibleCtes, cstCteDefs,
                          result.visibleSymbols, seen);
    collectEnclosingCstScopeFallback(dialect, *comp, sentinelNode, sentinelBegin, catalog, names,
                                     options, cstCteDefs, result, seen, depth0Rels);
  }
  result.resolvedFromAstOrCst = !result.visibleRelations.empty() || !result.visibleCtes.empty();
  result.joinHints = computeJoinHints(depth0Rels);

  const auto matchesCursor = [&](const std::shared_ptr<const cst::RedNode> &n) {
    if (!n) return false;
    if (!result.reusedCachedCst) return containsSentinel(n);
    const std::size_t probe = cursor > 0 ? cursor - 1 : 0;
    return n->fullRange().begin <= probe && probe < n->fullRange().end;
  };
  for (auto p = sentinelNode ? sentinelNode->parentNode() : nullptr; p; p = p->parentNode()) {
    switch (p->kind()) {
    case cst::SyntaxKind::QualifiedName: {
      if (result.qualifier.empty()) {
        cst::QualifiedNameView qv(p);
        const auto parts = qv.parts();
        if (parts.size() >= 2 && matchesCursor(parts.back()))
          result.qualifier = unquoteIdentifier(parts[parts.size() - 2]->toText());
      }
      break;
    }
    case cst::SyntaxKind::BinaryExpression: {
      if (result.comparisonColumn.empty()) {
        cst::BinaryExpressionView bv(p);
        const auto lhs = bv.lhs();
        const auto rhs = bv.rhs();
        if (lhs && rhs && matchesCursor(rhs) && !matchesCursor(lhs)) {
          auto [qual, col] = extractColAndQualifier(lhs);
          result.comparisonQualifier = std::move(qual);
          result.comparisonColumn = std::move(col);
        } else if (lhs && rhs && matchesCursor(lhs) && !matchesCursor(rhs)) {
          auto [qual, col] = extractColAndQualifier(rhs);
          result.comparisonQualifier = std::move(qual);
          result.comparisonColumn = std::move(col);
        }
      }
      break;
    }
    case cst::SyntaxKind::Assignment: {
      if (result.comparisonColumn.empty()) {
        cst::AssignmentView av(p);
        if (const auto lhs = av.lhs(); lhs && av.rhs() && matchesCursor(av.rhs())) {
          auto [qual, col] = extractColAndQualifier(lhs);
          result.comparisonQualifier = std::move(qual);
          result.comparisonColumn = std::move(col);
        }
      }
      break;
    }
    case cst::SyntaxKind::FunctionCall: {
      if (result.callName.empty()) {
        cst::FunctionCallView fv(p);
        if (const auto callee = fv.calleeToken())
          result.callName = unquoteIdentifier(callee->toText());
        if (const auto args = fv.argumentList()) {
          const auto ranges = args->argumentRanges();
          const std::size_t callProbe =
              result.reusedCachedCst ? (cursor > 0 ? cursor - 1 : 0) : sentinelBegin;
          for (std::size_t idx = 0; idx < ranges.size(); ++idx) {
            if (callProbe >= ranges[idx].begin && callProbe <= ranges[idx].end) {
              result.callArgIndex = idx;
              break;
            }
          }
        }
        if (result.clause == CstClauseKind::Unknown)
          result.clause = CstClauseKind::CallArgument;
      }
      break;
    }
    case cst::SyntaxKind::SelectClause:
      if (result.clause == CstClauseKind::Unknown || result.clause == CstClauseKind::CallArgument)
        result.clause = CstClauseKind::SelectList;
      break;
    case cst::SyntaxKind::JoinClause:
      if (result.clause == CstClauseKind::Unknown || result.clause == CstClauseKind::CallArgument) {
        cst::JoinClauseView jv(p);
        const auto onTok = jv.onToken();
        if (onTok && onTok->textRange().end <= sentinelBegin)
          result.clause = CstClauseKind::JoinCondition;
        else
          result.clause = CstClauseKind::FromClause;
      }
      break;
    case cst::SyntaxKind::FromClause:
      if (result.clause == CstClauseKind::Unknown || result.clause == CstClauseKind::CallArgument)
        result.clause = CstClauseKind::FromClause;
      break;
    case cst::SyntaxKind::WhereClause:
      if (result.clause == CstClauseKind::Unknown || result.clause == CstClauseKind::CallArgument)
        result.clause = CstClauseKind::WhereClause;
      break;
    case cst::SyntaxKind::GroupByClause:
      if (result.clause == CstClauseKind::Unknown || result.clause == CstClauseKind::CallArgument)
        result.clause = CstClauseKind::GroupByClause;
      break;
    case cst::SyntaxKind::HavingClause:
      if (result.clause == CstClauseKind::Unknown || result.clause == CstClauseKind::CallArgument)
        result.clause = CstClauseKind::HavingClause;
      break;
    case cst::SyntaxKind::OrderByClause:
      if (result.clause == CstClauseKind::Unknown || result.clause == CstClauseKind::CallArgument)
        result.clause = CstClauseKind::OrderByClause;
      break;
    case cst::SyntaxKind::InsertClause:
      if (result.clause == CstClauseKind::Unknown || result.clause == CstClauseKind::CallArgument)
        result.clause = CstClauseKind::InsertColumns;
      break;
    case cst::SyntaxKind::UpdateClause:
    case cst::SyntaxKind::SetClause:
      if (result.clause == CstClauseKind::Unknown || result.clause == CstClauseKind::CallArgument)
        result.clause = CstClauseKind::UpdateSet;
      break;
    case cst::SyntaxKind::BeginEndBlock:
      result.insideRoutine = true;
      if (result.clause == CstClauseKind::Unknown)
        result.clause = CstClauseKind::ProceduralBody;
      break;
    default:
      break;
    }
  }

  // Fallback token-based clause detection if error-recovery kept the sentinel outside a typed clause node.
  if (comp && (result.clause == CstClauseKind::Unknown || result.clause == CstClauseKind::FromClause ||
               result.clause == CstClauseKind::CallArgument)) {
    std::size_t pDepth = 0;
    for (auto it = comp->tokens.rbegin(); it != comp->tokens.rend(); ++it) {
      if (it->range.end > sentinelBegin || it->kind == TokenKind::Comment) continue;
      if (it->kind == TokenKind::Symbol) {
        if (it->value == ")") { ++pDepth; continue; }
        if (it->value == "(") {
          if (pDepth == 0) break;
          --pDepth;
          continue;
        }
        if (pDepth == 0 && it->value == ";") break;
        continue;
      }
      if (pDepth > 0 || it->kind != TokenKind::Word) continue;
      const std::string w = upperCopy(it->value);
      if (w == "WHERE") { if (result.clause == CstClauseKind::Unknown) result.clause = CstClauseKind::WhereClause; break; }
      if (w == "ON") { result.clause = CstClauseKind::JoinCondition; break; }
      if (w == "FROM" || w == "JOIN" || w == "USING") { if (result.clause == CstClauseKind::Unknown) result.clause = CstClauseKind::FromClause; break; }
      if (w == "SELECT") { if (result.clause == CstClauseKind::Unknown) result.clause = CstClauseKind::SelectList; break; }
      if (w == "SET") { if (result.clause == CstClauseKind::Unknown) result.clause = CstClauseKind::UpdateSet; break; }
      if (w == "HAVING") { if (result.clause == CstClauseKind::Unknown) result.clause = CstClauseKind::HavingClause; break; }
      if (w == "QUALIFY" || w == "WINDOW" || w == "LIMIT" || w == "OFFSET" || w == "FETCH" ||
          w == "RETURNING" || w == "PREWHERE" || w == "PRIOR" || w == "CONNECT" || w == "START") break;
      if (w == "BY") {
        auto prev = std::next(it);
        if (prev != comp->tokens.rend() && prev->kind == TokenKind::Word) {
          const std::string pw = upperCopy(prev->value);
          if (pw == "ORDER") { if (result.clause == CstClauseKind::Unknown) result.clause = CstClauseKind::OrderByClause; break; }
          if (pw == "GROUP") { if (result.clause == CstClauseKind::Unknown) result.clause = CstClauseKind::GroupByClause; break; }
          if (pw == "CONNECT") { if (result.clause == CstClauseKind::Unknown) result.clause = CstClauseKind::WhereClause; break; }
        }
      }
    }
  }

  if (result.comparisonColumn.empty() && comp) {
    std::vector<Token> pre;
    for (const auto &tok : comp->tokens) {
      if (tok.range.begin >= sentinelBegin) break;
      if (tok.kind != TokenKind::Comment) pre.push_back(tok);
    }
    auto assignColBefore = [&](std::size_t colIdx) {
      const auto &colTok = pre[colIdx];
      if (colTok.kind == TokenKind::Word || colTok.kind == TokenKind::Identifier) {
        result.comparisonColumn = unquoteIdentifier(colTok.value);
        if (colIdx >= 2 && pre[colIdx - 1].kind == TokenKind::Symbol &&
            pre[colIdx - 1].value == "." &&
            (pre[colIdx - 2].kind == TokenKind::Word ||
             pre[colIdx - 2].kind == TokenKind::Identifier)) {
          result.comparisonQualifier = unquoteIdentifier(pre[colIdx - 2].value);
        }
      }
    };
    if (pre.size() >= 2 && pre.back().kind == TokenKind::Symbol &&
        (pre.back().value == "=" || pre.back().value == "<>" || pre.back().value == "!=" ||
         pre.back().value == "<" || pre.back().value == "<=" ||
         pre.back().value == ">" || pre.back().value == ">=")) {
      assignColBefore(pre.size() - 2);
    } else if (pre.size() >= 3 && pre.back().kind == TokenKind::Symbol && pre.back().value == "(" &&
               pre[pre.size() - 2].kind == TokenKind::Word &&
               upperCopy(pre[pre.size() - 2].value) == "IN") {
      assignColBefore(pre.size() - 3);
    } else {
      inferInsertOrCaseTarget(pre, catalog, names, result);
    }
  }

  // Infer expected type from comparison/assignment column first, then from signature help argument.
  if (!result.comparisonColumn.empty()) {
    const std::string targetCol = foldKey(result.comparisonColumn);
    const std::string targetQual = foldKey(result.comparisonQualifier);
    for (const auto &sym : result.visibleSymbols) {
      if (foldKey(sym.name) != targetCol) continue;
      if (!targetQual.empty() && !sym.qualifier.empty() && foldKey(sym.qualifier) != targetQual) continue;
      if (sym.valueType != ValueType::Unknown || sym.typeFamily != TypeFamily::Unknown) {
        result.expectedType = sym.valueType;
        result.expectedTypeFamily = sym.typeFamily;
        break;
      }
    }
  }
  if (result.expectedType == ValueType::Unknown && result.expectedTypeFamily == TypeFamily::Unknown &&
      !result.callName.empty()) {
    const auto sh = sqlSignatureHelp(dialect, sql, cursor, catalog, names, options);
    if (!sh.signatures.empty()) {
      const auto &sig = sh.signatures[std::min(sh.activeSignature, sh.signatures.size() - 1)];
      if (!sig.parameters.empty()) {
        const auto pIdx = std::min(sh.activeParameter, sig.parameters.size() - 1);
        const std::string &pt = sig.parameters[pIdx].type;
        if (!pt.empty()) {
          result.expectedTypeFamily = inferTypeFamilyFromName(pt);
          result.expectedType = typeCategory({pt}, dialect);
        }
      }
    }
  }

  return result;
}

} // namespace quesail::sql::compiler
