#pragma once
#include <cstddef>
#include <string_view>

namespace quesail::sql::detail {
// Index of the delimiter relative to the start of q'X or Oracle nq'X.
// The script splitter and compiler must agree before looking for semicolons.
inline std::size_t alternativeQuoteOffset(std::string_view text, bool oracle) {
    const std::size_t q = oracle && !text.empty() && (text[0] == 'n' || text[0] == 'N') ? 1 : 0;
    return text.size() > q + 2 && (text[q] == 'q' || text[q] == 'Q') && text[q+1] == '\''
        ? q + 2 : 0;
}
} // namespace quesail::sql::detail
