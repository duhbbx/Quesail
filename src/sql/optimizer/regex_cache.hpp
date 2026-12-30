#ifndef QUESAIL_SQL_OPTIMIZER_REGEX_CACHE_HPP
#define QUESAIL_SQL_OPTIMIZER_REGEX_CACHE_HPP

#include <cstddef>
#include <functional>
#include <memory>
#include <regex>
#include <string>
#include <string_view>
#include <unordered_map>

namespace quesail::sql::optimizer {
namespace regex_cache_detail {

struct RegexCacheKey {
  std::string pattern;
  std::regex_constants::syntax_option_type flags;

  bool operator==(const RegexCacheKey &other) const noexcept {
    return flags == other.flags && pattern == other.pattern;
  }
};

struct RegexCacheKeyHash {
  std::size_t operator()(const RegexCacheKey &key) const noexcept {
    const std::size_t h1 = std::hash<std::string>{}(key.pattern);
    const std::size_t h2 = std::hash<unsigned int>{}(static_cast<unsigned int>(key.flags));
    return h1 ^ (h2 + 0x9e3779b9u + (h1 << 6u) + (h1 >> 2u));
  }
};

inline constexpr std::size_t kMaxCachedRegexes = 256;

} // namespace regex_cache_detail

inline std::shared_ptr<const std::regex> getCachedRegex(
    std::string_view pattern,
    std::regex_constants::syntax_option_type flags = std::regex::ECMAScript,
    std::string *errorOut = nullptr) {
  thread_local std::unordered_map<regex_cache_detail::RegexCacheKey,
                                  std::shared_ptr<const std::regex>,
                                  regex_cache_detail::RegexCacheKeyHash>
      cache;

  regex_cache_detail::RegexCacheKey key{std::string(pattern), flags};
  const auto it = cache.find(key);
  if (it != cache.end()) {
    return it->second;
  }

  try {
    auto compiled = std::make_shared<const std::regex>(key.pattern, flags);
    if (cache.size() >= regex_cache_detail::kMaxCachedRegexes) {
      cache.clear();
    }
    cache.emplace(std::move(key), compiled);
    return compiled;
  } catch (const std::regex_error &e) {
    if (errorOut != nullptr) *errorOut = e.what();
    return nullptr;
  }
}

} // namespace quesail::sql::optimizer

#endif // QUESAIL_SQL_OPTIMIZER_REGEX_CACHE_HPP
