#pragma once

#include "doris_signature.hpp"
#include <charconv>

namespace quesail::sql::compiler::detail {

inline std::string_view dorisPolicyTrim(std::string_view text) {
  while (!text.empty() && static_cast<unsigned char>(text.front()) <= 32) text.remove_prefix(1);
  while (!text.empty() && static_cast<unsigned char>(text.back()) <= 32) text.remove_suffix(1);
  return text;
}

// Server policy names use one namespace across all five kinds. Do not
// apply table-name case rules, schema qualification or the current catalog.
inline std::string dorisPolicyKey(std::string_view name) {
  std::string key(dorisPolicyTrim(name));
  for (auto &c : key) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + ('a' - 'A'));
  return key;
}
struct DorisBuiltinPolicy {
  InspectionKind listing;
  const char *name;
};
inline constexpr DorisBuiltinPolicy dorisBuiltinPolicies[] = {
    {InspectionKind::DorisTokenizers, "standard"}, {InspectionKind::DorisTokenizers, "keyword"},
    {InspectionKind::DorisTokenizers, "ngram"}, {InspectionKind::DorisTokenizers, "edge_ngram"},
    {InspectionKind::DorisTokenizers, "basic"}, {InspectionKind::DorisTokenizers, "char_group"},
    {InspectionKind::DorisTokenizers, "icu"}, {InspectionKind::DorisTokenizers, "pinyin"},
    {InspectionKind::DorisTokenFilters, "lowercase"}, {InspectionKind::DorisTokenFilters, "word_delimiter"},
    {InspectionKind::DorisTokenFilters, "asciifolding"}, {InspectionKind::DorisTokenFilters, "pinyin"},
    {InspectionKind::DorisTokenFilters, "icu_normalizer"},
    {InspectionKind::DorisCharFilters, "icu_normalizer"}, {InspectionKind::DorisCharFilters, "char_replace"},
    {InspectionKind::DorisAnalyzers, "none"}, {InspectionKind::DorisAnalyzers, "standard"},
    {InspectionKind::DorisAnalyzers, "unicode"}, {InspectionKind::DorisAnalyzers, "english"},
    {InspectionKind::DorisAnalyzers, "chinese"}, {InspectionKind::DorisAnalyzers, "icu"},
    {InspectionKind::DorisAnalyzers, "basic"}, {InspectionKind::DorisAnalyzers, "ik"},
    {InspectionKind::DorisNormalizers, "lowercase"}
};

inline bool dorisBuiltinName(std::string_view key, std::optional<InspectionKind> kind = {}) {
  for (const auto &item : dorisBuiltinPolicies)
    if (item.name == key && (!kind || *kind == item.listing)) return true;
  return key == "empty" && (!kind || *kind == InspectionKind::DorisTokenizers ||
      *kind == InspectionKind::DorisTokenFilters || *kind == InspectionKind::DorisCharFilters);
}

// Incomplete versions and SelectDB's independent release train provide
// insufficient evidence for rejecting a 4.1.5 feature.
inline std::optional<bool> dorisPolicy415(const LanguageOptions &options) {
  if (options.extension != SqlExtension::Doris || !options.nativeProductVersion) return {};
  const auto &v = *options.nativeProductVersion;
  if (v.major <= 0) return {};
  if (v.major != 4) return v.major > 4;
  if (!v.minor) return {};
  if (*v.minor != 1) return *v.minor > 1;
  if (!v.patch) return {};
  return *v.patch >= 5;
}

inline std::optional<InspectionKind> dorisPolicySlot(std::string_view key) {
  if (key == "tokenizer") return InspectionKind::DorisTokenizers;
  if (key == "token_filter") return InspectionKind::DorisTokenFilters;
  if (key == "char_filter") return InspectionKind::DorisCharFilters;
  return {};
}

// Properties retain the source spelling. References describe the ordered
// pipeline separately, including repeated filters. A decoded literal need
// not have the same byte offsets as its SQL representation.
template<class Charge>
void lowerDorisPipeline(Compilation &c, ModelDorisIndexPolicy &policy,
                        const CatalogSnapshot *catalog, Charge charge) {
  if (policy.listing != InspectionKind::DorisAnalyzers &&
      policy.listing != InspectionKind::DorisNormalizers) return;
  const auto ownKey = dorisPolicyKey(policy.name);
  for (std::size_t i = 0; i < policy.properties.size(); ++i) {
    const auto &property = policy.properties[i];
    const auto slot = dorisPolicySlot(property.first);
    if (!slot || property.second.empty()) continue;
    const auto range = i < policy.propertyRanges.size() ? policy.propertyRanges[i] : policy.propertiesRange;
    std::string_view rest(property.second);
    for (;;) {
      const auto split = *slot == InspectionKind::DorisTokenizers ? std::string_view::npos : rest.find(',');
      const auto item = dorisPolicyTrim(rest.substr(0, split));
      if (item.empty()) {
        c.report(DiagnosticCode::InvalidQueryShape, range, "倒排索引组件列表不能包含空名称");
        break;
      }
      charge();
      const auto key = dorisPolicyKey(item);
      if (key == ownKey && !policy.guarded)
        c.report(DiagnosticCode::InvalidQueryShape, range, "倒排索引组件不能引用自身");
      else if (catalog && !dorisBuiltinName(key, *slot)) {
        const auto known = catalog->dorisIndexPolicyKind(item);
        if (!known && catalog->dorisIndexPolicyRemoved(item))
          c.report(DiagnosticCode::InvalidQueryShape, range, "引用的倒排索引组件已在脚本中删除");
        if (known && *known != *slot)
          c.report(DiagnosticCode::InvalidQueryShape, range, "引用的倒排索引组件类型与属性不匹配");
      }
      policy.references.push_back({*slot, std::string(item), range});
      if (split == std::string_view::npos) break;
      rest.remove_prefix(split + 1);
    }
  }
}

inline void validateDorisPolicy(Compilation &c, const ModelDorisIndexPolicy &policy, bool drop) {
  using Kind = InspectionKind;
  const auto name = dorisPolicyKey(policy.name);
  if (name.empty()) c.report(DiagnosticCode::InvalidQueryShape, policy.nameRange, "倒排索引组件名称不能为空");
  if (drop) return;
  if (c.options.extension == SqlExtension::Doris && dorisBuiltinName(name))
    c.report(DiagnosticCode::InvalidQueryShape, policy.nameRange, "倒排索引组件名称与内置组件冲突");
  const auto error = [&](SourceRange range, const char *message) {
    c.report(DiagnosticCode::InvalidQueryShape, range, message);
  };
  const auto at = [&](std::size_t i) {
    return i < policy.propertyRanges.size() ? policy.propertyRanges[i] : policy.propertiesRange;
  };
  const bool analyzer = policy.listing == Kind::DorisAnalyzers;
  const bool normalizer = policy.listing == Kind::DorisNormalizers;
  std::string_view type;
  SourceRange typeRange = policy.propertiesRange;
  bool hasTokenizer = false, hasFilter = false;
  for (std::size_t i = 0; i < policy.properties.size(); ++i) {
    const auto &[key, value] = policy.properties[i];
    if (normalizer && key != "char_filter" && key != "token_filter")
      error(at(i), "NORMALIZER 只接受 char_filter 和 token_filter");
    if (key == "tokenizer") hasTokenizer = !dorisPolicyTrim(value).empty();
    if (key == "char_filter" || key == "token_filter") hasFilter |= !dorisPolicyTrim(value).empty();
    if (key == "type") {
      type = value;
      typeRange = at(i);
    }
  }
  if (analyzer && !hasTokenizer) error(policy.propertiesRange, "ANALYZER 需要 tokenizer 属性");
  if (normalizer && !hasFilter) error(policy.propertiesRange, "NORMALIZER 至少需要一个字符过滤器或词元过滤器");
  if (analyzer || normalizer) return;
  if (dorisPolicyTrim(type).empty()) {
    error(typeRange, "分词器或过滤器需要非空的 type 属性");
    return;
  }
  const auto modern = dorisPolicy415(c.options);
  const bool tokenizer = policy.listing == Kind::DorisTokenizers;
  if (tokenizer && (type == "ik_smart" || type == "ik_max_word")) {
    if (modern == false)
      c.report(DiagnosticCode::UnsupportedVersion, typeRange, "Doris 4.1.5 起支持自定义 IK 分词器");
    return;
  }
  // Only reject unknown implementations for the exact branch whose
  // registry is known. Newer servers and forks can add implementations.
  const auto &v = c.options.nativeProductVersion;
  if (c.options.extension == SqlExtension::Doris && v && v->major == 4 && v->minor == 0 &&
      !dorisBuiltinName(type, policy.listing))
    error(typeRange, "此 Doris 版本不支持该组件实现类型");
  if (!tokenizer || (type != "ngram" && type != "edge_ngram")) return;
  const bool grams = type == "ngram";
  int minimum = 1, maximum = 2, difference = 1;
  bool valid = true;
  for (std::size_t i = 0; i < policy.properties.size(); ++i) {
    const auto &[key, value] = policy.properties[i];
    const bool diff = key == "max_ngram_diff";
    if (!diff && key != "min_gram" && key != "max_gram") continue;
    if (diff && !grams) {
      error(at(i), "edge_ngram 不接受 max_ngram_diff");
      continue;
    }
    if (diff && modern == false) {
      c.report(DiagnosticCode::UnsupportedVersion, at(i), "Doris 4.1.5 起支持 max_ngram_diff");
      valid = false;
      continue;
    }
    int number = 0;
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data() + (!value.empty() && value.front() == '+' ? 1 : 0), end, number);
    if (parsed.ec != std::errc{} || parsed.ptr != end ||
        (diff ? number < 0 || number > 255 : number < 1 || (grams && modern == true && number > 1024))) {
      error(at(i), diff ? "max_ngram_diff 需要 0 到 255 之间的整数" :
          grams && modern == true ? "分词长度需要 1 到 1024 之间的整数" : "分词长度需要正整数");
      valid = false;
    } else if (diff) difference = number;
    else if (key == "min_gram") minimum = number;
    else maximum = number;
  }
  if (valid && minimum > maximum) error(policy.propertiesRange, "min_gram 不能超过 max_gram");
  else if (valid && grams && c.options.extension == SqlExtension::Doris && maximum - minimum > difference)
    error(policy.propertiesRange, "分词长度差超过 max_ngram_diff 限制");
}

} // namespace quesail::sql::compiler::detail
