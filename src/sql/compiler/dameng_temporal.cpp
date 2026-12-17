#include "calendar_fields.hpp"
#include "quesail/sql/compiler/literal_facts.hpp"
#include "quesail/sql/compiler/dameng_temporal.hpp"
#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
namespace {
bool digit(char ch) { return ch >= '0' && ch <= '9'; }
bool space(char ch) { return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n'; }

class TemporalReader {
  std::string_view rest;
  DamengTemporalLiteral &value;

  void spaces() {
    while (!rest.empty() && space(rest.front())) rest.remove_prefix(1);
  }
  bool eat(char c) {
    if (rest.empty() || rest.front() != c) return false;
    rest.remove_prefix(1);
    return true;
  }
  int number(int width) {
    if (rest.empty() || !digit(rest.front())) return -1;
    int n = 0;
    while (width-- && !rest.empty() && digit(rest.front())) {
      n = n * 10 + rest.front() - '0';
      rest.remove_prefix(1);
    }
    return n;
  }
  bool separator() {
    if (rest.empty()) return false;
    const char ch = rest.front();
    if (space(ch)) spaces();
    else if (ch < '!' || ch > '~' || ch == '"' || digit(ch) ||
             (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')) return false;
    else rest.remove_prefix(1);
    return true;
  }

public:
  TemporalReader(std::string_view input, DamengTemporalLiteral &literal) : rest(input), value(literal) {
    spaces();
  }
  bool date() {
    auto &[y, m, d, hour, minute, second, fraction] = value.fields;
    const bool bc = eat('-');
    y = number(4);
    if (y <= 0 || (bc && y > 4712)) return false;
    if (bc) y = -y;
    const bool compact = !rest.empty() && digit(rest.front());
    if (!compact && !separator()) return false;
    m = number(2);
    if (m < 1 || m > 12 || (!compact && !separator())) return false;
    const auto before = rest.size();
    d = number(2);
    if (compact && before - rest.size() != 2) return false;
    constexpr int days[] = {0,31,28,31,30,31,30,31,31,30,31,30,31};
    // DM uses the Julian calendar before the 1582 transition. Never
    // transfer or fold dates from the transition gap or earlier.
    const int year = bc ? y + 1 : y;
    const bool leap = year % 4 == 0 && (year < 1582 || year % 100 != 0 || year % 400 == 0);
    return d >= 1 && d <= days[m] + (m == 2 && leap);
  }
  bool clock(bool afterDate) {
    if (afterDate && (rest.empty() || !space(rest.front()))) return false;
    spaces();
    auto &f = value.fields;
    f[3] = number(2);
    if (f[3] < 0 || f[3] > 23 || !eat(':')) return false;
    f[4] = number(2);
    if (f[4] < 0 || f[4] > 59 || !eat(':')) return false;
    f[5] = number(2);
    if (f[5] < 0 || f[5] > 59) return false;
    if (eat('.')) {
      const auto before = rest.size();
      f[6] = number(9);
      if (f[6] < 0) return false;
      value.precision = static_cast<int>(before - rest.size());
      for (int i = value.precision; i < 9; ++i) f[6] *= 10;
    }
    return true;
  }
  bool zone() {
    spaces();
    if (rest.empty()) return true;
    const bool negative = eat('-');
    if (!negative && !eat('+')) return false;
    value.zoned = true;
    const int hours = number(2);
    if (hours < 0 || hours > (negative ? 12 : 14) || !eat(':')) return false;
    const int minutes = number(2);
    return minutes >= 0 && minutes <= (hours == 14 ? 0 : 59);
  }
  bool done() {
    spaces();
    return rest.empty();
  }
};
} // namespace

DamengTemporalLiteral inspectDamengTemporalLiteral(TypeFamily family, std::string_view text) {
  DamengTemporalLiteral value;
  TemporalReader reader(text, value);
  if (family != TypeFamily::Date && family != TypeFamily::Timestamp && family != TypeFamily::Time)
    value.error = "not a Dameng temporal type";
  else if (family != TypeFamily::Time && !reader.date())
    value.error = "invalid Dameng calendar date";
  else if (family != TypeFamily::Date && !reader.clock(family == TypeFamily::Timestamp))
    value.error = "invalid Dameng clock time";
  else if (family != TypeFamily::Date && !reader.zone())
    value.error = "invalid Dameng time zone offset or fractional precision";
  else if (!reader.done())
    value.error = "unexpected text in Dameng temporal literal";
  else {
    const auto &f = value.fields;
    const bool modern = family == TypeFamily::Time || f[0] > 1582 ||
        (f[0] == 1582 && (f[1] > 10 || (f[1] == 10 && f[2] >= 15)));
    // Only canonical date and clock separators are independent of session
    // input formats. Both engines represent six fractional digits exactly.
    const auto at = family == TypeFamily::Timestamp ? 11u : 0u;
    const bool isoDate = family == TypeFamily::Time ||
        (text.size() >= 10 && text[4] == '-' && text[7] == '-' &&
         (family == TypeFamily::Date ? text.size() == 10 : text.size() > 10 && text[10] == ' '));
    const bool isoTime = family == TypeFamily::Date ||
        (text.size() == at + 8 + (value.precision ? 1 + value.precision : 0) &&
         text[at+2] == ':' && text[at+5] == ':');
    value.portable = modern && isoDate && isoTime && !value.zoned && value.precision <= 6;
  }
  return value;
}

std::optional<DamengTemporalLiteral> portableDamengTemporalLiteral(const ModelProgram &program,
                                                                  const ModelExpression &literal) {
  if (program.sourceDialect != Dialect::Oracle || program.sourceExtension != SqlExtension::Dameng ||
      literal.kind != ExprKind::TypedLiteral || !literal.castType || literal.value.size() > 26) return {};
  const auto &syntax = *literal.castType;
  if (syntax.name.size() != 1 || (!syntax.nameQuoted.empty() && syntax.nameQuoted.front()) ||
      !syntax.arguments.empty() || syntax.arrayDimensions || !syntax.modifiers.empty()) return {};
  const auto &type = program.types.get(literal.sqlType);
  const auto result = inspectDamengTemporalLiteral(type.family, literal.value);
  if (!result.portable || (type.family != TypeFamily::Date &&
      (type.timeZone != TimeZoneKind::Without || type.precision != result.precision))) return {};
  return result;
}

namespace {
bool nativeDateCall(const ModelProgram &program, const ModelExpression &call) {
  return program.sourceDialect == Dialect::Oracle && program.sourceExtension == SqlExtension::Dameng &&
         call.kind == ExprKind::Call && call.name.size() == 1 && !call.routineResolved &&
         (call.nameQuoted.empty() || !call.nameQuoted.front()) && !call.distinct && !call.extraOrEmpty().aggregateInputOrder &&
         !call.extraOrEmpty().window && !call.oracleOrEmpty().macroExpansion && !call.oracleOrEmpty().collectionSubscript;
}
} // namespace

std::optional<DamengTemporalLiteral> damengTemporalValue(const ModelProgram &program, const ModelStatement &q,
                                                        const ModelExpression &call) {
  if (call.kind == ExprKind::TypedLiteral) return portableDamengTemporalLiteral(program, call);
  if (!nativeDateCall(program, call)) return {};
  const auto &name = call.name.front();
  if (damengDateShift(name) && call.operands.size() == 2) {
    const auto &source = q.expressions.at(call.operands.front());
    const auto family = program.types.get(source.sqlType).family;
    // Timestamp ADD_MONTHS can preserve the clock or return a DATE,
    // depending on the server's compatibility and date format settings.
    if (program.types.get(call.sqlType).family != TypeFamily::Date ||
        (family != TypeFamily::Date && (family != TypeFamily::Timestamp || name == "ADD_MONTHS"))) return {};
    auto result = portableDamengTemporalLiteral(program, source);
    const auto amount = portableIntegerLiteral(q, call.operands.back());
    if (!result || !amount) return {};
    auto &f = result->fields;
    const bool last = f[2] == monthLength(f[0], f[1]);
    const auto unit = name == "ADD_DAYS" ? "DAY" : name == "ADD_WEEKS" ? "WEEK" : "MONTH";
    if (!shiftGregorianDate(f, unit, *amount)) return {};
    if (name == "ADD_MONTHS" && last) f[2] = monthLength(f[0], f[1]);
    if (f[0] < 1582 || (f[0] == 1582 && (f[1] < 10 || (f[1] == 10 && f[2] < 15)))) return {};
    f[3] = f[4] = f[5] = f[6] = result->precision = 0;
    return result;
  }
  if ((name != "DATEADD" && name != "TIMESTAMPADD") || call.operands.size() != 3) return {};
  const auto &part = q.expressions.at(call.operands[0]);
  const auto &source = q.expressions.at(call.operands[2]);
  const auto amount = portableIntegerLiteral(q, call.operands[1]);
  if (part.kind != ExprKind::DatePart || !amount) return {};
  auto value = portableDamengTemporalLiteral(program, source);
  if (!value) return {};
  auto &f = value->fields;
  const auto unit = damengDatePart(part.value);
  const bool time = program.types.get(source.sqlType).family == TypeFamily::Time;
  const auto &domain = program.types.get(call.sqlType);
  if (domain.family != (time ? TypeFamily::Time : TypeFamily::Timestamp) ||
      domain.precision != 6 || domain.timeZone != TimeZoneKind::Without) return {};
  // DM8 returns six fractional digits, including for a DATE source.
  value->precision = 6;
  if (unit == "DAY" || unit == "WEEK" || unit == "MONTH" || unit == "QUARTER" || unit == "YEAR") {
    if (time) return {};
    // Do not assume how DATEADD handles an absent day or a month end
    // based on ADD_MONTHS or another vendor's DATEADD implementation.
    const int sourceDay = f[2];
    if (unit != "DAY" && unit != "WEEK" && sourceDay == monthLength(f[0], f[1])) return {};
    if (!shiftGregorianDate(f, unit, *amount)) return {};
    if (unit != "DAY" && unit != "WEEK" && f[2] != sourceDay) return {};
  } else {
    static constexpr std::int64_t second = 1000000, day = 86400 * second;
    const std::int64_t scale = unit == "HOUR" ? 3600 * second : unit == "MINUTE" ? 60 * second :
        unit == "SECOND" ? second : unit == "MILLISECOND" ? 1000 : unit == "MICROSECOND" ? 1 : 0;
    if (!scale) return {};
    // Signed 32-bit offsets fit even for hours in microseconds.
    auto micros = ((f[3]*60 + f[4])*60 + f[5]) * second + f[6]/1000 + *amount * scale;
    auto days = micros / day;
    micros %= day;
    if (micros < 0) { micros += day; --days; }
    if (days && (time || !shiftGregorianDate(f, "DAY", days))) return {};
    f[3] = static_cast<int>(micros / second / 3600);
    f[4] = static_cast<int>(micros / second / 60 % 60);
    f[5] = static_cast<int>(micros / second % 60);
    f[6] = static_cast<int>(micros % second) * 1000;
  }
  if (!time && (f[0] < 1582 || (f[0] == 1582 && (f[1] < 10 || (f[1] == 10 && f[2] < 15))))) return {};
  return value;
}

std::optional<DamengDayDifference> damengDayDifference(const ModelProgram &program, const ModelStatement &q,
                                                       const ModelExpression &call) {
  if (!nativeDateCall(program, call) || call.name.front() != "DATEDIFF") return {};
  const auto &args = call.operands;
  if (args.size() == 3) {
    const auto &part = q.expressions.at(args[0]);
    if (part.kind != ExprKind::DatePart || damengDatePart(part.value) != "DAY") return {};
  } else if (args.size() != 2) return {};
  const DamengDayDifference order{args.size() == 2 ? args[0] : args[2], args[1]};
  for (const auto id : {order.minuend, order.subtrahend}) {
    const auto &e = q.expressions.at(id);
    if (program.types.get(e.sqlType).family != TypeFamily::Date || !portableDamengTemporalLiteral(program, e)) return {};
  }
  return order;
}

std::optional<std::int64_t> damengDistance(const ModelProgram &program, const ModelStatement &q,
                                          const ModelExpression &call) {
  if (!nativeDateCall(program, call)) return {};
  const auto &name = call.name.front();
  const bool elapsed = name == "TIMESTAMPDIFF";
  if (!elapsed && name != "DATEDIFF" && name != "BIGDATEDIFF") return {};
  const auto &args = call.operands;
  const bool implicitDays = name == "DATEDIFF" && args.size() == 2;
  if (!implicitDays && args.size() != 3) return {};
  const auto &part = q.expressions.at(args.front());
  if (!implicitDays && part.kind != ExprKind::DatePart) return {};
  const auto unit = implicitDays ? std::string_view("DAY") : damengDatePart(part.value);
  // Two-argument DATEDIFF reverses the direction of its explicit-unit form.
  const auto &a = q.expressions.at(args[1]);
  const auto &b = q.expressions.at(args[implicitDays ? 0 : 2]);
  const auto family = program.types.get(a.sqlType).family;
  if ((family != TypeFamily::Date && family != TypeFamily::Timestamp) ||
      family != program.types.get(b.sqlType).family || (implicitDays && family != TypeFamily::Date)) return {};
  const auto start = portableDamengTemporalLiteral(program, a);
  const auto end = portableDamengTemporalLiteral(program, b);
  if (!start || !end) return {};
  const auto &x = start->fields;
  const auto &y = end->fields;
  if (unit == "YEAR" || unit == "MONTH" || unit == "QUARTER") {
    if (!elapsed) return *calendarField(y, unit, true) - *calendarField(x, unit, true);
    const int months = (y[0]-x[0])*12 + y[1]-x[1];
    const int width = unit == "YEAR" ? 12 : unit == "QUARTER" ? 3 : 1;
    if (months > -width && months < width) return 0;
    // No month-end or partial-month policy is needed for equal positions.
    for (std::size_t i = 2; i < x.size(); ++i)
      if (x[i] != y[i]) return {};
    return months / width;
  }
  static constexpr std::int64_t second = 1000000, day = 86400 * second;
  const auto micros = [](const std::array<int,7> &f) {
    return *calendarField(f, "DAY", true) * day +
           ((f[3]*60+f[4])*60+f[5]) * second + f[6]/1000;
  };
  const auto left = micros(x), right = micros(y);
  if (unit == "WEEK") {
    // The Gregorian epoch starts on Monday. Each Sunday increments the
    // boundary counter, whereas TIMESTAMPDIFF counts elapsed seven-day spans.
    return elapsed ? (right - left)/(7*day) : right/(7*day) - left/(7*day);
  }
  const std::int64_t scale = unit == "DAY" ? day : unit == "HOUR" ? 3600*second :
      unit == "MINUTE" ? 60*second : unit == "SECOND" ? second :
      unit == "MILLISECOND" ? 1000 : unit == "MICROSECOND" ? 1 : 0;
  if (!scale) return {};
  if (!elapsed) return right/scale - left/scale;
  // Do not guess the rounding policy for incomplete clock units.
  if ((right - left) % scale) return {};
  return (right - left)/scale;
}

std::optional<std::int64_t> damengCalendarInteger(const ModelProgram &program, const ModelStatement &q,
                                                 const ModelExpression &call) {
  if (!nativeDateCall(program, call)) return {};
  const auto &name = call.name.front();
  if (name == "DATEDIFF" || name == "BIGDATEDIFF" || name == "TIMESTAMPDIFF") {
    const auto distance = damengDistance(program, q, call);
    if (distance && name != "BIGDATEDIFF" && (*distance < -2147483648LL || *distance > 2147483647LL)) return {};
    return distance;
  }
  const auto &args = call.operands;
  if ((name != "DATEPART" && name != "DATE_PART") || args.size() != 2) return {};
  const bool dateFirst = name == "DATE_PART" && q.expressions.at(args.back()).kind == ExprKind::DatePart;
  const auto &part = q.expressions.at(args[dateFirst ? 1 : 0]);
  if (part.kind != ExprKind::DatePart) return {};
  const auto unit = damengDatePart(part.value);
  const auto &input = q.expressions.at(args[dateFirst ? 0 : 1]);
  const auto family = program.types.get(input.sqlType).family;
  const auto date = portableDamengTemporalLiteral(program, input);
  if (!date) return {};
  if (family == TypeFamily::Time || family == TypeFamily::Timestamp) {
    if (unit == "HOUR") return date->fields[3];
    if (unit == "MINUTE") return date->fields[4];
    if (unit == "SECOND") return date->fields[5];
    if (family == TypeFamily::Time) return {};
  }
  return calendarField(date->fields, unit, false);
}
} // namespace quesail::sql::compiler
