// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

namespace quesail::sql::detail {
// Script boundaries, compiler tokens and statement guards must protect the
// same bytes. Positions are offsets in the original UTF-8 buffer.
enum class ClickHouseRegionKind { String, Identifier, LineComment, BlockComment, InvalidHash };
struct ClickHouseRegion {
  ClickHouseRegionKind kind;
  std::size_t end;
  std::size_t delimiter = 0;
  bool closed = true;
  bool escaped = false;
  std::size_t commentDepth = 0;
};
inline bool clickHouseWordByte(char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
         (c >= '0' && c <= '9') || c == '_';
}

// A dot after a value starts a tuple lookup. A following ordinal must
// stop before the next dot, even with comments between path components.
struct ClickHouseNumberContext {
  bool afterValue = false;
  bool ordinal = false;
  bool afterDot = false;
  void observe(bool atom, std::string_view symbol) {
    ordinal = symbol == "." || (afterDot && symbol == "-");
    afterDot = symbol == ".";
    afterValue = atom || symbol == ")" || symbol == "]" || symbol == "}";
  }
};

struct ClickHouseNumber {
  std::size_t end;
  unsigned base;
  bool valid;
};

// Consume separators only between digits in the same component. Preserve
// offsets for highlighting, formatting and diagnostics, even on a bad suffix.
inline std::optional<ClickHouseNumber> clickHouseNumber(
    std::string_view text, std::size_t begin, const ClickHouseNumberContext &context) {
  const auto digit = [](char c, unsigned base) {
    if (c >= '0' && c <= '9') return unsigned(c - '0') < base;
    return base == 16 && ((c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'));
  };
  if (begin >= text.size() || (!digit(text[begin], 10) &&
      !(!context.afterValue && text[begin] == '.' && begin + 1 < text.size() && digit(text[begin + 1], 10)))) return {};
  auto i = begin;
  unsigned base = 10;
  if (!context.ordinal && text[i] == '0' && i + 1 < text.size()) {
    const auto prefix = text[i + 1];
    if (prefix == 'x' || prefix == 'X') base = 16;
    else if (prefix == 'b' || prefix == 'B') base = 2;
    if (base != 10) i += 2;
  }
  const auto digits = [&](unsigned radix) {
    const auto start = i;
    while (i < text.size()) {
      if (digit(text[i], radix)) ++i;
      else if (text[i] == '_' && i > start && i + 1 < text.size() && digit(text[i + 1], radix)) i += 2;
      else break;
    }
    return start != i;
  };
  bool valid = digits(base);
  if (!context.ordinal && base == 10 && i < text.size() && text[i] == '.') {
    ++i;
    valid = digits(10) || valid;
  }
  if (!context.ordinal && base == 10 && i < text.size() && (text[i] == 'e' || text[i] == 'E')) {
    ++i;
    if (i < text.size() && (text[i] == '+' || text[i] == '-')) ++i;
    valid = digits(10) && valid;
  }
  if (i < text.size() && clickHouseWordByte(text[i])) {
    valid = false;
    while (i < text.size() && clickHouseWordByte(text[i])) ++i;
  }
  return ClickHouseNumber{i, base, valid};
}

// Count bytes rather than replacing Unicode separators, so offsets still
// address the original editor text (including pasted nonbreaking spaces).
inline std::size_t clickHouseSpaceWidth(std::string_view text) {
  if (text.size() < 2) return 0;
  if (text[0] == '\xc2' && (text[1] == '\x85' || text[1] == '\xa0')) return 2;
  if (text.size() < 3) return 0;
  const auto triplet = text.substr(0, 3);
  if (triplet == "\xe1\xa0\x8e" || triplet == "\xe3\x80\x80" || triplet == "\xef\xbb\xbf" ||
      triplet == "\xe2\x81\x9f" || triplet == "\xe2\x81\xa0") return 3;
  if (text[0] != '\xe2' || text[1] != '\x80') return 0;
  const auto last = static_cast<unsigned char>(text[2]);
  return ((last >= 0x80 && last <= 0x8d) || last == 0xa8 || last == 0xa9 || last == 0xaf) ? 3 : 0;
}

// Resume just after the opening delimiter, or at a physical line start
// with the outstanding nesting depth from the previous line.
inline ClickHouseRegion clickHouseBlockComment(std::string_view source, std::size_t i, std::size_t depth) {
  while (i < source.size() && depth) {
    if (source[i] == '/' && source.substr(i, 2) == "/*") {
      ++depth;
      i += 2;
    } else if (source[i] == '*' && source.substr(i, 2) == "*/") {
      --depth;
      i += 2;
    } else ++i;
  }
  return {ClickHouseRegionKind::BlockComment, i, 0, depth == 0, false, depth};
}

inline std::optional<ClickHouseRegion> clickHouseRegion(std::string_view source, std::size_t begin) {
  using Kind = ClickHouseRegionKind;
  if (begin >= source.size()) return {};
  const auto head = source.substr(begin, 2);
  if (head == "--" || head == "//" || head == "# " || head == "#!") {
    const auto lf = source.find('\n', begin + 2);
    return ClickHouseRegion{Kind::LineComment, lf == source.npos ? source.size() : lf};
  }
  if (source[begin] == '#') return ClickHouseRegion{Kind::InvalidHash, begin + 1};
  if (head == "/*") return clickHouseBlockComment(source, begin + 2, 1);
  const auto raw = [&](Kind kind, std::string_view close) {
    const auto end = source.find(close, begin + close.size());
    return ClickHouseRegion{kind, end == source.npos ? source.size() : end + close.size(),
                            close.size(), end != source.npos};
  };
  const auto quote = source[begin];
  if (quote == '$') {
    auto i = begin + 1;
    while (i < source.size() && clickHouseWordByte(source[i])) ++i;
    if (i == source.size() || source[i] != '$') return {};
    // Protect an unfinished heredoc through EOF. A client must never submit
    // the text after an internal semicolon as a second statement.
    return raw(Kind::String, source.substr(begin, i + 1 - begin));
  }
  if (head == "\xe2\x80") {
    if (source.substr(begin, 3) == "\xe2\x80\x98") return raw(Kind::String, "\xe2\x80\x99");
    if (source.substr(begin, 3) == "\xe2\x80\x9c") return raw(Kind::Identifier, "\xe2\x80\x9d");
  }
  if (quote != '\'' && quote != '"' && quote != '`') return {};
  const auto kind = quote == '\'' ? Kind::String : Kind::Identifier;
  for (auto i = begin + 1; i < source.size();) {
    const auto ch = source[i++];
    if (ch == '\\') {
      if (i < source.size()) ++i;
    } else if (ch == quote) {
      if (i == source.size() || source[i] != quote) return ClickHouseRegion{kind, i, 1, true, true};
      ++i;
    }
  }
  return ClickHouseRegion{kind, source.size(), 1, false, true};
}

// Decode payload only when needed by the compiler. A backslash before a
// non-special character is significant in regular expressions and LIKE.
inline bool decodeClickHouseQuoted(std::string_view text, char quote, std::string &value) {
  const auto hex = [](char ch) {
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    return -1;
  };
  for (std::size_t i = 0; i < text.size();) {
    auto ch = text[i++];
    if (ch == quote && i < text.size() && text[i] == quote) ++i;
    else if (ch == '\\') {
      if (i == text.size()) return false;
      ch = text[i++];
      switch (ch) {
      case 'a': ch = '\a'; break;
      case 'b': ch = '\b'; break;
      case 'e': ch = '\x1b'; break;
      case 'f': ch = '\f'; break;
      case 'n': ch = '\n'; break;
      case 'r': ch = '\r'; break;
      case 't': ch = '\t'; break;
      case 'v': ch = '\v'; break;
      case '0': ch = '\0'; break;
      case 'N': continue;
      case 'x':
        if (i + 1 >= text.size() || hex(text[i]) < 0 || hex(text[i + 1]) < 0) return false;
        ch = static_cast<char>(hex(text[i]) * 16 + hex(text[i + 1]));
        i += 2;
        break;
      case '\\': case '\'': case '"': case '`': case '/': case '=': break;
      default:
        if (static_cast<unsigned char>(ch) >= 32 && ch != 127) value += '\\';
      }
    }
    value += ch;
  }
  return true;
}
} // namespace quesail::sql::detail
