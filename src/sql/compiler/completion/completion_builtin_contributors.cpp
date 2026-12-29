// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "quesail/sql/compiler/completion_contributors.hpp"
#include <algorithm>
#include <cctype>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace quesail::sql::compiler {
namespace {

unsigned char lowerAscii(unsigned char c) noexcept {
  return (c >= 'A' && c <= 'Z') ? static_cast<unsigned char>(c + ('a' - 'A')) : c;
}

unsigned char upperAscii(unsigned char c) noexcept {
  return (c >= 'a' && c <= 'z') ? static_cast<unsigned char>(c - ('a' - 'A')) : c;
}

std::string foldLower(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (unsigned char c : text) out.push_back(static_cast<char>(lowerAscii(c)));
  return out;
}

std::string applyCaseMode(std::string_view word, KeywordCase mode) {
  if (mode == KeywordCase::Preserve) return std::string(word);
  std::string out;
  out.reserve(word.size());
  bool wordStart = true;
  for (unsigned char c : word) {
    if (mode == KeywordCase::Lower) {
      out.push_back(static_cast<char>(lowerAscii(c)));
    } else if (mode == KeywordCase::Upper) {
      out.push_back(static_cast<char>(upperAscii(c)));
    } else {
      out.push_back(static_cast<char>(wordStart ? upperAscii(c) : lowerAscii(c)));
    }
    wordStart = !std::isalnum(c) && c != '_';
  }
  return out;
}

bool startsWithCI(std::string_view candidate, std::string_view prefix) noexcept {
  if (prefix.empty()) return true;
  if (prefix.size() > candidate.size()) return false;
  for (std::size_t i = 0; i < prefix.size(); ++i) {
    if (lowerAscii(static_cast<unsigned char>(candidate[i])) !=
        lowerAscii(static_cast<unsigned char>(prefix[i]))) {
      return false;
    }
  }
  return true;
}

std::vector<std::string> splitQualifiedName(std::string_view qualified) {
  std::vector<std::string> parts;
  std::size_t start = 0;
  while (start <= qualified.size()) {
    const std::size_t dot = qualified.find('.', start);
    const std::size_t end = dot == std::string_view::npos ? qualified.size() : dot;
    if (end > start) {
      parts.emplace_back(qualified.substr(start, end - start));
    }
    if (dot == std::string_view::npos) break;
    start = dot + 1;
  }
  return parts;
}

bool allowsSnippetSite(CompletionSiteKind kind) noexcept {
  switch (kind) {
  case CompletionSiteKind::Unknown:
  case CompletionSiteKind::Statement:
  case CompletionSiteKind::QueryStart:
  case CompletionSiteKind::Expression:
    return true;
  default:
    return false;
  }
}

bool allowsKeywordSite(CompletionSiteKind kind) noexcept {
  switch (kind) {
  case CompletionSiteKind::Unknown:
  case CompletionSiteKind::Statement:
  case CompletionSiteKind::QueryStart:
  case CompletionSiteKind::Expression:
  case CompletionSiteKind::FixedKeywords:
  case CompletionSiteKind::PredicateOperator:
    return true;
  default:
    return false;
  }
}

enum class ExpectedTypeFamily { Unknown, Numeric, String, Temporal, Boolean, Binary };

ExpectedTypeFamily classifyTypeName(std::string_view typeName) noexcept {
  const std::string low = foldLower(typeName);
  if (low.empty()) return ExpectedTypeFamily::Unknown;
  if (low.find("bool") != std::string::npos || low == "bit") return ExpectedTypeFamily::Boolean;
  if (low.find("date") != std::string::npos || low.find("time") != std::string::npos ||
      low.find("interval") != std::string::npos || low.find("year") != std::string::npos) return ExpectedTypeFamily::Temporal;
  if (low.find("int") != std::string::npos || low.find("num") != std::string::npos ||
      low.find("dec") != std::string::npos || low.find("float") != std::string::npos ||
      low.find("double") != std::string::npos || low.find("real") != std::string::npos ||
      low.find("serial") != std::string::npos || low.find("money") != std::string::npos) return ExpectedTypeFamily::Numeric;
  if (low.find("char") != std::string::npos || low.find("text") != std::string::npos ||
      low.find("clob") != std::string::npos || low.find("str") != std::string::npos ||
      low.find("uuid") != std::string::npos || low.find("json") != std::string::npos ||
      low.find("xml") != std::string::npos) return ExpectedTypeFamily::String;
  if (low.find("bin") != std::string::npos || low.find("blob") != std::string::npos ||
      low.find("bytea") != std::string::npos || low.find("raw") != std::string::npos) return ExpectedTypeFamily::Binary;
  return ExpectedTypeFamily::Unknown;
}

ExpectedTypeFamily classifyColumnType(const ColumnDefinition &col) noexcept {
  if (col.sqlType) {
    switch (col.sqlType->family) {
    case TypeFamily::Boolean: return ExpectedTypeFamily::Boolean;
    case TypeFamily::Integer: case TypeFamily::Numeric:
    case TypeFamily::Decimal: case TypeFamily::Floating: return ExpectedTypeFamily::Numeric;
    case TypeFamily::String: case TypeFamily::Character:
    case TypeFamily::VarCharacter: return ExpectedTypeFamily::String;
    case TypeFamily::Bytes: case TypeFamily::Binary:
    case TypeFamily::VarBinary: return ExpectedTypeFamily::Binary;
    case TypeFamily::Date: case TypeFamily::Time:
    case TypeFamily::Timestamp: case TypeFamily::Interval: return ExpectedTypeFamily::Temporal;
    case TypeFamily::Null: case TypeFamily::Unknown: break;
    }
    if (!col.sqlType->opaqueName.empty()) {
      const auto fam = classifyTypeName(col.sqlType->opaqueName.back());
      if (fam != ExpectedTypeFamily::Unknown) return fam;
    }
  }
  switch (col.type) {
  case ValueType::Boolean: return ExpectedTypeFamily::Boolean;
  case ValueType::Integer: case ValueType::Decimal: return ExpectedTypeFamily::Numeric;
  case ValueType::String: return ExpectedTypeFamily::String;
  case ValueType::Binary: return ExpectedTypeFamily::Binary;
  case ValueType::Null: case ValueType::Unknown: return ExpectedTypeFamily::Unknown;
  }
  return ExpectedTypeFamily::Unknown;
}

// Stage 1: Abbreviation & live-template hint contributor.
class AbbreviationSnippetContributor final : public ICompletionContributor {
public:
  std::string_view id() const override { return "builtin.snippet_abbreviations"; }
  CompletionStage stage() const override { return CompletionStage::Snippets; }
  int priority() const override { return 90; }

  bool supports(const CompletionContributorContext &ctx) const override {
    if (ctx.hasTag("no_snippets") || ctx.prefix.empty()) return false;
    return allowsSnippetSite(ctx.siteKind);
  }

  void contribute(const CompletionContributorContext &ctx,
                  std::vector<CompletionItem> &out) const override {
    struct TemplateSpec {
      const char *abbr;
      const char *body;
      std::size_t caretOffsetFromEnd;
      const char *detail;
    };
    static constexpr TemplateSpec kTemplates[] = {
        {"sf", "SELECT * FROM ", 0, "snippet: SELECT * FROM"},
        {"sc", "SELECT COUNT(*) FROM ", 0, "snippet: SELECT COUNT(*) FROM"},
        {"ij", "INNER JOIN  ON ", 4, "snippet: INNER JOIN ... ON"},
        {"lj", "LEFT JOIN  ON ", 4, "snippet: LEFT JOIN ... ON"},
        {"gb", "GROUP BY ", 0, "snippet: GROUP BY"},
        {"ob", "ORDER BY ", 0, "snippet: ORDER BY"},
        {"cte", "WITH cte AS (\n  SELECT \n)\nSELECT * FROM cte", 22,
         "snippet: common table expression"},
    };
    for (const auto &tpl : kTemplates) {
      if (!startsWithCI(tpl.abbr, ctx.prefix)) continue;
      const std::string text = applyCaseMode(tpl.body, ctx.keywordCase);
      CompletionItem item;
      item.label = tpl.abbr;
      item.insertText = text;
      item.detail = tpl.detail;
      item.kind = CompletionKind::Snippet;
      item.replacement = ctx.replacement;
      item.cursor = text.size() > tpl.caretOffsetFromEnd
                        ? text.size() - tpl.caretOffsetFromEnd
                        : text.size();
      item.selection = 0;
      item.priority = priority();
      if (foldLower(tpl.abbr) == foldLower(ctx.prefix)) {
        item.priority += 35;
      }
      out.push_back(std::move(item));
    }
  }
};

// Stage 2: Deduplication & case-normalized keyword contributor.
class CaseNormalizedKeywordContributor final : public ICompletionContributor {
public:
  std::string_view id() const override { return "builtin.case_normalized_keywords"; }
  CompletionStage stage() const override { return CompletionStage::DialectKeyword; }
  int priority() const override { return 60; }

  bool supports(const CompletionContributorContext &ctx) const override {
    if (ctx.prefix.empty()) return false;
    if (ctx.automatic && ctx.prefix.size() < 2) return false;
    return allowsKeywordSite(ctx.siteKind);
  }

  void contribute(const CompletionContributorContext &ctx,
                  std::vector<CompletionItem> &out) const override {
    static constexpr const char *kKeywords[] = {
        "SELECT", "FROM", "WHERE", "JOIN", "INNER", "LEFT", "RIGHT", "FULL",
        "OUTER", "CROSS", "ON", "USING", "GROUP BY", "HAVING", "ORDER BY",
        "LIMIT", "OFFSET", "UNION", "UNION ALL", "INTERSECT", "EXCEPT",
        "DISTINCT", "WITH", "AS", "CASE", "WHEN", "THEN", "ELSE", "END",
        "AND", "OR", "NOT", "IS NULL", "IS NOT NULL", "EXISTS", "BETWEEN",
        "LIKE", "IN", "INSERT INTO", "VALUES", "UPDATE", "SET", "DELETE FROM",
        "COALESCE", "CAST", "NULL", "TRUE", "FALSE",
    };
    std::unordered_set<std::string> emitted;
    for (const char *raw : kKeywords) {
      if (!startsWithCI(raw, ctx.prefix)) continue;
      const std::string key = foldLower(raw);
      if (!emitted.insert(key).second) continue;
      const std::string text = applyCaseMode(raw, ctx.keywordCase);
      CompletionItem item;
      item.label = text;
      item.insertText = text;
      item.detail = "keyword";
      item.kind = CompletionKind::Keyword;
      item.replacement = ctx.replacement;
      item.cursor = text.size();
      item.selection = 0;
      item.priority = priority();
      if (key == foldLower(ctx.prefix)) {
        item.priority += 15;
      }
      out.push_back(std::move(item));
    }
  }
};

// Stage 3: Expected-type relevance boost contributor.
class ExpectedTypeBoostContributor final : public ICompletionContributor {
public:
  std::string_view id() const override { return "builtin.expected_type_boost"; }
  CompletionStage stage() const override { return CompletionStage::ScopeSymbols; }
  int priority() const override { return 120; }

  bool supports(const CompletionContributorContext &ctx) const override {
    return !ctx.expectedTypeName.empty();
  }

  void contribute(const CompletionContributorContext &ctx,
                  std::vector<CompletionItem> &out) const override {
    const ExpectedTypeFamily expected = classifyTypeName(ctx.expectedTypeName);
    if (expected == ExpectedTypeFamily::Unknown) return;

    auto emitLiteral = [&](const char *word, const char *reason, int bonus) {
      if (!startsWithCI(word, ctx.prefix)) return;
      const std::string text = applyCaseMode(word, ctx.keywordCase);
      CompletionItem item;
      item.label = text;
      item.insertText = text;
      item.detail = reason;
      item.kind = CompletionKind::Keyword;
      item.replacement = ctx.replacement;
      item.cursor = text.size();
      item.selection = 0;
      item.priority = priority() + bonus;
      out.push_back(std::move(item));
    };

    if (expected == ExpectedTypeFamily::Boolean) {
      emitLiteral("TRUE", "boolean value", 40);
      emitLiteral("FALSE", "boolean value", 40);
    } else if (expected == ExpectedTypeFamily::Temporal) {
      emitLiteral("CURRENT_TIMESTAMP", "temporal value", 35);
      emitLiteral("CURRENT_DATE", "temporal value", 35);
    }

    if (!ctx.catalog || ctx.visibleTables.empty()) return;

    NameResolutionContext names;
    names.dialect = ctx.profile.dialect;
    std::size_t scannedTables = 0;
    std::size_t emittedCols = 0;
    constexpr std::size_t kMaxTables = 16;
    constexpr std::size_t kMaxBoostedCols = 64;

    for (const auto &tblName : ctx.visibleTables) {
      if (++scannedTables > kMaxTables || emittedCols >= kMaxBoostedCols) break;
      const auto parts = splitQualifiedName(tblName);
      if (parts.empty()) continue;
      const auto table = ctx.catalog->findTable(names, parts);
      if (!table) continue;
      for (const auto &col : table->columns) {
        if (emittedCols >= kMaxBoostedCols) break;
        if (col.hidden || col.name.empty() || !startsWithCI(col.name, ctx.prefix)) continue;
        if (classifyColumnType(col) != expected) continue;
        CompletionItem item;
        item.label = col.name;
        item.insertText = col.name;
        item.detail = "column (matches " + ctx.expectedTypeName + ")";
        item.kind = CompletionKind::Column;
        item.replacement = ctx.replacement;
        item.cursor = col.name.size();
        item.selection = 0;
        item.priority = priority() + 60;
        if (!ctx.prefix.empty() && foldLower(col.name) == foldLower(ctx.prefix)) {
          item.priority += 20;
        }
        out.push_back(std::move(item));
        ++emittedCols;
      }
    }
  }
};

} // namespace

void registerDefaultBuiltinCompletionContributors(CompletionContributorRegistry &registry) {
  registry.registerContributor(std::make_shared<AbbreviationSnippetContributor>());
  registry.registerContributor(std::make_shared<CaseNormalizedKeywordContributor>());
  registry.registerContributor(std::make_shared<ExpectedTypeBoostContributor>());
}

void ensureDefaultBuiltinCompletionContributorsRegistered() {
  static std::once_flag once;
  std::call_once(once, [] {
    registerDefaultBuiltinCompletionContributors(globalCompletionContributorRegistry());
  });
}

} // namespace quesail::sql::compiler
