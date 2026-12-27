// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include <cstddef>
#include <string_view>

namespace quesail::sql::simd {

// Returns the compile-time selected SIMD backend: "NEON", "AVX2", "SSE2", or "Scalar".
const char *activeSimdBackendName() noexcept;

// 1. Advances past ASCII whitespace (' ', '\t', '\r', '\n', '\f', and '\v' when includeVerticalTab).
std::size_t skipAsciiWhitespaceScalar(std::string_view s, std::size_t pos,
                                      bool includeVerticalTab = false) noexcept;
std::size_t skipAsciiWhitespaceSimd(std::string_view s, std::size_t pos,
                                    bool includeVerticalTab = false) noexcept;

// 2. Finds the first '\n' (or '\r' when stopOnCr) at or after pos, or s.size().
std::size_t findLineEndScalar(std::string_view s, std::size_t pos, bool stopOnCr) noexcept;
std::size_t findLineEndSimd(std::string_view s, std::size_t pos, bool stopOnCr) noexcept;

// 3. Finds the first '*' (or '/' when nested) at or after pos, or s.size().
std::size_t findBlockCommentInterestScalar(std::string_view s, std::size_t pos,
                                           bool nested) noexcept;
std::size_t findBlockCommentInterestSimd(std::string_view s, std::size_t pos,
                                         bool nested) noexcept;

// 4. Finds the first quote byte (or '\\' when backslashEscapes) at or after pos, or s.size().
std::size_t skipPlainQuotedScalar(std::string_view s, std::size_t pos, char quote,
                                  bool backslashEscapes) noexcept;
std::size_t skipPlainQuotedSimd(std::string_view s, std::size_t pos, char quote,
                                bool backslashEscapes) noexcept;

// 5. Advances past [A-Za-z0-9_] runs starting at pos.
std::size_t skipPlainAsciiWordScalar(std::string_view s, std::size_t pos) noexcept;
std::size_t skipPlainAsciiWordSimd(std::string_view s, std::size_t pos) noexcept;

// 6. Advances while every byte is strictly in 0x01..0x7F (valid non-NUL ASCII).
std::size_t validateAsciiPrefixScalar(std::string_view s, std::size_t pos) noexcept;
std::size_t validateAsciiPrefixSimd(std::string_view s, std::size_t pos) noexcept;

// 7. Advances past plain script characters, stopping on bytes <= 0x20, >= 0x80, or any of
//    ; ' " ` - / * # ( ) \ $ ! [ ]
std::size_t skipPlainScriptCharsScalar(std::string_view s, std::size_t pos) noexcept;
std::size_t skipPlainScriptCharsSimd(std::string_view s, std::size_t pos) noexcept;

// 8. Counts '\n' bytes in the half-open clamped range [begin, end).
std::size_t countNewlinesScalar(std::string_view s, std::size_t begin, std::size_t end) noexcept;
std::size_t countNewlinesSimd(std::string_view s, std::size_t begin, std::size_t end) noexcept;

} // namespace quesail::sql::simd
