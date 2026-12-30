// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/dialect_keyword_table.hpp"
#include "postgresql_keywords.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"
#include <algorithm>
#include <array>
#include <cstdint>

namespace quesail::sql::compiler {
namespace {

constexpr std::uint32_t kFamNone      = 0u;
constexpr std::uint32_t kFamMySql     = 1u << 0;
constexpr std::uint32_t kFamSqlServer = 1u << 1;
constexpr std::uint32_t kFamOracle    = 1u << 2;
constexpr std::uint32_t kFamSqlite    = 1u << 3;

std::uint32_t familyMaskBit(DialectFamily family) noexcept {
  switch (family) {
  case DialectFamily::MySql: return kFamMySql;
  case DialectFamily::SqlServer: return kFamSqlServer;
  case DialectFamily::Oracle: return kFamOracle;
  case DialectFamily::Sqlite: return kFamSqlite;
  default: return kFamNone;
  }
}

using T = KeywordTier;

// Strictly sorted by ASCII lexicographical order (enforced by static_assert).
inline constexpr std::array<DialectKeywordEntry, 170> kKeywordTable = {{
    {"ADD", T::Reserved, kFamNone, kFamNone},
    {"ALL", T::Reserved, kFamNone, kFamNone},
    {"ALTER", T::Reserved, kFamNone, kFamNone},
    {"ALWAYS", T::Reserved, kFamNone, kFamSqlServer},
    {"AND", T::Reserved, kFamNone, kFamNone},
    {"ANY", T::Reserved, kFamNone, kFamNone},
    {"AS", T::Reserved, kFamNone, kFamNone},
    {"ASC", T::Reserved, kFamNone, kFamNone},
    {"AT", T::Reserved, kFamNone, kFamSqlServer},
    {"AUTO_INCREMENT", T::Reserved, kFamNone, kFamMySql},
    {"BETWEEN", T::Reserved, kFamNone, kFamNone},
    {"BY", T::Reserved, kFamNone, kFamNone},
    {"CACHE", T::Reserved, kFamNone, kFamSqlServer},
    {"CASCADE", T::Reserved, kFamNone, kFamNone},
    {"CASE", T::Reserved, kFamNone, kFamNone},
    {"CAST", T::Reserved, kFamNone, kFamNone},
    {"CHARSET", T::Reserved, kFamNone, kFamMySql},
    {"CHECK", T::Reserved, kFamNone, kFamNone},
    {"COLLATE", T::Reserved, kFamNone, kFamNone},
    {"COLUMN", T::Reserved, kFamNone, kFamNone},
    {"COMMENT", T::Reserved, kFamNone, kFamMySql},
    {"CONFLICT", T::Reserved, kFamNone, kFamSqlite},
    {"CONNECT", T::Reserved, kFamNone, kFamSqlServer},
    {"CONSTRAINT", T::Reserved, kFamNone, kFamNone},
    {"CONSTRAINTS", T::Reserved, kFamNone, kFamNone},
    {"CREATE", T::Reserved, kFamNone, kFamNone},
    {"CROSS", T::Reserved, kFamNone, kFamNone},
    {"CYCLE", T::Reserved, kFamNone, kFamSqlServer},
    {"DATABASE", T::Reserved, kFamNone, kFamNone},
    {"DEFAULT", T::Reserved, kFamNone, kFamNone},
    {"DELETE", T::Reserved, kFamNone, kFamNone},
    {"DESC", T::Reserved, kFamNone, kFamNone},
    {"DISTINCT", T::Reserved, kFamNone, kFamNone},
    {"DIV", T::Reserved, kFamNone, kFamNone},
    {"DO", T::Reserved, kFamNone, kFamNone},
    {"DROP", T::Reserved, kFamNone, kFamNone},
    {"DUPLICATE", T::Reserved, kFamNone, kFamNone},
    {"ELSE", T::Reserved, kFamNone, kFamNone},
    {"END", T::Reserved, kFamNone, kFamNone},
    {"ENGINE", T::Reserved, kFamNone, kFamMySql},
    {"ESCAPE", T::Reserved, kFamNone, kFamNone},
    {"EXCEPT", T::Reserved, kFamNone, kFamNone},
    {"EXISTS", T::Reserved, kFamNone, kFamNone},
    {"FALSE", T::Reserved, kFamNone, kFamSqlServer | kFamSqlite},
    {"FETCH", T::Reserved, kFamNone, kFamNone},
    {"FILTER", T::Reserved, kFamNone, kFamSqlServer},
    {"FIRST", T::Reserved, kFamNone, kFamSqlServer | kFamSqlite},
    {"FOR", T::Reserved, kFamNone, kFamNone},
    {"FOREIGN", T::Reserved, kFamNone, kFamNone},
    {"FROM", T::Reserved, kFamNone, kFamNone},
    {"FULL", T::Reserved, kFamNone, kFamNone},
    {"GENERATED", T::Reserved, kFamNone, kFamSqlServer},
    {"GLOB", T::Reserved, kFamNone, kFamNone},
    {"GROUP", T::Reserved, kFamNone, kFamNone},
    {"HAVING", T::Reserved, kFamNone, kFamNone},
    {"HIGH_PRIORITY", T::Reserved, kFamNone, kFamNone},
    {"IDENTITY", T::Reserved, kFamNone, kFamNone},
    {"IDENTITYCOL", T::Unreserved, kFamSqlServer, kFamNone},
    {"IGNORE", T::Reserved, kFamNone, kFamSqlite},
    {"ILIKE", T::Reserved, kFamNone, kFamNone},
    {"IN", T::Reserved, kFamNone, kFamNone},
    {"INCLUDE", T::Reserved, kFamNone, kFamSqlServer},
    {"INCREMENT", T::Reserved, kFamNone, kFamSqlServer},
    {"INDEX", T::Reserved, kFamNone, kFamNone},
    {"INNER", T::Reserved, kFamNone, kFamNone},
    {"INSERT", T::Reserved, kFamNone, kFamNone},
    {"INTERSECT", T::Reserved, kFamNone, kFamNone},
    {"INTERVAL", T::Unreserved, kFamMySql | kFamSqlServer | kFamOracle | kFamSqlite, kFamNone},
    {"INTO", T::Reserved, kFamNone, kFamNone},
    {"IS", T::Reserved, kFamNone, kFamNone},
    {"ISNULL", T::Reserved, kFamNone, kFamSqlServer},
    {"JOIN", T::Reserved, kFamNone, kFamNone},
    {"KEY", T::Reserved, kFamNone, kFamSqlite},
    {"LAST", T::Reserved, kFamNone, kFamSqlServer | kFamSqlite},
    {"LATERAL", T::Reserved, kFamNone, kFamNone},
    {"LEFT", T::Reserved, kFamNone, kFamNone},
    {"LEVEL", T::Unreserved, kFamOracle, kFamNone},
    {"LIKE", T::Reserved, kFamNone, kFamNone},
    {"LIMIT", T::Reserved, kFamNone, kFamNone},
    {"LOCK", T::Reserved, kFamNone, kFamSqlServer},
    {"LOW_PRIORITY", T::Reserved, kFamNone, kFamNone},
    {"MATCH", T::Reserved, kFamNone, kFamSqlite},
    {"MAXVALUE", T::Reserved, kFamNone, kFamMySql | kFamSqlServer},
    {"MINUS", T::Reserved, kFamNone, kFamNone},
    {"MINVALUE", T::Reserved, kFamNone, kFamSqlServer},
    {"MOD", T::Reserved, kFamNone, kFamNone},
    {"MODEL", T::Reserved, kFamNone, kFamSqlite},
    {"NATURAL", T::Reserved, kFamNone, kFamNone},
    {"NEXT", T::Reserved, kFamNone, kFamSqlServer},
    {"NOCYCLE", T::Reserved, kFamNone, kFamNone},
    {"NOT", T::Reserved, kFamNone, kFamNone},
    {"NOTHING", T::Reserved, kFamNone, kFamNone},
    {"NOTNULL", T::Reserved, kFamNone, kFamNone},
    {"NULL", T::Reserved, kFamNone, kFamNone},
    {"NULLS", T::Reserved, kFamNone, kFamSqlite},
    {"OFFSET", T::Reserved, kFamNone, kFamMySql | kFamSqlite},
    {"ON", T::Reserved, kFamNone, kFamNone},
    {"ONLY", T::Reserved, kFamNone, kFamMySql | kFamSqlServer},
    {"OPERATOR", T::Reserved, kFamNone, kFamMySql},
    {"OPTION", T::Reserved, kFamNone, kFamNone},
    {"OR", T::Reserved, kFamNone, kFamNone},
    {"ORDER", T::Reserved, kFamNone, kFamNone},
    {"OUTER", T::Reserved, kFamNone, kFamNone},
    {"OUTPUT", T::Reserved, kFamNone, kFamNone},
    {"OVER", T::Reserved, kFamNone, kFamSqlite},
    {"PARTITION", T::Reserved, kFamNone, kFamSqlServer | kFamSqlite},
    {"PERCENT", T::Reserved, kFamNone, kFamNone},
    {"PERSISTED", T::Reserved, kFamNone, kFamSqlServer},
    {"PRIMARY", T::Reserved, kFamNone, kFamNone},
    {"PRIOR", T::Reserved, kFamNone, kFamSqlServer},
    {"PURGE", T::Reserved, kFamNone, kFamNone},
    {"QUALIFY", T::Reserved, kFamNone, kFamNone},
    {"QUICK", T::Reserved, kFamNone, kFamMySql},
    {"RECURSIVE", T::Reserved, kFamNone, kFamNone},
    {"REFERENCES", T::Reserved, kFamNone, kFamNone},
    {"REGEXP", T::Reserved, kFamNone, kFamNone},
    {"RENAME", T::Reserved, kFamNone, kFamNone},
    {"RESTRICT", T::Reserved, kFamNone, kFamNone},
    {"RETURNING", T::Reserved, kFamNone, kFamSqlServer},
    {"RIGHT", T::Reserved, kFamNone, kFamNone},
    {"RLIKE", T::Reserved, kFamNone, kFamNone},
    {"ROW", T::Reserved, kFamNone, kFamSqlServer},
    {"ROWGUIDCOL", T::Unreserved, kFamSqlServer, kFamNone},
    {"ROWNUM", T::Unreserved, kFamOracle, kFamNone},
    {"ROWS", T::Reserved, kFamNone, kFamSqlServer},
    {"SCHEMA", T::Reserved, kFamNone, kFamNone},
    {"SELECT", T::Reserved, kFamNone, kFamNone},
    {"SEQUENCE", T::Reserved, kFamNone, kFamMySql | kFamSqlServer},
    {"SET", T::Reserved, kFamNone, kFamNone},
    {"SHARE", T::Reserved, kFamNone, kFamSqlServer | kFamSqlite},
    {"SIMILAR", T::Reserved, kFamNone, kFamNone},
    {"SKIP", T::Reserved, kFamNone, kFamSqlServer},
    {"SOME", T::Reserved, kFamNone, kFamSqlite},
    {"SQL_BIG_RESULT", T::Reserved, kFamNone, kFamNone},
    {"SQL_BUFFER_RESULT", T::Reserved, kFamNone, kFamNone},
    {"SQL_CACHE", T::Reserved, kFamNone, kFamNone},
    {"SQL_CALC_FOUND_ROWS", T::Reserved, kFamNone, kFamNone},
    {"SQL_NO_CACHE", T::Reserved, kFamNone, kFamNone},
    {"SQL_SMALL_RESULT", T::Reserved, kFamNone, kFamNone},
    {"START", T::Reserved, kFamNone, kFamMySql | kFamSqlServer},
    {"STORED", T::Reserved, kFamNone, kFamNone},
    {"STRAIGHT_JOIN", T::Reserved, kFamNone, kFamNone},
    {"TABLE", T::Reserved, kFamNone, kFamNone},
    {"TABLESPACE", T::Reserved, kFamNone, kFamMySql},
    {"THEN", T::Reserved, kFamNone, kFamNone},
    {"TIES", T::Reserved, kFamNone, kFamSqlServer},
    {"TIME", T::Reserved, kFamNone, kFamMySql | kFamSqlServer},
    {"TO", T::Reserved, kFamNone, kFamNone},
    {"TOP", T::Reserved, kFamNone, kFamNone},
    {"TRUE", T::Reserved, kFamNone, kFamSqlServer | kFamSqlite},
    {"TRUNCATE", T::Reserved, kFamNone, kFamNone},
    {"TYPE", T::Reserved, kFamNone, kFamMySql | kFamSqlServer | kFamSqlite},
    {"UNION", T::Reserved, kFamNone, kFamNone},
    {"UNIQUE", T::Reserved, kFamNone, kFamNone},
    {"UPDATE", T::Reserved, kFamNone, kFamNone},
    {"USING", T::Reserved, kFamNone, kFamNone},
    {"UTC_DATE", T::Unreserved, kFamMySql, kFamNone},
    {"UTC_TIME", T::Unreserved, kFamMySql, kFamNone},
    {"UTC_TIMESTAMP", T::Unreserved, kFamMySql, kFamNone},
    {"VALUE", T::Reserved, kFamNone, kFamMySql | kFamSqlServer | kFamOracle | kFamSqlite},
    {"VALUES", T::Reserved, kFamNone, kFamNone},
    {"VIEW", T::Reserved, kFamNone, kFamMySql | kFamSqlite},
    {"VIRTUAL", T::Reserved, kFamNone, kFamNone},
    {"WHEN", T::Reserved, kFamNone, kFamNone},
    {"WHERE", T::Reserved, kFamNone, kFamNone},
    {"WINDOW", T::Reserved, kFamNone, kFamNone},
    {"WITH", T::Reserved, kFamNone, kFamNone},
    {"WITHIN", T::Reserved, kFamNone, kFamNone},
    {"XOR", T::Reserved, kFamMySql, kFamNone},
    {"ZONE", T::Reserved, kFamNone, kFamMySql | kFamSqlServer},
}};

template <std::size_t N>
constexpr bool isSortedUnique(const std::array<DialectKeywordEntry, N> &arr) noexcept {
  for (std::size_t i = 1; i < N; ++i) {
    if (!(arr[i - 1].word < arr[i].word)) return false;
  }
  return true;
}

static_assert(isSortedUnique(kKeywordTable),
              "kKeywordTable must remain strictly sorted and deduplicated");

struct FirstCharBucket {
  std::uint16_t begin = 0;
  std::uint16_t end = 0;
};

template <std::size_t N>
constexpr std::array<FirstCharBucket, 26> buildFirstCharBuckets(
    const std::array<DialectKeywordEntry, N> &arr) noexcept {
  std::array<FirstCharBucket, 26> buckets{};
  for (std::size_t i = 0; i < N; ++i) {
    const unsigned char c = static_cast<unsigned char>(arr[i].word[0]);
    if (c < 'A' || c > 'Z') continue;
    const std::size_t idx = static_cast<std::size_t>(c - 'A');
    if (buckets[idx].end == 0) buckets[idx].begin = static_cast<std::uint16_t>(i);
    buckets[idx].end = static_cast<std::uint16_t>(i + 1);
  }
  return buckets;
}

inline constexpr auto kFirstCharBuckets = buildFirstCharBuckets(kKeywordTable);

const DialectKeywordEntry *findKeyword(std::string_view upper) noexcept {
  if (upper.empty()) return nullptr;
  const unsigned char c0 = static_cast<unsigned char>(upper[0]);
  if (c0 < 'A' || c0 > 'Z') return nullptr;
  const FirstCharBucket b = kFirstCharBuckets[static_cast<std::size_t>(c0 - 'A')];
  const std::size_t len = upper.size();
  for (std::uint16_t i = b.begin; i < b.end; ++i) {
    const auto &entry = kKeywordTable[i];
    if (entry.word.size() == len && entry.word == upper) return &entry;
  }
  return nullptr;
}

} // namespace

KeywordTier classifyDialectKeyword(Dialect dialect, std::string_view upper) noexcept {
  const auto &spec = dialectSpecFor(dialect);
  if (spec.isFamily(DialectFamily::Postgres)) {
    switch (postgresKeywordClass(upper)) {
    case PostgreSqlKeywordClass::Reserved: return KeywordTier::Reserved;
    case PostgreSqlKeywordClass::TypeFunction: return KeywordTier::TypeFuncNameKeyword;
    case PostgreSqlKeywordClass::ColumnName: return KeywordTier::ColNameKeyword;
    case PostgreSqlKeywordClass::Ordinary: return KeywordTier::Unreserved;
    }
  }
  const std::uint32_t bit = familyMaskBit(spec.family);
  if (bit == kFamNone) return KeywordTier::Unreserved;
  const auto *entry = findKeyword(upper);
  if (!entry) return KeywordTier::Unreserved;
  if ((entry->familyUnreservedMask & bit) != 0u) return KeywordTier::Unreserved;
  if ((entry->familyReservedMask & bit) != 0u) return KeywordTier::Reserved;
  return entry->baseTier;
}

bool isCoreReservedKeyword(std::string_view upper) noexcept {
  const auto *entry = findKeyword(upper);
  return entry != nullptr && entry->baseTier == KeywordTier::Reserved;
}

bool dialectKeywordIsReserved(Dialect dialect, std::string_view upper) noexcept {
  const auto *entry = findKeyword(upper);
  if (!entry) return false;
  const std::uint32_t bit = familyMaskBit(dialectSpecFor(dialect).family);
  if (bit != kFamNone && (entry->familyUnreservedMask & bit) != 0u) return false;
  return entry->baseTier == KeywordTier::Reserved;
}

bool keywordNeedsDelimiterInDialect(Dialect dialect, std::string_view upper) noexcept {
  const auto tier = classifyDialectKeyword(dialect, upper);
  return tier == KeywordTier::Reserved || tier == KeywordTier::TypeFuncNameKeyword;
}

} // namespace quesail::sql::compiler
