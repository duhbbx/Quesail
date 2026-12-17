#include "type_inference_internal.hpp"

namespace quesail::sql::compiler {
using namespace type_inference_detail;

ColumnDefinition declaredColumn(const BasicColumnSpec<std::string,std::vector<std::string>> &syntax,Dialect dialect) {
  return declaredColumn(syntax, DialectProfile{dialect});
}
ColumnDefinition declaredColumn(const BasicColumnSpec<std::string,std::vector<std::string>> &syntax, DialectProfile profile) {
  const auto dialect = profile.dialect;
  ColumnDefinition column;column.name=syntax.name;
  column.sqlServerComputed = dialect == Dialect::SQLServer && syntax.generated != 0;
  column.cqlStatic = syntax.cqlStatic;
  column.cnosDbRole = syntax.cnosDbRole;
  column.db2iSystemColumn = syntax.db2iSystemColumn;
  if (profile.extension == SqlExtension::MySqlNdb) {
    column.mysqlNdbBit = !syntax.type.name.empty() && asciiUpper(syntax.type.name.back()) == "BIT";
    column.mysqlNdbVirtual = syntax.generated && !syntax.stored;
    column.mysqlNdbExplicitDisk = syntax.mysqlNdbStorage && syntax.mysqlNdbStorage->medium == MySqlNdbStorageMedium::Disk;
  }
  if (hasFeatureGrammar(profile, SqlFeature::MySqlGeneratedColumns)) {
    if (syntax.generated)
      column.mysqlGenerated = syntax.stored ? MySqlGeneratedStorage::Stored : MySqlGeneratedStorage::Virtual;
    column.mysqlAutoIncrement = syntax.identity == IdentityKind::AutoIncrement;
  }
  column.hidden = syntax.visibility && !syntax.visibility->visible;
  if (dialect == Dialect::Flink)
    column.writable = !syntax.generated && !(syntax.flinkMetadata && syntax.flinkMetadata->virtualColumn);
  if (dialect == Dialect::H2) column.writable = !syntax.generated;
  if (dialect == Dialect::Derby) {
    column.derbyGeneratedExpression = syntax.generated != 0;
    column.derbyIdentityAlways = syntax.identity == IdentityKind::GeneratedAlways;
  }
  if (dialect == Dialect::PostgreSQL) {
    column.postgresModifiersKnown = profile.extension == SqlExtension::None;
    column.postgresGenerated = PostgresGeneratedStorage::Ordinary;
    if (syntax.generated) {
      column.postgresGenerated = syntax.stored ? PostgresGeneratedStorage::Stored : PostgresGeneratedStorage::Virtual;
      if (profile.extension == SqlExtension::SpannerPostgres) column.writable = false;
    }
  }
  column.type=syntax.type.arrayDimensions?ValueType::Unknown:typeCategory(syntax.type.name,dialect);
  auto type=resolveDeclaredType(syntax.type, profile).type;
  if (syntax.hsqlDbBoundary) {
    column.hsqlDbBoundary = syntax.hsqlDbBoundary->role;
    type.family = TypeFamily::Timestamp;
    type.timeZone = TimeZoneKind::With;
    type.precision = 6;
  }
  if (profile.extension == SqlExtension::AuroraDsql && type.family == TypeFamily::Decimal &&
      syntax.type.arguments.empty() && !type.arrayDimensions) {
    type.precision = 18;
    type.scale = 6;
  }
  if (profile.extension == SqlExtension::Vastbase || profile.extension == SqlExtension::SapAse ||
      profile.extension == SqlExtension::Yellowbrick || profile.extension == SqlExtension::Babelfish ||
      profile.extension == SqlExtension::SapIq || profile.extension == SqlExtension::Dameng || dialect == Dialect::H2)
    column.type = valueCategory(type);
  if (profile.extension == SqlExtension::Babelfish && type.flavor == "rowversion") column.writable = false;
  if (type.flavor == "spanner-commit-timestamp") column.type = valueCategory(type);
  type.nullability=syntax.nullable?(*syntax.nullable?Nullability::Nullable:Nullability::NotNull):
      dialect==Dialect::SQLServer?Nullability::Unknown:Nullability::Nullable;
  column.nonNullKnown=syntax.nullable && !*syntax.nullable;
  if (syntax.auroraDsqlIdentity) {
    column.nonNullKnown = true;
    type.nullability = Nullability::NotNull;
  }
  for(const auto &key:syntax.constraints)if(key.kind==ConstraintKind::PrimaryKey &&
      dialect != Dialect::Netezza && profile.extension != SqlExtension::Spanner) {
    const bool sqliteInteger=dialect==Dialect::SQLite && syntax.type.name.size()==1 && asciiUpper(syntax.type.name[0])=="INTEGER" && syntax.type.arguments.empty() &&
      (syntax.type.nameQuoted.empty() || !syntax.type.nameQuoted[0]);
    if(key.deferrable!=true && (dialect!=Dialect::SQLite || sqliteInteger))type.nullability=Nullability::NotNull;
    else if(dialect!=Dialect::SQLite && !column.nonNullKnown)type.nullability=Nullability::Unknown;
  }
  type.collation=syntax.collation;type.characterSet=syntax.characterSet;
  column.sqlType=std::make_shared<const SqlType>(std::move(type));return column;
}

namespace type_inference_detail {
std::optional<PgTypeCategory> knownPgCategory(const SqlType &type) {
  if (type.arrayDimensions || !type.opaqueName.empty() ||
      type.flavor == "untyped-string-literal")
    return {};
  switch (type.family) {
  case TypeFamily::Integer: case TypeFamily::Numeric: case TypeFamily::Decimal: case TypeFamily::Floating:
    return PgTypeCategory::Numeric;
  case TypeFamily::String: case TypeFamily::Character: case TypeFamily::VarCharacter:
    return PgTypeCategory::Text;
  case TypeFamily::Boolean: return PgTypeCategory::Boolean;
  case TypeFamily::Bytes: case TypeFamily::Binary: case TypeFamily::VarBinary:
    return PgTypeCategory::Bytes;
  case TypeFamily::Date: case TypeFamily::Time: case TypeFamily::Timestamp:
    return PgTypeCategory::DateTime;
  case TypeFamily::Interval: return PgTypeCategory::Interval;
  case TypeFamily::Null: case TypeFamily::Unknown: return {};
  }
  return {};
}
Nullability combined(const std::vector<SqlType> &types) {
  bool unknown=false;
  for(const auto &type:types) {
    if(type.nullability==Nullability::Nullable)return Nullability::Nullable;
    unknown |= type.nullability==Nullability::Unknown;
  }
  return unknown?Nullability::Unknown:Nullability::NotNull;
}
// Conservative common facts, not a substitute for each dialect's full overload
// and coercion rules. Incompatible/unknown attributes are explicitly forgotten.
SqlType common(const std::vector<SqlType> &types) {
  SqlType result;bool initialized=false;
  for(auto type:types) {
    if(type.family==TypeFamily::Null && !type.arrayDimensions)continue;
    type.nullability=Nullability::Unknown;
    if(!initialized){result=std::move(type);initialized=true;continue;}
    if(result==type)continue;
    if(result.family!=type.family || result.arrayDimensions!=type.arrayDimensions ||
       result.sqliteAffinity!=type.sqliteAffinity || result.opaqueName!=type.opaqueName ||
       result.opaqueArguments!=type.opaqueArguments || result.opaqueModifiers!=type.opaqueModifiers ||
       result.flavor!=type.flavor ||
       (result.structured != type.structured &&
        (!result.structured || !type.structured || result.structured->identity() != type.structured->identity())))return {};
    if(result.intervalLeading!=type.intervalLeading || result.intervalTrailing!=type.intervalTrailing || result.intervalUnit!=type.intervalUnit || result.intervalLeadingPrecision!=type.intervalLeadingPrecision) {
      result.intervalLeading=IntervalField::None;result.intervalTrailing=IntervalField::None;result.intervalUnit=IntervalUnit::None;
      result.intervalLeadingPrecision.reset();if(result.family==TypeFamily::Interval)result.precision.reset();
    }
    if(result.precision!=type.precision)result.precision.reset();
    if(result.scale!=type.scale)result.scale.reset();
    if(result.bits!=type.bits)result.bits.reset();
    if(result.length!=type.length)result.length.reset();
    if(result.lengthUnit!=type.lengthUnit){result.lengthUnit=LengthUnit::Unknown;result.length.reset();}
    if(result.unsignedInteger!=type.unsignedInteger)result.unsignedInteger.reset();
    if(result.nationalCharacter!=type.nationalCharacter)result.nationalCharacter.reset();
    if(result.timeZone!=type.timeZone)result.timeZone=TimeZoneKind::Unknown;
    if(result.characterSet!=type.characterSet)result.characterSet.clear();
    if(result.collation!=type.collation)result.collation.clear();
  }
  if(!initialized)result.family=types.empty()?TypeFamily::Unknown:TypeFamily::Null;
  result.nullability=types.empty()?Nullability::Unknown:combined(types);return result;
}
bool cubridCollectionType(const SqlType &type) {
  return type.structured && isCubridCollection(type.structured->kind) && !type.arrayDimensions;
}

bool cubridKnownScalar(const SqlType &type) {
  return !type.structured && !type.arrayDimensions &&
      type.family != TypeFamily::Unknown && type.family != TypeFamily::Null;
}

SqlType cubridCollectionResult(StructuredTypeKind kind, const std::vector<SqlType> &elements,
                               Nullability nullability, std::size_t maxDomains) {
  auto domains = std::make_shared<StructuredSqlType>();
  domains->kind = kind;
  std::set<SqlType> seen;
  for (auto element : elements) {
    if (element.family == TypeFamily::Null) continue;
    if (element.family == TypeFamily::Unknown && !element.structured && element.opaqueName.empty()) {
      domains->fields.clear();
      break;
    }
    element.nullability = Nullability::Unknown;
    if (seen.insert(element).second) {
      if (domains->fields.size() >= maxDomains) {
        domains->fields.clear();
        break;
      }
      domains->fields.push_back(std::move(element));
    }
  }
  SqlType type;
  type.structured = std::move(domains);
  type.nullability = nullability;
  return type;
}

SqlType pgNumericLiteral(std::string_view spelling, bool negative,
                         SqlExtension extension) {
  SqlType type;
  type.nullability = Nullability::NotNull;
  std::uint64_t magnitude = 0;
  const auto *end = spelling.data() + spelling.size();
  const auto parsed = std::from_chars(spelling.data(), end, magnitude);
  const auto max64 = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
  const auto max32 = static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max());
  if (parsed.ec != std::errc{} || parsed.ptr != end || magnitude > max64 + negative) {
    type.family = TypeFamily::Decimal;
  } else {
    type.family = TypeFamily::Integer;
    type.bits = extension != SqlExtension::CockroachDb && magnitude <= max32 + negative ? 32 : 64;
    type.unsignedInteger = false;
  }
  return type;
}
std::optional<SqlType> firebirdNumericArithmetic(std::string_view op, const SqlType &a, const SqlType &b,
                                                bool extended) {
  if (op != "+" && op != "-" && op != "*" && op != "/") return {};
  // Native arithmetic assigns an untyped NULL the other operand's descriptor.
  const auto &left = a.family == TypeFamily::Null ? b : a;
  const auto &right = b.family == TypeFamily::Null ? a : b;
  const auto binaryFloat = [](const SqlType &type) {
    return !type.arrayDimensions && type.opaqueName.empty() && type.flavor.empty() &&
        type.family == TypeFamily::Floating && (type.bits == 32 || type.bits == 64);
  };
  const auto decimalFloat = [](const SqlType &type) {
    return type.flavor == "firebird-decfloat" && !type.arrayDimensions;
  };
  const bool leftExact = isFirebirdExactNumeric(left), rightExact = isFirebirdExactNumeric(right);
  const bool leftBinary = binaryFloat(left), rightBinary = binaryFloat(right);
  const bool leftDecimal = decimalFloat(left), rightDecimal = decimalFloat(right);
  if ((!leftExact && !leftBinary && !leftDecimal) || (!rightExact && !rightBinary && !rightDecimal)) return {};
  if (leftDecimal || rightDecimal)
    return firebirdDecimalFloat(leftDecimal && rightDecimal && left.precision == 16 && right.precision == 16 ? 16 : 34);
  if (leftBinary || rightBinary) {
    SqlType result;
    result.family = TypeFamily::Floating;
    result.bits = 64;
    return result;
  }
  const auto widest = std::max(*left.bits, *right.bits);
  const auto leftScale = left.scale.value_or(0), rightScale = right.scale.value_or(0);
  const bool multiplyOrDivide = op == "*" || op == "/";
  const auto scale = multiplyOrDivide ? leftScale + rightScale : std::max(leftScale, rightScale);
  if (scale > 127) return SqlType{};
  const bool wide = extended && (widest == 128 || (widest == 64 && multiplyOrDivide));
  auto result = firebirdExactNumeric(wide ? 128 : 64, scale);
  if (left.family == TypeFamily::Decimal || right.family == TypeFamily::Decimal) {
    result.family = TypeFamily::Decimal;
    result.scale = scale;
  }
  return result;
}
int tsqlNumericRank(const SqlType &type) {
  if (type.arrayDimensions || type.sqliteAffinity || !type.opaqueName.empty() || !type.flavor.empty()) return 0;
  if (type.family == TypeFamily::Integer) {
    if (type.bits == 8 && type.unsignedInteger == true) return 1;
    if (type.unsignedInteger == false) {
      if (type.bits == 16) return 2;
      if (type.bits == 32) return 3;
      if (type.bits == 64) return 4;
    }
  }
  if (type.family == TypeFamily::Decimal && type.unsignedInteger != true) return 5;
  if (type.family == TypeFamily::Floating) {
    if (type.bits == 32) return 6;
    if (type.bits == 64) return 7;
  }
  return 0;
}
std::optional<std::pair<int,int>> tsqlDecimalShape(const SqlType &type, const ModelExpression &source) {
  if (type.family == TypeFamily::Decimal && type.precision && type.scale && *type.precision >= 1 &&
      *type.precision <= 38 && *type.scale >= 0 && *type.scale <= *type.precision)
    return std::make_pair(*type.precision, *type.scale);
  // SQL Server can assign a different decimal precision to an integer
  // constant depending on whether the server auto-parameterizes the query.
  if (type.family != TypeFamily::Integer ||
      (source.kind != ExprKind::Cast && !source.binding && !source.localSymbol)) return {};
  constexpr int precision[] = {0, 3, 5, 10, 19};
  const auto rank = tsqlNumericRank(type);
  if (rank < 1 || rank > 4) return {};
  return std::make_pair(precision[rank], 0);
}
// Conditions and simple CASE selectors do not participate in result type
// aggregation. The final operand is the ELSE arm, including an implicit NULL.
ExprId resultArm(const ModelExpression &e, std::size_t index, std::size_t count) {
  if (e.kind == ExprKind::Call) return e.operands.at(e.operands.size() - count + index);
  const auto offset = e.value == "simple" ? 2u : 1u;
  return index + 1 == count ? e.operands.back() : e.operands.at(offset + 2 * index);
}

// CASE (including IIF), CHOOSE and COALESCE combine alternatives. Unlike ISNULL,
// no single argument fixes their return width. Keep dimensions unknown when
// a literal would need server-side parameterization or collation information.
SqlType tsqlBranchType(const ModelSelect &q, const ModelExpression &e, const std::vector<SqlType> &branches) {
  SqlType result = common(branches);
  if (branches.size() < 2) return result;
  const auto origin = [&](std::size_t index) -> const ModelExpression & {
    return q.expressions.at(resultArm(e, index, branches.size()));
  };
  const SqlType *highest = nullptr;
  int rank = 0, whole = 0, scale = 0;
  bool numeric = true, shapeKnown = true;
  bool strings = true, lengthKnown = true, unbounded = false, unicode = false;
  std::uint64_t width = 0;
  for (std::size_t i = 0; i < branches.size(); ++i) {
    const auto &type = branches[i];
    if (type.family == TypeFamily::Null) continue;
    const int current = tsqlNumericRank(type);
    // T-SQL numeric types outrank character strings. Conversion of a
    // particular selected string may still fail at execution time.
    const bool text = (type.family == TypeFamily::Character || type.family == TypeFamily::VarCharacter) &&
                      !type.arrayDimensions && !type.structured && type.opaqueName.empty();
    numeric &= current != 0 || text;
    if (current > rank) {
      rank = current;
      highest = &type;
    }
    if (current && current <= 5) {
      const auto shape = tsqlDecimalShape(type, origin(i));
      if (!shape) shapeKnown = false;
      else {
        whole = std::max(whole, shape->first - shape->second);
        scale = std::max(scale, shape->second);
      }
    }
    if (type.family != TypeFamily::VarCharacter || !type.nationalCharacter.has_value() ||
        (type.flavor != "max" && type.flavor != "connection-string-literal" && !type.flavor.empty())) {
      strings = false;
      continue;
    }
    unicode |= *type.nationalCharacter;
    unbounded |= type.flavor == "max";
    if (type.length) width = std::max(width, *type.length);
    else lengthKnown = false;
  }
  if (numeric && highest) {
    result = *highest;
    result.nullability = combined(branches);
    if (rank == 5) {
      result.precision.reset();
      result.scale.reset();
      if (shapeKnown) {
        result.precision = std::min(38, whole + scale);
        result.scale = std::min(scale, 38 - whole);
      }
    }
  } else if (strings && result.family == TypeFamily::VarCharacter) {
    result.nationalCharacter = unicode;
    result.lengthUnit = unicode ? LengthUnit::Utf16CodeUnits : LengthUnit::Bytes;
    if (unbounded) {
      result.flavor = "max";
      result.length.reset();
    } else if (lengthKnown && (!unicode || width <= 4000)) {
      result.length = width;
    }
  }
  return result;
}
std::optional<SqlType> tsqlNumericArithmetic(const ModelSelect &q, const ModelExpression &e,
                                            const SqlType &a, const SqlType &b) {
  const int left = tsqlNumericRank(a), right = tsqlNumericRank(b);
  if (!left || !right) return {};
  const int rank = std::max(left, right);
  if (rank != 5) {
    if (e.value == "%" && rank > 5) return {};
    return left >= right ? a : b;
  }
  SqlType result;
  result.family = TypeFamily::Decimal;
  result.unsignedInteger = false;
  const auto x = tsqlDecimalShape(a, q.expressions.at(e.operands.at(0)));
  const auto y = tsqlDecimalShape(b, q.expressions.at(e.operands.at(1)));
  if (!x || !y) return result;
  const auto [p1, s1] = *x;
  const auto [p2, s2] = *y;
  int scale = std::max(s1, s2);
  int precision;
  const bool product = e.value == "*", quotient = e.value == "/";
  if (product) {
    scale = s1 + s2;
    precision = p1 + p2 + 1;
  } else if (quotient) {
    scale = std::max(6, s1 + p2 + 1);
    precision = p1 - s1 + s2 + scale;
  } else if (e.value == "%") {
    precision = std::min(p1 - s1, p2 - s2) + scale;
  } else {
    precision = std::max(p1 - s1, p2 - s2) + scale + 1;
  }
  if (precision > 38) {
    result.precision = 38;
    if (!product && !quotient) return result;
    const int wholeDigits = precision - scale;
    scale = wholeDigits < 32 ? std::min(scale, 38 - wholeDigits) : std::min(scale, 6);
  } else {
    result.precision = precision;
  }
  result.scale = scale;
  return result;
}

SqlType mysqlNumericLiteral(std::string_view spelling, bool negative) {
  SqlType type;
  type.nullability = Nullability::NotNull;
  if (spelling.find_first_of("eE") != std::string_view::npos) {
    type.family = TypeFamily::Floating;
    type.bits = 64;
    return type;
  }
  const auto dot = spelling.find('.');
  if (dot == std::string_view::npos) {
    std::uint64_t magnitude = 0;
    const auto *end = spelling.data() + spelling.size();
    const auto parsed = std::from_chars(spelling.data(), end, magnitude);
    const auto max64 = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    if (parsed.ec == std::errc{} && parsed.ptr == end && (!negative || magnitude <= max64 + 1)) {
      type.family = TypeFamily::Integer;
      // Native SELECT result metadata uses MYSQL_TYPE_LONGLONG. A
      // CREATE TABLE AS SELECT may choose a narrower storage column.
      type.bits = 64;
      type.unsignedInteger = !negative && magnitude > max64;
      return type;
    }
  }
  type.family = TypeFamily::Decimal;
  type.unsignedInteger = false;
  const auto whole = spelling.substr(0, dot);
  const auto first = whole.find_first_not_of('0');
  const auto scale = dot == std::string_view::npos ? 0 : spelling.size() - dot - 1;
  const auto wholeDigits = first == std::string_view::npos
      ? std::size_t(!whole.empty()) : whole.size() - first;
  const auto precision = wholeDigits + scale;
  if (precision <= mysqlMaxPrecision && scale <= mysqlMaxScale) {
    type.precision = std::max(1, static_cast<int>(precision));
    type.scale = static_cast<int>(scale);
  }
  return type;
}

SqlType mariaDbOracleConcatType(const std::vector<SqlType> &operands) {
  SqlType type;
  type.family = TypeFamily::VarCharacter;
  type.lengthUnit = LengthUnit::Characters;
  type.nullability = Nullability::Nullable;
  for (const auto &operand : operands) {
    if (operand.family == TypeFamily::Binary || operand.family == TypeFamily::VarBinary || operand.family == TypeFamily::Bytes) {
      type.family = TypeFamily::VarBinary;
      type.lengthUnit = LengthUnit::Bytes;
    }
    if (operand.nullability == Nullability::NotNull) type.nullability = Nullability::NotNull;
  }
  return type;
}

// Native MySQL predicates are signed 0/1 in numeric contexts. Preserve
// Boolean on the producing node (WHERE, JOIN and CASE still need that fact).
// Do not infer a one-digit domain from a BOOL column, a UDF or a parameter.
bool mysqlPredicateNumber(const ModelExpression &expr, const SqlType &type) {
  if (type.family != TypeFamily::Boolean || type.arrayDimensions || type.structured ||
      type.sqliteAffinity || !type.opaqueName.empty() || !type.flavor.empty()) return false;
  switch (expr.kind) {
  case ExprKind::Boolean: case ExprKind::IsNull: case ExprKind::TruthTest:
  case ExprKind::Between: case ExprKind::In: case ExprKind::Exists:
  case ExprKind::Quantified: case ExprKind::LikeEscape: case ExprKind::Binary:
    return true;
  case ExprKind::Unary:
    return expr.value == "NOT" || expr.value == "IS NULL" || expr.value == "IS NOT NULL";
  default:
    return false;
  }
}

SqlType mysqlPredicateInteger(Nullability nullable) {
  auto result = categoryType(ValueType::Integer, nullable);
  result.bits = 64;
  result.unsignedInteger = false;
  return result;
}

bool mysqlArithmeticNumeric(const SqlType &type) {
  return !type.arrayDimensions && !type.sqliteAffinity && type.opaqueName.empty() &&
      type.flavor.empty() && (type.family == TypeFamily::Integer ||
      type.family == TypeFamily::Decimal || type.family == TypeFamily::Floating);
}

std::optional<int> mysqlDivisionIncrement(const LanguageOptions &options) {
  const auto value = options.mysqlDivisionPrecisionIncrement;
  if (!value || *value < 0 || *value > mysqlMaxScale) return {};
  return value;
}

std::optional<std::pair<int,int>> mysqlExactShape(const ModelSelect &query,
                                                 ExprId id, const SqlType &type) {
  if (mysqlPredicateNumber(query.expressions.at(id), type)) return std::make_pair(1, 0);
  if (!mysqlArithmeticNumeric(type)) return {};
  if (type.family == TypeFamily::Decimal && type.precision && type.scale &&
      *type.precision >= 1 && *type.precision <= mysqlMaxPrecision &&
      *type.scale >= 0 && *type.scale <= mysqlMaxScale && *type.scale <= *type.precision)
    return std::make_pair(*type.precision, *type.scale);
  if (type.family != TypeFamily::Integer || !type.unsignedInteger) return {};
  const auto &expression = query.expressions.at(id);
  const ModelExpression *literal = &expression;
  if (expression.kind == ExprKind::Unary && expression.value == "-" &&
      expression.operands.size() == 1)
    literal = &query.expressions.at(expression.operands.front());
  if (literal->kind == ExprKind::Number && literal->value.size() <= mysqlMaxPrecision &&
      literal->value.find_first_not_of("0123456789") == std::string::npos)
    return std::make_pair(static_cast<int>(literal->value.size()), 0);
  // Width alone cannot recover the server's expression display length.
  // Infer from declared column types when the input is directly bound.
  if (expression.kind != ExprKind::Name || !expression.binding ||
      expression.binding->scope != query.id || expression.binding->table >= query.tables.size() ||
      query.tables.at(expression.binding->table).query) return {};
  switch (type.bits.value_or(0)) {
  case 8: return std::make_pair(3, 0);
  case 16: return std::make_pair(5, 0);
  case 24: return std::make_pair(8, 0);
  case 32: return std::make_pair(10, 0);
  case 64: return std::make_pair(*type.unsignedInteger ? 20 : 19, 0);
  default: return {};
  }
}

std::optional<SqlType> mysqlNumericArithmetic(const ModelSelect &query,
    const ModelExpression &expression, const SqlType &leftInput, const SqlType &rightInput,
    const LanguageOptions &options) {
  // Only width and signedness are needed here. The caller combines
  // nullability using the original operands, including DIV-by-zero rules.
  const auto operand = [&](std::size_t i, const SqlType &input) -> const SqlType & {
    if (options.extension != SqlExtension::None || input.family != TypeFamily::Boolean ||
        !mysqlPredicateNumber(query.expressions.at(expression.operands.at(i)), input)) return input;
    static const auto number = mysqlPredicateInteger(Nullability::Unknown);
    return number;
  };
  const auto &left = operand(0, leftInput);
  const auto &right = operand(1, rightInput);
  if (!mysqlArithmeticNumeric(left) || !mysqlArithmeticNumeric(right)) return {};
  SqlType result;
  const auto &op = expression.value;
  if (op == "DIV") {
    result.family = TypeFamily::Integer;
    result.bits = 64;
    if (left.unsignedInteger==false && right.unsignedInteger==false)
      result.unsignedInteger = false;
    else if (left.family==TypeFamily::Integer && right.family==TypeFamily::Integer &&
             left.unsignedInteger && right.unsignedInteger)
      result.unsignedInteger = *left.unsignedInteger || *right.unsignedInteger;
    return result;
  }
  if (left.family == TypeFamily::Floating || right.family == TypeFamily::Floating) {
    result.family = TypeFamily::Floating;
    result.bits = 64;
    return result;
  }
  const bool integer = left.family == TypeFamily::Integer &&
      right.family == TypeFamily::Integer && op != "/";
  result.family = integer ? TypeFamily::Integer : TypeFamily::Decimal;
  if (left.unsignedInteger && right.unsignedInteger) {
    const bool isUnsigned = op == "%" ? *left.unsignedInteger :
        integer ? (*left.unsignedInteger || *right.unsignedInteger) :
        (*left.unsignedInteger && *right.unsignedInteger);
    if (op != "-" || !isUnsigned) result.unsignedInteger = isUnsigned;
    else if (options.mysqlNoUnsignedSubtraction)
      result.unsignedInteger = !*options.mysqlNoUnsignedSubtraction;
  }
  if (integer) {
    result.bits = 64;
    return result;
  }
  // MOD scale and precision depend on the native display length.
  if (op == "%") return result;
  const auto a = mysqlExactShape(query, expression.operands.at(0), leftInput);
  const auto b = mysqlExactShape(query, expression.operands.at(1), rightInput);
  if (!a || !b) return result;
  const auto [p1, s1] = *a;
  const auto [p2, s2] = *b;
  if (op == "/") {
    if (const auto increment = mysqlDivisionIncrement(options)) {
      result.precision = std::min(mysqlMaxPrecision, p1 + s2 + *increment);
      result.scale = std::min(mysqlMaxScale, s1 + *increment);
    }
  } else if (op == "*") {
    result.precision = std::min(mysqlMaxPrecision, p1 + p2);
    result.scale = std::min(mysqlMaxScale, s1 + s2);
  } else {
    result.scale = std::max(s1, s2);
    result.precision = std::min(mysqlMaxPrecision, std::max(p1 - s1, p2 - s2) + 1 + *result.scale);
  }
  return result;
}

unsigned pgNumericRank(const SqlType &type) {
  if (type.arrayDimensions || type.sqliteAffinity || !type.opaqueName.empty() || !type.flavor.empty())
    return 0;
  if (type.family == TypeFamily::Integer && type.unsignedInteger == false) {
    if (type.bits == 16) return 1;
    if (type.bits == 32) return 2;
    if (type.bits == 64) return 3;
  }
  if (type.family == TypeFamily::Decimal) return 4;
  // Both implicit numeric-to-floating conversions exist. Once a floating
  // input chooses that overload family, widening can reach double.
  if (type.family == TypeFamily::Floating && type.bits == 32) return 5;
  if (type.family == TypeFamily::Floating && type.bits == 64) return 6;
  return 0;
}
SqlType pgNumericCommon(const std::vector<SqlType> &types) {
  unsigned least = 7, greatest = 0;
  const SqlType *choice = nullptr;
  for (const auto &type : types) {
    if (type.family == TypeFamily::Null) continue;
    const auto rank = pgNumericRank(type);
    if (!rank) return common(types);
    least = std::min(least, rank);
    if (rank > greatest) {
      greatest = rank;
      choice = &type;
    }
  }
  if (!choice || least == greatest) return common(types);
  auto result = *choice;
  result.nullability = combined(types);
  result.precision.reset();
  result.scale.reset();
  return result;
}
bool pgUntyped(const SqlType &type) {
  return type.family == TypeFamily::Null || type.flavor == "untyped-string-literal" ||
      type.flavor == "postgres-bind-parameter";
}
bool pgJsonType(const SqlType &type) {
  return postgresNativeType(type, "json") || postgresNativeType(type, "jsonb") ||
      postgresNativeType(type, "jsonpath");
}
bool pgTypeIsUnresolved(const SqlType &type) {
  return !type.arrayDimensions && type.family == TypeFamily::Unknown && type.opaqueName.empty();
}
bool pgKnownNonJson(const SqlType &type) {
  return !pgUntyped(type) && (type.arrayDimensions || knownPgCategory(type) ||
      postgresNativeType(type, "jsonpath"));
}
bool pgKnownNonText(const SqlType &type) {
  const auto category = knownPgCategory(type);
  return (category && *category != PgTypeCategory::Text) ||
         (type.arrayDimensions && type.opaqueName.empty()) || pgJsonType(type);
}
bool pgDifferentArrayElements(SqlType left, SqlType right) {
  left.arrayDimensions = right.arrayDimensions = 0;
  const auto a = knownPgCategory(left), b = knownPgCategory(right);
  if (!a || !b) return false;
  if (a != b) return true;
  if (*a == PgTypeCategory::Numeric) {
    if ((left.family == TypeFamily::Integer) != (right.family == TypeFamily::Integer) ||
        (left.family == TypeFamily::Floating) != (right.family == TypeFamily::Floating)) return true;
    return left.bits && right.bits && left.bits != right.bits;
  }
  if (*a == PgTypeCategory::DateTime) {
    return left.family != right.family ||
        (left.timeZone != TimeZoneKind::Unknown && right.timeZone != TimeZoneKind::Unknown && left.timeZone != right.timeZone);
  }
  return false;
}
// Unlike a cast, ::: can guide a literal or overloaded expression but cannot
// turn an already typed value into a different type. Defer unresolved domains.
bool cockroachAnnotationMismatch(const ModelExpression &input, SqlType actual, SqlType expected) {
  if (pgUntyped(actual) || pgTypeIsUnresolved(actual) || pgTypeIsUnresolved(expected)) return false;
  if (bool(actual.arrayDimensions) != bool(expected.arrayDimensions)) return true;
  actual.arrayDimensions = expected.arrayDimensions = 0;
  const auto from = knownPgCategory(actual), to = knownPgCategory(expected);
  if (from && to) {
    if (from != to) return true;
    if (*from == PgTypeCategory::Numeric && input.kind != ExprKind::Cast &&
        input.kind != ExprKind::TypedLiteral && input.kind != ExprKind::TypeAnnotation &&
        !input.binding && !input.localSymbol)
      return false;
    return pgDifferentArrayElements(actual, expected);
  }
  const bool fromUuid = postgresNativeType(actual, "uuid");
  const bool toUuid = postgresNativeType(expected, "uuid");
  return (fromUuid && (to || pgJsonType(expected))) || (toUuid && (from || pgJsonType(actual))) ||
         (from && pgJsonType(expected)) || (to && pgJsonType(actual));
}
SqlType pgCommon(const std::vector<SqlType> &types) {
  if (types.empty()) return {};
  std::vector<SqlType> concrete;
  concrete.reserve(types.size());
  for (const auto &type : types)
    if (!pgUntyped(type)) concrete.push_back(type);
  if (concrete.empty()) {
    SqlType text;
    text.family = TypeFamily::VarCharacter;
    text.flavor = "TEXT";
    text.nationalCharacter = false;
    text.lengthUnit = LengthUnit::Characters;
    text.nullability = combined(types);
    return text;
  }
  auto chosen = pgNumericCommon(concrete);
  chosen.nullability = combined(types);
  if (concrete.size() != types.size()) {
    // Coercing an untyped value does not prove that it has a declared
    // typmod, even when the surrounding expression chooses that base type.
    chosen.precision.reset();
    chosen.scale.reset();
    chosen.length.reset();
  }
  return chosen;
}
// PostgreSQL fixes the descriptor of a recursive reference before binding
// its UNION partner. The work table exposes TEXT for bare NULL/string
// literals, but the original expressions still participate in UNION coercion.
bool pgUnknownLiteral(const SqlType &type) {
  return type.family == TypeFamily::Null || type.flavor == "untyped-string-literal";
}

bool pgRecursiveMismatch(const SqlType &seed, const SqlType &member) {
  if (seed.flavor == "postgres-bind-parameter" || member.flavor == "postgres-bind-parameter")
    return false;
  if (pgUnknownLiteral(seed)) {
    const auto group = knownPgCategory(member);
    if (pgUnknownLiteral(member)) return false;
    if (member.arrayDimensions || pgJsonType(member)) return true;
    if (!group) return false;
    if (*group != PgTypeCategory::Text) return true;
    return member.family == TypeFamily::Character ||
        (member.family == TypeFamily::VarCharacter && member.flavor != "TEXT" &&
         member.lengthUnit == LengthUnit::Characters);
  }
  using F = TypeFamily;
  const bool fixedLength = (seed.family == F::Character || seed.family == F::VarCharacter) && seed.length;
  const bool fixedPrecision = (seed.family == F::Time || seed.family == F::Timestamp ||
                               seed.family == F::Decimal) && seed.precision;
  if (pgUnknownLiteral(member)) return fixedLength || fixedPrecision;
  if (pgTypeIsUnresolved(seed) || pgTypeIsUnresolved(member)) return false;
  if (bool(seed.arrayDimensions) != bool(member.arrayDimensions)) {
    const auto &scalar = seed.arrayDimensions ? member : seed;
    return knownPgCategory(scalar).has_value() || pgJsonType(scalar);
  }
  // PostgreSQL ignores dimensionality when comparing array types and
  // can widen their elements in the same direction as scalar operands.
  auto left = seed, right = member;
  left.arrayDimensions = right.arrayDimensions = 0;
  const auto a = knownPgCategory(left), b = knownPgCategory(right);
  if (!a || !b) return false;
  if (a != b) return true;
  if (*a == PgTypeCategory::Numeric) {
    const auto x = pgNumericRank(left), y = pgNumericRank(right);
    if (!x || !y) return false;
    return x < y || (fixedPrecision &&
        (x != y || left.precision != right.precision || left.scale != right.scale));
  }
  if (*a == PgTypeCategory::Text)
    return fixedLength && right.family != F::String &&
        (left.family != right.family || left.length != right.length);
  if (*a == PgTypeCategory::DateTime) {
    if (left.family != right.family)
      return !(left.family == F::Timestamp && right.family == F::Date && !fixedPrecision);
    return (fixedPrecision && left.precision != right.precision) ||
        (left.timeZone == TimeZoneKind::Without && right.timeZone == TimeZoneKind::With);
  }
  return false;
}

bool nonJsonMySqlType(TypeFamily family) {
  switch (family) {
  case TypeFamily::Integer: case TypeFamily::Numeric: case TypeFamily::Decimal: case TypeFamily::Floating:
  case TypeFamily::Boolean: case TypeFamily::Date: case TypeFamily::Time:
  case TypeFamily::Timestamp: case TypeFamily::Interval:
    return true;
  default:
    return false;
  }
}
std::string_view trimMySqlNumber(std::string_view text) {
  constexpr std::string_view whitespace = " \t\r\n\f\v";
  const auto begin = text.find_first_not_of(whitespace);
  if (begin == text.npos) return {};
  return text.substr(begin, text.find_last_not_of(whitespace) - begin + 1);
}
bool mySqlJsonDefaultFits(const ModelSelect &query, const ModelExpression &expression, const SqlType &type) {
  const auto *literal = &expression;
  bool negative = false;
  if (expression.kind == ExprKind::Unary && expression.operands.size() == 1) {
    negative = expression.value == "-";
    literal = &query.expressions.at(expression.operands.front());
  }
  if (type.family == TypeFamily::VarCharacter && type.length && literal->kind == ExprKind::String &&
      std::none_of(literal->value.begin(), literal->value.end(), [](unsigned char ch) { return ch >= 128; }))
    return literal->value.size() <= *type.length;
  if (type.family != TypeFamily::Integer && type.family != TypeFamily::Decimal) return true;
  if (literal->kind != ExprKind::Number && literal->kind != ExprKind::String) return true;

  auto value = trimMySqlNumber(literal->value);
  if (!value.empty() && (value.front() == '-' || value.front() == '+')) {
    negative = value.front() == '-';
    value.remove_prefix(1);
  }
  if (type.family == TypeFamily::Integer) {
    if (literal->kind == ExprKind::Number && value.find_first_of("eE") != value.npos) return true;
    std::uint64_t magnitude = 0;
    if (value.empty()) return false;
    const auto end = value.data() + value.size();
    const auto integer = std::from_chars(value.data(), end, magnitude);
    if (integer.ec != std::errc{} || integer.ptr != end) return false;
    if (type.unsignedInteger.value_or(false)) return !negative || magnitude == 0;
    return magnitude <= std::uint64_t(std::numeric_limits<std::int64_t>::max()) + unsigned(negative);
  }
  if (!type.precision || !type.scale || value.empty()) return true;
  const auto dot = value.find('.');
  const auto whole = value.substr(0, dot);
  const auto fraction = dot == value.npos ? std::string_view{} : value.substr(dot + 1);
  if (whole.find_first_not_of("0123456789") != whole.npos ||
      fraction.find_first_not_of("0123456789") != fraction.npos)
    return true; // Native exponent and character-set conversion.
  const auto first = whole.find_first_not_of('0');
  const auto last = fraction.find_last_not_of('0');
  return (first == whole.npos || whole.size() - first <= std::size_t(*type.precision - *type.scale)) &&
         (last == fraction.npos || last < std::size_t(*type.scale));
}
SqlType mySqlJsonCallType(Compilation &c, const ModelStatement &q, const ModelExpression &e,
                          const MySqlJsonFunction &fn, const std::vector<SqlType> &inputs) {
  using Role = MySqlJsonArgument;
  // MariaDB stores JSON as text. Its lax paths, negative indexes and warning
  // behavior are not equivalent to MySQL's native document operations.
  const bool native = c.model.sourceProfile(q).dialect == Dialect::MySQL;
  if (native) {
    for (std::size_t i = 0; i < e.operands.size(); ++i) {
      const auto &arg = q.expressions.at(e.operands[i]);
      const auto role = fn.argument(i);
      std::string error;
      switch (role) {
      case Role::Document:
        if (arg.kind == ExprKind::String && !possibleJsonLiteral(arg.value, true))
          error = "invalid JSON document literal";
        else if (i < inputs.size() && nonJsonMySqlType(inputs[i].family))
          error = "expected a JSON document or JSON text";
        break;
      case Role::Mode:
        if (arg.kind == ExprKind::String) {
          const auto mode = asciiUpper(arg.value);
          if (mode != "ONE" && mode != "ALL") error = "expected 'one' or 'all'";
        }
        break;
      case Role::Path: case Role::SinglePath: case Role::RemovePath: case Role::InsertPath:
        if (arg.kind == ExprKind::String)
          error = mySqlJsonPathProblem(arg.value, role, c.options);
        break;
      case Role::Key:
        if (arg.kind == ExprKind::Null) error = "JSON object keys cannot be NULL";
        break;
      case Role::Value:
        // Modification values are SQL scalars, including ordinary text.
        // JSON_VALID also deliberately accepts malformed input.
        break;
      }
      if (!error.empty())
        c.report(DiagnosticCode::InvalidQueryShape, arg.origin, std::string(fn.name) + ": " + error);
    }
  }
  SqlType result;
  if (fn.result == MySqlJsonResult::Integer) {
    result.family = TypeFamily::Integer;
    result.bits = 64;
  } else if (native && fn.result == MySqlJsonResult::Document) {
    result.opaqueName = {"json"};
  } else {
    result.family = TypeFamily::VarCharacter;
    if (native) result.characterSet = {"utf8mb4"};
  }
  result.nullability = fn.form == MySqlJsonFunction::Form::Array || fn.form == MySqlJsonFunction::Form::Object
      ? Nullability::NotNull : Nullability::Nullable;
  return result;
}

SqlType sqlServerJsonScalarType(Compilation &c, const ModelStatement &q, const ModelExpression &e,
                                const SqlServerJsonScalar &fn, const std::vector<SqlType> &inputs) {
  const auto nativeJson = [](const SqlType &type) {
    return type.opaqueName.size() == 1 && asciiUpper(type.opaqueName.front()) == "JSON";
  };
  const auto character = [](TypeFamily family) {
    return family == TypeFamily::String || family == TypeFamily::Character || family == TypeFamily::VarCharacter;
  };
  // Unknown variables and catalog aliases are not proof of a type mismatch.
  const auto known = [](TypeFamily family) {
    return family != TypeFamily::Unknown && family != TypeFamily::Null;
  };
  const auto invalid = [&](std::size_t index, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.at(index)).origin, std::move(message));
  };
  if (!inputs.empty()) {
    const auto &doc = inputs.front();
    if (e.sqlServerOrEmpty().jsonClause && e.sqlServerOrEmpty().jsonClause->requiresJsonInput()) {
      if (!nativeJson(doc) && (known(doc.family) || doc.structured || doc.arrayDimensions))
        invalid(0, std::string(e.sqlServerOrEmpty().jsonClause->keyword()) + " requires an input of SQL Server type json");
    } else if (!nativeJson(doc) && known(doc.family) && !character(doc.family)) {
      invalid(0, std::string(fn.name) + " expects text or a json document");
    }
  }
  if (fn.pathIndex && fn.pathIndex < inputs.size()) {
    const auto &path = inputs[fn.pathIndex];
    if (nativeJson(path) || (known(path.family) && !character(path.family)))
      invalid(fn.pathIndex, std::string(fn.name) + " requires a character path expression");
  }
  if (fn.name == "JSON_CONTAINS" && inputs.size() >= 3) {
    const auto &search = inputs[1];
    const auto family = search.family;
    const bool numeric = family == TypeFamily::Integer || family == TypeFamily::Numeric ||
                         family == TypeFamily::Decimal || family == TypeFamily::Floating;
    if (nativeJson(search) || (known(family) && !numeric && !character(family) && family != TypeFamily::Boolean))
      invalid(1, "JSON_CONTAINS requires a numeric, bit or character search value");
    if (inputs.size() == 4) {
      const auto mode = exactSignedIntegerLiteral(q, e.operands[3]);
      if (mode && *mode != 0 && *mode != 1)
        invalid(3, "JSON_CONTAINS search mode must be 0 (equality) or 1 (LIKE)");
      else if (mode && *mode == 1 && known(family) && !character(family))
        invalid(1, "JSON_CONTAINS LIKE mode requires a character search value");
    }
  }

  SqlType result;
  if (e.castType && e.sqlServerOrEmpty().jsonClause && e.sqlServerOrEmpty().jsonClause->kind == SqlServerJsonClause::Kind::Returning) {
    result = resolveDeclaredType(*e.castType, Dialect::SQLServer, TypeUse::Cast).type;
  } else if (fn.integer) {
    result.family = TypeFamily::Integer;
    result.bits = 32;
    result.unsignedInteger = false;
  } else {
    result.family = TypeFamily::VarCharacter;
    result.nationalCharacter = true;
    result.lengthUnit = LengthUnit::Utf16CodeUnits;
    if (fn.name == "JSON_VALUE") result.length = 4000;
    else result.flavor = "max";
    if (!inputs.empty()) result.collation = inputs.front().collation;
  }
  result.nullability = Nullability::Nullable;
  return result;
}

} // namespace type_inference_detail
} // namespace quesail::sql::compiler
