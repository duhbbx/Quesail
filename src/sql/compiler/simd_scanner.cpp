// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/simd_scanner.hpp"

#include <algorithm>
#include <cstdint>

#if defined(__BYTE_ORDER__) && defined(__ORDER_BIG_ENDIAN__) && \
    __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#  define QUESAIL_SQL_SIMD_BIG_ENDIAN 1
#else
#  define QUESAIL_SQL_SIMD_BIG_ENDIAN 0
#endif

#if (defined(__ARM_NEON) || defined(__aarch64__)) && !QUESAIL_SQL_SIMD_BIG_ENDIAN
#  define QUESAIL_SQL_SIMD_NEON 1
#  include <arm_neon.h>
#elif defined(__AVX2__) && !QUESAIL_SQL_SIMD_BIG_ENDIAN
#  define QUESAIL_SQL_SIMD_AVX2 1
#  include <immintrin.h>
#elif defined(__SSE2__) && !QUESAIL_SQL_SIMD_BIG_ENDIAN
#  define QUESAIL_SQL_SIMD_SSE2 1
#  include <emmintrin.h>
#else
#  define QUESAIL_SQL_SIMD_SCALAR 1
#endif

#if defined(_MSC_VER)
#  include <intrin.h>
#endif

namespace quesail::sql::simd {
namespace {

inline bool isAsciiWs(unsigned char b, bool includeVerticalTab) noexcept {
  return b == ' ' || b == '\t' || b == '\r' || b == '\n' || b == '\f' ||
         (includeVerticalTab && b == '\v');
}

inline bool isPlainAsciiWordByte(unsigned char b) noexcept {
  const unsigned char lo = static_cast<unsigned char>(b | 0x20u);
  return (lo >= 'a' && lo <= 'z') || (b >= '0' && b <= '9') || b == '_';
}

inline bool isPlainScriptByte(unsigned char b) noexcept {
  if (b <= 0x20u || b >= 0x80u) return false;
  switch (b) {
  case ';':
  case '\'':
  case '"':
  case '`':
  case '-':
  case '/':
  case '*':
  case '#':
  case '(':
  case ')':
  case '\\':
  case '$':
  case '!':
  case '[':
  case ']':
    return false;
  default:
    return true;
  }
}

#if defined(QUESAIL_SQL_SIMD_AVX2) || defined(QUESAIL_SQL_SIMD_SSE2)
inline unsigned ctz32(std::uint32_t v) noexcept {
#if defined(_MSC_VER)
  unsigned long idx = 0;
  _BitScanForward(&idx, v);
  return static_cast<unsigned>(idx);
#elif defined(__GNUC__) || defined(__clang__)
  return static_cast<unsigned>(__builtin_ctz(v));
#else
  unsigned n = 0;
  while ((v & 1u) == 0u) {
    v >>= 1;
    ++n;
  }
  return n;
#endif
}
#endif

#if defined(QUESAIL_SQL_SIMD_NEON)
inline unsigned ctz64(std::uint64_t v) noexcept {
#if defined(_MSC_VER) && defined(_M_ARM64)
  unsigned long idx = 0;
  _BitScanForward64(&idx, v);
  return static_cast<unsigned>(idx);
#elif defined(__GNUC__) || defined(__clang__)
  return static_cast<unsigned>(__builtin_ctzll(v));
#else
  unsigned n = 0;
  while ((v & 1ULL) == 0ULL) {
    v >>= 1;
    ++n;
  }
  return n;
#endif
}

// Converts a 16-lane all-0x00/0xFF NEON mask into a 64-bit nibble-packed mask
// (4 identical bits per byte lane, little-endian order).
inline std::uint64_t neonNibbleMask(uint8x16_t mask) noexcept {
  const uint8x8_t nib = vshrn_n_u16(vreinterpretq_u16_u8(mask), 4);
  return vget_lane_u64(vreinterpret_u64_u8(nib), 0);
}

// Returns true if any lane is 0xFF and writes the first matching lane index (0..15).
inline bool neonFirstSet(uint8x16_t mask, std::size_t &idx) noexcept {
  const std::uint64_t bits = neonNibbleMask(mask);
  if (bits == 0ULL) return false;
  idx = static_cast<std::size_t>(ctz64(bits) >> 2);
  return true;
}

// Returns true if any lane is 0x00 and writes the first non-matching lane index (0..15).
inline bool neonFirstClear(uint8x16_t mask, std::size_t &idx) noexcept {
  const std::uint64_t inv = ~neonNibbleMask(mask);
  if (inv == 0ULL) return false;
  idx = static_cast<std::size_t>(ctz64(inv) >> 2);
  return true;
}

// 16-byte nibble lookup for the 15 special ASCII script stop bytes.
// For b in 0x21..0x7F, (kLowLut[b & 0x0F] & kHighLut[b >> 4]) != 0 iff b is special.
inline uint8x16_t neonPlainScriptStopMask(uint8x16_t v) noexcept {
#if defined(__aarch64__)
  static constexpr std::uint8_t kLowLut[16] = {
      0x40u, // 0: '`' (0x60)
      0x04u, // 1: '!' (0x21)
      0x04u, // 2: '"' (0x22)
      0x04u, // 3: '#' (0x23)
      0x04u, // 4: '$' (0x24)
      0x00u, // 5
      0x00u, // 6
      0x04u, // 7: '\'' (0x27)
      0x04u, // 8: '(' (0x28)
      0x04u, // 9: ')' (0x29)
      0x04u, // A: '*' (0x2A)
      0x28u, // B: ';' (0x3B), '[' (0x5B)
      0x20u, // C: '\\' (0x5C)
      0x24u, // D: '-' (0x2D), ']' (0x5D)
      0x00u, // E
      0x04u, // F: '/' (0x2F)
  };
  static constexpr std::uint8_t kHighLut[16] = {
      0x01u, 0x02u, 0x04u, 0x08u, 0x10u, 0x20u, 0x40u, 0x80u,
      0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
  };
  const uint8x16_t loTbl = vld1q_u8(kLowLut);
  const uint8x16_t hiTbl = vld1q_u8(kHighLut);
  const uint8x16_t loIdx = vandq_u8(v, vdupq_n_u8(0x0Fu));
  const uint8x16_t hiIdx = vshrq_n_u8(v, 4);
  const uint8x16_t loBits = vqtbl1q_u8(loTbl, loIdx);
  const uint8x16_t hiBits = vqtbl1q_u8(hiTbl, hiIdx);
  const uint8x16_t isSpecial = vtstq_u8(loBits, hiBits);
#else
  uint8x16_t isSpecial = vceqq_u8(v, vdupq_n_u8(';'));
  isSpecial = vorrq_u8(isSpecial, vceqq_u8(v, vdupq_n_u8('\'')));
  isSpecial = vorrq_u8(isSpecial, vceqq_u8(v, vdupq_n_u8('"')));
  isSpecial = vorrq_u8(isSpecial, vceqq_u8(v, vdupq_n_u8('`')));
  isSpecial = vorrq_u8(isSpecial, vceqq_u8(v, vdupq_n_u8('-')));
  isSpecial = vorrq_u8(isSpecial, vceqq_u8(v, vdupq_n_u8('/')));
  isSpecial = vorrq_u8(isSpecial, vceqq_u8(v, vdupq_n_u8('*')));
  isSpecial = vorrq_u8(isSpecial, vceqq_u8(v, vdupq_n_u8('#')));
  isSpecial = vorrq_u8(isSpecial, vceqq_u8(v, vdupq_n_u8('(')));
  isSpecial = vorrq_u8(isSpecial, vceqq_u8(v, vdupq_n_u8(')')));
  isSpecial = vorrq_u8(isSpecial, vceqq_u8(v, vdupq_n_u8('\\')));
  isSpecial = vorrq_u8(isSpecial, vceqq_u8(v, vdupq_n_u8('$')));
  isSpecial = vorrq_u8(isSpecial, vceqq_u8(v, vdupq_n_u8('!')));
  isSpecial = vorrq_u8(isSpecial, vceqq_u8(v, vdupq_n_u8('[')));
  isSpecial = vorrq_u8(isSpecial, vceqq_u8(v, vdupq_n_u8(']')));
#endif
  const uint8x16_t isLowCtrl = vcleq_u8(v, vdupq_n_u8(0x20u));
  const uint8x16_t isHigh = vcgeq_u8(v, vdupq_n_u8(0x80u));
  return vorrq_u8(isSpecial, vorrq_u8(isLowCtrl, isHigh));
}

inline std::uint64_t neonHsumU8(uint8x16_t v) noexcept {
  const uint16x8_t s16 = vpaddlq_u8(v);
  const uint32x4_t s32 = vpaddlq_u16(s16);
  const uint64x2_t s64 = vpaddlq_u32(s32);
  return vgetq_lane_u64(s64, 0) + vgetq_lane_u64(s64, 1);
}
#endif

#if defined(QUESAIL_SQL_SIMD_AVX2)
// Unsigned byte range [lo..hi] using signed bias xor 0x80.
inline __m256i avx2RangeU8(__m256i v, unsigned char lo, unsigned char hi) noexcept {
  const __m256i bias = _mm256_set1_epi8(static_cast<char>(0x80u));
  const __m256i vb = _mm256_xor_si256(v, bias);
  const __m256i loM1 = _mm256_set1_epi8(static_cast<char>((lo - 1u) ^ 0x80u));
  const __m256i hiP1 = _mm256_set1_epi8(static_cast<char>((hi + 1u) ^ 0x80u));
  return _mm256_and_si256(_mm256_cmpgt_epi8(vb, loM1), _mm256_cmpgt_epi8(hiP1, vb));
}

inline __m256i avx2PlainScriptStopMask(__m256i v) noexcept {
  const __m256i loTbl = _mm256_setr_epi8(
      0x40, 0x04, 0x04, 0x04, 0x04, 0x00, 0x00, 0x04,
      0x04, 0x04, 0x04, 0x28, 0x20, 0x24, 0x00, 0x04,
      0x40, 0x04, 0x04, 0x04, 0x04, 0x00, 0x00, 0x04,
      0x04, 0x04, 0x04, 0x28, 0x20, 0x24, 0x00, 0x04);
  const __m256i hiTbl = _mm256_setr_epi8(
      0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, static_cast<char>(0x80),
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, static_cast<char>(0x80),
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);
  const __m256i loIdx = _mm256_and_si256(v, _mm256_set1_epi8(0x0F));
  const __m256i hiIdx = _mm256_and_si256(_mm256_srli_epi16(v, 4), _mm256_set1_epi8(0x0F));
  const __m256i loBits = _mm256_shuffle_epi8(loTbl, loIdx);
  const __m256i hiBits = _mm256_shuffle_epi8(hiTbl, hiIdx);
  const __m256i zero = _mm256_setzero_si256();
  const __m256i isSpecial =
      _mm256_xor_si256(_mm256_cmpeq_epi8(_mm256_and_si256(loBits, hiBits), zero),
                       _mm256_set1_epi8(-1));
  const __m256i bias = _mm256_set1_epi8(static_cast<char>(0x80u));
  const __m256i vb = _mm256_xor_si256(v, bias);
  const __m256i isLowCtrl = _mm256_cmpgt_epi8(_mm256_set1_epi8(static_cast<char>(0x21u ^ 0x80u)), vb);
  const __m256i isHigh = _mm256_cmpgt_epi8(zero, v);
  return _mm256_or_si256(isSpecial, _mm256_or_si256(isLowCtrl, isHigh));
}

inline std::uint64_t avx2HsumU64(__m256i s) noexcept {
  alignas(32) std::uint64_t lanes[4] = {};
  _mm256_storeu_si256(reinterpret_cast<__m256i *>(lanes), s);
  return lanes[0] + lanes[1] + lanes[2] + lanes[3];
}
#endif

#if defined(QUESAIL_SQL_SIMD_SSE2)
inline __m128i sse2RangeU8(__m128i v, unsigned char lo, unsigned char hi) noexcept {
  const __m128i bias = _mm_set1_epi8(static_cast<char>(0x80u));
  const __m128i vb = _mm_xor_si128(v, bias);
  const __m128i loM1 = _mm_set1_epi8(static_cast<char>((lo - 1u) ^ 0x80u));
  const __m128i hiP1 = _mm_set1_epi8(static_cast<char>((hi + 1u) ^ 0x80u));
  return _mm_and_si128(_mm_cmpgt_epi8(vb, loM1), _mm_cmpgt_epi8(hiP1, vb));
}

inline __m128i sse2PlainScriptStopMask(__m128i v) noexcept {
  const __m128i bias = _mm_set1_epi8(static_cast<char>(0x80u));
  const __m128i vb = _mm_xor_si128(v, bias);
  __m128i m = _mm_or_si128(
      _mm_cmpgt_epi8(_mm_set1_epi8(static_cast<char>(0x21u ^ 0x80u)), vb),
      _mm_cmpgt_epi8(_mm_setzero_si128(), v));
  m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8(';')));
  m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('\'')));
  m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('"')));
  m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('`')));
  m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('-')));
  m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('/')));
  m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('*')));
  m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('#')));
  m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('(')));
  m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8(')')));
  m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('\\')));
  m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('$')));
  m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('!')));
  m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8('[')));
  m = _mm_or_si128(m, _mm_cmpeq_epi8(v, _mm_set1_epi8(']')));
  return m;
}
#endif

} // namespace

const char *activeSimdBackendName() noexcept {
#if defined(QUESAIL_SQL_SIMD_NEON)
  return "NEON";
#elif defined(QUESAIL_SQL_SIMD_AVX2)
  return "AVX2";
#elif defined(QUESAIL_SQL_SIMD_SSE2)
  return "SSE2";
#else
  return "Scalar";
#endif
}

// ---------------------------------------------------------------------------
// 1. skipAsciiWhitespace
// ---------------------------------------------------------------------------

std::size_t skipAsciiWhitespaceScalar(std::string_view s, std::size_t pos,
                                      bool includeVerticalTab) noexcept {
  const std::size_t n = s.size();
  while (pos < n && isAsciiWs(static_cast<unsigned char>(s[pos]), includeVerticalTab)) {
    ++pos;
  }
  return pos;
}

std::size_t skipAsciiWhitespaceSimd(std::string_view s, std::size_t pos,
                                    bool includeVerticalTab) noexcept {
  const std::size_t n = s.size();
  if (pos >= n) return n;
  const auto *data = reinterpret_cast<const unsigned char *>(s.data());

#if defined(QUESAIL_SQL_SIMD_NEON)
  const uint8x16_t vSpace = vdupq_n_u8(' ');
  const uint8x16_t vTab = vdupq_n_u8('\t');
  const uint8x16_t vCr = vdupq_n_u8('\r');
  const uint8x16_t vVt = vdupq_n_u8('\v');
  while (pos + 16 <= n) {
    const uint8x16_t v = vld1q_u8(data + pos);
    uint8x16_t ctrl = vandq_u8(vcgeq_u8(v, vTab), vcleq_u8(v, vCr));
    if (!includeVerticalTab) {
      ctrl = vandq_u8(ctrl, vmvnq_u8(vceqq_u8(v, vVt)));
    }
    const uint8x16_t ws = vorrq_u8(vceqq_u8(v, vSpace), ctrl);
    std::size_t idx = 0;
    if (neonFirstClear(ws, idx)) return pos + idx;
    pos += 16;
  }
#elif defined(QUESAIL_SQL_SIMD_AVX2)
  const __m256i vSpace = _mm256_set1_epi8(' ');
  const __m256i vVt = _mm256_set1_epi8('\v');
  const __m256i allOnes = _mm256_set1_epi8(-1);
  while (pos + 32 <= n) {
    const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(data + pos));
    __m256i ctrl = avx2RangeU8(v, '\t', '\r');
    if (!includeVerticalTab) {
      ctrl = _mm256_andnot_si256(_mm256_cmpeq_epi8(v, vVt), ctrl);
    }
    const __m256i ws = _mm256_or_si256(_mm256_cmpeq_epi8(v, vSpace), ctrl);
    const std::uint32_t nonWs =
        static_cast<std::uint32_t>(_mm256_movemask_epi8(_mm256_xor_si256(ws, allOnes)));
    if (nonWs != 0u) return pos + static_cast<std::size_t>(ctz32(nonWs));
    pos += 32;
  }
#elif defined(QUESAIL_SQL_SIMD_SSE2)
  const __m128i vSpace = _mm_set1_epi8(' ');
  const __m128i vVt = _mm_set1_epi8('\v');
  const __m128i allOnes = _mm_set1_epi8(-1);
  while (pos + 16 <= n) {
    const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i *>(data + pos));
    __m128i ctrl = sse2RangeU8(v, '\t', '\r');
    if (!includeVerticalTab) {
      ctrl = _mm_andnot_si128(_mm_cmpeq_epi8(v, vVt), ctrl);
    }
    const __m128i ws = _mm_or_si128(_mm_cmpeq_epi8(v, vSpace), ctrl);
    const std::uint32_t nonWs =
        static_cast<std::uint32_t>(_mm_movemask_epi8(_mm_xor_si128(ws, allOnes)));
    if (nonWs != 0u) return pos + static_cast<std::size_t>(ctz32(nonWs));
    pos += 16;
  }
#else
  (void)data;
#endif

  return skipAsciiWhitespaceScalar(s, pos, includeVerticalTab);
}

// ---------------------------------------------------------------------------
// 2. findLineEnd
// ---------------------------------------------------------------------------

std::size_t findLineEndScalar(std::string_view s, std::size_t pos, bool stopOnCr) noexcept {
  const std::size_t n = s.size();
  while (pos < n) {
    const char ch = s[pos];
    if (ch == '\n' || (stopOnCr && ch == '\r')) return pos;
    ++pos;
  }
  return n;
}

std::size_t findLineEndSimd(std::string_view s, std::size_t pos, bool stopOnCr) noexcept {
  const std::size_t n = s.size();
  if (pos >= n) return n;
  const auto *data = reinterpret_cast<const unsigned char *>(s.data());

#if defined(QUESAIL_SQL_SIMD_NEON)
  const uint8x16_t vLf = vdupq_n_u8('\n');
  const uint8x16_t vCr = vdupq_n_u8('\r');
  while (pos + 16 <= n) {
    const uint8x16_t v = vld1q_u8(data + pos);
    uint8x16_t hit = vceqq_u8(v, vLf);
    if (stopOnCr) hit = vorrq_u8(hit, vceqq_u8(v, vCr));
    std::size_t idx = 0;
    if (neonFirstSet(hit, idx)) return pos + idx;
    pos += 16;
  }
#elif defined(QUESAIL_SQL_SIMD_AVX2)
  const __m256i vLf = _mm256_set1_epi8('\n');
  const __m256i vCr = _mm256_set1_epi8('\r');
  while (pos + 32 <= n) {
    const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(data + pos));
    __m256i hit = _mm256_cmpeq_epi8(v, vLf);
    if (stopOnCr) hit = _mm256_or_si256(hit, _mm256_cmpeq_epi8(v, vCr));
    const std::uint32_t mask = static_cast<std::uint32_t>(_mm256_movemask_epi8(hit));
    if (mask != 0u) return pos + static_cast<std::size_t>(ctz32(mask));
    pos += 32;
  }
#elif defined(QUESAIL_SQL_SIMD_SSE2)
  const __m128i vLf = _mm_set1_epi8('\n');
  const __m128i vCr = _mm_set1_epi8('\r');
  while (pos + 16 <= n) {
    const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i *>(data + pos));
    __m128i hit = _mm_cmpeq_epi8(v, vLf);
    if (stopOnCr) hit = _mm_or_si128(hit, _mm_cmpeq_epi8(v, vCr));
    const std::uint32_t mask = static_cast<std::uint32_t>(_mm_movemask_epi8(hit));
    if (mask != 0u) return pos + static_cast<std::size_t>(ctz32(mask));
    pos += 16;
  }
#else
  (void)data;
#endif

  return findLineEndScalar(s, pos, stopOnCr);
}

// ---------------------------------------------------------------------------
// 3. findBlockCommentInterest
// ---------------------------------------------------------------------------

std::size_t findBlockCommentInterestScalar(std::string_view s, std::size_t pos,
                                           bool nested) noexcept {
  const std::size_t n = s.size();
  while (pos < n) {
    const char ch = s[pos];
    if (ch == '*' || (nested && ch == '/')) return pos;
    ++pos;
  }
  return n;
}

std::size_t findBlockCommentInterestSimd(std::string_view s, std::size_t pos,
                                         bool nested) noexcept {
  const std::size_t n = s.size();
  if (pos >= n) return n;
  const auto *data = reinterpret_cast<const unsigned char *>(s.data());

#if defined(QUESAIL_SQL_SIMD_NEON)
  const uint8x16_t vStar = vdupq_n_u8('*');
  const uint8x16_t vSlash = vdupq_n_u8('/');
  while (pos + 16 <= n) {
    const uint8x16_t v = vld1q_u8(data + pos);
    uint8x16_t hit = vceqq_u8(v, vStar);
    if (nested) hit = vorrq_u8(hit, vceqq_u8(v, vSlash));
    std::size_t idx = 0;
    if (neonFirstSet(hit, idx)) return pos + idx;
    pos += 16;
  }
#elif defined(QUESAIL_SQL_SIMD_AVX2)
  const __m256i vStar = _mm256_set1_epi8('*');
  const __m256i vSlash = _mm256_set1_epi8('/');
  while (pos + 32 <= n) {
    const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(data + pos));
    __m256i hit = _mm256_cmpeq_epi8(v, vStar);
    if (nested) hit = _mm256_or_si256(hit, _mm256_cmpeq_epi8(v, vSlash));
    const std::uint32_t mask = static_cast<std::uint32_t>(_mm256_movemask_epi8(hit));
    if (mask != 0u) return pos + static_cast<std::size_t>(ctz32(mask));
    pos += 32;
  }
#elif defined(QUESAIL_SQL_SIMD_SSE2)
  const __m128i vStar = _mm_set1_epi8('*');
  const __m128i vSlash = _mm_set1_epi8('/');
  while (pos + 16 <= n) {
    const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i *>(data + pos));
    __m128i hit = _mm_cmpeq_epi8(v, vStar);
    if (nested) hit = _mm_or_si128(hit, _mm_cmpeq_epi8(v, vSlash));
    const std::uint32_t mask = static_cast<std::uint32_t>(_mm_movemask_epi8(hit));
    if (mask != 0u) return pos + static_cast<std::size_t>(ctz32(mask));
    pos += 16;
  }
#else
  (void)data;
#endif

  return findBlockCommentInterestScalar(s, pos, nested);
}

// ---------------------------------------------------------------------------
// 4. skipPlainQuoted
// ---------------------------------------------------------------------------

std::size_t skipPlainQuotedScalar(std::string_view s, std::size_t pos, char quote,
                                  bool backslashEscapes) noexcept {
  const std::size_t n = s.size();
  while (pos < n) {
    const char ch = s[pos];
    if (ch == quote || (backslashEscapes && ch == '\\')) return pos;
    ++pos;
  }
  return n;
}

std::size_t skipPlainQuotedSimd(std::string_view s, std::size_t pos, char quote,
                                bool backslashEscapes) noexcept {
  const std::size_t n = s.size();
  if (pos >= n) return n;
  const auto *data = reinterpret_cast<const unsigned char *>(s.data());

#if defined(QUESAIL_SQL_SIMD_NEON)
  const uint8x16_t vQuote = vdupq_n_u8(static_cast<unsigned char>(quote));
  const uint8x16_t vSlash = vdupq_n_u8('\\');
  while (pos + 16 <= n) {
    const uint8x16_t v = vld1q_u8(data + pos);
    uint8x16_t hit = vceqq_u8(v, vQuote);
    if (backslashEscapes) hit = vorrq_u8(hit, vceqq_u8(v, vSlash));
    std::size_t idx = 0;
    if (neonFirstSet(hit, idx)) return pos + idx;
    pos += 16;
  }
#elif defined(QUESAIL_SQL_SIMD_AVX2)
  const __m256i vQuote = _mm256_set1_epi8(quote);
  const __m256i vSlash = _mm256_set1_epi8('\\');
  while (pos + 32 <= n) {
    const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(data + pos));
    __m256i hit = _mm256_cmpeq_epi8(v, vQuote);
    if (backslashEscapes) hit = _mm256_or_si256(hit, _mm256_cmpeq_epi8(v, vSlash));
    const std::uint32_t mask = static_cast<std::uint32_t>(_mm256_movemask_epi8(hit));
    if (mask != 0u) return pos + static_cast<std::size_t>(ctz32(mask));
    pos += 32;
  }
#elif defined(QUESAIL_SQL_SIMD_SSE2)
  const __m128i vQuote = _mm_set1_epi8(quote);
  const __m128i vSlash = _mm_set1_epi8('\\');
  while (pos + 16 <= n) {
    const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i *>(data + pos));
    __m128i hit = _mm_cmpeq_epi8(v, vQuote);
    if (backslashEscapes) hit = _mm_or_si128(hit, _mm_cmpeq_epi8(v, vSlash));
    const std::uint32_t mask = static_cast<std::uint32_t>(_mm_movemask_epi8(hit));
    if (mask != 0u) return pos + static_cast<std::size_t>(ctz32(mask));
    pos += 16;
  }
#else
  (void)data;
#endif

  return skipPlainQuotedScalar(s, pos, quote, backslashEscapes);
}

// ---------------------------------------------------------------------------
// 5. skipPlainAsciiWord
// ---------------------------------------------------------------------------

std::size_t skipPlainAsciiWordScalar(std::string_view s, std::size_t pos) noexcept {
  const std::size_t n = s.size();
  while (pos < n && isPlainAsciiWordByte(static_cast<unsigned char>(s[pos]))) {
    ++pos;
  }
  return pos;
}

std::size_t skipPlainAsciiWordSimd(std::string_view s, std::size_t pos) noexcept {
  const std::size_t n = s.size();
  if (pos >= n) return n;
  const auto *data = reinterpret_cast<const unsigned char *>(s.data());

#if defined(QUESAIL_SQL_SIMD_NEON)
  const uint8x16_t vCase = vdupq_n_u8(0x20u);
  const uint8x16_t vA = vdupq_n_u8('a');
  const uint8x16_t vZ = vdupq_n_u8('z');
  const uint8x16_t v0 = vdupq_n_u8('0');
  const uint8x16_t v9 = vdupq_n_u8('9');
  const uint8x16_t vUnderscore = vdupq_n_u8('_');
  while (pos + 16 <= n) {
    const uint8x16_t v = vld1q_u8(data + pos);
    const uint8x16_t lo = vorrq_u8(v, vCase);
    const uint8x16_t isAlpha = vandq_u8(vcgeq_u8(lo, vA), vcleq_u8(lo, vZ));
    const uint8x16_t isDigit = vandq_u8(vcgeq_u8(v, v0), vcleq_u8(v, v9));
    const uint8x16_t ok = vorrq_u8(vorrq_u8(isAlpha, isDigit), vceqq_u8(v, vUnderscore));
    std::size_t idx = 0;
    if (neonFirstClear(ok, idx)) return pos + idx;
    pos += 16;
  }
#elif defined(QUESAIL_SQL_SIMD_AVX2)
  const __m256i vCase = _mm256_set1_epi8(0x20);
  const __m256i vUnderscore = _mm256_set1_epi8('_');
  const __m256i allOnes = _mm256_set1_epi8(-1);
  while (pos + 32 <= n) {
    const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(data + pos));
    const __m256i lo = _mm256_or_si256(v, vCase);
    const __m256i isAlpha = avx2RangeU8(lo, 'a', 'z');
    const __m256i isDigit = avx2RangeU8(v, '0', '9');
    const __m256i ok =
        _mm256_or_si256(_mm256_or_si256(isAlpha, isDigit), _mm256_cmpeq_epi8(v, vUnderscore));
    const std::uint32_t bad =
        static_cast<std::uint32_t>(_mm256_movemask_epi8(_mm256_xor_si256(ok, allOnes)));
    if (bad != 0u) return pos + static_cast<std::size_t>(ctz32(bad));
    pos += 32;
  }
#elif defined(QUESAIL_SQL_SIMD_SSE2)
  const __m128i vCase = _mm_set1_epi8(0x20);
  const __m128i vUnderscore = _mm_set1_epi8('_');
  const __m128i allOnes = _mm_set1_epi8(-1);
  while (pos + 16 <= n) {
    const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i *>(data + pos));
    const __m128i lo = _mm_or_si128(v, vCase);
    const __m128i isAlpha = sse2RangeU8(lo, 'a', 'z');
    const __m128i isDigit = sse2RangeU8(v, '0', '9');
    const __m128i ok =
        _mm_or_si128(_mm_or_si128(isAlpha, isDigit), _mm_cmpeq_epi8(v, vUnderscore));
    const std::uint32_t bad =
        static_cast<std::uint32_t>(_mm_movemask_epi8(_mm_xor_si128(ok, allOnes)));
    if (bad != 0u) return pos + static_cast<std::size_t>(ctz32(bad));
    pos += 16;
  }
#else
  (void)data;
#endif

  return skipPlainAsciiWordScalar(s, pos);
}

// ---------------------------------------------------------------------------
// 6. validateAsciiPrefix
// ---------------------------------------------------------------------------

std::size_t validateAsciiPrefixScalar(std::string_view s, std::size_t pos) noexcept {
  const std::size_t n = s.size();
  while (pos < n) {
    const unsigned char b = static_cast<unsigned char>(s[pos]);
    if (b == 0u || b >= 0x80u) return pos;
    ++pos;
  }
  return n;
}

std::size_t validateAsciiPrefixSimd(std::string_view s, std::size_t pos) noexcept {
  const std::size_t n = s.size();
  if (pos >= n) return n;
  const auto *data = reinterpret_cast<const unsigned char *>(s.data());

#if defined(QUESAIL_SQL_SIMD_NEON)
  const uint8x16_t vZero = vdupq_n_u8(0u);
  const uint8x16_t vHigh = vdupq_n_u8(0x80u);
  while (pos + 16 <= n) {
    const uint8x16_t v = vld1q_u8(data + pos);
    const uint8x16_t bad = vorrq_u8(vceqq_u8(v, vZero), vcgeq_u8(v, vHigh));
    std::size_t idx = 0;
    if (neonFirstSet(bad, idx)) return pos + idx;
    pos += 16;
  }
#elif defined(QUESAIL_SQL_SIMD_AVX2)
  const __m256i vOne = _mm256_set1_epi8(1);
  while (pos + 32 <= n) {
    const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(data + pos));
    // Signed byte < 1 iff byte == 0x00 or byte in 0x80..0xFF.
    const __m256i bad = _mm256_cmpgt_epi8(vOne, v);
    const std::uint32_t mask = static_cast<std::uint32_t>(_mm256_movemask_epi8(bad));
    if (mask != 0u) return pos + static_cast<std::size_t>(ctz32(mask));
    pos += 32;
  }
#elif defined(QUESAIL_SQL_SIMD_SSE2)
  const __m128i vOne = _mm_set1_epi8(1);
  while (pos + 16 <= n) {
    const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i *>(data + pos));
    const __m128i bad = _mm_cmpgt_epi8(vOne, v);
    const std::uint32_t mask = static_cast<std::uint32_t>(_mm_movemask_epi8(bad));
    if (mask != 0u) return pos + static_cast<std::size_t>(ctz32(mask));
    pos += 16;
  }
#else
  (void)data;
#endif

  return validateAsciiPrefixScalar(s, pos);
}

// ---------------------------------------------------------------------------
// 7. skipPlainScriptChars
// ---------------------------------------------------------------------------

std::size_t skipPlainScriptCharsScalar(std::string_view s, std::size_t pos) noexcept {
  const std::size_t n = s.size();
  while (pos < n && isPlainScriptByte(static_cast<unsigned char>(s[pos]))) {
    ++pos;
  }
  return pos;
}

std::size_t skipPlainScriptCharsSimd(std::string_view s, std::size_t pos) noexcept {
  const std::size_t n = s.size();
  if (pos >= n) return n;
  const auto *data = reinterpret_cast<const unsigned char *>(s.data());

#if defined(QUESAIL_SQL_SIMD_NEON)
  while (pos + 16 <= n) {
    const uint8x16_t v = vld1q_u8(data + pos);
    const uint8x16_t stop = neonPlainScriptStopMask(v);
    std::size_t idx = 0;
    if (neonFirstSet(stop, idx)) return pos + idx;
    pos += 16;
  }
#elif defined(QUESAIL_SQL_SIMD_AVX2)
  while (pos + 32 <= n) {
    const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(data + pos));
    const __m256i stop = avx2PlainScriptStopMask(v);
    const std::uint32_t mask = static_cast<std::uint32_t>(_mm256_movemask_epi8(stop));
    if (mask != 0u) return pos + static_cast<std::size_t>(ctz32(mask));
    pos += 32;
  }
#elif defined(QUESAIL_SQL_SIMD_SSE2)
  while (pos + 16 <= n) {
    const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i *>(data + pos));
    const __m128i stop = sse2PlainScriptStopMask(v);
    const std::uint32_t mask = static_cast<std::uint32_t>(_mm_movemask_epi8(stop));
    if (mask != 0u) return pos + static_cast<std::size_t>(ctz32(mask));
    pos += 16;
  }
#else
  (void)data;
#endif

  return skipPlainScriptCharsScalar(s, pos);
}

// ---------------------------------------------------------------------------
// 8. countNewlines
// ---------------------------------------------------------------------------

std::size_t countNewlinesScalar(std::string_view s, std::size_t begin, std::size_t end) noexcept {
  const std::size_t n = s.size();
  begin = std::min(begin, n);
  end = std::min(end, n);
  std::size_t count = 0;
  for (std::size_t i = begin; i < end; ++i) {
    if (s[i] == '\n') ++count;
  }
  return count;
}

std::size_t countNewlinesSimd(std::string_view s, std::size_t begin, std::size_t end) noexcept {
  const std::size_t n = s.size();
  begin = std::min(begin, n);
  end = std::min(end, n);
  if (begin >= end) return 0;

  std::size_t count = 0;
  std::size_t pos = begin;
  const auto *data = reinterpret_cast<const unsigned char *>(s.data());

#if defined(QUESAIL_SQL_SIMD_NEON)
  const uint8x16_t vLf = vdupq_n_u8('\n');
  while (pos + 16 <= end) {
    uint8x16_t acc = vdupq_n_u8(0u);
    int iters = 0;
    while (pos + 16 <= end && iters < 255) {
      const uint8x16_t v = vld1q_u8(data + pos);
      acc = vsubq_u8(acc, vceqq_u8(v, vLf));
      pos += 16;
      ++iters;
    }
    count += static_cast<std::size_t>(neonHsumU8(acc));
  }
#elif defined(QUESAIL_SQL_SIMD_AVX2)
  const __m256i vLf = _mm256_set1_epi8('\n');
  const __m256i zero = _mm256_setzero_si256();
  while (pos + 32 <= end) {
    __m256i acc = zero;
    int iters = 0;
    while (pos + 32 <= end && iters < 255) {
      const __m256i v = _mm256_loadu_si256(reinterpret_cast<const __m256i *>(data + pos));
      acc = _mm256_sub_epi8(acc, _mm256_cmpeq_epi8(v, vLf));
      pos += 32;
      ++iters;
    }
    count += static_cast<std::size_t>(avx2HsumU64(_mm256_sad_epu8(acc, zero)));
  }
#elif defined(QUESAIL_SQL_SIMD_SSE2)
  const __m128i vLf = _mm_set1_epi8('\n');
  const __m128i zero = _mm_setzero_si128();
  while (pos + 16 <= end) {
    __m128i acc = zero;
    int iters = 0;
    while (pos + 16 <= end && iters < 255) {
      const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i *>(data + pos));
      acc = _mm_sub_epi8(acc, _mm_cmpeq_epi8(v, vLf));
      pos += 16;
      ++iters;
    }
    const __m128i sad = _mm_sad_epu8(acc, zero);
    alignas(16) std::uint64_t lanes[2] = {};
    _mm_storeu_si128(reinterpret_cast<__m128i *>(lanes), sad);
    count += static_cast<std::size_t>(lanes[0] + lanes[1]);
  }
#else
  (void)data;
#endif

  return count + countNewlinesScalar(s, pos, end);
}

} // namespace quesail::sql::simd
