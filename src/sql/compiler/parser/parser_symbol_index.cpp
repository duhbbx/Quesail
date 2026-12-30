// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/parser_symbol_index.hpp"
#include "quesail/sql/compiler/dialect_keyword_table.hpp"

#include <array>
#include <cctype>
#include <cstring>

namespace quesail::sql::compiler {
namespace {

constexpr std::string_view kStaticParserSymbols[] = {
    // High-frequency SQL keywords
    "SELECT", "FROM", "WHERE", "JOIN", "LEFT", "RIGHT", "INNER", "OUTER", "FULL", "CROSS",
    "NATURAL", "ON", "USING", "GROUP", "BY", "HAVING", "ORDER", "ASC", "DESC", "LIMIT",
    "OFFSET", "FETCH", "FIRST", "NEXT", "ROWS", "ROW", "ONLY", "UNION", "INTERSECT", "EXCEPT",
    "MINUS", "ALL", "DISTINCT", "AS", "AND", "OR", "NOT", "IN", "IS", "NULL",
    "TRUE", "FALSE", "BETWEEN", "LIKE", "ILIKE", "EXISTS", "CASE", "WHEN", "THEN", "ELSE",
    "END", "CAST", "INSERT", "INTO", "VALUES", "UPDATE", "SET", "DELETE", "MERGE", "MATCHED",
    "CREATE", "ALTER", "DROP", "TABLE", "VIEW", "INDEX", "TRIGGER", "PROCEDURE", "FUNCTION", "PACKAGE",
    "BODY", "DATABASE", "SCHEMA", "COLUMN", "ADD", "MODIFY", "CHANGE", "RENAME", "CONSTRAINT", "PRIMARY",
    "FOREIGN", "KEY", "REFERENCES", "UNIQUE", "CHECK", "DEFAULT", "WITH", "RECURSIVE", "OVER", "PARTITION",
    "WINDOW", "RANGE", "BEGIN", "START", "TRANSACTION", "COMMIT", "ROLLBACK", "SAVEPOINT", "RETURNING", "OUTPUT",
    "TOP", "QUALIFY", "LATERAL", "CONCURRENTLY", "IF", "REPLACE", "TEMPORARY", "TEMP", "TRUNCATE", "EXPLAIN",
    "ANALYZE", "DECLARE", "CURSOR", "OPEN", "CLOSE", "LOOP", "FOR", "WHILE", "REPEAT", "UNTIL",
    "RETURN", "CALL", "EXEC", "EXECUTE", "IMMEDIATE", "GO", "GRANT", "REVOKE", "TO", "PUBLIC",
    "OPTION", "CASCADE", "RESTRICT", "NULLS", "LAST", "ARRAY", "STRUCT", "JSON", "JSONB", "VARIANT",
    "OBJECT", "TEXT", "INT", "INTEGER", "BIGINT", "SMALLINT", "TINYINT", "NUMERIC", "DECIMAL", "FLOAT",
    "DOUBLE", "REAL", "VARCHAR", "NVARCHAR", "CHAR", "NCHAR", "BOOLEAN", "BOOL", "DATE", "TIME",
    "TIMESTAMP", "TIMESTAMPTZ", "INTERVAL", "ZONE", "AT", "EXTRACT", "TRIM", "SUBSTRING", "COALESCE", "NULLIF",
    "COUNT", "SUM", "AVG", "MIN", "MAX", "FILTER", "WITHIN", "MATERIALIZED", "SEQUENCE", "TYPE",
    "DOMAIN", "ENUM", "EXTENSION", "ROLE", "USER", "POLICY", "USING", "ENABLE", "DISABLE", "COMMENT",
    "SHOW", "DESCRIBE", "USE", "TABLES", "COLUMNS", "INDEXES", "VIEWS", "STATUS", "ENGINE", "COLLATE",
    "CHARACTER", "IDENTITY", "AUTO_INCREMENT", "AUTOINCREMENT", "SERIAL", "BIGSERIAL", "STORED", "VIRTUAL", "GENERATED", "ALWAYS",
    "CONFLICT", "DO", "NOTHING", "DUPLICATE", "IGNORE", "STRAIGHT_JOIN", "FORCE", "LOCK", "UNLOCK", "NOWAIT",
    "SKIP", "LOCKED", "SHARE", "CURRENT", "UNBOUNDED", "PRECEDING", "FOLLOWING", "TIES", "GROUPING", "SETS",
    "ROLLUP", "CUBE", "ESCAPE", "SIMILAR", "REGEXP", "RLIKE", "DIV", "MOD", "XOR", "ANY",
    "SOME", "BOTH", "LEADING", "TRAILING", "OF", "OUT", "INOUT", "VARYING", "PRECISION", "WITHOUT",
    // High-frequency punctuation & operator symbols
    "(", ")", ",", ";", ".", "=", "<>", "!=", "<", "<=",
    ">", ">=", "+", "-", "*", "/", "%", "::", ":", "||",
    "->", "->>", "[", "]", "@", "$", "#", "?", "~", "&",
    "|", "^", "==", ":=", "=>"
};

constexpr std::size_t kSymbolCount = sizeof(kStaticParserSymbols) / sizeof(kStaticParserSymbols[0]);

struct BucketSpan {
  std::size_t begin = 0;
  std::size_t end = 0;
};

struct SymbolTableEntry {
  std::string_view text;
  ParserSymId id = 0;
};

struct StaticSymbolLookupTable {
  std::array<SymbolTableEntry, kSymbolCount> entries{};
  std::array<BucketSpan, 256> buckets{};

  constexpr StaticSymbolLookupTable() noexcept {
    // Stable insertion sort by (unsigned char)text[0], then text.size().
    std::array<SymbolTableEntry, kSymbolCount> tmp{};
    std::size_t n = 0;
    for (std::size_t i = 0; i < kSymbolCount; ++i) {
      const std::string_view sv = kStaticParserSymbols[i];
      bool dup = false;
      for (std::size_t j = 0; j < n; ++j) {
        if (tmp[j].text == sv) { dup = true; break; }
      }
      if (dup) continue;
      tmp[n++] = SymbolTableEntry{sv, static_cast<ParserSymId>(i + 1)};
    }
    // Insertion sort on first byte.
    for (std::size_t i = 1; i < n; ++i) {
      const SymbolTableEntry cur = tmp[i];
      std::size_t j = i;
      while (j > 0 && static_cast<unsigned char>(tmp[j - 1].text[0]) >
                          static_cast<unsigned char>(cur.text[0])) {
        tmp[j] = tmp[j - 1];
        --j;
      }
      tmp[j] = cur;
    }
    for (std::size_t i = 0; i < n; ++i) entries[i] = tmp[i];
    for (std::size_t i = 0; i < n; ++i) {
      const auto ch = static_cast<unsigned char>(entries[i].text[0]);
      if (buckets[ch].end == 0) buckets[ch].begin = i;
      buckets[ch].end = i + 1;
    }
  }
};

constexpr StaticSymbolLookupTable kLookupTable{};

inline char toUpperChar(char c) noexcept {
  return (c >= 'a' && c <= 'z') ? static_cast<char>(c - ('a' - 'A')) : c;
}

} // namespace

bool asciiEqualUpperSpan(std::string_view raw, std::string_view upperExpected) noexcept {
  if (raw.size() != upperExpected.size()) return false;
  for (std::size_t i = 0; i < raw.size(); ++i) {
    if (toUpperChar(raw[i]) != upperExpected[i]) return false;
  }
  return true;
}

ParserSymId lookupStaticParserSymbol(std::string_view exactUpperOrSymbol) noexcept {
  if (exactUpperOrSymbol.empty()) return kDynamicParserSymId;
  const auto ch = static_cast<unsigned char>(exactUpperOrSymbol[0]);
  const BucketSpan b = kLookupTable.buckets[ch];
  const std::size_t len = exactUpperOrSymbol.size();
  for (std::size_t i = b.begin; i < b.end; ++i) {
    const auto &e = kLookupTable.entries[i];
    if (e.text.size() == len && std::memcmp(e.text.data(), exactUpperOrSymbol.data(), len) == 0) {
      return e.id;
    }
  }
  return kDynamicParserSymId;
}

ParserSymId lookupFoldedParserSymbol(std::string_view rawTokenText) noexcept {
  const std::size_t len = rawTokenText.size();
  if (len == 0 || len > 31) return kDynamicParserSymId;
  char upperBuf[32];
  for (std::size_t i = 0; i < len; ++i) {
    upperBuf[i] = toUpperChar(rawTokenText[i]);
  }
  return lookupStaticParserSymbol(std::string_view(upperBuf, len));
}

void ParserTokenIndex::clear() noexcept {
  kinds.clear();
  lengths.clear();
  symbolIds.clear();
  reservedFlags.clear();
}

void ParserTokenIndex::updateToken(std::size_t idx, const Token &tok) {
  if (idx >= kinds.size()) return;
  kinds[idx] = static_cast<std::uint8_t>(tok.kind);
  const std::size_t len = tok.value.size();
  lengths[idx] = static_cast<std::uint16_t>(len > 65535U ? 65535U : len);
  if (tok.kind == TokenKind::Word) {
    if (len > 0 && len <= 63) {
      char upperBuf[64];
      for (std::size_t j = 0; j < len; ++j) upperBuf[j] = toUpperChar(tok.value[j]);
      const std::string_view folded(upperBuf, len);
      symbolIds[idx] = lookupStaticParserSymbol(folded);
      reservedFlags[idx] = (dialect_ ? dialectKeywordIsReserved(*dialect_, folded)
                                     : isCoreReservedKeyword(folded))
                               ? 1U
                               : 0U;
    } else {
      symbolIds[idx] = kDynamicParserSymId;
      reservedFlags[idx] = 0U;
    }
  } else if (tok.kind == TokenKind::Symbol) {
    symbolIds[idx] = lookupStaticParserSymbol(tok.value);
    reservedFlags[idx] = 0U;
  } else {
    symbolIds[idx] = kDynamicParserSymId;
    reservedFlags[idx] = 0U;
  }
}

void ParserTokenIndex::build(const std::vector<Token> &tokens, std::optional<Dialect> dialect) {
  dialect_ = dialect;
  const std::size_t n = tokens.size();
  kinds.resize(n);
  lengths.resize(n);
  symbolIds.resize(n);
  reservedFlags.resize(n);
  for (std::size_t i = 0; i < n; ++i) updateToken(i, tokens[i]);
}

} // namespace quesail::sql::compiler
