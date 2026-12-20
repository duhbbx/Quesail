// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include <cstddef>
#include <string>
#include <string_view>

namespace quesail::sql::detail {
// Index of the delimiter relative to the start of q'X or Oracle nq'X.
// The script splitter and compiler must agree before looking for semicolons.
inline std::size_t alternativeQuoteOffset(std::string_view text, bool oracle) {
    const std::size_t q = oracle && !text.empty() && (text[0] == 'n' || text[0] == 'N') ? 1 : 0;
    return text.size() > q + 2 && (text[q] == 'q' || text[q] == 'Q') && text[q+1] == '\''
        ? q + 2 : 0;
}

struct AlternativeQuote {
    std::size_t payloadOffset;
    std::string terminator;
};

// The offset is from alternativeQuoteOffset. A delimiter is a single
// character, not a byte. Bound the scan even on incomplete editor input.
inline AlternativeQuote alternativeQuote(std::string_view text, std::size_t offset) {
    auto end = offset + 1;
    while (end < text.size() && end - offset < 4 &&
           (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80)
        ++end;
    switch (text[offset]) {
    case '[': return {end, "]'"};
    case '(': return {end, ")'"};
    case '{': return {end, "}'"};
    case '<': return {end, ">'"};
    default: return {end, std::string(text.substr(offset, end - offset)) + "'"};
    }
}
} // namespace quesail::sql::detail
