// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/simd_structural_index.hpp"
#include "quesail/sql/simd_scanner.hpp"
#include "quesail/sql/compiler/dialect_spec.hpp"

#include <cstdint>
#include <cstring>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#define QUESAIL_STRUCT_NEON 1
#elif defined(__AVX2__)
#include <immintrin.h>
#define QUESAIL_STRUCT_AVX2 1
#elif defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#define QUESAIL_STRUCT_SSE2 1
#endif

namespace quesail::sql::simd {
namespace {

inline int ctz64(std::uint64_t x) noexcept {
#if defined(__GNUC__) || defined(__clang__)
  return __builtin_ctzll(x);
#else
  int n = 0;
  while ((x & 1ULL) == 0ULL) { x >>= 1; ++n; }
  return n;
#endif
}

inline std::uint64_t eqMask16(const std::uint8_t *p, std::uint8_t byte) noexcept {
#if defined(QUESAIL_STRUCT_NEON)
  uint8x16_t v = vld1q_u8(p);
  uint8x16_t eq = vceqq_u8(v, vdupq_n_u8(byte));
  static constexpr std::uint8_t kShift[16] = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
  uint8x16_t masked = vandq_u8(eq, vld1q_u8(kShift));
  uint8x8_t lo = vget_low_u8(masked);
  uint8x8_t hi = vget_high_u8(masked);
  return static_cast<std::uint64_t>(vaddv_u8(lo)) | (static_cast<std::uint64_t>(vaddv_u8(hi)) << 8);
#else
  std::uint64_t m = 0;
  for (int i = 0; i < 16; ++i) {
    if (p[i] == byte) m |= (1ULL << i);
  }
  return m;
#endif
}

// Builds a 64-bit mask where bit i is 1 if byte (base+i) is an "interesting"
// structural byte for SQL lexing outside quotes/comments.
inline std::uint64_t structuralMask64(const char *data, std::size_t base) noexcept {
  const auto *p = reinterpret_cast<const std::uint8_t *>(data + base);
#if defined(QUESAIL_STRUCT_AVX2)
  const __m256i v0 = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(p));
  const __m256i v1 = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(p + 32));
  auto hit = [](const __m256i v) -> std::uint32_t {
    __m256i m = _mm256_cmpeq_epi8(v, _mm256_set1_epi8('\n'));
    m = _mm256_or_si256(m, _mm256_cmpeq_epi8(v, _mm256_set1_epi8(';')));
    m = _mm256_or_si256(m, _mm256_cmpeq_epi8(v, _mm256_set1_epi8('(')));
    m = _mm256_or_si256(m, _mm256_cmpeq_epi8(v, _mm256_set1_epi8(')')));
    m = _mm256_or_si256(m, _mm256_cmpeq_epi8(v, _mm256_set1_epi8('\'')));
    m = _mm256_or_si256(m, _mm256_cmpeq_epi8(v, _mm256_set1_epi8('"')));
    m = _mm256_or_si256(m, _mm256_cmpeq_epi8(v, _mm256_set1_epi8('`')));
    m = _mm256_or_si256(m, _mm256_cmpeq_epi8(v, _mm256_set1_epi8('-')));
    m = _mm256_or_si256(m, _mm256_cmpeq_epi8(v, _mm256_set1_epi8('/')));
    m = _mm256_or_si256(m, _mm256_cmpeq_epi8(v, _mm256_set1_epi8('#')));
    m = _mm256_or_si256(m, _mm256_cmpeq_epi8(v, _mm256_set1_epi8('$')));
    m = _mm256_or_si256(m, _mm256_cmpeq_epi8(v, _mm256_set1_epi8('[')));
    return static_cast<std::uint32_t>(_mm256_movemask_epi8(m));
  };
  return static_cast<std::uint64_t>(hit(v0)) | (static_cast<std::uint64_t>(hit(v1)) << 32);
#elif defined(QUESAIL_STRUCT_NEON)
  static constexpr std::uint8_t kBits[16] = {1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128};
  const uint8x16_t bits = vld1q_u8(kBits);
  auto hit16 = [&](const std::uint8_t *q) -> std::uint64_t {
    const uint8x16_t v = vld1q_u8(q);
    uint8x16_t m = vceqq_u8(v, vdupq_n_u8('\n'));
    m = vorrq_u8(m, vceqq_u8(v, vdupq_n_u8(';')));
    m = vorrq_u8(m, vceqq_u8(v, vdupq_n_u8('(')));
    m = vorrq_u8(m, vceqq_u8(v, vdupq_n_u8(')')));
    m = vorrq_u8(m, vceqq_u8(v, vdupq_n_u8('\'')));
    m = vorrq_u8(m, vceqq_u8(v, vdupq_n_u8('"')));
    m = vorrq_u8(m, vceqq_u8(v, vdupq_n_u8('`')));
    m = vorrq_u8(m, vceqq_u8(v, vdupq_n_u8('-')));
    m = vorrq_u8(m, vceqq_u8(v, vdupq_n_u8('/')));
    m = vorrq_u8(m, vceqq_u8(v, vdupq_n_u8('#')));
    m = vorrq_u8(m, vceqq_u8(v, vdupq_n_u8('$')));
    m = vorrq_u8(m, vceqq_u8(v, vdupq_n_u8('[')));
    const uint8x16_t masked = vandq_u8(m, bits);
    return static_cast<std::uint64_t>(vaddv_u8(vget_low_u8(masked))) |
           (static_cast<std::uint64_t>(vaddv_u8(vget_high_u8(masked))) << 8);
  };
  return hit16(p) | (hit16(p + 16) << 16) | (hit16(p + 32) << 32) | (hit16(p + 48) << 48);
#elif defined(QUESAIL_STRUCT_SSE2)
  auto hit16 = [](const std::uint8_t *q) -> std::uint64_t {
    const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i *>(q));
    __m128i m = _mm_cmpeq_epi8(v, _mm_set1_epi8('\n'));
    m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8(';')));
    m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('(')));
    m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8(')')));
    m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('\'')));
    m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('"')));
    m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('`')));
    m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('-')));
    m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('/')));
    m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('#')));
    m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('$')));
    m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('[')));
    return static_cast<std::uint64_t>(_mm_movemask_epi8(m));
  };
  return hit16(p) | (hit16(p + 16) << 16) | (hit16(p + 32) << 32) | (hit16(p + 48) << 48);
#else
  std::uint64_t mask = 0;
  for (int i = 0; i < 64; ++i) {
    const char c = static_cast<char>(p[i]);
    if (c == '\n' || c == ';' || c == '(' || c == ')' || c == '\'' || c == '"' ||
        c == '`' || c == '-' || c == '/' || c == '#' || c == '$' || c == '[') {
      mask |= (1ULL << i);
    }
  }
  return mask;
#endif
}

inline bool isTagChar(unsigned char c) noexcept {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_';
}

inline bool isTagStart(unsigned char c) noexcept {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

void pushTrimmedStatement(std::string_view sql,
                          std::size_t begin,
                          std::size_t end,
                          std::size_t maxStatements,
                          std::vector<StructuralSpan> &out) {
  if (out.size() >= maxStatements) return;
  while (begin < end) {
    const unsigned char c = static_cast<unsigned char>(sql[begin]);
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f') ++begin;
    else break;
  }
  while (end > begin) {
    const unsigned char c = static_cast<unsigned char>(sql[end - 1]);
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f') --end;
    else break;
  }
  if (begin < end) out.push_back(StructuralSpan{begin, end});
}

void recordNewlinesInRange(std::string_view sql,
                           std::size_t from,
                           std::size_t to,
                           std::vector<std::uint32_t> &lineStarts) {
  std::size_t p = from;
  while (p < to) {
    const std::size_t nl = findLineEndSimd(sql, p, false);
    if (nl >= to) break;
    lineStarts.push_back(static_cast<std::uint32_t>(nl + 1));
    p = nl + 1;
  }
}

std::string_view matchDollarQuoteTag(std::string_view sql, std::size_t pos) noexcept {
  const std::size_t n = sql.size();
  if (pos >= n || sql[pos] != '$') return {};
  if (pos + 1 < n && sql[pos + 1] == '$') return sql.substr(pos, 2);
  if (pos + 1 >= n || !isTagStart(static_cast<unsigned char>(sql[pos + 1]))) return {};
  std::size_t j = pos + 2;
  while (j < n && (j - pos) < 64 && isTagChar(static_cast<unsigned char>(sql[j]))) ++j;
  if (j < n && sql[j] == '$') return sql.substr(pos, j - pos + 1);
  return {};
}

} // namespace

StructuralIndexOptions structuralOptionsForDialect(compiler::Dialect dialect) noexcept {
  StructuralIndexOptions opts;
  const auto &spec = compiler::dialectSpecFor(dialect);
  opts.allowBackslashEscape = spec.isFamily(compiler::DialectFamily::MySql) ||
                              spec.isFamily(compiler::DialectFamily::Postgres);
  opts.allowHashLineComment = spec.isFamily(compiler::DialectFamily::MySql);
  opts.allowNestedBlockComment = spec.isFamily(compiler::DialectFamily::Postgres) ||
                                 spec.isFamily(compiler::DialectFamily::Oracle) ||
                                 spec.isFamily(compiler::DialectFamily::SqlServer);
  opts.allowDollarQuote = spec.isFamily(compiler::DialectFamily::Postgres);
  opts.allowBacktickIdent = spec.isFamily(compiler::DialectFamily::MySql);
  opts.allowBracketIdent = spec.isFamily(compiler::DialectFamily::SqlServer);
  (void)eqMask16;
  return opts;
}

StructuralIndex buildStructuralIndex(std::string_view sql,
                                     const StructuralIndexOptions &options) {
  StructuralIndex result;
  result.backendName = activeSimdBackendName();
  result.bytesScanned = sql.size();
  result.lineStarts.push_back(0);
  if (sql.empty()) return result;

  const std::size_t n = sql.size();
  std::size_t pos = 0;
  std::size_t stmtStart = 0;
  std::vector<std::uint32_t> parenStack;

  auto handleStructuralAt = [&](std::size_t p) -> std::size_t {
    const char c = sql[p];
    if (c == '\n') {
      result.lineStarts.push_back(static_cast<std::uint32_t>(p + 1));
      return p + 1;
    }
    if (c == ';') {
      if (parenStack.empty()) {
        pushTrimmedStatement(sql, stmtStart, p, options.maxStatements, result.statements);
        stmtStart = p + 1;
      }
      return p + 1;
    }
    if (c == '(') {
      if (options.collectParenPairs) parenStack.push_back(static_cast<std::uint32_t>(p));
      return p + 1;
    }
    if (c == ')') {
      if (options.collectParenPairs) {
        if (parenStack.empty()) {
          result.unmatchedCloses.push_back(static_cast<std::uint32_t>(p));
        } else {
          const std::uint32_t openP = parenStack.back();
          parenStack.pop_back();
          result.parenPairs.push_back(ParenPair{openP, static_cast<std::uint32_t>(p),
                                             static_cast<std::uint16_t>(parenStack.size())});
        }
      }
      return p + 1;
    }
    if (c == '\'' || c == '"' || (c == '`' && options.allowBacktickIdent)) {
      const char q = c;
      const bool bs = (q != '`' && options.allowBackslashEscape);
      ++result.stringLiteralCount;
      std::size_t cur = p + 1;
      while (cur < n) {
        const std::size_t hit = skipPlainQuotedSimd(sql, cur, q, bs);
        recordNewlinesInRange(sql, cur, hit, result.lineStarts);
        if (hit >= n) return n;
        if (bs && sql[hit] == '\\') {
          if (hit + 1 < n && sql[hit + 1] == '\n') {
            result.lineStarts.push_back(static_cast<std::uint32_t>(hit + 2));
          }
          cur = (hit + 2 <= n) ? hit + 2 : n;
          continue;
        }
        if (hit + 1 < n && sql[hit + 1] == q) {
          cur = hit + 2;
          continue;
        }
        return hit + 1;
      }
      return n;
    }
    if (c == '[' && options.allowBracketIdent) {
      std::size_t cur = p + 1;
      while (cur < n) {
        if (sql[cur] == '\n') result.lineStarts.push_back(static_cast<std::uint32_t>(cur + 1));
        if (sql[cur] == ']') {
          if (cur + 1 < n && sql[cur + 1] == ']') { cur += 2; continue; }
          return cur + 1;
        }
        ++cur;
      }
      return n;
    }
    if (c == '-' && p + 1 < n && sql[p + 1] == '-') {
      ++result.commentCount;
      const std::size_t nl = findLineEndSimd(sql, p + 2, false);
      if (nl < n) {
        result.lineStarts.push_back(static_cast<std::uint32_t>(nl + 1));
        return nl + 1;
      }
      return n;
    }
    if (c == '#' && options.allowHashLineComment) {
      ++result.commentCount;
      const std::size_t nl = findLineEndSimd(sql, p + 1, false);
      if (nl < n) {
        result.lineStarts.push_back(static_cast<std::uint32_t>(nl + 1));
        return nl + 1;
      }
      return n;
    }
    if (c == '/' && p + 1 < n && sql[p + 1] == '*') {
      ++result.commentCount;
      int depth = 1;
      std::size_t cur = p + 2;
      while (cur < n && depth > 0) {
        const std::size_t hit = findBlockCommentInterestSimd(sql, cur, options.allowNestedBlockComment);
        recordNewlinesInRange(sql, cur, hit, result.lineStarts);
        if (hit >= n) return n;
        if (sql[hit] == '*' && hit + 1 < n && sql[hit + 1] == '/') {
          --depth;
          cur = hit + 2;
        } else if (options.allowNestedBlockComment && sql[hit] == '/' && hit + 1 < n && sql[hit + 1] == '*') {
          ++depth;
          cur = hit + 2;
        } else {
          cur = hit + 1;
        }
      }
      return cur;
    }
    if (c == '$' && options.allowDollarQuote) {
      const std::string_view tag = matchDollarQuoteTag(sql, p);
      if (!tag.empty()) {
        ++result.stringLiteralCount;
        const std::size_t closePos = sql.find(tag, p + tag.size());
        if (closePos == std::string_view::npos) {
          recordNewlinesInRange(sql, p + tag.size(), n, result.lineStarts);
          return n;
        }
        recordNewlinesInRange(sql, p + tag.size(), closePos, result.lineStarts);
        return closePos + tag.size();
      }
    }
    return p + 1;
  };

  while (pos < n) {
    if (pos + 64 <= n) {
      ++result.blocks64Scanned;
      std::uint64_t mask = structuralMask64(sql.data(), pos);
      const std::size_t blockEnd = pos + 64;
      while (mask != 0ULL) {
        const int bit = ctz64(mask);
        const std::size_t hit = pos + static_cast<std::size_t>(bit);
        if (hit >= blockEnd) break;
        const std::size_t next = handleStructuralAt(hit);
        if (next >= blockEnd) {
          pos = next;
          goto next_iter;
        }
        // Clear all bits strictly before next.
        const std::size_t rel = next - pos;
        mask &= (rel >= 64) ? 0ULL : (~0ULL << rel);
      }
      pos = blockEnd;
    next_iter:
      continue;
    }
    pos = handleStructuralAt(pos);
  }

  pushTrimmedStatement(sql, stmtStart, n, options.maxStatements, result.statements);
  for (std::uint32_t openP : parenStack) result.unmatchedOpens.push_back(openP);
  return result;
}

StructuralIndex buildStructuralIndex(std::string_view sql, compiler::Dialect dialect) {
  return buildStructuralIndex(sql, structuralOptionsForDialect(dialect));
}

std::vector<StructuralSpan> splitStatementsFast(std::string_view sql, compiler::Dialect dialect) {
  StructuralIndexOptions opts = structuralOptionsForDialect(dialect);
  opts.collectParenPairs = false;
  return buildStructuralIndex(sql, opts).statements;
}

} // namespace quesail::sql::simd
