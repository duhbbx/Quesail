#include "quesail/sql/compiler/mysql_temporal.hpp"
#include "calendar_fields.hpp"
#include "quesail/sql/compiler/literal_facts.hpp"
#include "parser.hpp"
#include <algorithm>
#include <tuple>

namespace quesail::sql::compiler {
SqlType mySqlTimestampAddType(std::string_view unit, const SqlType &offset, const SqlType &source) {
  SqlType type;
  // Overflow or an incomplete input date may produce NULL even for
  // non-null arguments. Unknown parameter types may trigger reprepare.
  type.nullability = Nullability::Nullable;
  const bool clock = unit == "HOUR" || unit == "MINUTE" || unit == "SECOND" || unit == "MICROSECOND";
  if (source.family == TypeFamily::Date && !clock) {
    type.family = TypeFamily::Date;
  } else if (source.family == TypeFamily::Time || source.family == TypeFamily::Date ||
             source.family == TypeFamily::Timestamp) {
    type.family = source.family == TypeFamily::Time && clock ? TypeFamily::Time : TypeFamily::Timestamp;
    if (type.family == TypeFamily::Timestamp) type.flavor = "datetime";
    type.timeZone = TimeZoneKind::Without;
    auto scale = source.family == TypeFamily::Date ? std::optional<int>(0) : source.precision;
    if (unit == "MICROSECOND") scale = 6;
    if (unit == "SECOND" && offset.family != TypeFamily::Integer) {
      if (offset.scale && scale) scale = std::min(6, std::max(*scale, *offset.scale));
      else if (scale != 6) scale.reset();
    }
    type.precision = scale;
  } else if (source.family != TypeFamily::Unknown && source.family != TypeFamily::Null) {
    type.family = TypeFamily::VarCharacter;
  }
  return type;
}

namespace {
struct CalendarInstant {
  std::array<int,7> fields{};
  std::int64_t day() const { return *calendarField(fields, "DAY", true); }
  std::int64_t micros() const {
    return ((day() * 24 + fields[3]) * 3600 + fields[4] * 60 + fields[5]) * 1000000 + fields[6];
  }
  auto monthPosition() const {
    return std::tie(fields[2], fields[3], fields[4], fields[5], fields[6]);
  }
};

// Accept only an unambiguous Gregorian date with optional clock fields.
// Exclude time zones, incomplete dates, permissive SQL modes, and any
// precision that could require rounding or truncation on the server.
std::optional<CalendarInstant> instant(const ModelExpression &e, std::string_view *issue = nullptr) {
  const std::string_view s = e.value;
  if (s.size() != 10 && s.size() != 19 && (s.size() < 21 || s.size() > 26)) return {};
  if (e.kind == ExprKind::TypedLiteral) {
    if (!e.castType || e.castType->name.size() != 1 || !e.castType->arguments.empty() ||
        !e.castType->modifiers.empty() || e.castType->arrayDimensions ||
        (!e.castType->nameQuoted.empty() && e.castType->nameQuoted.front())) return {};
    if (asciiUpper(e.castType->name.front()) != (s.size() == 10 ? "DATE" : "TIMESTAMP")) return {};
  } else if (e.kind != ExprKind::String || !e.mysqlOrEmpty().literalIntroducer.empty()) return {};
  if (s[4] != '-' || s[7] != '-' || (s.size() > 10 && (s[10] != ' ' || s[13] != ':' || s[16] != ':')) ||
      (s.size() > 19 && s[19] != '.')) return {};
  const auto digits = [&](std::size_t at, std::size_t count) {
    int result = 0;
    for (char ch : s.substr(at, count)) {
      if (ch < '0' || ch > '9') return -1;
      result = result * 10 + ch - '0';
    }
    return result;
  };
  CalendarInstant value;
  auto &f = value.fields;
  f[0] = digits(0,4);
  f[1] = digits(5,2);
  f[2] = digits(8,2);
  // Incomplete dates and February 30 depend on server modes. Values
  // beyond December or day 31 cannot be enabled by ALLOW_INVALID_DATES.
  if (f[1] > 12 || f[2] > 31) {
    if (issue) *issue = f[1] > 12 ? "MySQL month exceeds 12" : "MySQL day exceeds 31";
    return {};
  }
  if (s.size() > 10) {
    f[3] = digits(11,2);
    f[4] = digits(14,2);
    f[5] = digits(17,2);
    if (f[3] < 0 || f[4] < 0 || f[5] < 0) return {};
    if (f[3] > 23 || f[4] > 59 || f[5] > 59) {
      if (issue) *issue = "MySQL timestamp clock exceeds 23:59:59";
      return {};
    }
    if (s.size() > 19) {
      f[6] = digits(20, s.size() - 20);
      if (f[6] < 0) return {};
      for (auto i = s.size(); i < 26; ++i) f[6] *= 10;
    }
  }
  if (f[0] < 1000 || f[1] < 1 || f[2] < 1 || f[2] > monthLength(f[0], f[1])) return {};
  return value;
}

bool nativeCall(const ModelProgram &program, const ModelExpression &call) {
  return program.sourceProfile() == DialectProfile{Dialect::MySQL} && call.kind == ExprKind::Call &&
         call.name.size() == 1 && !call.routineResolved && (call.nameQuoted.empty() || !call.nameQuoted.front()) &&
         !call.distinct && !call.extraOrEmpty().aggregateInputOrder && !call.extraOrEmpty().window && !call.extraOrEmpty().withinGroup;
}
} // namespace

std::string_view mySqlCalendarLiteralIssue(const ModelExpression &literal) {
  std::string_view issue;
  if (literal.kind == ExprKind::TypedLiteral) instant(literal, &issue);
  return issue;
}

std::optional<std::string> mySqlCalendarDate(const ModelProgram &program, const ModelStatement &q,
                                             const ModelExpression &call) {
  if (call.kind == ExprKind::TypedLiteral && program.sourceProfile() == DialectProfile{Dialect::MySQL} &&
      call.value.size() == 10 && instant(call)) return call.value;
  if (!nativeCall(program, call) || asciiUpper(call.name.front()) != "TIMESTAMPADD" ||
      call.operands.size() != 3) return {};
  const auto &part = q.expressions.at(call.operands.front());
  const auto &input = q.expressions.at(call.operands.back());
  if (part.kind != ExprKind::DatePart || input.kind != ExprKind::TypedLiteral || input.value.size() != 10) return {};
  const auto unit = mySqlDatePart(part.value);
  const auto date = instant(input);
  const auto amount = portableIntegerLiteral(q, call.operands[1]);
  if (!date || !amount) return {};
  auto f = date->fields;
  if (!shiftGregorianDate(f, unit, *amount) || f[0] < 1000) return {};
  const auto pad = [](int n) { return (n < 10 ? "0" : "") + std::to_string(n); };
  return std::to_string(f[0]) + "-" + pad(f[1]) + "-" + pad(f[2]);
}

std::optional<std::int64_t> mySqlCalendarInteger(const ModelProgram &program, const ModelStatement &q,
                                                 const ModelExpression &call) {
  if (!nativeCall(program, call)) return {};
  const auto name = asciiUpper(call.name.front());
  const bool dateOnly = name == "DATEDIFF";
  if ((!dateOnly && name != "TIMESTAMPDIFF") || call.operands.size() != (dateOnly ? 2u : 3u)) return {};
  const auto start = instant(q.expressions.at(call.operands[1]));
  const auto end = instant(q.expressions.at(call.operands[dateOnly ? 0 : 2]));
  if (!start || !end) return {};
  if (dateOnly) return end->day() - start->day();
  const auto &part = q.expressions.at(call.operands.front());
  if (part.kind != ExprKind::DatePart) return {};
  const auto unit = mySqlDatePart(part.value);
  if (unit == "MONTH" || unit == "QUARTER" || unit == "YEAR") {
    // Remove any unfinished month in the direction of travel before
    // converting to quarters or years. A leap-day anniversary can fall short.
    int months = (end->fields[0] - start->fields[0]) * 12 + end->fields[1] - start->fields[1];
    if (months > 0 && end->monthPosition() < start->monthPosition()) --months;
    if (months < 0 && end->monthPosition() > start->monthPosition()) ++months;
    return months / (unit == "YEAR" ? 12 : unit == "QUARTER" ? 3 : 1);
  }
  // 1000..9999 fits in signed 64-bit microseconds. Integer division
  // truncates towards zero, including spans shorter than one unit.
  const auto delta = end->micros() - start->micros();
  if (unit == "MICROSECOND") return delta;
  if (unit == "SECOND") return delta / 1000000;
  if (unit == "MINUTE") return delta / 60000000;
  if (unit == "HOUR") return delta / 3600000000LL;
  if (unit == "DAY") return delta / 86400000000LL;
  if (unit == "WEEK") return delta / 604800000000LL;
  return {};
}
} // namespace quesail::sql::compiler
