#include "quesail/sql/compiler/number_parse.hpp"
#include "quesail/sql/compiler/static_lookup.hpp"
#include "regex_cache.hpp"

#include <cassert>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>

int main() {
  using namespace quesail::sql::compiler;
  using quesail::sql::optimizer::getCachedRegex;

  // number_parse.hpp tests
  assert(parseStrictInt("0") == 0);
  assert(parseStrictInt("-42") == -42);
  assert(parseStrictInt("+123") == 123);
  assert(!parseStrictInt(" 123"));
  assert(!parseStrictInt("123 "));
  assert(!parseStrictInt("123abc"));
  assert(!parseStrictInt(""));
  assert(!parseStrictInt("+"));
  assert(!parseStrictInt("999999999999"));
  assert(parseStrictInt("-2147483648") == std::numeric_limits<int>::min());
  assert(parseStrictInt("2147483647") == std::numeric_limits<int>::max());
  assert(!parseStrictInt("2147483648"));
  assert(!parseStrictInt("-2147483649"));

  assert(parseStrictInt64("-9223372036854775808") == std::numeric_limits<std::int64_t>::min());
  assert(parseStrictInt64("9223372036854775807") == std::numeric_limits<std::int64_t>::max());
  assert(!parseStrictInt64("9223372036854775808"));
  assert(parseStrictUint64("18446744073709551615") == std::numeric_limits<std::uint64_t>::max());
  assert(!parseStrictUint64("-1"));
  assert(parseStrictUlong("42") == 42ul);

  std::size_t consumed = 0;
  assert(parsePrefixInt64("  -77xyz", consumed) == -77 && consumed == 5);
  assert(parsePrefixDouble("  3.5px", consumed) && std::abs(*parsePrefixDouble("  3.5px", consumed) - 3.5) < 1e-12 && consumed == 5);

  assert(parseStrictDouble("3.14159") && std::abs(*parseStrictDouble("3.14159") - 3.14159) < 1e-12);
  assert(parseStrictDouble("-1.25e+3") && std::abs(*parseStrictDouble("-1.25e+3") + 1250.0) < 1e-12);
  assert(!parseStrictDouble("1.5abc"));
  assert(!parseStrictDouble("1e9999"));
  assert(!parseStrictDouble("nan"));
  assert(!parseStrictDouble("inf"));
  assert(!parseStrictDouble(""));

  const std::string longDigits = "12345678901234567890.5" + std::string(60, '0');
  assert(parseStrictDouble(longDigits).has_value());
  assert(parseStrictLongDouble("42.5") && *parseStrictLongDouble("42.5") == 42.5L);

  // static_lookup.hpp tests
  static constexpr std::array<std::string_view, 4> kWords{{"ALPHA", "BETA", "DELTA", "GAMMA"}};
  static_assert(isSortedWords(kWords));
  assert(containsSortedWord(kWords, "ALPHA"));
  assert(containsSortedWord(kWords, "GAMMA"));
  assert(!containsSortedWord(kWords, "OMEGA"));
  assert(containsAsciiUpperWord(kWords, "beta"));
  assert(containsAsciiUpperWord(kWords, "DeLtA"));
  assert(!containsAsciiUpperWord(kWords, ""));
  assert(!containsAsciiUpperWord(kWords, std::string(80, 'a')));

  static constexpr std::array<std::pair<std::string_view, int>, 3> kPairs{{
      {"BIGINT", 8}, {"INT", 4}, {"SMALLINT", 2}}};
  static_assert(isSortedPairs(kPairs));
  assert(findSortedPair(kPairs, "INT") && *findSortedPair(kPairs, "INT") == 4);
  assert(findAsciiUpperPair(kPairs, "smallint") && *findAsciiUpperPair(kPairs, "smallint") == 2);
  assert(findSortedPair(kPairs, "TEXT") == nullptr);

  // regex_cache.hpp tests
  std::string err;
  auto r1 = getCachedRegex(R"(^\d+$)", std::regex::ECMAScript, &err);
  auto r2 = getCachedRegex(R"(^\d+$)", std::regex::ECMAScript, &err);
  assert(r1 && r2 && r1.get() == r2.get());
  assert(std::regex_match("12345", *r1));
  assert(!std::regex_match("123a", *r1));

  err.clear();
  auto bad = getCachedRegex("[unclosed", std::regex::ECMAScript, &err);
  assert(!bad && !err.empty());

  // Bounded eviction (>256 unique patterns must not crash or leak old shared_ptr)
  for (int i = 0; i < 300; ++i) {
    auto ri = getCachedRegex("pat_" + std::to_string(i));
    assert(ri != nullptr);
  }
  assert(std::regex_match("123", *r1));

  std::cout << "PASS sql_utilities_test\n";
  return 0;
}
