// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once

#include "client_line.hpp"

namespace quesail::sql::detail {
inline std::size_t sqlServerLineEnd(std::string_view source, std::size_t begin) {
    return clientLineEnd(source, begin);
}

// The caller has already excluded strings and comments and skipped indentation.
// Only consume a separator when the entire tail consists of comments and
// whitespace. Never drop a repeat count or the start of a multiline comment.
enum class GoLine { Other, Separator, Unsupported };
inline GoLine classifyGoLine(std::string_view line) {
    if (line.size() < 2 || (line[0] != 'G' && line[0] != 'g') ||
        (line[1] != 'O' && line[1] != 'o')) return GoLine::Other;
    std::size_t i = 2;
    while (i < line.size()) {
        if (line[i] == ' ' || line[i] == '\t' || line[i] == '\r') {
            ++i;
            continue;
        }
        if (line.substr(i, 2) == "--") return GoLine::Separator;
        if (line.substr(i, 2) != "/*")
            return i == 2 ? GoLine::Other : GoLine::Unsupported;
        i += 2;
        std::size_t depth = 1;
        while (depth && i < line.size()) {
            if (line.substr(i, 2) == "/*") { ++depth; i += 2; }
            else if (line.substr(i, 2) == "*/") { --depth; i += 2; }
            else ++i;
        }
        if (depth) return GoLine::Unsupported;
    }
    return GoLine::Separator;
}
inline bool sqlServerGoLine(std::string_view line) {
    return classifyGoLine(line) == GoLine::Separator;
}

inline bool sqlServerControlKeyword(std::string_view keyword, std::string_view previous,
                                    std::string_view next) {
    if (keyword == "WHILE" || keyword == "BREAK" || keyword == "CONTINUE" ||
        keyword == "RETURN" || keyword == "THROW" || keyword == "PRINT") return true;
    if (keyword == "BEGIN")
        return next != "TRAN" && next != "TRANSACTION" && next != "DISTRIBUTED" &&
               next != "CONVERSATION" && next != "DIALOG";
    if (keyword != "IF") return false;
    return next != "EXISTS" ||
        !(previous == "TABLE" || previous == "COLUMN" || previous == "CONSTRAINT" ||
          previous == "INDEX" || previous == "VIEW" ||
          previous == "SCHEMA" || previous == "PROCEDURE" || previous == "PROC" ||
          previous == "FUNCTION" || previous == "TRIGGER" || previous == "TYPE" ||
          previous == "DATABASE" || previous == "SYNONYM" || previous == "SEQUENCE" ||
          previous == "USER" || previous == "ROLE" || previous == "RULE" ||
          previous == "DEFAULT" || previous == "AGGREGATE" || previous == "POLICY");
}
}
