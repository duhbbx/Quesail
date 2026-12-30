// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/overlay_catalog.hpp"
#include "quesail/sql/compiler/lexer_bridge.hpp"
#include "quesail/sql/simd_structural_index.hpp"
#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {
namespace {

struct TokView {
  lexer_bridge::BridgeTokenKind kind = lexer_bridge::BridgeTokenKind::Symbol;
  std::string_view raw;
  std::string unquoted;
  std::string upper;
};

std::string toLowerAscii(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (unsigned char c : s) {
    out.push_back(static_cast<char>(std::tolower(c)));
  }
  return out;
}

std::string unquoteIdentifier(std::string_view raw) {
  if (raw.size() >= 2) {
    const char f = raw.front();
    const char b = raw.back();
    if ((f == '"' && b == '"') || (f == '`' && b == '`') || (f == '[' && b == ']')) {
      return std::string(raw.substr(1, raw.size() - 2));
    }
  }
  return std::string(raw);
}

std::vector<TokView> lexNonTrivia(std::string_view stmt, DialectProfile profile) {
  const auto res = lexer_bridge::lexForClient(stmt, profile);
  std::vector<TokView> out;
  out.reserve(res.tokens.size());
  for (const auto &t : res.tokens) {
    if (t.kind == lexer_bridge::BridgeTokenKind::Comment) continue;
    TokView v;
    v.kind = t.kind;
    v.raw = stmt.substr(t.begin, t.end - t.begin);
    if (t.kind == lexer_bridge::BridgeTokenKind::Identifier) {
      v.unquoted = unquoteIdentifier(v.raw);
    } else {
      v.unquoted = std::string(v.raw);
    }
    v.upper = lexer_bridge::toAsciiUpper(v.unquoted);
    out.push_back(std::move(v));
  }
  return out;
}

bool isWord(const TokView &t, std::string_view upperWord) {
  return (t.kind == lexer_bridge::BridgeTokenKind::Word ||
          t.kind == lexer_bridge::BridgeTokenKind::Identifier) &&
         t.upper == upperWord;
}

bool isSym(const TokView &t, std::string_view sym) {
  return t.kind == lexer_bridge::BridgeTokenKind::Symbol && t.raw == sym;
}

bool isIdentLike(const TokView &t) {
  return t.kind == lexer_bridge::BridgeTokenKind::Word ||
         t.kind == lexer_bridge::BridgeTokenKind::Identifier;
}

std::size_t parseQualifiedName(const std::vector<TokView> &toks,
                               std::size_t pos,
                               std::string &dbOut,
                               std::string &schemaOut,
                               std::string &nameOut) {
  std::vector<std::string> parts;
  while (pos < toks.size() && isIdentLike(toks[pos])) {
    parts.push_back(toks[pos].unquoted);
    ++pos;
    if (pos < toks.size() && isSym(toks[pos], ".")) {
      ++pos;
      continue;
    }
    break;
  }
  if (parts.empty()) return pos;
  if (parts.size() == 1) {
    nameOut = parts[0];
  } else if (parts.size() == 2) {
    schemaOut = parts[0];
    nameOut = parts[1];
  } else {
    dbOut = parts[parts.size() - 3];
    schemaOut = parts[parts.size() - 2];
    nameOut = parts[parts.size() - 1];
  }
  return pos;
}

ValueType classifyValueType(std::string_view upperType) {
  if (upperType.find("INT") != std::string_view::npos ||
      upperType == "SERIAL" || upperType == "BIGSERIAL" ||
      upperType == "SMALLSERIAL" || upperType == "YEAR") {
    return ValueType::Integer;
  }
  if (upperType.find("DECIMAL") != std::string_view::npos ||
      upperType.find("NUMERIC") != std::string_view::npos ||
      upperType.find("NUMBER") != std::string_view::npos ||
      upperType.find("FLOAT") != std::string_view::npos ||
      upperType.find("DOUBLE") != std::string_view::npos ||
      upperType.find("REAL") != std::string_view::npos) {
    return ValueType::Decimal;
  }
  if (upperType.find("BOOL") != std::string_view::npos || upperType == "BIT") {
    return ValueType::Boolean;
  }
  if (upperType.find("BLOB") != std::string_view::npos ||
      upperType.find("BYTEA") != std::string_view::npos ||
      upperType.find("BINARY") != std::string_view::npos) {
    return ValueType::Binary;
  }
  if (upperType.find("CHAR") != std::string_view::npos ||
      upperType.find("TEXT") != std::string_view::npos ||
      upperType.find("CLOB") != std::string_view::npos ||
      upperType.find("JSON") != std::string_view::npos ||
      upperType.find("UUID") != std::string_view::npos ||
      upperType.find("DATE") != std::string_view::npos ||
      upperType.find("TIME") != std::string_view::npos ||
      upperType.find("VARIANT") != std::string_view::npos) {
    return ValueType::String;
  }
  return ValueType::Unknown;
}

std::shared_ptr<SqlType> buildSqlType(ValueType vt, bool nonNull) {
  auto st = std::make_shared<SqlType>();
  st->nullability = nonNull ? Nullability::NotNull : Nullability::Nullable;
  switch (vt) {
  case ValueType::Integer:
    st->family = TypeFamily::Integer;
    st->bits = 64;
    break;
  case ValueType::Decimal:
    st->family = TypeFamily::Decimal;
    break;
  case ValueType::Boolean:
    st->family = TypeFamily::Boolean;
    break;
  case ValueType::Binary:
    st->family = TypeFamily::Binary;
    break;
  case ValueType::String:
    st->family = TypeFamily::VarCharacter;
    break;
  case ValueType::Null:
  case ValueType::Unknown:
    st->family = TypeFamily::Unknown;
    break;
  }
  return st;
}

std::vector<std::string> parseParenIdentList(const std::vector<TokView> &toks,
                                             std::size_t &pos) {
  std::vector<std::string> cols;
  if (pos >= toks.size() || !isSym(toks[pos], "(")) return cols;
  ++pos;
  while (pos < toks.size() && !isSym(toks[pos], ")")) {
    if (isIdentLike(toks[pos])) {
      cols.push_back(toks[pos].unquoted);
    }
    ++pos;
    if (pos < toks.size() && isSym(toks[pos], ",")) ++pos;
  }
  if (pos < toks.size() && isSym(toks[pos], ")")) ++pos;
  return cols;
}

std::vector<std::vector<TokView>> splitTopLevelCommas(const std::vector<TokView> &toks,
                                                      std::size_t openIdx,
                                                      std::size_t closeIdx) {
  std::vector<std::vector<TokView>> items;
  std::vector<TokView> current;
  int depth = 0;
  for (std::size_t i = openIdx + 1; i < closeIdx; ++i) {
    if (isSym(toks[i], "(")) {
      ++depth;
      current.push_back(toks[i]);
    } else if (isSym(toks[i], ")")) {
      if (depth > 0) --depth;
      current.push_back(toks[i]);
    } else if (depth == 0 && isSym(toks[i], ",")) {
      if (!current.empty()) {
        items.push_back(std::move(current));
        current.clear();
      }
    } else {
      current.push_back(toks[i]);
    }
  }
  if (!current.empty()) items.push_back(std::move(current));
  return items;
}

bool findMatchingCloseParen(const std::vector<TokView> &toks,
                            std::size_t openIdx,
                            std::size_t &closeOut) {
  int depth = 0;
  for (std::size_t i = openIdx; i < toks.size(); ++i) {
    if (isSym(toks[i], "(")) {
      ++depth;
    } else if (isSym(toks[i], ")")) {
      --depth;
      if (depth == 0) {
        closeOut = i;
        return true;
      }
    }
  }
  return false;
}

ColumnDefinition parseColumnSpec(const std::vector<TokView> &part,
                                 TableDefinition &table) {
  ColumnDefinition col;
  if (part.empty()) return col;
  col.name = part[0].unquoted;
  if (part.size() >= 2) {
    col.type = classifyValueType(part[1].upper);
  }
  bool notNull = false;
  bool isPk = false;
  bool isUnique = false;
  for (std::size_t i = 1; i < part.size(); ++i) {
    if (isWord(part[i], "NOT") && i + 1 < part.size() && isWord(part[i + 1], "NULL")) {
      notNull = true;
      ++i;
    } else if (isWord(part[i], "PRIMARY") && i + 1 < part.size() &&
               isWord(part[i + 1], "KEY")) {
      isPk = true;
      notNull = true;
      ++i;
    } else if (isWord(part[i], "UNIQUE")) {
      isUnique = true;
    } else if (isWord(part[i], "REFERENCES") && i + 1 < part.size()) {
      ForeignKeyDefinition fk;
      fk.columns.push_back(col.name);
      std::size_t rpos = parseQualifiedName(part, i + 1, fk.refDatabase, fk.refSchema, fk.refTable);
      if (rpos < part.size() && isSym(part[rpos], "(")) {
        fk.refColumns = parseParenIdentList(part, rpos);
      }
      if (!fk.refTable.empty()) {
        table.foreignKeys.push_back(std::move(fk));
      }
      i = (rpos > i) ? (rpos - 1) : i;
    }
  }
  col.nonNullKnown = notNull;
  col.sqlType = buildSqlType(col.type, notNull);
  if (isPk) {
    table.primaryKeyKnown = true;
    table.primaryKey.push_back(col.name);
  }
  if (isUnique) {
    table.strictUniqueKeys.push_back({col.name});
  }
  return col;
}

std::vector<ColumnDefinition> extractSelectProjectionColumns(const std::vector<TokView> &toks,
                                                             std::size_t selectPos) {
  std::vector<ColumnDefinition> cols;
  if (selectPos >= toks.size() || !isWord(toks[selectPos], "SELECT")) return cols;
  std::size_t i = selectPos + 1;
  if (i < toks.size() && (isWord(toks[i], "DISTINCT") || isWord(toks[i], "ALL"))) ++i;
  int depth = 0;
  std::vector<TokView> expr;
  auto flushExpr = [&]() {
    if (expr.empty()) return;
    std::string alias;
    for (std::size_t k = 0; k < expr.size(); ++k) {
      if (isWord(expr[k], "AS") && k + 1 < expr.size() && isIdentLike(expr[k + 1])) {
        alias = expr[k + 1].unquoted;
      }
    }
    if (alias.empty()) {
      const auto &last = expr.back();
      if (isIdentLike(last)) {
        alias = last.unquoted;
      }
    }
    if (!alias.empty() && alias != "*") {
      ColumnDefinition cd;
      cd.name = alias;
      cd.type = ValueType::Unknown;
      cd.sqlType = buildSqlType(ValueType::Unknown, false);
      cols.push_back(std::move(cd));
    }
    expr.clear();
  };
  for (; i < toks.size(); ++i) {
    if (isSym(toks[i], "(")) {
      ++depth;
      expr.push_back(toks[i]);
    } else if (isSym(toks[i], ")")) {
      if (depth > 0) --depth;
      expr.push_back(toks[i]);
    } else if (depth == 0 && isWord(toks[i], "FROM")) {
      break;
    } else if (depth == 0 && isSym(toks[i], ";")) {
      break;
    } else if (depth == 0 && isSym(toks[i], ",")) {
      flushExpr();
    } else {
      expr.push_back(toks[i]);
    }
  }
  flushExpr();
  return cols;
}

} // namespace

OverlayCatalog::OverlayCatalog(const CatalogSnapshot *base, DialectProfile profile)
    : base_(base), profile_(profile) {}

std::string OverlayCatalog::normalizeKey(std::string_view name) const {
  return toLowerAscii(name);
}

bool OverlayCatalog::isDropped(std::string_view tableName) const {
  return tombstones_.count(normalizeKey(tableName)) > 0;
}

std::optional<TableDefinition> OverlayCatalog::lookupBase(const NameResolutionContext &ctx,
                                                          std::string_view tableName) const {
  if (!base_) return std::nullopt;
  return base_->findTable(ctx, {std::string(tableName)});
}

TableDefinition &OverlayCatalog::ensureMutableOverlayTable(const std::string &key,
                                                           const std::string &rawName,
                                                           const std::string &schemaName,
                                                           const std::string &dbName) {
  auto it = overlayTables_.find(key);
  if (it != overlayTables_.end()) return it->second;
  NameResolutionContext ctx;
  ctx.dialect = profile_.dialect;
  ctx.schema = schemaName;
  ctx.database = dbName;
  if (auto baseTbl = lookupBase(ctx, rawName)) {
    auto [ins, ok] = overlayTables_.emplace(key, *baseTbl);
    (void)ok;
    return ins->second;
  }
  TableDefinition td;
  td.database = dbName;
  td.schema = schemaName;
  td.name = rawName;
  td.kind = ObjectKind::Table;
  td.complete = true;
  auto [ins, ok] = overlayTables_.emplace(key, std::move(td));
  (void)ok;
  return ins->second;
}

std::vector<OverlayMutationRecord> OverlayCatalog::applyScript(std::string_view sql,
                                                               std::size_t upToByteOffset) {
  std::vector<OverlayMutationRecord> applied;
  const auto spans = simd::splitStatementsFast(sql, profile_.dialect);
  for (std::size_t sIdx = 0; sIdx < spans.size(); ++sIdx) {
    const auto &sp = spans[sIdx];
    if (upToByteOffset != std::string_view::npos && sp.begin >= upToByteOffset) {
      break;
    }
    const std::string_view stmt = sql.substr(sp.begin, sp.end - sp.begin);
    const auto toks = lexNonTrivia(stmt, profile_);
    if (toks.size() < 3) continue;

    std::size_t pos = 0;
    if (isWord(toks[pos], "CREATE")) {
      ++pos;
      if (pos + 1 < toks.size() && isWord(toks[pos], "OR") && isWord(toks[pos + 1], "REPLACE")) {
        pos += 2;
      }
      if (pos < toks.size() && (isWord(toks[pos], "TEMP") || isWord(toks[pos], "TEMPORARY") ||
                                isWord(toks[pos], "GLOBAL") || isWord(toks[pos], "LOCAL") ||
                                isWord(toks[pos], "UNLOGGED"))) {
        ++pos;
      }
      if (pos < toks.size() && isWord(toks[pos], "TABLE")) {
        ++pos;
        if (pos + 2 < toks.size() && isWord(toks[pos], "IF") && isWord(toks[pos + 1], "NOT") &&
            isWord(toks[pos + 2], "EXISTS")) {
          pos += 3;
        }
        std::string db, schema, name;
        pos = parseQualifiedName(toks, pos, db, schema, name);
        if (name.empty()) continue;
        std::size_t closeIdx = 0;
        if (pos < toks.size() && isSym(toks[pos], "(") &&
            findMatchingCloseParen(toks, pos, closeIdx)) {
          TableDefinition td;
          td.database = db;
          td.schema = schema;
          td.name = name;
          td.kind = ObjectKind::Table;
          td.complete = true;
          td.primaryKeyKnown = true;
          const auto items = splitTopLevelCommas(toks, pos, closeIdx);
          for (const auto &part : items) {
            if (part.empty()) continue;
            std::size_t p = 0;
            if (isWord(part[p], "CONSTRAINT") && p + 2 < part.size()) {
              p += 2;
            }
            if (p < part.size() && isWord(part[p], "PRIMARY") && p + 1 < part.size() &&
                isWord(part[p + 1], "KEY")) {
              p += 2;
              auto pkCols = parseParenIdentList(part, p);
              td.primaryKey.insert(td.primaryKey.end(), pkCols.begin(), pkCols.end());
              continue;
            }
            if (p < part.size() && isWord(part[p], "UNIQUE")) {
              ++p;
              if (p < part.size() && (isWord(part[p], "KEY") || isWord(part[p], "INDEX"))) {
                ++p;
                if (p < part.size() && isIdentLike(part[p])) ++p;
              }
              auto uqCols = parseParenIdentList(part, p);
              if (!uqCols.empty()) td.strictUniqueKeys.push_back(std::move(uqCols));
              continue;
            }
            if (p < part.size() && isWord(part[p], "FOREIGN") && p + 1 < part.size() &&
                isWord(part[p + 1], "KEY")) {
              p += 2;
              ForeignKeyDefinition fk;
              fk.columns = parseParenIdentList(part, p);
              if (p < part.size() && isWord(part[p], "REFERENCES")) {
                p = parseQualifiedName(part, p + 1, fk.refDatabase, fk.refSchema, fk.refTable);
                fk.refColumns = parseParenIdentList(part, p);
                if (!fk.columns.empty() && !fk.refTable.empty()) {
                  td.foreignKeys.push_back(std::move(fk));
                }
              }
              continue;
            }
            if (p < part.size() && (isWord(part[p], "CHECK") || isWord(part[p], "INDEX") ||
                                    isWord(part[p], "KEY"))) {
              continue;
            }
            if (isIdentLike(part[0])) {
              td.columns.push_back(parseColumnSpec(part, td));
            }
          }
          // Mark PK columns nonNullKnown.
          for (const auto &pkName : td.primaryKey) {
            for (auto &c : td.columns) {
              if (columnNameEquals(c.name, pkName)) {
                c.nonNullKnown = true;
                if (c.sqlType) {
                  auto copy = std::make_shared<SqlType>(*c.sqlType);
                  copy->nullability = Nullability::NotNull;
                  c.sqlType = std::move(copy);
                }
              }
            }
          }
          const std::string key = normalizeKey(name);
          tombstones_.erase(key);
          const std::string detail = std::to_string(td.columns.size()) + " columns";
          overlayTables_[key] = std::move(td);
          OverlayMutationRecord rec{OverlayMutationRecord::Kind::CreateTable, name, detail, sIdx};
          mutations_.push_back(rec);
          applied.push_back(std::move(rec));
        }
      } else if (pos < toks.size() && isWord(toks[pos], "VIEW")) {
        ++pos;
        std::string db, schema, name;
        pos = parseQualifiedName(toks, pos, db, schema, name);
        if (name.empty()) continue;
        TableDefinition vd;
        vd.database = db;
        vd.schema = schema;
        vd.name = name;
        vd.kind = ObjectKind::View;
        vd.complete = true;
        std::vector<std::string> explicitCols;
        if (pos < toks.size() && isSym(toks[pos], "(")) {
          explicitCols = parseParenIdentList(toks, pos);
        }
        if (!explicitCols.empty()) {
          for (const auto &cn : explicitCols) {
            ColumnDefinition cd;
            cd.name = cn;
            cd.sqlType = buildSqlType(ValueType::Unknown, false);
            vd.columns.push_back(std::move(cd));
          }
        } else {
          for (std::size_t k = pos; k < toks.size(); ++k) {
            if (isWord(toks[k], "AS") && k + 1 < toks.size() && isWord(toks[k + 1], "SELECT")) {
              vd.columns = extractSelectProjectionColumns(toks, k + 1);
              break;
            }
          }
        }
        const std::string key = normalizeKey(name);
        tombstones_.erase(key);
        const std::string detail = std::to_string(vd.columns.size()) + " view columns";
        overlayTables_[key] = std::move(vd);
        OverlayMutationRecord rec{OverlayMutationRecord::Kind::CreateView, name, detail, sIdx};
        mutations_.push_back(rec);
        applied.push_back(std::move(rec));
      }
      continue;
    }

    if (isWord(toks[pos], "ALTER") && pos + 1 < toks.size() && isWord(toks[pos + 1], "TABLE")) {
      pos += 2;
      if (pos + 1 < toks.size() && isWord(toks[pos], "IF") && isWord(toks[pos + 1], "EXISTS")) {
        pos += 2;
      }
      std::string db, schema, name;
      pos = parseQualifiedName(toks, pos, db, schema, name);
      if (name.empty() || pos >= toks.size()) continue;
      const std::string key = normalizeKey(name);

      if (isWord(toks[pos], "ADD")) {
        ++pos;
        if (pos < toks.size() && isWord(toks[pos], "COLUMN")) ++pos;
        if (pos + 2 < toks.size() && isWord(toks[pos], "IF") && isWord(toks[pos + 1], "NOT") &&
            isWord(toks[pos + 2], "EXISTS")) {
          pos += 3;
        }
        if (pos < toks.size() && isIdentLike(toks[pos])) {
          std::vector<TokView> spec(toks.begin() + static_cast<std::ptrdiff_t>(pos), toks.end());
          TableDefinition &td = ensureMutableOverlayTable(key, name, schema, db);
          tombstones_.erase(key);
          ColumnDefinition col = parseColumnSpec(spec, td);
          const std::string colName = col.name;
          auto existing = std::find_if(td.columns.begin(), td.columns.end(),
                                       [&](const ColumnDefinition &c) {
                                         return columnNameEquals(c.name, colName);
                                       });
          if (existing == td.columns.end()) {
            td.columns.push_back(std::move(col));
          } else {
            *existing = std::move(col);
          }
          OverlayMutationRecord rec{OverlayMutationRecord::Kind::AlterAddColumn, name, colName, sIdx};
          mutations_.push_back(rec);
          applied.push_back(std::move(rec));
        }
      } else if (isWord(toks[pos], "DROP")) {
        ++pos;
        if (pos < toks.size() && isWord(toks[pos], "COLUMN")) ++pos;
        if (pos + 1 < toks.size() && isWord(toks[pos], "IF") && isWord(toks[pos + 1], "EXISTS")) {
          pos += 2;
        }
        if (pos < toks.size() && isIdentLike(toks[pos])) {
          const std::string colName = toks[pos].unquoted;
          TableDefinition &td = ensureMutableOverlayTable(key, name, schema, db);
          td.columns.erase(
              std::remove_if(td.columns.begin(), td.columns.end(),
                             [&](const ColumnDefinition &c) {
                               return columnNameEquals(c.name, colName);
                             }),
              td.columns.end());
          OverlayMutationRecord rec{OverlayMutationRecord::Kind::AlterDropColumn, name, colName, sIdx};
          mutations_.push_back(rec);
          applied.push_back(std::move(rec));
        }
      } else if (isWord(toks[pos], "RENAME")) {
        ++pos;
        if (pos < toks.size() && isWord(toks[pos], "COLUMN")) ++pos;
        if (pos + 2 < toks.size() && isIdentLike(toks[pos]) &&
            isWord(toks[pos + 1], "TO") && isIdentLike(toks[pos + 2])) {
          const std::string oldCol = toks[pos].unquoted;
          const std::string newCol = toks[pos + 2].unquoted;
          TableDefinition &td = ensureMutableOverlayTable(key, name, schema, db);
          for (auto &c : td.columns) {
            if (columnNameEquals(c.name, oldCol)) {
              c.name = newCol;
              break;
            }
          }
          for (auto &pk : td.primaryKey) {
            if (columnNameEquals(pk, oldCol)) pk = newCol;
          }
          OverlayMutationRecord rec{OverlayMutationRecord::Kind::AlterRenameColumn, name,
                                    oldCol + " -> " + newCol, sIdx};
          mutations_.push_back(rec);
          applied.push_back(std::move(rec));
        }
      }
      continue;
    }

    if (isWord(toks[pos], "DROP") && pos + 1 < toks.size()) {
      const bool isTable = isWord(toks[pos + 1], "TABLE");
      const bool isView = isWord(toks[pos + 1], "VIEW");
      if (isTable || isView) {
        pos += 2;
        if (pos + 1 < toks.size() && isWord(toks[pos], "IF") && isWord(toks[pos + 1], "EXISTS")) {
          pos += 2;
        }
        std::string db, schema, name;
        parseQualifiedName(toks, pos, db, schema, name);
        if (!name.empty()) {
          const std::string key = normalizeKey(name);
          overlayTables_.erase(key);
          tombstones_.insert(key);
          OverlayMutationRecord rec{isTable ? OverlayMutationRecord::Kind::DropTable
                                            : OverlayMutationRecord::Kind::DropView,
                                    name, isTable ? "dropped table" : "dropped view", sIdx};
          mutations_.push_back(rec);
          applied.push_back(std::move(rec));
        }
      }
    }
  }
  return applied;
}

std::optional<TableDefinition> OverlayCatalog::findTable(const NameResolutionContext &ctx,
                                                         const std::vector<std::string> &name) const {
  if (name.empty()) return std::nullopt;
  const std::string key = normalizeKey(name.back());
  if (tombstones_.count(key) > 0) {
    return std::nullopt;
  }
  auto it = overlayTables_.find(key);
  if (it != overlayTables_.end()) {
    return it->second;
  }
  if (base_) {
    return base_->findTable(ctx, name);
  }
  return std::nullopt;
}

std::vector<TableDefinition> OverlayCatalog::listRelations(const NameResolutionContext &ctx,
                                                           std::size_t limit) const {
  std::vector<TableDefinition> out;
  std::set<std::string> seen;
  for (const auto &kv : overlayTables_) {
    if (out.size() >= limit) return out;
    out.push_back(kv.second);
    seen.insert(kv.first);
  }
  if (base_ && out.size() < limit) {
    for (const auto &tbl : base_->listRelations(ctx, limit)) {
      const std::string key = normalizeKey(tbl.name);
      if (tombstones_.count(key) > 0 || seen.count(key) > 0) continue;
      out.push_back(tbl);
      if (out.size() >= limit) break;
    }
  }
  return out;
}

std::vector<TableDefinition> OverlayCatalog::matchingRelations(const NameResolutionContext &ctx,
                                                               std::size_t limit,
                                                               const RelationNameFilter &filter) const {
  std::vector<TableDefinition> out;
  std::set<std::string> seen;
  for (const auto &kv : overlayTables_) {
    if (out.size() >= limit) return out;
    if (!filter || filter(kv.second.database, kv.second.schema, kv.second.name, kv.second.kind)) {
      out.push_back(kv.second);
      seen.insert(kv.first);
    }
  }
  if (base_ && out.size() < limit) {
    for (const auto &tbl : base_->matchingRelations(ctx, limit, filter)) {
      const std::string key = normalizeKey(tbl.name);
      if (tombstones_.count(key) > 0 || seen.count(key) > 0) continue;
      out.push_back(tbl);
      if (out.size() >= limit) break;
    }
  }
  return out;
}

bool OverlayCatalog::tableLookupComplete(const NameResolutionContext &ctx,
                                         const std::vector<std::string> &name) const {
  if (name.empty()) return true;
  const std::string key = normalizeKey(name.back());
  if (tombstones_.count(key) > 0 || overlayTables_.count(key) > 0) {
    return true;
  }
  return base_ ? base_->tableLookupComplete(ctx, name) : true;
}

bool OverlayCatalog::relationNameEquals(std::string_view a, std::string_view b) const {
  return lexer_bridge::iequalsAscii(a, b);
}

bool OverlayCatalog::columnNameEquals(std::string_view a, std::string_view b) const {
  return lexer_bridge::iequalsAscii(a, b);
}

} // namespace quesail::sql::compiler
