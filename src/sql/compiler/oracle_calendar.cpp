#include "quesail/sql/compiler/oracle_calendar.hpp"
#include "calendar_fields.hpp"
#include "quesail/sql/compiler/literal_facts.hpp"
#include "parser.hpp"

namespace quesail::sql::compiler {
namespace {
using Unit = OracleDateUnit;
using Fields = std::array<int,7>;

bool roundingCall(const ModelExpression &call) {
  if (call.kind != ExprKind::Call || call.name.size() != 1 || call.routineResolved ||
      call.oracleOrEmpty().macroExpansion || call.oracleOrEmpty().collectionSubscript || call.distinct ||
      call.extraOrEmpty().aggregateInputOrder || call.extraOrEmpty().window || call.extraOrEmpty().withinGroup ||
      (!call.nameQuoted.empty() && call.nameQuoted.front()) ||
      call.operands.empty() || call.operands.size() > 2) return false;
  return oracleRounding(asciiUpper(call.name.front()));
}

std::optional<Unit> dateUnit(std::string_view text) {
  if (text.empty() || text.size() > 5) return {};
  const auto key = asciiUpper(text);
  for (const auto &model : oracleDateModels)
    if (key == model.text) return model.unit;
  return {};
}

// A normalized Gregorian date with whole seconds. Do not guess the
// interpretation of historical dates, zoned values or fractional precision.
std::optional<Fields> instant(const ModelExpression &e) {
  if (e.kind != ExprKind::TypedLiteral || !e.castType || e.castType->name.size() != 1 ||
      (!e.castType->nameQuoted.empty() && e.castType->nameQuoted.front()) ||
      !e.castType->arguments.empty() || !e.castType->modifiers.empty() || e.castType->arrayDimensions) return {};
  const auto name = asciiUpper(e.castType->name.front());
  const std::string_view s = e.value;
  if (name == "DATE" ? s.size() != 10 : (name != "TIMESTAMP" || s.size() != 19)) return {};
  auto values = gregorianDateFields(s.substr(0, 10));
  if (!values || values->front() < 1583) return {};
  if (s.size() == 19) {
    if (s[10] != ' ' || s[13] != ':' || s[16] != ':') return {};
    for (int i = 0; i < 3; ++i) {
      const auto a = s[11 + 3*i], b = s[12 + 3*i];
      if (a < '0' || a > '9' || b < '0' || b > '9') return {};
      const int value = (a - '0') * 10 + b - '0';
      if (value > (i ? 59 : 23)) return {};
      (*values)[3+i] = value;
    }
  }
  return values;
}

void shiftDays(Fields &f, int days) {
  f[2] += days;
  // Callers shift by at most six days.
  if (f[2] <= 0) {
    if (--f[1] == 0) { --f[0]; f[1] = 12; }
    f[2] += monthLength(f[0], f[1]);
  } else if (f[2] > monthLength(f[0], f[1])) {
    f[2] -= monthLength(f[0], f[1]);
    if (++f[1] == 13) { ++f[0]; f[1] = 1; }
  }
}

std::string spelling(const Fields &f) {
  const auto pad = [](int n) { return (n < 10 ? "0" : "") + std::to_string(n); };
  return std::to_string(f[0]) + "-" + pad(f[1]) + "-" + pad(f[2]) + " " +
         pad(f[3]) + ":" + pad(f[4]) + ":" + pad(f[5]);
}

bool adjust(Fields &f, Unit unit, bool round) {
  if (unit == Unit::Minute || unit == Unit::Hour) {
    if (unit == Unit::Minute) {
      if (round && f[5] >= 30) ++f[4];
    } else {
      if (round && f[4] >= 30) ++f[3];
      f[4] = 0;
    }
    f[5] = 0;
    if (f[4] == 60) { f[4] = 0; ++f[3]; }
    if (f[3] == 24) { f[3] = 0; shiftDays(f, 1); }
    return true;
  }
  const bool afternoon = f[3] >= 12;
  f[3] = f[4] = f[5] = 0;
  const auto mondayOffset = [](const Fields &d) {
    return static_cast<int>((*calendarField(d, "DAY", true) - 1) % 7);
  };
  switch (unit) {
  case Unit::Day:
    if (round && afternoon) shiftDays(f, 1);
    break;
  case Unit::Month:
  case Unit::Quarter: {
    const int step = unit == Unit::Quarter ? 3 : 1;
    const int within = (f[1] - 1) % step;
    const bool up = within > step / 2 || (within == step / 2 && f[2] >= 16);
    f[1] -= within;
    if (round && up) f[1] += step;
    if (f[1] > 12) { ++f[0]; f[1] = 1; }
    f[2] = 1;
    break;
  }
  case Unit::Year:
    if (round && f[1] >= 7) ++f[0];
    f[1] = f[2] = 1;
    break;
  case Unit::IsoYear:
    if (round) return false;
    // ISO years are named for the Thursday of each week. Week 1
    // contains January 4, even when its Monday is in December.
    shiftDays(f, 3 - mondayOffset(f));
    f[1] = 1;
    f[2] = 4;
    shiftDays(f, -mondayOffset(f));
    break;
  case Unit::IsoWeek:
    if (round) return false;
    shiftDays(f, -mondayOffset(f));
    break;
  case Unit::YearWeek:
    if (round) return false;
    shiftDays(f, -static_cast<int>((*calendarField(f, "DAYOFYEAR", false) - 1) % 7));
    break;
  case Unit::MonthWeek:
    if (round) return false;
    f[2] -= (f[2] - 1) % 7;
    break;
  default: return false; // Includes NLS_TERRITORY and century conventions.
  }
  return true;
}
} // namespace

std::optional<std::string> oracleCalendarDate(const ModelProgram &program, const ModelStatement &q,
                                               const ModelExpression &call) {
  if (program.sourceProfile(q) != DialectProfile{Dialect::Oracle}) return {};
  if (call.kind == ExprKind::TypedLiteral) {
    if (auto fields = instant(call)) return spelling(*fields);
    return {};
  }
  if (!roundingCall(call)) return {};
  const auto name = asciiUpper(call.name.front());
  auto fields = instant(q.expressions.at(call.operands.front()));
  if (!fields) return {};
  auto unit = Unit::Day;
  if (call.operands.size() == 2) {
    const auto &format = q.expressions.at(call.operands.back());
    if (format.kind != ExprKind::String) return {};
    const auto parsed = dateUnit(format.value);
    if (!parsed) return {};
    unit = *parsed;
  }
  const auto original = *fields;
  if (!adjust(*fields, unit, name == "ROUND")) return {};
  if (name == "CEIL" && original != *fields) {
    // Only advance a boundary if the input was not already on it.
    switch (unit) {
    case Unit::Year: ++(*fields)[0]; break;
    case Unit::Quarter:
    case Unit::Month:
      (*fields)[1] += unit == Unit::Quarter ? 3 : 1;
      if ((*fields)[1] > 12) { ++(*fields)[0]; (*fields)[1] = 1; }
      break;
    case Unit::Minute:
      if (++(*fields)[4] < 60) break;
      (*fields)[4] = 0;
      [[fallthrough]];
    case Unit::Hour:
      if (++(*fields)[3] < 24) break;
      (*fields)[3] = 0;
      [[fallthrough]];
    case Unit::Day: shiftDays(*fields, 1); break;
    default: return {};
    }
  }
  if (fields->front() < 1583 || fields->front() > 9999) return {};
  return spelling(*fields);
}

// Keep the computation decimal. A single binary floating operation would
// lose half-way ties and large integer digits. Leave headroom for carry
// within the 38-digit NUMBER domain and skip exponents and float suffixes.
std::optional<std::string> oracleRoundedNumber(const ModelProgram &program, const ModelStatement &q,
                                                const ModelExpression &call) {
  if (program.sourceProfile(q) != DialectProfile{Dialect::Oracle}) return {};
  const bool literal = call.kind == ExprKind::Number || call.kind == ExprKind::Unary;
  if (!literal && !roundingCall(call)) return {};
  const auto *arg = literal ? &call : &q.expressions.at(call.operands[0]);
  bool negative = false;
  if (arg->kind == ExprKind::Unary && (arg->value == "+" || arg->value == "-") && arg->operands.size() == 1) {
    negative = arg->value == "-";
    arg = &q.expressions.at(arg->operands.front());
  }
  if (arg->kind != ExprKind::Number || arg->value.empty() || arg->value.size() > 37) return {};
  auto digits = arg->value;
  const auto point = digits.find('.');
  const int integerDigits = static_cast<int>(point == std::string::npos ? digits.size() : point);
  if (point != std::string::npos) digits.erase(point, 1);
  if (digits.empty() || digits.find_first_not_of("0123456789") != std::string::npos) return {};
  int scale = literal ? static_cast<int>(digits.size()) - integerDigits : 0;
  if (!literal && call.operands.size() == 2) {
    if (oracleDirectedRounding(asciiUpper(call.name.front()))) return {};
    auto n = portableIntegerLiteral(q, call.operands[1]);
    if (!n || *n < -37 || *n > 37) return {};
    scale = static_cast<int>(*n);
  }
  const int keep = integerDigits + scale;
  if (keep < 0) return "0";
  if (keep < static_cast<int>(digits.size())) {
    const auto name = asciiUpper(call.name.front());
    const bool up = (name == "ROUND" && digits[keep] >= '5') ||
        (((name == "CEIL" && !negative) || (name == "FLOOR" && negative)) &&
         digits.find_first_not_of('0', keep) != std::string::npos);
    digits.resize(keep);
    if (up) {
      int i = keep;
      while (i && digits[i-1] == '9') digits[--i] = '0';
      if (i) ++digits[i-1];
      else digits.insert(0, 1, '1');
    }
    if (scale < 0) digits.append(-scale, '0');
  } else scale = static_cast<int>(digits.size()) - integerDigits;
  if (scale > 0) {
    if (static_cast<int>(digits.size()) <= scale) digits.insert(0, 1, '0');
    digits.insert(digits.size() - scale, 1, '.');
    while (digits.back() == '0') digits.pop_back();
    if (digits.back() == '.') digits.pop_back();
  }
  const auto first = digits.find_first_not_of('0');
  if (first == std::string::npos) return "0";
  digits.erase(0, first);
  if (digits.front() == '.') digits.insert(0, 1, '0');
  if (negative) digits.insert(0, 1, '-');
  return digits;
}

std::optional<int> compareOracleRounding(const ModelProgram &program, const ModelStatement &q,
                                          const ModelExpression &left, const ModelExpression &right) {
  const auto a = oracleRoundedNumber(program, q, left);
  const auto b = oracleRoundedNumber(program, q, right);
  if (!a || !b) return {};
  // Unsigned canonical digits have no redundant leading/trailing zeros.
  // For equal whole-part widths their lexical order is numeric order.
  const bool negative = a->front() == '-';
  if (negative != (b->front() == '-')) return negative ? -1 : 1;
  const auto width = [](std::string_view value) {
    return static_cast<int>(value.substr(0, value.find('.')).size());
  };
  const auto difference = width(*a) - width(*b);
  if (difference) return negative ? -difference : difference;
  return negative ? b->compare(*a) : a->compare(*b);
}

SqlType oracleCalendarType(Compilation &c, const ModelStatement &q, const ModelExpression &e,
                           const std::vector<SqlType> &args, std::string_view name) {
  using F = TypeFamily;
  const auto arg = [&](std::size_t i) -> const ModelExpression & { return q.expressions.at(e.operands[i]); };
  const auto invalid = [&](std::size_t i, const char *why) {
    c.report(DiagnosticCode::InvalidQueryShape, arg(i).origin, std::string(name) + why);
  };
  const auto temporal = [](const SqlType &type) {
    return type.family == F::Timestamp || type.family == F::Date;
  };
  const auto numeric = [](const SqlType &type) {
    const auto kind = valueCategory(type);
    return kind == ValueType::Decimal || kind == ValueType::Integer;
  };
  bool nullInput = false;
  for (std::size_t i = 0; i < args.size(); ++i) {
    const auto &input = arg(i);
    if (args[i].arrayDimensions || args[i].structured || input.kind == ExprKind::Row ||
        args[i].family == F::Interval || args[i].family == F::Bytes || args[i].family == F::Boolean) {
      invalid(i, " requires a date, number or implicitly convertible scalar");
      return {};
    }
    nullInput |= args[i].family == F::Null || input.kind == ExprKind::Null ||
        (input.kind == ExprKind::String && input.value.empty()) ||
        (input.kind == ExprKind::Cast && input.operands.size() == 1 &&
         q.expressions.at(input.operands.front()).kind == ExprKind::Null);
  }
  SqlType result;
  if (oracleDirectedRounding(name)) {
    if (numeric(args[0]) && args.size() > 1) {
      c.report(DiagnosticCode::RoutineArgumentCount, e.origin, std::string(name) + " accepts only one numeric argument");
      return {};
    }
    if ((temporal(args[0]) || args.size() == 2) && !c.options.oracleAtLeast(23)) {
      c.report(DiagnosticCode::UnsupportedVersion, e.origin, std::string(name) + " on datetime requires Oracle 23 or later");
      return {};
    }
  }
  if (oracleMonthFunction(name)) {
    if (numeric(args[0])) invalid(0, " requires a date as its first argument");
    if (name == "ADD_MONTHS" && temporal(args[1])) invalid(1, " requires an integer month offset");
    if (name == "MONTHS_BETWEEN" && numeric(args[1])) invalid(1, " requires a date as its second argument");
    if (name == "MONTHS_BETWEEN") result.family = F::Decimal;
  } else if (numeric(args[0])) {
    if (args.size() == 2 && (temporal(args[1]) ||
        (arg(1).kind == ExprKind::String && dateUnit(arg(1).value))))
      invalid(1, " requires a numeric scale for numeric inputs");
    if (args.size() == 1 && args[0].family == F::Floating) result = args[0];
    else result.family = F::Decimal; // NUMBER, without the input precision/scale constraint.
  } else if (temporal(args[0])) {
    if (args.size() == 2 && !nullInput) {
      const auto &format = arg(1);
      if (format.kind == ExprKind::String && !dateUnit(format.value))
        invalid(1, " has an invalid Oracle date format model");
      else if (format.kind == ExprKind::Number)
        invalid(1, " expects a date format model, not a numeric scale");
    }
  } else {
    // Unknown columns, implicit text conversions and untyped NULL do not
    // establish which signature the server will select.
    if (nullInput) result.nullability = Nullability::Nullable;
    return result;
  }
  if (result.family == F::Unknown) {
    result.family = F::Timestamp;
    result.flavor = "oracle-date";
  }
  if (nullInput) result.nullability = Nullability::Nullable;
  else if (oracleCalendarDate(c.model, q, e)) result.nullability = Nullability::NotNull;
  return result;
}
} // namespace quesail::sql::compiler
