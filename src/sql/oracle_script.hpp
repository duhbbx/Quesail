#pragma once
#include <cstddef>
#include <optional>
#include <string_view>

namespace quesail::sql::detail {
// Input begins at the first non-blank character outside a literal or comment.
// Keep "/ -- divisor" inside an unfinished arithmetic expression.
inline bool oracleSlashLine(std::string_view line, bool afterTerminator) {
    if (line.empty() || line.front() != '/') return false;
    const auto tail = line.find_first_not_of(" \t\r", 1);
    if (tail == std::string_view::npos) return true;
    if (!afterTerminator) return false;
    if (line.substr(tail, 2) == "--") return true;
    if (line.substr(tail, 2) != "/*") return false;
    const auto end = line.find("*/", tail + 2);
    return end != std::string_view::npos && line.find_first_not_of(" \t\r", end + 2) == std::string_view::npos;
}
}

namespace quesail::sql::compiler {
// Only a complete outer PL/SQL block can delimit SQL without a slash.
std::optional<std::size_t> oraclePlSqlBlockEnd(std::string_view source, bool packageSpec);
}
