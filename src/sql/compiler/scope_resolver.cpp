#include "quesail/sql/compiler/scope_resolver.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/signature_help.hpp"
#include "quesail/sql/cst/parser_events.hpp"
#include "quesail/sql/cst/typed_nodes.hpp"
#include "conversion_internal.hpp"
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
  text = trimCopy(text);
  if (text.size() >= 2) {
    const char a = text.front();
    const char b = text.back();
    if ((a == '"' && b == '"') || (a == '`' && b == '`') || (a == '[' && b == ']'))
      return std::string(text.substr(1, text.size() - 2));
  }
  return std::string(text);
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
  std::set<std::string> seen;
  for (const auto &sym : rc.ast.symbols) {
    if (sym.name.empty() || sym.name == kSentinel)
      continue;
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
                           std::vector<std::pair<std::string, std::shared_ptr<const TableDefinition>>> &depth0Rels) {
  auto pushUnique = [&](ScopeEntry e) {
    const std::string key = foldKey(e.qualifier) + "." + foldKey(e.name) + "#" +
                            std::to_string(static_cast<int>(e.kind)) + "#" + std::to_string(e.depth);
    if (seen.insert(key).second)
      out.push_back(std::move(e));
  };

  for (const auto &cte : stmt.ctes) {
    if (cte.name.empty() || cte.name == kSentinel) continue;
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
    if (!alias.empty()) {
      ScopeEntry te;
      te.name = alias;
      te.kind = ScopeSymbolKind::TableAlias;
      te.depth = depth;
      te.declaration = tbl.sourceNameOrigin;
      pushUnique(std::move(te));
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
                                std::vector<std::pair<std::string, std::shared_ptr<const TableDefinition>>> &depth0Rels) {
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
  if (node->isToken())
    return node->token && node->token->value == kSentinel;
  for (const auto &ch : node->children())
    if (containsSentinel(ch)) return true;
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
                                              LanguageOptions options) {
  CompletionCstContext result;
  std::size_t sentinelBegin = 0, sentinelEnd = 0;
  const std::string patched = injectSentinelAtCursor(sql, cursor, sentinelBegin, sentinelEnd);

  std::set<std::string> seen;
  std::vector<std::pair<std::string, std::shared_ptr<const TableDefinition>>> depth0Rels;
  appendRoutineSymbols(dialect, sql, cursor, catalog, names, options, result.visibleSymbols, result.insideRoutine);
  for (const auto &sym : result.visibleSymbols)
    seen.insert(foldKey(sym.qualifier) + "." + foldKey(sym.name) + "#" +
                std::to_string(static_cast<int>(sym.kind)) + "#" + std::to_string(sym.depth));

  const auto mainCst = cst::parseSqlCstWithMainParser(dialect, patched, options, catalog, names);
  const auto *comp = mainCst.compilation.get();
  const auto &cstParsed = mainCst.cst;
  if (comp && !comp->model.empty()) {
    const ModelStatement *enclosing = nullptr;
    std::size_t bestSpan = std::size_t(-1);
    for (const auto &q : comp->model.queries) {
      if (q.origin.begin <= sentinelBegin && sentinelBegin <= q.origin.end) {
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
      collectFromQueryModel(comp->model, *cur, catalog, names, depth++, result.visibleSymbols, seen, depth0Rels);
      if (!cur->scope.parent || *cur->scope.parent == 0 || *cur->scope.parent > comp->model.queries.size())
        break;
      cur = &comp->model.queries[*cur->scope.parent - 1];
    }
  } else if (comp && !comp->recoveredStatements.empty()) {
    const SelectStatement *best = nullptr;
    std::size_t bestSpan = std::size_t(-1);
    for (const auto &s : comp->recoveredStatements) {
      if (s.range.begin <= sentinelBegin && (s.range.end == 0 || sentinelBegin <= s.range.end)) {
        const std::size_t span = s.range.end >= s.range.begin ? s.range.end - s.range.begin : std::size_t(-1);
        if (span < bestSpan) {
          bestSpan = span;
          best = &s;
        }
      }
    }
    if (!best) best = &comp->recoveredStatements.back();
    if (best) collectFromRecoveredSelect(dialect, *comp, *best, catalog, names, result.visibleSymbols, seen, depth0Rels);
  }

  // If the cursor is inside a procedural query whose SQL body failed top-level parse because
  // of CREATE PROCEDURE wrapper tokens, also parse the extracted inner SQL query slice around cursor.
  if (depth0Rels.empty() && result.insideRoutine) {
    const std::string up = upperCopy(patched.substr(0, sentinelBegin));
    const std::size_t selPos = up.rfind("SELECT ");
    const std::size_t updPos = up.rfind("UPDATE ");
    const std::size_t delPos = up.rfind("DELETE ");
    std::size_t queryStart = std::string::npos;
    for (const std::size_t pos : {selPos, updPos, delPos}) {
      if (pos != std::string::npos && (queryStart == std::string::npos || pos > queryStart))
        queryStart = pos;
    }
    if (queryStart != std::string::npos) {
      const std::string querySlice = patched.substr(queryStart);
      if (auto inner = compile(dialect, querySlice, options, catalog, names)) {
        if (!inner->model.empty()) {
          for (const auto &q : inner->model.queries)
            collectFromQueryModel(inner->model, q, catalog, names, 0, result.visibleSymbols, seen, depth0Rels);
        } else if (!inner->recoveredStatements.empty()) {
          collectFromRecoveredSelect(dialect, *inner, inner->recoveredStatements.back(), catalog, names,
                                     result.visibleSymbols, seen, depth0Rels);
        }
      }
    }
  }

  result.joinHints = computeJoinHints(depth0Rels);

  const auto root = cstParsed.redRoot();
  const auto sentinelNode = findSentinelNode(root, sentinelBegin);
  for (auto p = sentinelNode ? sentinelNode->parentNode() : nullptr; p; p = p->parentNode()) {
    switch (p->kind()) {
    case cst::SyntaxKind::QualifiedName: {
      if (result.qualifier.empty()) {
        cst::QualifiedNameView qv(p);
        const auto parts = qv.parts();
        if (parts.size() >= 2 && containsSentinel(parts.back()))
          result.qualifier = unquoteIdentifier(parts[parts.size() - 2]->toText());
      }
      break;
    }
    case cst::SyntaxKind::BinaryExpression: {
      if (result.comparisonColumn.empty()) {
        cst::BinaryExpressionView bv(p);
        const auto lhs = bv.lhs();
        const auto rhs = bv.rhs();
        if (lhs && rhs && containsSentinel(rhs) && !containsSentinel(lhs)) {
          auto [qual, col] = extractColAndQualifier(lhs);
          result.comparisonQualifier = std::move(qual);
          result.comparisonColumn = std::move(col);
        } else if (lhs && rhs && containsSentinel(lhs) && !containsSentinel(rhs)) {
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
        if (const auto lhs = av.lhs(); lhs && av.rhs() && containsSentinel(av.rhs())) {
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
          for (std::size_t idx = 0; idx < ranges.size(); ++idx) {
            if (sentinelBegin >= ranges[idx].begin && sentinelBegin <= ranges[idx].end) {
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
  if (result.clause == CstClauseKind::Unknown && comp) {
    for (auto it = comp->tokens.rbegin(); it != comp->tokens.rend(); ++it) {
      if (it->range.end > sentinelBegin || it->kind != TokenKind::Word) continue;
      const std::string w = upperCopy(it->value);
      if (w == "WHERE") { result.clause = CstClauseKind::WhereClause; break; }
      if (w == "ON") { result.clause = CstClauseKind::JoinCondition; break; }
      if (w == "FROM" || w == "JOIN") { result.clause = CstClauseKind::FromClause; break; }
      if (w == "SELECT") { result.clause = CstClauseKind::SelectList; break; }
      if (w == "SET") { result.clause = CstClauseKind::UpdateSet; break; }
      if (w == "HAVING") { result.clause = CstClauseKind::HavingClause; break; }
      if (w == "BY") {
        auto prev = std::next(it);
        if (prev != comp->tokens.rend() && prev->kind == TokenKind::Word) {
          const std::string pw = upperCopy(prev->value);
          if (pw == "ORDER") { result.clause = CstClauseKind::OrderByClause; break; }
          if (pw == "GROUP") { result.clause = CstClauseKind::GroupByClause; break; }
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
    if (pre.size() >= 2 && pre.back().kind == TokenKind::Symbol &&
        (pre.back().value == "=" || pre.back().value == "<>" || pre.back().value == "!=" ||
         pre.back().value == "<" || pre.back().value == "<=" ||
         pre.back().value == ">" || pre.back().value == ">=")) {
      const auto &colTok = pre[pre.size() - 2];
      if (colTok.kind == TokenKind::Word || colTok.kind == TokenKind::Identifier) {
        result.comparisonColumn = unquoteIdentifier(colTok.value);
        if (pre.size() >= 4 && pre[pre.size() - 3].kind == TokenKind::Symbol &&
            pre[pre.size() - 3].value == "." &&
            (pre[pre.size() - 4].kind == TokenKind::Word ||
             pre[pre.size() - 4].kind == TokenKind::Identifier)) {
          result.comparisonQualifier = unquoteIdentifier(pre[pre.size() - 4].value);
        }
      }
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
