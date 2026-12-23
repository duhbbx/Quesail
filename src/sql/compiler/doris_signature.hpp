#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include <limits>
#include <string_view>

namespace quesail::sql::compiler::detail {

struct DorisCollectionFunction {
  const char *name;
  std::size_t minimum;
  std::size_t maximum;
  bool strict;
  constexpr DorisCollectionFunction(
      const char *name, std::size_t minimum,
      std::size_t maximum = std::numeric_limits<std::size_t>::max(),
      bool strict = false)
      : name(name), minimum(minimum), maximum(maximum), strict(strict) {}
};
inline constexpr DorisCollectionFunction dorisCollectionFunctions[] = {
    {"ELEMENT_AT", 2, 2, true}, {"STRUCT_ELEMENT", 2, 2, true},
    {"ARRAY", 0}, {"MAP", 0}, {"STRUCT", 1}, {"NAMED_STRUCT", 2}
};
inline bool dorisCollectionFunction(std::string_view name) {
  for (const auto &function : dorisCollectionFunctions)
    if (name == function.name) return true;
  return false;
}
inline bool dorisBefore4(const LanguageOptions &options) {
  return options.extension == SqlExtension::Doris && options.nativeProductVersion &&
         options.nativeProductVersion->major > 0 && options.nativeProductVersion->major < 4;
}

// The policy namespace is server-wide, independent of the database and
// of a table's secondary indexes. Retain each object kind in inspection IR.
struct DorisIndexPolicy {
  InspectionKind listing;
  const char *keyword;
  const char *show;
};
inline constexpr DorisIndexPolicy dorisIndexPolicies[] = {
    {InspectionKind::DorisAnalyzers, "ANALYZER", "INVERTED INDEX ANALYZER"},
    {InspectionKind::DorisTokenizers, "TOKENIZER", "INVERTED INDEX TOKENIZER"},
    {InspectionKind::DorisTokenFilters, "TOKEN_FILTER", "INVERTED INDEX TOKEN_FILTER"},
    {InspectionKind::DorisCharFilters, "CHAR_FILTER", "INVERTED INDEX CHAR_FILTER"},
    {InspectionKind::DorisNormalizers, "NORMALIZER", "INVERTED INDEX NORMALIZER"}
};

inline const char *dorisPolicyKeyword(InspectionKind kind) {
  for (const auto &entry : dorisIndexPolicies)
    if (entry.listing == kind) return entry.keyword;
  return "";
}

inline bool dorisPolicyAvailable(const LanguageOptions &options, InspectionKind kind) {
  if (!isDorisGrammar(options.extension) || !dorisIndexPolicyListing(kind)) return false;
  if (options.extension != SqlExtension::Doris || !options.nativeProductVersion) return true;
  const auto &version = *options.nativeProductVersion;
  if (version.major <= 0) return true;
  if (kind == InspectionKind::DorisNormalizers) return version.major >= 4;
  return version.major > 3 || (version.major == 3 && version.minor.value_or(1) >= 1);
}

// SHOW INDEX uses the table listing grammar, not the job filter grammar.
// Keep compatibility for unversioned servers and independent forks.
inline bool dorisIndexListingNoFilter(const LanguageOptions &options) {
  return options.extension == SqlExtension::Doris && options.nativeProductVersion &&
         options.nativeProductVersion->major == 4;
}

inline bool dorisIndexUnavailable(const LanguageOptions &options, DorisIndexType type) {
  if (options.extension != SqlExtension::Doris || !options.nativeProductVersion) return false;
  if (type == DorisIndexType::Ann) return dorisBefore4(options);
  return type == DorisIndexType::Bitmap && options.nativeProductVersion->major >= 4;
}

inline bool dorisStructElementRemoved(const LanguageOptions &options) {
  // Never use the advertised MySQL wire version or assume that SelectDB
  // follows the same release schedule. An incomplete 4.1 is ambiguous.
  if (options.extension != SqlExtension::Doris || !options.nativeProductVersion) return false;
  const auto &version = *options.nativeProductVersion;
  return version.major > 4 || (version.major == 4 &&
      (version.minor.value_or(0) > 1 || (version.minor == 1 && version.patch.value_or(0) >= 3)));
}

// Use the same type vocabulary for signature parsing and cursor hints.
// Arguments here describe a routine overload, not expression values.
inline constexpr std::size_t dorisCollectionLimit = 9;
enum class DorisSignatureModifier { None, Length, PrecisionScale, Fraction };
struct DorisSignatureType {
  const char *name;
  DorisSignatureModifier modifier;
  constexpr DorisSignatureType(
      const char *name,
      DorisSignatureModifier modifier = DorisSignatureModifier::None)
      : name(name), modifier(modifier) {}
};
inline constexpr DorisSignatureType dorisSignatureTypes[] = {
    {"BOOLEAN"}, {"BOOL"}, {"TINYINT"}, {"SMALLINT"}, {"INT"}, {"INTEGER"},
    {"BIGINT"}, {"LARGEINT"}, {"FLOAT"}, {"DOUBLE"}, {"STRING"}, {"DATE"},
    {"DATEV1"}, {"DATEV2"}, {"DATETIMEV1"}, {"TEXT"}, {"DATETIME", DorisSignatureModifier::Fraction},
    {"TIMESTAMPTZ", DorisSignatureModifier::Fraction},
    {"DATETIMEV2", DorisSignatureModifier::Fraction}, {"TIME", DorisSignatureModifier::Fraction},
    {"TIMEV2", DorisSignatureModifier::Fraction}, {"CHAR", DorisSignatureModifier::Length},
    {"CHARACTER", DorisSignatureModifier::Length},
    {"VARCHAR", DorisSignatureModifier::Length}, {"DECIMAL", DorisSignatureModifier::PrecisionScale},
    {"DECIMALV2", DorisSignatureModifier::PrecisionScale}, {"DECIMALV3", DorisSignatureModifier::PrecisionScale},
    {"JSON"}, {"JSONB"}, {"IPV4"}, {"IPV6"}, {"HLL"}, {"BITMAP"}, {"QUANTILE_STATE"}, {"VARIANT"}
};

inline const DorisSignatureType *dorisSignatureType(std::string_view name) {
  for (const auto &entry : dorisSignatureTypes)
    if (name == entry.name) return &entry;
  return nullptr;
}

template<class QName>
bool validDorisSignatureType(std::string_view name, const BasicTypeSpec<QName> &spec,
                             bool allowArrayRank = false) {
  const auto *entry = dorisSignatureType(name);
  const auto isVarying = [](std::string_view s) {
    constexpr std::string_view kVarying = "VARYING";
    if (s.size() != kVarying.size()) return false;
    for (std::size_t i = 0; i < s.size(); ++i) {
      const auto ch = static_cast<unsigned char>(s[i]);
      if ((ch >= 'a' && ch <= 'z' ? static_cast<char>(ch - 'a' + 'A') : static_cast<char>(ch)) != kVarying[i])
        return false;
    }
    return true;
  };
  const bool charVarying = (name == "CHAR" || name == "CHARACTER") &&
      spec.modifiers.size() == 1 && isVarying(spec.modifiers.front());
  if (!entry || spec.name.size() != 1 || (spec.arrayDimensions && !allowArrayRank) ||
      spec.structured || spec.intervalType ||
      (!spec.modifiers.empty() && !charVarying) || spec.lengthSemantics || spec.arguments.size() > 2) return false;
  if (spec.arguments.empty()) return true;
  if (entry->modifier == DorisSignatureModifier::None ||
      (spec.arguments.size() > 1 && entry->modifier != DorisSignatureModifier::PrecisionScale)) return false;
  unsigned numbers[2]{};
  for (std::size_t i = 0; i < spec.arguments.size(); ++i) {
    const auto &arg = spec.arguments[i];
    if (arg.kind != TokenKind::Number || arg.value.empty()) return false;
    for (const char ch : arg.value) {
      if (ch < '0' || ch > '9' || numbers[i] > (2147483647u - unsigned(ch - '0')) / 10) return false;
      numbers[i] = numbers[i] * 10 + unsigned(ch - '0');
    }
  }
  if (entry->modifier == DorisSignatureModifier::Fraction) return numbers[0] <= 6;
  if (entry->modifier == DorisSignatureModifier::Length)
    return numbers[0] > 0 && numbers[0] <= ((name == "VARCHAR" || charVarying) ? 65533u : 255u);
  // Precision above 38 is session-dependent (enable_decimal256).
  // Only reject values outside the largest supported domain here.
  if (numbers[0] > 76) return false;
  return numbers[0] > 0 && numbers[1] <= numbers[0];
}

} // namespace quesail::sql::compiler::detail
