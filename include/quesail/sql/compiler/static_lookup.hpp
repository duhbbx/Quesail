#ifndef QUESAIL_SQL_COMPILER_STATIC_LOOKUP_HPP
#define QUESAIL_SQL_COMPILER_STATIC_LOOKUP_HPP

#include <array>
#include <cstddef>
#include <string_view>
#include <utility>

namespace quesail::sql::compiler {
namespace static_lookup_detail {

constexpr char asciiToUpperChar(char ch) noexcept {
  return (ch >= 'a' && ch <= 'z') ? static_cast<char>(ch - ('a' - 'A')) : ch;
}

template <std::size_t StackSize = 64>
inline std::string_view foldAsciiUpperStack(std::string_view raw, char (&buf)[StackSize]) noexcept {
  if (raw.size() > StackSize) return {};
  for (std::size_t i = 0; i < raw.size(); ++i) {
    buf[i] = asciiToUpperChar(raw[i]);
  }
  return std::string_view(buf, raw.size());
}

} // namespace static_lookup_detail

template <std::size_t N>
constexpr bool isSortedWords(const std::array<std::string_view, N> &arr) noexcept {
  for (std::size_t i = 1; i < N; ++i) {
    if (!(arr[i - 1] < arr[i])) return false;
  }
  return true;
}

template <std::size_t N>
constexpr bool containsSortedWord(const std::array<std::string_view, N> &sorted,
                                  std::string_view key) noexcept {
  std::size_t lo = 0;
  std::size_t hi = N;
  while (lo < hi) {
    const std::size_t mid = lo + (hi - lo) / 2;
    if (sorted[mid] < key) {
      lo = mid + 1;
    } else if (key < sorted[mid]) {
      hi = mid;
    } else {
      return true;
    }
  }
  return false;
}

template <std::size_t N>
inline bool containsAsciiUpperWord(const std::array<std::string_view, N> &sortedUpper,
                                   std::string_view raw) noexcept {
  if (raw.empty()) return false;
  char buf[64];
  const std::string_view folded = static_lookup_detail::foldAsciiUpperStack(raw, buf);
  if (folded.empty()) return false;
  return containsSortedWord(sortedUpper, folded);
}

template <class V, std::size_t N>
constexpr bool isSortedPairs(const std::array<std::pair<std::string_view, V>, N> &arr) noexcept {
  for (std::size_t i = 1; i < N; ++i) {
    if (!(arr[i - 1].first < arr[i].first)) return false;
  }
  return true;
}

template <class V, std::size_t N>
constexpr const V *findSortedPair(const std::array<std::pair<std::string_view, V>, N> &sorted,
                                  std::string_view key) noexcept {
  std::size_t lo = 0;
  std::size_t hi = N;
  while (lo < hi) {
    const std::size_t mid = lo + (hi - lo) / 2;
    if (sorted[mid].first < key) {
      lo = mid + 1;
    } else if (key < sorted[mid].first) {
      hi = mid;
    } else {
      return &sorted[mid].second;
    }
  }
  return nullptr;
}

template <class V, std::size_t N>
inline const V *findAsciiUpperPair(const std::array<std::pair<std::string_view, V>, N> &sortedUpper,
                                   std::string_view raw) noexcept {
  if (raw.empty()) return nullptr;
  char buf[64];
  const std::string_view folded = static_lookup_detail::foldAsciiUpperStack(raw, buf);
  if (folded.empty()) return nullptr;
  return findSortedPair(sortedUpper, folded);
}

} // namespace quesail::sql::compiler

#endif // QUESAIL_SQL_COMPILER_STATIC_LOOKUP_HPP
