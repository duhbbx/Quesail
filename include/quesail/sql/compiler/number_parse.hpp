#ifndef QUESAIL_SQL_COMPILER_NUMBER_PARSE_HPP
#define QUESAIL_SQL_COMPILER_NUMBER_PARSE_HPP

#include <cctype>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

namespace quesail::sql::compiler {
namespace number_parse_detail {

inline bool isAsciiSpace(char ch) noexcept {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\f' || ch == '\v';
}

inline std::string_view skipLeadingAsciiSpace(std::string_view text) noexcept {
  std::size_t i = 0;
  while (i < text.size() && isAsciiSpace(text[i])) ++i;
  return text.substr(i);
}

template <class IntT>
inline std::optional<IntT> parseSignedIntPrefix(std::string_view text, std::size_t &consumed,
                                                bool allowLeadingSpace) noexcept {
  const std::string_view trimmed = allowLeadingSpace ? skipLeadingAsciiSpace(text) : text;
  const std::size_t offset = text.size() - trimmed.size();
  if (trimmed.empty()) return std::nullopt;
  std::string_view view = trimmed;
  bool negate = false;
  if (view.front() == '+') {
    view.remove_prefix(1);
    if (view.empty() || !std::isdigit(static_cast<unsigned char>(view.front()))) return std::nullopt;
  } else if (view.front() == '-') {
    negate = true;
    view.remove_prefix(1);
    if (view.empty() || !std::isdigit(static_cast<unsigned char>(view.front()))) return std::nullopt;
  }
  using U = std::make_unsigned_t<IntT>;
  U mag = 0;
  const auto res = std::from_chars(view.data(), view.data() + view.size(), mag, 10);
  if (res.ec != std::errc{}) return std::nullopt;
  const U maxPos = static_cast<U>(std::numeric_limits<IntT>::max());
  const U maxNeg = maxPos + U{1};
  if (negate) {
    if (mag > maxNeg) return std::nullopt;
    consumed = offset + (trimmed.size() - view.size()) + static_cast<std::size_t>(res.ptr - view.data());
    if (mag == maxNeg) return std::numeric_limits<IntT>::min();
    return static_cast<IntT>(-static_cast<std::make_signed_t<U>>(mag));
  }
  if (mag > maxPos) return std::nullopt;
  consumed = offset + (trimmed.size() - view.size()) + static_cast<std::size_t>(res.ptr - view.data());
  return static_cast<IntT>(mag);
}

template <class UIntT>
inline std::optional<UIntT> parseUnsignedIntPrefix(std::string_view text, std::size_t &consumed,
                                                   bool allowLeadingSpace) noexcept {
  const std::string_view trimmed = allowLeadingSpace ? skipLeadingAsciiSpace(text) : text;
  const std::size_t offset = text.size() - trimmed.size();
  if (trimmed.empty()) return std::nullopt;
  std::string_view view = trimmed;
  if (view.front() == '+') {
    view.remove_prefix(1);
    if (view.empty() || !std::isdigit(static_cast<unsigned char>(view.front()))) return std::nullopt;
  }
  if (view.front() == '-') return std::nullopt;
  UIntT value = 0;
  const auto res = std::from_chars(view.data(), view.data() + view.size(), value, 10);
  if (res.ec != std::errc{}) return std::nullopt;
  consumed = offset + (trimmed.size() - view.size()) + static_cast<std::size_t>(res.ptr - view.data());
  return value;
}

inline bool isAsciiFloatChar(char ch) noexcept {
  return (ch >= '0' && ch <= '9') || ch == '.' || ch == 'e' || ch == 'E' || ch == '+' || ch == '-';
}

inline std::optional<double> parseDoubleImpl(std::string_view text, std::size_t *consumedOut,
                                             bool allowLeadingSpace, bool requireFull) noexcept {
  const std::string_view trimmed = allowLeadingSpace ? skipLeadingAsciiSpace(text) : text;
  const std::size_t offset = text.size() - trimmed.size();
  if (trimmed.empty()) return std::nullopt;
  if (requireFull) {
    for (char ch : trimmed) {
      if (!isAsciiFloatChar(ch)) return std::nullopt;
    }
  } else if (!isAsciiFloatChar(trimmed.front())) {
    return std::nullopt;
  }

  char stackBuf[64];
  std::string heapBuf;
  const char *cstr = nullptr;
  if (trimmed.size() < sizeof(stackBuf)) {
    for (std::size_t i = 0; i < trimmed.size(); ++i) stackBuf[i] = trimmed[i];
    stackBuf[trimmed.size()] = '\0';
    cstr = stackBuf;
  } else {
    heapBuf.assign(trimmed);
    cstr = heapBuf.c_str();
  }

  errno = 0;
  char *end = nullptr;
  const double value = std::strtod(cstr, &end);
  if (end == cstr || errno == ERANGE || !std::isfinite(value)) return std::nullopt;
  const std::size_t used = static_cast<std::size_t>(end - cstr);
  if (requireFull && used != trimmed.size()) return std::nullopt;
  if (consumedOut != nullptr) *consumedOut = offset + used;
  return value;
}

inline std::optional<long double> parseLongDoubleImpl(std::string_view text,
                                                      bool allowLeadingSpace,
                                                      bool requireFull) noexcept {
  const std::string_view trimmed = allowLeadingSpace ? skipLeadingAsciiSpace(text) : text;
  if (trimmed.empty()) return std::nullopt;
  if (requireFull) {
    for (char ch : trimmed) {
      if (!isAsciiFloatChar(ch)) return std::nullopt;
    }
  }

  char stackBuf[64];
  std::string heapBuf;
  const char *cstr = nullptr;
  if (trimmed.size() < sizeof(stackBuf)) {
    for (std::size_t i = 0; i < trimmed.size(); ++i) stackBuf[i] = trimmed[i];
    stackBuf[trimmed.size()] = '\0';
    cstr = stackBuf;
  } else {
    heapBuf.assign(trimmed);
    cstr = heapBuf.c_str();
  }

  errno = 0;
  char *end = nullptr;
  const long double value = std::strtold(cstr, &end);
  if (end == cstr || errno == ERANGE || !std::isfinite(value)) return std::nullopt;
  if (requireFull && static_cast<std::size_t>(end - cstr) != trimmed.size()) return std::nullopt;
  return value;
}

} // namespace number_parse_detail

inline std::optional<int> parseStrictInt(std::string_view text) noexcept {
  std::size_t consumed = 0;
  const auto value = number_parse_detail::parseSignedIntPrefix<int>(text, consumed, false);
  if (!value || consumed != text.size()) return std::nullopt;
  return value;
}

inline std::optional<std::int64_t> parseStrictInt64(std::string_view text) noexcept {
  std::size_t consumed = 0;
  const auto value = number_parse_detail::parseSignedIntPrefix<std::int64_t>(text, consumed, false);
  if (!value || consumed != text.size()) return std::nullopt;
  return value;
}

inline std::optional<std::uint64_t> parseStrictUint64(std::string_view text) noexcept {
  std::size_t consumed = 0;
  const auto value = number_parse_detail::parseUnsignedIntPrefix<std::uint64_t>(text, consumed, false);
  if (!value || consumed != text.size()) return std::nullopt;
  return value;
}

inline std::optional<unsigned long> parseStrictUlong(std::string_view text) noexcept {
  std::size_t consumed = 0;
  const auto value = number_parse_detail::parseUnsignedIntPrefix<unsigned long>(text, consumed, false);
  if (!value || consumed != text.size()) return std::nullopt;
  return value;
}

inline std::optional<std::int64_t> parsePrefixInt64(std::string_view text,
                                                    std::size_t &consumed) noexcept {
  return number_parse_detail::parseSignedIntPrefix<std::int64_t>(text, consumed, true);
}

inline std::optional<int> parsePrefixInt(std::string_view text,
                                         std::size_t &consumed) noexcept {
  return number_parse_detail::parseSignedIntPrefix<int>(text, consumed, true);
}

inline std::optional<unsigned long> parsePrefixUlong(std::string_view text,
                                                     std::size_t &consumed) noexcept {
  return number_parse_detail::parseUnsignedIntPrefix<unsigned long>(text, consumed, true);
}

inline std::optional<std::uint64_t> parsePrefixUint64(std::string_view text,
                                                      std::size_t &consumed) noexcept {
  return number_parse_detail::parseUnsignedIntPrefix<std::uint64_t>(text, consumed, true);
}

inline std::optional<double> parseStrictDouble(std::string_view text) noexcept {
  return number_parse_detail::parseDoubleImpl(text, nullptr, false, true);
}

inline std::optional<double> parsePrefixDouble(std::string_view text,
                                               std::size_t &consumed) noexcept {
  return number_parse_detail::parseDoubleImpl(text, &consumed, true, false);
}

inline std::optional<long double> parseStrictLongDouble(std::string_view text) noexcept {
  return number_parse_detail::parseLongDoubleImpl(text, false, true);
}

} // namespace quesail::sql::compiler

#endif // QUESAIL_SQL_COMPILER_NUMBER_PARSE_HPP
