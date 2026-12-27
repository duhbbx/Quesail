// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "completion_scoring.hpp"
#include "quesail/sql/compiler/completion_match.hpp"
#include <algorithm>
#include <cctype>
#include <string>
#include <unordered_set>

namespace quesail::sql::compiler::completion_detail {
namespace {

constexpr std::string_view kDetailSep = " \xc2\xb7 "; // " · "

char upChar(char ch) noexcept {
  return (ch >= 'a' && ch <= 'z') ? static_cast<char>(ch - ('a' - 'A')) : ch;
}

std::string upperFold(std::string_view s) {
  std::string out;
  out.reserve(s.size());
  for (char ch : s) out.push_back(upChar(ch));
  return out;
}

bool ieq(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  for (std::size_t i = 0; i < a.size(); ++i) {
    if (upChar(a[i]) != upChar(b[i])) return false;
  }
  return true;
}

std::string_view trimView(std::string_view s) noexcept {
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
  while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
  return s;
}

std::string_view bareIdentifier(std::string_view label) noexcept {
  const auto dot = label.rfind('.');
  return dot == std::string_view::npos ? label : label.substr(dot + 1);
}

std::string_view qualifierOfLabel(std::string_view label) noexcept {
  const auto dot = label.rfind('.');
  if (dot == std::string_view::npos) return {};
  return label.substr(0, dot);
}

std::string_view detailSourcePrefix(std::string_view detail) noexcept {
  const auto sep = detail.find(kDetailSep);
  return trimView(sep == std::string_view::npos ? detail : detail.substr(0, sep));
}

bool isNumericType(TypeFamily f) noexcept {
  return f == TypeFamily::Integer || f == TypeFamily::Numeric ||
         f == TypeFamily::Decimal || f == TypeFamily::Floating;
}

bool isNumericValue(ValueType v) noexcept {
  return v == ValueType::Integer || v == ValueType::Decimal;
}

bool isStringType(TypeFamily f) noexcept {
  return f == TypeFamily::String || f == TypeFamily::Character || f == TypeFamily::VarCharacter;
}

bool isTemporalType(TypeFamily f) noexcept {
  return f == TypeFamily::Date || f == TypeFamily::Time ||
         f == TypeFamily::Timestamp || f == TypeFamily::Interval;
}

bool isBinaryType(TypeFamily f) noexcept {
  return f == TypeFamily::Bytes || f == TypeFamily::Binary || f == TypeFamily::VarBinary;
}

struct ParsedItemType {
  ValueType valueType = ValueType::Unknown;
  TypeFamily typeFamily = TypeFamily::Unknown;
  bool known() const noexcept {
    return valueType != ValueType::Unknown || typeFamily != TypeFamily::Unknown;
  }
};

ParsedItemType parseTypeSegment(std::string_view raw) {
  raw = trimView(raw);
  if (raw.empty()) return {};
  const auto paren = raw.find('(');
  if (paren != std::string_view::npos) raw = trimView(raw.substr(0, paren));
  const std::string up = upperFold(raw);
  if (up == "INTEGER" || up == "INT" || up == "BIGINT" || up == "SMALLINT" ||
      up == "TINYINT" || up == "MEDIUMINT" || up == "SERIAL" || up == "BIGSERIAL") {
    return {ValueType::Integer, TypeFamily::Integer};
  }
  if (up == "DECIMAL" || up == "NUMERIC" || up == "NUMBER" || up == "FLOAT" ||
      up == "DOUBLE" || up == "REAL" || up == "MONEY") {
    return {ValueType::Decimal, TypeFamily::Decimal};
  }
  if (up == "STRING" || up == "VARCHAR" || up == "VARCHAR2" || up == "NVARCHAR" ||
      up == "CHAR" || up == "NCHAR" || up == "TEXT" || up == "CLOB" || up == "UUID") {
    return {ValueType::String, TypeFamily::String};
  }
  if (up == "BOOLEAN" || up == "BOOL" || up == "BIT") {
    return {ValueType::Boolean, TypeFamily::Boolean};
  }
  if (up == "BINARY" || up == "VARBINARY" || up == "BLOB" || up == "BYTEA" || up == "BYTES") {
    return {ValueType::Binary, TypeFamily::Binary};
  }
  if (up == "DATE") return {ValueType::Unknown, TypeFamily::Date};
  if (up == "TIME" || up == "TIMETZ") return {ValueType::Unknown, TypeFamily::Time};
  if (up == "TIMESTAMP" || up == "TIMESTAMPTZ" || up == "DATETIME" || up == "DATETIME2") {
    return {ValueType::Unknown, TypeFamily::Timestamp};
  }
  if (up == "INTERVAL") return {ValueType::Unknown, TypeFamily::Interval};
  return {};
}

ParsedItemType inferTypeFromDetail(std::string_view detail) {
  for (std::size_t pos = 0; pos <= detail.size();) {
    const auto next = detail.find(kDetailSep, pos);
    const std::string_view seg =
        next == std::string_view::npos ? detail.substr(pos) : detail.substr(pos, next - pos);
    const ParsedItemType parsed = parseTypeSegment(seg);
    if (parsed.known()) return parsed;
    if (next == std::string_view::npos) break;
    pos = next + kDetailSep.size();
  }
  return {};
}

std::string singularize(std::string name) {
  if (name.size() > 3 && ieq(name.substr(name.size() - 3), "ies")) {
    return name.substr(0, name.size() - 3) + "y";
  }
  if (name.size() > 2 && (name.back() == 's' || name.back() == 'S') &&
      name[name.size() - 2] != 's' && name[name.size() - 2] != 'S') {
    name.pop_back();
  }
  return name;
}

std::string_view itemSourceRelation(const CompletionItem &item) noexcept {
  const auto q = qualifierOfLabel(item.label);
  if (!q.empty()) return q;
  return detailSourcePrefix(item.detail);
}

bool snippetMatchesFkHint(std::string_view label, const ForeignKeyJoinHint &hint) {
  if (hint.leftColumn.empty() || hint.rightColumn.empty()) return false;
  const std::string upLabel = upperFold(label);
  const std::string eqA = upperFold(hint.leftAlias + "." + hint.leftColumn);
  const std::string eqB = upperFold(hint.rightAlias + "." + hint.rightColumn);
  return upLabel.find(eqA) != std::string::npos && upLabel.find(eqB) != std::string::npos;
}

bool itemMatchesJoinKeyName(std::string_view colName,
                            std::string_view relName,
                            const CompletionScoringContext &ctx,
                            bool &explicitFk) {
  explicitFk = false;
  const std::string colUp = upperFold(colName);
  const std::string relUp = upperFold(relName);
  if (ctx.joinHints) {
    for (const auto &hint : *ctx.joinHints) {
      const bool leftMatch =
          ieq(hint.leftColumn, colName) &&
          (relName.empty() || ieq(hint.leftAlias, relName));
      const bool rightMatch =
          ieq(hint.rightColumn, colName) &&
          (relName.empty() || ieq(hint.rightAlias, relName));
      if (leftMatch || rightMatch) {
        if (!hint.inferred) {
          explicitFk = true;
          return true;
        }
        // Keep searching in case an explicit FK matches too.
        return true;
      }
    }
  }
  if (!ctx.visibleRelations || ctx.visibleRelations->size() < 2) return false;
  // Check explicit catalog foreign keys across visible relations.
  for (const auto &rel : *ctx.visibleRelations) {
    if (!rel.definition) continue;
    const std::string effAlias = !rel.alias.empty()
                                     ? rel.alias
                                     : (!rel.tableName.empty() ? rel.tableName.back() : std::string{});
    const bool isThisRel = relName.empty() || ieq(effAlias, relName);
    if (isThisRel) {
      for (const auto &fk : rel.definition->foreignKeys) {
        for (const auto &c : fk.columns) {
          if (ieq(c, colName)) {
            explicitFk = true;
            return true;
          }
        }
      }
    }
    // Check if another visible relation has an FK referencing this column.
    if (!rel.definition->name.empty()) {
      for (const auto &other : *ctx.visibleRelations) {
        if (!other.definition) continue;
        for (const auto &fk : other.definition->foreignKeys) {
          if (!ieq(fk.refTable, rel.definition->name)) continue;
          if (!isThisRel) continue;
          for (const auto &rc : fk.refColumns) {
            if (ieq(rc, colName)) {
              explicitFk = true;
              return true;
            }
          }
        }
      }
    }
  }
  // Convention match: `<table>_id` or `id` matching another visible table.
  if (colUp == "ID") {
    for (const auto &rel : *ctx.visibleRelations) {
      if (rel.definition && rel.definition->primaryKeyKnown) {
        for (const auto &pk : rel.definition->primaryKey) {
          if (ieq(pk, colName)) return true;
        }
      }
    }
    return false;
  }
  if (colUp.size() > 3 && colUp.compare(colUp.size() - 3, 3, "_ID") == 0) {
    const std::string stem = colUp.substr(0, colUp.size() - 3);
    for (const auto &rel : *ctx.visibleRelations) {
      const std::string tblName = !rel.tableName.empty() ? rel.tableName.back() : rel.alias;
      if (tblName.empty()) continue;
      if (!relUp.empty() && ieq(rel.alias, relName) && !ieq(tblName, relName)) continue;
      const std::string tblUp = upperFold(tblName);
      const std::string singUp = upperFold(singularize(tblName));
      if (stem == tblUp || stem == singUp) return true;
    }
  }
  return false;
}

} // namespace

int scoreMatchQuality(std::string_view candidateLabel,
                      std::string_view prefix,
                      bool allowFuzzy) {
  if (prefix.empty()) return 0;
  const std::string_view name = bareIdentifier(candidateLabel);
  if (ieq(name, prefix)) {
    return (name == prefix) ? 44 : 40;
  }
  if (name.size() > prefix.size() && ieq(name.substr(0, prefix.size()), prefix)) {
    const std::size_t extra = name.size() - prefix.size();
    const int closeness = extra <= 2 ? 8 : (extra <= 6 ? 4 : 0);
    return 24 + closeness;
  }
  if (!allowFuzzy) return -1000;

  std::string needle = upperFold(prefix);
  needle.erase(std::remove(needle.begin(), needle.end(), '_'), needle.end());
  if (needle.empty()) return 0;

  const auto initials = matchIdentifierInitials(name, needle);
  if (initials == InitialsMatch::Whole) return 14;
  if (initials == InitialsMatch::Prefix) return 10;
  if (matchIdentifierWordPrefixes(name, needle)) return 10;

  std::string folded = upperFold(name);
  folded.erase(std::remove(folded.begin(), folded.end(), '_'), folded.end());
  if (folded.find(needle) != std::string::npos) return 4;

  // Ordered subsequence fuzzy match.
  std::size_t pos = 0;
  for (char ch : needle) {
    pos = folded.find(ch, pos);
    if (pos == std::string::npos) return -1000;
    ++pos;
  }
  return 0;
}

int scoreTypeCompatibility(ValueType expectedValue,
                           TypeFamily expectedFamily,
                           ValueType candidateValue,
                           TypeFamily candidateFamily,
                           bool emptyPrefix) {
  const bool expKnown = expectedValue != ValueType::Unknown || expectedFamily != TypeFamily::Unknown;
  const bool candKnown = candidateValue != ValueType::Unknown || candidateFamily != TypeFamily::Unknown;
  if (!expKnown || !candKnown) return 0;

  const int exactBoost = emptyPrefix ? 18 : 10;
  const int compatBoost = emptyPrefix ? 10 : 5;
  const int mismatchPenalty = emptyPrefix ? -12 : -6;

  if (expectedFamily != TypeFamily::Unknown && candidateFamily != TypeFamily::Unknown) {
    if (expectedFamily == candidateFamily) return exactBoost;
    if (isNumericType(expectedFamily) && isNumericType(candidateFamily)) return compatBoost;
    if (isTemporalType(expectedFamily) && isTemporalType(candidateFamily)) return compatBoost;
    if (isStringType(expectedFamily) && isStringType(candidateFamily)) return exactBoost;
    if (isBinaryType(expectedFamily) && isBinaryType(candidateFamily)) return exactBoost;
    return mismatchPenalty;
  }

  // One or both sides only have coarse ValueType.
  const bool expNum = isNumericValue(expectedValue) || isNumericType(expectedFamily);
  const bool candNum = isNumericValue(candidateValue) || isNumericType(candidateFamily);
  if (expNum && candNum) {
    return (expectedValue == candidateValue && expectedValue != ValueType::Unknown)
               ? exactBoost
               : compatBoost;
  }
  const bool expTemp = isTemporalType(expectedFamily);
  const bool candTemp = isTemporalType(candidateFamily);
  if (expTemp || candTemp) return (expTemp && candTemp) ? compatBoost : mismatchPenalty;

  if (expectedValue != ValueType::Unknown && candidateValue != ValueType::Unknown) {
    return expectedValue == candidateValue ? exactBoost : mismatchPenalty;
  }
  return 0;
}

int scoreFkJoinKeyBoost(const CompletionItem &item,
                        const CompletionScoringContext &ctx) {
  const bool inJoinOn = ctx.isJoinCondition ||
                        ctx.syntaxContext == CompletionCstSyntaxContext::JoinOn ||
                        ctx.enclosingClause == CompletionCstSyntaxContext::JoinOn;
  if (!inJoinOn) return 0;

  if (item.kind == CompletionKind::Snippet) {
    if (ctx.joinHints) {
      for (const auto &hint : *ctx.joinHints) {
        if (snippetMatchesFkHint(item.label, hint)) {
          return hint.inferred ? 22 : 36;
        }
      }
    }
    if (item.detail.rfind("FK:", 0) == 0 || item.detail.rfind("FK ", 0) == 0) return 36;
    if (item.detail == "suggested join condition") return 20;
    return 0;
  }

  if (item.kind != CompletionKind::Column) return 0;
  const std::string_view colName = bareIdentifier(item.label);
  std::string_view relName = !ctx.qualifier.empty() ? ctx.qualifier : itemSourceRelation(item);
  bool explicitFk = false;
  if (!itemMatchesJoinKeyName(colName, relName, ctx, explicitFk)) return 0;
  return explicitFk ? 28 : 18;
}

int scoreScopePriority(const CompletionItem &item,
                       const CompletionScoringContext &ctx) {
  if (item.kind != CompletionKind::Column && item.kind != CompletionKind::Alias) return 0;
  if (!ctx.visibleRelations || ctx.visibleRelations->empty()) return 0;
  const std::string_view relName = !ctx.qualifier.empty() ? ctx.qualifier : itemSourceRelation(item);
  if (relName.empty()) return 0;

  int boost = 0;
  const std::size_t lastIdx = ctx.visibleRelations->size() - 1;
  for (std::size_t i = 0; i < ctx.visibleRelations->size(); ++i) {
    const auto &rel = (*ctx.visibleRelations)[i];
    const std::string_view effAlias = !rel.alias.empty()
                                          ? std::string_view(rel.alias)
                                          : (!rel.tableName.empty() ? std::string_view(rel.tableName.back())
                                                                    : std::string_view{});
    if (!ieq(effAlias, relName)) continue;
    if (rel.depth == 0) boost = std::max(boost, 6);
    else if (rel.depth == 1) boost = std::max(boost, 3);
    if (!ctx.qualifier.empty() && ieq(ctx.qualifier, effAlias)) boost += 4;
    if ((ctx.isJoinCondition || ctx.enclosingClause == CompletionCstSyntaxContext::JoinOn) &&
        rel.depth == 0 && i == lastIdx) {
      boost += 2;
    }
    break;
  }
  return boost;
}

CompletionScoreBreakdown evaluateCompletionScore(const CompletionItem &item,
                                                 const CompletionScoringContext &ctx) {
  CompletionScoreBreakdown score;
  if (item.kind == CompletionKind::Keyword || item.kind == CompletionKind::Type) {
    return score;
  }
  score.fkJoinKeyBoost = scoreFkJoinKeyBoost(item, ctx);
  score.scopePriorityBoost = scoreScopePriority(item, ctx);

  if (item.kind == CompletionKind::Column || item.kind == CompletionKind::Variable ||
      item.kind == CompletionKind::RoutineParameter) {
    if (!ctx.typeRankingAlreadyApplied) {
      const ParsedItemType candType = inferTypeFromDetail(item.detail);
      if (candType.known()) {
        score.typeCompatDelta = scoreTypeCompatibility(
            ctx.expectedValueType, ctx.expectedTypeFamily,
            candType.valueType, candType.typeFamily,
            ctx.prefix.empty());
      }
    }
  }

  if (!ctx.prefix.empty() && item.kind != CompletionKind::Snippet) {
    const int mq = scoreMatchQuality(item.label, ctx.prefix, true);
    if (mq > -1000) score.matchQualityDelta = mq / 4;
  }
  return score;
}

void applySmartCompletionScoring(const CompletionScoringContext &ctx,
                                 std::vector<CompletionItem> &items) {
  if (items.empty()) return;
  for (auto &item : items) {
    const auto breakdown = evaluateCompletionScore(item, ctx);
    item.priority += breakdown.total();
  }
}

} // namespace quesail::sql::compiler::completion_detail
