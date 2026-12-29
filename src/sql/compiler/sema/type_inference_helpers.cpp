// SPDX-License-Identifier: Apache-2.0
// Copyright (c) 2026 Quesail Contributors
#include "type_inference_internal.hpp"
#include "quesail/sql/compiler/dialect_capability_traits.hpp"

namespace quesail::sql::compiler {
namespace type_inference_detail {

SqlType TypeInferenceEngine::trinoCommonTypes(const std::vector<SqlType> &types, std::size_t depth) {
  tick(depth);
  const auto first = std::find_if(types.begin(), types.end(), [](const auto &type) {
    return type.structured || type.arrayDimensions || type.family != TypeFamily::Null;
  });
  if (first == types.end() || !first->structured) {
    if (first != types.end() && first->family == TypeFamily::Integer) {
      auto widened = *first;
      const auto fits = [&](const SqlType &next) {
        return (next.family == TypeFamily::Null && !next.arrayDimensions) || trinoWidenIntegers(widened, next);
      };
      if (std::all_of(types.begin(), types.end(), fits)) {
        widened.nullability = combined(types);
        return widened;
      }
    }
    return common(types);
  }
  const auto &shape = *first->structured;
  auto names = shape.names;
  for (const auto &type : types) {
    if (type.family == TypeFamily::Null && !type.arrayDimensions) continue;
    if (!type.structured || type.arrayDimensions != first->arrayDimensions ||
        type.structured->kind != shape.kind || type.structured->fields.size() != shape.fields.size())
      return {};
    for (std::size_t i = 0; i < names.size(); ++i)
      if (type.structured->names.size() <= i || asciiUpper(names[i]) != asciiUpper(type.structured->names[i]))
        names[i].clear();
  }
  auto merged = std::make_shared<StructuredSqlType>();
  merged->kind = shape.kind;
  merged->names = std::move(names);
  for (std::size_t i = 0; i < shape.fields.size(); ++i) {
    std::vector<SqlType> fields;
    for (const auto &type : types)
      if (type.structured) fields.push_back(type.structured->fields[i]);
    merged->fields.push_back(trinoCommonTypes(fields, depth + 1));
  }
  auto result = *first;
  result.nullability = combined(types);
  result.structured = std::move(merged);
  return result;
}

bool TypeInferenceEngine::googleSqlDateLiteral(std::string_view text) {
  const auto first = text.find('-'), last = text.rfind('-');
  if (first != 4 || first == last || last - first < 2 || last - first > 3 ||
      text.size() - last < 2 || text.size() - last > 3) return false;
  const auto digits = [](std::string_view field) {
    int number = 0;
    for (char digit : field) {
      if (digit < '0' || digit > '9') return 0;
      number = number * 10 + digit - '0';
    }
    return number;
  };
  const auto year = digits(text.substr(0, first));
  const auto month = digits(text.substr(first + 1, last - first - 1));
  const auto day = digits(text.substr(last + 1));
  if (!year || !month || month > 12 || !day) return false;
  constexpr int days[]{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leap = month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
  return day <= days[month - 1] + leap;
}

bool TypeInferenceEngine::googleSqlTimeLiteral(std::string_view text) {
  const auto first = text.find(':'), last = text.rfind(':'), point = text.find('.');
  if (first == text.npos || first == last || (point != text.npos && point < last)) return false;
  const auto secondsEnd = point == text.npos ? text.size() : point;
  const auto fieldWithin = [](std::string_view field, int maximum) {
    if (field.empty() || field.size() > 2 || field.front() < '0' || field.front() > '9') return false;
    int number = 0;
    const auto end = field.data() + field.size();
    const auto result = std::from_chars(field.data(), end, number);
    return result.ec == std::errc{} && result.ptr == end && number <= maximum;
  };
  if (!fieldWithin(text.substr(0, first), 23) ||
      !fieldWithin(text.substr(first + 1, last - first - 1), 59) ||
      !fieldWithin(text.substr(last + 1, secondsEnd - last - 1), 60)) return false;
  if (point == text.npos) return true;
  if (point == text.size() - 1) return false;
  for (char digit : text.substr(point + 1)) {
    tick(0);
    if (digit < '0' || digit > '9') return false;
  }
  return true;
}

bool TypeInferenceEngine::googleSqlDecimalLiteral(std::string_view text, const SqlType &type) {
  const auto first = text.find_first_not_of(" \t\r\n");
  if (first == text.npos) return false;
  text = text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
  if (text.front() == '+' || text.front() == '-') text.remove_prefix(1);
  std::int64_t digits = 0, integerDigits = 0;
  std::optional<std::int64_t> firstSignificant;
  bool point = false;
  std::size_t offset = 0;
  for (; offset < text.size(); ++offset) {
    tick(0);
    const char ch = text[offset];
    if (ch == '.' && !point) {
      point = true;
    } else if (ch >= '0' && ch <= '9') {
      if (ch != '0' && !firstSignificant) firstSignificant = digits;
      ++digits;
      if (!point) ++integerDigits;
    } else {
      break;
    }
  }
  if (!digits) return false;
  int exponent = 0;
  if (offset < text.size()) {
    const char marker = text[offset++];
    if (marker != 'e' && marker != 'E') return false;
    auto exp = text.substr(offset);
    if (!exp.empty() && exp.front() == '+') {
      exp.remove_prefix(1);
      if (!exp.empty() && exp.front() == '-') return false;
    }
    const auto parsed = std::from_chars(exp.data(), exp.data() + exp.size(), exponent);
    if (parsed.ec != std::errc{} || parsed.ptr != exp.data() + exp.size()) return false;
  }
  if (!firstSignificant || !type.precision || !type.scale) return true;
  const auto whole = integerDigits - *firstSignificant + exponent;
  // BIGNUMERIC has part of a 39th integral digit. Leave its exact boundary to the engine.
  const int limit = *type.precision - *type.scale + int(type.flavor == "bignumeric");
  return whole <= limit;
}

bool TypeInferenceEngine::googleSqlCoercible(const ModelStatement &q, ExprId id,
                         const SqlType &input, const SqlType &target, std::size_t depth) {
  tick(depth);
  if (input.family == TypeFamily::Null) return true;
  if (input.arrayDimensions != target.arrayDimensions) return false;
  if (input.structured && target.structured) {
    const auto &left = *input.structured, &right = *target.structured;
    if (left.kind != right.kind || left.fields.size() != right.fields.size()) return false;
    const ModelExpression *expr = id ? &q.expressions.at(id) : nullptr;
    for (std::size_t field = 0; field < left.fields.size(); ++field) {
      const auto child = expr && expr->kind == ExprKind::Row && field < expr->operands.size()
          ? expr->operands[field] : ExprId{};
      if (!googleSqlCoercible(q, child, left.fields[field], right.fields[field], depth + 1)) return false;
    }
    return true;
  }
  if (input.family == TypeFamily::Unknown && input.opaqueName.empty() && !input.structured) return true;
  if (target.family == TypeFamily::Unknown && target.opaqueName.empty() && !target.structured) return true;
  if (input.family == target.family && !input.structured && !target.structured) {
    if (!input.opaqueName.empty() && !target.opaqueName.empty()) return input.opaqueName == target.opaqueName;
    if (input.family == TypeFamily::Timestamp && input.timeZone != TimeZoneKind::Unknown &&
        target.timeZone != TimeZoneKind::Unknown) return input.timeZone == target.timeZone;
    if (input.family == TypeFamily::Decimal && input.flavor == "bignumeric")
      return target.flavor == "bignumeric";
    return !input.arrayDimensions || input.bits == target.bits;
  }
  if (input.arrayDimensions) return false;
  if (input.family == TypeFamily::Integer &&
      (target.family == TypeFamily::Floating || target.family == TypeFamily::Decimal)) return true;
  if (input.family == TypeFamily::Decimal && target.family == TypeFamily::Floating) return true;
  if (c.options.extension != SqlExtension::Spanner && input.family == TypeFamily::Date &&
      target.family == TypeFamily::Timestamp && target.timeZone == TimeZoneKind::Without) return true;
  if (!id) return false;
  const auto &value = q.expressions.at(id);
  if (value.kind == ExprKind::String && input.family == TypeFamily::String) {
    if (target.family == TypeFamily::Date) return googleSqlDateLiteral(value.value);
    if (target.family == TypeFamily::Time) return googleSqlTimeLiteral(value.value);
    return target.family == TypeFamily::Timestamp;
  }
  if (input.family == TypeFamily::Floating && target.family == TypeFamily::Decimal) {
    const bool sign = value.kind == ExprKind::Unary && (value.value == "+" || value.value == "-");
    const auto &literal = sign ? q.expressions.at(value.operands.front()) : value;
    return literal.kind == ExprKind::Number && googleSqlDecimalLiteral(literal.value, target);
  }
  return false;
}

bool TypeInferenceEngine::googleSqlComparable(const SqlType &type, std::size_t depth) {
  tick(depth);
  if (type.arrayDimensions) return false;
  if (type.structured)
    return std::all_of(type.structured->fields.begin(), type.structured->fields.end(),
                       [&](const auto &field) { return googleSqlComparable(field, depth + 1); });
  if (type.opaqueName.size() != 1) return true;
  const auto name = asciiUpper(type.opaqueName.front());
  return name != "JSON" && name != "GEOGRAPHY";
}

SqlType TypeInferenceEngine::googleSqlInUnnest(const ModelStatement &q, const ModelExpression &predicate,
                         const SqlType &subject, SqlType input) {
  const auto &array = q.expressions.at(predicate.operands[1]);
  if (!input.arrayDimensions) {
    if (input.family != TypeFamily::Unknown || !input.opaqueName.empty() || input.structured)
      c.report(DiagnosticCode::InvalidQueryShape, array.origin, "GoogleSQL IN UNNEST requires an array argument");
    return categoryType(ValueType::Boolean, Nullability::Nullable);
  }
  --input.arrayDimensions;
  const bool emptyConstructor = array.kind == ExprKind::ArrayConstructor && !array.query && array.operands.empty();
  const bool emptyUntyped = emptyConstructor && !array.castType;
  const auto &value = q.expressions.at(predicate.operands.front());
  if (!googleSqlComparable(subject) || (!emptyUntyped && !googleSqlComparable(input)))
    c.report(DiagnosticCode::InvalidQueryShape, value.origin, "GoogleSQL IN UNNEST requires equality-comparable values");
  else if (!emptyUntyped && !googleSqlCoercible(q, predicate.operands.front(), subject, input, 0))
    c.report(DiagnosticCode::InvalidQueryShape, value.origin, "GoogleSQL IN UNNEST value does not coerce to the array element type");
  const bool castNull = array.kind == ExprKind::Cast && !array.operands.empty() &&
      q.expressions.at(array.operands.front()).kind == ExprKind::Null;
  return categoryType(ValueType::Boolean, emptyConstructor || castNull ? Nullability::NotNull : Nullability::Nullable);
}

SqlType TypeInferenceEngine::googleSqlArrayType(const ModelStatement &query, const ModelExpression &e,
                           const std::vector<SqlType> &elements) {
  if (std::any_of(elements.begin(), elements.end(), [](const auto &element) { return element.arrayDimensions > 0; })) {
    c.report(DiagnosticCode::InvalidQueryShape, e.origin, "GoogleSQL ARRAY elements cannot be arrays");
    return {};
  }
  SqlType type;
  if (e.castType) {
    const auto declared = resolveDeclaredType(*e.castType, c.model.sourceProfile(), TypeUse::Literal);
    if (!declared.error.empty()) {
      c.report(DiagnosticCode::InvalidQueryShape, e.castType->origin, declared.error);
      return {};
    }
    type = declared.type;
    --type.arrayDimensions;
    for (std::size_t i = 0; i < elements.size(); ++i)
      if (!googleSqlCoercible(query, e.operands[i], elements[i], type, 0))
        c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(e.operands[i]).origin,
                 "GoogleSQL ARRAY element does not coerce to its declared type");
  } else {
    type = trinoCommonTypes(elements, 0);
    if (std::all_of(elements.begin(), elements.end(), [](const auto &item) { return item.family == TypeFamily::Null; })) {
      type.family = TypeFamily::Integer;
      type.bits = 64;
      type.unsignedInteger = false;
    } else if (type.family == TypeFamily::Unknown && !type.structured && type.opaqueName.empty()) {
      const SqlType *supertype = nullptr;
      for (const auto &item : elements) {
        tick(0);
        const int rank = item.family == TypeFamily::Floating ? 3 : item.family == TypeFamily::Decimal ? 2 : 1;
        const int current = !supertype ? 0 : supertype->family == TypeFamily::Floating ? 3 :
            supertype->family == TypeFamily::Decimal ? 2 : 1;
        if (item.family != TypeFamily::Null && item.family != TypeFamily::Unknown && rank > current)
          supertype = &item;
      }
      if (supertype) {
        for (std::size_t i = 0; i < elements.size(); ++i) {
          if (!googleSqlCoercible(query, e.operands[i], elements[i], *supertype, 0)) {
            c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(e.operands[i]).origin,
                     "GoogleSQL ARRAY elements have incompatible types");
            return {};
          }
        }
        type = *supertype;
      }
    }
  }
  ++type.arrayDimensions;
  type.nullability = Nullability::NotNull;
  return type;
}

SqlType TypeInferenceEngine::crateDbArrayType(const std::vector<SqlType> &elements) {
  std::map<std::string, SqlType> fields;
  int dimensions = 0;
  bool objects = false, exact = true, other = false;
  for (const auto &element : elements) {
    tick(0);
    dimensions = std::max(dimensions, element.arrayDimensions);
    if (element.family == TypeFamily::Null && !element.arrayDimensions) continue;
    if (element.flavor != "crate-object" && element.flavor != "crate-object-literal") {
      other = true;
      continue;
    }
    objects = true;
    exact = exact && element.flavor == "crate-object-literal" && element.structured;
    if (!element.structured) continue;
    const auto &row = *element.structured;
    for (std::size_t index = 0; index < row.names.size(); ++index) {
      tick(0);
      const auto &type = row.fields[index];
      const auto [entry, added] = fields.try_emplace(row.names[index], type);
      if (!added && entry->second != type) entry->second = common({entry->second, type});
      if (fields.size() > c.options.limits.columnsPerQuery) {
        SqlType fallback;
        fallback.flavor = "crate-object";
        fallback.opaqueName = {"OBJECT"};
        fallback.arrayDimensions = dimensions + 1;
        return fallback;
      }
    }
  }
  auto type = common(elements);
  if (objects && !other) {
    auto row = std::make_shared<StructuredSqlType>();
    row->kind = StructuredTypeKind::Row;
    for (auto &[name, field] : fields) {
      row->names.push_back(name);
      field.nullability = Nullability::Nullable;
      row->fields.push_back(std::move(field));
    }
    type.opaqueName = {"OBJECT"};
    type.flavor = exact ? "crate-object-literal" : "crate-object";
    type.structured = std::move(row);
  }
  type.arrayDimensions = dimensions + 1;
  type.nullability = Nullability::NotNull;
  return type;
}

SqlType TypeInferenceEngine::clickHouseTupleMember(const SqlType &receiver, std::size_t index) {
  auto field = receiver.structured->fields.at(index);
  // Projecting a field preserves every surrounding Array layer.
  field.arrayDimensions += receiver.arrayDimensions;
  if (receiver.nullability == Nullability::Nullable)
    field.nullability = Nullability::Nullable;
  return field;
}

SqlType TypeInferenceEngine::clickHouseMapFromArrays(const ModelStatement &q, const ModelExpression &call,
                                const std::vector<SqlType> &inputs) {
  if (inputs.size() != 2) return {};
  auto map = std::make_shared<StructuredSqlType>();
  map->kind = StructuredTypeKind::Map;
  std::optional<std::size_t> keyCount;
  for (std::size_t side = 0; side < 2; ++side) {
    const auto &input = q.expressions.at(call.operands[side]);
    auto element = inputs[side];
    std::optional<std::size_t> count;
    if (input.kind == ExprKind::ArrayConstructor && !input.query) {
      count = input.operands.size();
      if (!side) {
        for (const auto id : input.operands) {
          checkStop(c);
          const auto &key = q.expressions.at(id);
          if (key.kind == ExprKind::Null) {
            c.report(DiagnosticCode::InvalidQueryShape, key.origin, "mapFromArrays keys cannot contain NULL");
            break;
          }
        }
      }
    } else if (input.kind == ExprKind::ClickHouseMap) {
      count = input.operands.size() / 2;
    }
    if (!side) keyCount = count;
    else if (count && keyCount && *count != *keyCount)
      c.report(DiagnosticCode::InvalidQueryShape, input.origin, "mapFromArrays collections have different sizes");

    if (element.arrayDimensions) {
      --element.arrayDimensions;
      element.nullability = !side || element.arrayDimensions || element.structured
          ? Nullability::NotNull : Nullability::Unknown;
    } else if (element.structured && element.structured->kind == StructuredTypeKind::Map) {
      // A map input is a sequence of key/value tuples. Its value type
      // alone is insufficient to represent the resulting field.
      auto pair = std::make_shared<StructuredSqlType>();
      pair->kind = StructuredTypeKind::Row;
      pair->fields = element.structured->fields;
      element = {};
      element.structured = std::move(pair);
      element.nullability = Nullability::NotNull;
    } else {
      if (element.structured || (element.family != TypeFamily::Unknown &&
                                 element.opaqueName.empty() && element.flavor.empty()))
        c.report(DiagnosticCode::InvalidQueryShape, input.origin, "mapFromArrays expects an Array or Map");
      element = {};
    }
    map->fields.push_back(std::move(element));
  }
  SqlType result;
  result.structured = std::move(map);
  result.nullability = Nullability::NotNull;
  return result;
}

SqlType TypeInferenceEngine::clickHouseMapItems(const SqlType &map, bool keys) {
  if (!map.structured || map.structured->kind != StructuredTypeKind::Map ||
      map.structured->fields.size() != 2) return {};
  auto result = map.structured->fields[keys ? 0 : 1];
  result.arrayDimensions += 1 + map.arrayDimensions;
  result.nullability = Nullability::NotNull;
  return result;
}

SqlType TypeInferenceEngine::clickHouseNamedPath(ModelExpression &e, SqlType receiver) {
  for (std::size_t part = e.clickHouseOrEmpty().tupleColumnParts; part < e.name.size(); ++part) {
    checkStop(c);
    if (part + 1 == e.name.size()) e.clickHouseMut().tupleReceiver = intern(receiver);
    const auto range = e.clickHouseOrEmpty().nameRanges && part < e.clickHouseOrEmpty().nameRanges->size()
        ? e.clickHouseOrEmpty().nameRanges->at(part) : e.origin;
    if (receiver.structured && receiver.structured->kind == StructuredTypeKind::Map &&
        (e.name[part] == "keys" || e.name[part] == "values")) {
      receiver = clickHouseMapItems(receiver, e.name[part] == "keys");
      continue;
    }
    if (!receiver.structured || receiver.structured->kind != StructuredTypeKind::Row) {
      // Object/JSON paths and native subcolumns can be dynamic. A lack
      // of type facts does not prove that a named subcolumn is missing.
      return {};
    }
    const auto &row = *receiver.structured;
    const auto it = std::find(row.names.begin(), row.names.end(), e.name[part]);
    if (it == row.names.end()) {
      c.report(DiagnosticCode::UnknownColumn, range, "unknown ClickHouse tuple field: " + e.name[part]);
      return {};
    }
    const auto index = static_cast<std::size_t>(it - row.names.begin());
    if (index >= row.fields.size()) return {};
    receiver = clickHouseTupleMember(receiver, index);
  }
  return receiver;
}

SqlType TypeInferenceEngine::clickHouseTupleElement(const ModelStatement &q, ModelExpression &e,
                              const std::vector<SqlType> &operands) {
  if (operands.size() < 2 || operands.size() > 3) return {};
  const auto &receiver = operands.front();
  const auto &key = q.expressions.at(e.operands[1]);
  const auto &indexType = operands[1];
  e.clickHouseMut().tupleReceiver = intern(receiver);
  const auto invalid = [&](const char *message) {
    c.report(DiagnosticCode::InvalidQueryShape, key.origin, message);
    return SqlType{};
  };
  const auto missing = [&] {
    if (operands.size() == 3) return operands.back();
    return invalid("ClickHouse tuple has no element at the requested position or name");
  };
  const bool stringKey = indexType.family == TypeFamily::String || indexType.family == TypeFamily::Character ||
                         indexType.family == TypeFamily::VarCharacter;
  if (indexType.arrayDimensions || indexType.structured || (!stringKey &&
      indexType.family != TypeFamily::Integer && indexType.family != TypeFamily::Unknown))
    return invalid("tupleElement requires a constant integer or string key");
  if (key.binding && !key.clickHouseOrEmpty().scalar.scope)
    return invalid("tupleElement cannot use a per-row column as its key");
  if (!receiver.structured) {
    // External metadata may describe Tuple, JSON or QBit as an opaque
    // type. Do not claim that a member is absent without a field list.
    if (receiver.opaqueName.empty() && receiver.family != TypeFamily::Unknown &&
        receiver.family != TypeFamily::Null && receiver.flavor.empty())
      c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[0]).origin,
               "tupleElement requires a tuple or an array of tuples");
    return {};
  }
  const auto &row = *receiver.structured;
  if (row.kind != StructuredTypeKind::Row) {
    c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[0]).origin,
             "tupleElement cannot select a field of this collection");
    return {};
  }
  std::size_t field = 0;
  if (key.kind == ExprKind::String) {
    const auto it = std::find(row.names.begin(), row.names.end(), key.value);
    if (key.value.empty() || it == row.names.end()) return missing();
    field = static_cast<std::size_t>(it - row.names.begin());
    if (field >= row.fields.size()) return {};
  } else {
    bool negative = false;
    const auto *number = &key;
    if (key.kind == ExprKind::Unary && key.operands.size() == 1 && (key.value == "-" || key.value == "+")) {
      negative = key.value == "-";
      number = &q.expressions.at(key.operands.front());
    }
    // A constant expression / typed substitution can be valid without
    // being locally evaluable. Never guess which result type it selects.
    if (number->kind != ExprKind::Number) return {};
    std::uint64_t position = 0;
    const auto end = number->value.data() + number->value.size();
    const auto parsed = std::from_chars(number->value.data(), end, position);
    if (parsed.ec != std::errc{} || parsed.ptr != end)
      return invalid("ClickHouse tuple position must be an integer");
    if (!position || position > row.fields.size()) return missing();
    field = negative ? row.fields.size() - static_cast<std::size_t>(position)
                     : static_cast<std::size_t>(position - 1);
  }
  return clickHouseTupleMember(receiver, field);
}

SqlType TypeInferenceEngine::clickHouseSubscript(const ModelStatement &q, const ModelExpression &e,
                            const std::vector<SqlType> &operands) {
  if (operands.size() != 2) return {};
  auto receiver = operands[0];
  const auto &index = operands[1];
  if ((!receiver.arrayDimensions && receiver.family == TypeFamily::Null) ||
      (!index.arrayDimensions && index.family == TypeFamily::Null))
    return categoryType(ValueType::Null, Nullability::Nullable);
  const bool nullOnMiss = e.kind == ExprKind::ClickHouseArrayElementOrNull;
  const auto scalarRead = [&](SqlType result) {
    // ClickHouse cannot put Nullable around an Array, Map or Tuple.
    if (result.arrayDimensions || result.structured) result.nullability = Nullability::NotNull;
    else if (nullOnMiss || index.nullability == Nullability::Nullable)
      result.nullability = Nullability::Nullable;
    return result;
  };
  if (receiver.arrayDimensions) {
    if (index.arrayDimensions > 1 || index.structured ||
        (index.family == TypeFamily::Integer && index.bits && *index.bits > 64) ||
        (index.family != TypeFamily::Integer && index.family != TypeFamily::Unknown &&
         !(index.arrayDimensions && index.family == TypeFamily::Null))) {
      c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[1]).origin,
               "ClickHouse array indexes must be integers");
      return {};
    }
    // A vector of integer positions gathers elements into a new array.
    if (index.arrayDimensions) {
      receiver.nullability = Nullability::NotNull;
      return receiver;
    }
    --receiver.arrayDimensions;
    // The canonical array stores the outer nullability. Keep the
    // immediate element nullable if the substitution declared it so.
    receiver.nullability = Nullability::Unknown;
    const auto &base = q.expressions.at(e.operands.front());
    if (base.clickHouseOrEmpty().substitution) {
      const auto &arg = base.clickHouseOrEmpty().substitution->type;
      if (arg.text == "Array" && arg.children.size() == 1) {
        const auto &element = arg.children.front();
        const bool nullable = element.text == "Nullable" ||
            (element.text == "LowCardinality" && element.children.size() == 1 &&
             element.children.front().text == "Nullable");
        receiver.nullability = nullable ? Nullability::Nullable : Nullability::NotNull;
      }
    }
    return scalarRead(std::move(receiver));
  }
  if (receiver.structured && receiver.structured->kind == StructuredTypeKind::Map &&
      receiver.structured->fields.size() == 2) {
    const auto &key = receiver.structured->fields.front();
    // A map lookup returns a single value. An array can itself be a
    // map key, but it does not gather values as an array index would.
    const auto knownShape = [](const SqlType &t) {
      return t.arrayDimensions || t.structured ||
             (t.family != TypeFamily::Unknown && t.opaqueName.empty() && t.flavor.empty());
    };
    if (knownShape(key) && knownShape(index) && key.arrayDimensions != index.arrayDimensions) {
      c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[1]).origin,
               "ClickHouse map lookup has the wrong key dimensionality");
      return {};
    }
    return scalarRead(receiver.structured->fields.back());
  }
  if (receiver.structured || (receiver.opaqueName.empty() && receiver.flavor.empty() &&
      receiver.family != TypeFamily::Unknown && receiver.family != TypeFamily::Null))
    c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[0]).origin,
             "ClickHouse bracket access requires an array or map");
  return {};
}

SqlType TypeInferenceEngine::clickHouseArrayType(const ModelStatement &q, const ModelExpression &call,
                           const std::vector<SqlType> &operands, ClickHouseArrayResult result) {
  const auto &lambda = q.expressions.at(call.operands.front());
  if (lambda.duckDbOrEmpty().lambda->size() + 1 != call.argumentCount()) {
    c.report(DiagnosticCode::RoutineArgumentCount, lambda.origin,
             "ClickHouse array lambda needs one parameter per array");
    return {};
  }
  // Unknown column and function types must not be treated as scalar values.
  std::optional<std::size_t> literalSize;
  for (std::size_t i = 1; i < call.argumentCount(); ++i) {
    tick(0);
    const auto &input = q.expressions.at(call.operands[i]);
    if (input.kind == ExprKind::ArrayConstructor) {
      if (literalSize && *literalSize != input.operands.size())
        c.report(DiagnosticCode::InvalidQueryShape, input.origin, "ClickHouse array inputs must have equal lengths");
      literalSize = input.operands.size();
    } else if (input.kind == ExprKind::Number || input.kind == ExprKind::Boolean || input.kind == ExprKind::String) {
      c.report(DiagnosticCode::InvalidQueryShape, input.origin, "ClickHouse lambda requires array inputs");
    }
  }
  SqlType type;
  switch (result) {
  case ClickHouseArrayResult::Mapped:
    type = operands.front();
    ++type.arrayDimensions;
    type.nullability = Nullability::NotNull;
    break;
  case ClickHouseArrayResult::Filtered:
    return operands.at(1);
  case ClickHouseArrayResult::Element:
    type = operands.at(1);
    if (type.arrayDimensions) --type.arrayDimensions;
    else return {};
    type.nullability = Nullability::Unknown;
    break;
  case ClickHouseArrayResult::Predicate:
  case ClickHouseArrayResult::Index:
    type.family = TypeFamily::Integer;
    type.bits = result == ClickHouseArrayResult::Predicate ? 8 : 32;
    type.unsignedInteger = true;
    break;
  }
  return type;
}

SqlType TypeInferenceEngine::arrayType(QueryId query,ExprId id,const ModelExpression &e,std::vector<SqlType> elements) {
  if (isDorisGrammar(c.options.extension))
    return detail::dorisConstructor(c, c.model.at(query - 1), e, elements, "ARRAY", common);
  if (c.options.extension == SqlExtension::CrateDb) return crateDbArrayType(elements);
  if (c.options.extension == SqlExtension::DuckDb || c.options.extension == SqlExtension::ClickHouse ||
      isOlapExtension(c.options.extension)) {
    const auto type = common(elements);
    auto list = type;
    if (elements.empty()) list.family = TypeFamily::Null;
    ++list.arrayDimensions;
    list.nullability = Nullability::NotNull;
    return list;
  }
  const auto arrayTypeTraits = dialectTypeTraits(c.dialect);
  if (arrayTypeTraits.hasGoogleSqlTypeSystem) return googleSqlArrayType(c.model.at(query - 1), e, elements);
  if (arrayTypeTraits.hasTrinoTypeSystem || isWarehouseSql(c.dialect)) {
    auto type = trinoCommonTypes(elements, 0);
    if (elements.empty()) type.family = TypeFamily::Null;
    ++type.arrayDimensions;
    type.nullability = Nullability::NotNull;
    return type;
  }
  if (arrayTypeTraits.hasH2TypeSystem) {
    int dimensions = 0;
    for (auto &element : elements) {
      dimensions = std::max(dimensions, element.arrayDimensions);
      element.arrayDimensions = 0;
    }
    auto type = commonResult(elements, e.origin);
    if (elements.empty()) type.family = TypeFamily::Null;
    type.arrayDimensions = dimensions + 1;
    type.nullability = Nullability::NotNull;
    return type;
  }
  const auto key=std::make_pair(query,id);
  const auto expected=arrayCastTypes.find(key);
  if (elements.empty() && expected==arrayCastTypes.end()) {
    c.report(DiagnosticCode::InvalidQueryShape,e.origin,"an empty PostgreSQL ARRAY requires an explicit array cast");
    return {};
  }
  bool nested=false,scalar=false;
  for (auto &element:elements) {
    nested|=element.arrayDimensions>0;
    scalar|=!element.arrayDimensions && element.family!=TypeFamily::Unknown && element.family!=TypeFamily::Null;
    element.arrayDimensions=0;
  }
  if (nested && scalar) {
    c.report(DiagnosticCode::InvalidQueryShape,e.origin,"PostgreSQL ARRAY cannot mix scalar and array elements");
    return {};
  }
  auto type=expected==arrayCastTypes.end()?commonResult(elements,e.origin):expected->second;
  if (type.family==TypeFamily::Unknown && type.opaqueName.empty()) return type;
  // PostgreSQL stores the element type in the SQL type identity. The
  // actual dimensions belong to each array value, even after a cast.
  type.arrayDimensions=1;
  type.nullability=Nullability::NotNull;

  std::vector<std::size_t> shape{elements.size()};
  if (nested) {
    const auto &expressions=c.model.queries[query-1].expressions;
    const std::vector<std::size_t> empty{0};
    const std::vector<std::size_t> *extent=nullptr;
    bool allKnown=true;
    for (auto child:e.operands) {
      tick(0);
      const auto known=arrayShapes.find({query,child});
      const auto &value=expressions.at(child);
      const auto &valueType=c.model.types.get(value.sqlType);
      const bool literalNull=value.kind==ExprKind::Null ||
          (value.kind==ExprKind::Cast && valueType.arrayDimensions && valueType.opaqueName.empty() &&
           value.operands.size()==1 &&
           expressions.at(value.operands.front()).kind==ExprKind::Null);
      const auto *current=known!=arrayShapes.end()?&known->second:literalNull?&empty:nullptr;
      if (!current) { allKnown=false; continue; }
      if (extent && *extent!=*current) {
        c.report(DiagnosticCode::InvalidQueryShape,e.origin,"PostgreSQL multidimensional arrays require matching dimensions");
        return type;
      }
      extent=current;
    }
    if (!allKnown || !extent) return type;
    if (*extent==empty) shape=empty;
    else shape.insert(shape.end(),extent->begin(),extent->end());
  } else if (std::any_of(elements.begin(),elements.end(),[](const auto &element) {
    return element.family==TypeFamily::Unknown && !pgUntyped(element);
  })) return type;
  if (shape.size()>postgresArrayMaxDimensions) {
    c.report(DiagnosticCode::InvalidQueryShape,e.origin,"PostgreSQL array values support at most six dimensions");
    return type;
  }
  arrayShapes.insert_or_assign(key,std::move(shape));
  return type;
}

SqlType TypeInferenceEngine::firebirdEncodedLiteral(const ModelExpression &literal) {
  const auto &charset = literal.dialectOrEmpty().firebirdLiteralCharset->name;
  const bool hex = literal.kind == ExprKind::BinaryLiteral;
  const auto decoded = hex ? decodeHexOctets(literal.value) : std::optional<std::string>{};
  const std::string_view bytes = decoded ? std::string_view(*decoded) : std::string_view(literal.value);
  SqlType type;
  type.family = charset == "OCTETS" ? TypeFamily::Binary : TypeFamily::Character;
  type.nullability = Nullability::NotNull;
  type.characterSet = {charset};
  if (hex && !decoded) {
    c.report(DiagnosticCode::InvalidQueryShape, literal.origin, "invalid Firebird hexadecimal literal");
    return type;
  }
  if (charset == "OCTETS") {
    type.length = bytes.size();
    type.lengthUnit = LengthUnit::Bytes;
  } else if (charset == "ASCII" || charset == "NONE" || charset == "ISO8859_1") {
    if (charset == "ASCII" && std::any_of(bytes.begin(), bytes.end(),
                                         [](unsigned char byte) { return byte > 0x7f; }))
      c.report(DiagnosticCode::InvalidQueryShape, literal.origin, "Firebird ASCII literal contains non-ASCII bytes");
    type.length = bytes.size();
    type.lengthUnit = LengthUnit::Characters;
  } else if (charset == "UTF8" || charset == "UNICODE_FSS") {
    const auto length = utf8LiteralCharacters(bytes);
    if (length) {
      type.length = *length;
      type.lengthUnit = LengthUnit::Characters;
    } else if (charset == "UTF8") {
      c.report(DiagnosticCode::InvalidQueryShape, literal.origin,
               "Firebird literal has malformed bytes for character set " + charset);
    }
  }
  return type;
}

SqlType TypeInferenceEngine::postgresRandom(const ModelStatement &query, const ModelExpression &call,
                      std::string_view name, const std::vector<SqlType> &inputs) {
  const bool normal = name == "RANDOM_NORMAL";
  if (normal && !c.options.postgresAtLeast(16)) {
    c.report(DiagnosticCode::UnsupportedVersion, call.origin, "RANDOM_NORMAL requires PostgreSQL 16 or later");
    return {};
  }
  const auto count = call.argumentCount();
  if (count > 2 || (!normal && count == 1)) return {};
  const std::vector<SqlType> arguments(inputs.begin(), inputs.begin() + count);
  const auto first = normal ? "mean" : "min";
  const auto second = normal ? "stddev" : "max";
  for (std::size_t i = 0; i < count; ++i) {
    const auto &argument = query.expressions.at(call.operands[i]);
    if (argument.kind != ExprKind::NamedArgument) continue;
    const auto &parameter = argument.name.front();
    if ((parameter != first && parameter != second) ||
        (i == 1 && parameter == first && query.expressions.at(call.operands.front()).kind != ExprKind::NamedArgument)) {
      c.report(DiagnosticCode::RoutineArgumentName, argument.origin, "unknown or already assigned random-function parameter");
      return {};
    }
  }
  if (normal || !count) {
    for (std::size_t i = 0; i < count; ++i) {
      const auto category = knownPgCategory(arguments[i]);
      if (arguments[i].arrayDimensions || (category && *category != PgTypeCategory::Numeric))
        c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(call.operands[i]).origin,
                 "RANDOM_NORMAL expects double precision parameters");
    }
    auto result = catalogTypeFromText(c.dialect, "double precision").value_or(SqlType{});
    result.nullability = combined(arguments);
    return result;
  }
  if (!c.options.postgresAtLeast(17)) {
    c.report(DiagnosticCode::UnsupportedVersion, call.origin, "bounded RANDOM requires PostgreSQL 17 or later");
    return {};
  }
  // PostgreSQL's six range overloads take two inputs of the same type.
  // Prefer the signature with the most exact matches after implicit casts.
  struct RangeOverload {
    const char *type;
    TypeFamily family;
    int bits;
    TimeZoneKind zone;
  };
  static constexpr RangeOverload overloads[] = {
      {"integer", TypeFamily::Integer, 32, TimeZoneKind::Unknown},
      {"bigint", TypeFamily::Integer, 64, TimeZoneKind::Unknown},
      {"numeric", TypeFamily::Decimal, 0, TimeZoneKind::Unknown},
      {"date", TypeFamily::Date, 0, TimeZoneKind::Unknown},
      {"timestamp", TypeFamily::Timestamp, 0, TimeZoneKind::Without},
      {"timestamptz", TypeFamily::Timestamp, 0, TimeZoneKind::With}};
  const auto score = [](const SqlType &arg, const RangeOverload &candidate) {
    if (arg.arrayDimensions) return -1;
    if (pgUntyped(arg)) return 0;
    switch (candidate.family) {
    case TypeFamily::Integer:
      if (arg.family == TypeFamily::Integer && arg.bits && *arg.bits <= candidate.bits)
        return *arg.bits == candidate.bits ? 1 : 0;
      break;
    case TypeFamily::Decimal:
      if (arg.family == TypeFamily::Decimal || arg.family == TypeFamily::Numeric) return 1;
      if (arg.family == TypeFamily::Integer) return 0;
      break;
    case TypeFamily::Date:
      if (arg.family == TypeFamily::Date) return 1;
      break;
    case TypeFamily::Timestamp:
      if (arg.family == TypeFamily::Date) return 0;
      if (arg.family == TypeFamily::Timestamp &&
          (arg.timeZone == candidate.zone || candidate.zone == TimeZoneKind::With))
        return arg.timeZone == candidate.zone ? 1 : 0;
      break;
    default: break;
    }
    return -1;
  };
  if (std::any_of(arguments.begin(), arguments.end(), [](const SqlType &arg) {
        return (pgTypeIsUnresolved(arg) && !pgUntyped(arg)) || !arg.opaqueName.empty() ||
               (arg.family == TypeFamily::Integer && !arg.bits) ||
               (arg.family == TypeFamily::Timestamp && arg.timeZone == TimeZoneKind::Unknown);
      })) return {};
  const RangeOverload *best = nullptr;
  int bestScore = -1;
  bool ambiguous = false, later = false;
  for (const auto &candidate : overloads) {
    const auto lower = score(arguments[0], candidate), upper = score(arguments[1], candidate);
    if (lower < 0 || upper < 0) continue;
    const bool temporal = candidate.family == TypeFamily::Date || candidate.family == TypeFamily::Timestamp;
    if (temporal && !c.options.postgresAtLeast(19)) {
      later = true;
      continue;
    }
    const auto matches = lower + upper;
    if (matches > bestScore) {
      best = &candidate;
      bestScore = matches;
      ambiguous = false;
    } else if (matches == bestScore) {
      ambiguous = true;
    }
  }
  if (!best && later) {
    c.report(DiagnosticCode::UnsupportedVersion, call.origin, "date and timestamp RANDOM bounds require PostgreSQL 19 or later");
    return {};
  }
  if (ambiguous && std::any_of(arguments.begin(), arguments.end(), [](const SqlType &arg) {
        return arg.flavor == "postgres-bind-parameter";
      })) return {};
  if (!best || ambiguous) {
    c.report(DiagnosticCode::InvalidQueryShape, call.origin, ambiguous
        ? "RANDOM bounds are ambiguous; cast them to an explicit supported type"
        : "RANDOM bounds have no common integer, numeric, date or timestamp overload");
    return {};
  }
  auto result = catalogTypeFromText(c.dialect, best->type).value_or(SqlType{});
  result.nullability = combined(arguments);
  return result;
}

SqlType TypeInferenceEngine::postgresOverlapOrContainment(const ModelStatement &query, const ModelExpression &e,
                                   const std::vector<SqlType> &inputs) {
  const auto &left = inputs[0], &right = inputs[1];
  const auto boolean = [&] { return categoryType(ValueType::Boolean, combined(inputs)); };
  const auto invalid = [&](std::size_t index, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(e.operands[index]).origin, std::move(message));
  };
  if (left.arrayDimensions || right.arrayDimensions) {
    if (e.value != "&&" && e.value != "@>" && e.value != "<@") {
      invalid(left.arrayDimensions ? 0 : 1, "PostgreSQL range position operators do not accept arrays");
      return {};
    }
    if (left.arrayDimensions && right.arrayDimensions) {
      if (pgDifferentArrayElements(left, right))
        invalid(1, "PostgreSQL array overlap and containment require the same element type");
    } else {
      const auto index = left.arrayDimensions ? 1u : 0u;
      if (knownPgCategory(inputs[index]) || pgJsonType(inputs[index]))
        invalid(index, "PostgreSQL array overlap and containment require two array operands");
    }
    return boolean();
  }
  const auto knownTextQuery = [](const SqlType &value) { return postgresNativeType(value, "tsquery"); };
  if (knownTextQuery(left) || knownTextQuery(right)) {
    const auto other = knownTextQuery(left) ? 1u : 0u;
    if (e.value != "&&" || knownPgCategory(inputs[other]) || pgJsonType(inputs[other])) {
      invalid(other, "PostgreSQL accepts tsquery && tsquery, which returns a tsquery");
      return {};
    }
    auto type = knownTextQuery(left) ? left : right;
    type.nullability = combined(inputs);
    return type;
  }
    const auto a = postgresBuiltinRange(left), b = postgresBuiltinRange(right);
  if (a || b) {
    if (((a && a->multirange) || (b && b->multirange)) && !c.options.postgresAtLeast(14)) {
      c.report(DiagnosticCode::UnsupportedVersion, e.origin, "multirange operators require PostgreSQL 14 or later");
    } else if (a && b && a->subtype != b->subtype) {
      invalid(1, "PostgreSQL range operators require matching range element types");
    } else if (!a || !b) {
      const auto other = a ? 1u : 0u;
      if (knownPgCategory(inputs[other]) || pgJsonType(inputs[other]))
        invalid(other, "PostgreSQL range overlap and position require two range or multirange operands");
    }
    return boolean();
  }
  if ((knownPgCategory(left) || pgJsonType(left)) && (knownPgCategory(right) || pgJsonType(right)))
    invalid(1, "no PostgreSQL overlap or range overload for these scalar types");
  for (const auto geometry : {"box", "polygon", "circle"})
    if (e.value != "-|-" && postgresNativeType(left, geometry) && postgresNativeType(right, geometry))
      return boolean();
  return {}; // Extension types and unresolved overloads are left to the server.
}

bool TypeInferenceEngine::requireJsonFeature(SqlFeature feature, SourceRange origin, const char *featureName, const char *version) {
  const auto status = featureStatus(c.dialect, c.options, feature);
  if (status == FeatureStatus::Available) return true;
  const auto message = status == FeatureStatus::RequiresNewerVersion ?
      std::string(featureName) + " requires PostgreSQL " + version + " or later" :
      std::string(featureName) + " is unavailable in the " +
          std::string(dialectProfileName(c.model.sourceProfile())) + " dialect profile";
  c.report(status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion :
               DiagnosticCode::UnsupportedSyntax, origin, message);
  return false;
}

void TypeInferenceEngine::checkPostgresVectorLiteral(SqlType &type, const std::string &value, SourceRange origin) {
  const auto kind = postgresVectorKind(type);
  if (kind == PostgresVectorKind::None || kind == PostgresVectorKind::Bit) return;
  const auto facts = postgresVectorLiteral(c, value, kind);
  if (facts.error)
    c.report(DiagnosticCode::InvalidQueryShape, origin, facts.error);
  else if (facts.dimensions && type.length && type.length != facts.dimensions)
    c.report(DiagnosticCode::InvalidQueryShape, origin, "vector literal size differs from the declared dimension");
  else if (facts.dimensions)
    type.length = facts.dimensions;
}

SqlType TypeInferenceEngine::postgresDistanceType(const ModelStatement &q, const ModelExpression &e, PostgresDistance op,
                             const std::vector<SqlType> &inputs) {
  using Kind = PostgresVectorKind;
  if (inputs.size() != 2) return {};
  if (c.options.extension == SqlExtension::CockroachDb &&
      !postgresNativeType(inputs.front(), "vector") && !postgresNativeType(inputs.back(), "vector"))
    return {};
  const auto left = postgresVectorKind(inputs.front()), right = postgresVectorKind(inputs.back());
  // Without a known vector operand this might be geometry, text search,
  // a trigram operator or a user overload. Do not infer a comparison.
  if (left == Kind::None && right == Kind::None) return {};
  const auto known = left == Kind::None ? right : left;
  const bool bits = op == PostgresDistance::BitVector;
  if (bits != (known == Kind::Bit) || (right != Kind::None && bits != (right == Kind::Bit))) return {};
  if (inputs[0].opaqueName.size() == 2 && inputs[1].opaqueName.size() == 2 &&
      inputs[0].opaqueName.front() != inputs[1].opaqueName.front()) return {};
  auto lhs = inputs.front().length;
  auto rhs = inputs.back().length;
  if (left == Kind::None || right == Kind::None) {
    const std::size_t i = left == Kind::None ? 0 : 1;
    auto &dimension = i == 0 ? lhs : rhs;
    dimension.reset();
    const auto &input = q.expressions.at(e.operands.at(i));
    if (input.kind == ExprKind::String) {
      if (!bits) {
        const auto parsed = postgresVectorLiteral(c, input.value, known);
        if (parsed.error) c.report(DiagnosticCode::InvalidQueryShape, input.origin, parsed.error);
        dimension = parsed.dimensions;
      } else if (input.value.find_first_not_of("01") == std::string::npos) {
        dimension = input.value.size();
      }
    } else if (input.kind != ExprKind::Parameter && input.kind != ExprKind::Null) {
      // Do not guess which implicit casts or custom operators are installed.
      return {};
    }
  }
  if (lhs && rhs && lhs != rhs)
    c.report(DiagnosticCode::InvalidQueryShape, e.origin, "distance operands must have the same dimension");
  SqlType result;
  result.family = TypeFamily::Floating;
  result.bits = 64;
  result.nullability = combined(inputs);
  return result;
}

void TypeInferenceEngine::checkAlloyDbVectorLiteral(SqlType &type, const std::string &value, SourceRange origin) {
  const auto size = alloyDbVectorLiteralSize(c, value);
  if (!size)
    c.report(DiagnosticCode::InvalidQueryShape, origin,
             "AlloyDB vector literal requires a nonempty bracketed list of finite values");
  else if (type.length && type.length != size)
    c.report(DiagnosticCode::InvalidQueryShape, origin,
             "AlloyDB vector literal size does not match its declared dimension");
  else
    type.length = size;
}

SqlType TypeInferenceEngine::postgresJsonBinary(const ModelStatement &query, const ModelExpression &e,
                           PostgresJsonOperator op, const std::vector<SqlType> &inputs) {
  using Operand = PostgresOperatorOperand;
  using Result = PostgresOperatorResult;
  const auto &left = inputs[0], &right = inputs[1];
  const bool json = postgresNativeType(left, "json"), jsonb = postgresNativeType(left, "jsonb");
  const bool rightJsonb = postgresNativeType(right, "jsonb");
  const bool extraction = op.result == Result::Document || op.result == Result::Text;
  const bool containment = op.right == Operand::Json;
  const bool rightUntyped = pgUntyped(right) || pgTypeIsUnresolved(right);
  const bool leftUntyped = pgUntyped(left) || pgTypeIsUnresolved(left);
  const auto invalid = [&](std::size_t operand, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(e.operands[operand]).origin,
             "PostgreSQL operator " + e.value + " " + std::move(message));
  };
  const auto boolean = [&] { return categoryType(ValueType::Boolean, combined(inputs)); };

  if (e.value == "@@" &&
      ((postgresNativeType(left, "tsvector") && postgresNativeType(right, "tsquery")) ||
       (postgresNativeType(left, "tsquery") && postgresNativeType(right, "tsvector"))))
    return boolean();
  if (!json && !jsonb && op.overloaded && !(containment && rightJsonb)) {
    // Arrays, ranges, geometric types, full text and extensions can use
    // the same spelling. Leave unresolved overloads for the server.
    if (containment && (left.arrayDimensions || right.arrayDimensions)) return boolean();
    return {};
  }
  if ((json && !extraction) || pgKnownNonJson(left) ||
      (!json && !jsonb && !leftUntyped && pgJsonType(left))) {
    invalid(0, extraction ? "expects json or jsonb on the left" : "expects jsonb on the left");
    return {};
  }
  if (!json && !jsonb && !leftUntyped && !rightJsonb) return {};
  if (op.right == Operand::JsonPath && (json || jsonb) &&
      !requireJsonFeature(SqlFeature::PostgresJsonPathOperators, e.origin, "JSON path operator", "12"))
    return {};
  if (op.result == Result::Jsonb && jsonb &&
      !requireJsonFeature(SqlFeature::PostgresJsonMutationOperators, e.origin, "JSONB deletion operator", "9.5"))
    return {};

  auto element = right;
  element.arrayDimensions = 0;
  const auto category = knownPgCategory(element);
  const bool text = category == PgTypeCategory::Text || postgresNativeType(element, "name");
  const bool integer = element.family == TypeFamily::Integer && !element.unsignedInteger.value_or(false) &&
      element.bits.value_or(32) <= 32;
  const bool known = category.has_value() || pgJsonType(element) || postgresNativeType(element, "name");
  if (!rightUntyped && (known || right.arrayDimensions)) {
    switch (op.right) {
    case Operand::KeyOrIndex:
      if (right.arrayDimensions || (!text && !integer)) invalid(1, "expects text or a 32-bit integer on the right");
      break;
    case Operand::Keys:
      if (!right.arrayDimensions || (known && !text)) invalid(1, "expects a text array on the right");
      break;
    case Operand::Key:
      if (right.arrayDimensions || !text) invalid(1, "expects a text key on the right");
      break;
    case Operand::Json:
      if (!rightJsonb) invalid(1, "expects jsonb on the right");
      break;
    case Operand::JsonPath:
      if (!postgresNativeType(right, "jsonpath")) invalid(1, "expects jsonpath on the right");
      break;
    }
  }
  switch (op.result) {
  case Result::Document: {
    auto result = json || jsonb ? left : SqlType{};
    result.nullability = Nullability::Nullable;
    return result;
  }
  case Result::Text: {
    auto result = catalogTypeFromText(c.dialect, "text").value_or(SqlType{});
    result.nullability = Nullability::Nullable;
    return result;
  }
  case Result::Boolean:
    return e.value == "@@" ? categoryType(ValueType::Boolean, Nullability::Nullable) : boolean();
  case Result::Jsonb: {
    SqlType result;
    result.opaqueName = {"jsonb"};
    result.nullability = combined(inputs);
    return result;
  }
  }
  return {};
}

SqlType TypeInferenceEngine::trinoRowField(SqlType receiver, const std::string &field, SourceRange origin) {
  if (receiver.arrayDimensions || (receiver.structured && receiver.structured->kind != StructuredTypeKind::Row) ||
      (!receiver.structured && receiver.family != TypeFamily::Unknown && receiver.family != TypeFamily::Null)) {
    c.report(DiagnosticCode::InvalidQueryShape, origin, "Trino field selection requires a ROW value");
    return {};
  }
  if (!receiver.structured) return {};
  const auto &row = *receiver.structured;
  const auto key = asciiUpper(field);
  std::optional<std::size_t> match;
  for (std::size_t i = 0; i < row.names.size(); ++i) {
    tick(0);
    if (row.names[i].empty() || asciiUpper(row.names[i]) != key) continue;
    if (match) {
      c.report(DiagnosticCode::AmbiguousColumn, origin, "ambiguous Trino ROW field: " + field);
      return {};
    }
    match = i;
  }
  if (!match) {
    c.report(DiagnosticCode::UnknownColumn, origin, "unknown Trino ROW field: " + field);
    return {};
  }
  auto result = row.fields.at(*match);
  if (receiver.nullability != Nullability::NotNull && result.nullability == Nullability::NotNull)
    result.nullability = receiver.nullability;
  return result;
}

SqlType TypeInferenceEngine::trinoSubscript(const ModelStatement &query, const ModelExpression &expression, SqlType receiver) {
  const auto &index = query.expressions.at(expression.operands.at(1));
  if (receiver.arrayDimensions) {
    const auto &indexType = c.model.types.get(index.sqlType);
    if (indexType.family != TypeFamily::Integer && indexType.family != TypeFamily::Null &&
        indexType.family != TypeFamily::Unknown)
      c.report(DiagnosticCode::InvalidQueryShape, index.origin, "Trino array subscripts must have an integer type");
    --receiver.arrayDimensions;
    receiver.nullability = Nullability::Nullable;
    return receiver;
  }
  if (receiver.structured && receiver.structured->kind == StructuredTypeKind::Map) {
    auto result = receiver.structured->fields.at(1);
    result.nullability = Nullability::Nullable;
    return result;
  }
  if (receiver.structured && receiver.structured->kind == StructuredTypeKind::Row) {
    const auto &fields = receiver.structured->fields;
    const bool negative = index.kind == ExprKind::Unary && index.value == "-" && index.operands.size() == 1;
    const auto &literal = negative ? query.expressions.at(index.operands.front()) : index;
    std::uint64_t position = 0;
    const auto *end = literal.value.data() + literal.value.size();
    const auto parsed = std::from_chars(literal.value.data(), end, position);
    if (literal.kind != ExprKind::Number || parsed.ptr != end || parsed.ec != std::errc{}) {
      c.report(DiagnosticCode::InvalidQueryShape, index.origin, "Trino ROW subscripts require an integer literal");
      return {};
    }
    if (negative || !position || position > fields.size()) {
      c.report(DiagnosticCode::InvalidQueryShape, index.origin, "Trino ROW index is outside 1.." +
               std::to_string(fields.size()));
      return {};
    }
    auto result = fields.at(static_cast<std::size_t>(position - 1));
    if (receiver.nullability != Nullability::NotNull && result.nullability == Nullability::NotNull)
      result.nullability = receiver.nullability;
    return result;
  }
  if (receiver.family != TypeFamily::Unknown && receiver.family != TypeFamily::Null)
    c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "Trino subscripts require an ARRAY, MAP or ROW value");
  return {};
}

void TypeInferenceEngine::dorisCastParameters(ModelStatement &q, ExprId root, const SqlType &target, std::size_t depth) {
  if (depth > detail::dorisCollectionLimit || detail::lowCompilerStack()) return;
  tick(depth);
  auto &value = q.expressions.at(root);
  if (value.kind == ExprKind::Parameter && !value.localSymbol) {
    if (target.structured || target.arrayDimensions) {
      // The SQL client can pass serialized collection input to CAST.
      value.extraMut().castInputHint = intern(categoryType(ValueType::String));
    } else if (target.family != TypeFamily::Unknown && target.family != TypeFamily::Null) {
      auto hint = target;
      hint.nullability = Nullability::Unknown;
      value.extraMut().castInputHint = intern(std::move(hint));
    }
    return;
  }
  if ((!target.structured && !target.arrayDimensions) || value.query || value.operands.empty()) return;
  // Only descend through native constructors. A user-defined function
  // returning a row has no positional relationship to its arguments.
  std::string constructor;
  if (value.kind == ExprKind::ArrayConstructor) constructor = "ARRAY";
  else if (value.kind == ExprKind::Call && !value.routineResolved && !value.distinct && !value.extraOrEmpty().window) {
    const auto op = builtinOperator(c.model.sourceProfile(q), value.name, value.nameQuoted, value.argumentCount());
    if (!op || !isDorisGrammar(op->nativeProfile)) return;
    constructor = op->name;
  } else return;
  const auto &args = value.operands;
  if (target.arrayDimensions) {
    if (constructor != "ARRAY") return;
    auto element = target;
    --element.arrayDimensions;
    for (auto item : args) dorisCastParameters(q, item, element, depth + 1);
    return;
  }
  const auto &fields = target.structured->fields;
  if (target.structured->kind == StructuredTypeKind::Map) {
    if (constructor != "MAP" || args.size() % 2 || fields.size() != 2) return;
    for (std::size_t i = 0; i < args.size(); ++i)
      dorisCastParameters(q, args[i], fields[i % 2], depth + 1);
  } else if (target.structured->kind == StructuredTypeKind::Row) {
    if (constructor != "STRUCT" && constructor != "NAMED_STRUCT") return;
    const std::size_t stride = constructor == "STRUCT" ? 1 : 2;
    if (args.size() != fields.size() * stride) return;
    for (std::size_t i = 0; i < fields.size(); ++i)
      dorisCastParameters(q, args[(i + 1) * stride - 1], fields[i], depth + 1);
  }
}

void TypeInferenceEngine::validateSnowflakeFlatten(const ModelStatement &query) {
  for (const auto &table : query.tables) {
    tick(0);
    if (!table.snowflakeFlatten) continue;
    const auto &flatten = table.snowflakeFlatten->syntax;
    const auto &input = query.expressions.at(flatten.input);
    const auto &inputType = c.model.types.get(input.sqlType);
    if (inputType.family != TypeFamily::Unknown && inputType.family != TypeFamily::Null &&
        !inputType.structured && !inputType.arrayDimensions)
      c.report(DiagnosticCode::InvalidQueryShape, input.origin,
               "Snowflake FLATTEN INPUT requires a VARIANT, OBJECT or ARRAY value");
    if (!flatten.path) continue;
    const auto &path = query.expressions.at(flatten.path);
    const auto &pathType = c.model.types.get(path.sqlType);
    if (pathType.family != TypeFamily::Unknown && pathType.family != TypeFamily::String &&
        pathType.family != TypeFamily::Character && pathType.family != TypeFamily::VarCharacter)
      c.report(DiagnosticCode::InvalidQueryShape, path.origin,
               "Snowflake FLATTEN PATH requires a constant string expression");
  }
}

void TypeInferenceEngine::validateSqlServerXmlContextNodes(const ModelSelect &query) {
  const auto contextNode = [&](ExprId id) {
    const auto &expression = query.expressions.at(id);
    return expression.kind == ExprKind::Name &&
        c.model.types.get(expression.sqlType).flavor == sqlServerXmlContextNode;
  };
  if (std::none_of(query.tables.begin(), query.tables.end(), [](const auto &table) {
        return table.sqlServerFunction && table.sqlServerFunction->kind == SqlServerRowFunction::XmlNodes;
      }) && std::none_of(query.expressions.begin(), query.expressions.end(), [&](const auto &expression) {
        return c.model.types.get(expression.sqlType).flavor == sqlServerXmlContextNode;
      })) return;
  std::vector<bool> permitted(query.expressions.size()), materialized(query.expressions.size());
  for (const auto &table : query.tables)
    if (table.sqlServerFunction && table.sqlServerFunction->xmlReceiver) {
      const auto id = table.sqlServerFunction->xmlReceiver;
      permitted[id] = true;
      const auto &receiver = query.expressions.at(id);
      const auto &type = c.model.types.get(receiver.sqlType);
      if (sqlServerMethodOwner(type.opaqueName) != SqlServerMethodOwner::Xml &&
          (type.family != TypeFamily::Unknown || !type.opaqueName.empty()))
        c.report(DiagnosticCode::InvalidQueryShape, receiver.origin, "the nodes method requires an XML receiver");
    }
  for (const auto &parent : query.expressions) {
    tick(0);
    for (std::size_t i = 0; i < parent.operands.size(); ++i) {
      const auto id = parent.operands[i];
      if (!contextNode(id)) continue;
      if (parent.kind == ExprKind::IsNull ||
          (parent.kind == ExprKind::SqlServerTypeMethod && i == 0 && parent.value != "::"))
        permitted[id] = true;
      else
        materialized[id] = true;
    }
  }
  const auto projection = [&](ExprId id) {
    materialized[id] = true;
    const auto &expression = query.expressions[id];
    if (expression.kind != ExprKind::Star) return;
    for (const auto &table : query.tables) {
      if (!table.sqlServerFunction || table.sqlServerFunction->kind != SqlServerRowFunction::XmlNodes) continue;
      if (expression.name.empty() || expression.name.size() == 1 ||
          asciiUpper(expression.name.front()) == asciiUpper(table.alias)) {
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                 "XML nodes context columns cannot appear in a wildcard projection");
        break;
      }
    }
  };
  for (const auto &item : query.projections) projection(item.expression);
  for (const auto &item : query.returning) projection(item.expression);
  for (auto id : query.groupBy) materialized[id] = true;
  for (const auto &item : query.orderBy) materialized[item.expression] = true;
  for (ExprId id = 1; id < query.expressions.size(); ++id)
    if (contextNode(id) && (materialized[id] || !permitted[id]))
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions[id].origin,
               "an XML nodes context column can only be used by XML methods or a null test");
}

void TypeInferenceEngine::validateCubridCollectionWrites(const ModelStatement &q) {
  if (q.kind != StatementKind::Insert && q.kind != StatementKind::Update && q.kind != StatementKind::Merge) return;
  const auto check = [&](const SqlType &target, ExprId value) {
    if (!value) return;
    const auto &source = q.expressions.at(value);
    if (cubridCollectionType(target) && cubridKnownScalar(c.model.types.get(source.sqlType)))
      c.report(DiagnosticCode::InvalidQueryShape, source.origin,
               "CUBRID cannot assign this scalar value to a collection column");
  };
  const auto assigned = [&](const std::vector<Assignment> &assignments) {
    for (const auto &assignment : assignments) {
      tick(0);
      if (assignment.targets.size() == 1) {
        const auto &target = q.expressions.at(assignment.targets.front());
        check(c.model.types.get(target.sqlType), assignment.value);
      }
    }
  };
  assigned(q.assignments);
  for (const auto &conflict : q.conflicts) assigned(conflict.assignments);
  for (const auto &clause : q.mergeClauses) assigned(clause.assignments);
  if (!q.target || !q.target->definition || !q.target->definition->complete) return;

  const auto &fields = q.target->definition->columns;
  std::map<std::string_view, const SqlType *> columns;
  std::vector<const SqlType *> positional;
  for (const auto &field : fields) {
    tick(0);
    columns.emplace(field.name, field.sqlType.get());
    if (!field.hidden) positional.push_back(field.sqlType.get());
  }
  const auto inserted = [&](const std::vector<std::string> &names, const std::vector<ExprId> &values) {
    for (std::size_t index = 0; index < values.size(); ++index) {
      tick(0);
      const SqlType *target = nullptr;
      if (names.empty() && index < positional.size()) target = positional[index];
      if (index < names.size()) {
        const auto found = columns.find(names[index]);
        if (found != columns.end()) target = found->second;
      }
      if (target) check(*target, values[index]);
    }
  };
  for (const auto &row : q.rows) inserted(q.columns, row);
  for (const auto &clause : q.mergeClauses) inserted(clause.columns, clause.values);
}

} // namespace type_inference_detail
} // namespace quesail::sql::compiler
