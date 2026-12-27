// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/optimizer/query_graph_catalog.hpp"
#include <algorithm>
#include <cctype>
#include <unordered_set>
#include <variant>
#include <vector>

namespace quesail::sql::optimizer {
namespace {

constexpr std::size_t kMaxTrackedRelations = 4096;
constexpr std::size_t kMaxTrackedRoutines = 4096;
constexpr std::uint64_t kFnvOffset = 14695981039346656037ULL;
constexpr std::uint64_t kFnvPrime = 1099511628211ULL;

inline void hashByte(std::uint64_t &h, unsigned char b) noexcept {
  h ^= b;
  h *= kFnvPrime;
}

inline void hashBool(std::uint64_t &h, bool v) noexcept {
  hashByte(h, v ? 1U : 0U);
}

inline void hashU64(std::uint64_t &h, std::uint64_t v) noexcept {
  for (int i = 0; i < 8; ++i) {
    hashByte(h, static_cast<unsigned char>((v >> (i * 8)) & 0xffU));
  }
}

inline void hashInt(std::uint64_t &h, int v) noexcept {
  hashU64(h, static_cast<std::uint64_t>(static_cast<std::uint32_t>(v)));
}

inline void hashStr(std::uint64_t &h, std::string_view s) noexcept {
  hashU64(h, s.size());
  for (unsigned char c : s) {
    hashByte(h, c);
  }
  hashByte(h, 0x1f);
}

template <typename T>
inline void hashOptInt(std::uint64_t &h, const std::optional<T> &opt) noexcept {
  hashBool(h, opt.has_value());
  if (opt.has_value()) {
    hashU64(h, static_cast<std::uint64_t>(*opt));
  }
}

inline void hashOptBool(std::uint64_t &h, const std::optional<bool> &opt) noexcept {
  hashBool(h, opt.has_value());
  if (opt.has_value()) {
    hashBool(h, *opt);
  }
}

void hashStrVec(std::uint64_t &h, const std::vector<std::string> &vec) noexcept {
  hashU64(h, vec.size());
  for (const auto &s : vec) {
    hashStr(h, s);
  }
}

void hashSqlType(std::uint64_t &h, const compiler::SqlType &st) noexcept {
  hashU64(h, static_cast<std::uint64_t>(st.family));
  hashU64(h, static_cast<std::uint64_t>(st.nullability));
  hashOptInt(h, st.precision);
  hashOptInt(h, st.scale);
  hashOptInt(h, st.bits);
  hashOptInt(h, st.length);
  hashOptBool(h, st.unsignedInteger);
  hashOptBool(h, st.nationalCharacter);
  hashU64(h, static_cast<std::uint64_t>(st.timeZone));
  hashU64(h, static_cast<std::uint64_t>(st.lengthUnit));
  hashInt(h, st.arrayDimensions);
  hashStrVec(h, st.opaqueName);
  hashStrVec(h, st.opaqueArguments);
  hashStr(h, st.flavor);
}

std::string toLowerAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (unsigned char ch : input) {
    out.push_back(static_cast<char>(std::tolower(ch)));
  }
  return out;
}

std::string toUpperAscii(std::string_view input) {
  std::string out;
  out.reserve(input.size());
  for (unsigned char ch : input) {
    out.push_back(static_cast<char>(std::toupper(ch)));
  }
  return out;
}

std::string unquoteSegment(std::string_view seg) {
  while (!seg.empty() && std::isspace(static_cast<unsigned char>(seg.front()))) {
    seg.remove_prefix(1);
  }
  while (!seg.empty() && std::isspace(static_cast<unsigned char>(seg.back()))) {
    seg.remove_suffix(1);
  }
  if (seg.size() >= 2 &&
      ((seg.front() == '"' && seg.back() == '"') ||
       (seg.front() == '`' && seg.back() == '`') ||
       (seg.front() == '[' && seg.back() == ']'))) {
    seg = seg.substr(1, seg.size() - 2);
  }
  return toLowerAscii(seg);
}

std::vector<std::string> buildLookupKeysFromParts(const std::string &db,
                                                  const std::string &schema,
                                                  const std::string &pkg,
                                                  const std::string &name) {
  std::vector<std::string> keys;
  const std::string dbL = toLowerAscii(db);
  const std::string schemaL = toLowerAscii(schema);
  const std::string pkgL = toLowerAscii(pkg);
  const std::string nameL = toLowerAscii(name);
  if (nameL.empty()) return keys;

  auto pushUnique = [&](std::string k) {
    if (k.empty()) return;
    if (std::find(keys.begin(), keys.end(), k) == keys.end()) {
      keys.push_back(std::move(k));
    }
  };

  pushUnique(nameL);
  if (!pkgL.empty()) {
    pushUnique(pkgL + "." + nameL);
    if (!schemaL.empty()) {
      pushUnique(schemaL + "." + pkgL + "." + nameL);
      if (!dbL.empty()) {
        pushUnique(dbL + "." + schemaL + "." + pkgL + "." + nameL);
      }
    }
  } else {
    if (!schemaL.empty()) {
      pushUnique(schemaL + "." + nameL);
      if (!dbL.empty()) {
        pushUnique(dbL + "." + schemaL + "." + nameL);
      }
    }
    if (!dbL.empty() && (schemaL.empty() || schemaL != dbL)) {
      pushUnique(dbL + "." + nameL);
    }
  }
  return keys;
}

std::string canonicalTableKey(const compiler::TableDefinition &t) {
  return toLowerAscii(t.database) + "\x1f" + toLowerAscii(t.schema) + "\x1f" +
         toLowerAscii(t.name);
}

std::string canonicalRoutineKey(const compiler::RoutineDefinition &r) {
  std::string key = toLowerAscii(r.database) + "\x1f" + toLowerAscii(r.schema) + "\x1f" +
                    toLowerAscii(r.packageName) + "\x1f" + toLowerAscii(r.name) + "\x1f" +
                    (r.procedure ? "P" : "F") + "\x1f" +
                    std::to_string(r.minArguments) + "-" + std::to_string(r.maxArguments);
  if (r.parameters) {
    for (const auto &p : *r.parameters) {
      key.push_back('\x1e');
      key += toLowerAscii(p.typeName);
    }
  }
  return key;
}

void updateTimestampMap(std::unordered_map<std::string, std::uint64_t> &map,
                        const std::vector<std::string> &keys,
                        std::uint64_t rev,
                        std::unordered_set<std::string> &diffOut) {
  for (const auto &k : keys) {
    map[k] = rev;
    diffOut.insert(k);
  }
}

std::vector<std::string> extractSearchPath(const compiler::NameResolutionContext &names) {
  std::vector<std::string> out;
  if (!names.postgresSearchPath) return out;
  out.reserve(names.postgresSearchPath->size());
  for (const auto &entry : *names.postgresSearchPath) {
    out.push_back(toLowerAscii(entry.name));
  }
  return out;
}

// --- Lightweight CST/lexical dependency extraction ---

struct LexTok {
  bool isWord = false;
  bool isIdent = false;
  bool isQuoted = false;
  bool isStar = false;
  bool isDot = false;
  bool isLParen = false;
  bool isRParen = false;
  bool isComma = false;
  bool isSemi = false;
  std::string text;
  std::string upper;
};

void collectGreenTokens(const cst::GreenNode &node,
                        std::vector<LexTok> &out,
                        bool &sawErrorNode) {
  if (node.hasErrors || node.kind == cst::SyntaxKind::ErrorNode ||
      node.kind == cst::SyntaxKind::Missing ||
      node.kind == cst::SyntaxKind::MissingToken) {
    sawErrorNode = true;
  }
  for (const auto &child : node.children) {
    if (std::holds_alternative<std::shared_ptr<const cst::GreenToken>>(child)) {
      const auto &tk = std::get<std::shared_ptr<const cst::GreenToken>>(child);
      if (!tk || tk->kind == cst::SyntaxKind::EndOfFile) continue;
      if (tk->hasError || tk->kind == cst::SyntaxKind::MissingToken) {
        sawErrorNode = true;
      }
      if (tk->tokenKind == compiler::TokenKind::Comment) continue;
      LexTok lt;
      lt.text = tk->value.empty() ? tk->text : tk->value;
      if (tk->kind == cst::SyntaxKind::Semicolon || tk->text == ";") {
        lt.isSemi = true;
      } else if (tk->tokenKind == compiler::TokenKind::Word) {
        lt.isWord = true;
        lt.isIdent = true;
        lt.upper = toUpperAscii(lt.text);
      } else if (tk->tokenKind == compiler::TokenKind::Identifier) {
        lt.isIdent = true;
        lt.isQuoted = true;
        lt.upper = toUpperAscii(lt.text);
      } else if (tk->tokenKind == compiler::TokenKind::Symbol) {
        if (tk->text == "*") lt.isStar = true;
        else if (tk->text == ".") lt.isDot = true;
        else if (tk->text == "(") lt.isLParen = true;
        else if (tk->text == ")") lt.isRParen = true;
        else if (tk->text == ",") lt.isComma = true;
      }
      out.push_back(std::move(lt));
    } else {
      const auto &sub = std::get<std::shared_ptr<const cst::GreenNode>>(child);
      if (sub) collectGreenTokens(*sub, out, sawErrorNode);
    }
  }
}

void tokenizeFallback(std::string_view sql, std::vector<LexTok> &out) {
  std::size_t i = 0;
  while (i < sql.size()) {
    const unsigned char c = static_cast<unsigned char>(sql[i]);
    if (std::isspace(c)) {
      ++i;
      continue;
    }
    if (c == '-' && i + 1 < sql.size() && sql[i + 1] == '-') {
      i += 2;
      while (i < sql.size() && sql[i] != '\n') ++i;
      continue;
    }
    if (c == '/' && i + 1 < sql.size() && sql[i + 1] == '*') {
      i += 2;
      while (i + 1 < sql.size() && !(sql[i] == '*' && sql[i + 1] == '/')) ++i;
      i = (i + 1 < sql.size()) ? i + 2 : sql.size();
      continue;
    }
    if (c == '\'') {
      ++i;
      while (i < sql.size()) {
        if (sql[i] == '\'') {
          if (i + 1 < sql.size() && sql[i + 1] == '\'') i += 2;
          else { ++i; break; }
        } else {
          ++i;
        }
      }
      LexTok lt;
      lt.text = "''";
      out.push_back(std::move(lt));
      continue;
    }
    if (c == '"' || c == '`' || c == '[') {
      const char close = (c == '[') ? ']' : static_cast<char>(c);
      ++i;
      const std::size_t start = i;
      while (i < sql.size() && sql[i] != close) ++i;
      LexTok lt;
      lt.isIdent = true;
      lt.isQuoted = true;
      lt.text = std::string(sql.substr(start, i - start));
      lt.upper = toUpperAscii(lt.text);
      if (i < sql.size()) ++i;
      out.push_back(std::move(lt));
      continue;
    }
    if (std::isalpha(c) || c == '_') {
      const std::size_t start = i;
      while (i < sql.size()) {
        const unsigned char ch = static_cast<unsigned char>(sql[i]);
        if (!std::isalnum(ch) && ch != '_' && ch != '$') break;
        ++i;
      }
      LexTok lt;
      lt.isWord = true;
      lt.isIdent = true;
      lt.text = std::string(sql.substr(start, i - start));
      lt.upper = toUpperAscii(lt.text);
      out.push_back(std::move(lt));
      continue;
    }
    if (std::isdigit(c)) {
      while (i < sql.size() && (std::isalnum(static_cast<unsigned char>(sql[i])) || sql[i] == '.'))
        ++i;
      LexTok lt;
      lt.text = "0";
      out.push_back(std::move(lt));
      continue;
    }
    LexTok lt;
    lt.text.assign(1, static_cast<char>(c));
    if (c == '*') lt.isStar = true;
    else if (c == '.') lt.isDot = true;
    else if (c == '(') lt.isLParen = true;
    else if (c == ')') lt.isRParen = true;
    else if (c == ',') lt.isComma = true;
    else if (c == ';') lt.isSemi = true;
    out.push_back(std::move(lt));
    ++i;
  }
}

bool isClauseTerminatorWord(const std::string &up) {
  return up == "WHERE" || up == "GROUP" || up == "HAVING" || up == "ORDER" ||
         up == "LIMIT" || up == "OFFSET" || up == "FETCH" || up == "UNION" ||
         up == "INTERSECT" || up == "EXCEPT" || up == "ON" || up == "USING" ||
         up == "SET" || up == "VALUES" || up == "SELECT" || up == "RETURNING" ||
         up == "INTO" || up == "WINDOW" || up == "FOR" || up == "QUALIFY" ||
         up == "WHEN" || up == "THEN" || up == "ELSE" || up == "END" ||
         up == "INNER" || up == "LEFT" || up == "RIGHT" || up == "FULL" ||
         up == "CROSS" || up == "NATURAL" || up == "OUTER" || up == "JOIN" ||
         up == "LATERAL" || up == "FROM" || up == "OUTPUT" || up == "TOP";
}

bool isDdlOrDynamicLeadWord(const std::string &up) {
  return up == "CREATE" || up == "ALTER" || up == "DROP" || up == "TRUNCATE" ||
         up == "RENAME" || up == "GRANT" || up == "REVOKE" || up == "EXECUTE" ||
         up == "EXEC" || up == "PREPARE" || up == "DEALLOCATE" || up == "SET" ||
         up == "USE" || up == "COMMENT" || up == "ATTACH" || up == "DETACH" ||
         up == "PRAGMA" || up == "DO" || up == "DECLARE" || up == "BEGIN";
}

bool isSqlKeywordBeforeParen(const std::string &up) {
  static const std::unordered_set<std::string> kWords = {
      "SELECT", "WHERE", "FROM", "JOIN", "INNER", "LEFT", "RIGHT", "FULL", "CROSS",
      "ON", "USING", "IN", "NOT", "AND", "OR", "AS", "EXISTS", "VALUES", "OVER",
      "FILTER", "WITHIN", "GROUP", "ORDER", "HAVING", "LIMIT", "OFFSET", "FETCH",
      "SET", "INTO", "INSERT", "UPDATE", "DELETE", "MERGE", "TABLE", "WITH",
      "CASE", "WHEN", "THEN", "ELSE", "END", "CAST", "CONVERT", "EXTRACT", "TRIM",
      "POSITION", "SUBSTRING", "OVERLAY", "BETWEEN", "LIKE", "ILIKE", "IS", "NULL",
      "ANY", "ALL", "SOME", "UNION", "INTERSECT", "EXCEPT", "DISTINCT", "RETURNING",
      "CHECK", "PRIMARY", "FOREIGN", "UNIQUE", "REFERENCES", "KEY", "INDEX",
      "CONSTRAINT", "CREATE", "ALTER", "DROP", "PARTITION", "ROWS", "RANGE",
      "GROUPS", "WINDOW", "ROW", "ARRAY", "INT", "INTEGER", "BIGINT", "SMALLINT",
      "TINYINT", "NUMERIC", "DECIMAL", "VARCHAR", "CHAR", "CHARACTER", "NVARCHAR",
      "NCHAR", "TEXT", "BOOLEAN", "BOOL", "DATE", "TIME", "TIMESTAMP", "INTERVAL",
      "DOUBLE", "FLOAT", "REAL", "BYTEA", "BLOB", "CLOB", "JSON", "JSONB", "UUID"
  };
  return kWords.count(up) > 0;
}

std::vector<std::string> readQualifiedNameParts(const std::vector<LexTok> &toks,
                                                std::size_t &pos) {
  std::vector<std::string> parts;
  if (pos >= toks.size() || !toks[pos].isIdent) return parts;
  parts.push_back(toLowerAscii(unquoteSegment(toks[pos].text)));
  ++pos;
  while (pos + 1 < toks.size() && toks[pos].isDot && toks[pos + 1].isIdent) {
    parts.push_back(toLowerAscii(unquoteSegment(toks[pos + 1].text)));
    pos += 2;
  }
  return parts;
}

void recordParts(const std::vector<std::string> &parts,
                 std::unordered_set<std::string> &target,
                 std::unordered_set<std::string> &schemas) {
  if (parts.empty()) return;
  target.insert(parts.back());
  if (parts.size() >= 2) {
    schemas.insert(parts[parts.size() - 2]);
    target.insert(parts[parts.size() - 2] + "." + parts.back());
  }
  if (parts.size() >= 3) {
    std::string full;
    for (std::size_t i = 0; i < parts.size(); ++i) {
      if (i > 0) full.push_back('.');
      full += parts[i];
    }
    target.insert(std::move(full));
  }
}

void recordTableIfNotCte(const std::vector<std::string> &parts,
                         const std::unordered_set<std::string> &ctes,
                         compiler::StatementDependencySet &deps) {
  if (parts.empty()) return;
  if (parts.size() == 1 && ctes.count(parts.front()) > 0) return;
  recordParts(parts, deps.tables, deps.schemas);
}

void skipOptionalAlias(const std::vector<LexTok> &toks, std::size_t &pos) {
  if (pos >= toks.size()) return;
  if (toks[pos].isWord && toks[pos].upper == "AS") {
    ++pos;
    if (pos < toks.size() && toks[pos].isIdent &&
        !(toks[pos].isWord && isClauseTerminatorWord(toks[pos].upper))) {
      ++pos;
    }
    return;
  }
  if (toks[pos].isIdent &&
      !(toks[pos].isWord && isClauseTerminatorWord(toks[pos].upper))) {
    ++pos;
  }
}

} // namespace

std::vector<std::string> normalizeCatalogLookupKeys(std::string_view raw) {
  std::vector<std::string> parts;
  std::size_t start = 0;
  while (start <= raw.size()) {
    const std::size_t dot = raw.find('.', start);
    std::string_view seg = dot == std::string_view::npos
                               ? raw.substr(start)
                               : raw.substr(start, dot - start);
    std::string norm = unquoteSegment(seg);
    if (!norm.empty()) {
      parts.push_back(std::move(norm));
    }
    if (dot == std::string_view::npos) break;
    start = dot + 1;
  }
  if (parts.empty()) return {};

  std::vector<std::string> keys;
  keys.push_back(parts.back());
  if (parts.size() >= 2) {
    keys.push_back(parts[parts.size() - 2] + "." + parts.back());
  }
  if (parts.size() >= 3) {
    std::string full;
    for (std::size_t i = 0; i < parts.size(); ++i) {
      if (i > 0) full.push_back('.');
      full += parts[i];
    }
    if (std::find(keys.begin(), keys.end(), full) == keys.end()) {
      keys.push_back(std::move(full));
    }
  }
  return keys;
}

std::uint64_t CatalogTableTracker::hashTableSchema(
    const compiler::TableDefinition &table) {
  std::uint64_t h = kFnvOffset;
  hashStr(h, toLowerAscii(table.database));
  hashStr(h, toLowerAscii(table.schema));
  hashStr(h, toLowerAscii(table.name));
  hashBool(h, table.complete);
  hashBool(h, table.arityKnown);
  hashU64(h, static_cast<std::uint64_t>(table.kind));

  hashU64(h, table.columns.size());
  for (const auto &col : table.columns) {
    hashStr(h, toLowerAscii(col.name));
    hashU64(h, static_cast<std::uint64_t>(col.type));
    hashBool(h, col.nonNullKnown);
    hashBool(h, col.hidden);
    hashBool(h, col.writable);
    hashBool(h, col.sqlType != nullptr);
    if (col.sqlType) {
      hashSqlType(h, *col.sqlType);
    }
  }

  hashBool(h, table.primaryKeyKnown);
  hashStrVec(h, table.primaryKey);

  hashU64(h, table.strictUniqueKeys.size());
  for (const auto &uk : table.strictUniqueKeys) {
    hashStrVec(h, uk);
  }

  hashU64(h, table.foreignKeys.size());
  for (const auto &fk : table.foreignKeys) {
    hashStr(h, fk.name);
    hashStrVec(h, fk.columns);
    hashStr(h, fk.refDatabase);
    hashStr(h, fk.refSchema);
    hashStr(h, fk.refTable);
    hashStrVec(h, fk.refColumns);
  }

  hashU64(h, table.indexPrefixes.size());
  for (const auto &idx : table.indexPrefixes) {
    hashStrVec(h, idx);
  }
  return h;
}

std::uint64_t CatalogTableTracker::hashRoutineSchema(
    const compiler::RoutineDefinition &routine) {
  std::uint64_t h = kFnvOffset;
  hashStr(h, toLowerAscii(routine.database));
  hashStr(h, toLowerAscii(routine.schema));
  hashStr(h, toLowerAscii(routine.packageName));
  hashStr(h, toLowerAscii(routine.name));
  hashU64(h, routine.minArguments);
  hashU64(h, routine.maxArguments);
  hashBool(h, routine.procedure);
  hashBool(h, routine.variadic);
  hashU64(h, static_cast<std::uint64_t>(routine.resultType));
  hashU64(h, static_cast<std::uint64_t>(routine.kind));
  hashU64(h, static_cast<std::uint64_t>(routine.volatility));
  hashBool(h, routine.sqlType != nullptr);
  if (routine.sqlType) {
    hashSqlType(h, *routine.sqlType);
  }
  hashBool(h, routine.tableResult != nullptr);
  if (routine.tableResult) {
    hashU64(h, hashTableSchema(*routine.tableResult));
  }
  hashBool(h, routine.parameters != nullptr);
  if (routine.parameters) {
    hashU64(h, routine.parameters->size());
    for (const auto &p : *routine.parameters) {
      hashStr(h, toLowerAscii(p.name));
      hashBool(h, p.hasDefault);
      hashBool(h, p.variadic);
      hashBool(h, p.defaultKnown);
      hashStr(h, toLowerAscii(p.typeName));
      hashBool(h, p.outputOnly);
      hashBool(h, p.notNull);
      hashU64(h, static_cast<std::uint64_t>(p.oracleMacroOperand));
      hashBool(h, p.sqlServerReadOnly);
      hashBool(h, p.damengMode.has_value());
      if (p.damengMode.has_value()) {
        hashU64(h, static_cast<std::uint64_t>(*p.damengMode));
      }
    }
  }
  return h;
}

CatalogDiffSummary CatalogTableTracker::sync(
    std::uint64_t revision,
    const compiler::CatalogSnapshot *catalog,
    const compiler::NameResolutionContext &names) {
  CatalogDiffSummary diff;
  const bool hasCatalog = (catalog != nullptr);
  const std::string dbLower = toLowerAscii(names.database);
  const std::string schemaLower = toLowerAscii(names.schema);
  const std::vector<std::string> searchPath = extractSearchPath(names);
  const bool hasSearchPath = (names.postgresSearchPath != nullptr);

  const bool contextChanged =
      !hasSnapshot_ || hadCatalog_ != hasCatalog ||
      lastDialect_ != names.dialect || lastDatabase_ != dbLower ||
      lastSchema_ != schemaLower || hasSearchPath_ != hasSearchPath ||
      lastSearchPath_ != searchPath;

  if (contextChanged) {
    diff.fullReset = true;
    diff.catalogContentChanged = true;
    globalResetAt_ = revision;
    latestCatalogChangeRev_ = revision;
  }

  std::unordered_map<std::string, TrackedEntry> nextTables;
  std::unordered_map<std::string, TrackedEntry> nextRoutines;
  bool truncated = false;

  if (catalog != nullptr) {
    const auto rels = catalog->listRelations(names, kMaxTrackedRelations);
    if (rels.size() >= kMaxTrackedRelations) truncated = true;
    for (const auto &t : rels) {
      TrackedEntry entry;
      entry.schemaHash = hashTableSchema(t);
      entry.lookupKeys = buildLookupKeysFromParts(t.database, t.schema, "", t.name);
      entry.schemaLower = toLowerAscii(t.schema);
      entry.databaseLower = toLowerAscii(t.database);
      nextTables[canonicalTableKey(t)] = std::move(entry);
    }

    auto ingestRoutines = [&](const std::vector<compiler::RoutineDefinition> &list) {
      if (list.size() >= kMaxTrackedRoutines) truncated = true;
      for (const auto &r : list) {
        TrackedEntry entry;
        entry.schemaHash = hashRoutineSchema(r);
        entry.lookupKeys =
            buildLookupKeysFromParts(r.database, r.schema, r.packageName, r.name);
        entry.schemaLower = toLowerAscii(r.schema);
        entry.databaseLower = toLowerAscii(r.database);
        nextRoutines[canonicalRoutineKey(r)] = std::move(entry);
      }
    };
    ingestRoutines(catalog->listRoutines(names, false, kMaxTrackedRoutines));
    ingestRoutines(catalog->listRoutines(names, true, kMaxTrackedRoutines));
  }

  if (truncated || snapshotTruncated_) {
    diff.fullReset = true;
    diff.catalogContentChanged = true;
    globalResetAt_ = revision;
    latestCatalogChangeRev_ = revision;
  }

  diff.trackedTables = nextTables.size();

  auto markSchema = [&](const TrackedEntry &e) {
    if (!e.schemaLower.empty()) {
      schemaChangedAt_[e.schemaLower] = revision;
      diff.changedSchemas.insert(e.schemaLower);
    } else if (!e.databaseLower.empty()) {
      schemaChangedAt_[e.databaseLower] = revision;
      diff.changedSchemas.insert(e.databaseLower);
    }
  };

  for (const auto &kv : nextTables) {
    const auto prevIt = prevTables_.find(kv.first);
    if (prevIt == prevTables_.end() || prevIt->second.schemaHash != kv.second.schemaHash) {
      diff.catalogContentChanged = true;
      updateTimestampMap(tableChangedAt_, kv.second.lookupKeys, revision, diff.changedTables);
      markSchema(kv.second);
    } else {
      ++diff.unchangedTables;
    }
  }
  for (const auto &kv : prevTables_) {
    if (nextTables.find(kv.first) == nextTables.end()) {
      diff.catalogContentChanged = true;
      updateTimestampMap(tableChangedAt_, kv.second.lookupKeys, revision, diff.changedTables);
      markSchema(kv.second);
    }
  }

  for (const auto &kv : nextRoutines) {
    const auto prevIt = prevRoutines_.find(kv.first);
    if (prevIt == prevRoutines_.end() || prevIt->second.schemaHash != kv.second.schemaHash) {
      diff.catalogContentChanged = true;
      updateTimestampMap(routineChangedAt_, kv.second.lookupKeys, revision, diff.changedRoutines);
      markSchema(kv.second);
    }
  }
  for (const auto &kv : prevRoutines_) {
    if (nextRoutines.find(kv.first) == nextRoutines.end()) {
      diff.catalogContentChanged = true;
      updateTimestampMap(routineChangedAt_, kv.second.lookupKeys, revision, diff.changedRoutines);
      markSchema(kv.second);
    }
  }

  if (diff.catalogContentChanged || diff.fullReset) {
    latestCatalogChangeRev_ = revision;
  }

  hasSnapshot_ = true;
  hadCatalog_ = hasCatalog;
  snapshotTruncated_ = truncated;
  lastDialect_ = names.dialect;
  lastDatabase_ = dbLower;
  lastSchema_ = schemaLower;
  lastSearchPath_ = searchPath;
  hasSearchPath_ = hasSearchPath;
  prevTables_ = std::move(nextTables);
  prevRoutines_ = std::move(nextRoutines);
  return diff;
}

void CatalogTableTracker::invalidateObjects(
    std::uint64_t revision,
    const std::vector<std::string> &objectNames) {
  bool any = false;
  for (const auto &raw : objectNames) {
    const auto keys = normalizeCatalogLookupKeys(raw);
    for (const auto &k : keys) {
      tableChangedAt_[k] = revision;
      routineChangedAt_[k] = revision;
      any = true;
    }
  }
  if (any) {
    latestCatalogChangeRev_ = revision;
  }
}

std::uint64_t CatalogTableTracker::effectiveCatalogChangeRev(
    const compiler::StatementDependencySet &deps) const {
  if (!hasSnapshot_) return latestCatalogChangeRev_;
  const bool hasAnyDep =
      !deps.tables.empty() || !deps.routines.empty() || !deps.schemas.empty();
  if (deps.hasWildcard || !hasAnyDep) {
    return latestCatalogChangeRev_;
  }
  std::uint64_t effective = globalResetAt_;
  for (const auto &t : deps.tables) {
    const auto it = tableChangedAt_.find(t);
    if (it != tableChangedAt_.end() && it->second > effective) {
      effective = it->second;
    }
  }
  for (const auto &r : deps.routines) {
    const auto it = routineChangedAt_.find(r);
    if (it != routineChangedAt_.end() && it->second > effective) {
      effective = it->second;
    }
  }
  // Only fall back to schema-level invalidation when the dependency set names
  // schemas without specific tables/routines; otherwise sibling-table edits in
  // the same default schema would falsely invalidate unrelated queries.
  if (deps.tables.empty() && deps.routines.empty()) {
    for (const auto &s : deps.schemas) {
      const auto it = schemaChangedAt_.find(s);
      if (it != schemaChangedAt_.end() && it->second > effective) {
        effective = it->second;
      }
    }
  }
  return effective;
}

compiler::StatementDependencySet collectDocumentDependencies(
    const ScriptCacheAnalysis &analysis,
    const cst::GreenNode *cstRoot,
    std::string_view sql) {
  (void)analysis;
  compiler::StatementDependencySet deps;
  std::vector<LexTok> toks;
  bool sawError = false;

  if (cstRoot != nullptr && cstRoot->widthBytes == sql.size()) {
    collectGreenTokens(*cstRoot, toks, sawError);
  } else {
    if (cstRoot != nullptr && cstRoot->hasErrors) sawError = true;
    tokenizeFallback(sql, toks);
  }

  if (sawError) {
    deps.hasWildcard = true;
  }

  std::unordered_set<std::string> cteNames;
  bool sawSelectStar = false;
  bool atStmtStart = true;
  bool inFromList = false;
  int fromParenDepth = 0;
  int parenDepth = 0;

  for (std::size_t i = 0; i < toks.size(); ++i) {
    const LexTok &tok = toks[i];
    if (tok.isSemi) {
      atStmtStart = true;
      inFromList = false;
      continue;
    }

    if (atStmtStart && tok.isWord) {
      atStmtStart = false;
      if (isDdlOrDynamicLeadWord(tok.upper)) {
        deps.hasWildcard = true;
      }
    } else if (atStmtStart) {
      atStmtStart = false;
    }

    if (tok.isLParen) {
      ++parenDepth;
      continue;
    }
    if (tok.isRParen) {
      if (inFromList && parenDepth == fromParenDepth) {
        inFromList = false;
      }
      if (parenDepth > 0) --parenDepth;
      continue;
    }

    if (tok.isStar && i > 0) {
      const LexTok &prev = toks[i - 1];
      if ((prev.isWord && (prev.upper == "SELECT" || prev.upper == "DISTINCT" ||
                           prev.upper == "ALL")) ||
          prev.isComma || prev.isDot) {
        sawSelectStar = true;
      }
    }

    // Track CTE declarations: WITH [RECURSIVE] name [(cols)] AS (
    if (tok.isWord && tok.upper == "WITH") {
      std::size_t p = i + 1;
      if (p < toks.size() && toks[p].isWord && toks[p].upper == "RECURSIVE") ++p;
      if (p < toks.size() && toks[p].isIdent) {
        cteNames.insert(toLowerAscii(unquoteSegment(toks[p].text)));
      }
    }

    // Routine / function call detection: [schema.]func(
    if (tok.isIdent && i + 1 < toks.size() && toks[i + 1].isLParen) {
      if (!(tok.isWord && isSqlKeywordBeforeParen(tok.upper))) {
        std::size_t start = i;
        while (start >= 2 && toks[start - 1].isDot && toks[start - 2].isIdent) {
          start -= 2;
        }
        std::size_t p = start;
        const auto parts = readQualifiedNameParts(toks, p);
        recordParts(parts, deps.routines, deps.schemas);
      }
    }

    // Table reference clauses
    if (tok.isWord &&
        (tok.upper == "FROM" || tok.upper == "JOIN" || tok.upper == "UPDATE" ||
         tok.upper == "MERGE")) {
      std::size_t p = i + 1;
      if (tok.upper == "MERGE" && p < toks.size() && toks[p].isWord && toks[p].upper == "INTO") {
        ++p;
      }
      if (tok.upper == "FROM" && p < toks.size() && toks[p].isWord && toks[p].upper == "ONLY") {
        ++p;
      }
      if (tok.upper == "JOIN" && p < toks.size() && toks[p].isWord && toks[p].upper == "ONLY") {
        ++p;
      }
      if (p < toks.size() && toks[p].isWord && toks[p].upper == "LATERAL") {
        ++p;
      }
      if (p < toks.size() && toks[p].isIdent) {
        const auto parts = readQualifiedNameParts(toks, p);
        const bool isTableFunc = (p < toks.size() && toks[p].isLParen);
        if (isTableFunc) {
          recordParts(parts, deps.routines, deps.schemas);
        } else {
          recordTableIfNotCte(parts, cteNames, deps);
          skipOptionalAlias(toks, p);
        }
        if (tok.upper == "FROM") {
          inFromList = true;
          fromParenDepth = parenDepth;
        }
        i = (p > 0) ? (p - 1) : i;
      } else if (tok.upper == "FROM") {
        inFromList = false;
      }
      continue;
    }

    if (tok.isWord && tok.upper == "INTO" && i > 0 && toks[i - 1].isWord &&
        (toks[i - 1].upper == "INSERT" || toks[i - 1].upper == "IGNORE" ||
         toks[i - 1].upper == "REPLACE" || toks[i - 1].upper == "OVERWRITE")) {
      std::size_t p = i + 1;
      if (p < toks.size() && toks[p].isIdent) {
        const auto parts = readQualifiedNameParts(toks, p);
        recordTableIfNotCte(parts, cteNames, deps);
        i = (p > 0) ? (p - 1) : i;
      }
      continue;
    }

    if (inFromList && parenDepth == fromParenDepth) {
      if (tok.isComma) {
        std::size_t p = i + 1;
        if (p < toks.size() && toks[p].isWord && toks[p].upper == "LATERAL") ++p;
        if (p < toks.size() && toks[p].isIdent) {
          const auto parts = readQualifiedNameParts(toks, p);
          const bool isTableFunc = (p < toks.size() && toks[p].isLParen);
          if (isTableFunc) {
            recordParts(parts, deps.routines, deps.schemas);
          } else {
            recordTableIfNotCte(parts, cteNames, deps);
            skipOptionalAlias(toks, p);
          }
          i = (p > 0) ? (p - 1) : i;
        }
      } else if (tok.isWord && isClauseTerminatorWord(tok.upper)) {
        inFromList = false;
      }
    }
  }

  if (sawSelectStar && deps.tables.empty()) {
    deps.hasWildcard = true;
  }
  return deps;
}

} // namespace quesail::sql::optimizer
