#include "quesail/sql/compiler/qualified_interval.hpp"
#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"

namespace quesail::sql::compiler {
namespace {
using Field = IntervalField;
Field lastField(const IntervalSpec &s) {
  return s.trailing == Field::None ? s.leading : s.trailing;
}
int index(Field f) { return static_cast<int>(f) - 1; }
bool digit(char ch) { return ch >= '0' && ch <= '9'; }
bool space(char ch) { return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r'; }
} // namespace

std::string validateDamengInterval(const IntervalSpec &s) {
  if (s.leading == Field::None) return "DM8 INTERVAL requires a leading field";
  if (s.leadingPrecision && (*s.leadingPrecision < 1 || *s.leadingPrecision > 9))
    return "DM8 interval leading precision must be between 1 and 9";
  if (s.fractionalPrecision && (*s.fractionalPrecision < 0 || *s.fractionalPrecision > 6))
    return "DM8 fractional second precision must be between 0 and 6";
  // Field order and the two disjoint field groups follow the common grammar.
  return validateIntervalSpec(s, referenceEngineDialect(CoreReferenceEngine::Oracle));
}

SqlType damengIntervalType(const IntervalSpec &s, bool literal) {
  SqlType type;
  type.family = TypeFamily::Interval;
  type.intervalLeading = s.leading;
  type.intervalTrailing = s.trailing;
  type.intervalLeadingPrecision = s.leadingPrecision.value_or(literal ? 9 : 2);
  if (lastField(s) == Field::Second) type.precision = s.fractionalPrecision.value_or(6);
  type.flavor = s.leading <= Field::Month ? "dameng-interval-year-month" : "dameng-interval-day-second";
  return type;
}

QualifiedInterval inspectQualifiedInterval(DialectProfile profile, const IntervalSpec &s, std::string_view text) {
  QualifiedInterval result;
  const auto invalid = [&](std::string_view error) {
    result.error = error;
    return result;
  };
  const bool dm = profile.extension == SqlExtension::Dameng;
  if (!syntaxDialectTraits(profile).isOracle || (!dm && profile.extension != SqlExtension::None)) return result;
  if (dm ? !validateDamengInterval(s).empty() : !validateIntervalSpec(s, referenceEngineDialect(CoreReferenceEngine::Oracle)).empty())
    return invalid("invalid interval qualifier");
  // Oracle allows SECOND(0) on a column. Its literal grammar has a
  // separate fractional precision range. Leading precision may be zero.
  if (!dm && s.fractionalPrecision == 0)
    return invalid("Oracle interval literal fractional precision must be between 1 and 9");
  const auto skipSpaces = [&] {
    while (!text.empty() && space(text.front())) text.remove_prefix(1);
  };
  skipSpaces();
  const int sign = !text.empty() && text.front() == '-' ? -1 : 1;
  if (!text.empty() && (text.front() == '-' || text.front() == '+')) text.remove_prefix(1);
  const int first = index(s.leading), last = index(lastField(s));
  constexpr int limits[] = {0, 11, 0, 23, 59, 59};
  for (int i = first; i <= last; ++i) {
    if (i != first) {
      if (i == index(Field::Hour)) {
        if (text.empty() || !space(text.front())) return invalid("expected a space between day and hour");
        skipSpaces();
      } else {
        const char delimiter = i == index(Field::Month) ? '-' : ':';
        if (text.empty() || text.front() != delimiter) return invalid("invalid interval field delimiter");
        text.remove_prefix(1);
      }
    }
    if (text.empty() || !digit(text.front())) return invalid("expected an interval field value");
    // Leading zeros are not significant for a field's numeric range.
    const int width = i == first ? s.leadingPrecision.value_or(dm ? 9 : 2) : 2;
    int significant = 0, value = 0;
    while (!text.empty() && digit(text.front())) {
      if ((value || text.front() != '0') && ++significant > width)
        return invalid(i == first ? "interval value exceeds its leading precision" : "interval subfield out of range");
      value = value * 10 + text.front() - '0';
      text.remove_prefix(1);
    }
    if (i != first && value > limits[i]) return invalid("interval subfield out of range");
    result.components[i] = sign * value;
  }
  bool exact = true;
  if (last == index(Field::Second) && !text.empty() && text.front() == '.') {
    text.remove_prefix(1);
    if (text.empty() || !digit(text.front())) return invalid("missing interval fractional seconds");
    const int precision = s.fractionalPrecision.value_or(6);
    int digits = 0, fraction = 0;
    while (!text.empty() && digit(text.front())) {
      if (digits < precision) {
        fraction = fraction * 10 + text.front() - '0';
        ++digits;
      } else if (text.front() != '0') {
        // Leave rounding to the server. Never approximate for a rewrite.
        exact = false;
      }
      text.remove_prefix(1);
    }
    while (digits++ < 9) fraction *= 10;
    result.components[6] = sign * fraction;
  }
  skipSpaces();
  if (!text.empty()) return invalid("unexpected text in interval literal");
  result.leading = s.leading;
  result.trailing = s.trailing;
  if (!dm) {
    // Oracle stores abbreviated units as YEAR TO MONTH or DAY TO SECOND.
    // Carry within each family only. For example -25 HOUR has day -1 and
    // hour -1. PostgreSQL would otherwise store all 25 hours as time.
    auto &v = result.components;
    if (s.leading <= Field::Month) {
      result.leading = Field::Year;
      result.trailing = Field::Month;
      v[0] += v[1] / 12;
      v[1] %= 12;
    } else {
      result.leading = Field::Day;
      result.trailing = Field::Second;
      v[4] += v[5] / 60;
      v[5] %= 60;
      v[3] += v[4] / 60;
      v[4] %= 60;
      v[2] += v[3] / 24;
      v[3] %= 24;
    }
  }
  result.exact = exact;
  return result;
}

std::optional<QualifiedInterval> exactQualifiedInterval(DialectProfile profile, const ModelExpression &e) {
  if (e.kind != ExprKind::Interval || !e.interval || !e.operands.empty() || e.value.size() > 64) return {};
  const auto result = inspectQualifiedInterval(profile, *e.interval, e.value);
  if (!result.exact) return {};
  return result;
}
} // namespace quesail::sql::compiler
