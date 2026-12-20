// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#pragma once
#include <cstddef>
#include <string_view>
#include <vector>

namespace quesail::sql::compiler {
// Match consecutive ASCII word prefixes (ZDE + MESS in ZDEMO_MESSAGE).
// The key is folded with underscores removed, as for initials below. Never
// backtrack over possible word breaks. Position offsets are valid in both
// UTF-8 and UTF-16 because we reject non-ASCII before a matched position.
inline bool matchIdentifierWordPrefixes(std::string_view name, std::string_view key,
                                        std::vector<std::size_t> *positions = nullptr) {
  if (positions) positions->clear();
  if (key.size() < 4 || key.size() > name.size() || name.find('_') == std::string_view::npos)
    return false;
  std::size_t words = 0, n = 0;
  bool start = true, skipped = false;
  for (std::size_t i = 0; i < name.size(); ++i) {
    const auto ch = name[i];
    if (ch == '_') {
      start = true;
      skipped = false;
      continue;
    }
    if (static_cast<unsigned char>(ch) >= 128) return false;
    if (skipped) continue;
    const auto folded = ch >= 'a' && ch <= 'z' ? ch - 'a' + 'A' : ch;
    if (folded != key[n]) {
      if (start) return false;
      skipped = true;
      continue;
    }
    if (start) ++words;
    start = false;
    if (positions) positions->push_back(i);
    if (++n == key.size()) return words > 1;
  }
  return false;
}

// Match ASCII initials in snake_case and camelCase, retaining byte positions
// for the popup. The caller strips underscores from the uppercase search key.
// A final segment can supply more than one letter, e.g. uid -> user_id.
// Non-ASCII spelling still uses the regular UTF-8 subsequence matcher.
enum class InitialsMatch { None, Prefix, Whole };
inline InitialsMatch matchIdentifierInitials(std::string_view name, std::string_view key,
                                            std::vector<std::size_t> *positions = nullptr) {
  if (positions) positions->clear();
  if (key.size() < 2 || key.size() > name.size()) return InitialsMatch::None;
  for (const auto ch : key)
    if (static_cast<unsigned char>(ch) >= 128) return InitialsMatch::None;
  const auto lower = [](char ch) { return ch >= 'a' && ch <= 'z'; };
  const auto upper = [](char ch) { return ch >= 'A' && ch <= 'Z'; };
  const auto matches = [&](std::size_t i, std::size_t n) {
    return (lower(name[i]) ? name[i] - 'a' + 'A' : name[i]) == key[n];
  };
  std::size_t n = 0, last = 0;
  for (std::size_t i = 0; i < name.size(); ++i) {
    if (name[i] == '_') continue;
    if (static_cast<unsigned char>(name[i]) >= 128) return InitialsMatch::None;
    // The last capital of an acronym may begin the next word: HTTPClient.
    if (i && name[i - 1] != '_' && !(upper(name[i]) &&
        (lower(name[i - 1]) || (i + 1 < name.size() && lower(name[i + 1]))))) continue;
    if (!matches(i, n)) break;
    if (positions) positions->push_back(i);
    last = i;
    if (++n == key.size()) return i + 1 == name.size() ? InitialsMatch::Whole : InitialsMatch::Prefix;
  }
  if (n < 2 || key.size() - n >= name.size() - last) return InitialsMatch::None;
  while (n < key.size()) {
    if (!matches(++last, n++)) return InitialsMatch::None;
    if (positions) positions->push_back(last);
  }
  return last + 1 == name.size() ? InitialsMatch::Whole : InitialsMatch::Prefix;
}
} // namespace quesail::sql::compiler
