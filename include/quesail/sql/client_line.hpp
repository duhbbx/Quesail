#pragma once

#include <string_view>

namespace quesail::sql::detail {
// Use the last byte of CRLF as the boundary, just as for LF-only files.
// A lone CR must also terminate a directive or its line comment could
// consume the next batch. No normalization of the original byte offsets.
inline std::size_t clientLineEnd(std::string_view source, std::size_t begin) {
    auto end = source.find_first_of("\r\n", begin);
    if (end == std::string_view::npos) return source.size();
    if (source[end] == '\r' && end + 1 < source.size() && source[end + 1] == '\n') ++end;
    return end;
}

// The client splitter, formatter and script checker all rely on the lexer
// to skip quoted text and comments. A delimiter that itself starts a comment
// would hide its terminator from one or more of those passes.
inline bool supportedMySqlDelimiter(std::string_view value) {
    return !value.empty() && value.size() <= 16 && value.front() != '#' &&
           value != "--" && value.substr(0, 2) != "/*" &&
           value.find_first_of(" \t\r\n'\"`\\") == std::string_view::npos;
}
} // namespace quesail::sql::detail
