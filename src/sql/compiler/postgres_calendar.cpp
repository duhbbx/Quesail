#include "quesail/sql/compiler/postgres_calendar.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "calendar_fields.hpp"
#include "parser.hpp"

namespace quesail::sql::compiler {
bool postgresCalendarCall(const ModelStatement &q, const ModelExpression &e) {
  if (e.kind != ExprKind::Call || e.name.empty() || !postgresCalendarFunction(asciiUpper(e.name.back())) ||
      (e.routineResolved && e.extraOrEmpty().routineSchema != "pg_catalog") ||
      (e.name.size() == 1 && !postgresCatalogOperatorsFirst(q.context))) return false;
  const auto op = builtinOperator(Dialect::PostgreSQL, e.name, e.nameQuoted, e.argumentCount());
  return op && postgresCalendarFunction(op->name);
}

namespace {
// Only single signed integer units are decisive. Mixed fields can cancel,
// and the server accepts additional syntaxes, e.g. ISO 8601 durations.
bool invalidStride(const ModelExpression &arg) {
  if (arg.kind != ExprKind::Interval && arg.kind != ExprKind::String) return false;
  std::string_view s = arg.value;
  if (s.empty()) return false;
  const bool negative = s.front() == '-';
  if (negative || s.front() == '+') s.remove_prefix(1);
  const auto n = s.find_first_not_of("0123456789");
  const auto number = s.substr(0, n);
  if (number.empty()) return false;
  s.remove_prefix(number.size());
  while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
  auto unit = asciiUpper(s);
  if (!unit.empty() && unit.back() == 'S') unit.pop_back();
  if (unit.empty() && arg.interval && (arg.interval->leading == IntervalField::Year ||
                                      arg.interval->leading == IntervalField::Month)) return true;
  if (unit == "YEAR" || unit == "MONTH" || unit == "MON") return true;
  if (unit.empty() || unit == "WEEK" || unit == "DAY" || unit == "HOUR" || unit == "MINUTE" ||
      unit == "SECOND" || unit == "MILLISECOND" || unit == "MICROSECOND")
    return negative || number.find_first_not_of('0') == std::string_view::npos;
  return false;
}
} // namespace

SqlType postgresCalendarType(Compilation &c, const ModelStatement &q, const ModelExpression &call,
                             const std::vector<SqlType> &args) {
  const auto name = asciiUpper(call.name.back());
  const bool bin = name == "DATE_BIN", part = name == "DATE_PART";
  const auto count = call.argumentCount();
  if (count < 2 || count > 3 || (bin && count != 3) || (part && count != 2) || args.size() < count)
    return {}; // The shared arity checker owns this diagnostic.
  const auto required = postgresCalendarVersion(name, count);
  if (!c.options.postgresAtLeast(required)) {
    c.report(DiagnosticCode::UnsupportedVersion, call.origin,
             name + " requires PostgreSQL " + std::to_string(required) + " or later");
    return {};
  }
  const auto arg = [&](size_t i) -> const ModelExpression & { return q.expressions.at(call.operands[i]); };
  const auto invalid = [&](size_t i, const char *reason) {
    c.report(DiagnosticCode::InvalidQueryShape, arg(i).origin, name + reason);
  };
  using F = TypeFamily;
  bool nullInput = false, unresolved = false, zoned = false, plain = false;
  for (size_t i = 0; i < count; ++i) {
    const auto family = args[i].family;
    if (arg(i).kind == ExprKind::NamedArgument) {
      c.report(DiagnosticCode::RoutineArgumentName, arg(i).origin, name + " expects positional arguments");
      return {};
    }
    if (args[i].arrayDimensions || arg(i).kind == ExprKind::Row) {
      invalid(i, " expects scalar arguments");
      return {};
    }
    const bool null = family == F::Null || arg(i).kind == ExprKind::Null;
    // A cast supplies the overload but keeps an explicit NULL value.
    nullInput |= null || (arg(i).kind == ExprKind::Cast && arg(i).operands.size() == 1 &&
                           q.expressions.at(arg(i).operands.front()).kind == ExprKind::Null);
    const bool literal = null || arg(i).kind == ExprKind::String;
    if (literal) {
      if (i == 1 && !bin && count == 2)
        invalid(i, " needs a cast to select a temporal overload");
      continue;
    }
    const bool temporal = i == 1 || (bin && i == 2);
    if (family == F::Unknown) {
      unresolved |= temporal;
      continue;
    }
    if (!temporal) {
      if (bin) {
        if (family != F::Interval) invalid(i, " requires an interval stride");
      } else if (family != F::String && family != F::Character && family != F::VarCharacter)
        invalid(i, " expects text for the field or time zone");
      continue;
    }
    if (family == F::Timestamp) {
      zoned |= args[i].timeZone == TimeZoneKind::With;
      plain |= args[i].timeZone == TimeZoneKind::Without;
      unresolved |= args[i].timeZone == TimeZoneKind::Unknown;
    } else if (family != F::Date && (count == 3 || (family != F::Interval && family != F::Time) ||
               (!part && family == F::Time && args[i].timeZone == TimeZoneKind::With)))
      invalid(i, " has no overload for this temporal argument");
  }

  // Strict calls skip evaluation for a NULL input. Keep unknown aliases and
  // dynamic text fields for server resolution, including abbreviated units.
  if (!nullInput && bin && invalidStride(arg(0)))
    invalid(0, " requires a positive stride without months or years");
  if (!nullInput && !bin && arg(0).kind == ExprKind::String) {
    const auto unit = asciiUpper(arg(0).value);
    const auto family = args[1].family;
    const bool zone = unit == "TIMEZONE" || unit == "TIMEZONE_HOUR" || unit == "TIMEZONE_MINUTE";
    const bool calendar = unit == "YEAR" || unit == "MONTH" || unit == "QUARTER" || unit == "DAY" ||
        unit == "WEEK" || unit == "DOY" || unit == "DOW" || unit == "ISODOW" || unit == "ISOYEAR";
    if ((!part && (zone || unit == "EPOCH" || unit == "DOY" || unit == "DOW" || unit == "ISODOW" ||
                   unit == "ISOYEAR" || unit == "JULIAN")) ||
        (part && family == F::Time && calendar) ||
        (zone && (family == F::Date || family == F::Interval || args[1].timeZone == TimeZoneKind::Without)) ||
        (!part && (family == F::Interval || family == F::Time) && unit == "WEEK"))
      invalid(0, " does not support this field for the selected input");
  }
  SqlType result;
  if (part) {
    result.family = F::Floating;
    result.bits = 64;
  } else if (count == 2 && (args[1].family == F::Interval || args[1].family == F::Time)) {
    result.family = F::Interval;
  } else if (!unresolved || (!bin && count == 3)) {
    // DATE and unknown strings prefer timestamptz unless a timestamp
    // argument gives the unzoned signature a better exact match.
    result.family = F::Timestamp;
    result.timeZone = (zoned || !plain || (!bin && count == 3)) ? TimeZoneKind::With : TimeZoneKind::Without;
  }
  return result;
}

std::optional<std::int64_t> postgresCalendarInteger(const ModelProgram &program, const ModelStatement &q,
                                                    const ModelExpression &call) {
  if (program.sourceProfile(q) != DialectProfile{Dialect::PostgreSQL} || call.operands.size() != 2 ||
      call.distinct || call.extraOrEmpty().aggregateInputOrder || call.extraOrEmpty().window || call.extraOrEmpty().withinGroup ||
      !postgresCalendarCall(q, call) || asciiUpper(call.name.back()) != "DATE_PART") return {};
  const auto &field = q.expressions.at(call.operands[0]);
  const auto &date = q.expressions.at(call.operands[1]);
  if (field.kind != ExprKind::String || date.kind != ExprKind::TypedLiteral ||
      !date.castType || date.castType->name.size() != 1 || asciiUpper(date.castType->name[0]) != "DATE" ||
      (!date.castType->nameQuoted.empty() && date.castType->nameQuoted.front()) ||
      !date.castType->arguments.empty() || date.castType->arrayDimensions ||
      !date.castType->modifiers.empty()) return {};
  const auto fields = gregorianDateFields(date.value);
  if (!fields) return {};
  const auto &f = *fields;
  const auto unit = asciiUpper(field.value);
  if (unit == "DOW" || unit == "ISODOW") {
    const auto day = *calendarField(f, "DAY", true) % 7;
    return unit == "ISODOW" && !day ? 7 : day;
  }
  if (unit != "YEAR" && unit != "QUARTER" && unit != "MONTH" && unit != "DAY" && unit != "DOY") return {};
  return calendarField(f, unit == "DOY" ? "DAYOFYEAR" : unit, false);
}
} // namespace quesail::sql::compiler
