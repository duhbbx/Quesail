#include "parser.hpp"
#include "quesail/sql/compiler/script_context.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <set>
#include <unordered_set>

namespace quesail::sql::compiler {
namespace {

// --- CUBRID helpers ---
using CubridSeqOption = SequenceOptionKind;

struct CubridDecimalInteger {
  std::string_view digits;
  bool negative = false;
};

CubridDecimalInteger cubridNormInt(std::string_view digits, bool negative = false) {
  const auto first = digits.find_first_not_of('0');
  if (first == std::string_view::npos) return {"0", false};
  return {digits.substr(first), negative};
}

std::optional<CubridDecimalInteger> cubridValueOf(const ModelStatement &query, ExprId id) {
  if (!id) return {};
  const auto &expression = query.expressions.at(id);
  if (expression.kind == ExprKind::Number &&
      expression.value.find_first_not_of("0123456789") == std::string::npos)
    return cubridNormInt(expression.value);
  if (expression.kind == ExprKind::Unary && (expression.value == "+" || expression.value == "-") &&
      expression.operands.size() == 1) {
    const auto &operand = query.expressions.at(expression.operands.front());
    if (operand.kind == ExprKind::Number && operand.value.find_first_not_of("0123456789") == std::string::npos)
      return cubridNormInt(operand.value, expression.value == "-");
  }
  return {};
}

bool cubridLess(CubridDecimalInteger a, CubridDecimalInteger b) {
  if (a.negative != b.negative) return a.negative;
  if (a.negative) std::swap(a, b);
  return a.digits.size() == b.digits.size() ? a.digits < b.digits : a.digits.size() < b.digits.size();
}

std::string cubridBoundDiff(CubridDecimalInteger minimum, CubridDecimalInteger maximum) {
  const auto width = std::max(minimum.digits.size(), maximum.digits.size());
  const auto digit = [](CubridDecimalInteger n, std::size_t position) {
    if (position >= n.digits.size()) return 0;
    const auto d = n.digits[n.digits.size() - position - 1] - '0';
    return n.negative ? -d : d;
  };
  std::string digits(width + 1, '0');
  int carry = 0;
  for (std::size_t i = 0; i < digits.size(); ++i) {
    auto value = digit(maximum, i) - digit(minimum, i) + carry;
    carry = value < 0 ? -1 : value / 10;
    if (value < 0) value += 10;
    digits[width - i] = static_cast<char>('0' + value % 10);
  }
  return digits;
}

std::string cubridCachedRange(CubridDecimalInteger count, CubridDecimalInteger increment) {
  std::uint64_t factor = 0;
  std::from_chars(count.digits.data(), count.digits.data() + count.digits.size(), factor);
  std::string digits;
  digits.reserve(increment.digits.size() + count.digits.size());
  std::uint64_t carry = 0;
  for (auto it = increment.digits.rbegin(); it != increment.digits.rend(); ++it) {
    const auto value = (*it - '0') * factor + carry;
    digits.push_back(static_cast<char>('0' + value % 10));
    carry = value / 10;
  }
  while (carry) {
    digits.push_back(static_cast<char>('0' + carry % 10));
    carry /= 10;
  }
  std::reverse(digits.begin(), digits.end());
  return digits;
}

void validateCubridSerialDeclaration(Compilation &c, const ModelStatement &statement,
                                     const ScriptContext &catalog) {
  const auto &ddl = *statement.ddl;
  const auto known = catalog.cubridSerialPresence(statement.context, ddl.name);
  const auto report = [&](SourceRange origin, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
  };
  if (statement.kind == StatementKind::Create && known == true)
    report(statement.origin, "CUBRID SERIAL already exists in this script");
  if (statement.kind != StatementKind::Create && !ddl.ifExists && known == false)
    report(statement.origin, "CUBRID SERIAL was dropped earlier in this script");
  std::array<ExprId, 5> values{};
  for (const auto &[option, expression] : ddl.sequenceOptions) {
    const auto index = static_cast<std::size_t>(option);
    if (index < values.size()) values[index] = expression;
  }
  constexpr CubridDecimalInteger cacheLimit{"2147483647", false};
  bool invalidLiteral = false;
  for (std::size_t index = 0; index < values.size(); ++index) {
    if (!values[index]) continue;
    const auto value = cubridValueOf(statement, values[index]);
    if (!value) continue;
    const auto option = static_cast<CubridSeqOption>(index);
    const bool valid = option == CubridSeqOption::Cache
                           ? !cubridLess(cacheLimit, *value)
                           : value->digits.size() <= 38 &&
                                 (option != CubridSeqOption::Increment || value->digits != "0");
    if (!valid) {
      report(statement.expressions.at(values[index]).origin,
             "CUBRID SERIAL option is outside its numeric range");
      invalidLiteral = true;
    }
  }
  if (invalidLiteral) return;
  auto start = cubridValueOf(statement, values[static_cast<std::size_t>(CubridSeqOption::Start)]);
  auto increment = cubridValueOf(statement, values[static_cast<std::size_t>(CubridSeqOption::Increment)]);
  auto minimum = cubridValueOf(statement, values[static_cast<std::size_t>(CubridSeqOption::Minimum)]);
  auto maximum = cubridValueOf(statement, values[static_cast<std::size_t>(CubridSeqOption::Maximum)]);
  const auto cache = cubridValueOf(statement, values[static_cast<std::size_t>(CubridSeqOption::Cache)]);
  constexpr std::string_view extreme = "99999999999999999999999999999999999999";
  if (statement.kind == StatementKind::Create) {
    if (!increment) increment = CubridDecimalInteger{"1"};
    if (!minimum)
      minimum = increment->negative ? CubridDecimalInteger{extreme, true}
                                    : start.value_or(CubridDecimalInteger{"1"});
    if (!maximum)
      maximum = increment->negative ? start.value_or(CubridDecimalInteger{"1", true})
                                    : CubridDecimalInteger{extreme};
  }
  if (minimum && maximum) {
    if (!cubridLess(*minimum, *maximum)) {
      report(*ddl.cubridSerial, "CUBRID SERIAL MINVALUE must be smaller than MAXVALUE");
    } else if (increment) {
      const auto width = cubridBoundDiff(*minimum, *maximum);
      if (cubridLess(cubridNormInt(width), {increment->digits, false}))
        report(*ddl.cubridSerial,
               "CUBRID SERIAL increment exceeds the distance between its bounds");
      if (cache) {
        const auto cached = cubridCachedRange(*cache, *increment);
        if (cubridNormInt(cached).digits.size() > 38 ||
            cubridLess(cubridNormInt(width), cubridNormInt(cached)))
          report(statement.expressions.at(values[static_cast<std::size_t>(CubridSeqOption::Cache)]).origin,
                 "CUBRID SERIAL cache spans more than the serial bounds permit");
      }
    }
  }
  if (start && ((minimum && cubridLess(*start, *minimum)) || (maximum && cubridLess(*maximum, *start))))
    report(statement.expressions.at(values[0]).origin,
           "CUBRID SERIAL initial value is outside its bounds");
}

template <class Predicate>
bool cubridContainsExpr(Compilation &c, const ModelStatement &query,
                        std::vector<ExprId> pending, Predicate predicate) {
  std::vector<bool> seen(query.expressions.size());
  while (!pending.empty()) {
    checkStop(c);
    const auto id = pending.back();
    pending.pop_back();
    if (!id || seen.at(id)) continue;
    seen[id] = true;
    const auto &expression = query.expressions.at(id);
    if (predicate(expression)) return true;
    pending.insert(pending.end(), expression.operands.begin(), expression.operands.end());
  }
  return false;
}

bool cubridUsesRowCounter(Compilation &c, const ModelStatement &query, ExprId root,
                          std::string_view name, std::string_view alternative = {}) {
  return root && cubridContainsExpr(c, query, {root}, [&](const ModelExpression &expression) {
    if (expression.kind != ExprKind::Call || expression.name.size() != 1) return false;
    const auto function = asciiUpper(expression.name.front());
    return function == name || function == alternative;
  });
}

// --- ksqlDB helpers ---
std::optional<std::uint64_t> ksqlPositiveInt(std::string_view raw) {
  std::uint64_t value = 0;
  const auto parsed = std::from_chars(raw.data(), raw.data() + raw.size(), value);
  if (parsed.ec != std::errc{} || parsed.ptr != raw.data() + raw.size() || value == 0) return {};
  return value;
}

constexpr std::uint64_t ksqlMillisPerUnit[]{1, 1000, 60'000, 3'600'000, 86'400'000};

std::optional<std::uint64_t> ksqlMillis(const KsqlDuration &duration) {
  const auto multiplier = ksqlMillisPerUnit[static_cast<std::size_t>(duration.unit)];
  if (duration.value > std::numeric_limits<std::int64_t>::max() / multiplier) return {};
  return duration.value * multiplier;
}

bool ksqlNativeTypeName(const BasicTypeSpec<std::vector<std::string>> &type, std::string_view name) {
  return type.name.size() == 1 && asciiUpper(type.name.front()) == name;
}

bool ksqlHeaderListType(const BasicTypeSpec<std::vector<std::string>> &type) {
  if (type.arrayDimensions != 1 || !type.structured || type.structured->kind != StructuredTypeKind::Row)
    return false;
  const auto &fields = *type.structured;
  return fields.fields.size() == 2 && fields.names.size() == 2 &&
         fields.names.front() == std::vector<std::string>{"KEY"} &&
         fields.names.back() == std::vector<std::string>{"VALUE"} &&
         (ksqlNativeTypeName(fields.fields.front(), "STRING") ||
          ksqlNativeTypeName(fields.fields.front(), "VARCHAR")) &&
         ksqlNativeTypeName(fields.fields.back(), "BYTES") &&
         !fields.fields.front().arrayDimensions && !fields.fields.back().arrayDimensions;
}

void validateKsqlSource(Compilation &c, const ModelStatement &statement, const ScriptContext &catalog) {
  const auto &ddl = *statement.ddl;
  const auto &source = *ddl.ksqlSource;
  const auto report = [&](SourceRange range, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
  };
  if (const auto definition = catalog.findTable(statement.context, ddl.name);
      definition && definition->ksqlSource) {
    if (definition->ksqlSource->kind != source.kind)
      report(source.origin, "ksqlDB object has a different source kind");
    if (statement.kind == StatementKind::Drop && source.deleteTopic && definition->ksqlSource->readOnly)
      report(source.origin, "ksqlDB SOURCE streams and tables are read-only");
  }
  if (statement.kind == StatementKind::Alter) {
    const auto target = catalog.findTable(statement.context, ddl.name);
    if (!target && catalog.tableLookupComplete(statement.context, ddl.name))
      c.report(DiagnosticCode::UnknownTable, source.origin, "ksqlDB source to alter does not exist");
    if (target && target->ksqlSource && target->ksqlSource->derived)
      report(source.origin, "ksqlDB ALTER cannot add columns to a source created by AS SELECT");
    for (const auto &action : ddl.actions) {
      if (!action.column) continue;
      const auto &name = action.column->name;
      if (name == "ROWTIME" || name == "ROWPARTITION" || name == "ROWOFFSET")
        report(action.column->origin, "ksqlDB pseudo-columns cannot be declared");
    }
  }
  if (statement.kind != StatementKind::Create) return;
  if (source.readOnly && statement.source)
    report(source.origin, "ksqlDB SOURCE objects must read their existing Kafka topic");
  const auto property = [&](std::string_view name) -> const KsqlProperty * {
    const auto found = std::find_if(source.properties.begin(), source.properties.end(),
                                    [&](const auto &item) { return item.name == name; });
    return found == source.properties.end() ? nullptr : &*found;
  };
  if (!statement.source && !property("KAFKA_TOPIC"))
    report(source.origin, "ksqlDB source definitions require KAFKA_TOPIC");
  if (const auto *topic = property("KAFKA_TOPIC");
      topic && (topic->valueKind != TokenKind::String || topic->value.empty()))
    report(topic->valueOrigin, "ksqlDB KAFKA_TOPIC requires a nonempty string");
  if (const auto *format = property("FORMAT");
      format && (property("KEY_FORMAT") || property("VALUE_FORMAT")))
    report(format->origin, "ksqlDB FORMAT cannot be combined with KEY_FORMAT or VALUE_FORMAT");
  for (const auto &item : source.properties) {
    checkStop(c);
    if (item.name != "PARTITIONS" && item.name != "REPLICAS" &&
        item.name != "KEY_SCHEMA_ID" && item.name != "VALUE_SCHEMA_ID")
      continue;
    const auto limit = item.name == "REPLICAS" ? 32767ULL : 2147483647ULL;
    const auto numeric = ksqlPositiveInt(item.value);
    if (item.valueKind != TokenKind::Number || !numeric || *numeric > limit)
      report(item.valueOrigin, "ksqlDB " + item.name + " requires a positive integer in range");
  }
  std::size_t keys = 0;
  for (const auto &column : ddl.definitions) {
    checkStop(c);
    const auto role = column.ksqlColumn ? column.ksqlColumn->role : KsqlColumnRole::Value;
    if (role == KsqlColumnRole::PrimaryKey || role == KsqlColumnRole::Key) ++keys;
    if ((role == KsqlColumnRole::PrimaryKey && source.kind != KsqlSourceKind::Table) ||
        (role == KsqlColumnRole::Key && source.kind != KsqlSourceKind::Stream))
      report(column.ksqlColumn->origin, "ksqlDB stream keys use KEY and table keys use PRIMARY KEY");
    if ((role == KsqlColumnRole::Header &&
         (!ksqlNativeTypeName(column.type, "BYTES") || column.type.arrayDimensions)) ||
        (role == KsqlColumnRole::Headers && !ksqlHeaderListType(column.type)))
      report(column.ksqlColumn->origin, "ksqlDB header column type does not match the header role");
    if (column.name == "ROWTIME" || column.name == "ROWPARTITION" || column.name == "ROWOFFSET")
      report(column.origin, "ksqlDB pseudo-columns are supplied by the source and cannot be declared");
  }
  if (!statement.source && source.kind == KsqlSourceKind::Table && !keys && !property("KEY_SCHEMA_ID"))
    report(source.origin, "ksqlDB table requires a PRIMARY KEY or a registered key schema ID");
  const auto *keyFormat = property("KEY_FORMAT");
  if (!keyFormat) keyFormat = property("FORMAT");
  if (statement.source && keyFormat && asciiUpper(keyFormat->value) != "NONE") {
    const auto &query = c.model.at(statement.source - 1);
    if (query.ext().ksqlQuery && query.ext().ksqlQuery->partition) {
      const auto &pkeys = query.ext().ksqlQuery->partition->keys;
      if (pkeys.size() == 1 && query.expressions.at(pkeys.front()).kind == ExprKind::Null)
        report(keyFormat->origin, "ksqlDB PARTITION BY NULL cannot use a key format that encodes keys");
    }
  }
  if (keyFormat && asciiUpper(keyFormat->value) == "NONE" && keys)
    report(keyFormat->origin, "ksqlDB NONE key format cannot encode declared key columns");
  const auto *timestamp = property("TIMESTAMP");
  const auto *format = property("TIMESTAMP_FORMAT");
  if (format && !timestamp)
    report(format->origin, "ksqlDB TIMESTAMP_FORMAT requires a TIMESTAMP column");
  if (timestamp && timestamp->valueKind != TokenKind::String)
    report(timestamp->valueOrigin, "ksqlDB TIMESTAMP requires a column name string");
  if (!statement.source && timestamp && timestamp->valueKind == TokenKind::String &&
      !ddl.definitions.empty()) {
    const auto found = std::find_if(ddl.definitions.begin(), ddl.definitions.end(),
                                    [&](const auto &column) { return column.name == timestamp->value; });
    if (found != ddl.definitions.end() && format &&
        !ksqlNativeTypeName(found->type, "STRING") && !ksqlNativeTypeName(found->type, "VARCHAR"))
      report(timestamp->valueOrigin, "ksqlDB TIMESTAMP_FORMAT requires a character column");
  }
}

void validateKsqlJoins(Compilation &c, const ModelStatement &query) {
  std::vector<std::optional<KsqlSourceKind>> kinds(query.relations.size());
  const auto report = [&](SourceRange range, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
  };
  for (std::size_t index = 0; index < query.relations.size(); ++index) {
    checkStop(c);
    const auto &relation = query.relations[index];
    if (!relation.left) {
      if (relation.table < query.tables.size()) {
        const auto &definition = query.tables[relation.table].definition;
        if (definition && definition->ksqlSource) kinds[index] = definition->ksqlSource->kind;
      }
      continue;
    }
    const auto &rightRelation = query.relations.at(relation.right - 1);
    const auto range = relation.ksqlJoinWindow
                           ? relation.ksqlJoinWindow->origin
                           : (rightRelation.table < query.tables.size()
                                  ? query.tables[rightRelation.table].sourceNameOrigin
                                  : query.origin);
    if (relation.condition) {
      const auto &condition = query.expressions.at(relation.condition);
      if (condition.kind != ExprKind::Binary || condition.value != "=") {
        report(condition.origin, "ksqlDB JOIN ON requires a single equality condition");
      } else if (!rightRelation.left && rightRelation.table < query.tables.size()) {
        const auto &first = query.expressions.at(condition.operands.front());
        const auto &second = query.expressions.at(condition.operands.back());
        if (first.kind == ExprKind::Name && second.kind == ExprKind::Name && first.binding &&
            second.binding && first.binding->scope == query.id && second.binding->scope == query.id &&
            ((first.binding->table == rightRelation.table) ==
             (second.binding->table == rightRelation.table)))
          report(condition.origin, "ksqlDB JOIN ON must compare the new source with a preceding source");
        const auto &definition = query.tables[rightRelation.table].definition;
        if (definition && definition->ksqlSource && definition->ksqlSource->kind == KsqlSourceKind::Table &&
            definition->primaryKey.size() == 1) {
          for (const auto id : condition.operands) {
            const auto &operand = query.expressions.at(id);
            const auto &binding = operand.binding;
            if (operand.kind == ExprKind::Name && binding && binding->scope == query.id &&
                binding->table == rightRelation.table && binding->column < definition->columns.size() &&
                definition->columns[binding->column].name != definition->primaryKey.front())
              report(operand.origin, "ksqlDB joins must use the right table's primary key");
          }
        }
      }
    }
    if (relation.ksqlJoinWindow) {
      const auto &window = *relation.ksqlJoinWindow;
      const auto before = ksqlMillis(window.before);
      const auto after = ksqlMillis(window.after);
      if (!before || !after || *before > std::numeric_limits<std::int64_t>::max() - *after)
        report(window.origin, "ksqlDB join window duration is outside its valid range");
      if (window.grace && !ksqlMillis(*window.grace))
        report(window.grace->origin, "ksqlDB join window grace period is outside its valid range");
    }
    const auto left = kinds.at(relation.left - 1), right = kinds.at(relation.right - 1);
    if (!left || !right) continue;
    if (*left == KsqlSourceKind::Stream && *right == KsqlSourceKind::Stream) {
      if (!relation.ksqlJoinWindow) report(range, "ksqlDB stream-stream joins require WITHIN");
      kinds[index] = KsqlSourceKind::Stream;
    } else {
      if (relation.ksqlJoinWindow) report(range, "ksqlDB WITHIN applies only to stream-stream joins");
      if (*left == KsqlSourceKind::Stream && *right == KsqlSourceKind::Table) {
        if (relation.join == JoinKind::Right || relation.join == JoinKind::Full)
          report(range, "ksqlDB stream-table joins require INNER or LEFT JOIN");
        kinds[index] = KsqlSourceKind::Stream;
      } else if (*left == KsqlSourceKind::Table && *right == KsqlSourceKind::Table) {
        kinds[index] = KsqlSourceKind::Table;
        const auto &leftRelation = query.relations.at(relation.left - 1);
        if (relation.join == JoinKind::Full && relation.condition && !leftRelation.left) {
          const auto &definition = query.tables.at(leftRelation.table).definition;
          const auto &condition = query.expressions.at(relation.condition);
          if (definition && definition->primaryKey.size() == 1 && condition.kind == ExprKind::Binary &&
              condition.value == "=") {
            for (const auto id : condition.operands) {
              const auto &operand = query.expressions.at(id);
              const auto &binding = operand.binding;
              if (operand.kind == ExprKind::Name && binding && binding->scope == query.id &&
                  binding->table == leftRelation.table && binding->column < definition->columns.size() &&
                  definition->columns[binding->column].name != definition->primaryKey.front())
                report(operand.origin, "ksqlDB foreign-key table joins do not support FULL OUTER JOIN");
            }
          }
        }
      } else {
        report(range, "ksqlDB stream-table joins require the stream on the left");
      }
    }
  }
}

// --- SQL Anywhere helpers ---
constexpr auto kSqlAnywhereMaxLimit = std::numeric_limits<std::int64_t>::max();
constexpr auto kSqlAnywhereMinLimit = std::numeric_limits<std::int64_t>::min();

std::optional<std::int64_t> sqlAnywhereParseInt(std::string_view text) {
  std::int64_t value = 0;
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
  if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return {};
  return value;
}

std::optional<std::int64_t> sqlAnywhereEvalArith(std::string_view op, std::int64_t a, std::int64_t b) {
  if (op == "+") {
    if ((b > 0 && a > kSqlAnywhereMaxLimit - b) || (b < 0 && a < kSqlAnywhereMinLimit - b)) return {};
    return a + b;
  }
  if (op == "-") {
    if ((b > 0 && a < kSqlAnywhereMinLimit + b) || (b < 0 && a > kSqlAnywhereMaxLimit + b)) return {};
    return a - b;
  }
  if (a > 0) {
    if ((b > 0 && a > kSqlAnywhereMaxLimit / b) || (b < 0 && b < kSqlAnywhereMinLimit / a)) return {};
  } else if (a < 0) {
    if ((b > 0 && a < kSqlAnywhereMinLimit / b) || (b < 0 && a < kSqlAnywhereMaxLimit / b)) return {};
  }
  return a * b;
}

void checkSqlAnywherePagination(Compilation &c, const ModelStatement &query,
                                const ScriptContext &catalog) {
  const auto count = query.limit;
  const auto start = query.ext().sqlAnywhereStartAt;
  const auto offset = start ? ExprId{} : query.offset;
  if (!count && !start && !offset) return;
  const auto &expressions = query.expressions;
  const auto report = [&](ExprId id, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, expressions.at(id).origin, std::move(message));
  };
  std::vector<bool> visited(expressions.size());
  std::vector<ExprId> pending{count, start, offset};
  while (!pending.empty()) {
    checkStop(c);
    const auto id = pending.back();
    pending.pop_back();
    if (!id || visited.at(id)) continue;
    visited[id] = true;
    const auto &value = expressions[id];
    if (value.kind == ExprKind::Unary) continue;
    pending.insert(pending.end(), value.operands.begin(), value.operands.end());
  }
  std::vector<std::optional<std::int64_t>> constants(expressions.size());
  for (ExprId id = 1; id < expressions.size(); ++id) {
    if ((id & 255u) == 0) checkStop(c);
    if (!visited[id]) continue;
    const auto &value = expressions[id];
    if (value.kind == ExprKind::Variable) {
      if (!value.localSymbol && catalog.sqlAnywhereVariableWasDropped(query.context, value.name))
        report(id, "SQL Anywhere pagination references a variable dropped earlier in this script");
      else if (value.type != ValueType::Integer && value.type != ValueType::Unknown)
        report(id, "SQL Anywhere pagination requires an integer variable");
      continue;
    }
    if (value.kind == ExprKind::Parameter) continue;
    if (value.kind == ExprKind::Number) {
      constants[id] = sqlAnywhereParseInt(value.value);
    } else if (value.kind == ExprKind::Unary) {
      const auto &magnitude = expressions.at(value.operands.front()).value;
      constants[id] =
          value.value == "-" ? sqlAnywhereParseInt("-" + magnitude) : sqlAnywhereParseInt(magnitude);
    } else {
      const auto &left = constants.at(value.operands.front());
      const auto &right = constants.at(value.operands.back());
      if (!left || !right) continue;
      constants[id] = sqlAnywhereEvalArith(value.value, *left, *right);
    }
    if (!constants[id]) report(id, "SQL Anywhere row limit exceeds the signed 64-bit range");
  }
  if (constants[count] && *constants[count] < 0)
    report(count, "SQL Anywhere row count cannot be negative");
  if (constants[start] && *constants[start] < 1)
    report(start, "SQL Anywhere START AT uses positions starting at one");
  if (constants[offset] && *constants[offset] < 0)
    report(offset, "SQL Anywhere OFFSET cannot be negative");
  const auto writtenOffset =
      start ? constants[start] : (offset ? constants[offset] : std::optional<std::int64_t>{0});
  if (constants[count] && writtenOffset && *writtenOffset >= (start ? 1 : 0) && *constants[count] >= 0 &&
      *constants[count] >= kSqlAnywhereMaxLimit - (*writtenOffset - (start ? 1 : 0)))
    report(count, "SQL Anywhere row count and offset exceed the supported combined range");
}

// --- VoltDB helpers ---
bool voltPositiveInt32(std::uint64_t value) { return value > 0 && value <= 2'147'483'647; }

void validateVoltPartition(Compilation &c, const TableDefinition &table, const std::string &column,
                           SourceRange range) {
  const auto found = std::find_if(table.columns.begin(), table.columns.end(),
                                  [&](const auto &candidate) { return candidate.name == column; });
  if (found == table.columns.end()) {
    if (table.complete)
      c.report(DiagnosticCode::UnknownColumn, range, "VoltDB partition column does not exist: " + column);
    return;
  }
  if (!found->nonNullKnown && table.voltDb)
    c.report(DiagnosticCode::InvalidQueryShape, range, "VoltDB partition column must be declared NOT NULL");
  if (found->sqlType) {
    const auto &type = *found->sqlType;
    if (type.arrayDimensions ||
        (type.family != TypeFamily::Unknown && type.family != TypeFamily::Integer &&
         type.family != TypeFamily::VarCharacter && type.family != TypeFamily::String &&
         type.family != TypeFamily::VarBinary && type.family != TypeFamily::Bytes))
      c.report(DiagnosticCode::InvalidQueryShape, range,
               "VoltDB partition column must be integral, VARCHAR, or VARBINARY");
  }
  if (!table.voltDb) return;
  for (const auto &unique : table.voltDb->keys) {
    checkStop(c);
    const auto includesPartition =
        std::find(unique.columns.begin(), unique.columns.end(), column) != unique.columns.end();
    if (unique.assumed && includesPartition)
      c.report(DiagnosticCode::InvalidQueryShape, range,
               "VoltDB ASSUMEUNIQUE must exclude the partition column");
    if (!unique.assumed && !includesPartition)
      c.report(DiagnosticCode::InvalidQueryShape, range,
               "VoltDB unique keys must include the partition column");
  }
}

void validateVoltStatement(Compilation &c, const ModelStatement &statement,
                           const ScriptContext &catalog) {
  if (statement.kind == StatementKind::Select)
    for (const auto &source : statement.tables) {
      if (source.pseudo || !source.definition || !source.definition->voltDb ||
          !source.definition->voltDb->stream)
        continue;
      c.report(DiagnosticCode::InvalidQueryShape, source.sourceNameOrigin,
               "VoltDB streams cannot be read by SQL queries");
    }
  if (statement.target && statement.target->definition && statement.target->definition->voltDb &&
      statement.target->definition->voltDb->stream && statement.kind != StatementKind::Insert)
    c.report(DiagnosticCode::InvalidQueryShape, statement.target->sourceNameOrigin,
             "VoltDB streams only accept INSERT");
  if (!statement.ddl || !statement.ddl->voltDbTable) return;
  const auto &ddl = *statement.ddl;
  const auto &spec = *ddl.voltDbTable;
  const auto report = [&](SourceRange range, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
  };
  const auto relation = catalog.findTable(statement.context, ddl.name);
  if (statement.kind == StatementKind::Drop) {
    if (relation && relation->voltDb && relation->voltDb->stream != spec.stream)
      report(spec.origin, "VoltDB DROP STREAM and DROP TABLE target different objects");
    return;
  }
  if (statement.kind == StatementKind::Alter) {
    if (!relation && catalog.tableLookupComplete(statement.context, ddl.name))
      c.report(DiagnosticCode::UnknownTable, spec.origin, "VoltDB table does not exist");
    if (relation && relation->voltDb) {
      const auto &definition = *relation->voltDb;
      if (definition.stream) report(spec.origin, "VoltDB table changes require a table, not a stream");
      if (spec.ttl && definition.ttlPresent == true)
        report(spec.origin, "VoltDB table already has a TTL policy");
      if (spec.dropTtl && definition.ttlPresent == false)
        report(spec.origin, "VoltDB table does not have a TTL policy");
    }
    if (relation && spec.partition)
      validateVoltPartition(c, *relation, *spec.partition, spec.partitionOrigin.value_or(spec.origin));
  }
  if (spec.ttl && (spec.ttl->value > 2'147'483'647 ||
                   (spec.ttl->batchSize && !voltPositiveInt32(*spec.ttl->batchSize)) ||
                   (spec.ttl->maxFrequency && !voltPositiveInt32(*spec.ttl->maxFrequency))))
    report(spec.ttl->origin,
           "VoltDB TTL requires a nonnegative 32-bit value, batch size and frequency must be positive");
  const TableDefinition *table = relation ? &*relation : nullptr;
  TableDefinition declared;
  if (statement.kind == StatementKind::Create) {
    declared.voltDb = std::make_shared<VoltDbCatalog>();
    for (const auto &column : ddl.definitions)
      declared.columns.push_back(declaredColumn(column, Dialect::VoltDb));
    table = &declared;
  }
  if (!table) return;
  if (statement.kind == StatementKind::Create && spec.partition)
    validateVoltPartition(c, *table, *spec.partition, spec.partitionOrigin.value_or(spec.origin));
  if (spec.ttl) {
    const auto &ttl = *spec.ttl;
    const auto column = std::find_if(table->columns.begin(), table->columns.end(),
                                     [&](const auto &item) { return item.name == ttl.column; });
    if (column == table->columns.end()) {
      if (table->complete)
        c.report(DiagnosticCode::UnknownColumn, ttl.origin,
                 "VoltDB TTL column does not exist: " + ttl.column);
    } else {
      const auto &product = c.options.nativeProductVersion;
      const bool legacyIntegers = product && product->major == 10 && product->minor == 1;
      const auto type = column->sqlType ? column->sqlType->family : TypeFamily::Unknown;
      const bool temporal = type == TypeFamily::Unknown || type == TypeFamily::Timestamp ||
                            (legacyIntegers && type == TypeFamily::Integer);
      if (!temporal || (table->voltDb && !column->nonNullKnown))
        report(ttl.origin, legacyIntegers ? "VoltDB 10.1 TTL requires a NOT NULL timestamp or integer"
                                          : "VoltDB TTL requires a NOT NULL TIMESTAMP");
    }
  }
  if (spec.route) {
    const auto check = [&](const auto &columns) {
      std::set<std::string> seen;
      for (const auto &name : columns) {
        checkStop(c);
        if (!seen.insert(name).second)
          report(spec.route->origin, "duplicate VoltDB topic mapping column: " + name);
        if (table->complete && std::none_of(table->columns.begin(), table->columns.end(),
                                            [&](const auto &col) { return col.name == name; }))
          c.report(DiagnosticCode::UnknownColumn, spec.route->origin,
                   "VoltDB topic mapping column does not exist: " + name);
      }
    };
    check(spec.route->key);
    check(spec.route->value);
  }
}

} // namespace

void validateCubrid(Compilation &c, QueryId root, const ScriptContext &catalog) {
  const auto &statement = c.model.at(root - 1);
  if (statement.ddl && statement.ddl->cubridSerial)
    validateCubridSerialDeclaration(c, statement, catalog);
  for (std::size_t i = root - 1; i < c.model.queries.size(); ++i) {
    checkStop(c);
    const auto &query = c.model.at(i);
    std::vector<ExprId> limitExpressions;
    if (query.limit) limitExpressions.push_back(query.limit);
    if (query.offset) limitExpressions.push_back(query.offset);
    if (query.ext().cubridIndexHints) {
      const auto &hints = *query.ext().cubridIndexHints;
      for (const auto &hint : hints.indexes) {
        checkStop(c);
        if (hints.mode == CubridIndexMode::AllExcept &&
            (hint.disposition == CubridIndexDisposition::Force ||
             hint.disposition == CubridIndexDisposition::Ignore))
          c.report(DiagnosticCode::InvalidQueryShape, hint.origin,
                   "CUBRID ALL EXCEPT cannot force or ignore an individual index");
        if (hint.keyLimit.count &&
            (hint.disposition == CubridIndexDisposition::NoTableIndex ||
             (hint.disposition == CubridIndexDisposition::Ignore && !hint.keyLimit.offset)))
          c.report(DiagnosticCode::InvalidQueryShape, hint.origin,
                   "CUBRID KEYLIMIT is unavailable for this index hint");
        if (hint.keyLimit.count) limitExpressions.push_back(hint.keyLimit.count);
        if (hint.keyLimit.offset) limitExpressions.push_back(hint.keyLimit.offset);
      }
    }
    if (!limitExpressions.empty())
      cubridContainsExpr(c, query, std::move(limitExpressions), [&](const ModelExpression &expression) {
        if (expression.kind == ExprKind::Binary && expression.value == "/" &&
            expression.operands.size() == 2) {
          const auto divisor = expression.operands[1];
          if (const auto number = cubridValueOf(query, divisor); number && number->digits == "0")
            c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(divisor).origin,
                     "CUBRID LIMIT or KEYLIMIT divides by zero");
        }
        return false;
      });
    if (query.limit && query.kind == StatementKind::Select && !query.setOperation && query.tables.empty())
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(query.limit).origin,
               "CUBRID LIMIT requires a table source");
    if (query.limit && cubridUsesRowCounter(c, query, query.where, "ROWNUM", "INST_NUM"))
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(query.where).origin,
               "CUBRID LIMIT conflicts with ROWNUM or INST_NUM in WHERE");
    if (query.limit && cubridUsesRowCounter(c, query, query.having, "GROUPBY_NUM"))
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(query.having).origin,
               "CUBRID LIMIT conflicts with GROUPBY_NUM in HAVING");
    if (query.ext().cubridOrderFilter) {
      const auto &filter = query.expressions.at(query.ext().cubridOrderFilter);
      if (cubridContainsExpr(c, query, {query.ext().cubridOrderFilter},
                             [](const auto &node) { return node.query != 0; }))
        c.report(DiagnosticCode::InvalidQueryShape, filter.origin,
                 "CUBRID ORDER BY FOR cannot contain a subquery");
      if (query.limit && (query.kind != StatementKind::Update || !query.where) &&
          cubridUsesRowCounter(c, query, query.ext().cubridOrderFilter, "ORDERBY_NUM"))
        c.report(DiagnosticCode::InvalidQueryShape, filter.origin,
                 "CUBRID LIMIT conflicts with ORDERBY_NUM in ORDER BY FOR");
    }
    if (!query.rowLocks.empty()) {
      const auto features =
          inspectQueryFeatures(query, c.dialect, c.options.limits.nodes, c.options.shouldStop);
      if (i != root - 1 || query.distinct || !query.groupBy.empty() || !query.groupingSets.empty() ||
          (features && features->aggregate))
        c.report(DiagnosticCode::InvalidQueryShape, query.rowLocks.front().origin,
                 "CUBRID FOR UPDATE requires an outer query without DISTINCT, grouping or aggregates");
    }
    for (const auto &expression : query.expressions) {
      if (expression.kind != ExprKind::SequenceValue) continue;
      if (!expression.operands.empty()) {
        const auto count = expression.operands.front();
        if (const auto number = cubridValueOf(query, count);
            number && (number->negative || number->digits == "0"))
          c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(count).origin,
                   "CUBRID SERIAL_NEXT_VALUE requires a positive count");
      }
      if (catalog.cubridSerialPresence(query.context, expression.name) == false)
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                 "CUBRID SERIAL was dropped earlier in this script");
    }
  }
}

void validateKsqlDb(Compilation &c, QueryId root, const ScriptContext &catalog) {
  const auto &statement = c.model.at(root - 1);
  if (statement.ddl && statement.ddl->ksqlSource) validateKsqlSource(c, statement, catalog);
  if (statement.kind == StatementKind::Insert && statement.target) {
    const auto &table = *statement.target;
    if (table.definition && table.definition->ksqlSource && table.definition->ksqlSource->readOnly)
      c.report(DiagnosticCode::InvalidQueryShape, table.sourceNameOrigin,
               "ksqlDB SOURCE objects cannot receive INSERT");
  }
  for (std::size_t i = root - 1; i < c.model.queries.size(); ++i) {
    checkStop(c);
    const auto &query = c.model.at(i);
    if (query.kind != StatementKind::Select) continue;
    const auto report = [&](SourceRange range, std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
    };
    for (const auto &table : query.tables) {
      if (table.query || table.name.size() != 1)
        report(table.sourceNameOrigin, "ksqlDB FROM requires an unqualified Kafka source name");
    }
    validateKsqlJoins(c, query);
    if (!query.ext().ksqlQuery) continue;
    const auto &stream = *query.ext().ksqlQuery;
    if (stream.partition && stream.partition->keys.empty())
      report(stream.partition->origin, "ksqlDB PARTITION BY requires at least one expression");
    if (stream.emission == KsqlEmitMode::Final && !stream.window)
      report(stream.emitOrigin, "ksqlDB EMIT FINAL requires a windowed aggregate");
    if (!stream.window) continue;
    const auto &window = *stream.window;
    if (query.groupBy.empty()) {
      report(window.origin, "ksqlDB windowed queries require GROUP BY");
    } else if (const auto features = inspectQueryFeatures(
                   query, c.dialect, std::min<std::size_t>(c.options.limits.nodes, 250000) * 4,
                   c.options.shouldStop);
               features && !features->aggregate && !features->uncertainRoutine) {
      report(window.origin, "ksqlDB windowed queries require an aggregate");
    }
    const auto size = ksqlMillis(window.size);
    const auto advance =
        window.advance ? ksqlMillis(*window.advance) : std::optional<std::uint64_t>{};
    const auto retention =
        window.retention ? ksqlMillis(*window.retention) : std::optional<std::uint64_t>{};
    const auto grace = window.grace ? ksqlMillis(*window.grace) : std::optional<std::uint64_t>{};
    if (!size || !*size)
      report(window.size.origin, "ksqlDB window size requires positive milliseconds in range");
    if (window.advance && (!advance || !*advance || (size && *advance > *size)))
      report(window.advance->origin,
             "ksqlDB hopping advance must be positive and at most the window size");
    if (window.retention && (!retention || !*retention))
      report(window.retention->origin, "ksqlDB window retention is outside its valid range");
    if (window.grace && !grace)
      report(window.grace->origin, "ksqlDB grace period is outside its valid range");
    if (size && retention && (*retention < *size || (grace && *grace > *retention - *size)))
      report(window.retention->origin,
             "ksqlDB retention cannot be shorter than window size plus grace period");
  }
}

void validateNetezza(Compilation &c, const ModelStatement &statement, const ScriptContext &catalog) {
  if (const auto *maintenance =
          statement.ext<BasicNetezzaMaintenance<std::vector<std::string>, std::string>>()) {
    const auto &command = *maintenance;
    if (command.table.empty()) return;
    const auto table = catalog.findTable(statement.context, command.table);
    if (!table) {
      if (catalog.tableLookupComplete(statement.context, command.table))
        c.report(DiagnosticCode::UnknownTable, command.origin,
                 "Netezza maintenance table does not exist");
      return;
    }
    if (table->kindKnown && table->kind != ObjectKind::Table)
      c.report(DiagnosticCode::InvalidQueryShape, command.origin,
               "Netezza maintenance requires a base table");
    std::set<std::string> seen;
    for (const auto &column : command.columns) {
      checkStop(c);
      if (!seen.insert(column).second)
        c.report(DiagnosticCode::InvalidQueryShape, command.origin,
                 "duplicate Netezza statistics column: " + column);
      else if (table->complete &&
               std::none_of(table->columns.begin(), table->columns.end(), [&](const auto &cand) {
                 return catalog.columnNameEquals(cand.name, column);
               }))
        c.report(DiagnosticCode::UnknownColumn, command.origin,
                 "unknown Netezza statistics column: " + column);
    }
  }
  if (statement.kind == StatementKind::Update && statement.target && statement.target->definition) {
    const auto &keys = statement.target->definition->netezzaDistribution;
    if (keys.empty()) return;
    for (const auto &assignment : statement.assignments) {
      for (const auto id : assignment.targets) {
        checkStop(c);
        const auto &target = statement.expressions.at(id);
        if (!target.name.empty() &&
            std::find(keys.begin(), keys.end(), target.name.back()) != keys.end())
          c.report(DiagnosticCode::InvalidQueryShape, target.origin,
                   "Netezza cannot update a column used as a distribution key");
      }
    }
  }
}

void validateSqlAnywhere(Compilation &c, QueryId root, const ScriptContext &catalog) {
  for (std::size_t i = root - 1; i < c.model.queries.size(); ++i) {
    checkStop(c);
    const auto &query = c.model.at(i);
    checkSqlAnywherePagination(c, query, catalog);
    if (!query.ddl) continue;
    const bool localTemporary =
        query.ddl->sqlAnywhereTemporaryTable && query.ddl->sqlAnywhereTemporaryTable->local();
    const auto checkConstraint = [&](const auto &constraint) {
      if (localTemporary && constraint.kind == ConstraintKind::ForeignKey)
        c.report(DiagnosticCode::InvalidQueryShape, constraint.origin,
                 "SQL Anywhere local temporary tables do not support foreign keys");
    };
    const auto checkNumbering = [&](const auto &column) {
      if (!column.sqlAnywhereNumbering) return;
      const auto &numbering = *column.sqlAnywhereNumbering;
      const auto type =
          resolveDeclaredType(column.type, c.model.sourceProfile(), TypeUse::Declaration);
      if (type.type.family != TypeFamily::Unknown && type.type.family != TypeFamily::Integer &&
          type.type.family != TypeFamily::Decimal)
        c.report(DiagnosticCode::InvalidQueryShape, numbering.origin,
                 "SQL Anywhere automatic numbering requires an integer or exact numeric column");
      if (numbering.partitionSize == 0)
        c.report(DiagnosticCode::InvalidQueryShape, numbering.origin,
                 "SQL Anywhere GLOBAL AUTOINCREMENT partition size must be positive");
      if (column.defaultValue)
        c.report(DiagnosticCode::InvalidQueryShape, numbering.origin,
                 "SQL Anywhere automatic numbering cannot be combined with another DEFAULT");
    };
    for (const auto &constraint : query.ddl->constraints) checkConstraint(constraint);
    for (const auto &column : query.ddl->definitions) {
      checkNumbering(column);
      for (const auto &constraint : column.constraints) checkConstraint(constraint);
    }
    for (const auto &action : query.ddl->actions)
      if (action.column) checkNumbering(*action.column);
  }
}

void validateVoltDb(Compilation &c, QueryId root, const ScriptContext &catalog) {
  for (std::size_t i = root - 1; i < c.model.queries.size(); ++i) {
    checkStop(c);
    validateVoltStatement(c, c.model.at(i), catalog);
  }
}

bool resolveDamengBuiltinRelation(const std::vector<std::string> &name,
                                  std::optional<TableDefinition> &out) {
  if (name.empty() || name.size() > 2) return false;
  if (name.size() == 1 && name.front() == "DUAL") {
    // DM8 exposes DUAL as an unqualified system synonym. A visible
    // catalog entry can shadow it, and SYS.DUAL is a different name.
    out.emplace();
    out->name = "DUAL";
    out->columns.push_back({"DUMMY", ValueType::String});
    return true;
  }
  if (name.size() == 2 && name.front() != "SYS") return false;
  const auto &obj = name.back();
  const auto hasPrefix = [&](std::string_view prefix) {
    return obj.size() > prefix.size() && obj.compare(0, prefix.size(), prefix) == 0;
  };
  static const std::unordered_set<std::string> known{
      "DICT", "DICTIONARY", "DICT_COLUMNS", "SESSION_ROLES", "SESSION_PRIVS",
      "ROLE_SYS_PRIVS", "ROLE_TAB_PRIVS", "ROLE_ROLE_PRIVS",
      "NLS_DATABASE_PARAMETERS", "NLS_INSTANCE_PARAMETERS", "NLS_SESSION_PARAMETERS",
      "DATABASE_PROPERTIES", "GLOBAL_NAME", "PRODUCT_COMPONENT_VERSION",
      "TAB", "CAT", "COLS", "IND", "OBJ", "SEQ", "SYN", "TABS", "SYSDUAL",
      "SYSOBJECTS", "SYSCOLUMNS", "SYSINDEXES", "SYSCONS", "SYSTEXTS", "SYSVIEWS",
      "SYSTABLES", "SYSSCHEMAS", "SYSUSERS", "SYSGRANTS", "SYSAUDIT", "SYSAUDITRULES",
      "SYSSTATS", "SYSPACKAGES", "SYSSYNONYMS", "SYSLINKS", "SYSJOBS",
      "SYSJOBSCHEDULES", "SYSJOBSTEPS", "SYSJOBHISTORIES", "SYSCONTEXT",
      "SYSCONTEXTINDEXES", "SYSCONTEXTS", "SYSOBJINFOS", "SYSACCHISTORIES",
      "SYSMACOBJECTS", "SYSMACPOLICIES"};
  if (!(hasPrefix("V$") || hasPrefix("GV$") || hasPrefix("VSYS") ||
        hasPrefix("DBA_") || hasPrefix("ALL_") || hasPrefix("USER_") ||
        hasPrefix("CDB_") || known.count(obj)))
    return false;
  out.emplace();
  out->schema = "SYS";
  out->name = obj;
  out->kind = ObjectKind::View;
  out->complete = false;
  out->arityKnown = false;
  return true;
}

} // namespace quesail::sql::compiler
