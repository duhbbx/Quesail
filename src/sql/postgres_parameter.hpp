#pragma once
#include <optional>
#include <string_view>

namespace quesail::sql::detail {
// PostgreSQL 15+ rejects an unquoted identifier immediately following a
// positional parameter. Both the frontend and the bind dialog see UTF-8.
inline bool postgresParameterHasJunk(std::string_view source, std::size_t end,
                                     std::optional<int> major) {
    if ((major && *major < 15) || end >= source.size()) return false;
    const auto ch = static_cast<unsigned char>(source[end]);
    return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_' || ch >= 128;
}
} // namespace quesail::sql::detail
