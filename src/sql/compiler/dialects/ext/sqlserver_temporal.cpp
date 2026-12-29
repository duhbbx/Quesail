#include "quesail/sql/compiler/sqlserver_temporal.hpp"
#include "parser.hpp"
#include <limits>
#include "calendar_fields.hpp"
#include "quesail/sql/compiler/sqlserver_constructors.hpp"

namespace quesail::sql::compiler {
namespace {
struct Offset {
  std::int64_t amount = 0;
  bool overflow = false, exact = false;
};

std::optional<Offset> readOffset(const ModelStatement &q, const ModelExpression &call, bool bigint) {
  if (call.operands.size() != 3) return {};
  const auto *value = &q.expressions.at(call.operands[1]);
  const bool negative = value->kind == ExprKind::Unary && value->value == "-";
  if (value->kind == ExprKind::Unary && (negative || value->value == "+") && value->operands.size() == 1)
    value = &q.expressions.at(value->operands.front());
  if (value->kind != ExprKind::Number) return {};
  const std::string_view digits = value->value;
  if (digits.empty() || digits == "." || digits.find_first_not_of("0123456789.") != std::string_view::npos) return {};
  const auto point = digits.find('.');
  if (point != std::string_view::npos && digits.find('.', point+1) != std::string_view::npos) return {};
  // SQL Server truncates fractional offsets towards zero. Accumulate in
  // the negative domain so INT64_MIN never has to be negated.
  const auto minimum = bigint ? (std::numeric_limits<std::int64_t>::min)() : -2147483648LL;
  const auto limit = negative ? minimum : minimum + 1;
  std::int64_t n = 0;
  for (const char ch : digits.substr(0, point)) {
    const int digit = ch - '0';
    if (n < limit / 10 || (n == limit / 10 && digit > -(limit % 10))) return Offset{0, true};
    n = n * 10 - digit;
  }
  // A wider decimal may already have rounded before DATEADD sees it.
  return Offset{negative ? n : -n, false, digits.size() - (point != std::string_view::npos) <= 38};
}

// DATEADD string input resolves to legacy datetime. Limit evaluation to
// unseparated dates and ISO 8601 timestamps with the literal T separator.
SqlServerDateAddition legacyDateTime(std::string_view s) {
  SqlServerCalendarValue value;
  value.result = "DATETIME";
  value.precision = 3;
  const auto digits = [](std::string_view v) {
    return !v.empty() && v.find_first_not_of("0123456789") == std::string_view::npos;
  };
  const bool compact = s.size() == 8 && digits(s);
  if (!compact && (s.size() < 19 || s[4] != '-' || s[7] != '-' || s[10] != 'T' ||
                   s[13] != ':' || s[16] != ':' || !digits(s.substr(0,4)) || !digits(s.substr(5,2)) ||
                   !digits(s.substr(8,2)) || !digits(s.substr(11,2)) || !digits(s.substr(14,2)) ||
                   !digits(s.substr(17,2)))) return {};
  if (compact) {
    const std::string date = std::string(s.substr(0,4)) + "-" + std::string(s.substr(4,2)) + "-" + std::string(s.substr(6));
    const auto fields = gregorianDateFields(date);
    if (!fields || fields->front() < 1753) return {{}, "DATEADD invalid datetime literal", 2};
    value.fields = *fields;
    return {value};
  }
  const auto fields = gregorianDateFields(s.substr(0,10));
  if (!fields || fields->front() < 1753) return {{}, "DATEADD invalid datetime literal", 2};
  auto &f = value.fields;
  f = *fields;
  const auto pair = [&](int pos) { return (s[pos]-'0') * 10 + s[pos+1]-'0'; };
  f[3] = pair(11);
  f[4] = pair(14);
  f[5] = pair(17);
  if (f[3] > 23 || f[4] > 59 || f[5] > 59) return {{}, "DATEADD invalid clock time", 2};
  auto suffix = s.substr(19);
  int ms = 0;
  if (!suffix.empty() && suffix.front() == '.') {
    suffix.remove_prefix(1);
    auto width = suffix.find_first_not_of("0123456789");
    if (width == std::string_view::npos) width = suffix.size();
    if (!width) return {};
    if (width > 3) return {{}, "DATEADD datetime literal exceeds three fractional digits", 2};
    for (const char digit : suffix.substr(0, width)) ms = ms * 10 + digit - '0';
    if (width == 1) ms *= 100;
    if (width == 2) ms *= 10;
    suffix.remove_prefix(width);
  }
  if (!suffix.empty()) {
    if (suffix.size() == 6 && (suffix.front() == '+' || suffix.front() == '-') && suffix[3] == ':' &&
        digits(suffix.substr(1,2)) && digits(suffix.substr(4,2)))
      return {{}, "DATEADD datetime literal cannot contain a time zone offset", 2};
    return {};
  }
  if (ms == 999 && s.substr(0,19) == "9999-12-31T23:59:59")
    return {{}, "DATEADD datetime rounding exceeds the maximum date", 2};
  if (ms % 10) return {}; // Avoid rounding a datetime tick through decimal milliseconds.
  f[6] = ms * 10000;
  return {value};
}

bool dateInRange(const SqlServerCalendarValue &value) {
  const auto &f = value.fields;
  if (value.result == "DATETIME") return f[0] >= 1753;
  if (value.result == "SMALLDATETIME")
    return f[0] >= 1900 && (f[0] < 2079 || (f[0] == 2079 && (f[1] < 6 || (f[1] == 6 && f[2] <= 6))));
  return true;
}

enum class Shift { Exact, Unknown, Overflow };
Shift shiftClock(SqlServerCalendarValue &value, std::string_view unit, std::int64_t amount) {
  constexpr std::int64_t second = 10000000, day = 86400 * second;
  std::int64_t factor;
  if (unit == "HOUR") factor = 3600 * second;
  else if (unit == "MINUTE") factor = 60 * second;
  else if (unit == "SECOND") factor = second;
  else if (unit == "MILLISECOND") factor = 10000;
  else if (unit == "MICROSECOND") factor = 10;
  else if (unit == "NANOSECOND") {
    // SQL Server rounds nanoseconds to 100 ns ticks. Keep negative
    // nonmultiples for the server rather than assuming a tie policy.
    if (amount % 100 < 0) return Shift::Unknown;
    amount = amount / 100 + (amount % 100 >= 50);
    factor = 1;
  } else return Shift::Unknown;
  if (value.result == "DATE") return Shift::Unknown;
  if ((value.result == "SMALLDATETIME" || value.result == "DATETIME") && factor < 10000)
    return Shift::Unknown;
  if (value.result == "SMALLDATETIME") {
    if (unit == "SECOND") {
      // Round to the nearest minute. A tie goes to the later minute.
      amount = amount / 60 + (amount % 60 >= 30) - (amount % 60 < -30);
      factor = 60 * second;
    } else if (unit == "MILLISECOND") return Shift::Unknown;
  }
  // Divide first: even a bigint offset in hours cannot overflow here.
  // One signed remainder plus one time-of-day fits comfortably in int64.
  const auto perDay = day / factor;
  auto days = amount / perDay;
  auto &f = value.fields;
  auto ticks = ((f[3] * 60 + f[4]) * 60 + f[5]) * second + f[6] + (amount % perDay) * factor;
  if (ticks < 0) { ticks += day; --days; }
  else if (ticks >= day) { ticks -= day; ++days; }
  if (value.result == "DATETIME" && ticks % 100000 != 0) return Shift::Unknown;
  if (value.result == "TIME" || value.result == "DATETIME2") {
    std::int64_t grid = 1;
    for (int i = value.precision; i < 7; ++i) grid *= 10;
    if (ticks % grid != 0) return Shift::Unknown;
  }
  if (value.result != "TIME" && days && !shiftGregorianDate(f, "DAY", days)) return Shift::Overflow;
  f[3] = static_cast<int>(ticks / second / 3600);
  f[4] = static_cast<int>(ticks / second / 60 % 60);
  f[5] = static_cast<int>(ticks / second % 60);
  f[6] = static_cast<int>(ticks % second);
  return Shift::Exact;
}
} // namespace

std::optional<bool> sqlServerOffsetFits(const ModelStatement &q, const ModelExpression &call, bool bigint) {
  const auto offset = readOffset(q, call, bigint);
  if (!offset) return {};
  return !offset->overflow;
}

SqlServerDateAddition sqlServerDateAdd(const ModelProgram &program, const ModelStatement &q,
                                      const ModelExpression &call, bool bigint) {
  if (program.sourceProfile(q) != DialectProfile{Dialect::SQLServer} ||
      call.kind != ExprKind::Call || call.name.size() != 1 || asciiUpper(call.name.front()) != "DATEADD" ||
      call.operands.size() != 3 || call.routineResolved || (!call.nameQuoted.empty() && call.nameQuoted.front()) ||
      call.distinct || call.extraOrEmpty().aggregateInputOrder || call.extraOrEmpty().window || call.extraOrEmpty().withinGroup) return {};
  const auto &part = q.expressions.at(call.operands.front());
  if (part.kind != ExprKind::DatePart) return {};
  auto unit = sqlServerDatePart(part.value, "DATEADD");
  if (unit.empty()) return {};
  const auto offset = readOffset(q, call, bigint);
  if (offset && offset->overflow)
    return {{}, bigint ? "DATEADD offset overflows bigint" : "DATEADD offset overflows int before SQL Server 2025"};
  const auto &source = q.expressions.at(call.operands.back());
  SqlServerCalendarValue value;
  if (source.kind == ExprKind::String) {
    const auto literal = legacyDateTime(source.value);
    if (!literal.exact) return literal;
    value = *literal.exact;
  } else {
    // Only leaf constructors are admitted, never an arbitrary DATEADD chain.
    if (source.kind != ExprKind::Call || source.name.size() != 1 ||
        !sqlServerConstructor(asciiUpper(source.name.front()))) return {};
    const auto input = sqlServerConstructedValue(program, q, source);
    if (!input) return {};
    value = *input;
  }
  if (q.expressions.at(call.operands[1]).kind == ExprKind::Null) value.isNull = true;
  else if (!offset || !offset->exact) return {};
  if (unit == "DAYOFYEAR" || unit == "WEEKDAY") unit = "DAY";
  const bool calendar = unit == "YEAR" || unit == "QUARTER" || unit == "MONTH" ||
                        unit == "WEEK" || unit == "DAY";
  if ((calendar && value.result == "TIME") || (!calendar && value.result == "DATE")) return {};
  if (value.isNull) return {value};
  constexpr auto overflow = "DATEADD result exceeds the input date type range";
  if (calendar) {
    if (!shiftGregorianDate(value.fields, unit, offset->amount)) return {{}, overflow};
  } else {
    const auto status = shiftClock(value, unit, offset->amount);
    if (status == Shift::Unknown) return {};
    if (status == Shift::Overflow) return {{}, overflow};
  }
  if (!dateInRange(value)) return {{}, overflow};
  return {value};
}

namespace {
// datetime2/time store up to seven fractional digits. Count individual
// boundaries before subtracting, so 23:59:59.9999999 to midnight crosses
// a second even though the elapsed time is just one tick.
std::optional<std::int64_t> clockField(const SqlServerCalendarValue &value,
                                       std::string_view unit, bool difference) {
  if (value.isNull || (value.result != "DATETIME2" && value.result != "TIME")) return {};
  const auto &f = value.fields;
  const std::int64_t days = difference && value.result != "TIME" ? *calendarField(f, "DAY", true) : 0;
  const auto hours = days * 24 + f[3];
  if (unit == "HOUR") return hours;
  const auto minutes = (difference ? hours * 60 : 0) + f[4];
  if (unit == "MINUTE") return minutes;
  const auto seconds = (difference ? minutes * 60 : 0) + f[5];
  if (unit == "SECOND") return seconds;
  const auto ticks = (difference ? seconds * 10000000 : 0) + f[6];
  if (unit == "MILLISECOND") return ticks / 10000;
  if (unit == "MICROSECOND") return ticks / 10;
  // Absolute tick counts fit int64 even in 9999. Absolute nanoseconds
  // do not. Scale a difference only after checking the result range.
  if (unit == "NANOSECOND") return difference ? ticks : ticks * 100;
  return {};
}
} // namespace

std::optional<std::int64_t> sqlServerCalendarInteger(const ModelProgram &program, const ModelStatement &q,
                                                    const ModelExpression &call) {
  if (program.sourceProfile() != DialectProfile{Dialect::SQLServer} || call.kind != ExprKind::Call ||
      call.name.size() != 1 || call.routineResolved || (!call.nameQuoted.empty() && call.nameQuoted.front()) ||
      call.distinct || call.extraOrEmpty().aggregateInputOrder || call.extraOrEmpty().window || call.extraOrEmpty().withinGroup) return {};
  const auto name = asciiUpper(call.name.front());
  const bool diff = name == "DATEDIFF" || name == "DATEDIFF_BIG";
  if ((!diff && name != "DATEPART") || call.operands.size() != (diff ? 3u : 2u)) return {};
  const auto &part = q.expressions.at(call.operands.front());
  if (part.kind != ExprKind::DatePart) return {};
  const auto unit = sqlServerDatePart(part.value, name);
  const bool clock = unit == "HOUR" || unit == "MINUTE" || unit == "SECOND" ||
                     unit == "MILLISECOND" || unit == "MICROSECOND" || unit == "NANOSECOND";
  if (clock) {
    const auto a = sqlServerConstructedValue(program, q, q.expressions.at(call.operands[1]));
    if (!a) return {};
    const auto first = clockField(*a, unit, diff);
    if (!first || !diff) return first;
    const auto b = sqlServerConstructedValue(program, q, q.expressions.at(call.operands[2]));
    if (!b || b->result != a->result) return {};
    const auto last = clockField(*b, unit, true);
    if (!last) return {};
    auto delta = *last - *first;
    if (unit == "NANOSECOND") {
      if (delta < (std::numeric_limits<std::int64_t>::min)() / 100 ||
          delta > (std::numeric_limits<std::int64_t>::max)() / 100) return {};
      delta *= 100;
    }
    if (name == "DATEDIFF" && (delta < -2147483648LL || delta > 2147483647LL)) return {};
    return delta;
  }
  const auto component = [&](ExprId id) -> std::optional<std::int64_t> {
    const auto &input = q.expressions.at(id);
    if (auto value = sqlServerConstructedValue(program, q, input)) {
      if (value->isNull || value->result == "TIME") return {};
      return calendarField(value->fields, unit, diff);
    }
    // Only unseparated yyyyMMdd is admitted. Never infer DATEFORMAT,
    // language, time zones, week settings or the two-digit year cutoff.
    const auto &s = input.value;
    if (input.kind != ExprKind::String || s.size() != 8 ||
        s.find_first_not_of("0123456789") != std::string::npos) return {};
    const auto pair = [&](int i) { return (s[i] - '0') * 10 + (s[i+1] - '0'); };
    const int year = pair(0) * 100 + pair(2), month = pair(4), day = pair(6);
    if (year < 1000 || month < 1 || month > 12 || day < 1) return {};
    if (day > monthLength(year, month)) return {};
    return calendarField({year,month,day}, unit, diff);
  };
  const auto first = component(call.operands[1]);
  if (!first || !diff) return first;
  const auto last = component(call.operands[2]);
  if (!last) return {};
  return *last - *first;
}
} // namespace quesail::sql::compiler
