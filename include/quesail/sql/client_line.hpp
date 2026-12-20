// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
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

// MySQL accepts whitespace and ASCII control characters after the two
// dashes. Keep this independent of the host locale and accept UTF-16 code
// units too, so the editor cannot mistake a non-ASCII byte for whitespace.
inline constexpr bool mySqlCommentSeparator(unsigned int ch) {
    return ch <= 0x20 || ch == 0x7f;
}

inline bool mySqlDashComment(std::string_view source, std::size_t pos) {
    return pos < source.size() && source.substr(pos, 2) == "--" &&
           (pos + 2 == source.size() || mySqlCommentSeparator(static_cast<unsigned char>(source[pos + 2])));
}

// Called only in unquoted text with the default delimiter. Limit short
// client commands to a line suffix, never a prefix of an arbitrary word.
// Keep the byte width for cursor mapping and for preserving \G versus \g.
inline std::size_t mySqlGoWidth(std::string_view source, std::size_t pos) {
    if (pos >= source.size() || source[pos] != '\\' || pos + 1 == source.size() ||
        (source[pos + 1] != 'G' && source[pos + 1] != 'g') ||
        (pos && source[pos - 1] == '\\')) return 0;
    const std::size_t width = pos + 2 < source.size() && source[pos + 2] == ';' ? 3 : 2;
    const auto tail = source.find_first_not_of(" \t", pos + width);
    if (tail == std::string_view::npos || source[tail] == '\r' || source[tail] == '\n' ||
        source[tail] == '#') return width;
    if (mySqlDashComment(source, tail)) return width;
    return 0;
}

// Some migration scripts restore the default terminator with no space.
// Only accept this exact command after switching away from semicolons.
inline bool compactMySqlReset(std::string_view line, std::string_view current) {
    return current != ";" && line.size() >= 10 && line[9] == ';' &&
           line.find_first_not_of(" \t\r\n", 10) == std::string_view::npos;
}

// The client splitter, formatter and script checker all rely on the lexer
// to skip quoted text and comments. A delimiter that itself starts a comment
// would hide its terminator from one or more of those passes.
inline bool supportedMySqlDelimiter(std::string_view value) {
    return !value.empty() && value.size() <= 16 && value.front() != '#' &&
           !mySqlDashComment(value, 0) && value.substr(0, 2) != "/*" &&
           value.find_first_of(" \t\r\n'\"`\\") == std::string_view::npos;
}
} // namespace quesail::sql::detail
