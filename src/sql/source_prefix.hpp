#pragma once

#include <cstddef>
#include <string_view>

namespace quesail::sql::detail {
// Keep offsets in the original UTF-8 buffer. A leading encoding signature
// isn't an identifier, and must not prefix the first client command.
inline constexpr std::size_t sqlTextStart(std::string_view source) {
    return source.substr(0, 3) == "\xEF\xBB\xBF" ? 3 : 0;
}
} // namespace quesail::sql::detail
