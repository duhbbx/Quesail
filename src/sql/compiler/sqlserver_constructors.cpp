#include "quesail/sql/compiler/sqlserver_constructors.hpp"
#include "quesail/sql/compiler/literal_facts.hpp"
#include "calendar_fields.hpp"
#include "quesail/sql/compiler/sqlserver_temporal.hpp"
#include "parser.hpp"

namespace quesail::sql::compiler {
namespace {
using Value = SqlServerCalendarValue;
constexpr int powers[]{1,10,100,1000,10000,100000,1000000,10000000};

const SqlServerConstructor *native(const ModelExpression &call) {
  if (call.kind != ExprKind::Call || call.routineResolved || call.name.size() != 1 ||
      (!call.nameQuoted.empty() && call.nameQuoted.front()) || call.distinct ||
      call.extraOrEmpty().aggregateInputOrder || call.extraOrEmpty().window || call.extraOrEmpty().withinGroup) return nullptr;
  const auto *fn = sqlServerConstructor(asciiUpper(call.name.front()));
  return fn && call.operands.size() >= fn->minArgs && call.operands.size() <= fn->maxArgs ? fn : nullptr;
}

struct Inspection {
  std::optional<Value> exact;
  std::size_t index = 0;
  const char *error = nullptr;
};

Inspection invalid(std::size_t index, const char *reason) {
  return {{}, index, reason};
}

// Report only violations supported by known inputs. Missing metadata,
// conversions from text, and computations remain server decisions.
Inspection inspect(const ModelStatement &q, const ModelExpression &call, const SqlServerConstructor &fn) {
  const auto count = call.operands.size();
  const auto arg = [&](std::size_t i) -> const ModelExpression & { return q.expressions.at(call.operands[i]); };
  const bool end = fn.name == "EOMONTH";
  const bool offset = fn.result == "DATETIMEOFFSET";
  const bool small = fn.result == "SMALLDATETIME";
  const bool legacy = fn.result == "DATETIME";
  const bool time = fn.result == "TIME";
  Value value;
  value.result = fn.result;
  auto &f = value.fields;
  if (fn.precisionArgument) {
    const auto scale = exactSignedIntegerLiteral(q, call.operands.back());
    if (!scale || *scale < 0 || *scale > 7)
      return invalid(count - 1, "precision must be an integer literal between 0 and 7");
    value.precision = static_cast<int>(*scale);
  } else if (legacy) value.precision = 3;

  std::array<std::optional<std::int64_t>,10> parts{};
  bool known = true;
  for (std::size_t i = end ? 1 : 0; i < count; ++i) {
    if (arg(i).kind == ExprKind::Null) {
      value.isNull = true;
      continue;
    }
    parts[i] = exactSignedIntegerLiteral(q, call.operands[i]);
    if (!parts[i]) known = false;
  }
  if (end) {
    const auto &source = arg(0);
    if (source.kind == ExprKind::Null) value.isNull = true;
    else if (source.kind == ExprKind::String) {
      // Only the unseparated eight-digit form is independent of DATEFORMAT.
      const auto &s = source.value;
      if (s.size() != 8 || s.find_first_not_of("0123456789") != std::string::npos) return {};
      const auto fields = gregorianDateFields(s.substr(0,4) + "-" + s.substr(4,2) + "-" + s.substr(6));
      if (!fields) {
        if (s.front() != '0' && !value.isNull) return invalid(0, "invalid calendar date");
        return {};
      }
      f = *fields;
    } else {
      // Limit recursive analysis to one leaf constructor. Never execute an
      // arbitrary expression or descend an unbounded EOMONTH chain.
      const auto *child = native(source);
      if (!child || child->name != "DATEFROMPARTS") return {};
      const auto inner = inspect(q, source, *child);
      if (!inner.exact) return {};
      value.isNull |= inner.exact->isNull;
      f = inner.exact->fields;
    }
    if (!known) return {};
    const auto delta = parts[1].value_or(0);
    if (delta < -2147483648LL || delta > 2147483647LL) return invalid(1, "month offset exceeds int");
    if (value.isNull) return {value};
    const auto month = (f[0] - 1) * 12 + f[1] - 1 + delta;
    if (month < 0 || month >= 9999 * 12) return invalid(1, "month offset exceeds the date range");
    f[0] = static_cast<int>(month / 12) + 1;
    f[1] = static_cast<int>(month % 12) + 1;
    f[2] = monthLength(f[0], f[1]);
    return {value};
  }

  // SQL NULL is a value, not missing information. Do not fold through
  // unresolved extra operands that might still fail or have side effects.
  if (value.isNull) {
    for (const auto &part : parts)
      if (part && (*part < -2147483648LL || *part > 2147483647LL)) return {};
    if (offset && arg(7).kind == ExprKind::Null && arg(8).kind != ExprKind::Null)
      return invalid(7, "minute offset requires an hour offset");
    if (!known || offset) return {};
    return {value};
  }
  const auto outside = [&](std::size_t index, int low, int high) {
    return parts[index] && (*parts[index] < low || *parts[index] > high);
  };
  if (!time) {
    if (outside(0, small ? 1900 : legacy ? 1753 : 1, small ? 2079 : 9999))
      return invalid(0, "year outside the result type range");
    if (outside(1, 1, 12)) return invalid(1, "month must be between 1 and 12");
    if (outside(2, 1, 31)) return invalid(2, "day must be between 1 and 31");
    if (parts[1] && parts[2] && *parts[2] > monthLength(static_cast<int>(parts[0].value_or(2000)),
                                                        static_cast<int>(*parts[1])))
      return invalid(2, "day does not exist in the specified month");
    if (small && parts[0] == 2079 && parts[1] && (*parts[1] > 6 || (*parts[1] == 6 && outside(2, 1, 6))))
      return invalid(*parts[1] > 6 ? 1 : 2, "smalldatetime ends on 2079-06-06");
    if (known)
      for (int i = 0; i < 3; ++i) f[i] = static_cast<int>(*parts[i]);
  }
  if (fn.result != "DATE") {
    const int start = time ? 0 : 3;
    if (outside(start, 0, 23)) return invalid(start, "hour must be between 0 and 23");
    if (outside(start+1, 0, 59)) return invalid(start+1, "minute must be between 0 and 59");
    if (!small && outside(start+2, 0, 59)) return invalid(start+2, "second must be between 0 and 59");
    if (!small && outside(start+3, 0, powers[value.precision]-1))
      return invalid(start+3, "fraction exceeds the declared precision");
    if (known) {
      f[3] = static_cast<int>(*parts[start]);
      f[4] = static_cast<int>(*parts[start+1]);
      if (!small) {
        f[5] = static_cast<int>(*parts[start+2]);
        // DATETIME has 1/300 second granularity. Only multiples of ten
        // milliseconds lie exactly on both decimal and DATETIME grids.
        if (legacy && *parts[start+3] % 10) {
          if (*parts[start+3] == 999 && f[0] == 9999 && f[1] == 12 && f[2] == 31 &&
              f[3] == 23 && f[4] == 59 && f[5] == 59)
            return invalid(start+3, "datetime rounding exceeds the maximum date");
          return {};
        }
        f[6] = static_cast<int>(*parts[start+3]) * powers[7-value.precision];
      }
    }
  }
  if (offset) {
    if (outside(7, -14, 14)) return invalid(7, "time zone hour offset must be between -14 and 14");
    if (outside(8, -59, 59)) return invalid(8, "time zone minute offset must be between -59 and 59");
    if (parts[7] && parts[8]) {
      if (*parts[7] * *parts[8] < 0) return invalid(8, "time zone offsets must have the same sign");
      const auto minutes = *parts[7] * 60 + *parts[8];
      if (minutes < -840 || minutes > 840) return invalid(8, "time zone offset exceeds 14 hours");
      const auto utc = f[3] * 60 + f[4] - minutes;
      if (known && ((f[0] == 1 && f[1] == 1 && f[2] == 1 && utc < 0) ||
                    (f[0] == 9999 && f[1] == 12 && f[2] == 31 && utc >= 1440)))
        return invalid(7, "UTC timestamp outside the datetimeoffset range");
    }
    return {}; // No offset-preserving transfer to PostgreSQL timestamptz.
  }
  if (!known) return {};
  return {value};
}
} // namespace

SqlType sqlServerConstructorType(Compilation &c, const ModelStatement &q, const ModelExpression &e,
                                 const SqlServerConstructor &fn, const std::vector<SqlType> &args) {
  if (!c.options.sqlServerAtLeast(11)) {
    c.report(DiagnosticCode::UnsupportedVersion, e.origin, std::string(fn.name) + " requires SQL Server 2012 or later");
    return {};
  }
  if (!native(e)) return {};
  SqlType type;
  type.family = fn.result == "DATE" ? TypeFamily::Date :
                fn.result == "TIME" ? TypeFamily::Time : TypeFamily::Timestamp;
  if (type.family != TypeFamily::Date)
    type.timeZone = fn.result == "DATETIMEOFFSET" ? TimeZoneKind::With : TimeZoneKind::Without;
  if (fn.result == "DATETIME") type.flavor = "datetime";
  if (fn.result == "SMALLDATETIME") type.flavor = "smalldatetime";
  for (std::size_t i = 0; i < e.operands.size(); ++i) {
    const auto &arg = q.expressions.at(e.operands[i]);
    const auto domain = args.at(i).family;
    const bool dateInput = i == 0 && fn.name == "EOMONTH";
    if (arg.kind == ExprKind::Row || args[i].arrayDimensions || args[i].structured ||
        (!dateInput && (domain == TypeFamily::Time || domain == TypeFamily::Date ||
                        domain == TypeFamily::Timestamp || domain == TypeFamily::Interval))) {
      c.report(DiagnosticCode::InvalidQueryShape, arg.origin, std::string(fn.name) +
               (dateInput ? " expects a scalar date" : " expects integer components"));
      return {};
    }
    if (domain == TypeFamily::Null || args[i].nullability == Nullability::Nullable)
      type.nullability = Nullability::Nullable;
  }
  const auto checked = inspect(q, e, fn);
  if (checked.error) {
    c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[checked.index]).origin,
             std::string(fn.name) + ": " + checked.error);
    return {};
  }
  if (fn.precisionArgument)
    type.precision = static_cast<int>(*exactSignedIntegerLiteral(q, e.operands.back()));
  if (checked.exact) type.nullability = checked.exact->isNull ? Nullability::Nullable : Nullability::NotNull;
  return type;
}

std::optional<Value> sqlServerConstructedValue(const ModelProgram &program, const ModelStatement &q,
                                                const ModelExpression &e, bool bigint) {
  if (program.sourceProfile(q) != DialectProfile{Dialect::SQLServer}) return {};
  if (const auto *fn = native(e)) return inspect(q, e, *fn).exact;
  if (e.kind == ExprKind::Call && e.name.size() == 1 && asciiUpper(e.name.front()) == "DATEADD")
    return sqlServerDateAdd(program, q, e, bigint).exact;
  if (e.kind != ExprKind::Call || e.routineResolved || e.operands.size() != 2 ||
      e.name.size() != 1 || asciiUpper(e.name.front()) != "DATETRUNC" ||
      (!e.nameQuoted.empty() && e.nameQuoted.front()) || e.distinct ||
      e.extraOrEmpty().aggregateInputOrder || e.extraOrEmpty().window || e.extraOrEmpty().withinGroup) return {};
  const auto &part = q.expressions.at(e.operands[0]);
  if (part.kind != ExprKind::DatePart) return {};
  const auto unit = sqlServerDatePart(part.value, "DATETRUNC");
  if (unit.empty() || unit == "WEEK") return {}; // @@DATEFIRST is session state.
  const auto &source = q.expressions.at(e.operands[1]);
  const auto *child = native(source);
  if (!child) return {}; // One truncation over a certified constructor.
  auto value = inspect(q, source, *child).exact;
  if (!value) return {};
  const bool dateUnit = unit == "YEAR" || unit == "QUARTER" || unit == "MONTH" ||
                        unit == "DAYOFYEAR" || unit == "DAY" || unit == "ISO_WEEK";
  if ((dateUnit && value->result == "TIME") || (!dateUnit && value->result == "DATE") ||
      (unit == "MICROSECOND" && value->precision < 6) ||
      (unit == "MILLISECOND" && value->precision < 3)) return {};
  if (value->isNull) return value;
  auto &f = value->fields;
  if (unit == "ISO_WEEK") {
    // 0001-01-01 was a Monday. At most six days can fall in the prior month.
    f[2] -= static_cast<int>((*calendarField(f, "DAY", true) - 1) % 7);
    if (f[2] < 1) {
      if (--f[1] == 0) { --f[0]; f[1] = 12; }
      f[2] += monthLength(f[0], f[1]);
    }
  }
  if (unit == "YEAR") f[1] = 1;
  if (unit == "QUARTER") f[1] = 1 + 3 * ((f[1] - 1) / 3);
  if (unit == "YEAR" || unit == "QUARTER" || unit == "MONTH") f[2] = 1;
  if (dateUnit) f[3] = 0;
  if (dateUnit || unit == "HOUR") f[4] = 0;
  if (dateUnit || unit == "HOUR" || unit == "MINUTE") f[5] = 0;
  if (unit == "MICROSECOND") f[6] -= f[6] % 10;
  else if (unit == "MILLISECOND") f[6] -= f[6] % 10000;
  else f[6] = 0;
  return value;
}

bool SqlServerCalendarValue::mapsToPostgres() const {
  return precision <= 6 && result != "DATETIMEOFFSET";
}

std::string SqlServerCalendarValue::isoText() const {
  const auto pad = [](int n, int width) {
    const auto s = std::to_string(n);
    return std::string(width - s.size(), '0') + s;
  };
  const auto &f = fields;
  std::string text;
  if (result != "TIME") text = pad(f[0],4) + "-" + pad(f[1],2) + "-" + pad(f[2],2);
  if (result == "DATE") return text;
  if (!text.empty()) text += ' ';
  text += pad(f[3],2) + ":" + pad(f[4],2) + ":" + pad(f[5],2);
  if (precision) text += "." + pad(f[6],7).substr(0,precision);
  return text;
}
} // namespace quesail::sql::compiler
